# Architecture

`bladerf-usb-tester` is a small single-binary C11 program. It opens one bladeRF,
runs a sequence of self-contained tests, most of them over FX3 firmware loopback,
and renders the aggregate result as JSON and/or a human-readable report.

## Modules

| Module                | Responsibility |
|-----------------------|----------------|
| `main.c`              | CLI parsing, device lifecycle, test sequencing, watchdog arming, report emission, exit-code policy |
| `device.{h,c}`        | Device discovery/open by first/serial/instance, validation (FPGA loaded + loopback supported), identity snapshot for reporting |
| `stream.{h,c}`        | Streaming setup helpers shared by all streaming tests (loopback select, sample rate, channel layout, module enable/disable) |
| `stream_async.{h,c}`  | Harness around the libbladeRF asynchronous stream API: init/start/join/deinit, buffer-size rounding, and shutdown-status classification |
| `tests.{h,c}`         | Test IDs, shared `test_config`, per-test result structs, the dispatch table, name lookup |
| `test_*.c`            | One translation unit per test, each exposing a single `test_<name>_run()` entry point |
| `report.{h,c}`        | Single JSON-object writer and the streamed human-report writers (header / per-test begin+finish / summary) |
| `util.{h,c}`          | Monotonic timing, checked allocation, statistics/percentiles, signal handlers, and the safety watchdog |

Each test is registered in the `tests_table()` array in `tests.c`, indexed by
the `test_id` enum, with an ID string (used by `--tests` and the JSON `"test"`
field) and a function pointer. Adding a test is: add an enum value, a result
struct in `tests.h`, a `test_*.c` file, a table entry, and the source to
`src/meson.build`. Any test that enables a TX channel must first call
`stream_tx_gain_min()`. A test that sends samples to the transmitters must set
`opt_in` in its table entry, which keeps it out of `--tests all`.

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
print human header (stdout, or stderr when JSON also wants stdout)
   │
for each selected test, in enum order:
   print test name (prefix)
   arm watchdog ─► test_*_run(dev, cfg, &result) ─► disarm watchdog
   │                  (sets loopback, configures streams, measures, tears down)
   print result line immediately ─► accumulate pass/fail
   │
print human summary; emit the single JSON object (stdout)
   │
exit 0 (all passed) / 1 (a test failed) / 2 (fatal)
```

The human report is **streamed**, not buffered: `report_write_header` prints at
startup, `report_begin_test` / `report_finish_test` bracket each test so its
result appears the moment it lands, and `report_write_summary` closes the run.
The JSON report is a single object, so it is still emitted once at the end (and
flushed as a partial object by the watchdog on a timeout).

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

The streaming tests use libbladeRF's **asynchronous** stream API
(`bladerf_init_stream` / `bladerf_stream` / `bladerf_deinit_stream`), wrapped by
`stream_async.{h,c}`. This was a deliberate choice: firmware loopback requires
TX and RX to run concurrently, and the synchronous API's worker can wedge inside
libusb during teardown when a stream overruns at full USB rate. The async
callbacks return `BLADERF_STREAM_SHUTDOWN` to stop, so `bladerf_stream()` unwinds
cleanly and the streamer thread joins without a `pthread_cancel` hang. The
non-streaming setup helpers (loopback select, sample rate, module enable) remain
in `stream.{h,c}`.

Each direction runs its own stream on its own thread (`bladerf_stream()` blocks
until shutdown). The per-direction callback does the work and returns the next
buffer to submit. Two idioms keep this correct and simple:

1. **RX returns the buffer it was just handed** (`samples`). That buffer's
   transfer has just completed, so it is free to resubmit — no in-flight
   bookkeeping is needed.
2. **TX supplies buffers from its own pool** (`bladerf_init_stream`'s allocated
   `buffers`, rotated modulo the buffer count). On a TX callback `samples` is the
   *just-transmitted* buffer and is NULL on the initial calls, so TX must not
   echo it back.

The main thread sets up loopback, sample rate, streams, and modules, starts both
streamer threads, waits out the run (or until a test-specific completion, e.g.
`latency` collecting enough probes), sets a shared stop flag, and joins. The
async API requires `samples_per_buffer` to be a multiple of 2048
(`async_round_buffer_size()` enforces this).

The `tx-2x-*` tests differ: they run a single TX stream with loopback disabled,
so the FPGA paces the stream, and treat a shutdown timeout as a failure. Their
formats take fewer than 4 bytes per sample on the wire, so they round the buffer
size with `async_round_buffer_size_to()` to a larger multiple.

A benign quirk of the loopback tests: once one direction stops, the FX3 stops
echoing, so the other direction's in-flight transfers can return
`BLADERF_ERR_TIMEOUT` while draining at shutdown. `async_status_ok()` treats
that timeout as success, since the tests always stop on a deadline rather than
mid-measurement.

## Safety watchdog

The async teardown is clean, so the watchdog is now a backstop rather than a
routinely-hit path. It still guards against any unforeseen wedge in a libbladeRF
or libusb call: `main` arms a watchdog (`util_watchdog_arm`) before each test
with a generous time budget and disarms it after. If the budget is exceeded the
watchdog flushes a partial report (marking the in-progress test as a timeout) and
calls `_exit(2)`; process exit releases the USB handle, so a subsequent
invocation opens the device cleanly.

## Error handling

Every libbladeRF call is checked. The tool's own errors are logged to stderr as
`[ERROR] <call>: <bladerf_strerror(status)>` and propagated up as return codes;
no library-layer function calls `exit()`. Fatal init problems (no device, FPGA
not loaded, loopback unsupported) exit with code 2 from `main`. A test that
merely fails its threshold returns 0 with `passed = false`, contributing exit
code 1. Heap allocations go through `util_calloc_checked`, which reports OOM and
returns NULL rather than aborting.

libbladeRF's *own* internal logging (the `[LEVEL @ host/...]` lines) is silenced
by default via `bladerf_log_set_verbosity(BLADERF_LOG_LEVEL_SILENT)`; `-v` raises
it to `BLADERF_LOG_LEVEL_VERBOSE`. The tool's own `[ERROR]` diagnostics are
unaffected, so the important failures are always visible.
