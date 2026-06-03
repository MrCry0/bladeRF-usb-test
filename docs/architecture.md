# Architecture

`bladerf-usb-tester` is a small single-binary C11 program. It opens one bladeRF,
puts it into FX3 firmware loopback, runs a sequence of self-contained tests, and
renders the aggregate result as JSON and/or a human-readable report.

## Modules

| Module                | Responsibility |
|-----------------------|----------------|
| `main.c`              | CLI parsing, device lifecycle, test sequencing, watchdog arming, report emission, exit-code policy |
| `device.{h,c}`        | Device discovery/open by first/serial/instance, validation (FPGA loaded + loopback supported), identity snapshot for reporting |
| `stream.{h,c}`        | Thin wrappers over the libbladeRF sync-streaming setup shared by all streaming tests (loopback select, sample rate, `sync_config`, module enable/disable) |
| `tests.{h,c}`         | Test IDs, shared `test_config`, per-test result structs, the dispatch table, name lookup |
| `test_*.c`            | One translation unit per test, each exposing a single `test_<name>_run()` entry point |
| `report.{h,c}`        | JSON object writer and human-report writer over the aggregated results |
| `util.{h,c}`          | Monotonic timing, checked allocation, statistics/percentiles, signal handlers, and the safety watchdog |

Each test is registered in the `tests_table()` array in `tests.c`, indexed by
the `test_id` enum, with an ID string (used by `--tests` and the JSON `"test"`
field) and a function pointer. Adding a test is: add an enum value, a result
struct in `tests.h`, a `test_*.c` file, a table entry, and the source to
`src/meson.build`.

## Data flow

```
parse args
   │
open device  ──fail──► exit 2
   │
validate (FPGA configured? BLADERF_LB_FIRMWARE supported?) ──fail──► exit 2
   │
snapshot device identity (board, serial, USB speed, FW/FPGA versions)
   │
for each selected test, in enum order:
   arm watchdog ─► test_*_run(dev, cfg, &result) ─► disarm watchdog
   │                  (sets loopback, configures streams, measures, tears down)
   └─ accumulate pass/fail
   │
build report{ version, device, config, results[], summary }
   │
emit JSON (stdout) and/or human report (stdout or stderr)
   │
exit 0 (all passed) / 1 (a test failed) / 2 (fatal)
```

Tests run sequentially; each fully sets up and tears down its own streaming
before the next begins, so no two tests share streaming state.

## Result model and JSON schema

The aggregate is one JSON object:

```json
{
  "version": "0.1.0",
  "device": {
    "backend": "libusb", "serial": "…", "usb_bus": 2, "usb_addr": 2,
    "usb_speed": "SuperSpeed", "fpga_loaded": true,
    "fpga_version": "0.16.0", "fw_version": "2.6.0", "board": "bladerf2"
  },
  "config": {
    "sample_rate_sps": 10000000, "duration_s": 5.0,
    "num_transfers": 16, "buffer_size": 8192,
    "loopback_mode": "BLADERF_LB_FIRMWARE"
  },
  "results": [ { "test": "usb-speed", "…": "…", "passed": true }, … ],
  "summary": {
    "total_tests": 6, "passed": 6, "failed": 0, "overall_passed": true
  }
}
```

Each element of `results` carries the `"test"` ID, that test's specific fields
(documented per test in [tests.md](tests.md)), and a closing `"passed"` boolean.
The result payloads are a tagged union (`struct test_result`) keyed by `test_id`;
`report.c` selects the right field set per test when serializing.

## Timing

All timing uses `CLOCK_MONOTONIC` via `util_monotonic_now()` (seconds as a
`double`). `gettimeofday` is never used. Throughput is computed as
`samples / measured_elapsed`; latency RTT as `t_rx − t_tx` in microseconds.

## Streaming model

The tool uses libbladeRF's **synchronous** streaming API (`bladerf_sync_tx` /
`bladerf_sync_rx`) for every test, rather than the asynchronous callback API.
The sync API is simpler to reason about and, with the
`BLADERF_FORMAT_SC16_Q11_META` format, still exposes the per-call overrun and
underrun status flags that the `overruns` test needs. Internally the sync API
runs its own worker thread that pumps libusb transfers; `num_buffers`,
`buffer_size`, and `num_transfers` size that pipeline.

For tests that need TX and RX at the same time (`throughput`, `integrity`,
`overruns`), the two directions run on separate threads, each with its own sync
context. Two rules keep teardown safe:

1. **Each thread configures, enables, and disables its own module.** Stopping a
   sync-stream worker from a different thread than the one driving it can hang.
2. **RX keeps draining until TX has stopped** (a shared deadline plus a
   `tx_running` flag). Otherwise, when RX stops first, the loopback FIFO backs
   up and the next TX call times out.

## Safety watchdog

libbladeRF has a failure mode where a sync worker that overruns at very high USB
rates becomes wedged inside libusb, so the library's own `pthread_cancel` +
`join` during teardown blocks indefinitely. To guarantee the CLI always
terminates, `main` arms a watchdog (`util_watchdog_arm`) before each test with a
generous time budget and disarms it after. If the budget is exceeded the
watchdog prints a diagnostic and calls `_exit(2)`. Process exit releases the USB
handle, so a subsequent invocation opens the device cleanly.

## Error handling

Every libbladeRF call is checked. Errors are logged to stderr as
`[ERROR] <call>: <bladerf_strerror(status)>` and propagated up as return codes;
no library-layer function calls `exit()`. Fatal init problems (no device, FPGA
not loaded, loopback unsupported) exit with code 2 from `main`. A test that
merely fails its threshold returns 0 with `passed = false`, contributing exit
code 1. Heap allocations go through `util_calloc_checked`, which reports OOM and
returns NULL rather than aborting.
