# P3 — media engine: composition, timing, preview, and H.264/AAC encoding.
#
# Two libraries so the pure parts build and test without GStreamer:
#   obsunix-media-core  compositor, audio timeline, packet router (no deps)
#   obsunix-media       engine + GStreamer encoder (needs GStreamer ≥ 1.22)
# Dependency objects for other packets: obsunix_media_core_dep, obsunix_media_dep
# (the latter is only defined when GStreamer was found; see `have_gstreamer`).

media_inc = include_directories('include')

obsunix_media_core_lib = static_library(
  'obsunix-media-core',
  'compositor.cpp',
  'audio_timeline.cpp',
  'deep_filter.cpp',
  'packet_router.cpp',
  cpp_args: ['-DOBSUNIX_FILTER_DIR="@0@"'.format(get_option('prefix') / get_option('libexecdir') / 'obsunix')],
  include_directories: [obsunix_inc, media_inc],
  dependencies: [obsunix_core_dep],
)

obsunix_media_core_dep = declare_dependency(
  link_with: obsunix_media_core_lib,
  include_directories: media_inc,
  dependencies: [obsunix_core_dep],
)

gst_deps = [
  dependency('gstreamer-1.0', version: '>=1.22', required: false),
  dependency('gstreamer-app-1.0', version: '>=1.22', required: false),
  dependency('gstreamer-video-1.0', version: '>=1.22', required: false),
  dependency('gstreamer-audio-1.0', version: '>=1.22', required: false),
]
have_gstreamer = true
foreach d : gst_deps
  have_gstreamer = have_gstreamer and d.found()
endforeach

# The GPU compositor: EGL, with OpenGL ES reached through eglGetProcAddress.
media_egl_dep = dependency('egl', required: false)
media_gpu_args = []
media_gpu_deps = []
if media_egl_dep.found()
  media_gpu_args += '-DOBSUNIX_MEDIA_HAVE_EGL'
  media_gpu_deps += media_egl_dep
  va_gst = dependency('gstreamer-va-1.0', version: '>=1.24', required: false)
  va_lib = dependency('libva', required: false)
  if va_gst.found() and va_lib.found()
    media_gpu_deps += [va_gst, va_lib]
    media_gpu_args += ['-DOBSUNIX_MEDIA_HAVE_VA', '-DGST_USE_UNSTABLE_API']
  endif
endif

if have_gstreamer
  obsunix_media_lib = static_library(
    'obsunix-media',
    'encoder.cpp',
    'core_binder.cpp',
    'engine.cpp',
    'gpu_compositor.cpp',
    include_directories: [obsunix_inc, media_inc],
    dependencies: [obsunix_media_core_dep] + gst_deps + media_gpu_deps,
    cpp_args: media_gpu_args,
  )
  obsunix_media_dep = declare_dependency(
    link_with: obsunix_media_lib,
    include_directories: media_inc,
    dependencies: [obsunix_media_core_dep] + gst_deps + media_gpu_deps,
  )
else
  message('GStreamer development files not found: building the media engine without the encoder (tests/media runs the pure tests only)')
endif

# Overlay pictures: text (Pango) and images (PNG through cairo, JPEG through
# libjpeg-turbo). Without Pango overlays are saved and edited but not drawn.
overlay_pango = dependency('pangocairo', required: false)
if overlay_pango.found()
  overlay_deps = [overlay_pango]
  overlay_args = []
  overlay_jpeg = dependency('libturbojpeg', required: false)
  if overlay_jpeg.found()
    overlay_deps += overlay_jpeg
    overlay_args += '-DOBSUNIX_OVERLAYS_HAVE_JPEG'
  endif
  obsunix_overlay_lib = static_library(
    'obsunix-overlays',
    'overlay_raster.cpp',
    include_directories: [obsunix_inc, media_inc],
    dependencies: [obsunix_media_core_dep] + overlay_deps,
    cpp_args: overlay_args,
  )
  obsunix_overlay_dep = declare_dependency(
    link_with: obsunix_overlay_lib,
    include_directories: media_inc,
    dependencies: [obsunix_media_core_dep] + overlay_deps,
  )
else
  message('pangocairo missing: overlays will not be drawn')
endif

if meson.get_compiler('cpp').has_header('ladspa.h')
  executable('obsunix-deepfilter', 'deep_filter_worker.cpp',
             dependencies: meson.get_compiler('cpp').find_library('dl'),
             install: true, install_dir: get_option('libexecdir') / 'obsunix')
endif
