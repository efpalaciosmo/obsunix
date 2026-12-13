#!/bin/sh
# Acceptance checks for the INSTALLED OBSUnix Flatpak (packet P8). Build and
# install it first:  packaging/flatpak/build.sh
#
# Every check runs the application or its tools INSIDE the sandbox, so what is
# verified is what the package really contains: the runtime's GStreamer, the
# codec extension, PipeWire support, and the permission set.
#
#   tests/packaging/check.sh
#
# Exit status: 0 when every check passed (skipped checks do not fail).
set -u

app=org.obsunix.OBSUnix
here=$(cd "$(dirname "$0")" && pwd -P)
root=$(cd "$here/../.." && pwd -P)
failed=0

pass() { printf '  ok      %s\n' "$1"; }
fail() { printf '  FAILED  %s\n' "$1"; failed=$((failed + 1)); }
skip() { printf '  skipped %s (%s)\n' "$1" "$2"; }
# in_sandbox <command...>: run a command of the package's runtime in its sandbox.
in_sandbox() {
  cmd=$1
  shift
  flatpak run --command="$cmd" "$app" "$@" 2>/dev/null
}

if ! flatpak info "$app" >/dev/null 2>&1; then
  echo "$app is not installed; run packaging/flatpak/build.sh first" >&2
  exit 2
fi

echo "permissions"
perms=$(flatpak info --show-permissions "$app")
for forbidden in 'x11' 'fallback-x11' 'devices=all' 'session-bus' 'system-bus' 'pulseaudio' \
                 'ssh-auth' 'gpg-agent' 'dbus-access' 'talk-name'; do
  if printf '%s\n' "$perms" | grep -q "$forbidden"; then fail "no $forbidden"; else pass "no $forbidden"; fi
done
printf '%s\n' "$perms" | grep -q 'sockets=.*wayland' && pass "wayland socket" || fail "wayland socket"
printf '%s\n' "$perms" | grep -q 'shared=.*network' && pass "network (RTMP)" || fail "network (RTMP)"
# Filesystem access is the PipeWire socket (microphone) and the Videos folder
# (recordings). Anything else, in particular home or host, is a broader
# permission than the package needs.
fs=$(printf '%s\n' "$perms" | sed -n 's/^filesystems=//p' | tr -d ';')
case "$fs" in
  xdg-run/pipewire-0xdg-videos|xdg-videosxdg-run/pipewire-0)
    pass "filesystem access is only the PipeWire socket and the Videos folder" ;;
  *) fail "filesystem access is only the PipeWire socket and the Videos folder (got: $fs)" ;;
esac

echo "application"
v=$(flatpak run "$app" --version 2>/dev/null)
case "$v" in "obsunix "*) pass "starts: $v" ;; *) fail "starts (got: $v)" ;; esac
flatpak run "$app" --self-check >/dev/null 2>&1 && pass "self-check" || fail "self-check"

backends=$(flatpak run "$app" --backends 2>/dev/null)
for want in 'portal built' 'PipeWire built' 'studio window: built' 'media engine: running' \
            'camera: PipeWire built' 'microphone: PipeWire built' 'recording: integrated' 'streaming: integrated'; do
  printf '%s\n' "$backends" | grep -q "$want" && pass "backends: $want" || fail "backends: $want"
done

echo "camera and microphone"
case "$(uname -m)" in
  x86_64|aarch64)
    in_sandbox /app/libexec/obsunix/obsunix-deepfilter </dev/null &&
      pass "DeepFilterNet model loads" || fail "DeepFilterNet model loads" ;;
esac
devs=$(flatpak run "$app" --devices 2>/dev/null)
printf '%s\n' "$devs" | grep -q '^microphones: [1-9]' && pass "microphones visible from the sandbox ($(printf '%s\n' "$devs" | sed -n 's/^microphones: //p'))" \
  || skip "microphones visible from the sandbox" "none found: no PipeWire access or no microphone"
printf '%s\n' "$devs" | grep -q '^cameras: [1-9]' && pass "camera offered through the portal" \
  || skip "camera offered through the portal" "the portal reports no camera"
mc=$(flatpak run "$app" --mic-check 2>&1)
printf '%s\n' "$mc" | grep -q 'mic-check ok' && pass "microphone delivers audio ($(printf '%s\n' "$mc" | grep 'audio in' | tr -s ' '))" \
  || { fail "microphone delivers audio"; printf '%s\n' "$mc" | sed 's/^/          /'; }

echo "codecs and media plugins in the sandbox"
for element in x264enc avenc_aac h264parse aacparse appsrc appsink videoconvert audioresample avdec_h264 avdec_aac matroskamux flvmux rtmp2sink; do
  in_sandbox gst-inspect-1.0 "$element" >/dev/null && pass "gstreamer element $element" \
    || fail "gstreamer element $element"
done
where=$(in_sandbox gst-inspect-1.0 x264enc | sed -n 's/^ *Filename *//p')
[ -n "$where" ] && printf '  info    x264enc comes from %s\n' "$where"
out=$(flatpak run "$app" --encode-check 2>&1)
printf '%s\n' "$out" | grep -q 'encode-check ok' && pass "encodes H.264 + AAC ($(printf '%s\n' "$out" | grep 'packets' | tr -s ' '))" \
  || { fail "encode-check"; printf '%s\n' "$out" | sed 's/^/          /'; }

echo "desktop integration"
ver=$(in_sandbox gdbus call --session --dest org.freedesktop.portal.Desktop \
  --object-path /org/freedesktop/portal/desktop --method org.freedesktop.DBus.Properties.Get \
  org.freedesktop.portal.ScreenCast version)
if [ -n "$ver" ]; then
  pass "ScreenCast portal reachable from the sandbox: $ver"
  types=$(in_sandbox gdbus call --session --dest org.freedesktop.portal.Desktop \
    --object-path /org/freedesktop/portal/desktop --method org.freedesktop.DBus.Properties.Get \
    org.freedesktop.portal.ScreenCast AvailableSourceTypes)
  pass "source types: $types"
else
  skip "ScreenCast portal" "no session bus or portal in this environment"
fi

echo "metadata"
if flatpak run --filesystem="$root" --command=sh org.gnome.Sdk//51 \
     -c "desktop-file-validate '$root/packaging/flatpak/$app.desktop'" >/dev/null 2>&1; then
  pass "desktop file validates"
else
  fail "desktop file validates"
fi
for f in "share/applications/$app.desktop" "share/metainfo/$app.metainfo.xml" \
         "share/icons/hicolor/scalable/apps/$app.svg"; do
  flatpak run --command=test "$app" -f "/app/$f" && pass "installed: $f" || fail "installed: $f"
done

echo
if [ "$failed" -eq 0 ]; then echo "all checks passed"; else echo "$failed check(s) FAILED"; fi
[ "$failed" -eq 0 ]
