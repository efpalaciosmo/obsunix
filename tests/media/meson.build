# P3 tests. The first executable needs only the core; the second needs the
# GStreamer-backed engine and software H.264/AAC encoders.

media_core_tests = executable(
  'obsunix-media-core-tests',
  'test_compositor.cpp',
  'test_audio_timeline.cpp',
  'test_packet_router.cpp',
  include_directories: include_directories('.'),
  dependencies: [obsunix_media_core_dep, obsunix_fixtures_dep, obsunix_test_main_dep],
)
test('media-core', media_core_tests, suite: 'media')

if have_gstreamer
  media_engine_tests = executable(
    'obsunix-media-engine-tests',
    'test_engine.cpp',
    'decode_support.cpp',
    include_directories: include_directories('.'),
    dependencies: [obsunix_media_dep, obsunix_fixtures_dep, obsunix_test_main_dep] + gst_deps,
  )
  test('media-engine', media_engine_tests, suite: 'media', timeout: 120)
endif
