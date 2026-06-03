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

/**
 * Write the human-readable report (the @c --report format) to @p out.
 *
 * @param[in]   out      Destination stream.
 * @param[in]   rep      Aggregated results.
 * @param[in]   color    Emit ANSI color for PASS/FAIL when true.
 */
void report_write_human(FILE *out, const struct report *rep, bool color);

/**
 * Write the single top-level JSON object (the @c --json format) to @p out.
 * Output is valid UTF-8 JSON parseable by `python3 -m json.tool`.
 *
 * @param[in]   out   Destination stream.
 * @param[in]   rep   Aggregated results.
 */
void report_write_json(FILE *out, const struct report *rep);
