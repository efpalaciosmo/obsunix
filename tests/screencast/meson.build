screencast_test_sources = ['test_adapter.cpp', 'test_frame_pool.cpp']
screencast_test_deps = [obsunix_screencast_dep, obsunix_fixtures_dep, obsunix_test_main_dep]

# The GDBus client is tested against a mock portal on a private peer-to-peer
# connection; it needs GIO but neither a session bus nor a running portal.
if gio_dep.found()
  screencast_test_sources += ['test_gdbus_portal.cpp']
  screencast_test_deps += gio_dep
endif

screencast_tests = executable(
  'obsunix-screencast-tests',
  screencast_test_sources,
  include_directories: include_directories('../../src/platform/screencast'),
  dependencies: screencast_test_deps,
)
test('screencast adapter', screencast_tests, suite: 'screencast')

# Manual host check (not a test): shows the desktop picker and counts frames.
executable(
  'obsunix-screencast-probe',
  'probe.cpp',
  dependencies: [obsunix_screencast_dep],
)

# Manual check of the zero-copy path (not a test): a stand-in compositor on the
# running PipeWire, the real receiver and the GPU compositor.
loopback_gbm_dep = dependency('gbm', required: false)
loopback_pipewire_dep = dependency('libpipewire-0.3', required: false, include_type: 'system')
if loopback_gbm_dep.found() and loopback_pipewire_dep.found() and is_variable('obsunix_media_dep')
  executable(
    'obsunix-screencast-loopback',
    'loopback.cpp',
    dependencies: [obsunix_screencast_dep, obsunix_media_dep, loopback_gbm_dep, loopback_pipewire_dep],
  )
endif
