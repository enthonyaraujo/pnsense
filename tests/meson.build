# A test-only JPAC implementation. Resolve it in this test process only.
fake_nvapi = shared_library('nvidia-api', 'fake-nvapi.c', soversion: '1', dependencies: glib)
session_test = executable('test-session', ['session.c', '../src/whisper.c', '../src/eco.c'],
  include_directories: include_directories('../src'),
  link_with: fake_nvapi, dependencies: [glib, gio, dl])
test('session', session_test, env: ['LD_LIBRARY_PATH=' + meson.current_build_dir()])

if find_program('dbus-daemon', required: false).found()
  hold_test = executable('test-power-hold', ['power-hold.c', '../src/power-hold.c'],
    include_directories: include_directories('../src'),
    link_with: backend, dependencies: [glib, gio, dl])
  test('power-hold', hold_test, timeout: 15)
endif
