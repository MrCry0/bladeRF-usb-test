# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright (C) 2026 Oleksandr Suvorov <cryosay@gmail.com>

Name:           bladerf-usb-tester
Version:        0.2.1
Release:        1%{?dist}
Summary:        USB link throughput and stability tester for bladeRF SDR devices

License:        GPLv2+
URL:            https://github.com/MrCry0/bladeRF-usb-test
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  meson >= 1.1
BuildRequires:  ninja-build
BuildRequires:  pkgconfig(libbladeRF)
Requires:       libbladeRF >= 2.2.0

%description
bladerf-usb-tester stresses the host-to-device USB link of a Nuand bladeRF
using the FX3 digital firmware loopback (BLADERF_LB_FIRMWARE). Because the
loopback lives entirely inside the FX3 USB microcontroller, every measurement
isolates the USB transport, the host controller, and the cable.

It runs throughput, data-integrity, overrun/underrun, throughput-jitter, and
round-trip-latency tests, and reports results as JSON and/or a human-readable
summary.

%prep
%autosetup

%build
%meson -Dbladerf_source=system
%meson_build

%install
%meson_install

%files
%license LICENSE
%doc README.md
%{_bindir}/bladerf-usb-tester
%dir %{_datadir}/bladerf-usb-tester
%{_datadir}/bladerf-usb-tester/bladerf-usb-tester.version

%changelog
* Sat Jun 06 2026 Oleksandr Suvorov <cryosay@gmail.com> - 0.2.1-1
- Point the URL at the project repository.

* Fri Jun 05 2026 Oleksandr Suvorov <cryosay@gmail.com> - 0.2.0-1
- Add -v/--verbose to surface libbladeRF log output.
- Stream the human-readable report progressively.

* Wed Jun 03 2026 Oleksandr Suvorov <cryosay@gmail.com> - 0.1.0-1
- Initial release.
