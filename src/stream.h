/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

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
 * Enable or disable the channel(s) of one direction.
 *
 * @param[in]   dev          Device.
 * @param[in]   tx           True for TX, false for RX.
 * @param[in]   channels_2x  Also toggle channel 1 (MIMO).
 * @param[in]   enable       Enable when true, disable when false.
 */
int stream_enable(struct bladerf *dev, bool tx, bool channels_2x, bool enable);
