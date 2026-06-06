/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#pragma once

/**
 * @file device.h
 * @brief Device discovery, opening, validation, and identity reporting.
 *
 * The tool requires a device that (a) is present, (b) has its FPGA configured,
 * and (c) supports BLADERF_LB_FIRMWARE loopback. device_open_selected()
 * enforces (a); device_validate() enforces (b) and (c).
 */

#include <stdbool.h>
#include <stdint.h>

#include <libbladeRF.h>

/** How the user asked us to pick a device. */
enum device_select_mode {
    DEVICE_SELECT_FIRST = 0, /**< First available device. */
    DEVICE_SELECT_SERIAL,    /**< Match by serial string. */
    DEVICE_SELECT_INSTANCE,  /**< Match by instance index. */
};

/** Device selection request, built from the CLI. */
struct device_selector {
    enum device_select_mode mode;
    const char *serial;    /**< Valid when mode == DEVICE_SELECT_SERIAL. */
    unsigned int instance; /**< Valid when mode == DEVICE_SELECT_INSTANCE. */
};

/** Snapshot of device identity for the report header / JSON "device" object. */
struct device_info {
    char backend[32];
    char serial[64];
    uint8_t usb_bus;
    uint8_t usb_addr;
    const char *usb_speed; /**< "SuperSpeed" / "HighSpeed" / "Unknown". */
    int usb_speed_raw;     /**< Raw bladerf_dev_speed value. */
    bool fpga_loaded;
    char fpga_version[32];
    char fw_version[32];
    char board[64];
};

/**
 * Open the device matching @p sel.
 *
 * Prints a clear diagnostic to stderr on failure (including "No device found"
 * when nothing is attached). Does not call exit().
 *
 * @param[in]   sel   Selection request.
 * @param[out]  dev   Receives the opened handle on success.
 * @return 0 on success; BLADERF_ERR_* (negative) on failure.
 */
int device_open_selected(const struct device_selector *sel, struct bladerf **dev);

/**
 * Verify the device is usable for loopback testing.
 *
 * Checks that the FPGA is configured and that BLADERF_LB_FIRMWARE is supported.
 * On failure prints an actionable message to stderr (e.g. how to load the FPGA).
 *
 * @param[in]   dev   Opened device.
 * @return 0 if usable; negative if not (caller should exit with code 2).
 */
int device_validate(struct bladerf *dev);

/**
 * Populate a ::device_info snapshot for reporting. Best-effort: fields that
 * cannot be queried are left as empty strings or "Unknown".
 *
 * @param[in]   dev    Opened device.
 * @param[out]  info   Receives identity fields.
 * @return 0 always (individual query failures are tolerated).
 */
int device_query_info(struct bladerf *dev, struct device_info *info);

/** Map a bladerf_dev_speed to a stable display string. */
const char *device_speed_str(bladerf_dev_speed speed);
