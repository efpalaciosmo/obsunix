# P6 tests: presentation model, controller, layout, and rendering. None needs a
# compositor; the window itself is exercised with `obsunix-studio-demo --window`
# on a real session (see src/ui/README.md).

ui_test_sources = [
  'test_view.cpp',
  'test_controller.cpp',
  'test_frame.cpp',
  'test_layers.cpp',
  'test_studio_scenes.cpp',
]
ui_test_deps = [ui_core_dep, obsunix_fixtures_dep, obsunix_test_main_dep]

if ui_have_text
  ui_test_sources += 'test_raster.cpp'
  ui_test_deps += ui_raster_dep
endif

ui_tests = executable('obsunix-ui-tests', ui_test_sources, dependencies: ui_test_deps)
test('ui model, controller, layout and rendering', ui_tests, suite: 'ui')

if ui_have_text
  # Every demo scenario renders to a picture; the run fails if any cannot.
  test('ui screenshots render', obsunix_studio_demo,
       args: ['--dump', meson.current_build_dir() / 'shots'], suite: 'ui')
endif
if ui_have_window
  # Same scenarios through GLES offscreen, compared with the CPU renderer. Needs
  # an EGL driver, so it is its own suite and not part of the default run.
  test('ui gles matches cpu renderer', obsunix_studio_demo,
       args: ['--gl-dump', meson.current_build_dir() / 'glshots'], suite: 'ui-gl', is_parallel: false)
endif
