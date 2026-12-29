/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file test_jitter.c
 * @brief jitter test: measure variation in sustained throughput across short
 *        epochs to expose USB scheduling jitter, IRQ storms, and hub congestion.
 *
 * Uses the asynchronous stream API. A continuous TX stream (drained by a
 * concurrent RX stream so the loopback FIFO never stalls) runs for the whole
 * duration. The TX callback accumulates a shared atomic sample counter. The
 * main thread samples that counter at each epoch boundary (--jitter-epoch ms)
 * and computes that epoch's throughput as (delta samples / delta time). The
 * coefficient of variation across epochs is the jitter metric.
 *
 * This is a cleaner measure than timing isolated bursts: it observes the real,
 * continuously streaming pipeline, which is where USB scheduling jitter shows.
 */

#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "stream_async.h"
#include "tests.h"
#include "util.h"

struct jit_tx {
    volatile sig_atomic_t *stop;
    atomic_uint_fast64_t *samples; /* shared with the main thread */
    void **buffers;
    size_t nbuf;
    size_t idx;
};

struct jit_rx {
    volatile sig_atomic_t *stop;
};

static void *jit_tx_cb(struct bladerf *dev, struct bladerf_stream *stream,
                       struct bladerf_metadata *meta, void *samples, size_t num_samples,
                       void *user_data) {
    struct jit_tx *st = user_data;
    void *buf;

    (void)dev;
    (void)stream;
    (void)meta;
    (void)samples;

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }
    buf = st->buffers[st->idx];
    st->idx = (st->idx + 1) % st->nbuf;
    atomic_fetch_add_explicit(st->samples, num_samples, memory_order_relaxed);
    return buf;
}

static void *jit_rx_cb(struct bladerf *dev, struct bladerf_stream *stream,
                       struct bladerf_metadata *meta, void *samples, size_t num_samples,
                       void *user_data) {
    struct jit_rx *st = user_data;

    (void)dev;
    (void)stream;
    (void)meta;
    (void)num_samples;

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }
    return samples; /* drain */
}

int test_jitter_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out) {
    struct jitter_result *r = &out->u.jitter;
    volatile sig_atomic_t stop = 0;
    atomic_uint_fast64_t samples = 0;
    struct jit_tx tx_st = {0};
    struct jit_rx rx_st = {0};
    struct async_stream tx = {0};
    struct async_stream rx = {0};
    unsigned int nbuf = async_num_buffers(cfg->num_transfers);
    unsigned int bufsz = async_round_buffer_size(cfg->buffer_size);
    double epoch_s = cfg->jitter_epoch_ms / 1000.0;
    uint64_t epoch_count = (uint64_t)(cfg->duration_s / epoch_s);
    double *tp = NULL;
    double *sorted = NULL;
    uint64_t collected = 0;
    bladerf_gain saved_gain[STREAM_MAX_CHANNELS] = {0};
    bool tx_enabled = false;
    bool rx_enabled = false;
    double prev_t;
    uint64_t prev_n;
    int rc = 0;
    int status;
    uint64_t e;

    out->ran = true;
    out->passed = false;

    if (epoch_count < 1) {
        epoch_count = 1;
    }

    tx_st.stop = rx_st.stop = &stop;
    tx_st.samples = &samples;
    tx_st.nbuf = nbuf;

    tp = util_calloc_checked((size_t)epoch_count, sizeof(double));
    sorted = util_calloc_checked((size_t)epoch_count, sizeof(double));
    if (tp == NULL || sorted == NULL) {
        rc = -1;
        goto cleanup_bufs;
    }

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, false, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    if (async_stream_init(&rx, dev, stream_layout(false, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, jit_rx_cb, &rx_st) != 0 ||
        async_stream_init(&tx, dev, stream_layout(true, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, jit_tx_cb, &tx_st) != 0) {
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

    /* Sample the counter at each epoch boundary. */
    prev_t = util_monotonic_now();
    prev_n = atomic_load_explicit(&samples, memory_order_relaxed);
    for (e = 0; e < epoch_count && !g_stop_flag; e++) {
        double now_t;
        uint64_t now_n;
        double dt;

        util_sleep_interruptible(epoch_s);
        now_t = util_monotonic_now();
        now_n = atomic_load_explicit(&samples, memory_order_relaxed);
        dt = now_t - prev_t;
        tp[collected] = dt > 0 ? (double)(now_n - prev_n) / dt / 1e6 : 0.0;
        collected++;
        prev_t = now_t;
        prev_n = now_n;
    }

    stop = 1;
    async_stream_join(&tx);
    async_stream_join(&rx);

    if (collected == 0 || !async_status_ok(tx.status) || !async_status_ok(rx.status)) {
        snprintf(out->summary, sizeof(out->summary), "no epochs measured");
        goto cleanup_modules;
    }

    {
        double mean;
        double stddev;
        double lo;
        double hi;

        util_stats(tp, collected, &mean, &stddev, &lo, &hi);
        memcpy(sorted, tp, collected * sizeof(double));
        util_sort_doubles(sorted, collected);

        r->duration_s = cfg->duration_s;
        r->epoch_ms = cfg->jitter_epoch_ms;
        r->epoch_count = collected;
        r->mean_msps = mean;
        r->stddev_msps = stddev;
        r->min_msps = lo;
        r->max_msps = hi;
        r->peak_to_peak_msps = hi - lo;
        r->cv_pct = mean > 0 ? (stddev / mean) * 100.0 : 0.0;
        r->p95_msps = util_percentile_sorted(sorted, collected, 95.0);
        r->p99_msps = util_percentile_sorted(sorted, collected, 99.0);
        r->max_cv_threshold_pct = cfg->jitter_max_cv;

        out->passed = (r->cv_pct < cfg->jitter_max_cv);

        snprintf(out->summary, sizeof(out->summary),
                 "CV %.2f%% (threshold %.1f%%)  delta %.3f Msps p-p", r->cv_pct, cfg->jitter_max_cv,
                 r->peak_to_peak_msps);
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
    free(tp);
    free(sorted);

    if (rc != 0 && out->summary[0] == '\0') {
        snprintf(out->summary, sizeof(out->summary), "setup error");
    }
    return rc;
}
