# P6 native studio shell.
#
#   obsunix-ui-core   toolkit-free presentation: view model, controller, layout,
#                     draw list. Depends only on the core headers.
#   obsunix-ui-raster FreeType glyphs and a CPU renderer (screenshots, tests).
#   obsunix_ui_dep    what P7 links into the app: everything above plus
#                     run_studio() (studio.hpp). The Wayland/EGL window is built
#                     when its libraries are present; otherwise run_studio()
#                     returns an error saying so, and the rest still builds.
#
# Window requirements: wayland-client, wayland-egl, wayland-cursor, egl,
# xkbcommon, wayland-scanner, the wayland-protocols XML (xdg-shell, viewporter,
# fractional-scale-v1, xdg-foreign-unstable-v2), FreeType and fontconfig. OpenGL ES is reached through
# eglGetProcAddress, so libGLESv2 is not linked.

ui_inc = include_directories('.')

ui_core_lib = static_library(
  'obsunix-ui-core',
  'text.cpp',
  'layers.cpp',
  'model.cpp',
  'controller.cpp',
  'frame.cpp',
  include_directories: [obsunix_inc, ui_inc],
  dependencies: [obsunix_core_dep],
)

ui_core_dep = declare_dependency(
  link_with: ui_core_lib,
  include_directories: ui_inc,
  dependencies: [obsunix_core_dep],
)

# ---- Rendering helpers (FreeType + fontconfig) ------------------------------
freetype_dep = dependency('freetype2', required: false)
fontconfig_dep = dependency('fontconfig', required: false)
ui_have_text = freetype_dep.found() and fontconfig_dep.found()

if ui_have_text
  ui_raster_lib = static_library(
    'obsunix-ui-raster',
    'font.cpp',
    'raster.cpp',
    include_directories: [obsunix_inc, ui_inc],
    dependencies: [ui_core_dep, freetype_dep, fontconfig_dep],
  )
  ui_raster_dep = declare_dependency(
    link_with: ui_raster_lib,
    include_directories: ui_inc,
    dependencies: [ui_core_dep, freetype_dep, fontconfig_dep],
  )
else
  ui_raster_dep = ui_core_dep
  message('P6: FreeType or fontconfig missing; no text rendering, window, or demo')
endif

# ---- Wayland / EGL window ----------------------------------------------------
wl_client_dep = dependency('wayland-client', required: false)
wl_egl_dep = dependency('wayland-egl', required: false)
wl_cursor_dep = dependency('wayland-cursor', required: false)
egl_dep = dependency('egl', required: false)
xkb_dep = dependency('xkbcommon', required: false)
wl_protocols_dep = dependency('wayland-protocols', required: false)
wl_scanner = find_program('wayland-scanner', required: false)

ui_have_window = (
  ui_have_text and wl_client_dep.found() and wl_egl_dep.found() and wl_cursor_dep.found()
  and egl_dep.found() and xkb_dep.found() and wl_protocols_dep.found() and wl_scanner.found()
  and add_languages('c', required: false, native: false)
)

ui_window_deps = []
if ui_have_window
  protocol_dir = wl_protocols_dep.get_variable('pkgdatadir')
  protocol_xml = {
    'xdg-shell': protocol_dir / 'stable/xdg-shell/xdg-shell.xml',
    'viewporter': protocol_dir / 'stable/viewporter/viewporter.xml',
    'fractional-scale-v1': protocol_dir / 'staging/fractional-scale/fractional-scale-v1.xml',
    'xdg-foreign-unstable-v2': protocol_dir / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml',
  }
  protocol_sources = []
  foreach name, xml : protocol_xml
    protocol_sources += custom_target(
      name + '-code',
      input: xml,
      output: name + '-protocol.c',
      command: [wl_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
    )
    protocol_sources += custom_target(
      name + '-header',
      input: xml,
      output: name + '-client-protocol.h',
      command: [wl_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
    )
  endforeach

  ui_portal_sources = []
  ui_portal_args = []
  ui_gio = dependency('gio-2.0', required: false)
  if ui_gio.found()
    ui_portal_sources += ['folder_portal.cpp', 'appearance_portal.cpp']
    ui_portal_args += '-DOBSUNIX_UI_HAVE_PORTALS'
    ui_window_deps += [ui_gio, dependency('threads')]
  endif

  ui_window_lib = static_library(
    'obsunix-ui-window',
    'gl_renderer.cpp',
    'studio_window.cpp',
    protocol_sources,
    ui_portal_sources,
    cpp_args: ui_portal_args,
    include_directories: [obsunix_inc, ui_inc],
    dependencies: [ui_raster_dep, wl_client_dep, wl_egl_dep, wl_cursor_dep, egl_dep, xkb_dep] + ui_window_deps,
  )
  obsunix_ui_dep = declare_dependency(
    link_with: ui_window_lib,
    include_directories: ui_inc,
    dependencies: [ui_raster_dep, wl_client_dep, wl_egl_dep, wl_cursor_dep, egl_dep, xkb_dep] + ui_window_deps,
  )
else
  ui_stub_lib = static_library(
    'obsunix-ui-stub',
    'studio_stub.cpp',
    include_directories: [obsunix_inc, ui_inc],
    dependencies: [ui_core_dep],
  )
  obsunix_ui_dep = declare_dependency(
    link_with: ui_stub_lib,
    include_directories: ui_inc,
    dependencies: [ui_raster_dep],
  )
  message('P6: Wayland/EGL window not built (missing libraries); run_studio() will report it')
endif

# ---- Demo ---------------------------------------------------------------------
if ui_have_text
  demo_sources = ['demo/main.cpp']
  demo_args = []
  if ui_have_window
    demo_sources += ['demo/window.cpp', 'demo/gl_check.cpp']
    demo_args += ['-DOBSUNIX_UI_WAYLAND=1'] + ui_portal_args
  endif
  demo_deps = [obsunix_ui_dep, obsunix_fixtures_dep]
  # With the overlay rasterizer the demo's preview shows overlays as streamed.
  if is_variable('obsunix_overlay_dep')
    demo_deps += obsunix_overlay_dep
    demo_args += '-DOBSUNIX_DEMO_OVERLAYS=1'
  endif
  obsunix_studio_demo = executable(
    'obsunix-studio-demo',
    demo_sources,
    cpp_args: demo_args,
    dependencies: demo_deps,
  )
endif
