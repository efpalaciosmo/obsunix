# P5 tests. Everything runs without a desktop and without leaving loopback:
# a controlled RTMP endpoint (rtmp_test_server.cpp) and synthetic media through
# the real media engine; what the endpoint receives is decoded.

streaming_endpoint_tests = executable(
  'obsunix-streaming-endpoint-tests',
  'test_endpoint.cpp',
  dependencies: [obsunix_streaming_endpoint_dep, obsunix_fixtures_dep, obsunix_test_main_dep],
)
test('streaming-endpoint', streaming_endpoint_tests, suite: 'streaming')

if have_streaming_backend and is_variable('obsunix_media_dep')
  streaming_tests = executable(
    'obsunix-streaming-tests',
    'test_streaming.cpp',
    'rtmp_test_server.cpp',
    'flv_decode.cpp',
    include_directories: include_directories('.'),
    dependencies: [obsunix_streaming_dep, obsunix_media_dep, obsunix_fixtures_dep, obsunix_test_main_dep,
                   dependency('gstreamer-video-1.0')],
  )
  test('streaming-rtmp', streaming_tests, suite: 'streaming', timeout: 180)

  multistream_tests = executable(
    'obsunix-multistream-tests',
    'test_multistream.cpp',
    'rtmp_test_server.cpp',
    'flv_decode.cpp',
    'synthetic_distributor.cpp',
    include_directories: include_directories('.'),
    dependencies: [obsunix_streaming_dep, obsunix_media_dep, obsunix_fixtures_dep, obsunix_test_main_dep,
                   dependency('gstreamer-video-1.0')],
  )
  test('streaming-multi', multistream_tests, suite: 'streaming', timeout: 180)

  # RTMPS needs GIO for the test's own TLS terminator (and the openssl tool).
  rtmps_gio = dependency('gio-2.0', required: false)
  if rtmps_gio.found() and find_program('openssl', required: false).found()
    rtmps_tests = executable(
      'obsunix-rtmps-tests',
      'test_rtmps.cpp',
      'rtmp_test_server.cpp',
      'flv_decode.cpp',
      'synthetic_distributor.cpp',
      include_directories: include_directories('.'),
      dependencies: [obsunix_streaming_dep, obsunix_media_dep, obsunix_fixtures_dep, obsunix_test_main_dep,
                     dependency('gstreamer-video-1.0'), rtmps_gio],
    )
    test('streaming-rtmps', rtmps_tests, suite: 'streaming', timeout: 180)
  endif
endif
