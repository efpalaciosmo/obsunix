# P7 — Application integration

Composition root and entry point. Contract revision used: `obsunix-contract/8`.

## Integrated now

| Packet | Wired through | Where |
| --- | --- | --- |
| P1 screen capture | `make_desktop_screencast_adapter` (or injected portal/PipeWire backends) as `CoreAdapters::screen` | `composition.cpp` |
| P3 media engine | frames and blocks in via `SourceFeed`, scene and sources via `CoreMediaBinder`, one preview mailbox per canvas, engine as `PacketDistributor` | `composition.cpp` |
| P2 camera, microphone and system audio | Desktop adapters with PipeWire; both audio levels feed the studio meters | `composition.cpp` |
| Overlays | The Pango rasterizer is given to the engine; a chosen image is copied to `$XDG_DATA_HOME/obsunix/overlays/` so the scene keeps working when the original moves | `composition.cpp`, `overlay_images.cpp` |
| Accounts and chat | `accounts::make_accounts` with the keyring, only for the studio window (`src/platform/accounts`) | `bootstrap.cpp`, `secret_keys.cpp` |
| Desktop dialogs | The window exports its surface (`xdg-foreign`) so the screen picker and the file choosers open over the studio | `ParentWindow`, `studio_window.cpp` |
| P4 recording | `recording::make_recording` writes the shared encoder's output to Matroska | `bootstrap.cpp` |
| P5 streaming | `streaming::make_rtmp_streaming` runs one session per destination, each subscribed to its canvas | `bootstrap.cpp` |
| Saved scenes | `SceneStore` loads before the core is built and saves on every scene change, to `$XDG_CONFIG_HOME/obsunix/scenes.conf` (the app's own directory in the Flatpak) | `scene_store.cpp` |
| Saved settings | `SettingsStore` restores video settings, microphone and system audio volume and mute (not the chosen devices), the recording folder and the destinations from `settings.conf` next to the scenes (mode 0600) and saves each change. Stream keys never go into that file: they go to the desktop keyring through libsecret (`org.obsunix.StreamKey`), from a thread of their own, and come back with `RestoreStreamKey`. Without a keyring the destination is kept and its key typed again | `settings_store.cpp`, `secret_keys.cpp` |
| Recording folder | Until the user chooses one, the XDG Videos folder if it is writable. In the Flatpak the folder can only be chosen (Browse), not typed: the sandbox sees nothing else, so a typed path could be a temporary one | `bootstrap.cpp` |
| P6 studio | `run_studio(core, clock, preview, config)` with `config.vertical_preview`; `open_folder` hook via `xdg-open` | `bootstrap.cpp` |

## Entry point

```sh
obsunix              # studio window on the real desktop backends
obsunix --backends   # what is built and wired in this binary, and the encoders found
obsunix --self-check # core against stand-ins, never touches the desktop
obsunix --recover FILE # recover an interrupted MKV beside the original
```

## Status bar figures

`usage.cpp` samples once a second and averages over two, one keyframe interval.

* **CPU**: this process's CPU time as a share of all processors (`getrusage`).
* **GPU**: the busiest engine (encode, render, compute, ...) this process uses, from the DRM counters in
  `/proc/self/fdinfo`. Drivers that publish `drm-engine-*` there, such as amdgpu and i915, are covered;
  with others (xe, the NVIDIA driver) the figure is left out.
* **Mbps**: what each canvas's encoder actually produced, plus the shared audio, shown only while it
  encodes. It is not the upload rate: each destination sends its own copy.

## Composition

```
capture adapters --frames--> SourceFeed --> MediaEngine --preview--> PreviewMailbox --> studio
      | opened/lost                            ^   | packets
      v                                        |   v
     Core <-- state --> CoreMediaBinder --------+   recording / streaming (guarded)
```

`Composition::create(options)` builds everything; the caller pumps `core()` (`run_studio` does). Destruction closes every capture session first, then stops the engine, so nothing reports to a destroyed core.

## Decisions made at integration

- **First frame of a replacement (`source_feed.hpp`).** An adapter starts delivering frames when it reports `opened`, but the core and the engine only learn at the next `pump()`, and the engine ignores sessions that are not current. A screen share that does not change may send no second frame, so the replacement would stay on the old picture. `SourceFeed` keeps the newest frame of a not-yet-current session and replays it when the core makes it current. Verified by a test that fails without the replay.
- **Encoder guard (`output_guard.hpp`).** P4/P5 adapters are wrapped when plugged in. `start` fails at once with the engine's reason if it cannot encode (no H.264 or AAC encoder installed), instead of an output that connects and receives nothing. An encoder fault while an output is active fails that output with the reason, stops its adapter, and ignores whatever the adapter reports afterwards. The outputs fail independently of each other, and an idle output is left alone. A video encoder fault names its canvas, so a vertical fault leaves the recording and the horizontal destinations running. The factories receive the engine as `PacketDistributor`; recording attaches and each streaming session subscribes.
- **No engine, no encoding.** Without GStreamer headers the binary has no media engine: screen capture still opens but nothing is composed or previewed, and outputs report that nothing can be encoded. `--backends` says so.
- Engine faults are printed to stderr (`obsunix: encoding stopped: …`) as well as failing the outputs.

The studio and `obsunix --backends` use the same production factories. Integration fixtures inject their own factories through `CompositionOptions`. Meson links each adapter when its build dependencies are available.

## Tests

```sh
packaging/flatpak/dev.sh test --suite integration --suite app
```

`tests/integration/test_guards.cpp`: the guards in front of fake outputs through the real core (missing encoder, healthy recording, fault on an active output only, recording and stream failing independently, key not in the failure, idle fault).
`tests/integration/test_composition.cpp`: the application with substitute portal and stream backends and a manual media clock: stand-in failures name the missing packet; screen pixels reach the preview; replacement keeps the new first frame; a cancelled replacement keeps the picture; losing the share blanks the preview; layout and mic commands reach the engine; removing the source and destroying the app close the portal session; recording start follows encoder availability (and, where an H.264 and an AAC encoder exist, receives headers, a keyframe and audio from the engine).

`tests/integration/test_concurrent_outputs.cpp` runs both production adapters on a single media engine with a synthetic screen and a loopback RTMP endpoint. The fixture drops a live connection, then continues and decodes the Matroska recording. A second case supplies an invalid recording location and checks that the endpoint continues receiving media.

`tests/integration/test_studio_outputs.cpp` records while broadcasting to two horizontal destinations and a vertical one, switches scenes, cuts one destination, and decodes the file and what the endpoints received. `test_scene_store.cpp` reopens the application and compares the scenes.

## Desktop acceptance

Run `packaging/flatpak/build.sh` and `tests/packaging/check.sh` for the installed Flatpak. On niri, open the studio with `flatpak run org.obsunix.OBSUnix`.

1. Select a monitor through the screen portal, the camera and a microphone, and confirm that both previews and the level meter respond. Replace the monitor with a window, cancel a subsequent replacement, and check that the selected window stays visible.
2. Prepare the scenes "Empezamos pronto" and "En directo". Move, resize, reorder and hide layers with the pointer and the keyboard, on both canvases. Close and reopen: the scenes and their composition are still there.
3. Check that recordings default to the Videos folder, then select another one through the file portal. Record, switch scenes, mute the mic, and stop. Open the saved file and check picture, audio, mute, and the moment of each switch. Make a second recording to the same folder and verify that both files remain.
4. With controlled RTMP(S) test endpoints, publish to two horizontal destinations and one vertical while recording. Cut one: the others and the recording continue and the cut one reconnects. Turn a destination off and on during the broadcast.
5. Watch the CPU, GPU and Mbps figures in the bottom bar with both canvases and the window idle, then with the broadcast running; compare them with the system monitor. Stop outputs, switch an existing share from 30 to 60 fps and record again. Check motion at 1080p60 and confirm no new picker appears.
6. Add a destination with a synthetic key, close and reopen: the destination, its key and the video settings are still there. Remove it.

7. Mute the microphone and select **Start broadcast**: the check names it, **Cancel** stays off air. Close and reopen: the microphone is still muted.
8. Start the studio from a terminal, record, and press Ctrl+C: the window closes by itself and the file plays to the end.
9. Open the screen picker and both file choosers: each belongs to the studio window.
10. Play something, capture system audio, and record while speaking: both are heard, each slider and mute acts on its own, and headphones or a second output can be chosen.
11. Add a text (with accents and an emoji) and a PNG logo with transparency. Move and resize them on both canvases, record, and compare the file with the preview. Close and reopen: they are still there.
12. With your own application credentials, sign in to Twitch and YouTube, change a title and see it on the platform, and read both chats during a private or test broadcast. Delete a message from the platform and see it leave the studio. Close and reopen: still signed in. Sign out.
13. Sign in with Google: the **YouTube account** destination appears. Leave the visibility at Unlisted and select **Start broadcast**: the broadcast goes live in YouTube Studio without touching it, a message written there shows in the Chat tab, and stopping ends it.

These desktop steps require a person at the picker and an authorized recording folder. Use a synthetic stream key with the controlled endpoint.
