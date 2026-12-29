/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file test_tx_2x.c
 * @brief tx-2x-sc8, tx-2x-packed and tx-2x-sc12 tests: 2-channel TX at
 *        61.44 Msps per channel using the SC8 Q7, packed SC16 Q11 and packed
 *        SC12 Q11 sample formats.
 *
 * Unlike the other streaming tests these run TX only, with loopback disabled.
 * Firmware loopback never reaches the FPGA, so it is neither paced by the
 * sample clock nor affected by the sample format. With loopback off the FPGA
 * consumes samples at exactly the configured rate, so the rate at which
 * buffers complete tells whether the host kept the transmitter fed.
 *
 * libbladeRF does not report underruns to async callbacks for formats without
 * metadata, so the measured rate is the only starvation indicator. The check is
 * two-sided: a rate above nominal means the FPGA is not unpacking the stream as
 * the requested format.
 *
 * The transmitters are enabled, so the samples are zero, unless the user
 * supplies a file for tx-2x-sc12, and the TX gain is at its minimum.
 */

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "stream.h"
#include "stream_async.h"
#include "tests.h"
#include "util.h"

#define TX2X_CHANNELS 2u
#define TX2X_SAMPLE_RATE 61440000u
#define TX2X_TOLERANCE_PCT 0.5

/* Samples per buffer must fill whole 8192-byte USB buffers. 8192 samples is the
 * smallest count that does so for both 2 and 3 bytes per sample. */
#define TX2X_BUFFER_MULTIPLE 8192u

/* Most of a sample file to hold in memory. */
#define TX2X_FILE_MAX_BYTES ((size_t)1 << 30)

/** Static properties of one sample format under test. */
struct tx2x_format {
    const char *name;
    bool available; /* the libbladeRF headers we were built with define it */
    bladerf_format format;
    unsigned int wire_bytes; /* bytes per sample on the USB link */
    unsigned int fpga_major; /* first FPGA version supporting the format */
    unsigned int fpga_minor;
};

static const struct tx2x_format k_sc8 = {
    .name = "SC8_Q7",
#if LIBBLADERF_API_VERSION >= 0x02050000
    .available = true,
    .format = BLADERF_FORMAT_SC8_Q7,
#endif
    .wire_bytes = 2,
    .fpga_major = 0,
    .fpga_minor = 15,
};

static const struct tx2x_format k_packed = {
    .name = "SC16_Q11_PACKED",
#if LIBBLADERF_API_VERSION >= 0x02060000
    .available = true,
    .format = BLADERF_FORMAT_SC16_Q11_PACKED,
#endif
    .wire_bytes = 3,
    .fpga_major = 0,
    .fpga_minor = 16,
};

/* Same bytes on the wire as k_packed, but the stream buffers hold those bytes
 * directly: neither this program nor libbladeRF packs or unpacks samples. */
static const struct tx2x_format k_sc12 = {
    .name = "SC12_Q11_PACKED",
#ifdef HAVE_BLADERF_SC12_Q11_PACKED
    .available = true,
    .format = BLADERF_FORMAT_SC12_Q11_PACKED,
#endif
    .wire_bytes = 3,
    .fpga_major = 0,
    .fpga_minor = 16,
};

struct tx2x_state {
    volatile sig_atomic_t *stop;
    void **buffers;
    size_t nbuf;
    size_t idx;
    uint64_t completed; /* buffers the device has accepted */
    double first_s;     /* completion time of the first buffer */
    double last_s;      /* completion time of the latest buffer */
};

static void *tx2x_callback(struct bladerf *dev, struct bladerf_stream *stream,
                           struct bladerf_metadata *meta, void *samples, size_t num_samples,
                           void *user_data) {
    struct tx2x_state *st = user_data;
    void *buf;

    (void)dev;
    (void)stream;
    (void)meta;
    (void)num_samples;

    /* samples is NULL while the initial transfers are being queued. */
    if (samples != NULL) {
        st->last_s = util_monotonic_now();
        if (st->completed == 0) {
            st->first_s = st->last_s;
        }
        st->completed++;
    }

    if (*st->stop) {
        return BLADERF_STREAM_SHUTDOWN;
    }

    /* The pool is never modified here: it holds the zeros libbladeRF allocated
     * it with, or the contents of the sample file. */
    buf = st->buffers[st->idx];
    st->idx = (st->idx + 1) % st->nbuf;
    return buf;
}

/* Check that the board and FPGA can run the format. On failure the reason is
 * written to the summary. The FPGA version matters because libbladeRF does not
 * check it for SC16_Q11_PACKED. */
static bool tx2x_supported(struct bladerf *dev, const struct tx2x_format *fmt,
                           struct test_result *out) {
    struct bladerf_version ver;
    const char *board = bladerf_get_board_name(dev);
    int status;

    if (!fmt->available) {
        snprintf(out->summary, sizeof(out->summary),
                 "unsupported: built against a libbladeRF without %s", fmt->name);
        return false;
    }
    if (board == NULL || strcmp(board, "bladerf2") != 0) {
        snprintf(out->summary, sizeof(out->summary), "unsupported: requires a bladeRF 2.0");
        return false;
    }

    status = bladerf_fpga_version(dev, &ver);
    if (status != 0) {
        snprintf(out->summary, sizeof(out->summary), "cannot read FPGA version: %s",
                 bladerf_strerror(status));
        return false;
    }
    if (ver.major < fmt->fpga_major ||
        (ver.major == fmt->fpga_major && ver.minor < fmt->fpga_minor)) {
        snprintf(out->summary, sizeof(out->summary),
                 "unsupported: %s needs FPGA v%u.%u.0 or later, device has v%u.%u.%u", fmt->name,
                 fmt->fpga_major, fmt->fpga_minor, ver.major, ver.minor, ver.patch);
        return false;
    }
    return true;
}

/* Open a sample file and work out how many whole stream buffers of it to use.
 * On failure the reason is written to the summary and NULL is returned. */
static FILE *tx2x_file_open(const char *path, size_t buffer_bytes, double needed_bytes,
                            size_t *file_buffers, struct test_result *out) {
    struct stat sb;
    size_t max_bytes = TX2X_FILE_MAX_BYTES;
    size_t size;
    FILE *f = fopen(path, "rb");

    if (f == NULL || fstat(fileno(f), &sb) != 0) {
        snprintf(out->summary, sizeof(out->summary), "cannot open sample file: %s",
                 strerror(errno));
        goto fail;
    }
    if (!S_ISREG(sb.st_mode)) {
        snprintf(out->summary, sizeof(out->summary), "sample file is not a regular file");
        goto fail;
    }
    if ((uintmax_t)sb.st_size < buffer_bytes) {
        snprintf(out->summary, sizeof(out->summary),
                 "sample file is too short: %ju bytes, one stream buffer is %zu",
                 (uintmax_t)sb.st_size, buffer_bytes);
        goto fail;
    }

    if (needed_bytes < (double)max_bytes) {
        max_bytes = (size_t)needed_bytes + buffer_bytes;
    }
    size = (uintmax_t)sb.st_size < max_bytes ? (size_t)sb.st_size : max_bytes;
    *file_buffers = size / buffer_bytes;
    if (*file_buffers == 0) {
        *file_buffers = 1;
    }
    return f;

fail:
    if (f != NULL) {
        fclose(f);
    }
    return NULL;
}

/* Read the file into the stream buffers as is. If the pool is larger than the
 * file, repeat the file, so that cycling through the pool loops it. */
static bool tx2x_file_load(FILE *f, void **buffers, size_t nbuf, size_t file_buffers,
                           size_t buffer_bytes) {
    size_t i;

    for (i = 0; i < nbuf; i++) {
        if (i >= file_buffers) {
            memcpy(buffers[i], buffers[i - file_buffers], buffer_bytes);
        } else if (fread(buffers[i], 1, buffer_bytes, f) != buffer_bytes) {
            return false;
        }
    }
    return true;
}

/* path: file with samples in the wire format, or NULL to send zeros. Only valid
 * for formats that libbladeRF passes through unchanged. */
static int tx2x_run(struct bladerf *dev, const struct test_config *cfg,
                    const struct tx2x_format *fmt, const char *path, struct test_result *out) {
    struct tx_2x_result *r = &out->u.tx_2x;
    volatile sig_atomic_t stop = 0;
    struct tx2x_state st = {0};
    struct async_stream tx = {0};
    bladerf_gain saved_gain[STREAM_MAX_CHANNELS] = {0};
    FILE *file = NULL;
    size_t file_buffers = 0;
    size_t buffer_bytes;
    double elapsed;
    int status;
    int rc = 0;

    out->ran = true;
    out->passed = false;
    out->summary[0] = '\0';

    r->format = fmt->name;
    r->duration_s = cfg->duration_s;
    r->sample_rate_sps = TX2X_SAMPLE_RATE;
    r->channels = TX2X_CHANNELS;
    r->wire_bytes_per_sample = fmt->wire_bytes;
    r->buffer_size_samples =
        async_round_buffer_size_to(cfg->tx_2x_buffer_size, TX2X_BUFFER_MULTIPLE);
    r->required_mbps = (double)TX2X_SAMPLE_RATE * TX2X_CHANNELS * fmt->wire_bytes / 1e6;

    r->source = path != NULL ? path : "zeros";

    r->supported = tx2x_supported(dev, fmt, out);
    if (!r->supported) {
        return 0;
    }

    st.stop = &stop;
    st.nbuf = async_num_buffers(cfg->num_transfers);
    buffer_bytes = (size_t)r->buffer_size_samples * fmt->wire_bytes;

    if (path != NULL) {
        file = tx2x_file_open(path, buffer_bytes, cfg->duration_s * r->required_mbps * 1e6,
                              &file_buffers, out);
        if (file == NULL) {
            return 0;
        }
        r->source_bytes = (uint64_t)file_buffers * buffer_bytes;
        /* A whole number of repetitions, for a seamless loop. */
        st.nbuf = (st.nbuf + file_buffers - 1) / file_buffers * file_buffers;
    }

    if (stream_clear_loopback(dev) != 0 ||
        stream_set_sample_rate(dev, true, true, TX2X_SAMPLE_RATE) != 0) {
        rc = -1;
        goto cleanup_file;
    }

    /* The stream must be initialised before the channels are enabled: that is
     * when libbladeRF switches the FPGA to the requested format. */
    status =
        async_stream_init(&tx, dev, stream_layout(true, true), fmt->format, r->buffer_size_samples,
                          (unsigned int)st.nbuf, cfg->num_transfers, tx2x_callback, &st);
    if (status == BLADERF_ERR_UNSUPPORTED) {
        r->supported = false;
        snprintf(out->summary, sizeof(out->summary),
                 "unsupported: this libbladeRF has no async %s streaming", fmt->name);
        goto cleanup_file;
    }
    if (status != 0) {
        rc = -1;
        goto cleanup_file;
    }
    st.buffers = tx.buffers;

    if (file != NULL && !tx2x_file_load(file, st.buffers, st.nbuf, file_buffers, buffer_bytes)) {
        snprintf(out->summary, sizeof(out->summary), "cannot read the sample file");
        goto cleanup_stream;
    }

    /* Before enabling, so that the channels never transmit at a higher gain. */
    if (stream_tx_gain_min(dev, true, saved_gain) != 0) {
        rc = -1;
        goto cleanup_stream;
    }

    if (stream_enable(dev, true, true, true) != 0 || async_stream_start(&tx) != 0) {
        rc = -1;
        goto cleanup_modules;
    }

    util_sleep_interruptible(cfg->duration_s);
    stop = 1;
    async_stream_join(&tx);

    /* Measure between the first and the last completion. This leaves out the
     * stream start-up and shutdown. */
    elapsed = st.last_s - st.first_s;
    if (st.completed > 1 && elapsed > 0.0) {
        r->tx_samples = (st.completed - 1) * r->buffer_size_samples;
        r->tx_rate_msps = (double)r->tx_samples / TX2X_CHANNELS / elapsed / 1e6;
    }
    r->tx_throughput_mbps = r->tx_rate_msps * TX2X_CHANNELS * fmt->wire_bytes;
    r->rate_error_pct = (r->tx_rate_msps * 1e6 / TX2X_SAMPLE_RATE - 1.0) * 100.0;
    r->tolerance_pct = TX2X_TOLERANCE_PCT;

    /* No async_status_ok() here: the FPGA keeps draining the stream during
     * shutdown, so a timeout is a real failure. */
    if (tx.status != 0) {
        snprintf(out->summary, sizeof(out->summary), "%s: stream error: %s", fmt->name,
                 bladerf_strerror(tx.status));
    } else {
        out->passed = fabs(r->rate_error_pct) <= TX2X_TOLERANCE_PCT;
        snprintf(out->summary, sizeof(out->summary),
                 "%s 2x %.3f Msps / %.1f MB/s (%+.2f%% vs 2x %.2f Msps, limit +/-%.1f%%)",
                 fmt->name, r->tx_rate_msps, r->tx_throughput_mbps, r->rate_error_pct,
                 TX2X_SAMPLE_RATE / 1e6, TX2X_TOLERANCE_PCT);
    }

cleanup_modules:
    /* Also after a failed enable, which may have left one channel on. */
    stream_enable(dev, true, true, false);
    stream_tx_gain_restore(dev, true, saved_gain);
cleanup_stream:
    async_stream_deinit(&tx);
cleanup_file:
    if (file != NULL) {
        fclose(file);
    }
    return rc;
}

int test_tx_2x_sc8_run(struct bladerf *dev, const struct test_config *cfg,
                       struct test_result *out) {
    return tx2x_run(dev, cfg, &k_sc8, NULL, out);
}

int test_tx_2x_packed_run(struct bladerf *dev, const struct test_config *cfg,
                          struct test_result *out) {
    return tx2x_run(dev, cfg, &k_packed, NULL, out);
}

int test_tx_2x_sc12_run(struct bladerf *dev, const struct test_config *cfg,
                        struct test_result *out) {
    return tx2x_run(dev, cfg, &k_sc12, cfg->tx_2x_sc12_file, out);
}
