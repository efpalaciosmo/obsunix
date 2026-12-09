# P2: camera and microphone.
#
# The adapter logic builds everywhere and is tested against a fake backend. The
# real backend needs libpipewire-0.3 (microphone and camera streams) and, for
# the Camera portal, gio-2.0; libturbojpeg (3.x) adds Motion-JPEG cameras. A
# build without them still works: opening a device fails with an Unavailable
# reason that names what is missing.

devices_inc = include_directories('include')
devices_sources = files('device_adapter.cpp', 'devices.cpp', 'video_convert.cpp')
devices_deps = [obsunix_core_dep, dependency('threads')]
devices_args = []

gio_dep = dependency('gio-2.0', required: false)
if gio_dep.found()
  devices_sources += files('camera_portal.cpp')
  devices_deps += gio_dep
  devices_args += '-DOBSUNIX_DEVICES_HAVE_GDBUS'
endif

# The SPA headers use C compound literals and statement expressions, which
# -Wpedantic rejects in C++; including them as system headers keeps the rest of
# the build strict.
pipewire_dep = dependency('libpipewire-0.3', required: false, include_type: 'system')
if pipewire_dep.found()
  devices_sources += files('pipewire_backend.cpp')
  devices_deps += pipewire_dep
  devices_args += '-DOBSUNIX_DEVICES_HAVE_PIPEWIRE'
endif

# Motion-JPEG decoding: webcams offer raw video only at small sizes.
turbojpeg_dep = dependency('libturbojpeg', version: '>=3.0', required: false)
if turbojpeg_dep.found()
  devices_deps += turbojpeg_dep
  devices_args += '-DOBSUNIX_DEVICES_HAVE_TURBOJPEG'
endif

obsunix_devices_lib = static_library(
  'obsunix-devices',
  devices_sources,
  include_directories: [obsunix_inc, devices_inc],
  dependencies: devices_deps,
  cpp_args: devices_args,
)

# For P7 to link into the app: use obsunix_devices_dep and call
# obsunix::devices::make_desktop_microphone_adapter() / make_desktop_camera_adapter().
obsunix_devices_dep = declare_dependency(
  link_with: obsunix_devices_lib,
  include_directories: devices_inc,
  dependencies: [obsunix_core_dep],
  compile_args: devices_args,
)
