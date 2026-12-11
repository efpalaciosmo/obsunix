project(
  'obsunix',
  'cpp',
  version: '0.1.0',
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'warning_level=3',
    'buildtype=debugoptimized',
    'b_ndebug=false',
  ],
)

fs = import('fs')

# Public headers (the shared contract). Feature components include these.
obsunix_inc = include_directories('include')

# ---- Core and shared fixtures (P0) -----------------------------------------
subdir('src/core')
subdir('tests/fixtures')

# ---- Component fragments (P1–P6, P8) ---------------------------------------
# A packet adds its build by creating a meson.build in its own directory; no
# edit to this file is needed. Fragments may use:
#   obsunix_core_dep         core library and public headers
#   obsunix_fixtures_dep     fake adapters, headless client, synthetic media
#   obsunix_test_main_dep    main() for tests written with the mini test header
# and register tests with test(..., suite: '<packet>'). Declare your own
# `<component>_dep` for P7 to link into the app.
optional_components = [
  'src/platform/screencast',   # P1
  'src/platform/devices',      # P2
  'src/platform/accounts',     # sign-in and chat
  'src/media',                 # P3
  'src/outputs/recording',     # P4
  'src/outputs/streaming',     # P5
  'src/ui',                    # P6
  'tests/screencast',
  'tests/devices',
  'tests/accounts',
  'tests/media',
  'tests/recording',
  'tests/streaming',
  'tests/ui',
  'tests/packaging',           # P8
]
foreach component : optional_components
  if fs.exists(component / 'meson.build')
    subdir(component)
  endif
endforeach

# ---- Application and P0 tests ----------------------------------------------
subdir('src/app')
subdir('tests/core')
subdir('tests/headless')

# P7 owns tests/integration and registers it here once it exists.
if fs.exists('tests/integration/meson.build')
  subdir('tests/integration')
endif
