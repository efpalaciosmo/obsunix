# P7 integration tests: the application assembled through Composition with
# substitute portal and PipeWire backends. They reuse the P1 fakes
# (tests/screencast), the pixel helpers of the media tests (tests/media), and
# the P2 fake device backend (tests/devices).
integration_inc = include_directories('../screencast', '../media', '../devices')

integration_tests = executable(
  'obsunix-integration-tests',
  'test_guards.cpp',
  'test_composition.cpp',
  'test_scene_store.cpp',
  'test_settings_store.cpp',
  'test_usage.cpp',
  include_directories: integration_inc,
  dependencies: [obsunix_app_dep, obsunix_fixtures_dep, obsunix_test_main_dep],
)

test('integration', integration_tests, suite: 'integration', timeout: 60)

# Both production outputs attached to one engine, with a synthetic source
# and a controlled loopback RTMP server.
if is_variable('obsunix_recording_dep') and is_variable('obsunix_streaming_dep') and is_variable('obsunix_media_dep') and recording_pbutils.found()
  output_tests = executable(
    'obsunix-concurrent-output-tests',
    'test_concurrent_outputs.cpp',
    'test_studio_outputs.cpp',
    '../streaming/flv_decode.cpp',
    '../recording/media_probe.cpp',
    '../streaming/rtmp_test_server.cpp',
    include_directories: [integration_inc, include_directories('../recording', '../streaming')],
    dependencies: [obsunix_app_dep, obsunix_fixtures_dep, obsunix_test_main_dep, recording_pbutils,
                   dependency('gstreamer-video-1.0')],
  )
  test('concurrent outputs', output_tests, suite: 'integration', timeout: 120)
endif

# The libsecret key store against libsecret's own file backend, in the build
# directory: the user's keyring is never touched.
if secret_dep.found()
  secret_tests = executable(
    'obsunix-secret-tests',
    'test_secret_keys.cpp',
    dependencies: [obsunix_app_dep, obsunix_fixtures_dep, obsunix_test_main_dep],
  )
  secret_env = environment()
  secret_env.set('SECRET_BACKEND', 'file')
  secret_env.set('SECRET_FILE_TEST_PATH', meson.current_build_dir() / 'test.keyring')
  secret_env.set('SECRET_FILE_TEST_PASSWORD', 'not-a-secret')
  secret_env.set('XDG_DATA_HOME', meson.current_build_dir() / 'secret-data')
  test('secret keys', secret_tests, env: secret_env, suite: 'integration', timeout: 30)
endif
