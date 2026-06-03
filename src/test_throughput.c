/**
 * @file test_throughput.c
 * @brief throughput test: measure sustained TX and RX sample rates through
 *        BLADERF_LB_FIRMWARE loopback over the configured duration.
 *
 * TX and RX each run on their own thread with their own sync context (the
 * libbladeRF sync API is not safe to share a single context across directions).
 * Following the libbladeRF reference pattern, each thread configures, enables,
 * and disables its own module — tearing a streaming worker down from a
 * different thread can hang. The RX thread is launched first so the consumer is
 * draining before TX starts filling the loopback FIFO. Each thread owns its own
 * counters, read only after both are joined.
 */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "tests.h"
#include "util.h"

#define TX_PATTERN_A 0x1234
#define TX_PATTERN_B 0x5678

#define THROUGHPUT_PASS_EFFICIENCY 90.0

/* Shared lifetime state so RX keeps draining as long as TX is sending. */
struct tp_shared {
    double deadline;                  /**< Monotonic stop time. */
    volatile sig_atomic_t tx_running; /**< 1 while the TX loop is active. */
};

struct tp_worker {
    struct bladerf *dev;
    const struct test_config *cfg;
    struct tp_shared *sh;
    bool tx;
    int16_t *buf;       /**< IQ buffer (owned by caller). */
    unsigned int num_samples; /**< Samples per sync call. */
    uint64_t samples;   /**< out: total samples moved. */
    double elapsed;     /**< out: measured run time (s). */
    int status;         /**< out: 0 or libbladeRF error. */
};

static void *tp_thread(void *arg)
{
    struct tp_worker *w = arg;
    bladerf_channel_layout layout = stream_layout(w->tx, w->cfg->channels_2x);
    double start;
    int st;

    st = stream_config(w->dev, layout, BLADERF_FORMAT_SC16_Q11, w->cfg->buffer_size,
                       w->cfg->num_transfers);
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
        if (g_stop_flag) {
            break;
        }
        /* TX stops at the deadline; RX keeps draining until TX has stopped. */
        if (w->tx) {
            if (now >= w->sh->deadline) {
                break;
            }
        } else {
            if (now >= w->sh->deadline && !w->sh->tx_running) {
                break;
            }
        }

        if (w->tx) {
            st = bladerf_sync_tx(w->dev, w->buf, w->num_samples, NULL, STREAM_TIMEOUT_MS);
        } else {
            st = bladerf_sync_rx(w->dev, w->buf, w->num_samples, NULL, STREAM_TIMEOUT_MS);
        }
        if (st != 0) {
            fprintf(stderr, "[ERROR] bladerf_sync_%s: %s\n", w->tx ? "tx" : "rx",
                    bladerf_strerror(st));
            w->status = st;
            break;
        }
        w->samples += w->num_samples;
    }

    w->elapsed = util_monotonic_now() - start;
    if (w->tx) {
        w->sh->tx_running = 0;
    }

    /* Disable from the same thread that drove the stream. */
    stream_enable(w->dev, w->tx, w->cfg->channels_2x, false);
    return NULL;
}

static void fill_tx_pattern(int16_t *buf, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++) {
        buf[i] = (i & 1) ? (int16_t)TX_PATTERN_B : (int16_t)TX_PATTERN_A;
    }
}

int test_throughput_run(struct bladerf *dev, const struct test_config *cfg,
                        struct test_result *out)
{
    struct throughput_result *r = &out->u.throughput;
    struct tp_worker tx = {0};
    struct tp_worker rx = {0};
    struct tp_shared shared = {0};
    unsigned int nch = cfg->channels_2x ? 2u : 1u;
    size_t elems = (size_t)cfg->buffer_size * 2u * nch; /* I/Q per channel */
    pthread_t tx_tid;
    pthread_t rx_tid;
    double cfg_msps = (double)cfg->sample_rate / 1e6;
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
    fill_tx_pattern(tx.buf, elems);

    tx.dev = rx.dev = dev;
    tx.cfg = rx.cfg = cfg;
    tx.sh = rx.sh = &shared;
    tx.tx = true;
    rx.tx = false;
    tx.num_samples = rx.num_samples = cfg->buffer_size;
    shared.tx_running = 1;
    shared.deadline = util_monotonic_now() + cfg->duration_s;

    /* RX first: have the consumer draining before TX fills the loopback FIFO. */
    if (pthread_create(&rx_tid, NULL, tp_thread, &rx) != 0) {
        fprintf(stderr, "[ERROR] pthread_create(rx) failed\n");
        rc = -1;
        goto cleanup_bufs;
    }
    rx_up = true;
    if (pthread_create(&tx_tid, NULL, tp_thread, &tx) != 0) {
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
    r->configured_sample_rate_sps = cfg->sample_rate;
    r->tx_samples = tx.samples;
    r->rx_samples = rx.samples;
    r->tx_rate_msps = tx.elapsed > 0 ? (double)tx.samples / tx.elapsed / 1e6 : 0.0;
    r->rx_rate_msps = rx.elapsed > 0 ? (double)rx.samples / rx.elapsed / 1e6 : 0.0;
    r->tx_throughput_mbps = r->tx_rate_msps * BUT_BYTES_PER_SAMPLE;
    r->rx_throughput_mbps = r->rx_rate_msps * BUT_BYTES_PER_SAMPLE;
    r->tx_efficiency_pct = cfg_msps > 0 ? r->tx_rate_msps / cfg_msps * 100.0 : 0.0;
    r->rx_efficiency_pct = cfg_msps > 0 ? r->rx_rate_msps / cfg_msps * 100.0 : 0.0;

    if (tx.status == 0 && rx.status == 0 &&
        r->tx_efficiency_pct >= THROUGHPUT_PASS_EFFICIENCY &&
        r->rx_efficiency_pct >= THROUGHPUT_PASS_EFFICIENCY) {
        out->passed = true;
    }

    snprintf(out->summary, sizeof(out->summary),
             "TX %.3f Msps (%.1f%%)  RX %.3f Msps (%.1f%%)", r->tx_rate_msps,
             r->tx_efficiency_pct, r->rx_rate_msps, r->rx_efficiency_pct);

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
