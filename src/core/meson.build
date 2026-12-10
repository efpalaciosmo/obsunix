# P0 — reusable core library. No UI, capture, or media-library dependencies.
obsunix_core_sources = files(
  'core.cpp',
  'format.cpp',
  'media.cpp',
  'names.cpp',
  'preview.cpp',
  'state.cpp',
  'scene.cpp',
)

threads_dep = dependency('threads')

obsunix_core_lib = static_library(
  'obsunix-core',
  obsunix_core_sources,
  include_directories: obsunix_inc,
  dependencies: [threads_dep],
)

obsunix_core_dep = declare_dependency(
  link_with: obsunix_core_lib,
  include_directories: obsunix_inc,
  dependencies: [threads_dep],
)
