core_tests = executable(
  'obsunix-core-tests',
  'test_sources.cpp',
  'test_outputs.cpp',
  'test_scene_and_media.cpp',
  'test_core_infrastructure.cpp',
  'test_studio.cpp',
  dependencies: [obsunix_fixtures_dep, obsunix_test_main_dep],
)

test('core', core_tests, suite: 'core')
