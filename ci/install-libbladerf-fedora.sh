#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>
# Build and install libbladeRF from source on Fedora, which does not package it.
#
# Built from the project's bladeRF fork (debian-2026.05 branch) for a known-good
# source. Installs into the system prefix so pkg-config and the runtime linker
# resolve it like a distribution package, which is what the Meson build
# (-Dbladerf_source=system) and the RPM spec expect. The CMake configure step
# initializes the bundled submodules (the ad936x driver pulls in
# analogdevicesinc/no-OS), so a full shallow checkout is used rather than a
# sparse one. Override the source via LIBBLADERF_REPO / LIBBLADERF_REF.
set -euo pipefail

LIBBLADERF_REPO="${LIBBLADERF_REPO:-https://github.com/MrCry0/bladeRF.git}"
LIBBLADERF_REF="${LIBBLADERF_REF:-debian-2026.05}"

dnf -y install \
    git gcc gcc-c++ make cmake pkgconf-pkg-config \
    libedit-devel libcurl-devel ncurses-devel
# Fedora renamed libusbx to libusb1; accept whichever the release provides.
dnf -y install libusb1-devel || dnf -y install libusbx-devel

src="$(mktemp -d)"
trap 'rm -rf "$src"' EXIT

git clone --depth 1 --branch "$LIBBLADERF_REF" \
    "$LIBBLADERF_REPO" "$src/bladeRF"
git -C "$src/bladeRF" submodule update --init --recursive

cmake -S "$src/bladeRF/host" -B "$src/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DENABLE_BACKEND_LIBUSB=ON \
    -DBUILD_DOCUMENTATION=OFF
# Build and install only the shared library (plus its headers, pkg-config and
# CMake config files via the library's own install script). The bundled CLI and
# FSK utilities are not needed and the FSK target has an upstream parallel-build
# link ordering bug, so skip them entirely.
cmake --build "$src/build" --target libbladerf_shared --parallel
cmake -P "$src/build/libraries/libbladeRF/cmake_install.cmake"
ldconfig
