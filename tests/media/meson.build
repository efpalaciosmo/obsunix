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

if is_variable('obsunix_overlay_dep')
  overlay_tests = executable(
    'obsunix-overlay-tests',
    'test_overlay_raster.cpp',
    include_directories: include_directories('.'),
    dependencies: [obsunix_overlay_dep, obsunix_fixtures_dep, obsunix_test_main_dep],
  )
  test('overlays', overlay_tests, suite: 'media')
endif

if have_gstreamer
  media_engine_tests = executable(
    'obsunix-media-engine-tests',
    'test_engine.cpp',
    'test_canvases.cpp',
    'decode_support.cpp',
    include_directories: include_directories('.'),
    dependencies: [obsunix_media_dep, obsunix_fixtures_dep, obsunix_test_main_dep] + gst_deps,
  )
  test('media-engine', media_engine_tests, suite: 'media', timeout: 120)

  # GPU paths against the software ones; each skips itself without a GPU.
  gpu_args = []
  gpu_deps = []
  test_gbm_dep = dependency('gbm', required: false)
  if test_gbm_dep.found()
    gpu_args += '-DOBSUNIX_TEST_HAVE_GBM'
    gpu_deps += test_gbm_dep
  endif
  media_gpu_tests = executable(
    'obsunix-media-gpu-tests',
    'test_gpu.cpp',
    'decode_support.cpp',
    include_directories: include_directories('.'),
    dependencies: [obsunix_media_dep, obsunix_fixtures_dep, obsunix_test_main_dep] + gst_deps + gpu_deps,
    cpp_args: gpu_args,
  )
  test('media-gpu', media_gpu_tests, suite: 'media', timeout: 120)
endif

# Manual benchmark of the whole path (not a test): synthetic 4K screen, camera
# and tone through the real engine and encoders. See src/media/README.md.
if have_gstreamer
  bench_args = []
  bench_deps = [obsunix_media_dep] + gst_deps
  if is_variable('obsunix_devices_dep')
    bench_deps += obsunix_devices_dep
    bench_args += '-DOBSUNIX_BENCH_DEVICES'
    if is_variable('turbojpeg_dep') and turbojpeg_dep.found()
      bench_deps += turbojpeg_dep
      bench_args += '-DOBSUNIX_BENCH_TURBOJPEG'
    endif
  endif
  executable(
    'obsunix-media-bench',
    'bench_pipeline.cpp',
    include_directories: include_directories('../../src/media', '../../src/platform/screencast'),
    dependencies: bench_deps,
    cpp_args: bench_args,
  )
endif
