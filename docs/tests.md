# Test specifications

All tests except [`tx-2x-*`](#tx-2x-sc8-tx-2x-packed-tx-2x-sc12--2-channel-tx-at-6144-msps)
run through `BLADERF_LB_FIRMWARE` — the FX3 firmware loopback, which
echoes the TX bulk endpoint back to the RX bulk endpoint entirely inside the USB
microcontroller. The samples never reach the FPGA or the RF path, so every
measurement characterises the USB transport, the host controller, and the cable.

> **The loopback tests still enable a transmitter.** Streaming needs the TX
> channel on: TX1, or TX1 and TX2 with `--channels-2x`. No samples are
> transmitted and the TX gain is set to its minimum, but some carrier leakage at
> the TX frequency is possible. The previous gain is restored afterwards.
> `usb-speed` enables nothing.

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
the device enumerated at USB 3.0 SuperSpeed or USB 2.0 High-Speed and warn if the
link cannot carry a **full-rate** bladeRF stream.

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

The gate is a **fixed reference rate of 61.44 Msps** — the AD9361's maximum
16-bit (SC16Q11) sample rate — rather than the configured `--sample-rate`, so the
test answers "can this link carry a full-rate bladeRF stream?" regardless of how
the other tests are configured. Required bandwidth =
`61.44e6 × 4 × channels / 1e6` MB/s = 245.76 MB/s (SISO), 491.52 MB/s (MIMO).

**Pass / fail.** Pass when the practical ceiling ≥ required bandwidth. On
failure the test also prints a loud `[WARN]` to stderr, because an insufficient
link invalidates the other tests even if `usb-speed` itself is skipped.

**Expected ranges.** SuperSpeed (375 MB/s) comfortably covers the 245.76 MB/s a
full-rate SISO stream needs, and also a 491.52 MB/s 2-channel stream. High-Speed
(45 MB/s) cannot carry full rate and fails — a bladeRF on a USB 2.0 port is the
canonical FAIL.

**JSON fields.** `usb_speed`, `usb_speed_raw`, `theoretical_max_mbytes_per_sec`,
`practical_ceiling_mbytes_per_sec`, `test_rate_msps`,
`required_mbytes_per_sec_at_test_rate`, `sufficient`, `passed`.

---

## `throughput` — sustained USB bandwidth

**Purpose.** Measure the achieved TX and RX throughput over `--duration`, in both
sample rate (Msps) and byte rate (MB/s).

**Method.** Enable firmware loopback. Run async TX and RX streams, each on its
own thread. The TX callback fills a constant pattern (`0x1234`/`0x5678`
alternating `int16`); each callback counts the samples it moves. Rates:
`samples / elapsed`; byte rate (MB/s) = rate(Msps) × 4; efficiency = rate ÷
configured sample rate. Both the Msps and MB/s figures appear in the human report
and the JSON.

**Pass / fail.** Pass when both TX and RX efficiency ≥ 90%.

**Caveats.** Because loopback is not sample-rate-paced, efficiency can far exceed
100% — the link runs at full USB speed, so on a healthy SuperSpeed host both
directions typically report well above the configured rate (e.g. ~80 Msps for a
10 Msps configuration), which still passes. Full-rate TX and RX share one USB3
link (bulk-OUT + bulk-IN); on a host controller that cannot sustain the combined
rate, throughput drops or the `overruns` test shows events. The async streaming
model keeps both directions flowing without the FIFO stalls or teardown hangs the
synchronous API exhibited here.

**JSON fields.** `duration_s`, `configured_sample_rate_sps`, `tx_samples`,
`rx_samples`, `tx_rate_msps`, `rx_rate_msps`, `tx_throughput_mbytes_per_sec`,
`rx_throughput_mbytes_per_sec`, `tx_efficiency_pct`, `rx_efficiency_pct`,
`passed`.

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

TX and RX run as concurrent async streams. The TX callback fills each buffer
with the continuous counter (continuing across buffers); the RX callback runs the
alignment-and-verify above. The buffers libbladeRF submits before the first TX
callback carry no pattern, so the alignment scan skips them at startup.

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

**Method.** Enable firmware loopback and run concurrent async TX and RX streams.
As in the libbladeRF reference loopback test, each callback inspects the
`meta->status` field: the RX callback counts `BLADERF_META_STATUS_OVERRUN`, the
TX callback counts `BLADERF_META_STATUS_UNDERRUN`. The time of the first event in
each direction is recorded.

**Pass / fail.** Pass with zero overruns **and** zero underruns over the run.

**JSON fields.** `duration_s`, `rx_overrun_count`, `tx_underrun_count`,
`rx_overrun_rate_per_sec`, `tx_underrun_rate_per_sec`, `first_rx_overrun_s`
(−1 if none), `first_tx_underrun_s` (−1 if none), `passed`.

---

## `jitter` — throughput instability

**Purpose.** Measure variation in per-burst throughput to expose USB scheduling
jitter, OS interference (IRQ storms, scheduler preemption), and hub congestion.

**Method.** A continuous async TX stream (drained by a concurrent async RX
stream so the loopback FIFO never stalls) runs for the whole `--duration`. The TX
callback accumulates a shared atomic sample counter. The main thread samples that
counter at each epoch boundary — `M = floor(duration / epoch)` epochs of
`--jitter-epoch` ms — and computes that epoch's throughput as
`Δsamples / Δtime`. Across epochs the test computes mean, stddev, min, max,
peak-to-peak, coefficient of variation `CV = stddev/mean × 100`, and the p95/p99
percentiles.

Sampling the continuous pipeline (rather than timing isolated bursts) is what
exposes USB scheduling jitter: a stall in any epoch shows up directly as that
epoch's reduced throughput.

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

**Method.** Run concurrent async TX and RX streams with a small buffer size
(`--latency-buffer-size`, default 2048 — the async-API minimum, rounded up to a
multiple of 2048). Every TX buffer begins with a probe header: two samples
encoding a 32-bit sequence number followed by a fixed `0xA5A5`/`0xA5A5` marker so
it is never mistaken for the zero filler. When the TX callback emits sequence N
it records `t_tx[N]` from `CLOCK_MONOTONIC`. The RX callback scans each received
buffer for the marker, recovers N, and records `(t_rx − t_tx[N]) × 1e6` µs. The
first `--latency-warmup` matches are discarded (pipeline fill); collection stops
after `--latency-probes` matches. Reported stats: mean, stddev, min, max, p50,
p95, p99.

**Pass / fail.** Pass when `mean_rtt_us < --latency-max-mean-us` (default
50 000 µs = 50 ms). A healthy SuperSpeed round-trip through firmware loopback is
typically well under a millisecond at the default buffer size.

**Important caveat — the buffering floor.** The RTT includes libbladeRF's
host-side transfer queue depth: `num_transfers × buffer duration`. This is not a
bug. For a lower floor, reduce `--num-transfers` and `--latency-buffer-size`. The
test emits a `[WARN]` when `num_transfers × latency_buffer_size / sample_rate`
exceeds half the mean threshold.

**JSON fields.** `probe_count`, `warmup_probes`, `measured_probes`,
`buffer_size_samples`, `mean_rtt_us`, `stddev_rtt_us`, `min_rtt_us`,
`max_rtt_us`, `p50_rtt_us`, `p95_rtt_us`, `p99_rtt_us`, `max_mean_threshold_us`,
`passed`.

---

## `tx-2x-sc8`, `tx-2x-packed`, `tx-2x-sc12` — 2-channel TX at 61.44 Msps

> **These tests enable both RF transmitters.** They send zero-valued samples, or
> the file given with `--tx-2x-sc12-file`, at the minimum TX gain. Terminate the
> TX ports or connect them to suitable equipment first. They are not part of
> `all` and run only when named in `--tests`.

**Purpose.** Verify that the host and the USB link can feed both TX channels at
61.44 Msps each. In plain SC16 Q11 that needs 491.52 MB/s, more than SuperSpeed
carries, so the tests cover the smaller sample formats:

| Test           | Format                           | Bytes/sample | Required    | FPGA      |
|----------------|----------------------------------|--------------|-------------|-----------|
| `tx-2x-sc8`    | `BLADERF_FORMAT_SC8_Q7`          | 2            | 245.76 MB/s | ≥ v0.15.0 |
| `tx-2x-packed` | `BLADERF_FORMAT_SC16_Q11_PACKED` | 3            | 368.64 MB/s | ≥ v0.16.0 |
| `tx-2x-sc12`   | `BLADERF_FORMAT_SC12_Q11_PACKED` | 3            | 368.64 MB/s | ≥ v0.16.0 |

The two packed tests put the same bytes on the wire. With `SC16_Q11_PACKED` the
application provides 16-bit samples and libbladeRF packs each buffer on the
host. With `SC12_Q11_PACKED` the buffers go to the device unchanged: neither this
tool nor libbladeRF packs or unpacks samples. If only `tx-2x-packed` is too slow, the
conversion is the limit. If both are, the limit is elsewhere: the host controller,
the USB link, or the path from the USB controller to the FPGA on the board.

**Why no loopback.** Firmware loopback bypasses the FPGA, so it is not paced by
the sample clock and does not exercise the sample format. With loopback off the
FPGA consumes samples at exactly the configured rate.

**Method.** Disable loopback, set 61.44 Msps, set both TX channels to minimum
gain, and run one async TX stream with the `BLADERF_TX_X2` layout. The achieved
rate is computed from the buffers completed between the first and the last
completion. The previous gain is restored afterwards. The channel count and the
sample rate are fixed; `--channels-2x`, `--sample-rate` and `--buffer-size` are
ignored. `--tx-2x-buffer-size` counts samples of both channels together and is
rounded up to a multiple of 8192, so that each buffer fills whole USB buffers in
every format. With the defaults the queue holds about 8.5 ms of samples.

**Sample file.** `--tx-2x-sc12-file <path>` makes `tx-2x-sc12` transmit a raw
file instead of zeros. The file holds samples exactly as they go to the device:
3 bytes per sample as a little-endian 24-bit word, I in bits 11..0 and Q in bits
23..12, both two's complement, with the channels interleaved (TX1 sample 0, TX2
sample 0, TX1 sample 1, ...). It is read into the stream buffers before streaming
starts, so disk speed does not affect the result, and it repeats until the test
ends. Only whole stream buffers are used (196608 bytes each by default): the rest
of the file is ignored, and a shorter file is an error. At most about 1 GiB is
loaded. The other two tests always send zeros.

**Pass / fail.** Pass when the achieved rate is within ±0.5% of 61.44 Msps per
channel and the stream ends without an error. A low rate means the transmitter
was starved. A high rate means the FPGA is not reading the stream as the
requested format.

**Requirements.** A bladeRF 2.0. `tx-2x-packed` also needs a libbladeRF that
supports packed asynchronous streams; releases up to 2025.10 define the format
but reject it in `bladerf_init_stream()`. `tx-2x-sc12` needs a libbladeRF that
has `BLADERF_FORMAT_SC12_Q11_PACKED`, which is detected at build time. If a
requirement is not met the test fails with an "unsupported" message, and the
remaining tests still run.

**Caveats.** libbladeRF does not report underruns to async callbacks for these
formats, so starvation shows up only as a reduced average rate. Isolated
underruns that add up to less than 0.5% of the run are not detected. The content
of the transmitted samples is not verified.

**JSON fields.** `format`, `source` (`zeros` or the file path), `source_bytes`,
`loopback_mode`, `supported`, `duration_s`,
`sample_rate_sps` (per channel), `channels`, `wire_bytes_per_sample`,
`buffer_size_samples`, `tx_samples` (all channels), `tx_rate_msps` (per
channel), `tx_throughput_mbytes_per_sec`, `required_mbytes_per_sec`,
`rate_error_pct`, `tolerance_pct`, `passed`. The measured fields are 0 when
`supported` is false.

---

## Known environmental limitations

- **Bidirectional saturation.** Full-rate TX and RX simultaneously place bulk-OUT
  and bulk-IN traffic on the same USB3 link. On host controllers that cannot
  sustain the combined rate, the streaming tests will report overruns or reduced
  throughput. This is a genuine measurement of the link, not a tool defect.
- **Shutdown timeout (benign).** Once one direction stops, the FX3 stops echoing,
  so the other direction's in-flight async transfers can return
  `BLADERF_ERR_TIMEOUT` while draining at shutdown. The tool treats that as a
  successful completion (see `async_status_ok` in
  [architecture.md](architecture.md)), since it only happens after the test's
  measurement window.
- **Watchdog backstop.** A per-test watchdog still bounds every test and
  force-exits with code 2 (flushing a partial report) if any libbladeRF/libusb
  call were to hang unexpectedly. With the asynchronous streaming model this is a
  safety net, not a routinely-hit path.
