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
  'packet_router.cpp',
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

if have_gstreamer
  obsunix_media_lib = static_library(
    'obsunix-media',
    'encoder.cpp',
    'core_binder.cpp',
    'engine.cpp',
    include_directories: [obsunix_inc, media_inc],
    dependencies: [obsunix_media_core_dep] + gst_deps,
  )
  obsunix_media_dep = declare_dependency(
    link_with: obsunix_media_lib,
    include_directories: media_inc,
    dependencies: [obsunix_media_core_dep] + gst_deps,
  )
else
  message('GStreamer development files not found: building the media engine without the encoder (tests/media runs the pure tests only)')
endif
