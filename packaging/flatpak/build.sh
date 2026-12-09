#!/bin/sh
# Builds the OBSUnix Flatpak from this checkout and installs it for the current
# user. Needs flatpak and the org.flatpak.Builder app:
#   flatpak install --user flathub org.flatpak.Builder
# The runtime and SDK are installed from Flathub when missing.
set -eu

here=$(cd "$(dirname "$0")" && pwd -P)
root=$(cd "$here/../.." && pwd -P)
manifest="$here/org.obsunix.OBSUnix.yml"
builddir="$root/build-flatpak-pkg"

exec flatpak run --filesystem="$root" org.flatpak.Builder \
  --user --install --install-deps-from=flathub --force-clean \
  --state-dir="$root/.flatpak-builder" \
  "$builddir" "$manifest" "$@"
