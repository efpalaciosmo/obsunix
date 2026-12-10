# P7 — Application integration

Composition root and entry point. Contract revision used: `obsunix-contract/1`. No public header under `include/obsunix/` and no root build file was changed (`tests/integration` was already registered by P0).

## Integrated now

| Packet | Wired through | Where |
| --- | --- | --- |
| P1 screen capture | `make_desktop_screencast_adapter` (or injected portal/PipeWire backends) as `CoreAdapters::screen` | `composition.cpp` |
| P3 media engine | frames and blocks in via `SourceFeed`, scene and sources via `CoreMediaBinder`, preview into `PreviewMailbox`, engine as `PacketDistributor` | `composition.cpp` |
| P2 camera and microphone | Desktop adapters with PipeWire; microphone level feeds the studio meter | `composition.cpp` |
| P4 recording | `recording::make_recording` writes the shared encoder's output to Matroska | `bootstrap.cpp` |
| P5 streaming | `streaming::make_rtmp_streaming` publishes the shared encoder's output to one destination | `bootstrap.cpp` |
| P6 studio | `run_studio(core, clock, preview, config)`; `open_folder` hook via `xdg-open` | `bootstrap.cpp` |

## Entry point

```sh
obsunix              # studio window on the real desktop backends
obsunix --backends   # what is built and wired in this binary, and the encoders found
obsunix --self-check # core against stand-ins, never touches the desktop
```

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
- **Encoder guard (`output_guard.hpp`).** P4/P5 adapters are wrapped when plugged in. `start` fails at once with the engine's reason if it cannot encode (no H.264 or AAC encoder installed), instead of an output that connects and receives nothing. An encoder fault while an output is active fails that output with the reason, stops its adapter, and ignores whatever the adapter reports afterwards. The two outputs fail independently of each other, and an idle output is left alone. The factories receive the engine as `PacketDistributor`; the adapter attaches on `start` and detaches on `stop`.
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

## Desktop acceptance

Run `packaging/flatpak/build.sh` and `tests/packaging/check.sh` for the installed Flatpak. On niri, open the studio with `flatpak run org.obsunix.OBSUnix`.

1. Select a monitor through the screen portal and a microphone, and confirm that the preview and level meter respond. Replace the monitor with a window, cancel a subsequent replacement, and check that the selected window stays visible. Grant camera access and check all three layouts.
2. Select a recording folder through the file portal. Record, mute the mic, switch layouts, and stop. Open the saved file and check picture, audio, mute, and layout timing. Make a second recording to the same folder and verify that both files remain.
3. With a controlled RTMP(S) test endpoint, confirm publishing and receive audio and video while recording at the same time. Interrupt the endpoint, then confirm that the recording continues and finalizes. Try a failing recording location while streaming and confirm that the receiver continues to get media. Stop each output independently.

These desktop steps require a person at the picker and an authorized recording folder. Use a synthetic stream key with the controlled endpoint.
