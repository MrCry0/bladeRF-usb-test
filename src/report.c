/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#include "report.h"

#include <string.h>

/* ANSI color helpers (only used when --color is passed). */
#define COL_GREEN "\033[32m"
#define COL_RED "\033[31m"
#define COL_RESET "\033[0m"

static void json_escape(FILE *out, const char *s) {
    fputc('"', out);
    if (s != NULL) {
        for (; *s != '\0'; s++) {
            unsigned char c = (unsigned char)*s;
            switch (c) {
            case '"':
                fputs("\\\"", out);
                break;
            case '\\':
                fputs("\\\\", out);
                break;
            case '\n':
                fputs("\\n", out);
                break;
            case '\r':
                fputs("\\r", out);
                break;
            case '\t':
                fputs("\\t", out);
                break;
            default:
                if (c < 0x20) {
                    fprintf(out, "\\u%04x", c);
                } else {
                    fputc((int)c, out);
                }
                break;
            }
        }
    }
    fputc('"', out);
}

static void json_bool(FILE *out, bool b) { fputs(b ? "true" : "false", out); }

/* --- Per-test JSON bodies -------------------------------------------------
 * Each writes the test-specific fields (no surrounding braces, no "test" key);
 * the dispatcher emits those. Every line ends with a trailing comma so the
 * shared "passed" field can close the object.
 */

static void json_usb_speed(FILE *out, const struct usb_speed_result *r) {
    fputs("      \"usb_speed\": ", out);
    json_escape(out, r->usb_speed);
    fprintf(out, ",\n      \"usb_speed_raw\": %d,\n", r->usb_speed_raw);
    fprintf(out, "      \"theoretical_max_mbytes_per_sec\": %.3f,\n", r->theoretical_max_mbps);
    fprintf(out, "      \"practical_ceiling_mbytes_per_sec\": %.3f,\n", r->practical_ceiling_mbps);
    fprintf(out, "      \"test_rate_msps\": %.3f,\n", r->test_rate_msps);
    fprintf(out, "      \"required_mbytes_per_sec_at_test_rate\": %.3f,\n",
            r->required_mbps_at_test_rate);
    fputs("      \"sufficient\": ", out);
    json_bool(out, r->sufficient);
    fputs(",\n", out);
}

static void json_throughput(FILE *out, const struct throughput_result *r) {
    fprintf(out, "      \"duration_s\": %.3f,\n", r->duration_s);
    fprintf(out, "      \"configured_sample_rate_sps\": %llu,\n",
            (unsigned long long)r->configured_sample_rate_sps);
    fprintf(out, "      \"tx_samples\": %llu,\n", (unsigned long long)r->tx_samples);
    fprintf(out, "      \"rx_samples\": %llu,\n", (unsigned long long)r->rx_samples);
    fprintf(out, "      \"tx_rate_msps\": %.4f,\n", r->tx_rate_msps);
    fprintf(out, "      \"rx_rate_msps\": %.4f,\n", r->rx_rate_msps);
    fprintf(out, "      \"tx_throughput_mbytes_per_sec\": %.4f,\n", r->tx_throughput_mbps);
    fprintf(out, "      \"rx_throughput_mbytes_per_sec\": %.4f,\n", r->rx_throughput_mbps);
    fprintf(out, "      \"tx_efficiency_pct\": %.2f,\n", r->tx_efficiency_pct);
    fprintf(out, "      \"rx_efficiency_pct\": %.2f,\n", r->rx_efficiency_pct);
}

static void json_integrity(FILE *out, const struct integrity_result *r) {
    fprintf(out, "      \"duration_s\": %.3f,\n", r->duration_s);
    fprintf(out, "      \"samples_checked\": %llu,\n", (unsigned long long)r->samples_checked);
    fprintf(out, "      \"error_count\": %llu,\n", (unsigned long long)r->error_count);
    fprintf(out, "      \"first_error_offset\": %lld,\n", (long long)r->first_error_offset);
    fprintf(out, "      \"ber\": %.6e,\n", r->ber);
    fprintf(out, "      \"alignment_offset\": %lld,\n", (long long)r->alignment_offset);
}

static void json_overruns(FILE *out, const struct overruns_result *r) {
    fprintf(out, "      \"duration_s\": %.3f,\n", r->duration_s);
    fprintf(out, "      \"rx_overrun_count\": %llu,\n", (unsigned long long)r->rx_overrun_count);
    fprintf(out, "      \"tx_underrun_count\": %llu,\n", (unsigned long long)r->tx_underrun_count);
    fprintf(out, "      \"rx_overrun_rate_per_sec\": %.4f,\n", r->rx_overrun_rate_per_sec);
    fprintf(out, "      \"tx_underrun_rate_per_sec\": %.4f,\n", r->tx_underrun_rate_per_sec);
    fprintf(out, "      \"first_rx_overrun_s\": %.4f,\n", r->first_rx_overrun_s);
    fprintf(out, "      \"first_tx_underrun_s\": %.4f,\n", r->first_tx_underrun_s);
}

static void json_jitter(FILE *out, const struct jitter_result *r) {
    fprintf(out, "      \"duration_s\": %.3f,\n", r->duration_s);
    fprintf(out, "      \"epoch_ms\": %.3f,\n", r->epoch_ms);
    fprintf(out, "      \"epoch_count\": %llu,\n", (unsigned long long)r->epoch_count);
    fprintf(out, "      \"mean_msps\": %.4f,\n", r->mean_msps);
    fprintf(out, "      \"stddev_msps\": %.4f,\n", r->stddev_msps);
    fprintf(out, "      \"min_msps\": %.4f,\n", r->min_msps);
    fprintf(out, "      \"max_msps\": %.4f,\n", r->max_msps);
    fprintf(out, "      \"peak_to_peak_msps\": %.4f,\n", r->peak_to_peak_msps);
    fprintf(out, "      \"cv_pct\": %.4f,\n", r->cv_pct);
    fprintf(out, "      \"p95_msps\": %.4f,\n", r->p95_msps);
    fprintf(out, "      \"p99_msps\": %.4f,\n", r->p99_msps);
    fprintf(out, "      \"max_cv_threshold_pct\": %.4f,\n", r->max_cv_threshold_pct);
}

static void json_latency(FILE *out, const struct latency_result *r) {
    fprintf(out, "      \"probe_count\": %llu,\n", (unsigned long long)r->probe_count);
    fprintf(out, "      \"warmup_probes\": %llu,\n", (unsigned long long)r->warmup_probes);
    fprintf(out, "      \"measured_probes\": %llu,\n", (unsigned long long)r->measured_probes);
    fprintf(out, "      \"buffer_size_samples\": %u,\n", r->buffer_size_samples);
    fprintf(out, "      \"mean_rtt_us\": %.4f,\n", r->mean_rtt_us);
    fprintf(out, "      \"stddev_rtt_us\": %.4f,\n", r->stddev_rtt_us);
    fprintf(out, "      \"min_rtt_us\": %.4f,\n", r->min_rtt_us);
    fprintf(out, "      \"max_rtt_us\": %.4f,\n", r->max_rtt_us);
    fprintf(out, "      \"p50_rtt_us\": %.4f,\n", r->p50_rtt_us);
    fprintf(out, "      \"p95_rtt_us\": %.4f,\n", r->p95_rtt_us);
    fprintf(out, "      \"p99_rtt_us\": %.4f,\n", r->p99_rtt_us);
    fprintf(out, "      \"max_mean_threshold_us\": %.4f,\n", r->max_mean_threshold_us);
}

static void json_tx_2x(FILE *out, const struct tx_2x_result *r) {
    fputs("      \"format\": ", out);
    json_escape(out, r->format);
    fputs(",\n      \"source\": ", out);
    json_escape(out, r->source);
    fprintf(out, ",\n      \"source_bytes\": %llu", (unsigned long long)r->source_bytes);
    fputs(",\n      \"loopback_mode\": \"BLADERF_LB_NONE\",\n", out);
    fputs("      \"supported\": ", out);
    json_bool(out, r->supported);
    fprintf(out, ",\n      \"duration_s\": %.3f,\n", r->duration_s);
    fprintf(out, "      \"sample_rate_sps\": %llu,\n", (unsigned long long)r->sample_rate_sps);
    fprintf(out, "      \"channels\": %u,\n", r->channels);
    fprintf(out, "      \"wire_bytes_per_sample\": %u,\n", r->wire_bytes_per_sample);
    fprintf(out, "      \"buffer_size_samples\": %u,\n", r->buffer_size_samples);
    fprintf(out, "      \"tx_samples\": %llu,\n", (unsigned long long)r->tx_samples);
    fprintf(out, "      \"tx_rate_msps\": %.4f,\n", r->tx_rate_msps);
    fprintf(out, "      \"tx_throughput_mbytes_per_sec\": %.4f,\n", r->tx_throughput_mbps);
    fprintf(out, "      \"required_mbytes_per_sec\": %.4f,\n", r->required_mbps);
    fprintf(out, "      \"rate_error_pct\": %.4f,\n", r->rate_error_pct);
    fprintf(out, "      \"tolerance_pct\": %.4f,\n", r->tolerance_pct);
}

static void json_one_result(FILE *out, const struct test_result *res) {
    fputs("    {\n", out);
    fputs("      \"test\": ", out);
    json_escape(out, res->name);
    fputs(",\n", out);

    switch (res->id) {
    case TEST_USB_SPEED:
        json_usb_speed(out, &res->u.usb_speed);
        break;
    case TEST_THROUGHPUT:
        json_throughput(out, &res->u.throughput);
        break;
    case TEST_INTEGRITY:
        json_integrity(out, &res->u.integrity);
        break;
    case TEST_OVERRUNS:
        json_overruns(out, &res->u.overruns);
        break;
    case TEST_JITTER:
        json_jitter(out, &res->u.jitter);
        break;
    case TEST_LATENCY:
        json_latency(out, &res->u.latency);
        break;
    case TEST_TX_2X_SC8:
    case TEST_TX_2X_PACKED:
    case TEST_TX_2X_SC12:
        json_tx_2x(out, &res->u.tx_2x);
        break;
    case TEST_COUNT:
    default:
        break;
    }

    fputs("      \"passed\": ", out);
    json_bool(out, res->passed);
    fputs("\n    }", out);
}

void report_write_json(FILE *out, const struct report *rep) {
    size_t i;

    fputs("{\n", out);
    fputs("  \"version\": ", out);
    json_escape(out, rep->version);
    fputs(",\n", out);

    /* device */
    fputs("  \"device\": {\n", out);
    fputs("    \"backend\": ", out);
    json_escape(out, rep->device.backend);
    fputs(",\n    \"serial\": ", out);
    json_escape(out, rep->device.serial);
    fprintf(out, ",\n    \"usb_bus\": %u,\n", rep->device.usb_bus);
    fprintf(out, "    \"usb_addr\": %u,\n", rep->device.usb_addr);
    fputs("    \"usb_speed\": ", out);
    json_escape(out, rep->device.usb_speed);
    fputs(",\n    \"fpga_loaded\": ", out);
    json_bool(out, rep->device.fpga_loaded);
    fputs(",\n    \"fpga_version\": ", out);
    json_escape(out, rep->device.fpga_version);
    fputs(",\n    \"fw_version\": ", out);
    json_escape(out, rep->device.fw_version);
    fputs(",\n    \"board\": ", out);
    json_escape(out, rep->device.board);
    fputs("\n  },\n", out);

    /* config */
    fputs("  \"config\": {\n", out);
    fprintf(out, "    \"sample_rate_sps\": %llu,\n", (unsigned long long)rep->config.sample_rate);
    fprintf(out, "    \"duration_s\": %.3f,\n", rep->config.duration_s);
    fprintf(out, "    \"num_transfers\": %u,\n", rep->config.num_transfers);
    fprintf(out, "    \"buffer_size\": %u,\n", rep->config.buffer_size);
    fputs("    \"loopback_mode\": \"BLADERF_LB_FIRMWARE\"\n", out);
    fputs("  },\n", out);

    /* results */
    fputs("  \"results\": [\n", out);
    for (i = 0; i < rep->result_count; i++) {
        json_one_result(out, &rep->results[i]);
        fputs(i + 1 < rep->result_count ? ",\n" : "\n", out);
    }
    fputs("  ],\n", out);

    /* summary */
    fputs("  \"summary\": {\n", out);
    fprintf(out, "    \"total_tests\": %u,\n", rep->total_tests);
    fprintf(out, "    \"passed\": %u,\n", rep->passed);
    fprintf(out, "    \"failed\": %u,\n", rep->failed);
    fputs("    \"overall_passed\": ", out);
    json_bool(out, rep->overall_passed);
    fputs("\n  }\n", out);

    fputs("}\n", out);
}

void report_write_header(FILE *out, const struct report *rep) {
    fprintf(out, "bladerf-usb-tester v%s\n", rep->version);
    fprintf(out, "Device: %s  Serial: %s  USB: %s\n\n", rep->device.board, rep->device.serial,
            rep->device.usb_speed);
    fflush(out);
}

void report_begin_test(FILE *out, const struct test_result *res) {
    /* Print the test name (the prefix) when the test starts, with no newline;
     * the tag and result are appended by report_finish_test() the moment the
     * test completes. Name-first avoids carriage-return tricks, so the output
     * is clean whether the stream is a terminal or a redirected file. */
    fprintf(out, "  %-13s ", res->name);
    fflush(out);
}

void report_finish_test(FILE *out, const struct test_result *res, bool color) {
    const char *pass_col = color ? COL_GREEN : "";
    const char *fail_col = color ? COL_RED : "";
    const char *reset = color ? COL_RESET : "";
    const char *tag;
    const char *col;

    /* A begun test ends as PASS, or FAIL for everything else — a failed
     * threshold, a fatal error, or a watchdog timeout. The summary text
     * distinguishes those cases. */
    if (res->ran && res->passed) {
        tag = "PASS";
        col = pass_col;
    } else {
        tag = "FAIL";
        col = fail_col;
    }

    fprintf(out, "[%s%s%s] %s\n", col, tag, reset, res->summary);
    fflush(out);
}

void report_write_summary(FILE *out, const struct report *rep) {
    fputc('\n', out);
    if (rep->overall_passed) {
        fprintf(out, "All %u tests passed.\n", rep->total_tests);
    } else {
        fprintf(out, "%u of %u tests failed.\n", rep->failed, rep->total_tests);
    }
    fflush(out);
}
