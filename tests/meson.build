# A test-only JPAC implementation. Resolve it in this test process only.
fake_nvapi = shared_library('nvidia-api', 'fake-nvapi.c', soversion: '1', dependencies: glib)
session_test = executable('test-session', ['session.c', '../src/whisper.c', '../src/eco.c'],
  include_directories: include_directories('../src'),
  link_with: fake_nvapi, dependencies: [glib, gio, dl])
test('session', session_test, env: ['LD_LIBRARY_PATH=' + meson.current_build_dir()])
