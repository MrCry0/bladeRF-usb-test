# Claude Code Prompt: bladerf-usb-tester

> Multi-stage development plan for a C CLI tool that stress-tests the USB link
> of bladeRF SDR hardware using libbladeRF digital loopback mode.
> Build system: Meson + Ninja. Packaging: deb + rpm.

---

## Context and design constraints

- Language: **C (C11)**
- Build system: **Meson + Ninja**
- Library: **libbladeRF** — support both local (source tree) and system-installed.
  Use a Meson `dependency()` with a `fallback` to a wrap file for the local case.
- Output modes (CLI flags):
  - `--json` — machine-readable JSON report to stdout
  - `--report` — human-readable plain-text report to stdout
  - Both flags may be active simultaneously (JSON to one FD, report to another, or interleaved — keep them separable).
- Device selection (mutually exclusive, optional):
  - `--serial <hex>` — open device by serial number
  - `--instance <n>` — open device by instance index
  - If neither is given, open the first available device.
- All tests share common CLI knobs:
  - `--duration <seconds>` — how long each test runs (float, default 5.0)
  - `--sample-rate <sps>` — sample rate in samples/second (default 10000000)
  - `--num-transfers <n>` — libbladeRF async transfer count (default 16)
  - `--buffer-size <samples>` — samples per transfer buffer (default 8192)
  - `--tests <list>` — comma-separated list of test names to run, or `all`
- Exit codes: 0 = all tests passed, 1 = at least one test failed, 2 = fatal/init error.
- No interactive mode. No ncurses. No color unless `--color` is explicitly passed.
- Every function returns an explicit error code; no `exit()` inside library code.
- Use `CLOCK_MONOTONIC` for all timing. Never use `gettimeofday`.
- All heap allocations checked; on OOM print to stderr and return error, never abort silently.
- The loopback mode used throughout is `BLADERF_LB_FIRMWARE` (FX3-side, pure USB,
  no RF path). The tool must call `bladerf_is_loopback_mode_supported()` at startup
  and abort with a clear error if the mode is not available on the attached device.

---

## Stage 1 — Documentation and project skeleton

**Goal:** produce all documentation and the full project skeleton (build files,
packaging metadata, directory layout) with no functional C code yet beyond
a stub `main()` that prints `--help` output and exits 0.

### 1.1 — Files to create

```
bladerf-usb-tester/
├── README.md
├── CHANGELOG.md
├── LICENSE          (GPL-2)
├── meson.build      (top-level)
├── meson.options
├── subprojects/
│   └── libbladeRF.wrap   (optional fallback to local build)
├── src/
│   ├── meson.build
│   ├── main.c           (stub: parse --help, print usage, exit 0)
│   ├── device.h/.c      (stub: open/close/select device)
│   ├── tests.h          (enum of test IDs + result struct definitions)
│   ├── report.h/.c      (stub: JSON + human-readable output)
│   └── util.h/.c        (stub: timing helpers, error string, safe alloc)
├── packaging/
│   ├── deb/
│   │   ├── control
│   │   ├── rules
│   │   └── changelog
│   └── rpm/
│       └── bladerf-usb-tester.spec
└── docs/
    ├── architecture.md
    ├── tests.md
    └── packaging.md
```

### 1.2 — README.md must contain

- One-line description: "USB link throughput and stability tester for bladeRF SDR
  devices using libbladeRF digital loopback mode."
- Build instructions (system libbladeRF and local/fallback paths).
- Install instructions.
- Full CLI reference (all flags, all test names, output format examples).
- Short description of each implemented test with what it measures and what
  the pass/fail criteria are.
- Example invocations.

### 1.3 — docs/tests.md must contain

Detailed specification for each of the 6 tests (see Stages 2–4):
- Name, ID string (used with `--tests`), purpose.
- What is measured, what units.
- Pass/fail criteria and how thresholds are determined.
- Expected value ranges for a healthy USB 3.0 SuperSpeed link vs. USB 2.0 HS.
- Caveats and known limitations.

### 1.4 — docs/architecture.md must contain

- Module breakdown (device, tests, report, util).
- Data flow: open → configure loopback → run selected tests in sequence → report → close.
- Result struct layout (JSON schema).
- How timing is done (CLOCK_MONOTONIC, how throughput is calculated).
- Notes on libbladeRF async streaming model and how the tool uses sync API for simplicity.

### 1.5 — Meson build

`meson.build` requirements:
- `project('bladerf-usb-tester', 'c', version: '0.1.0', default_options: ['c_std=c11', 'warning_level=2'])`
- Option `bladerf_source` in `meson.options`: `'system'` (default) or `'local'`.
  - `'system'`: `dependency('libbladeRF')`
  - `'local'`: `dependency('libbladeRF', fallback: ['libbladeRF', 'libbladeRF_dep'])`
- Link math (`-lm`) explicitly.
- Install the binary to `${prefix}/bin`.
- Generate a `pkg-config`-style version file for packaging scripts.

### 1.6 — Packaging

**deb** (`packaging/deb/`):
- `control`: Package name `bladerf-usb-tester`, Section `science`, depends on
  `libbladerf2 (>= 2.2.0)`, `libc6`.
- `rules`: invoke `meson setup` + `ninja` + `DESTDIR` install.
- `changelog`: one entry for `0.1.0-1`.

**rpm** (`packaging/rpm/bladerf-usb-tester.spec`):
- Standard spec with `%build` (meson + ninja), `%install` (DESTDIR), `%files`.
- Requires: `libbladeRF >= 2.2.0`.

### 1.7 — Stub main.c

Must compile cleanly. Must print a well-formatted `--help` that lists all flags
from Stages 2–4 (they are already defined in the spec). Must detect device and
print `No device found` gracefully if no bladeRF is attached.

---

## Stage 2 — Three core tests

**Goal:** implement three fully functional tests. The project must build and run
these tests end-to-end. All output (JSON + human-readable) must be complete.

### Test 1: `usb-speed` — USB speed tier detection

**Purpose:** Sanity gate before any bandwidth test. Detects whether the device
is running on USB 3.0 SuperSpeed or USB 2.0 High-Speed and warns if the link
cannot sustain the requested sample rate.

**Implementation:**
- Call `bladerf_get_devinfo()`, inspect `usb_speed` field:
  - `BLADERF_DEVICE_SPEED_SUPER` → USB 3.0 SS (5 Gbit/s).
  - `BLADERF_DEVICE_SPEED_HIGH` → USB 2.0 HS (480 Mbit/s).
  - Anything else → unknown.
- Compute theoretical max throughput for the detected speed tier
  (use 60% of raw wire bandwidth as practical ceiling: SS ≈ 375 MB/s usable,
  HS ≈ 45 MB/s usable after USB protocol overhead).
- Compute required bandwidth for the configured sample rate:
  `required_bytes_per_sec = sample_rate × 4` (SC16Q11, 2 × int16 per sample).
  For 2-channel MIMO multiply by 2.
- **Pass**: link tier can sustain required bandwidth.
- **Fail**: theoretical ceiling is below required bandwidth (emit a clear warning
  even if this test is skipped and another test is run).

**JSON output fields:**
```json
{
  "test": "usb-speed",
  "usb_speed": "SuperSpeed",           // or "HighSpeed", "Unknown"
  "usb_speed_raw": 3,                  // raw bladerf enum value
  "theoretical_max_mbps": 3000,
  "practical_ceiling_mbps": 375,
  "required_mbps_at_sample_rate": 40,
  "sufficient": true,
  "passed": true
}
```

---

### Test 2: `throughput` — Sustained USB bandwidth

**Purpose:** measure actual achieved TX and RX sample rates in `BLADERF_LB_FIRMWARE`
mode over the configured duration.

**Implementation:**
- Enable `BLADERF_LB_FIRMWARE`.
- Open synchronous streams for TX and RX.
- TX loop: fill buffers with a constant pattern (0x1234, 0x5678 alternating int16),
  submit via `bladerf_sync_tx()` in a tight loop, count submitted samples and
  elapsed wall-clock time.
- RX loop (concurrent thread, use `pthread`): receive via `bladerf_sync_rx()`,
  count received samples and elapsed time.
- Run for `--duration` seconds.
- Calculate:
  - `tx_rate_msps = tx_samples / duration / 1e6`
  - `rx_rate_msps = rx_samples / duration / 1e6`
  - `tx_throughput_mbps = tx_rate_msps × 4` (bytes per SC16Q11 sample)
  - `rx_throughput_mbps = rx_rate_msps × 4`
- **Pass**: both TX and RX achieved ≥ 90% of the configured sample rate.

**JSON output fields:**
```json
{
  "test": "throughput",
  "duration_s": 5.0,
  "configured_sample_rate_sps": 10000000,
  "tx_samples": 49876543,
  "rx_samples": 49801234,
  "tx_rate_msps": 9.975,
  "rx_rate_msps": 9.960,
  "tx_throughput_mbps": 39.9,
  "rx_throughput_mbps": 39.84,
  "tx_efficiency_pct": 99.75,
  "rx_efficiency_pct": 99.60,
  "passed": true
}
```

---

### Test 3: `integrity` — Data integrity / pattern test

**Purpose:** verify that data written to the TX path is received bit-perfect
through `BLADERF_LB_FIRMWARE` — a pure USB integrity test with no RF noise.

**Implementation:**
- Enable `BLADERF_LB_FIRMWARE`.
- Generate a TX buffer filled with a repeating deterministic counter pattern:
  `int16_t i_sample = (int16_t)(n & 0x7FF)`, `int16_t q_sample = (int16_t)((n >> 11) & 0x7FF)`
  where n is the sample index modulo 2048. This stays within SC16Q11 range (−2048..2047)
  and is easy to verify without storing the full TX buffer.
- TX for `--duration` seconds (or until `--integrity-max-errors <n>` errors seen,
  default stop-on-first).
- RX simultaneously; for each received sample recompute the expected value from
  the RX sample counter and compare. Count mismatches.
- Track: first error offset (sample index), total errors, total samples checked.
- **Pass**: zero errors (or below `--integrity-max-errors` threshold).
- Important note in docs: a small RX startup latency means the first few buffers
  may not be aligned. Implement a sync/alignment phase: scan the first RX buffer
  for the known pattern starting point before entering the verification loop.
  Document that the alignment window is at most `buffer_size` samples.

**JSON output fields:**
```json
{
  "test": "integrity",
  "duration_s": 5.0,
  "samples_checked": 49801234,
  "error_count": 0,
  "first_error_offset": -1,
  "ber": 0.0,
  "alignment_offset": 42,
  "passed": true
}
```

---

## Stage 3 — Two stability tests

**Goal:** add overrun/underrun counting and throughput jitter measurement.
Build on the streaming infrastructure from Stage 2.

### Test 4: `overruns` — Overrun / underrun rate

**Purpose:** measure how often the USB streaming pipeline loses sync under
sustained load, which is the primary failure mode in field deployments.

**Implementation:**
- Enable `BLADERF_LB_FIRMWARE`.
- Run TX and RX streams for `--duration` seconds at the configured sample rate
  using the **async streaming API** (`bladerf_init_stream`, callbacks).
  The async API exposes overrun/underrun metadata flags directly.
- In the RX callback: check `bladerf_metadata.status` for `BLADERF_META_STATUS_OVERRUN`.
  Increment `rx_overrun_count` on each event.
- In the TX callback: check for `BLADERF_META_STATUS_UNDERRUN`. Increment
  `tx_underrun_count`.
- Also check `bladerf_sync_*` return codes in the sync path (Stage 2 re-use):
  `BLADERF_ERR_TIME_PAST` counts as an overrun event.
- Track time of first overrun/underrun (seconds since test start).
- Calculate: `overrun_rate = rx_overrun_count / duration`,
  `underrun_rate = tx_underrun_count / duration`.
- **Pass**: zero overruns AND zero underruns during the test duration.

**JSON output fields:**
```json
{
  "test": "overruns",
  "duration_s": 5.0,
  "rx_overrun_count": 0,
  "tx_underrun_count": 0,
  "rx_overrun_rate_per_sec": 0.0,
  "tx_underrun_rate_per_sec": 0.0,
  "first_rx_overrun_s": -1.0,
  "first_tx_underrun_s": -1.0,
  "passed": true
}
```

---

### Test 5: `jitter` — Throughput instability

**Purpose:** measure variation in per-burst throughput to expose USB scheduling
jitter, OS interference (IRQ storms, scheduler preemption), and hub congestion.
This is the "delta min-max" measurement across short back-to-back runs.

**Implementation:**
- Enable `BLADERF_LB_FIRMWARE`.
- Divide the total `--duration` into M equal measurement epochs.
  Default epoch length: `--jitter-epoch <ms>` (default 200 ms).
  So M = floor(duration / epoch_ms × 1000).
- In each epoch: submit one fixed-size burst of TX samples, measure wall-clock
  time from first `bladerf_sync_tx()` call to return, compute burst throughput
  in samples/sec.
- Collect per-epoch throughput into an array.
- Compute: `mean`, `stddev`, `min`, `max`, `peak_to_peak_delta = max - min`,
  `cv = stddev / mean × 100` (coefficient of variation, %).
- Also compute `percentile_p95` and `percentile_p99` of epoch throughputs.
- **Pass criteria**: `cv < 5.0%` (throughput varies less than 5% relative to mean).
  Expose as `--jitter-max-cv <pct>` (default 5.0).

**JSON output fields:**
```json
{
  "test": "jitter",
  "duration_s": 5.0,
  "epoch_ms": 200,
  "epoch_count": 25,
  "mean_msps": 9.97,
  "stddev_msps": 0.08,
  "min_msps": 9.81,
  "max_msps": 10.00,
  "peak_to_peak_msps": 0.19,
  "cv_pct": 0.80,
  "p95_msps": 9.99,
  "p99_msps": 10.00,
  "max_cv_threshold_pct": 5.0,
  "passed": true
}
```

---

## Stage 4 — Round-trip latency test

**Goal:** add USB round-trip latency measurement using `BLADERF_LB_FIRMWARE`
and libbladeRF timestamp metadata to track when specific packets are echoed back.

### Test 6: `latency` — USB round-trip latency

**Purpose:** measure the time from when a uniquely tagged TX burst is submitted
to when the same burst appears in the RX stream, giving the end-to-end USB
round-trip latency through the FX3 loopback path.

**Implementation note (important):** `BLADERF_LB_FIRMWARE` loops back data
entirely inside the FX3 USB microcontroller — there is no analog or FPGA path.
The latency measured is therefore: `t_rx_host - t_tx_host`, which includes:
USB bulk OUT transfer, FX3 loopback FIFO, USB bulk IN transfer, libbladeRF
host-side delivery. This is the most useful quantity for diagnosing whether a
host USB controller or cable is introducing excess latency.

**Do NOT use RF timestamps for this test** — `BLADERF_LB_FIRMWARE` does not
pass data through the FPGA timestamp engine, so hardware timestamps are not
meaningful here. Use `CLOCK_MONOTONIC` on the host side.

**Method:**
- Enable `BLADERF_LB_FIRMWARE`.
- Set up synchronous TX and RX streams with the **smallest practical buffer size**
  (use `--latency-buffer-size <samples>`, default 256) to minimize buffering delay.
- Each "probe" is a burst of `latency_buffer_size` samples filled with a unique
  **magic header pattern**: first 4 int16 samples encode a 64-bit probe sequence
  number N as `[N & 0xFFFF, (N>>16) & 0xFFFF, (N>>32) & 0xFFFF, (N>>48) & 0xFFFF]`,
  remaining samples filled with a fixed filler (0x0000).
- Probe loop (N iterations, `--latency-probes <n>`, default 100):
  1. Record `t_tx = clock_gettime(CLOCK_MONOTONIC)`.
  2. Submit the probe buffer via `bladerf_sync_tx()`.
  3. Poll RX via `bladerf_sync_rx()` in a loop, scanning each received buffer
     for the magic header matching sequence number N.
  4. On match: record `t_rx = clock_gettime(CLOCK_MONOTONIC)`.
     Compute `rtt_us = (t_rx - t_tx) × 1e6`.
  5. Discard the first `--latency-warmup <n>` probes (default 5) from statistics
     (pipeline fill latency on first probes is not steady-state).
- Collect RTT array, compute: `mean_us`, `stddev_us`, `min_us`, `max_us`,
  `p50_us`, `p95_us`, `p99_us`.
- **Pass criteria**: `mean_us < --latency-max-mean-us` (default 50000 µs = 50 ms).
  Typical healthy USB 3.0 round-trip through FX3 loopback: 2–15 ms depending
  on transfer size and host controller.

**Important implementation caveat** — document clearly in code comments and
in `docs/tests.md`: the measured RTT includes host-side buffering inside
libbladeRF's sync API (transfer queue depth × transfer duration). With
`num_transfers=16` and `buffer_size=8192` at 10 MSPS, each transfer holds ~0.8 ms
of data, and 16 in flight = ~13 ms minimum floor. Users should reduce
`--num-transfers` and `--buffer-size` (or use `--latency-buffer-size`) for
lower RTT floor. This is not a bug — document it, and emit a warning if
`num_transfers × buffer_size / sample_rate > 0.5 × latency_max_mean_us / 1e6`.

**JSON output fields:**
```json
{
  "test": "latency",
  "probe_count": 100,
  "warmup_probes": 5,
  "measured_probes": 95,
  "buffer_size_samples": 256,
  "mean_rtt_us": 8430.5,
  "stddev_rtt_us": 215.3,
  "min_rtt_us": 7980.0,
  "max_rtt_us": 9100.0,
  "p50_rtt_us": 8410.0,
  "p95_rtt_us": 8900.0,
  "p99_rtt_us": 9050.0,
  "max_mean_threshold_us": 50000.0,
  "passed": true
}
```

---

## Cross-cutting requirements (apply to all stages)

### Report format

**Human-readable report** (`--report`):
```
bladerf-usb-tester v0.1.0
Device: Nuand bladeRF 2.0 micro xA4  Serial: XXXXXXXX  USB: SuperSpeed

[PASS] usb-speed      USB 3.0 SuperSpeed — sufficient for 10.00 Msps
[PASS] throughput     TX 9.975 Msps (99.8%)  RX 9.960 Msps (99.6%)
[PASS] integrity      49801234 samples checked — 0 errors (BER 0.000e+00)
[PASS] overruns       0 RX overruns / 0 TX underruns in 5.0 s
[PASS] jitter         CV 0.80% (threshold 5.0%)  Δ 0.19 Msps p-p
[PASS] latency        mean RTT 8430 µs  p99 9050 µs

All 6 tests passed.
```

**JSON report** (`--json`): a single top-level object:
```json
{
  "version": "0.1.0",
  "device": {
    "backend": "libusb",
    "serial": "XXXXXXXX",
    "usb_bus": 2,
    "usb_addr": 2,
    "usb_speed": "SuperSpeed",
    "fpga_loaded": true,
    "fpga_version": "0.15.0",
    "fw_version": "2.4.0",
    "board": "bladeRF 2.0 micro xA4"
  },
  "config": {
    "sample_rate_sps": 10000000,
    "duration_s": 5.0,
    "num_transfers": 16,
    "buffer_size": 8192,
    "loopback_mode": "BLADERF_LB_FIRMWARE"
  },
  "results": [
    { "test": "usb-speed", ... },
    { "test": "throughput", ... },
    ...
  ],
  "summary": {
    "total_tests": 6,
    "passed": 6,
    "failed": 0,
    "overall_passed": true
  }
}
```

### Error handling

- Every libbladeRF call must be checked. On error: log to stderr (format:
  `[ERROR] bladerf_sync_rx: <bladerf_strerror(status)>`), return error code
  up the call chain, do not call `exit()`.
- On fatal init error (no device, FPGA not loaded, loopback mode not supported):
  exit with code 2 and a clear message to stderr.
- On test failure (measured value outside threshold): exit with code 1.
  Non-fatal errors during a test (e.g., one overrun in a long run) should be
  counted and reported, not abort the tool.

### FPGA requirement

- At startup, check that the FPGA is loaded (`bladerf_is_fpga_configured()`).
  If not, print a helpful message: "FPGA not loaded — run: bladerf-cli -l hostedxA4-latest.rbf"
  and exit with code 2.

### Thread safety

- TX and RX threads (for `throughput` and `overruns`) must each use their own
  `bladerf_sync_*` context (libbladeRF sync API is not thread-safe across channels
  using a single call context). Use a `pthread_mutex` only for shared counters.
- Use `sig_atomic_t` stop flag for clean shutdown on SIGINT/SIGTERM.

### Coding style

- `snake_case` for all identifiers.
- One header per `.c` file, guarded with `#pragma once`.
- No global mutable state except the signal handler's `stop_flag`.
- All public functions documented with Doxygen-style comments in the `.h` file.
- `clang-format` style: BasedOnStyle: LLVM, ColumnLimit: 100.
  Include a `.clang-format` file at repo root.

---

## Final checklist before calling any stage complete

- [ ] `meson setup build && ninja -C build` produces zero warnings with `-Wall -Wextra`.
- [ ] `ninja -C build install` installs to `DESTDIR`.
- [ ] `./bladerf-usb-tester --help` prints complete usage.
- [ ] `./bladerf-usb-tester --tests all --json --report` runs all implemented
      tests and produces valid JSON + human-readable output.
- [ ] JSON output passes `python3 -m json.tool` validation.
- [ ] `dpkg-buildpackage -us -uc` (or `rpmbuild -ba`) produces an installable package.
- [ ] No memory leaks reachable through normal execution paths
      (verify with `valgrind --leak-check=full`).
