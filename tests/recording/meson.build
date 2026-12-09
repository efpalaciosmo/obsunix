# P4 tests. They produce a real Matroska file from the media engine's own
# packets (software H.264 and AAC encoders required) and verify it with a
# GStreamer demux and decode. Output goes to a temporary directory.

recording_pbutils = dependency('gstreamer-pbutils-1.0', required: false)

if get_variable('have_recording', false) and get_variable('have_gstreamer', false) and recording_pbutils.found()
  recording_tests = executable(
    'obsunix-recording-tests',
    'test_recording.cpp',
    'media_probe.cpp',
    include_directories: include_directories('.'),
    dependencies: [
      obsunix_recording_dep, obsunix_media_dep, obsunix_fixtures_dep, obsunix_test_main_dep,
      dependency('gstreamer-app-1.0'), dependency('gstreamer-1.0'), recording_pbutils,
    ],
  )
  test('recording', recording_tests, suite: 'recording', timeout: 180)
endif
