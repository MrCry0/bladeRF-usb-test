/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
 */

#include "util.h"

#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

volatile sig_atomic_t g_stop_flag = 0;

static void handle_stop_signal(int signum) {
    (void)signum;
    g_stop_flag = 1;
}

int util_install_signal_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_stop_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: let blocking calls return EINTR */

    if (sigaction(SIGINT, &sa, NULL) != 0) {
        return -1;
    }
    if (sigaction(SIGTERM, &sa, NULL) != 0) {
        return -1;
    }
    return 0;
}

double util_monotonic_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void util_sleep_interruptible(double seconds) {
    double deadline = util_monotonic_now() + seconds;

    while (!g_stop_flag) {
        double remain = deadline - util_monotonic_now();
        struct timespec ts;

        if (remain <= 0.0) {
            break;
        }
        if (remain > 0.05) {
            remain = 0.05; /* slice so g_stop_flag is seen within ~50 ms */
        }
        ts.tv_sec = (time_t)remain;
        ts.tv_nsec = (long)((remain - (double)ts.tv_sec) * 1e9);
        nanosleep(&ts, NULL);
    }
}

void *util_calloc_checked(size_t nmemb, size_t size) {
    void *p;

    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        fprintf(stderr, "[ERROR] allocation size overflow (%zu x %zu)\n", nmemb, size);
        return NULL;
    }

    p = calloc(nmemb != 0 ? nmemb : 1, size != 0 ? size : 1);
    if (p == NULL) {
        fprintf(stderr, "[ERROR] out of memory allocating %zu bytes\n", nmemb * size);
        return NULL;
    }
    return p;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    if (da < db) {
        return -1;
    }
    if (da > db) {
        return 1;
    }
    return 0;
}

void util_sort_doubles(double *values, size_t n) {
    if (values != NULL && n > 1) {
        qsort(values, n, sizeof(values[0]), cmp_double);
    }
}

double util_percentile_sorted(const double *sorted, size_t n, double pct) {
    size_t rank;

    if (sorted == NULL || n == 0) {
        return 0.0;
    }
    if (pct <= 0.0) {
        return sorted[0];
    }
    if (pct >= 100.0) {
        return sorted[n - 1];
    }

    /* Nearest-rank: ceil(pct/100 * n), 1-indexed, clamped. */
    rank = (size_t)ceil((pct / 100.0) * (double)n);
    if (rank == 0) {
        rank = 1;
    }
    if (rank > n) {
        rank = n;
    }
    return sorted[rank - 1];
}

/* --- Watchdog ------------------------------------------------------------- */

static pthread_mutex_t wd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wd_cond = PTHREAD_COND_INITIALIZER;
static pthread_t wd_thread;
static bool wd_started = false;
static double wd_deadline = 0.0; /* monotonic seconds; 0 = disarmed */
static char wd_label[64];
static bool wd_quit = false;
static void (*wd_on_fire)(void *) = NULL;
static void *wd_on_fire_arg = NULL;

static void *wd_main(void *arg) {
    (void)arg;
    pthread_mutex_lock(&wd_lock);
    for (;;) {
        if (wd_quit) {
            pthread_mutex_unlock(&wd_lock);
            return NULL;
        }
        if (wd_deadline == 0.0) {
            pthread_cond_wait(&wd_cond, &wd_lock);
            continue;
        }

        {
            double remain = wd_deadline - util_monotonic_now();
            struct timespec ts;

            if (remain <= 0.0) {
                void (*on_fire)(void *) = wd_on_fire;
                void *on_fire_arg = wd_on_fire_arg;

                fprintf(stderr,
                        "\n[FATAL] watchdog: '%s' exceeded its time budget; a "
                        "libbladeRF stream worker is likely wedged in teardown. "
                        "Terminating (device may need a replug).\n",
                        wd_label);
                fflush(stderr);

                /* Flush a partial report (if registered) so completed tests
                 * are not lost. Run unlocked: the callback only reads its own
                 * state and we are about to _exit regardless. */
                pthread_mutex_unlock(&wd_lock);
                if (on_fire != NULL) {
                    on_fire(on_fire_arg);
                }
                _exit(2);
            }

            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += (time_t)remain;
            ts.tv_nsec += (long)((remain - (double)(time_t)remain) * 1e9);
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&wd_cond, &wd_lock, &ts);
        }
    }
    /* not reached */
    return NULL;
}

void util_watchdog_set_on_fire(void (*fn)(void *arg), void *arg) {
    pthread_mutex_lock(&wd_lock);
    wd_on_fire = fn;
    wd_on_fire_arg = arg;
    pthread_mutex_unlock(&wd_lock);
}

void util_watchdog_arm(double seconds, const char *label) {
    pthread_mutex_lock(&wd_lock);
    wd_deadline = util_monotonic_now() + seconds;
    snprintf(wd_label, sizeof(wd_label), "%s", label != NULL ? label : "test");
    if (!wd_started) {
        if (pthread_create(&wd_thread, NULL, wd_main, NULL) == 0) {
            wd_started = true;
        } else {
            fprintf(stderr, "[WARN] failed to start watchdog thread\n");
        }
    }
    pthread_cond_signal(&wd_cond);
    pthread_mutex_unlock(&wd_lock);
}

void util_watchdog_disarm(void) {
    pthread_mutex_lock(&wd_lock);
    wd_deadline = 0.0;
    pthread_cond_signal(&wd_cond);
    pthread_mutex_unlock(&wd_lock);
}

void util_watchdog_shutdown(void) {
    pthread_mutex_lock(&wd_lock);
    if (!wd_started) {
        pthread_mutex_unlock(&wd_lock);
        return;
    }
    wd_quit = true;
    wd_deadline = 0.0;
    pthread_cond_signal(&wd_cond);
    pthread_mutex_unlock(&wd_lock);

    pthread_join(wd_thread, NULL);

    pthread_mutex_lock(&wd_lock);
    wd_started = false;
    wd_quit = false;
    pthread_mutex_unlock(&wd_lock);
}

int util_stats(const double *values, size_t n, double *mean, double *stddev, double *min,
               double *max) {
    double sum = 0.0;
    double mu;
    double var = 0.0;
    double lo;
    double hi;
    size_t i;

    if (n == 0) {
        *mean = 0.0;
        *stddev = 0.0;
        *min = 0.0;
        *max = 0.0;
        return 0;
    }

    lo = values[0];
    hi = values[0];
    for (i = 0; i < n; i++) {
        sum += values[i];
        if (values[i] < lo) {
            lo = values[i];
        }
        if (values[i] > hi) {
            hi = values[i];
        }
    }
    mu = sum / (double)n;

    for (i = 0; i < n; i++) {
        double d = values[i] - mu;
        var += d * d;
    }
    var /= (double)n;

    *mean = mu;
    *stddev = sqrt(var);
    *min = lo;
    *max = hi;
    return 0;
}
