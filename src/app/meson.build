# Application bootstrap: wires adapters to the core. P7 owns this directory;
# today every backend is the "unavailable" stub.
obsunix_app_lib = static_library(
  'obsunix-app',
  'bootstrap.cpp',
  include_directories: obsunix_inc,
  dependencies: [obsunix_core_dep],
  cpp_args: ['-DOBSUNIX_VERSION="@0@"'.format(meson.project_version())],
)

obsunix_app_dep = declare_dependency(
  link_with: obsunix_app_lib,
  include_directories: [obsunix_inc, include_directories('.')],
  dependencies: [obsunix_core_dep],
)

obsunix_exe = executable(
  'obsunix',
  'main.cpp',
  dependencies: [obsunix_app_dep],
  install: true,
)

test('obsunix self-check', obsunix_exe, args: ['--self-check'], suite: 'app')
