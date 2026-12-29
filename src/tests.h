/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#pragma once

/**
 * @file tests.h
 * @brief Test identifiers, shared run configuration, per-test result structs,
 *        and the dispatch table. Each test is implemented in its own
 *        translation unit (test_<name>.c) and produces one ::test_result.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <libbladeRF.h>

/** Bytes per SC16Q11 sample: two int16 (I, Q). */
#define BUT_BYTES_PER_SAMPLE 4

/** Ordered list of all tests. ::TEST_COUNT is the array bound, not a test. */
typedef enum {
    TEST_USB_SPEED = 0,
    TEST_THROUGHPUT,
    TEST_INTEGRITY,
    TEST_OVERRUNS,
    TEST_JITTER,
    TEST_LATENCY,
    TEST_TX_2X_SC8,
    TEST_TX_2X_PACKED,
    TEST_TX_2X_SC12,
    TEST_COUNT
} test_id;

/**
 * Shared configuration for a test run, populated from the CLI. A single
 * instance is built in main() and passed by const pointer to every test.
 */
struct test_config {
    bladerf_sample_rate sample_rate; /**< Configured sample rate (sps). */
    double duration_s;               /**< Per-test run time (seconds). */
    unsigned int num_transfers;      /**< libbladeRF async transfer count. */
    unsigned int buffer_size;        /**< Samples per transfer buffer. */
    bool channels_2x;                /**< MIMO (x2) instead of SISO (x1). */

    /* integrity */
    unsigned int integrity_max_errors; /**< Stop/threshold; 0 = stop on first. */

    /* jitter */
    double jitter_epoch_ms; /**< Measurement epoch length (ms). */
    double jitter_max_cv;   /**< Pass threshold: coefficient of variation (%). */

    /* latency */
    unsigned int latency_buffer_size; /**< Probe burst size (samples). */
    unsigned int latency_probes;      /**< Number of probes. */
    unsigned int latency_warmup;      /**< Warmup probes discarded from stats. */
    double latency_max_mean_us;       /**< Pass threshold: mean RTT (us). */

    /* tx-2x-* */
    unsigned int tx_2x_buffer_size; /**< Samples per buffer, both channels. */
    const char *tx_2x_sc12_file;    /**< Packed samples to send, or NULL for zeros. */
};

/* --- Per-test result payloads --------------------------------------------- */

struct usb_speed_result {
    const char *usb_speed;             /**< "SuperSpeed" / "HighSpeed" / "Unknown". */
    int usb_speed_raw;                 /**< Raw bladerf_dev_speed enum value. */
    double theoretical_max_mbps;       /**< Raw wire bandwidth ceiling (MB/s). */
    double practical_ceiling_mbps;     /**< 60% usable ceiling (MB/s). */
    double test_rate_msps;             /**< Reference rate gated against (Msps). */
    double required_mbps_at_test_rate; /**< MB/s needed at the reference rate. */
    bool sufficient;                   /**< Practical ceiling >= required. */
};

struct throughput_result {
    double duration_s;
    uint64_t configured_sample_rate_sps;
    uint64_t tx_samples;
    uint64_t rx_samples;
    double tx_rate_msps;
    double rx_rate_msps;
    double tx_throughput_mbps;
    double rx_throughput_mbps;
    double tx_efficiency_pct;
    double rx_efficiency_pct;
};

struct integrity_result {
    double duration_s;
    uint64_t samples_checked;
    uint64_t error_count;
    int64_t first_error_offset; /**< -1 if none. */
    double ber;                 /**< errors / samples_checked. */
    int64_t alignment_offset;   /**< Samples skipped to align; -1 if unaligned. */
};

struct overruns_result {
    double duration_s;
    uint64_t rx_overrun_count;
    uint64_t tx_underrun_count;
    double rx_overrun_rate_per_sec;
    double tx_underrun_rate_per_sec;
    double first_rx_overrun_s;  /**< -1.0 if none. */
    double first_tx_underrun_s; /**< -1.0 if none. */
};

struct jitter_result {
    double duration_s;
    double epoch_ms;
    uint64_t epoch_count;
    double mean_msps;
    double stddev_msps;
    double min_msps;
    double max_msps;
    double peak_to_peak_msps;
    double cv_pct;
    double p95_msps;
    double p99_msps;
    double max_cv_threshold_pct;
};

struct latency_result {
    uint64_t probe_count;
    uint64_t warmup_probes;
    uint64_t measured_probes;
    unsigned int buffer_size_samples;
    double mean_rtt_us;
    double stddev_rtt_us;
    double min_rtt_us;
    double max_rtt_us;
    double p50_rtt_us;
    double p95_rtt_us;
    double p99_rtt_us;
    double max_mean_threshold_us;
};

/** Shared by the tx-2x-* tests. */
struct tx_2x_result {
    const char *format;    /**< Sample format name. */
    const char *source;    /**< "zeros" or the sample file path. */
    uint64_t source_bytes; /**< Bytes of the sample file used, 0 for zeros. */
    bool supported;        /**< False if the device or library lacks the format. */
    double duration_s;
    uint64_t sample_rate_sps; /**< Nominal rate per channel. */
    unsigned int channels;
    unsigned int wire_bytes_per_sample;
    unsigned int buffer_size_samples;
    uint64_t tx_samples;       /**< Samples measured, all channels. */
    double tx_rate_msps;       /**< Achieved rate per channel. */
    double tx_throughput_mbps; /**< Wire rate, all channels (MB/s). */
    double required_mbps;      /**< Wire rate at the nominal rate (MB/s). */
    double rate_error_pct;     /**< Achieved vs nominal rate. */
    double tolerance_pct;      /**< Pass threshold for |rate_error_pct|. */
};

/**
 * Result of running a single test. @c ran distinguishes "did not run" from
 * "ran and failed"; @c summary holds a one-line human-readable description for
 * the @c --report output.
 */
struct test_result {
    test_id id;
    const char *name; /**< ID string used with --tests. */
    bool ran;
    bool passed;
    char summary[160];
    union {
        struct usb_speed_result usb_speed;
        struct throughput_result throughput;
        struct integrity_result integrity;
        struct overruns_result overruns;
        struct jitter_result jitter;
        struct latency_result latency;
        struct tx_2x_result tx_2x;
    } u;
};

/** Test entry-point signature.
 *
 * Runs one test against an already-opened, loopback-capable device.
 *
 * @param[in]   dev   Opened bladeRF handle.
 * @param[in]   cfg   Shared run configuration.
 * @param[out]  out   Result payload; @c out->ran and @c out->passed are set.
 * @return 0 if the test executed (check @c out->passed for pass/fail),
 *         negative on a fatal/unrecoverable error that should abort the run.
 */
typedef int (*test_run_fn)(struct bladerf *dev, const struct test_config *cfg,
                           struct test_result *out);

/** Static metadata describing one test. */
struct test_descriptor {
    test_id id;
    const char *name;        /**< ID string for --tests and JSON "test" field. */
    const char *description; /**< Short human description (for --help). */
    const char *details;     /**< Multi-line explanation (for --verbose-help). */
    bool opt_in;             /**< Transmits: not part of "all", run only by name. */
    test_run_fn run;
};

/** Return the global test table (length ::TEST_COUNT, indexed by ::test_id). */
const struct test_descriptor *tests_table(void);

/** Look up a test by its ID string. @return descriptor or NULL if unknown. */
const struct test_descriptor *tests_find_by_name(const char *name);

/* --- Individual test entry points (implemented per translation unit) ------ */
int test_usb_speed_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out);
int test_throughput_run(struct bladerf *dev, const struct test_config *cfg,
                        struct test_result *out);
int test_integrity_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out);
int test_overruns_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out);
int test_jitter_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out);
int test_latency_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out);
int test_tx_2x_sc8_run(struct bladerf *dev, const struct test_config *cfg, struct test_result *out);
int test_tx_2x_packed_run(struct bladerf *dev, const struct test_config *cfg,
                          struct test_result *out);
int test_tx_2x_sc12_run(struct bladerf *dev, const struct test_config *cfg,
                        struct test_result *out);
