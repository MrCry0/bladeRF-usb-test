/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

/**
 * @file main.c
 * @brief CLI entry point: parse options, open and validate the device, run the
 *        selected tests in order, and emit the report(s).
 *
 * Exit codes: 0 = all selected tests passed, 1 = at least one failed,
 *             2 = fatal/init error (bad args, no device, FPGA/loopback missing).
 */

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libbladeRF.h>

#include "device.h"
#include "report.h"
#include "tests.h"
#include "util.h"

#ifndef BUT_VERSION
#define BUT_VERSION "0.0.0"
#endif

#define EXIT_ALL_PASSED 0
#define EXIT_TEST_FAILED 1
#define EXIT_FATAL 2

/* Defaults (see prompt spec). */
#define DEF_DURATION_S 5.0
#define DEF_SAMPLE_RATE 10000000u
#define DEF_NUM_TRANSFERS 16u
#define DEF_BUFFER_SIZE 8192u
#define DEF_INTEGRITY_MAX_ERRORS 0u
#define DEF_JITTER_EPOCH_MS 200.0
#define DEF_JITTER_MAX_CV 5.0
#define DEF_LATENCY_BUFFER_SIZE 2048u
#define DEF_LATENCY_PROBES 100u
#define DEF_LATENCY_WARMUP 5u
#define DEF_LATENCY_MAX_MEAN_US 50000.0
#define DEF_TX_2X_BUFFER_SIZE 65536u

enum {
    OPT_JSON = 1000,
    OPT_REPORT,
    OPT_COLOR,
    OPT_SERIAL,
    OPT_INSTANCE,
    OPT_DURATION,
    OPT_SAMPLE_RATE,
    OPT_NUM_TRANSFERS,
    OPT_BUFFER_SIZE,
    OPT_TESTS,
    OPT_CHANNELS_2X,
    OPT_INTEGRITY_MAX_ERRORS,
    OPT_JITTER_EPOCH,
    OPT_JITTER_MAX_CV,
    OPT_LATENCY_BUFFER_SIZE,
    OPT_LATENCY_PROBES,
    OPT_LATENCY_WARMUP,
    OPT_LATENCY_MAX_MEAN_US,
    OPT_TX_2X_BUFFER_SIZE,
    OPT_TX_2X_SC12_FILE,
    OPT_HELP,
    OPT_VERBOSE_HELP,
    OPT_VERSION,
};

/* Emission context shared with the watchdog flush callback so a wedged test
 * does not lose the results of tests that already completed. The human report
 * is streamed (header + per-test lines printed during the run); this context
 * carries what the watchdog needs to close it out and emit JSON on timeout. */
struct emit_ctx {
    struct report *rep;
    bool want_json;
    bool want_report;
    bool want_color;
    FILE *human_out;                     /* stderr when JSON also owns stdout, else stdout */
    FILE *json_out;                      /* always stdout */
    struct test_result *in_progress_res; /* the running test's slot, or NULL */
    volatile sig_atomic_t in_progress;   /* 1 while a test is mid-run */
};

/* Recompute summary counters from the first @c result_count results. */
static void finalize_summary(struct report *rep) {
    size_t i;
    unsigned int passed = 0;
    unsigned int failed = 0;

    for (i = 0; i < rep->result_count; i++) {
        if (rep->results[i].ran && rep->results[i].passed) {
            passed++;
        } else {
            failed++;
        }
    }
    rep->total_tests = (unsigned int)rep->result_count;
    rep->passed = passed;
    rep->failed = failed;
    rep->overall_passed = (failed == 0 && rep->result_count > 0);
}

/* Final emission after the run: the human header and per-test lines were
 * already streamed, so only the closing summary and the single JSON object
 * remain. */
static void emit_report_final(const struct emit_ctx *e) {
    if (e->want_report) {
        report_write_summary(e->human_out, e->rep);
    }
    if (e->want_json) {
        report_write_json(e->json_out, e->rep);
    }
}

/* Watchdog on-fire callback: close out the wedged in-progress test (its slot is
 * pre-filled with a TIMEOUT summary), recompute the summary, and emit. */
static void emit_report_on_timeout(void *arg) {
    struct emit_ctx *e = arg;

    if (e->in_progress) {
        /* Finish the dangling "name ..." line and count the timed-out test. */
        if (e->want_report && e->in_progress_res != NULL) {
            report_finish_test(e->human_out, e->in_progress_res, e->want_color);
        }
        e->rep->result_count++;
    }
    finalize_summary(e->rep);
    emit_report_final(e);

    /* The watchdog calls _exit(), which does NOT flush stdio buffers; flush
     * the report out by hand or it would be lost. */
    fflush(stdout);
    fflush(stderr);
}

static void print_usage(FILE *out, const char *prog) {
    const struct test_descriptor *tbl = tests_table();
    size_t i;

    fprintf(out,
            "bladerf-usb-tester v%s\n"
            "USB link throughput and stability tester for bladeRF SDR devices\n"
            "using libbladeRF digital loopback mode (BLADERF_LB_FIRMWARE).\n\n"
            "Usage: %s [options]\n\n",
            BUT_VERSION, prog);

    fprintf(out, "Output:\n"
                 "  --json                    Emit machine-readable JSON to stdout\n"
                 "  --report                  Emit human-readable report (default if\n"
                 "                            neither --json nor --report is given)\n"
                 "  --color                   Use ANSI color in the human report\n\n");

    fprintf(out, "Device selection (mutually exclusive; default: first device):\n"
                 "  --serial <hex>            Open device by serial number\n"
                 "  --instance <n>            Open device by instance index\n\n");

    fprintf(out,
            "Common test knobs:\n"
            "  --duration <seconds>      Per-test run time           (default %.1f)\n"
            "  --sample-rate <sps>       Sample rate, samples/sec     (default %u)\n"
            "  --num-transfers <n>       Async transfer count         (default %u)\n"
            "  --buffer-size <samples>   Samples per transfer buffer  (default %u)\n"
            "  --channels-2x             Use 2-channel MIMO instead of SISO\n"
            "  --tests <list|all>        Comma-separated test names; 'all' (the default)\n"
            "                            runs every test except the tx-2x-* tests\n\n",
            DEF_DURATION_S, DEF_SAMPLE_RATE, DEF_NUM_TRANSFERS, DEF_BUFFER_SIZE);

    fprintf(out,
            "Integrity test:\n"
            "  --integrity-max-errors <n>  Error threshold; 0 = stop on first (default %u)\n\n",
            DEF_INTEGRITY_MAX_ERRORS);

    fprintf(out,
            "Jitter test:\n"
            "  --jitter-epoch <ms>       Measurement epoch length     (default %.0f)\n"
            "  --jitter-max-cv <pct>     Max coefficient of variation (default %.1f)\n\n",
            DEF_JITTER_EPOCH_MS, DEF_JITTER_MAX_CV);

    fprintf(out,
            "Latency test:\n"
            "  --latency-buffer-size <samples>  Probe burst size      (default %u)\n"
            "  --latency-probes <n>             Number of probes      (default %u)\n"
            "  --latency-warmup <n>             Warmup probes discarded(default %u)\n"
            "  --latency-max-mean-us <us>       Max mean RTT threshold (default %.0f)\n\n",
            DEF_LATENCY_BUFFER_SIZE, DEF_LATENCY_PROBES, DEF_LATENCY_WARMUP,
            DEF_LATENCY_MAX_MEAN_US);

    fprintf(out,
            "2-channel TX tests (tx-2x-*):\n"
            "  --tx-2x-buffer-size <samples>    Samples per buffer    (default %u)\n"
            "  --tx-2x-sc12-file <path>         Packed 12-bit IQ samples for tx-2x-sc12 to\n"
            "                                   transmit as is, in a loop (default: zeros)\n\n",
            DEF_TX_2X_BUFFER_SIZE);

    fprintf(out, "Other:\n"
                 "  -v, --verbose             Show libbladeRF's internal log output\n"
                 "                            (silenced by default)\n"
                 "  --help                    Show this help and exit\n"
                 "  --verbose-help            Explain each test in detail and exit\n"
                 "  --version                 Show version and exit\n\n");

    fprintf(out, "Available tests (for --tests):\n");
    for (i = 0; i < TEST_COUNT; i++) {
        fprintf(out, "  %-12s %s\n", tbl[i].name, tbl[i].description);
    }
    fprintf(out, "\nExit codes: 0 all passed, 1 a test failed, 2 fatal error.\n");
}

/* Detailed per-test explanations for --verbose-help. */
static void print_verbose_help(FILE *out, const char *prog) {
    const struct test_descriptor *tbl = tests_table();
    size_t i;

    fprintf(out,
            "bladerf-usb-tester v%s — detailed test reference\n\n"
            "Unless noted, tests run over the FX3 firmware loopback (BLADERF_LB_FIRMWARE),\n"
            "which echoes data entirely inside the USB microcontroller. The samples never\n"
            "reach the FPGA or the RF path, so every measurement isolates the USB link,\n"
            "the host controller, and the cable. The TX channel is still enabled, at\n"
            "minimum gain, so some carrier leakage is possible.\n"
            "Run a subset with --tests <list>.\n\n"
            "Run `%s --help` for the full flag list.\n",
            BUT_VERSION, prog);

    for (i = 0; i < TEST_COUNT; i++) {
        fprintf(out, "\n%s — %s\n", tbl[i].name, tbl[i].description);
        if (tbl[i].details != NULL) {
            fprintf(out, "%s\n", tbl[i].details);
        }
    }

    fprintf(out, "\nExit codes: 0 = all selected tests passed, 1 = at least one failed,\n"
                 "2 = fatal/init error (bad args, no device, FPGA not loaded, loopback\n"
                 "unsupported, or watchdog timeout).\n");
}

/* Parse helpers: return 0 on success, -1 on parse error. */
static int parse_double(const char *s, double *out) {
    char *end;
    double v;
    errno = 0;
    v = strtod(s, &end);
    if (end == s || *end != '\0' || errno != 0) {
        return -1;
    }
    *out = v;
    return 0;
}

static int parse_uint(const char *s, unsigned int *out) {
    char *end;
    unsigned long v;
    errno = 0;
    v = strtoul(s, &end, 0);
    if (end == s || *end != '\0' || errno != 0 || v > UINT_MAX) {
        return -1;
    }
    *out = (unsigned int)v;
    return 0;
}

/* Mark the tests named in a comma-separated list. Returns 0, or -1 on an
 * unknown name (which is reported to stderr). "all" selects every test that
 * is not opt-in; it can be combined with names, e.g. "all,tx-2x-sc8". */
static int select_tests(const char *list, bool selected[TEST_COUNT]) {
    char *buf;
    char *tok;
    char *save = NULL;
    size_t i;

    buf = strdup(list);
    if (buf == NULL) {
        fprintf(stderr, "[ERROR] out of memory parsing --tests\n");
        return -1;
    }

    for (tok = strtok_r(buf, ",", &save); tok != NULL; tok = strtok_r(NULL, ",", &save)) {
        const struct test_descriptor *d;

        if (strcmp(tok, "all") == 0) {
            for (i = 0; i < TEST_COUNT; i++) {
                if (!tests_table()[i].opt_in) {
                    selected[i] = true;
                }
            }
            continue;
        }

        d = tests_find_by_name(tok);
        if (d == NULL) {
            fprintf(stderr, "[ERROR] unknown test name: '%s'\n", tok);
            free(buf);
            return -1;
        }
        selected[d->id] = true;
    }

    free(buf);
    return 0;
}

int main(int argc, char **argv) {
    struct test_config cfg;
    struct device_selector sel;
    bool selected[TEST_COUNT];
    bool want_json = false;
    bool want_report = false;
    bool want_color = false;
    bool verbose = false;
    bool tests_specified = false;
    const char *tests_arg = "all";
    int saw_serial = 0;
    int saw_instance = 0;

    struct bladerf *dev = NULL;
    struct test_result results[TEST_COUNT];
    struct report rep;
    struct emit_ctx emit = {0};
    int rc = EXIT_ALL_PASSED;
    int status;
    size_t i;

    static const struct option long_opts[] = {
        {"json", no_argument, NULL, OPT_JSON},
        {"report", no_argument, NULL, OPT_REPORT},
        {"color", no_argument, NULL, OPT_COLOR},
        {"serial", required_argument, NULL, OPT_SERIAL},
        {"instance", required_argument, NULL, OPT_INSTANCE},
        {"duration", required_argument, NULL, OPT_DURATION},
        {"sample-rate", required_argument, NULL, OPT_SAMPLE_RATE},
        {"num-transfers", required_argument, NULL, OPT_NUM_TRANSFERS},
        {"buffer-size", required_argument, NULL, OPT_BUFFER_SIZE},
        {"tests", required_argument, NULL, OPT_TESTS},
        {"channels-2x", no_argument, NULL, OPT_CHANNELS_2X},
        {"integrity-max-errors", required_argument, NULL, OPT_INTEGRITY_MAX_ERRORS},
        {"jitter-epoch", required_argument, NULL, OPT_JITTER_EPOCH},
        {"jitter-max-cv", required_argument, NULL, OPT_JITTER_MAX_CV},
        {"latency-buffer-size", required_argument, NULL, OPT_LATENCY_BUFFER_SIZE},
        {"latency-probes", required_argument, NULL, OPT_LATENCY_PROBES},
        {"latency-warmup", required_argument, NULL, OPT_LATENCY_WARMUP},
        {"latency-max-mean-us", required_argument, NULL, OPT_LATENCY_MAX_MEAN_US},
        {"tx-2x-buffer-size", required_argument, NULL, OPT_TX_2X_BUFFER_SIZE},
        {"tx-2x-sc12-file", required_argument, NULL, OPT_TX_2X_SC12_FILE},
        {"verbose", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, OPT_HELP},
        {"verbose-help", no_argument, NULL, OPT_VERBOSE_HELP},
        {"version", no_argument, NULL, OPT_VERSION},
        {NULL, 0, NULL, 0},
    };

    /* Defaults. */
    memset(&cfg, 0, sizeof(cfg));
    cfg.sample_rate = DEF_SAMPLE_RATE;
    cfg.duration_s = DEF_DURATION_S;
    cfg.num_transfers = DEF_NUM_TRANSFERS;
    cfg.buffer_size = DEF_BUFFER_SIZE;
    cfg.channels_2x = false;
    cfg.integrity_max_errors = DEF_INTEGRITY_MAX_ERRORS;
    cfg.jitter_epoch_ms = DEF_JITTER_EPOCH_MS;
    cfg.jitter_max_cv = DEF_JITTER_MAX_CV;
    cfg.latency_buffer_size = DEF_LATENCY_BUFFER_SIZE;
    cfg.latency_probes = DEF_LATENCY_PROBES;
    cfg.latency_warmup = DEF_LATENCY_WARMUP;
    cfg.latency_max_mean_us = DEF_LATENCY_MAX_MEAN_US;
    cfg.tx_2x_buffer_size = DEF_TX_2X_BUFFER_SIZE;

    memset(&sel, 0, sizeof(sel));
    sel.mode = DEVICE_SELECT_FIRST;
    memset(selected, 0, sizeof(selected));

    for (;;) {
        int c = getopt_long(argc, argv, "v", long_opts, NULL);
        if (c == -1) {
            break;
        }
        switch (c) {
        case OPT_JSON:
            want_json = true;
            break;
        case OPT_REPORT:
            want_report = true;
            break;
        case OPT_COLOR:
            want_color = true;
            break;
        case 'v':
            verbose = true;
            break;
        case OPT_SERIAL:
            sel.mode = DEVICE_SELECT_SERIAL;
            sel.serial = optarg;
            saw_serial = 1;
            break;
        case OPT_INSTANCE:
            sel.mode = DEVICE_SELECT_INSTANCE;
            if (parse_uint(optarg, &sel.instance) != 0) {
                fprintf(stderr, "[ERROR] invalid --instance: %s\n", optarg);
                return EXIT_FATAL;
            }
            saw_instance = 1;
            break;
        case OPT_DURATION:
            if (parse_double(optarg, &cfg.duration_s) != 0 || cfg.duration_s <= 0) {
                fprintf(stderr, "[ERROR] invalid --duration: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_SAMPLE_RATE: {
            unsigned int sr;
            if (parse_uint(optarg, &sr) != 0 || sr == 0) {
                fprintf(stderr, "[ERROR] invalid --sample-rate: %s\n", optarg);
                return EXIT_FATAL;
            }
            cfg.sample_rate = sr;
            break;
        }
        case OPT_NUM_TRANSFERS:
            if (parse_uint(optarg, &cfg.num_transfers) != 0 || cfg.num_transfers == 0) {
                fprintf(stderr, "[ERROR] invalid --num-transfers: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_BUFFER_SIZE:
            if (parse_uint(optarg, &cfg.buffer_size) != 0 || cfg.buffer_size == 0) {
                fprintf(stderr, "[ERROR] invalid --buffer-size: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_TESTS:
            tests_arg = optarg;
            tests_specified = true;
            break;
        case OPT_CHANNELS_2X:
            cfg.channels_2x = true;
            break;
        case OPT_INTEGRITY_MAX_ERRORS:
            if (parse_uint(optarg, &cfg.integrity_max_errors) != 0) {
                fprintf(stderr, "[ERROR] invalid --integrity-max-errors: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_JITTER_EPOCH:
            if (parse_double(optarg, &cfg.jitter_epoch_ms) != 0 || cfg.jitter_epoch_ms <= 0) {
                fprintf(stderr, "[ERROR] invalid --jitter-epoch: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_JITTER_MAX_CV:
            if (parse_double(optarg, &cfg.jitter_max_cv) != 0 || cfg.jitter_max_cv < 0) {
                fprintf(stderr, "[ERROR] invalid --jitter-max-cv: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_LATENCY_BUFFER_SIZE:
            if (parse_uint(optarg, &cfg.latency_buffer_size) != 0 || cfg.latency_buffer_size < 4) {
                fprintf(stderr, "[ERROR] invalid --latency-buffer-size (min 4): %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_LATENCY_PROBES:
            if (parse_uint(optarg, &cfg.latency_probes) != 0 || cfg.latency_probes == 0) {
                fprintf(stderr, "[ERROR] invalid --latency-probes: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_LATENCY_WARMUP:
            if (parse_uint(optarg, &cfg.latency_warmup) != 0) {
                fprintf(stderr, "[ERROR] invalid --latency-warmup: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_LATENCY_MAX_MEAN_US:
            if (parse_double(optarg, &cfg.latency_max_mean_us) != 0 ||
                cfg.latency_max_mean_us <= 0) {
                fprintf(stderr, "[ERROR] invalid --latency-max-mean-us: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_TX_2X_BUFFER_SIZE:
            if (parse_uint(optarg, &cfg.tx_2x_buffer_size) != 0 || cfg.tx_2x_buffer_size == 0) {
                fprintf(stderr, "[ERROR] invalid --tx-2x-buffer-size: %s\n", optarg);
                return EXIT_FATAL;
            }
            break;
        case OPT_TX_2X_SC12_FILE:
            cfg.tx_2x_sc12_file = optarg;
            break;
        case OPT_HELP:
            print_usage(stdout, argv[0]);
            return EXIT_ALL_PASSED;
        case OPT_VERBOSE_HELP:
            print_verbose_help(stdout, argv[0]);
            return EXIT_ALL_PASSED;
        case OPT_VERSION: {
            struct bladerf_version lib;
            bladerf_version(&lib);
            printf("bladerf-usb-tester %s (libbladeRF %s)\n", BUT_VERSION,
                   lib.describe != NULL ? lib.describe : "?");
            return EXIT_ALL_PASSED;
        }
        default:
            print_usage(stderr, argv[0]);
            return EXIT_FATAL;
        }
    }

    if (saw_serial && saw_instance) {
        fprintf(stderr, "[ERROR] --serial and --instance are mutually exclusive\n");
        return EXIT_FATAL;
    }
    if (cfg.latency_warmup >= cfg.latency_probes) {
        fprintf(stderr, "[ERROR] --latency-warmup (%u) must be less than --latency-probes (%u)\n",
                cfg.latency_warmup, cfg.latency_probes);
        return EXIT_FATAL;
    }

    if (!want_json && !want_report) {
        want_report = true; /* default output mode */
    }

    if (select_tests(tests_arg, selected) != 0) {
        return EXIT_FATAL;
    }
    (void)tests_specified;

    if (util_install_signal_handlers() != 0) {
        fprintf(stderr, "[ERROR] failed to install signal handlers\n");
        return EXIT_FATAL;
    }

    /* Silence libbladeRF's internal log output unless -v was given. The tool
     * still prints its own [ERROR]/[WARN] diagnostics for the calls it makes. */
    bladerf_log_set_verbosity(verbose ? BLADERF_LOG_LEVEL_VERBOSE : BLADERF_LOG_LEVEL_SILENT);

    /* Open + validate the device. */
    status = device_open_selected(&sel, &dev);
    if (status != 0) {
        return EXIT_FATAL;
    }
    status = device_validate(dev);
    if (status != 0) {
        bladerf_close(dev);
        return EXIT_FATAL;
    }

    memset(&rep, 0, sizeof(rep));
    rep.version = BUT_VERSION;
    rep.config = cfg;
    rep.results = results;
    rep.result_count = 0;
    device_query_info(dev, &rep.device);

    /* Resolve output streams: JSON owns stdout; when both are requested the
     * (progressive) human report goes to stderr so the two stay separable. */
    emit.rep = &rep;
    emit.want_json = want_json;
    emit.want_report = want_report;
    emit.want_color = want_color;
    emit.json_out = stdout;
    emit.human_out = (want_json && want_report) ? stderr : stdout;
    emit.in_progress_res = NULL;
    emit.in_progress = 0;
    /* The watchdog closes out the streamed report if a test wedges, so completed
     * tests are preserved even on a forced exit. */
    util_watchdog_set_on_fire(emit_report_on_timeout, &emit);

    /* Header is shown as soon as the run starts, before the first test. */
    if (want_report) {
        report_write_header(emit.human_out, &rep);
    }

    /* Run selected tests in enum order, streaming each result as it lands. */
    for (i = 0; i < TEST_COUNT; i++) {
        const struct test_descriptor *d = &tests_table()[i];
        struct test_result *res;

        if (!selected[i]) {
            continue;
        }

        /* Pre-fill this slot so that if the test wedges and the watchdog
         * fires, the flushed report shows it as a TIMEOUT rather than garbage. */
        res = &results[rep.result_count];
        memset(res, 0, sizeof(*res));
        res->id = d->id;
        res->name = d->name;
        res->ran = false;
        res->passed = false;
        snprintf(res->summary, sizeof(res->summary), "TIMEOUT — wedged in teardown");

        /* Show the test's prefix the moment it starts. */
        if (want_report) {
            report_begin_test(emit.human_out, res);
        }

        /* Budget = generous bound on legitimate runtime; if exceeded a
         * libbladeRF worker has wedged and the watchdog force-exits. */
        {
            double budget = 45.0 + 3.0 * cfg.duration_s;
            if (d->id == TEST_LATENCY) {
                budget += (double)cfg.latency_probes; /* up to ~1s per miss */
            }
            emit.in_progress_res = res;
            emit.in_progress = 1;
            util_watchdog_arm(budget, d->name);
        }

        status = d->run(dev, &cfg, res);

        util_watchdog_disarm();
        emit.in_progress = 0;
        emit.in_progress_res = NULL;
        if (status < 0) {
            res->ran = false;
            res->passed = false;
            snprintf(res->summary, sizeof(res->summary),
                     "fatal error during test (run with -v for libbladeRF logs)");
            rc = EXIT_FATAL;
        }

        /* Show the result immediately, completing the line begun above. */
        if (want_report) {
            report_finish_test(emit.human_out, res, want_color);
        }

        rep.result_count++;

        if (g_stop_flag) {
            fprintf(stderr, "[WARN] interrupted — stopping after '%s'\n", d->name);
            break;
        }
        if (rc == EXIT_FATAL) {
            break;
        }
    }

    util_watchdog_set_on_fire(NULL, NULL);
    util_watchdog_shutdown();

    finalize_summary(&rep);
    emit_report_final(&emit);

    bladerf_close(dev);

    if (rc == EXIT_FATAL) {
        return EXIT_FATAL;
    }
    return (rep.failed == 0) ? EXIT_ALL_PASSED : EXIT_TEST_FAILED;
}
