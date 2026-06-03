#include "tests.h"

#include <string.h>

/* Order must match the test_id enum so indexing by id works. */
static const struct test_descriptor k_tests[TEST_COUNT] = {
    [TEST_USB_SPEED] = {
        .id = TEST_USB_SPEED,
        .name = "usb-speed",
        .description = "Detect USB speed tier and check it can sustain the sample rate",
        .run = test_usb_speed_run,
    },
    [TEST_THROUGHPUT] = {
        .id = TEST_THROUGHPUT,
        .name = "throughput",
        .description = "Measure sustained TX/RX bandwidth over the run duration",
        .run = test_throughput_run,
    },
    [TEST_INTEGRITY] = {
        .id = TEST_INTEGRITY,
        .name = "integrity",
        .description = "Verify TX data is received bit-perfect through loopback",
        .run = test_integrity_run,
    },
    [TEST_OVERRUNS] = {
        .id = TEST_OVERRUNS,
        .name = "overruns",
        .description = "Count RX overruns / TX underruns under sustained load",
        .run = test_overruns_run,
    },
    [TEST_JITTER] = {
        .id = TEST_JITTER,
        .name = "jitter",
        .description = "Measure per-epoch throughput variation (coefficient of variation)",
        .run = test_jitter_run,
    },
    [TEST_LATENCY] = {
        .id = TEST_LATENCY,
        .name = "latency",
        .description = "Measure USB round-trip latency with tagged probe bursts",
        .run = test_latency_run,
    },
};

const struct test_descriptor *tests_table(void)
{
    return k_tests;
}

const struct test_descriptor *tests_find_by_name(const char *name)
{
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
