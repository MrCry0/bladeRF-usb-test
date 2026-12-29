/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file test_overruns.c
 * @brief overruns test: count RX overruns and TX underruns under sustained load.
 *
 * Uses the asynchronous stream API. Like the libbladeRF reference loopback
 * test, each callback inspects meta->status for BLADERF_META_STATUS_OVERRUN
 * (RX) and BLADERF_META_STATUS_UNDERRUN (TX) and counts events, recording the
 * time of the first event per direction. TX and RX run on their own threads;
 * the main thread waits out the duration, sets a shared stop flag, and joins.
 *
 * With async draining the loopback FIFO keeps up, so a healthy link reports
 * zero events; a host that cannot sustain the load shows up as nonzero counts.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "stream_async.h"
#include "tests.h"
#include "util.h"

struct ov_state {
    volatile sig_atomic_t *stop;
    bool tx;
    double start;
    uint64_t events;
    double first_event_s; /* -1.0 until the first event */
    /* TX only: own buffer pool (see throughput for the rationale). */
    void **buffers;
    size_t nbuf;
    size_t idx;
};

static void *ov_callback(struct bladerf *dev, struct bladerf_stream *stream,
                         struct bladerf_metadata *meta, void *samples, size_t num_samples,
                         void *user_data) {
    struct ov_state *st = user_data;
    uint32_t flag = st->tx ? BLADERF_META_STATUS_UNDERRUN : BLADERF_META_STATUS_OVERRUN;

    (void)dev;
    (void)stream;
    (void)num_samples;

    if (meta != NULL && (meta->status & flag)) {
        if (st->first_event_s < 0.0) {
            st->first_event_s = util_monotonic_now() - st->start;
        }
        st->events++;
    }

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    if (!st->tx) {
        return samples;
    }

    {
        void *buf = st->buffers[st->idx];
        st->idx = (st->idx + 1) % st->nbuf;
        return buf; /* content irrelevant for this test */
    }
}

int test_overruns_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out) {
    struct overruns_result *r = &out->u.overruns;
    volatile sig_atomic_t stop = 0;
    struct ov_state tx_st = {0};
    struct ov_state rx_st = {0};
    struct async_stream tx = {0};
    struct async_stream rx = {0};
    unsigned int nbuf = async_num_buffers(cfg->num_transfers);
    unsigned int bufsz = async_round_buffer_size(cfg->buffer_size);
    double start;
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
    tx_st.first_event_s = rx_st.first_event_s = -1.0;

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, false, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    if (async_stream_init(&rx, dev, stream_layout(false, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, ov_callback, &rx_st) != 0 ||
        async_stream_init(&tx, dev, stream_layout(true, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, ov_callback, &tx_st) != 0) {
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

    start = util_monotonic_now();
    tx_st.start = rx_st.start = start;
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

    r->duration_s = cfg->duration_s;
    r->rx_overrun_count = rx_st.events;
    r->tx_underrun_count = tx_st.events;
    r->rx_overrun_rate_per_sec = cfg->duration_s > 0 ? (double)rx_st.events / cfg->duration_s : 0.0;
    r->tx_underrun_rate_per_sec =
        cfg->duration_s > 0 ? (double)tx_st.events / cfg->duration_s : 0.0;
    r->first_rx_overrun_s = rx_st.first_event_s;
    r->first_tx_underrun_s = tx_st.first_event_s;

    if (async_status_ok(tx.status) && async_status_ok(rx.status) && rx_st.events == 0 &&
        tx_st.events == 0) {
        out->passed = true;
    }

    snprintf(out->summary, sizeof(out->summary), "%llu RX overruns / %llu TX underruns in %.1f s",
             (unsigned long long)rx_st.events, (unsigned long long)tx_st.events, cfg->duration_s);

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
