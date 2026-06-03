# Test specifications

All tests run through `BLADERF_LB_FIRMWARE` — the FX3 firmware loopback, which
echoes the TX bulk endpoint back to the RX bulk endpoint entirely inside the USB
microcontroller. There is no RF and no FPGA DSP path, so every measurement
characterises the USB transport, the host controller, and the cable.

Bandwidth is reported in **MB/s** (megabytes per second) unless stated
otherwise. One SC16Q11 sample is 4 bytes (two `int16`, I and Q); for 2-channel
MIMO multiply byte rates by 2.

A general note on firmware loopback that shapes every streaming test: **the
loopback is not paced by the configured sample rate.** Data moves at whatever
the USB link and FX3 FIFO sustain. The configured sample rate is still set on
the RFIC, and used as the reference for efficiency/ratio calculations, but it
does not throttle the byte stream. Healthy SuperSpeed links therefore often show
throughput well above the configured sample rate.

---

## `usb-speed` — USB speed tier detection

**Purpose.** A sanity gate before any bandwidth-dependent test: detect whether
the device enumerated at USB 3.0 SuperSpeed or USB 2.0 High-Speed and warn if
the link cannot carry the bandwidth implied by the configured sample rate.

**Method.** Query `bladerf_device_speed()` and map it to a tier. (Note: the tier
comes from `bladerf_device_speed()`, not a `usb_speed` field of
`bladerf_get_devinfo()` — that field does not exist in libbladeRF.) For each tier
the test uses a theoretical wire bandwidth and a practical usable ceiling after
USB protocol overhead:

| Tier            | Theoretical | Practical ceiling |
|-----------------|-------------|-------------------|
| SuperSpeed (3.0)| 625 MB/s    | 375 MB/s          |
| High-Speed (2.0)| 60 MB/s     | 45 MB/s           |
| Unknown         | 0           | 0                 |

Required bandwidth = `sample_rate × 4 × channels / 1e6` MB/s.

**Pass / fail.** Pass when the practical ceiling ≥ required bandwidth. On
failure the test also prints a loud `[WARN]` to stderr, because an insufficient
link invalidates the other tests even if `usb-speed` itself is skipped.

**Expected ranges.** A bladeRF on SuperSpeed easily carries 10 Msps (40 MB/s).
On High-Speed, 10 Msps (40 MB/s) is right at the edge of the 45 MB/s ceiling and
any higher sample rate will fail.

**JSON fields.** `usb_speed`, `usb_speed_raw`, `theoretical_max_mbps`,
`practical_ceiling_mbps`, `required_mbps_at_sample_rate`, `sufficient`, `passed`.

---

## `throughput` — sustained USB bandwidth

**Purpose.** Measure the achieved TX and RX sample rate over `--duration`.

**Method.** Enable firmware loopback. Run TX and RX on separate threads, each
with its own sync context. TX fills buffers with a constant pattern
(`0x1234`/`0x5678` alternating `int16`) and calls `bladerf_sync_tx` in a tight
loop; RX calls `bladerf_sync_rx`. Each thread counts samples and its own elapsed
time. Rates: `samples / elapsed`. Throughput (MB/s) = rate(Msps) × 4. Efficiency
= rate ÷ configured sample rate.

**Pass / fail.** Pass when both TX and RX efficiency ≥ 90%.

**Caveats.** Because loopback is not sample-rate-paced, efficiency can exceed
100% (the link is faster than the configured rate); that still passes. Running
full-rate TX and RX simultaneously puts bulk-OUT and bulk-IN traffic on the same
USB3 link, so the aggregate can saturate the host controller and either direction
can be starved — surfacing as reduced throughput or transfer timeouts. This is a
real property of the link under test. If you want a cleaner one-way figure, raise
`--buffer-size` (e.g. 32768) and/or lower the sample rate.

**JSON fields.** `duration_s`, `configured_sample_rate_sps`, `tx_samples`,
`rx_samples`, `tx_rate_msps`, `rx_rate_msps`, `tx_throughput_mbps`,
`rx_throughput_mbps`, `tx_efficiency_pct`, `rx_efficiency_pct`, `passed`.

---

## `integrity` — data integrity / pattern test

**Purpose.** Verify that data written to TX is received bit-perfect through
firmware loopback — a pure USB integrity check with no RF noise.

**Method.** TX a self-describing counter pattern: for absolute sample index `k`,
`i = k & 0x7FF` and `q = (k >> 11) & 0x7FF`. Both stay within the SC16Q11 range
(−2048..2047), and the low 22 bits of `k` are recoverable from a single sample.

The receiver does not store the TX buffer. It runs an **alignment phase**: in the
first RX buffer it scans for a position whose reconstructed counter
`c = i | (q << 11)` is self-consistent across a short run, locks onto it, and
records the offset. Thereafter it predicts each sample from the running counter
and compares. The alignment window is at most `buffer_size` samples.

The TX feeder runs on its own thread; after the verify phase the receiver keeps
draining until TX stops, so TX never blocks on a full FIFO during teardown.

**Pass / fail.** With `--integrity-max-errors 0` (default), the test stops at the
first error and passes only with zero errors. With a positive threshold `n`, it
stops once `n` errors are seen and passes if the error count stayed below `n`.

**Caveats.** Verification treats the stream as a flat SC16Q11 sequence, which is
exact for SISO. MIMO (`--channels-2x`) channel interleaving is not separately
validated. A single dropped sample (as opposed to a corrupted one) shifts the
prediction and shows up as an error — appropriate for a strict integrity test.

**JSON fields.** `duration_s`, `samples_checked`, `error_count`,
`first_error_offset` (−1 if none), `ber`, `alignment_offset` (−1 if never
locked), `passed`.

---

## `overruns` — overrun / underrun rate

**Purpose.** Measure how often the streaming pipeline loses sync under sustained
load — the primary field failure mode.

**Method.** Enable firmware loopback and stream TX and RX concurrently using the
`BLADERF_FORMAT_SC16_Q11_META` format. After each `bladerf_sync_rx`, the
metadata `status` field is checked for `BLADERF_META_STATUS_OVERRUN`; after each
`bladerf_sync_tx`, for `BLADERF_META_STATUS_UNDERRUN`. A `BLADERF_ERR_TIME_PAST`
return is also counted as an overrun event. TX uses `BLADERF_META_FLAG_TX_NOW`
and RX uses `BLADERF_META_FLAG_RX_NOW`, so neither side manages timestamps. The
time of the first event in each direction is recorded.

> Implementation note: the spec describes the async callback API for this test;
> this implementation uses the synchronous-with-metadata path instead. It yields
> the same overrun/underrun event counts while keeping the whole tool on one
> streaming model (see [architecture.md](architecture.md)).

**Pass / fail.** Pass with zero overruns **and** zero underruns over the run.

**JSON fields.** `duration_s`, `rx_overrun_count`, `tx_underrun_count`,
`rx_overrun_rate_per_sec`, `tx_underrun_rate_per_sec`, `first_rx_overrun_s`
(−1 if none), `first_tx_underrun_s` (−1 if none), `passed`.

---

## `jitter` — throughput instability

**Purpose.** Measure variation in per-burst throughput to expose USB scheduling
jitter, OS interference (IRQ storms, scheduler preemption), and hub congestion.

**Method.** Split `--duration` into `M = floor(duration / epoch)` epochs of
`--jitter-epoch` ms. Each epoch submits one TX burst of ≈ one epoch worth of
samples and times the `bladerf_sync_tx` call; burst throughput = samples ÷
elapsed. Across epochs the test computes mean, stddev, min, max, peak-to-peak,
coefficient of variation `CV = stddev/mean × 100`, and the p95/p99 percentiles.

This is intentionally a TX-only measurement. In firmware loopback the looped-back
RX FIFO is not drained here, so on long runs backpressure can reduce throughput —
that backpressure is part of the jitter being characterised.

**Pass / fail.** Pass when `CV < --jitter-max-cv` (default 5.0%).

**JSON fields.** `duration_s`, `epoch_ms`, `epoch_count`, `mean_msps`,
`stddev_msps`, `min_msps`, `max_msps`, `peak_to_peak_msps`, `cv_pct`, `p95_msps`,
`p99_msps`, `max_cv_threshold_pct`, `passed`.

---

## `latency` — USB round-trip latency

**Purpose.** Measure the time from submitting a uniquely tagged TX burst to
seeing it return in the RX stream: the end-to-end USB round-trip through the FX3
loopback (bulk OUT → FX3 FIFO → bulk IN → host delivery).

**Why host timing, not RF timestamps.** Firmware loopback never passes through
the FPGA timestamp engine, so hardware timestamps are meaningless here. The test
uses `CLOCK_MONOTONIC` on the host exclusively. The measured RTT is
`t_rx_host − t_tx_host`.

**Method.** Configure TX and RX with `--latency-buffer-size` (default 256) to
minimise buffering delay. Each probe is a burst whose first four `int16` words
encode a 64-bit probe id (low word first) together with a fixed `0xA5A5` marker
so the header is never mistaken for the zero filler; the rest is zero. For each
of `--latency-probes` probes: timestamp, `bladerf_sync_tx`, then drain RX
(scanning each buffer for the matching header) until the probe reappears, and
record `(t_rx − t_tx) × 1e6` µs. The first `--latency-warmup` probes are
discarded from the statistics (pipeline fill). Reported stats: mean, stddev,
min, max, p50, p95, p99.

**Pass / fail.** Pass when `mean_rtt_us < --latency-max-mean-us` (default
50 000 µs = 50 ms). A healthy SuperSpeed round-trip is typically 2–15 ms,
depending on transfer size and host controller.

**Important caveat — the buffering floor.** The RTT includes libbladeRF's
host-side transfer queue depth: `num_transfers × buffer duration`. With
`num_transfers = 16` and 8192-sample buffers at 10 Msps, each transfer holds
~0.8 ms and 16 in flight ≈ a 13 ms floor. This is not a bug. For a lower floor,
reduce `--num-transfers` and `--latency-buffer-size`. The test emits a `[WARN]`
when `num_transfers × latency_buffer_size / sample_rate` exceeds half the mean
threshold.

**JSON fields.** `probe_count`, `warmup_probes`, `measured_probes`,
`buffer_size_samples`, `mean_rtt_us`, `stddev_rtt_us`, `min_rtt_us`,
`max_rtt_us`, `p50_rtt_us`, `p95_rtt_us`, `p99_rtt_us`, `max_mean_threshold_us`,
`passed`.

---

## Known environmental limitations

- **Bidirectional saturation.** Full-rate TX and RX simultaneously place bulk-OUT
  and bulk-IN traffic on the same USB3 link. On host controllers that cannot
  sustain the combined rate, the streaming tests (`throughput`, `integrity`,
  `overruns`) will report overruns, reduced throughput, or transfer timeouts.
  This is a genuine measurement of the link, not a tool defect.
- **libbladeRF teardown wedge.** At high USB rates an internal sync worker can
  overrun and wedge inside libusb so that libbladeRF's own teardown blocks. The
  tool's watchdog (see [architecture.md](architecture.md)) bounds every test and
  force-exits with code 2 if this happens; the next invocation opens the device
  cleanly. Larger `--buffer-size` values make this far less likely.
