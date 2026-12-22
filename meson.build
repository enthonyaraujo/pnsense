project(
  'pnsense',
  'c',
  version: '0.1.0',
  meson_version: '>=0.61',
  license: 'GPL-3.0-or-later',
  default_options: ['c_std=c17', 'warning_level=3'],
)

gtk = dependency('gtk4', version: '>=4.8').as_system('system')
glib = dependency('glib-2.0')
gio = dependency('gio-2.0')
cc = meson.get_compiler('c')
math = cc.find_library('m')
dl = cc.find_library('dl', required: false)

prefix = get_option('prefix')
bindir = prefix / get_option('bindir')
libexecdir = prefix / get_option('libexecdir')
datadir = prefix / get_option('datadir')
helper_install_path = libexecdir / 'pnsense-helper'
native_driver = get_option('package_driver')
driver_version = '0.1.0'
dkms_source_dir = native_driver ? '/usr/src/pnsense-driver-' + driver_version : datadir / 'pnsense/driver'

c_args = [
  '-DPNSENSE_LIBEXECDIR="@0@"'.format(libexecdir),
  '-DPNSENSE_DATADIR="@0@"'.format(datadir / 'pnsense'),
  '-DPNSENSE_DKMS_SOURCE="@0@"'.format(dkms_source_dir),
]

backend = static_library(
  'sense',
  ['src/backend.c', 'src/driver.c', 'src/gpu-profile.c', 'src/adaptive.c'],
  c_args: c_args,
  dependencies: [glib, gio, dl],
)

executable(
  'pnsense-gpu',
  'src/gpu-service.c',
  link_with: backend,
  dependencies: [glib, gio, dl],
  install: true,
  install_dir: libexecdir,
)

executable(
  'pnsense',
  ['src/main.c', 'src/settings.c', 'src/fangauge.c', 'src/chamfer.c', 'src/palette.c', 'src/whisper.c', 'src/eco.c', 'src/power-hold.c'],
  c_args: c_args,
  link_with: backend,
  dependencies: [gtk, gio, math, dl],
  install: true,
)

executable(
  'pnsense-nitro-shortcut',
  'src/nitro-shortcut.c',
  dependencies: gio,
  install: true,
  install_dir: libexecdir,
)

configure_file(
  input: 'data/pnsense-nitro-shortcut.desktop.in',
  output: 'pnsense-nitro-shortcut.desktop',
  configuration: {'LIBEXECDIR': libexecdir},
  install: true,
  install_dir: prefix / get_option('sysconfdir') / 'xdg/autostart',
)

t = executable(
  'test-backend',
  'tests/backend.c',
  include_directories: include_directories('src'),
  link_with: backend,
  dependencies: [glib, gio, dl],
)
test('backend', t)
subdir('tests')

install_data(
  'scripts/pnsense-helper',
  install_dir: get_option('libexecdir'),
  install_mode: 'rwxr-xr-x',
)

policy_conf = configuration_data()
policy_conf.set('HELPER_PATH', helper_install_path)
configure_file(
  input: 'data/io.github.enthonyaraujo.pnsense.policy.in',
  output: 'io.github.enthonyaraujo.pnsense.policy',
  configuration: policy_conf,
  install: true,
  install_dir: get_option('datadir') / 'polkit-1/actions',
)

configure_file(
  input: 'data/pnsense-power.service.in',
  output: 'pnsense-power.service',
  configuration: {'BINDIR': bindir},
  install: true,
  install_dir: prefix / 'lib/systemd/user',
)

install_data(
  'data/io.github.enthonyaraujo.pnsense.desktop',
  install_dir: get_option('datadir') / 'applications',
)
foreach size : ['48x48', '128x128', '256x256']
  install_data(
    'data/icons' / size / 'io.github.enthonyaraujo.pnsense.png',
    install_dir: get_option('datadir') / 'icons/hicolor' / size / 'apps',
  )
endforeach
install_data(
  'data/io.github.enthonyaraujo.pnsense.metainfo.xml',
  install_dir: get_option('datadir') / 'metainfo',
)

driver_conf = configuration_data()
driver_conf.set('VERSION', driver_version)
driver_conf.set('DRIVER_SOURCE', dkms_source_dir)
driver_conf.set('NATIVE', native_driver ? 'yes' : 'no')
driver_conf.set('DRIVER_PACKAGE_HELPER', libexecdir / 'pnsense-driver-package')

configure_file(
  input: 'packaging/dkms/dkms.conf.in',
  output: 'dkms.conf',
  configuration: driver_conf,
  install_dir: dkms_source_dir,
)
driver_source = files('drivers/pnsense/src/pnsense.c')
install_data(
  'drivers/pnsense/Makefile',
  'drivers/pnsense/LICENSE',
  install_dir: dkms_source_dir,
)
install_data(driver_source, install_dir: dkms_source_dir / 'src')

fan_test_source = custom_target(
  'driver-fan-test-source',
  input: files('tests/driver-fans.sed') + driver_source,
  output: 'driver-fans.inc',
  command: [find_program('sed'), '-n', '-f', '@INPUT0@', '@INPUT1@'],
  capture: true,
)
fan_test = executable(
  'test-driver-fans', ['tests/driver-fans.c', fan_test_source],
  dependencies: glib,
  c_args: ['-Wno-unused-parameter'],
)
test('driver-fans', fan_test)
driver_lifecycle = configure_file(
  input: 'scripts/pnsense-driver-package.in',
  output: 'pnsense-driver-package',
  configuration: driver_conf,
  install_dir: libexecdir,
  install_mode: 'rwxr-xr-x',
)
if native_driver
  test('driver-migration', find_program('bash'),
    args: [files('tests/driver-migration.sh'), files('scripts/pnsense-helper'), driver_lifecycle])
endif
system_unit_dir = prefix / 'lib/systemd/system'
epp_paths = []
foreach cpu : range(12)
  epp_paths += '-/sys/devices/system/cpu/cpufreq/policy@0@/energy_performance_preference'.format(cpu)
endforeach
configure_file(
  input: 'data/pnsense-gpu.service.in',
  output: 'pnsense-gpu.service',
  configuration: {'LIBEXECDIR': libexecdir, 'EPP_PATHS': ' '.join(epp_paths)},
  install_dir: system_unit_dir,
)
configure_file(
  input: 'packaging/dkms/pnsense-driver.service.in',
  output: 'pnsense-driver.service',
  configuration: driver_conf,
  install_dir: system_unit_dir,
)
if native_driver
  install_symlink(
    'pnsense-driver.service',
    pointing_to: '../pnsense-driver.service',
    install_dir: system_unit_dir / 'multi-user.target.wants',
  )
endif
install_data(
  'packaging/dkms/pnsense-driver.conf',
  install_dir: prefix / 'lib/modprobe.d',
)
