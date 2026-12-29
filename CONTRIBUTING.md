# Contributing to bladerf-usb-tester

Thanks for your interest in improving `bladerf-usb-tester`. This document
describes how to build the project, the coding and commit conventions, and what
continuous integration expects of a pull request.

## Getting started

Build requirements and the full build matrix are in the [README](README.md):
Meson (>= 1.1), Ninja, a C11 compiler, and libbladeRF (>= 2.2) with development
headers.

```bash
meson setup build
ninja -C build
```

Run the tool against the warnings-as-errors profile that CI uses before
submitting:

```bash
meson setup build -Dwerror=true
ninja -C build
```

## Testing

There is no unit-test harness. The tests are hardware-in-the-loop: they need a
real bladeRF with its FPGA loaded. Most exercise the FX3 firmware loopback; the
`tx-2x-*` tests enable the transmitters and run only when named. CI
therefore only builds the tool, checks formatting, and smoke-tests the paths
that do not need hardware (`--version`, `--help`, `--verbose-help`, and the
"no device" exit code).

Validate behavioural changes on real hardware by running the tool, and check for
leaks with Valgrind:

```bash
valgrind --leak-check=full ./build/src/bladerf-usb-tester --tests all
```

## Code style

The full style guide is in [docs/code-style.md](docs/code-style.md). In short:
C11, `snake_case`, one header per `.c`, and a warning-free build at
`warning_level=2`.

Formatting is enforced with `clang-format` (config at the repository root). Run
it before committing:

```bash
clang-format -i src/*.c src/*.h
```

CI fails on any deviation (`clang-format --dry-run --Werror`). Use a recent
`clang-format` (the CI image installs the distribution default on
`ubuntu-latest`); if your local version reports differences that CI does not, or
vice versa, mention it in the pull request.

## Commits

This project uses [Conventional Commits](https://www.conventionalcommits.org/)
for the subject line:

```
<type>(optional scope): short, imperative description
```

Common types: `feat`, `fix`, `docs`, `refactor`, `test`, `build`, `ci`,
`chore`, `style`. Keep the subject at or under 72 characters, in the imperative
mood, with no trailing period.

Guidelines for the body:

- Separate it from the subject with a blank line.
- Explain *why* the change is needed and note any non-obvious decisions or
  trade-offs. Do not restate what the diff already shows.
- Wrap at 72 columns.

Each commit should be one logical, self-contained change that leaves the tree
buildable and the documentation accurate. Do not mix unrelated changes.

### Sign-off (DCO)

All commits must carry a `Signed-off-by` trailer certifying the
[Developer Certificate of Origin](https://developercertificate.org/). Create
commits with:

```bash
git commit -s
```

This appends a trailer using your configured `git config user.name` and
`git config user.email`.

## Versioning and changelog

The project follows [Semantic Versioning](https://semver.org/) and keeps a
[Keep a Changelog](https://keepachangelog.com/) style `CHANGELOG.md`.

`meson.build`'s `project(... version: 'X.Y.Z')` is the single source of truth.
The version flows to the compiled `BUT_VERSION` macro (shown by `--version`, the
report header, and the JSON output) and is stamped into the package recipes by
CI. When a change set warrants a release:

1. Bump the version in `meson.build` (patch for fixes, minor for new
   features/flags, major for incompatible CLI or JSON-schema changes).
2. Add a matching dated `## [X.Y.Z]` section to `CHANGELOG.md`.

Do the bump and the changelog entry in the same change set, not later.

## Pull requests

- Branch off `main` and open a pull request; do not push directly to `main`.
- CI must pass: formatting, the warning-free build on the Ubuntu and Fedora
  matrix, the smoke tests, and the `.deb`/`.rpm`/source-tarball packaging jobs.
- Keep the pull request focused on a single concern, and update the relevant
  documentation (`README.md`, `docs/`, `CHANGELOG.md`) in the same request.

## Releases

Releases are cut by pushing a `vX.Y.Z` tag that matches the `meson.build`
version. The release workflow verifies the match, builds the `.deb`, `.rpm`, and
source tarball, and publishes them as a GitHub release with the matching
`CHANGELOG.md` section as the release notes. See
[docs/packaging.md](docs/packaging.md) for the packaging details.

## License

By contributing you agree that your contributions are licensed under the
project's [GPL-2.0-or-later](LICENSE) license.
