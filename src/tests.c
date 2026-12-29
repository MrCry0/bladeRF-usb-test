/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#include "tests.h"

#include <string.h>

/* Order must match the test_id enum so indexing by id works. */
static const struct test_descriptor k_tests[TEST_COUNT] = {
    [TEST_USB_SPEED] =
        {
            .id = TEST_USB_SPEED,
            .name = "usb-speed",
            .description = "Detect USB speed tier and check it can sustain the sample rate",
            .details = "  Measures:  the negotiated USB tier (SuperSpeed 3.0 vs High-Speed 2.0)\n"
                       "             and whether its usable bandwidth covers a full-rate stream.\n"
                       "  Method:    reads bladerf_device_speed(); compares the tier's practical\n"
                       "             ceiling (SS 375 MB/s, HS 45 MB/s) against the bandwidth a\n"
                       "             61.44 Msps 16-bit stream needs (61.44M x 4 B = 245.76 MB/s,\n"
                       "             doubled for 2-channel MIMO).\n"
                       "  Passes:    when the practical ceiling >= the required bandwidth.\n"
                       "  Result:    PASS means the link can carry a full-rate bladeRF stream.\n"
                       "             FAIL (e.g. a bladeRF on a USB 2.0 port) means the streaming\n"
                       "             tests are bandwidth-starved before they even begin.",
            .run = test_usb_speed_run,
        },
    [TEST_THROUGHPUT] =
        {
            .id = TEST_THROUGHPUT,
            .name = "throughput",
            .description = "Measure sustained TX/RX bandwidth over the run duration",
            .details = "  Measures:  the sample rate (Msps) and byte rate (MB/s) actually moved\n"
                       "             through the FX3 firmware loopback in each direction.\n"
                       "  Method:    runs concurrent async TX and RX streams for --duration and\n"
                       "             counts samples; rate = samples / elapsed, MB/s = Msps x 4.\n"
                       "  Passes:    when both TX and RX reach >= 90% of the configured sample\n"
                       "             rate.\n"
                       "  Result:    firmware loopback is USB-bound, not sample-rate paced, so on\n"
                       "             a healthy SuperSpeed link both directions run far above the\n"
                       "             configured rate (efficiency well over 100%); the MB/s figure\n"
                       "             is the real USB ceiling. Low MB/s points at a slow host\n"
                       "             controller, hub, or cable.",
            .run = test_throughput_run,
        },
    [TEST_INTEGRITY] =
        {
            .id = TEST_INTEGRITY,
            .name = "integrity",
            .description = "Verify TX data is received bit-perfect through loopback",
            .details = "  Measures:  whether every sample sent is received unaltered (bit error\n"
                       "             rate) through the pure-USB loopback path.\n"
                       "  Method:    TX emits a continuous self-describing counter pattern; RX\n"
                       "             locks onto it (alignment phase) then predicts and compares\n"
                       "             every sample, counting mismatches.\n"
                       "  Passes:    with zero errors (or below --integrity-max-errors).\n"
                       "  Result:    PASS means the USB link delivered data perfectly. Any error\n"
                       "             on this no-RF path indicates a genuine USB transport fault\n"
                       "             (marginal cable, failing port, or controller bug).",
            .run = test_integrity_run,
        },
    [TEST_OVERRUNS] =
        {
            .id = TEST_OVERRUNS,
            .name = "overruns",
            .description = "Count RX overruns / TX underruns under sustained load",
            .details =
                "  Measures:  how often the streaming pipeline loses sync under load --\n"
                "             RX overruns (host fell behind) and TX underruns (host starved\n"
                "             the transmitter).\n"
                "  Method:    streams TX and RX concurrently and counts the OVERRUN /\n"
                "             UNDERRUN flags libbladeRF reports per buffer, with the time\n"
                "             of the first event.\n"
                "  Passes:    with zero overruns and zero underruns over the run.\n"
                "  Result:    nonzero counts mean the host could not keep the pipeline fed/\n"
                "             drained -- typically CPU contention, scheduling, or a host\n"
                "             controller that cannot sustain the rate. This is the primary\n"
                "             field failure mode.",
            .run = test_overruns_run,
        },
    [TEST_JITTER] =
        {
            .id = TEST_JITTER,
            .name = "jitter",
            .description = "Measure per-epoch throughput variation (coefficient of variation)",
            .details = "  Measures:  the stability of throughput over time -- how much the rate\n"
                       "             wobbles from one short window to the next.\n"
                       "  Method:    streams continuously and samples the throughput each\n"
                       "             --jitter-epoch ms; reports mean, min/max, peak-to-peak, the\n"
                       "             p95/p99 percentiles, and the coefficient of variation\n"
                       "             (CV = stddev / mean).\n"
                       "  Passes:    when CV < --jitter-max-cv (default 5%).\n"
                       "  Result:    a low CV means smooth, predictable streaming. A high CV\n"
                       "             exposes scheduling jitter, IRQ storms, power management, or\n"
                       "             hub congestion even when average throughput looks fine.",
            .run = test_jitter_run,
        },
    [TEST_LATENCY] =
        {
            .id = TEST_LATENCY,
            .name = "latency",
            .description = "Measure USB round-trip latency with tagged probe bursts",
            .details =
                "  Measures:  the round-trip time for data to go host -> FX3 loopback ->\n"
                "             host, in microseconds.\n"
                "  Method:    tags each TX buffer with a sequence number + marker, records\n"
                "             the send time, matches it in the RX stream, and reports mean,\n"
                "             min/max, and p50/p95/p99 RTT over --latency-probes probes\n"
                "             (after discarding --latency-warmup).\n"
                "  Passes:    when mean RTT < --latency-max-mean-us (default 50 ms).\n"
                "  Result:    RTT includes the host transfer-queue depth (num_transfers x\n"
                "             buffer duration), so reduce --num-transfers / --buffer-size\n"
                "             for a lower floor. High RTT points at a slow host controller\n"
                "             or excessive buffering rather than the device.",
            .run = test_latency_run,
        },
    [TEST_TX_2X_SC8] =
        {
            .id = TEST_TX_2X_SC8,
            .name = "tx-2x-sc8",
            .description = "2-channel TX at 61.44 Msps, SC8 Q7 (transmits; only by name)",
            .details =
                "  Measures:  whether the host can feed both TX channels at 61.44 Msps each\n"
                "             in the 8-bit SC8 Q7 format (2 B/sample, 245.76 MB/s).\n"
                "  Method:    streams TX only, with loopback off, so the FPGA consumes\n"
                "             samples at the real sample rate; measures the rate at which\n"
                "             buffers complete. ENABLES BOTH TRANSMITTERS, sending zero\n"
                "             samples at minimum gain. Ignores --sample-rate.\n"
                "  Passes:    when the achieved rate is within 0.5% of 61.44 Msps.\n"
                "  Result:    a low rate means the host or USB link starved the\n"
                "             transmitter. A high rate means the FPGA is not reading the\n"
                "             stream as SC8. Needs a bladeRF 2.0 with FPGA v0.15.0+.",
            .opt_in = true,
            .run = test_tx_2x_sc8_run,
        },
    [TEST_TX_2X_PACKED] =
        {
            .id = TEST_TX_2X_PACKED,
            .name = "tx-2x-packed",
            .description = "2-channel TX at 61.44 Msps, SC16 Q11 packed (transmits; only by name)",
            .details =
                "  Measures:  whether the host can feed both TX channels at 61.44 Msps each\n"
                "             in the packed 12-bit format (3 B/sample, 368.64 MB/s).\n"
                "  Method:    same as tx-2x-sc8. libbladeRF packs the samples on the host,\n"
                "             so this also loads the CPU. ENABLES BOTH TRANSMITTERS,\n"
                "             sending zero samples at minimum gain. Ignores --sample-rate.\n"
                "  Passes:    when the achieved rate is within 0.5% of 61.44 Msps.\n"
                "  Result:    as for tx-2x-sc8, but close to the practical SuperSpeed\n"
                "             limit, so weaker host controllers may fail. Needs a bladeRF\n"
                "             2.0 with FPGA v0.16.0+ and a libbladeRF that supports\n"
                "             packed asynchronous streams.",
            .opt_in = true,
            .run = test_tx_2x_packed_run,
        },
    [TEST_TX_2X_SC12] =
        {
            .id = TEST_TX_2X_SC12,
            .name = "tx-2x-sc12",
            .description = "2-channel TX at 61.44 Msps, SC12 Q11 packed (transmits; only by name)",
            .details =
                "  Measures:  whether the host can feed both TX channels at 61.44 Msps each\n"
                "             in the 12-bit SC12 Q11 format (3 B/sample, 368.64 MB/s).\n"
                "  Method:    same as tx-2x-packed, but the buffers go to the device as they\n"
                "             are: neither this tool nor libbladeRF packs or unpacks\n"
                "             samples. ENABLES BOTH TRANSMITTERS,\n"
                "             at minimum gain. Sends zeros, or the packed samples in\n"
                "             --tx-2x-sc12-file. Ignores --sample-rate.\n"
                "  Passes:    when the achieved rate is within 0.5% of 61.44 Msps.\n"
                "  Result:    compare with tx-2x-packed: if only that one is too slow, the\n"
                "             sample conversion is the limit; if both are, the host\n"
                "             controller, the USB link or the board is. Needs a bladeRF\n"
                "             2.0 with FPGA v0.16.0+ and a libbladeRF that has the\n"
                "             SC12 Q11 packed format.",
            .opt_in = true,
            .run = test_tx_2x_sc12_run,
        },
};

const struct test_descriptor *tests_table(void) { return k_tests; }

const struct test_descriptor *tests_find_by_name(const char *name) {
    size_t i;

    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < TEST_COUNT; i++) {
        if (strcmp(k_tests[i].name, name) == 0) {
            return &k_tests[i];
        }
    }
    return NULL;
}
