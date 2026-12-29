/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#include "stream.h"

#include <math.h>
#include <stdio.h>

bladerf_channel_layout stream_layout(bool tx, bool channels_2x) {
    if (tx) {
        return channels_2x ? BLADERF_TX_X2 : BLADERF_TX_X1;
    }
    return channels_2x ? BLADERF_RX_X2 : BLADERF_RX_X1;
}

int stream_set_loopback_firmware(struct bladerf *dev) {
    int status = bladerf_set_loopback(dev, BLADERF_LB_FIRMWARE);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_set_loopback(FIRMWARE): %s\n", bladerf_strerror(status));
    }
    return status;
}

int stream_clear_loopback(struct bladerf *dev) {
    int status = bladerf_set_loopback(dev, BLADERF_LB_NONE);
    if (status != 0) {
        fprintf(stderr, "[WARN] bladerf_set_loopback(NONE): %s\n", bladerf_strerror(status));
    }
    return status;
}

int stream_set_sample_rate(struct bladerf *dev, bool tx, bool channels_2x,
                           bladerf_sample_rate rate) {
    bladerf_channel ch0 = tx ? BLADERF_CHANNEL_TX(0) : BLADERF_CHANNEL_RX(0);
    int status;

    status = bladerf_set_sample_rate(dev, ch0, rate, NULL);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_set_sample_rate: %s\n", bladerf_strerror(status));
        return status;
    }

    if (channels_2x) {
        bladerf_channel ch1 = tx ? BLADERF_CHANNEL_TX(1) : BLADERF_CHANNEL_RX(1);
        status = bladerf_set_sample_rate(dev, ch1, rate, NULL);
        if (status != 0) {
            fprintf(stderr, "[ERROR] bladerf_set_sample_rate(ch1): %s\n", bladerf_strerror(status));
            return status;
        }
    }

    return 0;
}

int stream_enable(struct bladerf *dev, bool tx, bool channels_2x, bool enable) {
    bladerf_channel ch0 = tx ? BLADERF_CHANNEL_TX(0) : BLADERF_CHANNEL_RX(0);
    int status;

    status = bladerf_enable_module(dev, ch0, enable);
    if (status != 0) {
        fprintf(stderr, "[ERROR] bladerf_enable_module: %s\n", bladerf_strerror(status));
        return status;
    }

    if (channels_2x) {
        bladerf_channel ch1 = tx ? BLADERF_CHANNEL_TX(1) : BLADERF_CHANNEL_RX(1);
        status = bladerf_enable_module(dev, ch1, enable);
        if (status != 0) {
            fprintf(stderr, "[ERROR] bladerf_enable_module(ch1): %s\n", bladerf_strerror(status));
            return status;
        }
    }

    return 0;
}

int stream_tx_gain_min(struct bladerf *dev, bool channels_2x,
                       bladerf_gain saved[STREAM_MAX_CHANNELS]) {
    unsigned int n = channels_2x ? 2 : 1;
    unsigned int i;

    for (i = 0; i < n; i++) {
        const struct bladerf_range *range = NULL;
        int status = bladerf_get_gain(dev, BLADERF_CHANNEL_TX(i), &saved[i]);

        if (status == 0) {
            status = bladerf_get_gain_range(dev, BLADERF_CHANNEL_TX(i), &range);
        }
        /* Gain is in whole dB but the range may start at a fraction (-23.75 dB),
         * so round up into the range. Rounding down asks the RFIC for more
         * attenuation than it has, which bladerf_set_gain() accepts while the
         * channel is off, and bladerf_enable_module() then fails on. */
        if (status == 0) {
            status = bladerf_set_gain(dev, BLADERF_CHANNEL_TX(i),
                                      (bladerf_gain)ceil((double)range->min * range->scale));
        }
        if (status != 0) {
            fprintf(stderr, "[ERROR] set minimum gain on TX%u: %s\n", i + 1,
                    bladerf_strerror(status));
            return status;
        }
    }
    return 0;
}

void stream_tx_gain_restore(struct bladerf *dev, bool channels_2x,
                            const bladerf_gain saved[STREAM_MAX_CHANNELS]) {
    unsigned int n = channels_2x ? 2 : 1;
    unsigned int i;

    for (i = 0; i < n; i++) {
        int status = bladerf_set_gain(dev, BLADERF_CHANNEL_TX(i), saved[i]);
        if (status != 0) {
            fprintf(stderr, "[WARN] restore gain on TX%u: %s\n", i + 1, bladerf_strerror(status));
        }
    }
}
