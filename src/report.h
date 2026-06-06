/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#pragma once

/**
 * @file report.h
 * @brief Rendering of test results as a human-readable report and/or a single
 *        JSON object. Both modes may be emitted in one run; each writes to its
 *        own FILE* so they stay separable.
 */

#include <stdbool.h>
#include <stdio.h>

#include "device.h"
#include "tests.h"

/** Aggregate of everything one program run produced. */
struct report {
    const char *version;
    struct device_info device;
    struct test_config config;
    const struct test_result *results; /**< Array of length @c result_count. */
    size_t result_count;
    unsigned int total_tests;
    unsigned int passed;
    unsigned int failed;
    bool overall_passed;
};

/*
 * Progressive human-report output. The report is streamed, not buffered: the
 * header prints when the run starts, each test's prefix prints when it begins,
 * and its result prints the moment it completes. Call order per run:
 *   report_write_header
 *   for each test: report_begin_test ... report_finish_test
 *   report_write_summary
 */

/** Print the device/version header (once, at startup). */
void report_write_header(FILE *out, const struct report *rep);

/** Print a test's prefix when it begins (no trailing newline). */
void report_begin_test(FILE *out, const struct test_result *res);

/**
 * Complete the line begun by report_begin_test() with the test's result.
 *
 * @param[in]   color   Emit ANSI color for the PASS/FAIL/TIME tag when true.
 */
void report_finish_test(FILE *out, const struct test_result *res, bool color);

/** Print the closing pass/fail summary. */
void report_write_summary(FILE *out, const struct report *rep);

/**
 * Write the single top-level JSON object (the @c --json format) to @p out.
 * Output is valid UTF-8 JSON parseable by `python3 -m json.tool`.
 *
 * @param[in]   out   Destination stream.
 * @param[in]   rep   Aggregated results.
 */
void report_write_json(FILE *out, const struct report *rep);
