# P4 — local recording: encoded H.264/AAC packets to a Matroska file.
#
# Needs GStreamer (core, app) at build time and, at run time, the matroska,
# videoparsersbad, audioparsers, app and coreelements plugins (all in the
# Flatpak runtime). Without the headers `obsunix_recording_dep` is not defined,
# the same way `obsunix_media_dep` is not.

recording_inc = include_directories('include')

recording_gst_deps = [
  dependency('gstreamer-1.0', version: '>=1.22', required: false),
  dependency('gstreamer-app-1.0', version: '>=1.22', required: false),
]
have_recording = true
foreach d : recording_gst_deps
  have_recording = have_recording and d.found()
endforeach

if have_recording
  obsunix_recording_lib = static_library(
    'obsunix-recording',
    'recording.cpp',
    include_directories: [obsunix_inc, recording_inc],
    dependencies: [obsunix_core_dep, dependency('threads')] + recording_gst_deps,
  )
  obsunix_recording_dep = declare_dependency(
    link_with: obsunix_recording_lib,
    include_directories: recording_inc,
    dependencies: [obsunix_core_dep] + recording_gst_deps,
  )
else
  message('GStreamer development files not found: local recording (P4) is not built')
endif
