#!/bin/sh
# Development inside the same SDK the package is built with, so what compiles
# and passes here is what the package gets. Nothing is installed on the host.
#
#   dev.sh                 shell in the SDK, project mounted, cwd = project
#   dev.sh build           meson setup (first time) and compile into build-flatpak/
#   dev.sh test [args]     build, then meson test [args]
#   dev.sh run [args]      build, then run build-flatpak/src/app/obsunix [args]
#                          (the studio window needs the host's Wayland socket,
#                          which the SDK sandbox is given below)
#   dev.sh <command...>    any other command, run in the SDK
set -eu

here=$(cd "$(dirname "$0")" && pwd -P)
root=$(cd "$here/../.." && pwd -P)
sdk=org.gnome.Sdk//51
filter_dir="$root/build-flatpak/src/media"

sandbox() {
  flatpak run --filesystem="$root" --filesystem=xdg-run/pipewire-0 --socket=wayland --device=dri --share=network \
    --env=OBSUNIX_DEEPFILTER_DIR="$filter_dir" --command=sh "$sdk" -c "cd '$root' && $*"
}

build() {
  sandbox 'set -e
    [ -f build-flatpak/build.ninja ] || meson setup build-flatpak -Dwerror=true
    python3 packaging/flatpak/deepfilter.py
    meson compile -C build-flatpak'
}

case "${1:-shell}" in
  shell) exec flatpak run --filesystem="$root" --filesystem=xdg-run/pipewire-0 --socket=wayland --device=dri --share=network \
           --env=OBSUNIX_DEEPFILTER_DIR="$filter_dir" --command=bash "$sdk" -c "cd '$root' && exec bash" ;;
  build) build ;;
  test)  shift; build; sandbox "meson test -C build-flatpak --print-errorlogs $*" ;;
  run)   shift; build; sandbox "build-flatpak/src/app/obsunix $*" ;;
  *)     sandbox "$*" ;;
esac
