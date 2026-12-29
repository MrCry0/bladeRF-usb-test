# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>

project(
  'bladerf-usb-tester',
  'c',
  version: '0.2.1',
  license: 'GPL-2.0-or-later',
  meson_version: '>=1.1.0',
  default_options: [
    'c_std=c11',
    'warning_level=2',
  ],
)

cc = meson.get_compiler('c')

# --- libbladeRF dependency -------------------------------------------------
# meson.options exposes `bladerf_source`:
#   'system' (default) -> use the system-installed libbladeRF
#   'local'            -> fall back to building the in-tree subproject wrap
bladerf_source = get_option('bladerf_source')

if bladerf_source == 'local'
  libbladerf_dep = dependency(
    'libbladeRF',
    fallback: ['libbladeRF', 'libbladeRF_dep'],
  )
else
  libbladerf_dep = dependency('libbladeRF')
endif

# libm is required for the statistics helpers (sqrt, fabs, ...).
m_dep = cc.find_library('m', required: true)

# pthreads for the concurrent TX/RX streaming tests.
thread_dep = dependency('threads')

# Expose the version to C as a macro so report output stays in sync with the
# Meson project version (single source of truth). _POSIX_C_SOURCE unlocks the
# POSIX APIs we use under -std=c11 (clock_gettime, sigaction, strdup,
# strtok_r, pthreads).
add_project_arguments(
  '-DBUT_VERSION="' + meson.project_version() + '"',
  '-D_POSIX_C_SOURCE=200809L',
  language: 'c',
)

# SC12_Q11_PACKED is not in every libbladeRF, and the forks that have it do not
# share version numbering with upstream, so check for the symbol itself.
if cc.has_header_symbol(
  'libbladeRF.h',
  'BLADERF_FORMAT_SC12_Q11_PACKED',
  dependencies: libbladerf_dep,
)
  add_project_arguments('-DHAVE_BLADERF_SC12_Q11_PACKED', language: 'c')
endif

subdir('src')

# --- pkg-config style version file for packaging scripts -------------------
# Packaging (deb/rpm) reads this to stamp the built package version.
conf = configuration_data()
conf.set('VERSION', meson.project_version())
configure_file(
  input: 'bladerf-usb-tester.version.in',
  output: 'bladerf-usb-tester.version',
  configuration: conf,
  install: true,
  install_dir: get_option('datadir') / 'bladerf-usb-tester',
)
