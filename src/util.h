/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#pragma once

/**
 * @file util.h
 * @brief Timing, allocation, statistics, and signal helpers shared by all
 *        modules. None of these functions call exit(); allocation failures are
 *        reported to stderr and surfaced as NULL / error returns.
 */

#include <signal.h>
#include <stddef.h>
#include <stdint.h>

/**
 * Process-wide stop flag, set asynchronously by SIGINT/SIGTERM handlers.
 * Tests poll this between buffers to shut down cleanly. This is the only
 * mutable global state permitted in the program.
 */
extern volatile sig_atomic_t g_stop_flag;

/**
 * Install SIGINT and SIGTERM handlers that set ::g_stop_flag.
 *
 * @return 0 on success, -1 if sigaction() failed (errno is set).
 */
int util_install_signal_handlers(void);

/**
 * Read the monotonic clock as a double-precision seconds value.
 *
 * Uses CLOCK_MONOTONIC exclusively; never gettimeofday(). Suitable for
 * interval/throughput timing, not for wall-clock timestamps.
 *
 * @return Seconds since an unspecified but monotonic epoch.
 */
double util_monotonic_now(void);

/**
 * Sleep for up to @p seconds, returning early if ::g_stop_flag is set.
 *
 * Sleeps in short slices (via nanosleep) so a SIGINT/SIGTERM is observed
 * promptly. Used by streaming tests to wait out the run duration on the main
 * thread while async callbacks do the work.
 *
 * @param[in]   seconds   Maximum time to sleep.
 */
void util_sleep_interruptible(double seconds);

/**
 * Allocate @p nmemb * @p size bytes of zeroed memory with overflow checking.
 *
 * On allocation failure or size overflow, prints a diagnostic to stderr and
 * returns NULL. The caller must check the return value.
 *
 * @param[in]   nmemb   Element count.
 * @param[in]   size    Per-element size in bytes.
 * @return Zeroed buffer, or NULL on failure.
 */
void *util_calloc_checked(size_t nmemb, size_t size);

/**
 * Compute summary statistics over an array of samples.
 *
 * Percentiles use the "nearest rank" method on a sorted copy. If @p n is 0,
 * all outputs are set to 0. The input array is not modified.
 *
 * @param[in]   values  Input samples.
 * @param[in]   n       Number of samples.
 * @param[out]  mean    Arithmetic mean.
 * @param[out]  stddev  Population standard deviation.
 * @param[out]  min     Minimum value.
 * @param[out]  max     Maximum value.
 * @return 0 on success, -1 on allocation failure (outputs left untouched).
 */
int util_stats(const double *values, size_t n, double *mean, double *stddev, double *min,
               double *max);

/**
 * Compute the @p pct percentile (0..100) of @p values using nearest-rank.
 *
 * @param[in]   sorted  Ascending-sorted samples.
 * @param[in]   n       Number of samples (must be > 0).
 * @param[in]   pct     Percentile in [0, 100].
 * @return The percentile value, or 0.0 if @p n is 0.
 */
double util_percentile_sorted(const double *sorted, size_t n, double pct);

/**
 * Sort an array of doubles ascending in place (qsort wrapper).
 *
 * @param[in,out]   values  Array to sort.
 * @param[in]       n       Number of elements.
 */
void util_sort_doubles(double *values, size_t n);

/**
 * Register a callback invoked once, just before the watchdog force-exits.
 *
 * Intended to flush a partial report so results from completed tests are not
 * lost when a later test wedges. The callback must be async-safe enough to run
 * from the watchdog thread (plain stdio writes are fine here). Pass NULL to
 * clear. Call before arming.
 *
 * @param[in]   fn   Callback, or NULL.
 * @param[in]   arg  Opaque argument passed to @p fn.
 */
void util_watchdog_set_on_fire(void (*fn)(void *arg), void *arg);

/**
 * Arm a process-wide watchdog. If it is not disarmed within @p seconds, the
 * watchdog prints a diagnostic naming @p label, invokes the on-fire callback
 * (if any), and calls _exit(2).
 *
 * This is a safety net against a known libbladeRF failure mode: a sync-stream
 * worker that overruns at high USB rates can wedge inside libusb such that the
 * library's own pthread_cancel + join during teardown blocks forever. The
 * watchdog guarantees the CLI always terminates.
 *
 * Arming again before disarming replaces the previous deadline/label.
 *
 * @param[in]   seconds   Budget before the watchdog fires.
 * @param[in]   label     Short name shown in the diagnostic (not copied beyond
 *                        an internal buffer).
 */
void util_watchdog_arm(double seconds, const char *label);

/** Disarm the watchdog. Safe to call when not armed. */
void util_watchdog_disarm(void);

/**
 * Stop the watchdog thread and join it. Call once on the normal exit path so
 * the helper thread does not linger. Safe to call when the watchdog was never
 * armed. After this the watchdog can be armed again (a new thread is created).
 */
void util_watchdog_shutdown(void);
