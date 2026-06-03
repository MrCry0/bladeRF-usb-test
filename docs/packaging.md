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
cp packaging/deb/control  debian/control
cp packaging/deb/rules    debian/rules
cp packaging/deb/changelog debian/changelog
chmod +x debian/rules
echo 13            > debian/compat
echo '3.0 (quilt)' > debian/source/format   # or '3.0 (native)'
dpkg-buildpackage -us -uc -b
```

- `rules` uses `dh $@ --buildsystem=meson`, so debhelper runs `meson setup`,
  `ninja`, and the `DESTDIR` install automatically.
- Runtime dependencies: `libbladerf2 (>= 2.2.0)`, `libc6` (plus the
  auto-computed `${shlibs:Depends}`).
- Build dependencies: `meson (>= 1.1)`, `ninja-build`, `pkg-config`,
  `libbladerf-dev (>= 2.2.0)`.

## Fedora / RHEL / openSUSE

`packaging/rpm/bladerf-usb-tester.spec` is a standard spec using the Meson RPM
macros (`%meson`, `%meson_build`, `%meson_install`).

```bash
# Create a source tarball named to match Source0, then:
rpmbuild -ba packaging/rpm/bladerf-usb-tester.spec
```

- `Requires: libbladeRF >= 2.2.0`.
- `BuildRequires: gcc, meson >= 1.1, ninja-build, pkgconfig(libbladeRF)`.

## Version stamping

The Meson build writes `bladerf-usb-tester.version` (just the project version
string) from `bladerf-usb-tester.version.in` and installs it under
`share/bladerf-usb-tester/`. Packaging scripts can read it to keep the package
version in sync with the build. The same version is compiled into the binary as
`BUT_VERSION` and printed by `--version`.
