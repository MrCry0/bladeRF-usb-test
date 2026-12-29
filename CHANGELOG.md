# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added
- `tx-2x-sc8`, `tx-2x-packed` and `tx-2x-sc12` tests: 2-channel TX at 61.44 Msps
  in the SC8 Q7, packed SC16 Q11 and packed SC12 Q11 formats. They run without
  loopback and enable both transmitters, so they run only when named in `--tests`.
- `--tx-2x-sc12-file`: packed 12-bit IQ samples for `tx-2x-sc12` to transmit.
- `--tx-2x-buffer-size`: samples per buffer for the `tx-2x-*` tests.
- `all` can be combined with test names in `--tests`, e.g. `all,tx-2x-sc8`.

### Changed
- The loopback tests set the TX gain to its minimum before enabling the TX
  channel, and restore it afterwards.

## [0.2.1] - 2026-06-06

### Added
- GitHub Actions CI: warning-free build on an Ubuntu and Fedora matrix,
  `clang-format` gate, no-hardware smoke tests, and `.deb`/`.rpm`/source-tarball
  packaging on every push and pull request.
- GitHub Actions release workflow: pushing a `vX.Y.Z` tag (matching the
  `meson.build` version) builds the packages and publishes a GitHub release.
- `CONTRIBUTING.md` and `docs/code-style.md` documenting the build, coding,
  commit, versioning, and release conventions.

### Changed
- Normalized all source formatting to the repository `.clang-format` (LLVM base,
  100 columns). No functional change.

### Fixed
- Packaging recipes point their homepage/URL at the project repository.
- Removed the unsatisfiable `libbladerf-dev`/`libbladerf2 (>= 2.2.0)` version
  pins from the Debian recipe. Debian and Ubuntu version the bladeRF packages by
  date, so the constraint could never be met; the `libbladerf2` SONAME and
  `${shlibs:Depends}` already pin the ABI.
- The Fedora CI builds libbladeRF from source, since it is not packaged for
  Fedora.

## [0.2.0] - 2026-06-04

### Added
- `-v` / `--verbose`: show libbladeRF's internal log output, which is silenced
  by default.

### Changed
- The human report is now progressive: the device header prints at startup, each
  test's name prints when it begins, and its result prints the moment it
  completes — rather than buffering the whole report until the end.

## [0.1.0] - 2026-06-03

### Added
- Initial release.
- USB link stress-test CLI for bladeRF SDR hardware using the
  `BLADERF_LB_FIRMWARE` digital loopback mode.
- Six tests: `usb-speed`, `throughput`, `integrity`, `overruns`, `jitter`,
  `latency`.
- Streaming tests use libbladeRF's asynchronous stream API, so concurrent TX/RX
  firmware loopback runs and tears down cleanly.
- `usb-speed` gates against the bladeRF's full 16-bit rate (61.44 Msps =
  245.76 MB/s) rather than the configured sample rate.
- `throughput` reports both sample rate (Msps) and byte rate (MB/s).
- `--verbose-help` prints a detailed explanation of every test.
- Machine-readable JSON (`--json`) and human-readable (`--report`) output.
- Device selection by serial (`--serial`) or instance index (`--instance`).
- Meson + Ninja build with `system` and `local` libbladeRF sources.
- Debian and RPM packaging.

[Unreleased]: https://github.com/MrCry0/bladeRF-usb-test/compare/v0.2.1...HEAD
[0.2.1]: https://github.com/MrCry0/bladeRF-usb-test/releases/tag/v0.2.1
[0.2.0]: https://github.com/MrCry0/bladeRF-usb-test/releases/tag/v0.2.0
[0.1.0]: https://github.com/MrCry0/bladeRF-usb-test/releases/tag/v0.1.0
