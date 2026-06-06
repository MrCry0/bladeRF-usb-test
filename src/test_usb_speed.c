/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file test_usb_speed.c
 * @brief usb-speed test: detect the USB speed tier and check it can sustain the
 *        bladeRF's maximum 16-bit sample rate (61.44 Msps).
 *
 * The gate is fixed at 61.44 Msps — the AD9361's top SC16Q11 rate — rather than
 * the configured --sample-rate, so the test answers "can this link carry a
 * full-rate bladeRF stream?" independent of how the other tests are configured.
 * Bandwidth fields are MB/s (megabytes/second); the practical ceiling is the
 * vendor-stated usable bandwidth after USB protocol overhead.
 */

#include <stdio.h>

#include "device.h"
#include "stream.h"
#include "tests.h"

/* Per-tier wire bandwidth (theoretical) and usable ceiling, in MB/s. */
#define SS_THEORETICAL_MBPS 625.0 /* 5 Gbit/s raw */
#define SS_PRACTICAL_MBPS 375.0   /* ~60% usable after USB overhead */
#define HS_THEORETICAL_MBPS 60.0  /* 480 Mbit/s raw */
#define HS_PRACTICAL_MBPS 45.0    /* usable after USB overhead */

/* Reference rate the link is gated against: the bladeRF's max 16-bit rate. */
#define USB_SPEED_TEST_RATE_SPS 61440000.0

int test_usb_speed_run(struct bladerf *dev, const struct test_config *cfg,
                       struct test_result *out) {
    struct usb_speed_result *r = &out->u.usb_speed;
    bladerf_dev_speed speed = bladerf_device_speed(dev);
    double channels = cfg->channels_2x ? 2.0 : 1.0;
    double required;

    out->ran = true;

    r->usb_speed = device_speed_str(speed);
    r->usb_speed_raw = (int)speed;

    switch (speed) {
    case BLADERF_DEVICE_SPEED_SUPER:
        r->theoretical_max_mbps = SS_THEORETICAL_MBPS;
        r->practical_ceiling_mbps = SS_PRACTICAL_MBPS;
        break;
    case BLADERF_DEVICE_SPEED_HIGH:
        r->theoretical_max_mbps = HS_THEORETICAL_MBPS;
        r->practical_ceiling_mbps = HS_PRACTICAL_MBPS;
        break;
    default:
        r->theoretical_max_mbps = 0.0;
        r->practical_ceiling_mbps = 0.0;
        break;
    }

    r->test_rate_msps = USB_SPEED_TEST_RATE_SPS / 1e6;
    required = (USB_SPEED_TEST_RATE_SPS * BUT_BYTES_PER_SAMPLE * channels) / 1e6;
    r->required_mbps_at_test_rate = required;
    r->sufficient = (r->practical_ceiling_mbps >= required);

    out->passed = r->sufficient;

    if (!r->sufficient) {
        /* Warn loudly — an insufficient link invalidates the streaming tests. */
        fprintf(stderr,
                "[WARN] USB link (%s, ceiling %.1f MB/s) cannot sustain %.1f MB/s "
                "required for %.2f Msps%s\n",
                r->usb_speed, r->practical_ceiling_mbps, required, r->test_rate_msps,
                cfg->channels_2x ? " (2ch)" : "");
    }

    snprintf(out->summary, sizeof(out->summary),
             "USB %s — %s for %.2f Msps (need %.1f MB/s, ceiling %.1f MB/s)", r->usb_speed,
             r->sufficient ? "sufficient" : "INSUFFICIENT", r->test_rate_msps, required,
             r->practical_ceiling_mbps);

    return 0;
}
