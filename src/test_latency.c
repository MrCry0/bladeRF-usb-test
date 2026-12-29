/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file test_latency.c
 * @brief latency test: USB round-trip latency through BLADERF_LB_FIRMWARE.
 *
 * Uses the asynchronous stream API with a small buffer size
 * (--latency-buffer-size) to minimise buffering delay. Every TX buffer begins
 * with a probe header: two samples encoding a 32-bit sequence number followed
 * by a fixed 0xA5A5/0xA5A5 marker; the rest of the buffer is zero filler. When
 * the TX callback emits sequence N it records t_tx[N] from CLOCK_MONOTONIC. The
 * RX callback scans each received buffer for the marker, recovers N, and records
 * the round-trip time t_rx - t_tx[N]. The first --latency-warmup matches are
 * discarded (pipeline fill); collection stops after --latency-probes matches.
 *
 * RF/FPGA timestamps are intentionally not used: firmware loopback never passes
 * through the FPGA timestamp engine. The measured RTT includes libbladeRF's
 * host-side transfer-queue depth (num_transfers x buffer duration); see
 * docs/tests.md. The send-time table is written by the TX callback and read by
 * the RX callback only after the probe has physically round-tripped the USB
 * link, so the value is stable by the time it is read.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "stream_async.h"
#include "tests.h"
#include "util.h"

#define LAT_MARKER ((int16_t)0xA5A5)
#define LAT_RING 4096u      /* outstanding-probe send-time ring (pow2) */
#define LAT_WAIT_CAP_S 20.0 /* main-thread cap; watchdog backs this up */

struct lat_tx {
    volatile sig_atomic_t *stop;
    void **buffers;
    size_t nbuf;
    size_t idx;
    uint32_t seq;          /* next sequence number */
    volatile double *t_tx; /* LAT_RING send times, keyed by seq % LAT_RING */
};

struct lat_rx {
    volatile sig_atomic_t *stop;
    const volatile double *t_tx;
    double *rtt_us;  /* collected RTTs (size = probes) */
    uint64_t target; /* warmup + probes */
    uint64_t warmup;
    uint64_t matched;  /* total markers matched (incl. warmup) */
    uint64_t measured; /* stored RTTs */
};

static void *lat_tx_cb(struct bladerf *dev, struct bladerf_stream *stream,
                       struct bladerf_metadata *meta, void *samples, size_t num_samples,
                       void *user_data) {
    struct lat_tx *st = user_data;
    int16_t *buf;
    uint32_t seq;

    (void)dev;
    (void)stream;
    (void)meta;
    (void)samples;

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    buf = st->buffers[st->idx];
    st->idx = (st->idx + 1) % st->nbuf;

    seq = st->seq++;
    /* zero the buffer, then stamp the probe header at the front */
    memset(buf, 0, num_samples * 2 * sizeof(int16_t));
    buf[0] = (int16_t)(seq & 0xFFFF);
    buf[1] = (int16_t)((seq >> 16) & 0xFFFF);
    buf[2] = LAT_MARKER;
    buf[3] = LAT_MARKER;

    st->t_tx[seq % LAT_RING] = util_monotonic_now();
    return buf;
}

static void *lat_rx_cb(struct bladerf *dev, struct bladerf_stream *stream,
                       struct bladerf_metadata *meta, void *samples, size_t num_samples,
                       void *user_data) {
    struct lat_rx *st = user_data;
    const int16_t *buf = samples;
    double t_rx;
    unsigned int p;

    (void)dev;
    (void)stream;
    (void)meta;

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    t_rx = util_monotonic_now();

    /* Scan for the marker at sample p+1; the seq is then at sample p. */
    for (p = 0; p + 2 <= num_samples; p++) {
        if (buf[2 * (p + 1)] == LAT_MARKER && buf[2 * (p + 1) + 1] == LAT_MARKER) {
            uint32_t seq =
                (uint32_t)(uint16_t)buf[2 * p] | ((uint32_t)(uint16_t)buf[2 * p + 1] << 16);
            double t0 = st->t_tx[seq % LAT_RING];

            if (t0 > 0.0 && t_rx >= t0) {
                if (st->matched >= st->warmup && st->measured < st->target - st->warmup) {
                    st->rtt_us[st->measured++] = (t_rx - t0) * 1e6;
                }
                st->matched++;
                if (st->measured >= st->target - st->warmup) {
                    *st->stop = 1;
                    return BLADERF_STREAM_SHUTDOWN;
                }
            }
        }
    }

    return samples;
}

int test_latency_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out) {
    struct latency_result *r = &out->u.latency;
    volatile sig_atomic_t stop = 0;
    struct lat_tx tx_st = {0};
    struct lat_rx rx_st = {0};
    struct async_stream tx = {0};
    struct async_stream rx = {0};
    unsigned int bufsz = async_round_buffer_size(cfg->latency_buffer_size);
    unsigned int nbuf = async_num_buffers(cfg->num_transfers);
    volatile double *t_tx = NULL;
    double *rtt_us = NULL;
    double *sorted = NULL;
    double floor_s;
    double warn_s;
    double wait_start;
    bladerf_gain saved_gain[STREAM_MAX_CHANNELS] = {0};
    bool tx_enabled = false;
    bool rx_enabled = false;
    int rc = 0;
    int status;

    out->ran = true;
    out->passed = false;

    /* Warn when the transfer-queue depth dominates the measurement floor. */
    floor_s = (double)cfg->num_transfers * (double)bufsz / (double)cfg->sample_rate;
    warn_s = 0.5 * cfg->latency_max_mean_us / 1e6;
    if (floor_s > warn_s) {
        fprintf(stderr,
                "[WARN] transfer-queue floor ~%.1f ms (num_transfers=%u x "
                "latency_buffer_size=%u / %u sps) is high relative to the %.1f ms "
                "threshold; reduce --num-transfers or --latency-buffer-size for a "
                "lower RTT floor\n",
                floor_s * 1e3, cfg->num_transfers, bufsz, cfg->sample_rate,
                cfg->latency_max_mean_us / 1e3);
    }

    t_tx = util_calloc_checked(LAT_RING, sizeof(double));
    rtt_us = util_calloc_checked(cfg->latency_probes, sizeof(double));
    sorted = util_calloc_checked(cfg->latency_probes, sizeof(double));
    if (t_tx == NULL || rtt_us == NULL || sorted == NULL) {
        rc = -1;
        goto cleanup_bufs;
    }

    tx_st.stop = rx_st.stop = &stop;
    tx_st.t_tx = t_tx;
    tx_st.nbuf = nbuf;
    rx_st.t_tx = t_tx;
    rx_st.rtt_us = rtt_us;
    rx_st.warmup = cfg->latency_warmup;
    rx_st.target = (uint64_t)cfg->latency_probes + cfg->latency_warmup;

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, false, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    if (async_stream_init(&rx, dev, stream_layout(false, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, lat_rx_cb, &rx_st) != 0 ||
        async_stream_init(&tx, dev, stream_layout(true, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, lat_tx_cb, &tx_st) != 0) {
        rc = -1;
        goto cleanup_streams;
    }
    tx_st.buffers = tx.buffers;

    if ((status = stream_enable(dev, false, cfg->channels_2x, true)) != 0) {
        rc = -1;
        goto cleanup_streams;
    }
    rx_enabled = true;
    if ((status = stream_tx_gain_min(dev, cfg->channels_2x, saved_gain)) != 0) {
        rc = -1;
        goto cleanup_modules;
    }
    tx_enabled = true; /* set first: a failed enable may leave a channel on */
    if ((status = stream_enable(dev, true, cfg->channels_2x, true)) != 0) {
        rc = -1;
        goto cleanup_modules;
    }

    if (async_stream_start(&rx) != 0 || async_stream_start(&tx) != 0) {
        rc = -1;
        stop = 1;
        async_stream_join(&tx);
        async_stream_join(&rx);
        goto cleanup_modules;
    }

    /* Wait until enough probes collected (RX sets stop), capped as a backstop. */
    wait_start = util_monotonic_now();
    while (!stop && !g_stop_flag && (util_monotonic_now() - wait_start) < LAT_WAIT_CAP_S) {
        util_sleep_interruptible(0.02);
    }
    stop = 1;

    async_stream_join(&tx);
    async_stream_join(&rx);

    r->probe_count = cfg->latency_probes;
    r->warmup_probes = cfg->latency_warmup;
    r->measured_probes = rx_st.measured;
    r->buffer_size_samples = bufsz;
    r->max_mean_threshold_us = cfg->latency_max_mean_us;

    if (rx_st.measured > 0 && async_status_ok(tx.status) && async_status_ok(rx.status)) {
        double mean;
        double stddev;
        double lo;
        double hi;

        util_stats(rtt_us, rx_st.measured, &mean, &stddev, &lo, &hi);
        memcpy(sorted, rtt_us, rx_st.measured * sizeof(double));
        util_sort_doubles(sorted, rx_st.measured);

        r->mean_rtt_us = mean;
        r->stddev_rtt_us = stddev;
        r->min_rtt_us = lo;
        r->max_rtt_us = hi;
        r->p50_rtt_us = util_percentile_sorted(sorted, rx_st.measured, 50.0);
        r->p95_rtt_us = util_percentile_sorted(sorted, rx_st.measured, 95.0);
        r->p99_rtt_us = util_percentile_sorted(sorted, rx_st.measured, 99.0);

        out->passed = (mean < cfg->latency_max_mean_us);

        snprintf(out->summary, sizeof(out->summary), "mean RTT %.0f us  p99 %.0f us (%llu probes)",
                 r->mean_rtt_us, r->p99_rtt_us, (unsigned long long)rx_st.measured);
    } else {
        snprintf(out->summary, sizeof(out->summary), "no probes measured");
    }

cleanup_modules:
    if (tx_enabled) {
        stream_enable(dev, true, cfg->channels_2x, false);
        stream_tx_gain_restore(dev, cfg->channels_2x, saved_gain);
    }
    if (rx_enabled) {
        stream_enable(dev, false, cfg->channels_2x, false);
    }
cleanup_streams:
    async_stream_deinit(&tx);
    async_stream_deinit(&rx);
cleanup_loopback:
    stream_clear_loopback(dev);
cleanup_bufs:
    free((void *)t_tx);
    free(rtt_us);
    free(sorted);

    if (rc != 0 && out->summary[0] == '\0') {
        snprintf(out->summary, sizeof(out->summary), "setup error");
    }
    return rc;
}
