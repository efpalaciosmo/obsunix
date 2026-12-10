# Application bootstrap and composition root (packet P7).
#
# Links every component that is built: the screen capture adapter (P1), the
# media core and, with GStreamer, the media engine (P3), and the studio shell
# (P6), the camera and microphone (P2), and the recording (P4) and streaming
# (P5) adapters when their dependencies are available.
app_deps = [obsunix_core_dep, obsunix_screencast_dep, obsunix_media_core_dep, obsunix_ui_dep]
app_args = ['-DOBSUNIX_VERSION="@0@"'.format(meson.project_version())]

if is_variable('obsunix_devices_dep')
  app_deps += obsunix_devices_dep
  app_args += '-DOBSUNIX_APP_HAVE_DEVICES'
endif

if is_variable('obsunix_media_dep')
  app_deps += obsunix_media_dep
  app_args += '-DOBSUNIX_APP_HAVE_MEDIA'
endif

if is_variable('obsunix_recording_dep')
  app_deps += obsunix_recording_dep
  app_args += '-DOBSUNIX_APP_HAVE_RECORDING'
endif

if is_variable('obsunix_streaming_dep')
  app_deps += obsunix_streaming_dep
  app_args += '-DOBSUNIX_APP_HAVE_STREAMING'
endif

obsunix_app_lib = static_library(
  'obsunix-app',
  'bootstrap.cpp',
  'composition.cpp',
  'output_guard.cpp',
  'scene_store.cpp',
  'source_feed.cpp',
  include_directories: obsunix_inc,
  dependencies: app_deps,
  cpp_args: app_args,
)

obsunix_app_dep = declare_dependency(
  link_with: obsunix_app_lib,
  include_directories: [obsunix_inc, include_directories('.')],
  dependencies: app_deps,
  compile_args: app_args,
)

obsunix_exe = executable(
  'obsunix',
  'main.cpp',
  dependencies: [obsunix_app_dep],
  install: true,
)

test('obsunix self-check', obsunix_exe, args: ['--self-check'], suite: 'app')
