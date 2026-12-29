/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#pragma once

/**
 * @file stream_async.h
 * @brief Thin harness around libbladeRF's asynchronous stream API, shared by
 *        the streaming tests. One ::async_stream drives one direction.
 *
 * The async API (bladerf_init_stream / bladerf_stream / bladerf_deinit_stream)
 * is used instead of the synchronous API because firmware loopback requires TX
 * and RX to run concurrently, and the sync API's worker can wedge inside libusb
 * during teardown on overrun. The async callbacks return SHUTDOWN to stop, so
 * bladerf_stream() returns cleanly and the streamer thread joins without the
 * pthread_cancel hang seen on the sync path.
 *
 * Buffer-management idiom: each callback returns the buffer it was just handed
 * (`samples`). That buffer's transfer has just completed, so it is no longer in
 * flight and is safe to resubmit. This needs no in-flight bookkeeping.
 *
 * All functions log to stderr on failure and return the libbladeRF status code
 * (0 on success). None call exit().
 */

#include <pthread.h>
#include <stdbool.h>

#include <libbladeRF.h>

/** Default per-stream buffer count derived from the transfer count. */
unsigned int async_num_buffers(unsigned int num_transfers);

/**
 * Round a requested samples-per-buffer up to what the async API accepts.
 *
 * libbladeRF requires samples_per_buffer to be a positive multiple of 2048, so
 * this returns @p n rounded up to the nearest multiple of 2048 (minimum 2048).
 * Tests should use the returned value both for bladerf_init_stream() and for
 * any buffer-size they report.
 */
unsigned int async_round_buffer_size(unsigned int n);

/**
 * Round @p n up to a multiple of @p mult samples (minimum @p mult).
 *
 * For formats smaller than 4 bytes per sample on the wire, which need more than
 * 2048 samples to fill a whole USB buffer.
 */
unsigned int async_round_buffer_size_to(unsigned int n, unsigned int mult);

/**
 * Classify a bladerf_stream() return as acceptable for a completed test.
 *
 * Returns true for 0 and for BLADERF_ERR_TIMEOUT. The timeout case is a benign
 * firmware-loopback shutdown artifact: once one direction stops, the FX3 stops
 * echoing, so the other direction's remaining in-flight transfers never fill
 * and time out. Because the tests always stop on a deadline, any such timeout
 * happens while draining the pipeline at shutdown, not mid-measurement.
 */
bool async_status_ok(int status);

/** One direction's asynchronous stream plus its streamer thread. */
struct async_stream {
    struct bladerf *dev;
    struct bladerf_stream *stream;
    void **buffers; /**< Allocated by bladerf_init_stream. */
    bladerf_channel_layout layout;
    pthread_t thread;
    int status; /**< Result of bladerf_stream(). */
    bool inited;
    bool thread_started;
};

/**
 * Initialise one direction's async stream.
 *
 * @param[out]  as            Stream handle to populate.
 * @param[in]   dev           Device.
 * @param[in]   layout        Channel layout (TX/RX, x1/x2).
 * @param[in]   fmt           Sample format.
 * @param[in]   buffer_size   Samples per buffer.
 * @param[in]   num_buffers   Total buffers to allocate (>= num_transfers).
 * @param[in]   num_transfers In-flight transfer count.
 * @param[in]   cb            Stream callback.
 * @param[in]   user_data     Opaque pointer passed to @p cb.
 * @return 0 on success, negative libbladeRF status on failure.
 */
int async_stream_init(struct async_stream *as, struct bladerf *dev, bladerf_channel_layout layout,
                      bladerf_format fmt, unsigned int buffer_size, unsigned int num_buffers,
                      unsigned int num_transfers, bladerf_stream_cb cb, void *user_data);

/**
 * Launch the streamer thread, which calls bladerf_stream() (blocks until the
 * callback returns SHUTDOWN).
 *
 * @return 0 on success, -1 if the thread could not be created.
 */
int async_stream_start(struct async_stream *as);

/** Join the streamer thread. Safe if it was never started. */
void async_stream_join(struct async_stream *as);

/** Free stream resources. Safe if never initialised. */
void async_stream_deinit(struct async_stream *as);
