# P8 — Flatpak

The application is built, tested, and run in Flatpak. Contract revision used: `obsunix-contract/1`. Owned paths: `packaging/flatpak/`, `tests/packaging/`.

## Runtime

`org.gnome.Platform//51` with `org.gnome.Sdk//51` (GCC 16, Meson, GStreamer 1.28, PipeWire 1.6, Wayland, EGL, xkbcommon, FreeType, fontconfig, GIO). The GNOME runtime is built on Freedesktop 26.08.

Where each piece the application needs comes from. Nothing is taken from the host.

| Need | Provided by | Used for |
| --- | --- | --- |
| GStreamer core, base, good, bad (`appsrc`, `appsink`, `videoconvert`, `audioresample`, `h264parse`, `aacparse`) | runtime | P3 encoder graph |
| **H.264 encoder `x264enc`** | `org.freedesktop.Platform.codecs-extra//26.08-extra`, an extension the runtime declares; Flatpak installs it with the runtime | P3 video encoding |
| **AAC encoder `avenc_aac`** and the H.264/AAC decoders | `gst-libav` in the runtime | P3 audio encoding, decoding in tests |
| PipeWire client library | runtime | P1 frames from the shared screen, P2 microphone and camera |
| libturbojpeg | runtime | P2 Motion-JPEG webcams |
| GIO / GDBus | runtime | P1 portal flow |
| Wayland, EGL, xkbcommon, wayland-cursor, FreeType, fontconfig | runtime | P6 window |
| Mesa/GL | `org.freedesktop.Platform.GL` | P6 rendering (`--device=dri`) |
| Fonts | the host's, exposed read-only by Flatpak | P6 (`JetBrainsMono Nerd Font`, fallback otherwise) |

`x264enc` is the default video encoder (`openh264enc` is its fallback). The
Freedesktop `openh264` extension is not declared: with `x264enc` present it
would never be used. On a system with the VA-API H.264 plugin and driver, opt
in per launch with `flatpak run --env=OBSUNIX_VIDEO_ENCODER=vah264enc org.obsunix.OBSUnix`.
Append `--encode-check` for a headless check before opening the studio.

## Microphone noise suppression

On x86_64 and aarch64, `deepfilter.json` pins the official
[DeepFilterNet v0.5.6](https://github.com/Rikorose/DeepFilterNet/releases/tag/v0.5.6)
LADSPA library with the embedded model and the MIT license. The SDK build downloads the
library on first build and checks its SHA-256 against the same manifest. The installed package
runs offline and requires no extra permissions. The helper and its library live under
`/app/libexec/obsunix`. The SDK wrapper points `OBSUNIX_DEEPFILTER_DIR` at their build directory.

## Commands

```sh
# Develop inside the SDK the package is built with (nothing is installed on the host)
packaging/flatpak/dev.sh test          # build + meson test, in build-flatpak/
packaging/flatpak/dev.sh run --backends
packaging/flatpak/dev.sh               # interactive shell

# Build and install the package for the current user, then check it
packaging/flatpak/build.sh             # needs: flatpak install --user flathub org.flatpak.Builder
tests/packaging/check.sh
flatpak run org.obsunix.OBSUnix        # the studio
flatpak run org.obsunix.OBSUnix --backends | --encode-check | --self-check
```

`--backends` lists what is wired and which encoders the sandbox has. `--devices` lists the microphones and cameras this process can reach; `--mic-check` opens the default microphone for a second and counts what arrives (records nothing). `--encode-check` runs the media engine for two seconds on a synthetic scene and verifies headers, a keyframe, and video and audio packet counts.

## Permissions (`finish-args`)

| Permission | Why |
| --- | --- |
| `--socket=wayland` | The window is a native Wayland client. No X11 and no X11 fallback: the first target is niri on Wayland. |
| `--device=dri` | EGL/GLES rendering. |
| `--share=network` | RTMP(S) to the live destinations. |
| `--filesystem=xdg-run/pipewire-0` | Microphone: P2 reads audio sources from PipeWire (one client library for screen, camera and audio). It is as broad as the PulseAudio socket; there is no microphone portal to narrow it, so the PulseAudio socket is not granted as well. The camera needs no permission: it goes through the Camera portal, which asks the user the first time. |
| `--filesystem=xdg-videos` | Recordings go to the Videos folder by default. Any other folder is chosen through the file portal. |

Absent on purpose: host or home filesystem (only the PipeWire socket and the Videos folder), the PulseAudio socket, `/dev/video*`, X11, session or system bus access, `--talk-name`. Screen and window capture, the camera, and file selection go through portals, which need no permission. `tests/packaging/check.sh` fails if a broader permission appears.

## Decisions that are not mine to make

- **App id `org.obsunix.OBSUnix`.** Flathub requires the domain to be owned (`flatpak-builder-lint` reports `appid-url-not-reachable` for `obsunix.org`). Fine for local installs; before publishing, use a domain you control or `io.github.<account>.OBSUnix`, and change `StudioConfig::app_id` (P6) to match.
- **License.** The repository has no license, so the metainfo says `LicenseRef-proprietary`. Replace it before publishing.
- **Metainfo warnings** (no homepage URL, no `developer` element) wait for a real homepage and author.

## Verified

On this host (Fedora atomic, niri on Wayland, portal v5 with the GNOME backend), with the package built from this checkout and installed for the user:

- `meson test` passes in the SDK, including the media engine tests against the real encoders (14 of 14) and the integration tests with an actual encode.
- `tests/packaging/check.sh` passes: permissions, startup, `--self-check`, backends (portal, PipeWire, window, media engine), the GStreamer elements, `--encode-check` (about 59 video packets with a keyframe and 90 audio packets in 2 s, headers first), the ScreenCast portal reachable from the sandbox, and installed metadata.
- The studio window starts in the sandbox: it ran until stopped, with no error output.
- The PipeWire receiver of P1 is compiled and linked against the real library for the first time here (`-Werror`).

The round 2 build passed `--backends`, `--self-check`, and `--encode-check`
with the GNOME 51 runtime using `flatpak build --runtime --readonly`. The
binary reports that the production recording and streaming adapters are wired.

## Not verified

- A real screen share into the preview, a monitor and an individual window on niri (needs a person at the picker).
- Window contents, input, and scaling in the sandbox; only that it starts.
- The camera in the installed package: the Camera portal asks the first time the installed app id opens it. The microphone is checked in the package (`--mic-check`).
- A recording to a portal-granted folder and publishing from the installed
  package still need the [desktop acceptance run](../../src/app/README.md#desktop-acceptance).
- Installation from a repository on a machine without the dev setup. The package was installed from the local build repository; that the codec extension is pulled in automatically relies on the runtime's metadata, and was not exercised on a clean machine.
- A desktop take with the opt-in VA-API encoder, other GPU encoders, and
  `org.freedesktop.Platform.openh264`.
