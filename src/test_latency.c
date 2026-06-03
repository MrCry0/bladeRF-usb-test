/**
 * @file test_latency.c
 * @brief latency test: USB round-trip latency through BLADERF_LB_FIRMWARE.
 *
 * Each probe is a burst of --latency-buffer-size samples. The first four int16
 * words encode a 64-bit probe id (low word first) plus a fixed 0xA5A5 marker in
 * the third word so the header is never confused with the zero filler; the rest
 * of the burst is zero. We timestamp the bladerf_sync_tx() of the probe with
 * CLOCK_MONOTONIC, then drain RX (scanning each buffer for the matching header)
 * until the probe reappears, and record the round-trip time.
 *
 * RF/FPGA timestamps are intentionally NOT used: firmware loopback never passes
 * through the FPGA timestamp engine, so only host-side CLOCK_MONOTONIC is
 * meaningful here. The measured RTT includes libbladeRF's host-side transfer
 * queue depth (num_transfers x buffer duration); see docs/tests.md.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream.h"
#include "tests.h"
#include "util.h"

#define LAT_MARKER 0x0000A5A500000000ULL /* marker in word[2] */
#define LAT_PROBE_TIMEOUT_S 1.0           /* per-probe receive deadline */

static void encode_probe(int16_t *words, uint64_t id)
{
    uint64_t seq = LAT_MARKER | id;
    words[0] = (int16_t)(seq & 0xFFFF);
    words[1] = (int16_t)((seq >> 16) & 0xFFFF);
    words[2] = (int16_t)((seq >> 32) & 0xFFFF);
    words[3] = (int16_t)((seq >> 48) & 0xFFFF);
}

/* Find the 4-word header anywhere in an int16 buffer. Returns true on match. */
static bool find_header(const int16_t *buf, unsigned int count, const int16_t *hdr)
{
    unsigned int p;
    if (count < 4) {
        return false;
    }
    for (p = 0; p + 4 <= count; p++) {
        if (buf[p] == hdr[0] && buf[p + 1] == hdr[1] && buf[p + 2] == hdr[2] &&
            buf[p + 3] == hdr[3]) {
            return true;
        }
    }
    return false;
}

int test_latency_run(struct bladerf *dev, const struct test_config *cfg,
                     struct test_result *out)
{
    struct latency_result *r = &out->u.latency;
    unsigned int nch = cfg->channels_2x ? 2u : 1u;
    unsigned int bufsz = cfg->latency_buffer_size;
    unsigned int rx_count = bufsz * nch; /* int16 pairs -> samples; flat scan */
    size_t elems = (size_t)bufsz * 2u * nch;
    int16_t *txbuf = NULL;
    int16_t *rxbuf = NULL;
    double *rtt_us = NULL;
    double *sorted = NULL;
    uint64_t measured = 0;
    uint64_t misses = 0;
    double floor_s;
    double warn_s;
    int rc = 0;
    int status;
    uint64_t i;

    out->ran = true;
    out->passed = false;

    /* Warn when the transfer queue depth dominates the measurement floor. */
    floor_s = (double)cfg->num_transfers * (double)bufsz / (double)cfg->sample_rate;
    warn_s = 0.5 * cfg->latency_max_mean_us / 1e6;
    if (floor_s > warn_s) {
        fprintf(stderr,
                "[WARN] transfer-queue floor ~%.1f ms (num_transfers=%u x "
                "latency_buffer_size=%u / %u sps) is high relative to the %.1f ms "
                "threshold; reduce --num-transfers or --latency-buffer-size for a "
                "lower RTT floor\n",
                floor_s * 1e3, cfg->num_transfers, bufsz, cfg->sample_rate,
                cfg->latency_max_mean_us / 1e3);
    }

    if ((status = stream_set_loopback_firmware(dev)) != 0 ||
        (status = stream_set_sample_rate(dev, false, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_set_sample_rate(dev, true, cfg->channels_2x, cfg->sample_rate)) != 0 ||
        (status = stream_config(dev, stream_layout(false, cfg->channels_2x),
                                BLADERF_FORMAT_SC16_Q11, bufsz, cfg->num_transfers)) != 0 ||
        (status = stream_config(dev, stream_layout(true, cfg->channels_2x),
                                BLADERF_FORMAT_SC16_Q11, bufsz, cfg->num_transfers)) != 0) {
        rc = -1;
        goto cleanup_loopback;
    }

    txbuf = util_calloc_checked(elems, sizeof(int16_t));
    rxbuf = util_calloc_checked(elems, sizeof(int16_t));
    rtt_us = util_calloc_checked((size_t)cfg->latency_probes, sizeof(double));
    sorted = util_calloc_checked((size_t)cfg->latency_probes, sizeof(double));
    if (txbuf == NULL || rxbuf == NULL || rtt_us == NULL || sorted == NULL) {
        rc = -1;
        goto cleanup_bufs;
    }

    if ((status = stream_enable(dev, false, cfg->channels_2x, true)) != 0 ||
        (status = stream_enable(dev, true, cfg->channels_2x, true)) != 0) {
        rc = -1;
        goto cleanup_bufs;
    }

    for (i = 0; i < cfg->latency_probes; i++) {
        int16_t hdr[4];
        double t_tx;
        bool found = false;

        if (g_stop_flag) {
            break;
        }

        encode_probe(hdr, i + 1);
        memset(txbuf, 0, elems * sizeof(int16_t));
        txbuf[0] = hdr[0];
        txbuf[1] = hdr[1];
        txbuf[2] = hdr[2];
        txbuf[3] = hdr[3];

        t_tx = util_monotonic_now();
        status = bladerf_sync_tx(dev, txbuf, bufsz, NULL, STREAM_TIMEOUT_MS);
        if (status != 0) {
            fprintf(stderr, "[ERROR] bladerf_sync_tx: %s\n", bladerf_strerror(status));
            rc = -1;
            break;
        }

        /* Drain RX until the probe reappears or the deadline passes. */
        while (!g_stop_flag) {
            double t_rx;
            status = bladerf_sync_rx(dev, rxbuf, bufsz, NULL, STREAM_TIMEOUT_MS);
            t_rx = util_monotonic_now();
            if (status != 0) {
                fprintf(stderr, "[ERROR] bladerf_sync_rx: %s\n", bladerf_strerror(status));
                rc = -1;
                break;
            }
            if (find_header(rxbuf, rx_count * 2u, hdr)) {
                if (i >= cfg->latency_warmup) {
                    rtt_us[measured++] = (t_rx - t_tx) * 1e6;
                }
                found = true;
                break;
            }
            if ((t_rx - t_tx) > LAT_PROBE_TIMEOUT_S) {
                break;
            }
        }

        if (rc != 0) {
            break;
        }
        if (!found) {
            misses++;
        }
    }

    r->probe_count = cfg->latency_probes;
    r->warmup_probes = cfg->latency_warmup;
    r->measured_probes = measured;
    r->buffer_size_samples = bufsz;
    r->max_mean_threshold_us = cfg->latency_max_mean_us;

    if (measured > 0) {
        double mean;
        double stddev;
        double lo;
        double hi;

        util_stats(rtt_us, measured, &mean, &stddev, &lo, &hi);
        memcpy(sorted, rtt_us, measured * sizeof(double));
        util_sort_doubles(sorted, measured);

        r->mean_rtt_us = mean;
        r->stddev_rtt_us = stddev;
        r->min_rtt_us = lo;
        r->max_rtt_us = hi;
        r->p50_rtt_us = util_percentile_sorted(sorted, measured, 50.0);
        r->p95_rtt_us = util_percentile_sorted(sorted, measured, 95.0);
        r->p99_rtt_us = util_percentile_sorted(sorted, measured, 99.0);

        if (rc == 0) {
            out->passed = (mean < cfg->latency_max_mean_us);
        }

        snprintf(out->summary, sizeof(out->summary),
                 "mean RTT %.0f us  p99 %.0f us (%llu probes%s)", r->mean_rtt_us,
                 r->p99_rtt_us, (unsigned long long)measured,
                 misses > 0 ? ", some misses" : "");
    } else {
        snprintf(out->summary, sizeof(out->summary),
                 "no probes measured (%llu misses)", (unsigned long long)misses);
    }

    stream_enable(dev, true, cfg->channels_2x, false);
    stream_enable(dev, false, cfg->channels_2x, false);
cleanup_bufs:
    free(txbuf);
    free(rxbuf);
    free(rtt_us);
    free(sorted);
cleanup_loopback:
    stream_clear_loopback(dev);

    if (rc != 0 && out->summary[0] == '\0') {
        snprintf(out->summary, sizeof(out->summary), "setup error");
    }
    return rc;
}
