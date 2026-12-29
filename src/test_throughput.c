/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file test_throughput.c
 * @brief throughput test: measure sustained TX and RX sample rates through
 *        BLADERF_LB_FIRMWARE loopback over the configured duration.
 *
 * Uses the asynchronous stream API. TX and RX each run their own stream on
 * their own thread; the per-direction callbacks count samples and return the
 * buffer they were handed (resubmitting it). The main thread waits out the
 * duration, sets a shared stop flag, and joins — the callbacks then return
 * SHUTDOWN and bladerf_stream() unwinds cleanly, avoiding the sync-API
 * teardown wedge.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "stream_async.h"
#include "tests.h"
#include "util.h"

#define TX_PATTERN_A 0x1234
#define TX_PATTERN_B 0x5678

#define THROUGHPUT_PASS_EFFICIENCY 90.0

struct tp_state {
    volatile sig_atomic_t *stop;
    uint64_t samples; /* counted in the callback */
    bool tx;
    /* TX only: own buffer pool. On TX callbacks `samples` is the just-sent
     * buffer and is NULL on the initial calls, so TX must supply buffers from
     * the pool rather than echo `samples` back. */
    void **buffers;
    size_t nbuf;
    size_t idx;
};

static void *tp_callback(struct bladerf *dev, struct bladerf_stream *stream,
                         struct bladerf_metadata *meta, void *samples, size_t num_samples,
                         void *user_data) {
    struct tp_state *st = user_data;

    (void)dev;
    (void)stream;
    (void)meta;

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    st->samples += num_samples;

    if (!st->tx) {
        return samples; /* RX: resubmit the just-filled buffer */
    }

    /* TX: take the next pool buffer, fill it, submit it. */
    {
        int16_t *buf = st->buffers[st->idx];
        size_t i;
        st->idx = (st->idx + 1) % st->nbuf;
        for (i = 0; i < 2 * num_samples; i++) {
            buf[i] = (i & 1) ? (int16_t)TX_PATTERN_B : (int16_t)TX_PATTERN_A;
        }
        return buf;
    }
}

int test_throughput_run(struct bladerf *dev, const struct test_config *cfg,
                        struct test_result *out) {
    struct throughput_result *r = &out->u.throughput;
    volatile sig_atomic_t stop = 0;
    struct tp_state tx_st = {0};
    struct tp_state rx_st = {0};
    struct async_stream tx = {0};
    struct async_stream rx = {0};
    unsigned int nbuf = async_num_buffers(cfg->num_transfers);
    unsigned int bufsz = async_round_buffer_size(cfg->buffer_size);
    double cfg_msps = (double)cfg->sample_rate / 1e6;
    double start;
    double elapsed;
    bladerf_gain saved_gain[STREAM_MAX_CHANNELS] = {0};
    bool tx_enabled = false;
    bool rx_enabled = false;
    int rc = 0;
    int status;

    out->ran = true;
    out->passed = false;

    tx_st.stop = rx_st.stop = &stop;
    tx_st.tx = true;
    rx_st.tx = false;
    tx_st.nbuf = nbuf;

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, false, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    if (async_stream_init(&rx, dev, stream_layout(false, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, tp_callback, &rx_st) != 0 ||
        async_stream_init(&tx, dev, stream_layout(true, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, tp_callback, &tx_st) != 0) {
        rc = -1;
        goto cleanup_streams;
    }
    tx_st.buffers = tx.buffers; /* pool allocated by bladerf_init_stream */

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

    start = util_monotonic_now();
    if (async_stream_start(&rx) != 0 || async_stream_start(&tx) != 0) {
        rc = -1;
        stop = 1;
        async_stream_join(&tx);
        async_stream_join(&rx);
        goto cleanup_modules;
    }

    util_sleep_interruptible(cfg->duration_s);
    stop = 1;

    async_stream_join(&tx);
    async_stream_join(&rx);
    elapsed = util_monotonic_now() - start;

    r->duration_s = cfg->duration_s;
    r->configured_sample_rate_sps = cfg->sample_rate;
    r->tx_samples = tx_st.samples;
    r->rx_samples = rx_st.samples;
    r->tx_rate_msps = elapsed > 0 ? (double)tx_st.samples / elapsed / 1e6 : 0.0;
    r->rx_rate_msps = elapsed > 0 ? (double)rx_st.samples / elapsed / 1e6 : 0.0;
    r->tx_throughput_mbps = r->tx_rate_msps * BUT_BYTES_PER_SAMPLE;
    r->rx_throughput_mbps = r->rx_rate_msps * BUT_BYTES_PER_SAMPLE;
    r->tx_efficiency_pct = cfg_msps > 0 ? r->tx_rate_msps / cfg_msps * 100.0 : 0.0;
    r->rx_efficiency_pct = cfg_msps > 0 ? r->rx_rate_msps / cfg_msps * 100.0 : 0.0;

    if (async_status_ok(tx.status) && async_status_ok(rx.status) &&
        r->tx_efficiency_pct >= THROUGHPUT_PASS_EFFICIENCY &&
        r->rx_efficiency_pct >= THROUGHPUT_PASS_EFFICIENCY) {
        out->passed = true;
    }

    snprintf(out->summary, sizeof(out->summary),
             "TX %.3f Msps / %.1f MB/s (%.1f%%)  RX %.3f Msps / %.1f MB/s (%.1f%%)",
             r->tx_rate_msps, r->tx_throughput_mbps, r->tx_efficiency_pct, r->rx_rate_msps,
             r->rx_throughput_mbps, r->rx_efficiency_pct);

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

    if (rc != 0 && out->summary[0] == '\0') {
        snprintf(out->summary, sizeof(out->summary), "setup error");
    }
    return rc;
}
