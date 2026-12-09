# P0 acceptance: a headless client drives the core through fake adapters.
headless_tests = executable(
  'obsunix-headless-tests',
  'test_headless_client.cpp',
  dependencies: [obsunix_fixtures_dep, obsunix_test_main_dep],
)

test('headless client', headless_tests, suite: 'headless')
