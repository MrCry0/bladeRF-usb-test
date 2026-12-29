/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file test_integrity.c
 * @brief integrity test: verify TX data is received bit-perfect through
 *        BLADERF_LB_FIRMWARE.
 *
 * Uses the asynchronous stream API. The TX callback fills each buffer with a
 * continuous, self-describing counter pattern: for absolute sample index k,
 *   i = k & 0x7FF, q = (k >> 11) & 0x7FF
 * Both stay within the SC16Q11 range (-2048..2047) and the low 22 bits of k are
 * recoverable from a single sample, so the receiver can lock onto the stream
 * without storing the TX buffer.
 *
 * The RX callback runs an alignment phase on each buffer until it finds a
 * position whose reconstructed counter is self-consistent across a short run,
 * then predicts and compares every subsequent sample. The initial buffers that
 * libbladeRF submits before the first TX callback contain no pattern; the
 * alignment scan simply skips them (the alignment window is at most one buffer).
 *
 * Note: verification treats the stream as flat SC16Q11, which is exact for
 * SISO. MIMO (--channels-2x) channel interleaving is not separately validated.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "stream_async.h"
#include "tests.h"
#include "util.h"

#define PAT_MASK 0x7FFu
#define PAT_PERIOD 0x400000u /* 2^22 */
#define ALIGN_RUN 8u         /* samples to confirm a candidate lock */

static inline int16_t pat_i(uint32_t k) { return (int16_t)(k & PAT_MASK); }
static inline int16_t pat_q(uint32_t k) { return (int16_t)((k >> 11) & PAT_MASK); }

struct integ_tx {
    volatile sig_atomic_t *stop;
    void **buffers;
    size_t nbuf;
    size_t idx;
    uint32_t counter; /* continuous across buffers */
};

struct integ_rx {
    volatile sig_atomic_t *stop;
    const struct test_config *cfg;
    bool locked;
    uint32_t expected;
    uint64_t samples_checked;
    uint64_t error_count;
    int64_t first_error;      /* -1 until first error */
    int64_t alignment_offset; /* -1 until locked */
};

static void *integ_tx_cb(struct bladerf *dev, struct bladerf_stream *stream,
                         struct bladerf_metadata *meta, void *samples, size_t num_samples,
                         void *user_data) {
    struct integ_tx *st = user_data;
    int16_t *buf;
    size_t j;
    uint32_t k;

    (void)dev;
    (void)stream;
    (void)meta;
    (void)samples;

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    buf = st->buffers[st->idx];
    st->idx = (st->idx + 1) % st->nbuf;

    k = st->counter;
    for (j = 0; j < num_samples; j++) {
        buf[2 * j] = pat_i(k);
        buf[2 * j + 1] = pat_q(k);
        k = (k + 1) & (PAT_PERIOD - 1);
    }
    st->counter = k;
    return buf;
}

/* Confirm a run of `run` samples from flat index p matches base counter c. */
static bool verify_run(const int16_t *buf, unsigned int p, unsigned int run, uint32_t c) {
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

static bool integ_should_stop(const struct integ_rx *st) {
    if (st->cfg->integrity_max_errors == 0) {
        return st->error_count > 0;
    }
    return st->error_count >= st->cfg->integrity_max_errors;
}

static void *integ_rx_cb(struct bladerf *dev, struct bladerf_stream *stream,
                         struct bladerf_metadata *meta, void *samples, size_t num_samples,
                         void *user_data) {
    struct integ_rx *st = user_data;
    const int16_t *buf = samples;
    unsigned int p;

    (void)dev;
    (void)stream;
    (void)meta;

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    for (p = 0; p < num_samples; p++) {
        int16_t i = (int16_t)(buf[2 * p] & PAT_MASK);
        int16_t q = (int16_t)(buf[2 * p + 1] & PAT_MASK);

        if (!st->locked) {
            uint32_t c = (uint32_t)i | ((uint32_t)q << 11);
            unsigned int remain = (unsigned int)num_samples - p;
            unsigned int run = remain < ALIGN_RUN ? remain : ALIGN_RUN;
            if (run >= 2 && verify_run(buf, p, run, c)) {
                st->locked = true;
                st->alignment_offset = (int64_t)p;
                st->expected = c;
            } else {
                continue;
            }
        }

        if (i != pat_i(st->expected) || q != pat_q(st->expected)) {
            if (st->first_error < 0) {
                st->first_error = (int64_t)st->samples_checked;
            }
            st->error_count++;
        }
        st->samples_checked++;
        st->expected = (st->expected + 1) & (PAT_PERIOD - 1);

        if (integ_should_stop(st)) {
            *st->stop = 1;
            return BLADERF_STREAM_SHUTDOWN;
        }
    }

    return samples;
}

int test_integrity_run(struct bladerf *dev, const struct test_config *cfg,
                       struct test_result *out) {
    struct integrity_result *r = &out->u.integrity;
    volatile sig_atomic_t stop = 0;
    struct integ_tx tx_st = {0};
    struct integ_rx rx_st = {0};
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
    tx_st.nbuf = nbuf;
    rx_st.cfg = cfg;
    rx_st.first_error = -1;
    rx_st.alignment_offset = -1;

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, false, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    if (async_stream_init(&rx, dev, stream_layout(false, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, integ_rx_cb, &rx_st) != 0 ||
        async_stream_init(&tx, dev, stream_layout(true, cfg->channels_2x), BLADERF_FORMAT_SC16_Q11,
                          bufsz, nbuf, cfg->num_transfers, integ_tx_cb, &tx_st) != 0) {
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

    r->duration_s = util_monotonic_now() - start;
    r->samples_checked = rx_st.samples_checked;
    r->error_count = rx_st.error_count;
    r->first_error_offset = rx_st.first_error;
    r->ber =
        rx_st.samples_checked > 0 ? (double)rx_st.error_count / (double)rx_st.samples_checked : 0.0;
    r->alignment_offset = rx_st.alignment_offset;

    if (async_status_ok(tx.status) && async_status_ok(rx.status) && rx_st.locked) {
        if (cfg->integrity_max_errors == 0) {
            out->passed = (rx_st.error_count == 0);
        } else {
            out->passed = (rx_st.error_count < cfg->integrity_max_errors);
        }
    }

    snprintf(out->summary, sizeof(out->summary), "%llu samples checked — %llu errors (BER %.3e)",
             (unsigned long long)rx_st.samples_checked, (unsigned long long)rx_st.error_count,
             r->ber);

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
