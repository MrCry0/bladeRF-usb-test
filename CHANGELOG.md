# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2026-06-03

### Added
- Initial release.
- USB link stress-test CLI for bladeRF SDR hardware using the
  `BLADERF_LB_FIRMWARE` digital loopback mode.
- Six tests: `usb-speed`, `throughput`, `integrity`, `overruns`, `jitter`,
  `latency`.
- Streaming tests use libbladeRF's asynchronous stream API, so concurrent TX/RX
  firmware loopback runs and tears down cleanly.
- Machine-readable JSON (`--json`) and human-readable (`--report`) output.
- Device selection by serial (`--serial`) or instance index (`--instance`).
- Meson + Ninja build with `system` and `local` libbladeRF sources.
- Debian and RPM packaging.

[0.1.0]: https://example.com/bladerf-usb-tester/releases/tag/v0.1.0
