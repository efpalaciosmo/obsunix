# Shared fixtures (P0). Fakes for every adapter interface, a headless client,
# synthetic media, and a tiny dependency-free test harness.
fixtures_inc = include_directories('include')

obsunix_fixtures_lib = static_library(
  'obsunix-fixtures',
  'src/synthetic_media.cpp',
  include_directories: [obsunix_inc, fixtures_inc],
  dependencies: [obsunix_core_dep],
)

obsunix_fixtures_dep = declare_dependency(
  link_with: obsunix_fixtures_lib,
  include_directories: fixtures_inc,
  dependencies: [obsunix_core_dep],
)

obsunix_test_main_lib = static_library(
  'obsunix-test-main',
  'src/test_main.cpp',
  include_directories: [obsunix_inc, fixtures_inc],
)

obsunix_test_main_dep = declare_dependency(link_with: obsunix_test_main_lib)
