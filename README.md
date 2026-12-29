# bladerf-usb-tester

[![CI](https://github.com/MrCry0/bladeRF-usb-test/actions/workflows/ci.yml/badge.svg)](https://github.com/MrCry0/bladeRF-usb-test/actions/workflows/ci.yml)
[![License: GPL-2.0-or-later](https://img.shields.io/badge/license-GPL--2.0--or--later-blue.svg)](LICENSE)
[![Language: C11](https://img.shields.io/badge/language-C11-blue.svg)](https://en.cppreference.com/w/c/11)
[![Build: Meson](https://img.shields.io/badge/build-meson-orange.svg)](https://mesonbuild.com/)

USB link throughput and stability tester for bladeRF SDR devices using
libbladeRF digital loopback mode.

`bladerf-usb-tester` stresses the host↔device USB link of a Nuand bladeRF using
the FX3 firmware loopback (`BLADERF_LB_FIRMWARE`). Because that loopback lives
entirely inside the FX3 USB microcontroller, so that samples never reach the FPGA
or the RF path, every measurement isolates the USB transport, the host
controller, and the cable. It is a diagnostic for "is this USB link healthy?",
not an RF test. The loopback tests do enable the TX channel, at minimum gain, so
some carrier leakage is possible.

The exceptions are the `tx-2x-*` tests, which stream to the FPGA at the real
sample rate and **enable both RF transmitters**. They run only when named
explicitly.

The tool runs a sequence of independent tests, each of which prints a pass/fail
line and a block of metrics, and reports machine-readable JSON and/or a
human-readable summary.

## Tests

| ID           | What it measures                                            | Pass criterion |
|--------------|-------------------------------------------------------------|----------------|
| `usb-speed`  | USB speed tier vs. bandwidth for a full-rate (61.44 Msps) stream | link ceiling ≥ required bandwidth |
| `throughput` | Sustained TX & RX throughput through loopback, in Msps and MB/s  | TX and RX ≥ 90% of configured sample rate |
| `integrity`  | Bit-perfect delivery of a known pattern through loopback    | errors below `--integrity-max-errors` (default: zero) |
| `overruns`   | RX overrun / TX underrun event counts under load            | zero overruns and zero underruns |
| `jitter`     | Per-epoch throughput variation (coefficient of variation)   | CV < `--jitter-max-cv` (default 5%) |
| `latency`    | USB round-trip latency of tagged probe bursts               | mean RTT < `--latency-max-mean-us` (default 50 ms) |
| `tx-2x-sc8`  | 2-channel TX at 61.44 Msps in SC8 Q7 (245.8 MB/s); **transmits** | rate within ±0.5% of 61.44 Msps |
| `tx-2x-packed` | 2-channel TX at 61.44 Msps in packed SC16 Q11 (368.6 MB/s); **transmits** | rate within ±0.5% of 61.44 Msps |
| `tx-2x-sc12` | 2-channel TX at 61.44 Msps in pre-packed SC12 Q11 (368.6 MB/s); **transmits** | rate within ±0.5% of 61.44 Msps |

`--tests all` (the default) runs every test except the `tx-2x-*` tests, which
send zero-valued samples (or a user-supplied file) at minimum gain and need a
bladeRF 2.0. `tx-2x-packed` and `tx-2x-sc12` also need FPGA v0.16.0 or later and
a libbladeRF that supports the respective format in asynchronous streams.

See [docs/tests.md](docs/tests.md) for the full specification of each test,
including units, expected ranges for USB 3.0 vs USB 2.0, and caveats.

## Building

Requires Meson (≥ 1.1), Ninja, a C11 compiler, and libbladeRF (≥ 2.2) with its
development headers.

### Against the system libbladeRF (default)

```bash
meson setup build
ninja -C build
```

The binary is `build/src/bladerf-usb-tester`.

### Against a local libbladeRF build

If libbladeRF is not installed system-wide, build it as a Meson subproject via
the bundled wrap fallback:

```bash
meson setup build -Dbladerf_source=local
ninja -C build
```

See `subprojects/libbladeRF.wrap`. To reuse an existing checkout, symlink it
into `subprojects/libbladeRF` instead of letting the wrap clone a fresh copy.

## Installing

```bash
meson install -C build            # honours --prefix / DESTDIR
```

This installs `bladerf-usb-tester` to `<prefix>/bin` and a version stamp to
`<prefix>/share/bladerf-usb-tester/`.

Distribution packages are described in [docs/packaging.md](docs/packaging.md);
recipes live under `packaging/`.

## Usage

```
bladerf-usb-tester [options]
```

### Output

| Flag             | Effect |
|------------------|--------|
| `--json`         | Emit a single JSON object to **stdout** |
| `--report`       | Emit a human-readable report (the default if neither flag is given) |
| `--color`        | ANSI color the PASS/FAIL tags in the human report |
| `-v`, `--verbose` | Show libbladeRF's internal log output (silenced by default) |
| `--help`         | Show the flag list and exit |
| `--verbose-help` | Explain each test in detail (what it measures, method, pass criterion, how to read the result) and exit |

When both `--json` and `--report` are passed, JSON owns stdout and the human
report is written to stderr, so the two streams stay separable
(`bladerf-usb-tester --json --report > report.json`).

### Device selection (mutually exclusive; default: first device)

| Flag              | Effect |
|-------------------|--------|
| `--serial <hex>`  | Open the device with this serial number |
| `--instance <n>`  | Open the device at this instance index |

### Common test knobs

| Flag                      | Default      | Meaning |
|---------------------------|--------------|---------|
| `--duration <seconds>`    | `5.0`        | Per-test run time (float) |
| `--sample-rate <sps>`     | `10000000`   | Sample rate in samples/second |
| `--num-transfers <n>`     | `16`         | libbladeRF async transfer count |
| `--buffer-size <samples>` | `8192`       | Samples per transfer buffer |
| `--channels-2x`           | off          | Use 2-channel MIMO instead of SISO |
| `--tests <list\|all>`     | `all`        | Comma-separated test IDs; `all` is every test except `tx-2x-*` |

### Per-test knobs

| Flag                              | Default | Test |
|-----------------------------------|---------|------|
| `--integrity-max-errors <n>`      | `0`     | integrity (0 = stop on first error) |
| `--jitter-epoch <ms>`             | `200`   | jitter |
| `--jitter-max-cv <pct>`           | `5.0`   | jitter |
| `--latency-buffer-size <samples>` | `2048`  | latency (rounded up to a multiple of 2048) |
| `--latency-probes <n>`            | `100`   | latency |
| `--latency-warmup <n>`            | `5`     | latency |
| `--latency-max-mean-us <us>`      | `50000` | latency |
| `--tx-2x-buffer-size <samples>`   | `65536` | tx-2x-* (rounded up to a multiple of 8192) |
| `--tx-2x-sc12-file <path>`        | zeros   | tx-2x-sc12 (packed 12-bit IQ samples to transmit as is) |

### Exit codes

| Code | Meaning |
|------|---------|
| `0`  | All selected tests passed |
| `1`  | At least one test failed |
| `2`  | Fatal/init error (bad arguments, no device, FPGA not loaded, loopback unsupported, or watchdog timeout) |

## Examples

Run everything with both report styles, capturing JSON to a file:

```bash
bladerf-usb-tester --tests all --json --report > results.json
```

Quick integrity check on a specific device for 10 seconds:

```bash
bladerf-usb-tester --serial 83e3bb… --tests integrity --duration 10
```

Latency only, with a small transfer queue for a lower RTT floor:

```bash
bladerf-usb-tester --tests latency --num-transfers 4 --latency-buffer-size 2048
```

Check that the host can feed 2-channel TX at 61.44 Msps (enables the
transmitters):

```bash
bladerf-usb-tester --tests tx-2x-sc8,tx-2x-packed,tx-2x-sc12
```

### Example human report

The report is **progressive**: the header prints when the run starts, each test's
name appears the moment it begins, and its result is appended as soon as it
completes (so a long run shows results as they land, not all at the end).

```
bladerf-usb-tester v0.2.0
Device: bladerf2  Serial: 83e3bb…  USB: SuperSpeed

  usb-speed     [PASS] USB SuperSpeed — sufficient for 61.44 Msps (need 245.8 MB/s, ceiling 375.0 MB/s)
  throughput    [PASS] TX 82.741 Msps / 330.9 MB/s (827.4%)  RX 82.676 Msps / 330.7 MB/s (826.8%)
  integrity     [PASS] 165502976 samples checked — 0 errors (BER 0.000e+00)
  overruns      [PASS] 0 RX overruns / 0 TX underruns in 2.0 s
  jitter        [PASS] CV 0.06% (threshold 5.0%)  delta 0.176 Msps p-p
  latency       [PASS] mean RTT 596 us  p99 892 us (100 probes)

All 6 tests passed.
```

## Notes and limitations

- The device must have its FPGA loaded and must support `BLADERF_LB_FIRMWARE`;
  otherwise the tool exits with code 2 and an actionable message.
- Firmware loopback is **not paced by the sample rate** — data flows at whatever
  the USB link and FX3 FIFO sustain. The `throughput` test therefore reports the
  real USB bandwidth, which on a healthy SuperSpeed link can exceed the
  configured sample rate.
- The streaming tests use libbladeRF's **asynchronous** stream API so that TX
  and RX run concurrently without the FIFO stalls or teardown hangs the
  synchronous API exhibited on firmware loopback. Buffer sizes are rounded up to
  the async-API minimum (a multiple of 2048 samples).
- Concurrent full-rate TX **and** RX share one USB3 link (bulk OUT + bulk IN),
  so the aggregate can hit the host controller's ceiling. If the streaming tests
  show overruns or low throughput, try a larger `--buffer-size` or a lower sample
  rate. See [docs/tests.md](docs/tests.md).
- A built-in watchdog is a backstop that guarantees the tool always terminates:
  if any libbladeRF/libusb call were to hang, the watchdog flushes a partial
  report and exits with code 2.

## Contributing

Build instructions, coding and commit conventions, and the release process are
in [CONTRIBUTING.md](CONTRIBUTING.md); the code style is in
[docs/code-style.md](docs/code-style.md). Pull requests run through CI
(formatting, a warning-free build on Ubuntu and Fedora, smoke tests, and
`.deb`/`.rpm`/source-tarball packaging).

## License

GPL-2.0-or-later — see [LICENSE](LICENSE).
