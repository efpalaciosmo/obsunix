# P1: screen and window capture (XDG ScreenCast portal + PipeWire).
#
# The adapter logic builds everywhere and is tested against fake portal and
# stream backends. The GDBus portal client needs gio-2.0; the PipeWire receiver
# needs libpipewire-0.3. A build without either still works: opening a screen
# source fails with an Unavailable reason that names the missing part.

screencast_inc = include_directories('include')
screencast_sources = files('screencast_adapter.cpp', 'screencast.cpp')
screencast_deps = [obsunix_core_dep, dependency('threads')]
screencast_args = []

gio_dep = dependency('gio-2.0', required: false)
if gio_dep.found()
  screencast_sources += files('gdbus_portal.cpp')
  screencast_deps += gio_dep
  screencast_args += '-DOBSUNIX_SCREENCAST_HAVE_GDBUS'
endif

# The SPA headers use C compound literals and statement expressions, which
# -Wpedantic rejects in C++; including them as system headers keeps the rest
# of the build strict.
pipewire_dep = dependency('libpipewire-0.3', required: false, include_type: 'system')
if pipewire_dep.found()
  screencast_sources += files('pipewire_receiver.cpp')
  screencast_deps += pipewire_dep
  screencast_args += '-DOBSUNIX_SCREENCAST_HAVE_PIPEWIRE'
endif

obsunix_screencast_lib = static_library(
  'obsunix-screencast',
  screencast_sources,
  include_directories: [obsunix_inc, screencast_inc],
  dependencies: screencast_deps,
  cpp_args: screencast_args,
)

# For P7 to link into the app: use obsunix_screencast_dep and call
# obsunix::screencast::make_desktop_screencast_adapter().
obsunix_screencast_dep = declare_dependency(
  link_with: obsunix_screencast_lib,
  include_directories: screencast_inc,
  dependencies: [obsunix_core_dep],
  compile_args: screencast_args,
)
