devices_test_sources = ['test_adapter.cpp', 'test_video_convert.cpp']
devices_test_deps = [obsunix_devices_dep, obsunix_fixtures_dep, obsunix_test_main_dep]
if is_variable('turbojpeg_dep') and turbojpeg_dep.found()
  devices_test_deps += turbojpeg_dep
endif

devices_tests = executable(
  'obsunix-devices-tests',
  devices_test_sources,
  dependencies: devices_test_deps,
)
test('devices adapter', devices_tests, suite: 'devices')

# Manual check against the real desktop (not a test): lists the devices, opens
# the first microphone, and shows the level for a few seconds.
executable(
  'obsunix-devices-probe',
  'probe.cpp',
  dependencies: [obsunix_devices_dep],
)
