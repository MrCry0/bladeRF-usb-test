#pragma once

/**
 * @file stream.h
 * @brief Thin wrappers around the libbladeRF synchronous-streaming setup that
 *        every streaming test shares: loopback selection, sample-rate setup,
 *        sync-stream configuration, and module enable/disable.
 *
 * All functions log to stderr on failure (format
 * "[ERROR] <call>: <bladerf_strerror>") and return the libbladeRF status code
 * (0 on success, negative on error). None call exit().
 */

#include <stdbool.h>

#include <libbladeRF.h>

#include "tests.h"

/** Default per-call stream timeout (ms). */
#define STREAM_TIMEOUT_MS 5000u

/** Return the channel layout for a direction given the SISO/MIMO config. */
bladerf_channel_layout stream_layout(bool tx, bool channels_2x);

/** Select BLADERF_LB_FIRMWARE loopback. */
int stream_set_loopback_firmware(struct bladerf *dev);

/** Restore BLADERF_LB_NONE (best-effort cleanup). */
int stream_clear_loopback(struct bladerf *dev);

/**
 * Set the sample rate on the channel(s) of one direction.
 *
 * @param[in]   dev          Device.
 * @param[in]   tx           True for TX channels, false for RX.
 * @param[in]   channels_2x  Also configure channel 1 (MIMO).
 * @param[in]   rate         Requested rate (sps).
 */
int stream_set_sample_rate(struct bladerf *dev, bool tx, bool channels_2x,
                           bladerf_sample_rate rate);

/**
 * Configure a synchronous stream for one direction.
 *
 * num_buffers is derived as max(4, num_transfers * 2).
 *
 * @param[in]   dev            Device.
 * @param[in]   layout         Channel layout (see stream_layout()).
 * @param[in]   fmt            Sample format.
 * @param[in]   buffer_size    Samples per transfer buffer.
 * @param[in]   num_transfers  In-flight transfer count.
 */
int stream_config(struct bladerf *dev, bladerf_channel_layout layout,
                  bladerf_format fmt, unsigned int buffer_size,
                  unsigned int num_transfers);

/**
 * Enable or disable the channel(s) of one direction.
 *
 * @param[in]   dev          Device.
 * @param[in]   tx           True for TX, false for RX.
 * @param[in]   channels_2x  Also toggle channel 1 (MIMO).
 * @param[in]   enable       Enable when true, disable when false.
 */
int stream_enable(struct bladerf *dev, bool tx, bool channels_2x, bool enable);
