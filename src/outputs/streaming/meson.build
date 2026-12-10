# P5: RTMP(S) streaming output. The endpoint rules (parse_endpoint, check_key,
# redact) build everywhere; the publishing backend needs GStreamer with
# the GLib TLS backend (RTMPS), appsrc, flvmux and rtmp2sink at run time. Without the GStreamer development
# files only the endpoint rules are built and obsunix_streaming_dep is not
# defined (check have_streaming_backend).

streaming_inc = include_directories('include')

obsunix_streaming_endpoint_lib = static_library(
  'obsunix-streaming-endpoint',
  'endpoint.cpp',
  include_directories: [obsunix_inc, streaming_inc],
  dependencies: [obsunix_core_dep],
)
obsunix_streaming_endpoint_dep = declare_dependency(
  link_with: obsunix_streaming_endpoint_lib,
  include_directories: streaming_inc,
  dependencies: [obsunix_core_dep],
)

streaming_gst_deps = [
  dependency('gstreamer-1.0', version: '>=1.22', required: false),
  dependency('gstreamer-app-1.0', version: '>=1.22', required: false),
  dependency('gio-2.0', required: false),
  dependency('threads'),
]
have_streaming_backend = true
foreach d : streaming_gst_deps
  have_streaming_backend = have_streaming_backend and d.found()
endforeach

if have_streaming_backend
  obsunix_streaming_lib = static_library(
    'obsunix-streaming',
    'rtmp_streaming.cpp',
    include_directories: [obsunix_inc, streaming_inc],
    dependencies: [obsunix_streaming_endpoint_dep] + streaming_gst_deps,
  )
  obsunix_streaming_dep = declare_dependency(
    link_with: obsunix_streaming_lib,
    include_directories: streaming_inc,
    dependencies: [obsunix_streaming_endpoint_dep] + streaming_gst_deps,
  )
else
  message('GStreamer development files not found: building only the streaming endpoint rules')
endif
