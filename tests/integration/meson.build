# P7 integration tests: the application assembled through Composition with
# substitute portal and PipeWire backends. They reuse the P1 fakes
# (tests/screencast) and the pixel helpers of the media tests (tests/media).
integration_inc = include_directories('../screencast', '../media')

integration_tests = executable(
  'obsunix-integration-tests',
  'test_guards.cpp',
  'test_composition.cpp',
  include_directories: integration_inc,
  dependencies: [obsunix_app_dep, obsunix_fixtures_dep, obsunix_test_main_dep],
)

test('integration', integration_tests, suite: 'integration', timeout: 60)
