/**
 * @file test_overruns.c
 * @brief overruns test: count RX overruns and TX underruns under sustained load.
 *
 * Implementation note: this uses the synchronous API with the
 * BLADERF_FORMAT_SC16_Q11_META format rather than the async callback API. The
 * metadata "status" field returned by each bladerf_sync_rx()/bladerf_sync_tx()
 * call exposes BLADERF_META_STATUS_OVERRUN / _UNDERRUN directly, which gives the
 * same event counts while keeping the whole tool on one streaming model (see
 * docs/architecture.md). TX uses BLADERF_META_FLAG_TX_NOW and RX uses
 * BLADERF_META_FLAG_RX_NOW so neither side has to manage timestamps.
 * A BLADERF_ERR_TIME_PAST return is additionally counted as an overrun event.
 *
 * As in the throughput test, each thread configures, enables, and disables its
 * own module, and RX keeps draining until TX has stopped (shared deadline).
 */

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "tests.h"
#include "util.h"

struct ov_shared {
    double deadline;
    volatile sig_atomic_t tx_running;
};

struct ov_worker {
    struct bladerf *dev;
    const struct test_config *cfg;
    struct ov_shared *sh;
    bool tx;
    int16_t *buf;
    unsigned int num_samples;
    uint64_t events;      /* out: overrun (rx) or underrun (tx) count */
    double first_event_s; /* out: -1.0 if none */
    int status;           /* out: 0 or fatal libbladeRF error */
};

static void *ov_thread(void *arg)
{
    struct ov_worker *w = arg;
    bladerf_channel_layout layout = stream_layout(w->tx, w->cfg->channels_2x);
    struct bladerf_metadata meta;
    double start;
    int st;

    w->first_event_s = -1.0;

    st = stream_config(w->dev, layout, BLADERF_FORMAT_SC16_Q11_META,
                       w->cfg->buffer_size, w->cfg->num_transfers);
    if (st != 0) {
        w->status = st;
        if (w->tx) {
            w->sh->tx_running = 0;
        }
        return NULL;
    }
    st = stream_enable(w->dev, w->tx, w->cfg->channels_2x, true);
    if (st != 0) {
        w->status = st;
        if (w->tx) {
            w->sh->tx_running = 0;
        }
        return NULL;
    }

    start = util_monotonic_now();
    for (;;) {
        double now = util_monotonic_now();
        uint32_t flag;

        if (g_stop_flag) {
            break;
        }
        if (w->tx) {
            if (now >= w->sh->deadline) {
                break;
            }
        } else {
            if (now >= w->sh->deadline && !w->sh->tx_running) {
                break;
            }
        }

        memset(&meta, 0, sizeof(meta));
        meta.flags = w->tx ? BLADERF_META_FLAG_TX_NOW : BLADERF_META_FLAG_RX_NOW;

        if (w->tx) {
            st = bladerf_sync_tx(w->dev, w->buf, w->num_samples, &meta, STREAM_TIMEOUT_MS);
        } else {
            st = bladerf_sync_rx(w->dev, w->buf, w->num_samples, &meta, STREAM_TIMEOUT_MS);
        }
        now = util_monotonic_now();

        if (st == BLADERF_ERR_TIME_PAST) {
            if (w->first_event_s < 0) {
                w->first_event_s = now - start;
            }
            w->events++;
            continue;
        }
        if (st != 0) {
            fprintf(stderr, "[ERROR] bladerf_sync_%s: %s\n", w->tx ? "tx" : "rx",
                    bladerf_strerror(st));
            w->status = st;
            break;
        }

        flag = w->tx ? BLADERF_META_STATUS_UNDERRUN : BLADERF_META_STATUS_OVERRUN;
        if (meta.status & flag) {
            if (w->first_event_s < 0) {
                w->first_event_s = now - start;
            }
            w->events++;
        }
    }

    if (w->tx) {
        w->sh->tx_running = 0;
    }
    stream_enable(w->dev, w->tx, w->cfg->channels_2x, false);
    return NULL;
}

int test_overruns_run(struct bladerf *dev, const struct test_config *cfg,
                      struct test_result *out)
{
    struct overruns_result *r = &out->u.overruns;
    struct ov_worker tx = {0};
    struct ov_worker rx = {0};
    struct ov_shared shared = {0};
    unsigned int nch = cfg->channels_2x ? 2u : 1u;
    size_t elems = (size_t)cfg->buffer_size * 2u * nch;
    pthread_t tx_tid;
    pthread_t rx_tid;
    bool rx_up = false;
    int rc = 0;
    int status;

    out->ran = true;
    out->passed = false;

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, false, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    tx.buf = util_calloc_checked(elems, sizeof(int16_t));
    rx.buf = util_calloc_checked(elems, sizeof(int16_t));
    if (tx.buf == NULL || rx.buf == NULL) {
        rc = -1;
        goto cleanup_bufs;
    }

    tx.dev = rx.dev = dev;
    tx.cfg = rx.cfg = cfg;
    tx.sh = rx.sh = &shared;
    tx.tx = true;
    rx.tx = false;
    tx.num_samples = rx.num_samples = cfg->buffer_size;
    shared.tx_running = 1;
    shared.deadline = util_monotonic_now() + cfg->duration_s;

    if (pthread_create(&rx_tid, NULL, ov_thread, &rx) != 0) {
        fprintf(stderr, "[ERROR] pthread_create(rx) failed\n");
        rc = -1;
        goto cleanup_bufs;
    }
    rx_up = true;
    if (pthread_create(&tx_tid, NULL, ov_thread, &tx) != 0) {
        fprintf(stderr, "[ERROR] pthread_create(tx) failed\n");
        g_stop_flag = 1;
        pthread_join(rx_tid, NULL);
        rc = -1;
        goto cleanup_bufs;
    }

    pthread_join(tx_tid, NULL);
    pthread_join(rx_tid, NULL);
    rx_up = false;

    r->duration_s = cfg->duration_s;
    r->rx_overrun_count = rx.events;
    r->tx_underrun_count = tx.events;
    r->rx_overrun_rate_per_sec = cfg->duration_s > 0 ? (double)rx.events / cfg->duration_s : 0.0;
    r->tx_underrun_rate_per_sec = cfg->duration_s > 0 ? (double)tx.events / cfg->duration_s : 0.0;
    r->first_rx_overrun_s = rx.first_event_s;
    r->first_tx_underrun_s = tx.first_event_s;

    if (tx.status == 0 && rx.status == 0 && rx.events == 0 && tx.events == 0) {
        out->passed = true;
    }

    snprintf(out->summary, sizeof(out->summary),
             "%llu RX overruns / %llu TX underruns in %.1f s",
             (unsigned long long)rx.events, (unsigned long long)tx.events,
             cfg->duration_s);

cleanup_bufs:
    if (rx_up) {
        g_stop_flag = 1;
        pthread_join(rx_tid, NULL);
    }
    free(tx.buf);
    free(rx.buf);
cleanup_loopback:
    stream_clear_loopback(dev);

    if (rc != 0 && out->summary[0] == '\0') {
        snprintf(out->summary, sizeof(out->summary), "setup error");
    }
    return rc;
}
