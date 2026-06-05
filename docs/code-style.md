# Code style

`bladerf-usb-tester` is a small C11 program with a deliberately narrow set of
conventions. They exist so the source stays uniform and the diagnostics stay
predictable. CI enforces the mechanical parts (formatting and a warning-free
build); the rest is reviewed by hand.

## Language and layout

- **C11.** Compile cleanly at `warning_level=2`. CI builds with `-Dwerror=true`,
  so any warning is a hard failure; keep the tree warning-free.
- **Naming.** `snake_case` for functions, variables, and file-scope symbols.
- **One header per `.c`.** Each `foo.c` has a matching `foo.h` that declares its
  public interface. Headers use `#pragma once`.
- **Test modules.** Each test lives in one `test_<name>.c` with a
  `test_<name>_run()` entry point and a result struct declared in `tests.h`. The
  test table in `tests.{h,c}` ties them together.

## Formatting

Formatting is defined by the `.clang-format` at the repository root: LLVM base
style, 100-column limit, 4-space indentation, spaces only (no tabs). Do not
hand-format against these rules; run the tool:

```bash
clang-format -i src/*.c src/*.h
```

CI runs `clang-format --dry-run --Werror src/*.c src/*.h` and fails on any
difference.

## Diagnostics and error handling

- **No raw `printf` for diagnostics in library code.** When a libbladeRF call
  fails, print to `stderr` in the form `[ERROR] <call>: <bladerf_strerror>` and
  return the error code. Let `main` decide the process exit status.
- **No `exit()` outside `main`.** Helpers and tests return status codes; only
  `main` maps them to the process exit code (`0` all passed, `1` a test failed,
  `2` fatal/init error).

## Time and memory

- **Monotonic time only.** Use `util_monotonic_now` (which wraps
  `CLOCK_MONOTONIC`). Never use `gettimeofday` or wall-clock sources for
  measurement.
- **Checked allocation.** Allocate heap memory through `util_calloc_checked` so
  out-of-memory is handled in one place.

## Streaming and async buffers

The streaming tests use libbladeRF's asynchronous stream API
(`stream_async.{h,c}`), not the synchronous API: firmware loopback needs
concurrent TX and RX, and the sync API wedges in libusb during teardown on
overrun. When working in this area, follow the async buffer rules:

- TX callbacks receive `samples == NULL` on the first call. Supply buffers from
  the pool; do not echo the incoming `samples` pointer.
- `samples_per_buffer` must be a multiple of 2048. Round buffer sizes up with
  `async_round_buffer_size`.

A per-test watchdog (`util_watchdog_*`) is a backstop: if a libbladeRF call
hangs, it force-exits with a partial report. It is not a substitute for handling
errors at the call site.

## Further reading

- [docs/architecture.md](architecture.md) for how the pieces fit together.
- [docs/tests.md](tests.md) for the specification of each test.
- [CONTRIBUTING.md](../CONTRIBUTING.md) for commit, versioning, and pull-request
  conventions.
