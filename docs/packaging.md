# Packaging

Recipes for building distribution packages live under `packaging/`. Both the
Debian and RPM recipes drive the same Meson build and install to a staging
`DESTDIR`, so the installed file set is identical:

```
<prefix>/bin/bladerf-usb-tester
<prefix>/share/bladerf-usb-tester/bladerf-usb-tester.version
```

Both default to the **system** libbladeRF (`-Dbladerf_source=system`); a package
build never pulls in the libbladeRF subproject.

## Debian / Ubuntu

Files in `packaging/deb/` (`control`, `rules`, `changelog`) are the core of a
`debian/` directory. To build a `.deb`, copy them into a `debian/` directory at
the source root, add the small remaining boilerplate, and run the standard
tooling:

```bash
mkdir -p debian/source
cp packaging/deb/control   debian/control
cp packaging/deb/rules     debian/rules
cp packaging/deb/changelog debian/changelog
chmod +x debian/rules
printf '3.0 (native)\n' > debian/source/format   # or '3.0 (quilt)'
dpkg-buildpackage -us -uc -b
```

The compat level is declared once, via the `debhelper-compat (= 13)`
build-dependency in `control` — do **not** also create a `debian/compat`
file, or dpkg will error on the duplicate.

- `rules` uses `dh $@ --buildsystem=meson`, so debhelper runs `meson setup`,
  `ninja`, and the `DESTDIR` install automatically.
- Verified: the recipe produces an installable
  `bladerf-usb-tester_<version>_<arch>.deb` whose `Depends` resolves to
  `libbladerf2` and `libc6`.
- Runtime dependencies: `libbladerf2`, `libc6` (plus the auto-computed
  `${shlibs:Depends}`, which pins the exact SONAME-versioned libbladeRF).
- Build dependencies: `meson (>= 1.1)`, `ninja-build`, `pkg-config`,
  `libbladerf-dev`.

The dependencies are intentionally unversioned: Debian and Ubuntu version the
bladeRF packages by upload date (for example `0.2023.x`), not by the libbladeRF
API version, so a `(>= 2.2.0)` constraint would never be satisfiable. The `2`
in `libbladerf2` is the library SONAME, which already guarantees the ABI.

## Fedora / RHEL / openSUSE

`packaging/rpm/bladerf-usb-tester.spec` is a standard spec using the Meson RPM
macros (`%meson`, `%meson_build`, `%meson_install`).

```bash
# Create a source tarball named to match Source0, then:
rpmbuild -ba packaging/rpm/bladerf-usb-tester.spec
```

- `Requires: libbladeRF >= 2.2.0`.
- `BuildRequires: gcc, meson >= 1.1, ninja-build, pkgconfig(libbladeRF)`.

Fedora does not package libbladeRF, so neither the build nor the runtime
dependency resolves from the stock repositories. CI builds libbladeRF from
source (`ci/install-libbladerf-fedora.sh`) before building the RPM and passes
`rpmbuild --nodeps` to skip the unsatisfiable `BuildRequires`. To install the
resulting package you must provide libbladeRF yourself (build it from source, or
add a repository that ships it).

## Version stamping

The Meson build writes `bladerf-usb-tester.version` (just the project version
string) from `bladerf-usb-tester.version.in` and installs it under
`share/bladerf-usb-tester/`. Packaging scripts can read it to keep the package
version in sync with the build. The same version is compiled into the binary as
`BUT_VERSION` and printed by `--version`.
