# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>

but_sources = files(
  'main.c',
  'device.c',
  'report.c',
  'util.c',
  'stream.c',
  'stream_async.c',
  'tests.c',
  'test_usb_speed.c',
  'test_throughput.c',
  'test_integrity.c',
  'test_overruns.c',
  'test_jitter.c',
  'test_latency.c',
  'test_tx_2x.c',
)

executable(
  'bladerf-usb-tester',
  but_sources,
  dependencies: [libbladerf_dep, m_dep, thread_dep],
  install: true,
)
