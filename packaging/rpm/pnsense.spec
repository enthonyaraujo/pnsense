Name:           pnsense
Version:        0.3.0
Release:        1%{?dist}
Summary:        PNSense — Predator/Nitro Sense for Linux
Obsoletes:      opensense < 0.4.0
Provides:       opensense

License:        GPL-3.0-or-later AND GPL-3.0-only
URL:            https://github.com/enthonyaraujo/pnsense
Source0:        %{name}-%{version}.tar.gz
ExclusiveArch:  x86_64

BuildRequires:  gcc
BuildRequires:  meson >= 0.61
BuildRequires:  ninja-build
BuildRequires:  pkgconfig(gtk4) >= 4.8
BuildRequires:  pkgconfig(glib-2.0)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  desktop-file-utils
BuildRequires:  appstream

Requires:       gtk4 >= 4.8
Requires:       polkit, systemd
Requires:       (tuned-ppd or ppd-service or power-profiles-daemon)
Requires:       dkms, gcc, make, kmod, shadow-utils
Recommends:     kernel-devel-matched

%description
PNSense is a native C and GTK4 desktop application inspired by Acer NitroSense,
providing hardware monitoring and control on Linux via PNSense Driver, based on Linuwu-Sense.

This package includes the PNSense Driver source and builds the module through
DKMS during installation when matching kernel headers exist.

%prep
%autosetup

%build
%meson -Dpackage_driver=true
%meson_build

%install
%meson_install

%check
%meson_test
desktop-file-validate %{buildroot}%{_datadir}/applications/io.github.enthonyaraujo.pnsense.desktop
appstreamcli validate --no-net %{buildroot}%{_datadir}/metainfo/io.github.enthonyaraujo.pnsense.metainfo.xml

%post
# OpenSense's final removal script removes its permission rules and DKMS entry.
# Carry the managed group forward even if the old module is not loaded.
if grep -qs '^# Managed by OpenSense Driver ' /etc/tmpfiles.d/opensense.conf; then
    %{_libexecdir}/pnsense-helper migrate || :
fi

%posttrans
%{_libexecdir}/pnsense-driver-package sync || :
%{_libexecdir}/pnsense-driver-package start || :

%preun
if [ "$1" -eq 0 ]; then
    %{_libexecdir}/pnsense-driver-package remove current || :
fi

%files
%license LICENSE
%doc README.md
%{_bindir}/pnsense
%{_libexecdir}/pnsense-helper
%{_libexecdir}/pnsense-gpu
%{_libexecdir}/pnsense-nitro-shortcut
%{_sysconfdir}/xdg/autostart/pnsense-nitro-shortcut.desktop
%{_libexecdir}/pnsense-driver-package
%{_prefix}/src/pnsense-driver-*
%{_prefix}/lib/modprobe.d/pnsense-driver.conf
%{_prefix}/lib/systemd/system/pnsense-driver.service
%{_prefix}/lib/systemd/system/pnsense-gpu.service
%{_prefix}/lib/systemd/system/multi-user.target.wants/pnsense-driver.service
%{_datadir}/applications/io.github.enthonyaraujo.pnsense.desktop
%{_datadir}/icons/hicolor/*/apps/io.github.enthonyaraujo.pnsense.png
%{_datadir}/metainfo/io.github.enthonyaraujo.pnsense.metainfo.xml
%{_datadir}/polkit-1/actions/io.github.enthonyaraujo.pnsense.policy
%{_prefix}/lib/systemd/user/pnsense-power.service

%changelog
* Tue Dec 22 2026 Enthony Araujo <enthonyaraujo@users.noreply.github.com> - 0.3.0-1
- Pair AC Performance with Linux power profiles and add Driver diagnostics.
- Restore per-profile fan settings and respect Linux CPU policy.

* Thu Dec 17 2026 Enthony Araujo <enthonyaraujo@users.noreply.github.com> - 0.2.0-1
- Add automatic themes, the PN icon and a visual RGB editor.

* Thu Dec 17 2026 Enthony Araujo <enthonyaraujo@users.noreply.github.com> - 0.1.0-1
- Initial PNSense release with migration from OpenSense.
