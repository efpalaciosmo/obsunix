# P7 — Application integration

Composition root and entry point. Contract revision used: `obsunix-contract/1`. No public header under `include/obsunix/` and no root build file was changed (`tests/integration` was already registered by P0).

## Integrated now

| Packet | Wired through | Where |
| --- | --- | --- |
| P1 screen capture | `make_desktop_screencast_adapter` (or injected portal/PipeWire backends) as `CoreAdapters::screen` | `composition.cpp` |
| P3 media engine | frames and blocks in via `SourceFeed`, scene and sources via `CoreMediaBinder`, preview into `PreviewMailbox`, engine as `PacketDistributor` | `composition.cpp` |
| P6 studio | `run_studio(core, clock, preview, config)`; `open_folder` hook via `xdg-open` | `bootstrap.cpp` |

Not integrated (stand-ins that fail with a message naming the packet; the plug-in points are `CompositionOptions` factories): camera and microphone (P2), recording (P4), streaming (P5), Flatpak (P8). The studio's mic meter (`StudioConfig::mic_level`) is unset until P2 provides a level.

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

## Plugging in the remaining packets

In `bootstrap.cpp`, set the factory on the `CompositionOptions` passed to `Composition::create`, and link the packet's `<component>_dep` in `meson.build`:

```cpp
options.make_microphone = [](VideoSink& v, AudioSink& a) { return p2::make_microphone(a); };  // P2
options.make_recording  = [](PacketDistributor& d) { return p4::make_recording(d); };         // P4
options.make_streaming  = [](PacketDistributor& d) { return p5::make_streaming(d); };         // P5
```

The names are illustrative; use the packets' real entry points. P4/P5 adapters call `distributor.attach(...)` in `start()` and `detach(...)` before finalizing, as P3's README describes.

## Tests

```sh
meson test -C build --suite integration --print-errorlogs
```

`tests/integration/test_guards.cpp`: the guards in front of fake outputs through the real core (missing encoder, healthy recording, fault on an active output only, recording and stream failing independently, key not in the failure, idle fault).
`tests/integration/test_composition.cpp`: the application with substitute portal and stream backends and a manual media clock: stand-in failures name the missing packet; screen pixels reach the preview; replacement keeps the new first frame; a cancelled replacement keeps the picture; losing the share blanks the preview; layout and mic commands reach the engine; removing the source and destroying the app close the portal session; recording start follows encoder availability (and, where an H.264 and an AAC encoder exist, receives headers, a keyframe and audio from the engine).

## Milestones (see docs/integration.md)

| Milestone | Status |
| --- | --- |
| First recording | **Not reached.** Needs P2 (microphone) and P4 (recording). Screen capture → core → engine → preview is integrated and tested with substitutes. |
| Packaged recording, live destination, concurrent outputs | Not started (P8, P5, P4/P5). The guard's independent-failure rules are tested with fakes. |
| Complete MVP | Not reached. |

## Checks that need more than this build host had

Verified headlessly: composition, state-to-engine wiring, preview pixels, replacement, loss, close and shutdown, guards, and both build configurations (full, and host-only with no GStreamer or Wayland development files).

Not verified:

- The studio window running against the composition on niri, and a real screen share into the preview. It needs a person at the desktop and `libpipewire` at build and run time.
- Encoding end to end through the composition: the build host had no AAC encoder (`avenc_aac`, `fdkaacenc`, `voaacenc`), so the encoded half of `recording_start_follows_what_the_encoder_can_do` prints a note and returns early. P3's own engine tests fail there for the same reason (7 of 14).
- Preview-to-file correspondence, hidden-window output continuity, and every item that needs P2, P4, P5 or P8.
