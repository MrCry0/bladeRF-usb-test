#!/usr/bin/env bash
# Build and install libbladeRF from source on Fedora, which does not package it.
#
# Pinned to a release tag for reproducible CI. Installs into the system prefix
# so pkg-config and the runtime linker resolve it like a distribution package,
# which is what the Meson build (-Dbladerf_source=system) and the RPM spec
# expect. A sparse, shallow checkout of host/ keeps the clone small (the full
# tree also carries FPGA HDL and firmware that this build does not need).
set -euo pipefail

LIBBLADERF_REF="${LIBBLADERF_REF:-libbladeRF_v2.6.0}"

dnf -y install \
    git gcc gcc-c++ make cmake pkgconf-pkg-config \
    libedit-devel libcurl-devel ncurses-devel
# Fedora renamed libusbx to libusb1; accept whichever the release provides.
dnf -y install libusb1-devel || dnf -y install libusbx-devel

src="$(mktemp -d)"
trap 'rm -rf "$src"' EXIT

git clone --depth 1 --branch "$LIBBLADERF_REF" --filter=blob:none --sparse \
    https://github.com/Nuand/bladeRF.git "$src/bladeRF"
git -C "$src/bladeRF" sparse-checkout set host

cmake -S "$src/bladeRF/host" -B "$src/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DENABLE_BACKEND_LIBUSB=ON \
    -DBUILD_DOCUMENTATION=OFF \
    -DBUILD_BLADERF_FSK=OFF
cmake --build "$src/build" --parallel
cmake --install "$src/build"
ldconfig
