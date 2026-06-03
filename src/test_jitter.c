/**
 * @file test_jitter.c
 * @brief jitter test: measure per-epoch TX burst throughput variation.
 *
 * The run duration is split into M epochs of --jitter-epoch ms. Each epoch
 * submits one burst of ~one-epoch worth of samples and times the
 * bladerf_sync_tx() call; burst throughput = samples / elapsed. The coefficient
 * of variation (stddev/mean) across epochs exposes USB scheduling jitter, IRQ
 * storms, and hub congestion.
 *
 * This is intentionally a TX-only measurement (see the spec). In firmware
 * loopback the looped-back RX FIFO is not drained here, so sustained runs can
 * show backpressure as reduced throughput — that backpressure is part of the
 * jitter being characterised (documented in docs/tests.md).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "tests.h"
#include "util.h"

int test_jitter_run(struct bladerf *dev, const struct test_config *cfg,
                    struct test_result *out)
{
    struct jitter_result *r = &out->u.jitter;
    unsigned int nch = cfg->channels_2x ? 2u : 1u;
    double epoch_s = cfg->jitter_epoch_ms / 1000.0;
    uint64_t burst_samples;
    size_t elems;
    int16_t *buf = NULL;
    double *tp_msps = NULL; /* per-epoch throughput */
    double *sorted = NULL;
    uint64_t epoch_count;
    uint64_t collected = 0;
    double start;
    int rc = 0;
    int status;
    uint64_t e;

    out->ran = true;
    out->passed = false;

    epoch_count = (uint64_t)(cfg->duration_s / epoch_s);
    if (epoch_count < 1) {
        epoch_count = 1;
    }

    burst_samples = (uint64_t)((double)cfg->sample_rate * epoch_s);
    if (burst_samples < 1) {
        burst_samples = 1;
    }

    elems = (size_t)burst_samples * 2u * nch;

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_config(dev, stream_layout(true, cfg->channels_2x),
                                BLADERF_FORMAT_SC16_Q11, cfg->buffer_size,
                                cfg->num_transfers)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    buf = util_calloc_checked(elems, sizeof(int16_t));
    tp_msps = util_calloc_checked((size_t)epoch_count, sizeof(double));
    sorted = util_calloc_checked((size_t)epoch_count, sizeof(double));
    if (buf == NULL || tp_msps == NULL || sorted == NULL) {
        rc = -1;
        goto cleanup_bufs;
    }

    if ((status = stream_enable(dev, true, cfg->channels_2x, true)) != 0) {
        rc = -1;
        goto cleanup_bufs;
    }

    start = util_monotonic_now();

    for (e = 0; e < epoch_count; e++) {
        double t0;
        double t1;
        double dt;

        if (g_stop_flag) {
            break;
        }

        t0 = util_monotonic_now();
        status = bladerf_sync_tx(dev, buf, (unsigned int)burst_samples, NULL,
                                 STREAM_TIMEOUT_MS);
        t1 = util_monotonic_now();
        if (status != 0) {
            fprintf(stderr, "[ERROR] bladerf_sync_tx: %s\n", bladerf_strerror(status));
            rc = -1;
            break;
        }

        dt = t1 - t0;
        tp_msps[collected] = dt > 0 ? (double)burst_samples / dt / 1e6 : 0.0;
        collected++;
    }

    if (collected == 0) {
        snprintf(out->summary, sizeof(out->summary), "no epochs measured");
        goto cleanup_enable;
    }

    {
        double mean;
        double stddev;
        double lo;
        double hi;

        util_stats(tp_msps, collected, &mean, &stddev, &lo, &hi);
        memcpy(sorted, tp_msps, collected * sizeof(double));
        util_sort_doubles(sorted, collected);

        r->duration_s = util_monotonic_now() - start;
        r->epoch_ms = cfg->jitter_epoch_ms;
        r->epoch_count = collected;
        r->mean_msps = mean;
        r->stddev_msps = stddev;
        r->min_msps = lo;
        r->max_msps = hi;
        r->peak_to_peak_msps = hi - lo;
        r->cv_pct = mean > 0 ? (stddev / mean) * 100.0 : 0.0;
        r->p95_msps = util_percentile_sorted(sorted, collected, 95.0);
        r->p99_msps = util_percentile_sorted(sorted, collected, 99.0);
        r->max_cv_threshold_pct = cfg->jitter_max_cv;

        if (rc == 0) {
            out->passed = (r->cv_pct < cfg->jitter_max_cv);
        }

        snprintf(out->summary, sizeof(out->summary),
                 "CV %.2f%% (threshold %.1f%%)  delta %.3f Msps p-p", r->cv_pct,
                 cfg->jitter_max_cv, r->peak_to_peak_msps);
    }

cleanup_enable:
    stream_enable(dev, true, cfg->channels_2x, false);
cleanup_bufs:
    free(buf);
    free(tp_msps);
    free(sorted);
cleanup_loopback:
    stream_clear_loopback(dev);

    if (rc != 0 && out->summary[0] == '\0') {
        snprintf(out->summary, sizeof(out->summary), "setup error");
    }
    return rc;
}
