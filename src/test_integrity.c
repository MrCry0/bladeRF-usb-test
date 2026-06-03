/**
 * @file test_integrity.c
 * @brief integrity test: verify TX data is received bit-perfect through
 *        BLADERF_LB_FIRMWARE.
 *
 * The TX pattern is self-describing: for absolute sample index k,
 *   i = k & 0x7FF, q = (k >> 11) & 0x7FF
 * Both stay within the SC16Q11 range (-2048..2047) and the low 22 bits of k
 * are recoverable from a single sample. This lets the receiver lock onto the
 * stream without storing the TX buffer: it reconstructs the counter from the
 * first self-consistent run in the first RX buffer (the alignment phase, at
 * most buffer_size samples), then predicts and compares every later sample.
 *
 * The TX feeder runs on its own thread and owns the TX module; the RX verifier
 * runs in the calling thread and owns the RX module. After the verify phase the
 * verifier keeps draining RX until the TX thread has stopped, so TX never blocks
 * on a full loopback FIFO during teardown.
 *
 * Note: the pattern is verified as a flat SC16Q11 sample stream, which is exact
 * for SISO. MIMO (--channels-2x) interleaving is not separately validated.
 */

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "tests.h"
#include "util.h"

#define PAT_MASK 0x7FFu
#define PAT_PERIOD 0x400000u /* 2^22 */
#define ALIGN_RUN 8u         /* samples to confirm a candidate lock */

static inline int16_t pat_i(uint32_t k) { return (int16_t)(k & PAT_MASK); }
static inline int16_t pat_q(uint32_t k) { return (int16_t)((k >> 11) & PAT_MASK); }

struct integ_tx {
    struct bladerf *dev;
    const struct test_config *cfg;
    int16_t *buf;
    unsigned int nsamp; /* samples per buffer (flat) */
    double deadline;
    volatile sig_atomic_t *stop;    /* verifier asks TX to stop */
    volatile sig_atomic_t *running; /* TX reports it is still looping */
    int status;
};

/* Fill a flat sample buffer with the counter pattern starting at *counter,
 * advancing *counter past the filled range. */
static void fill_pattern(int16_t *buf, unsigned int nsamp, uint32_t *counter)
{
    uint32_t k = *counter;
    unsigned int j;
    for (j = 0; j < nsamp; j++) {
        buf[2 * j] = pat_i(k);
        buf[2 * j + 1] = pat_q(k);
        k = (k + 1) & (PAT_PERIOD - 1);
    }
    *counter = k;
}

static void *integ_tx_thread(void *arg)
{
    struct integ_tx *t = arg;
    bladerf_channel_layout layout = stream_layout(true, t->cfg->channels_2x);
    uint32_t counter = 0;
    int st;

    st = stream_config(t->dev, layout, BLADERF_FORMAT_SC16_Q11, t->cfg->buffer_size,
                       t->cfg->num_transfers);
    if (st != 0) {
        t->status = st;
        *t->running = 0;
        return NULL;
    }
    st = stream_enable(t->dev, true, t->cfg->channels_2x, true);
    if (st != 0) {
        t->status = st;
        *t->running = 0;
        return NULL;
    }

    while (!g_stop_flag && !*t->stop && util_monotonic_now() < t->deadline) {
        fill_pattern(t->buf, t->nsamp, &counter);
        st = bladerf_sync_tx(t->dev, t->buf, t->nsamp, NULL, STREAM_TIMEOUT_MS);
        if (st != 0) {
            fprintf(stderr, "[ERROR] bladerf_sync_tx: %s\n", bladerf_strerror(st));
            t->status = st;
            break;
        }
    }

    *t->running = 0;
    stream_enable(t->dev, true, t->cfg->channels_2x, false);
    return NULL;
}

/* Return true if a run of `run` samples starting at flat index p matches the
 * pattern for reconstructed base counter c. */
static bool verify_run(const int16_t *buf, unsigned int p, unsigned int run, uint32_t c)
{
    unsigned int j;
    for (j = 0; j < run; j++) {
        uint32_t k = (c + j) & (PAT_PERIOD - 1);
        if ((int16_t)(buf[2 * (p + j)] & PAT_MASK) != pat_i(k) ||
            (int16_t)(buf[2 * (p + j) + 1] & PAT_MASK) != pat_q(k)) {
            return false;
        }
    }
    return true;
}

int test_integrity_run(struct bladerf *dev, const struct test_config *cfg,
                       struct test_result *out)
{
    struct integrity_result *r = &out->u.integrity;
    struct integ_tx txw = {0};
    volatile sig_atomic_t tx_stop = 0;
    volatile sig_atomic_t tx_running = 1;
    unsigned int nch = cfg->channels_2x ? 2u : 1u;
    unsigned int nsamp = cfg->buffer_size * nch;
    size_t elems = (size_t)nsamp * 2u;
    int16_t *txbuf = NULL;
    int16_t *rxbuf = NULL;
    pthread_t tx_tid;
    bool tx_started = false;
    bool rx_enabled = false;
    bool locked = false;
    uint32_t expected = 0;
    uint64_t samples_checked = 0;
    uint64_t error_count = 0;
    int64_t first_error = -1;
    int64_t alignment_offset = -1;
    double start;
    double deadline;
    int rx_status = 0;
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

    txbuf = util_calloc_checked(elems, sizeof(int16_t));
    rxbuf = util_calloc_checked(elems, sizeof(int16_t));
    if (txbuf == NULL || rxbuf == NULL) {
        rc = -1;
        goto cleanup_bufs;
    }

    /* RX (this thread) owns its module; configure + enable here. */
    if ((status = stream_config(dev, stream_layout(false, cfg->channels_2x),
                                BLADERF_FORMAT_SC16_Q11, cfg->buffer_size,
                                cfg->num_transfers)) != 0 ||
        (status = stream_enable(dev, false, cfg->channels_2x, true)) != 0) {
        rc = -1;
        goto cleanup_bufs;
    }
    rx_enabled = true;

    start = util_monotonic_now();
    deadline = start + cfg->duration_s;

    txw.dev = dev;
    txw.cfg = cfg;
    txw.buf = txbuf;
    txw.nsamp = nsamp;
    txw.deadline = deadline;
    txw.stop = &tx_stop;
    txw.running = &tx_running;
    if (pthread_create(&tx_tid, NULL, integ_tx_thread, &txw) != 0) {
        fprintf(stderr, "[ERROR] pthread_create(tx) failed\n");
        rc = -1;
        goto cleanup_rx;
    }
    tx_started = true;

    /* Verify phase. */
    for (;;) {
        unsigned int p;
        bool stop_now = false;

        if (util_monotonic_now() >= deadline || g_stop_flag) {
            break;
        }
        if (cfg->integrity_max_errors == 0 && error_count > 0) {
            break;
        }
        if (cfg->integrity_max_errors > 0 && error_count >= cfg->integrity_max_errors) {
            break;
        }

        status = bladerf_sync_rx(dev, rxbuf, nsamp, NULL, STREAM_TIMEOUT_MS);
        if (status != 0) {
            fprintf(stderr, "[ERROR] bladerf_sync_rx: %s\n", bladerf_strerror(status));
            rx_status = status;
            break;
        }

        for (p = 0; p < nsamp; p++) {
            int16_t i = (int16_t)(rxbuf[2 * p] & PAT_MASK);
            int16_t q = (int16_t)(rxbuf[2 * p + 1] & PAT_MASK);

            if (!locked) {
                uint32_t c = (uint32_t)i | ((uint32_t)q << 11);
                unsigned int remain = nsamp - p;
                unsigned int run = remain < ALIGN_RUN ? remain : ALIGN_RUN;
                if (run >= 2 && verify_run(rxbuf, p, run, c)) {
                    locked = true;
                    alignment_offset = (int64_t)p;
                    expected = c;
                } else {
                    continue; /* still in alignment window */
                }
            }

            {
                int16_t ei = pat_i(expected);
                int16_t eq = pat_q(expected);
                if (i != ei || q != eq) {
                    if (first_error < 0) {
                        first_error = (int64_t)samples_checked;
                    }
                    error_count++;
                }
                samples_checked++;
                expected = (expected + 1) & (PAT_PERIOD - 1);

                if (cfg->integrity_max_errors == 0 && error_count > 0) {
                    stop_now = true;
                    break;
                }
                if (cfg->integrity_max_errors > 0 &&
                    error_count >= cfg->integrity_max_errors) {
                    stop_now = true;
                    break;
                }
            }
        }
        if (stop_now) {
            break;
        }
    }

    /* Ask TX to stop, then keep draining RX so TX never blocks during its
     * own teardown. */
    tx_stop = 1;
    while (tx_running && !g_stop_flag) {
        if (bladerf_sync_rx(dev, rxbuf, nsamp, NULL, STREAM_TIMEOUT_MS) != 0) {
            break;
        }
    }

    r->duration_s = util_monotonic_now() - start;
    r->samples_checked = samples_checked;
    r->error_count = error_count;
    r->ber = samples_checked > 0 ? (double)error_count / (double)samples_checked : 0.0;
    r->first_error_offset = first_error;
    r->alignment_offset = alignment_offset;

    if (rx_status == 0 && txw.status == 0 && locked) {
        if (cfg->integrity_max_errors == 0) {
            out->passed = (error_count == 0);
        } else {
            out->passed = (error_count < cfg->integrity_max_errors);
        }
    }

    snprintf(out->summary, sizeof(out->summary),
             "%llu samples checked — %llu errors (BER %.3e)",
             (unsigned long long)samples_checked, (unsigned long long)error_count,
             r->ber);

cleanup_rx:
    if (tx_started) {
        tx_stop = 1;
        pthread_join(tx_tid, NULL);
    }
    if (rx_enabled) {
        stream_enable(dev, false, cfg->channels_2x, false);
    }
cleanup_bufs:
    free(txbuf);
    free(rxbuf);
cleanup_loopback:
    stream_clear_loopback(dev);

    if (rc != 0 && out->summary[0] == '\0') {
        snprintf(out->summary, sizeof(out->summary), "setup error");
    }
    return rc;
}
