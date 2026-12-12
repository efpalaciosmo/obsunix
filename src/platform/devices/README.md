# P2 — Camera, microphone and system audio

Contract revision used: `obsunix-contract/4`. Owned paths: `src/platform/devices/`, `tests/devices/`.

```cpp
#include "obsunix/devices/devices.hpp"
auto mic = obsunix::devices::make_desktop_microphone_adapter(audio_sink, clock);   // CaptureAdapter + level()
auto cam = obsunix::devices::make_desktop_camera_adapter(video_sink, clock);
```

P7 uses these by default (`CompositionOptions::make_camera/make_microphone` override them) and feeds `level()` to the studio's mic meter (`Composition::mic_level()`).

## How it works

- **Adapter** (`device_adapter.cpp`): `CaptureAdapter` for one slot. One `Session` per `open()`; every callback from the media thread goes through the session's mutex after a `closed_` check, so nothing reaches the core or a sink after `close()`. A device that ends on its own is reported as `lost` for that session only, and its stream is released on a reaper thread (a stream cannot be destroyed from its own callback). Replacement keeps the old device running until the core closes it. Tested against a fake `DeviceBackend` (`tests/devices`).
- **Microphone** (`pipewire_backend.cpp`): lists the PipeWire `Audio/Source` nodes and opens one as 48 kHz stereo float (PipeWire converts rate, channels and format). `default` follows the desktop's default input; an explicit device is not silently replaced when it disappears. Blocks are raw: gain and mute are applied by the media engine (`apply_mic_settings`), never here. Level: peak, −60…0 dBFS mapped to 0…1 with a short decay, taken before gain and mute, empty when no microphone is open.
- **System audio** (`make_desktop_system_audio_adapter`): lists the PipeWire `Audio/Sink` nodes and records what one plays (`stream.capture.sink`), in the same format as the microphone. `default` follows the desktop's default output. It is off until chosen. The PipeWire socket already granted covers it.
- **Camera**: asks the XDG **Camera portal** for access (`camera_portal.cpp`, GDBus), takes its PipeWire remote (which shows only cameras), and opens a stream. Outside a sandbox without the portal it falls back to the default PipeWire socket; inside one it reports `Unavailable`. The device list shows one *Default camera* until access has been granted (opening it is what asks), then the real cameras.
- **Video formats**: PipeWire does **not** convert video for a client stream, so what the camera produces must be handled here (`video_convert.cpp`): **MJPG** (libturbojpeg; what webcams offer at 720p/1080p), **YUY2** and **NV12** (BT.601 limited range), and raw BGRA/BGRx/RGBA/RGBx. Output is BGRA with opaque alpha. The webcam used for the checks offers raw YUY2 only up to 640×360 and MJPG up to 4K; the stream asks for up to 1080p and prefers MJPG.
- **Mirroring**: nothing in the pipeline mirrors the picture (`conversion_keeps_left_and_right_where_they_are`, the MJPG left/right test, and the integration test `a_camera_picture_keeps_its_left_and_right_all_the_way_to_the_preview` all assert it). Some webcams deliver a mirrored image from their firmware, though; `CameraOptions::flip_horizontal` (probe: `--flip`, application: `OBSUNIX_CAMERA_FLIP=1`, installed package: `flatpak override --user --env=OBSUNIX_CAMERA_FLIP=1 org.obsunix.OBSUnix`) undoes that. It is off by default: it is a property of a camera, not of the application.
- **Timestamps**: video and audio prefer the buffer header's CLOCK_MONOTONIC `pts` (same timeline as `SteadyClock`). Without a header, video uses arrival time and audio starts one block duration before arrival. The media engine uses audio timestamp differences for drift correction.

## Build

`libpipewire-0.3` (devices), `gio-2.0` (Camera portal), `libturbojpeg >= 3.0` (MJPG). Any can be missing: opening a device then fails with an `Unavailable` reason naming it, and the build still passes. `devices::backend_support()` reports it; `obsunix --backends` prints it.

## Checks

```sh
packaging/flatpak/dev.sh test                                   # unit + integration tests
packaging/flatpak/dev.sh build-flatpak/tests/devices/obsunix-devices-probe mic 3     # real microphone: level meter
packaging/flatpak/dev.sh build-flatpak/tests/devices/obsunix-devices-probe camera 4  # real camera (portal may ask)
packaging/flatpak/dev.sh build-flatpak/tests/devices/obsunix-devices-probe system 3  # what the default output plays
flatpak run org.obsunix.OBSUnix --devices | --mic-check         # inside the installed package
```

## Handoff

| Check | Result |
| --- | --- |
| Camera and microphone with fixtures; replacement and loss update the right source; nothing after `close()` | `tests/devices` (adapter, 12 cases) and `tests/integration` (injected P2 adapter through the composition) |
| Known audio sample for gain and mute | `microphone_delivers_the_known_sample_untouched_for_gain_and_mute`: a 440 Hz tone, peak 0.5, arrives bit-exact; `apply_mic_settings` then gives 0.5 / 0.75 / clamped / silent with timing kept |
| Video conversion | `test_video_convert.cpp`: YUY2, NV12, MJPG against known colours, stride and odd widths, JPEG with trailing padding |
| Real microphone, default and a named device (webcam mic, analog input) | ran on this host: ~48 kHz effective, level follows the input |
| Real camera through the portal, 1280×720 MJPG | ran on this host: ~20 frames/s over 4 s, opaque alpha |
| Microphone inside the installed Flatpak | `tests/packaging/check.sh` (`--mic-check`) |
| Real default output captured | ran on this host in the SDK: ~49 kHz effective, three outputs listed; nothing saved, and not played back to check the content |

**Not verified:** unplugging a device while streaming (the `lost` path is tested with a fake backend; a real USB removal was not done); the camera permission prompt for the *installed* app id (the portal asks the first time); NV12 and raw RGB cameras (the converters are unit-tested; no such camera was available); mic/camera sync and latency against the screen; hot-plug refresh of the list beyond what the registry reports on open; stereo microphones (the mono webcam mic is up-mixed by PipeWire).

**Decisions:** microphone access is the PipeWire socket (`--filesystem=xdg-run/pipewire-0`), not PulseAudio: one client library for screen, camera and audio, and no second code path. The PulseAudio socket is not granted. A PipeWire socket is as broad as the Pulse one (it can record any source); there is no portal for the microphone to narrow it.
