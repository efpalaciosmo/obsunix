# Round 2: what is left, and who does it

## Integration checkpoint

`integration/round-2` combines the P4 recording (`61c3971`), P5 streaming
(`92d699e`), and studio integration (`32f4812`) work under `obsunix-contract/1`.
The GNOME SDK 51 suite verifies playable Matroska, RTMP publishing to a
loopback server, and both directions of output failure isolation. The built
Flatpak starts its headless checks with both production adapters registered.
See the [application handoff](../src/app/README.md#desktop-acceptance) for the
remaining niri checks: the capture and recording-folder pickers, real devices,
and concurrent recording and publishing from the installed package. RTMPS
certificate exchange also remains to be tested.

The [media benchmark](../src/media/README.md#synthetic-pipeline-benchmark)
now records the first before/after comparison. The live PipeWire copy,
studio idle CPU, and ScreenCast parent window and restore token are still open.

## Original assignments

Baseline: `main`. It contains P0–P3, P6, P7 and P8 working together (see [integration.md](integration.md) and `src/app/README.md`). Three agents start from the tip of `main`, each in its own worktree and branch, with disjoint files.

At the start of the round, local recording (P4) and RTMP streaming (P5) were
stand-ins. The project also lacked an authorized save location inside Flatpak
and measurements of pipeline CPU use.

| Agent | Worktree / branch | Work | Edits only |
| --- | --- | --- | --- |
| **P1** | `../obsunix-p1` / `feature/p1-screencast` | **P5 RTMP(S) streaming**, then P1 follow-ups (portal parent window and restore token, P1 side only) | `src/outputs/streaming/`, `tests/streaming/`, `src/platform/screencast/` **except** `pipewire_receiver.cpp`, `tests/screencast/` |
| **P3** | `../obsunix-p3` / `feature/p3-media` | **Efficiency**: measure the whole path (capture → compose → encode → preview), then make it cheaper | `src/media/`, `tests/media/`, plus `src/platform/screencast/pipewire_receiver.cpp`, `src/platform/devices/pipewire_backend.cpp`, `src/platform/devices/video_convert.cpp`, `tests/devices/` |
| **P6** | `../obsunix-p6` / `feature/p6-studio` | **P4 local recording**, the folder chooser (file portal) for its location, recording/stream UI states, and the studio's idle CPU | `src/outputs/recording/`, `tests/recording/`, `src/ui/`, `tests/ui/` |

## Rules for all three

- Start from `main` (the worktree is already at its tip). Commit only to your own branch. Do not touch `main`, other worktrees, or branches. Do not push.
- Read `AGENTS.md`, `docs/AGENTS.md`, `docs/contracts.md`, `docs/work-packets.md` and the README of the code you change.
- **Build and test inside the Flatpak SDK**: `packaging/flatpak/dev.sh test` (it builds into this worktree's `build-flatpak/`). Do not install anything on the host.
- **Do not edit** `include/obsunix/` (shared contract), root `meson.build`, `src/app/`, `packaging/`, `tests/integration/`, `tests/packaging/`. If you need a change there, do not make it: describe it in your report under "Requests to the integrator" with the exact change and why. The integrator wires new adapters into `src/app` (factories in `CompositionOptions`) and the Flatpak permissions. Provide: a `make_*` factory, an `obsunix_<name>_dep` in your `meson.build`, and a README with the handoff.
- The machine is a person's desktop. Do not open pickers, permission prompts, or visible windows; do not save camera images or microphone audio anywhere. Anything that needs a person at the desktop goes in the report as "needs the user", with the exact command. Short headless checks against the real microphone are fine (nothing stored).
- Never print, log, or commit a stream key or credential. Tests use loopback or synthetic endpoints only; no external hosts.
- Keep code, comments and docs in English. Report honestly: what ran, what did not, with numbers. Commit with the trailer `Co-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>`.

## Report format

Branch and commit(s); test results (`packaging/flatpak/dev.sh test` output summary); what was verified and how; what was not verified; requests to the integrator; follow-ups you found.

## P1 agent: P5 streaming, then P1 follow-ups

1. **P5** exactly as in `work-packets.md`: validate one endpoint and key; publish the encoded feed (`PacketDistributor::attach(OutputKind::Streaming, sink)` delivers headers then starts at a keyframe); connection states from real backend signals; sanitized errors (no key, ever); bounded network buffering; a stall or dropped connection becomes a local streaming failure; manual retry; an independent stop; stop while connecting. The elements `flvmux`, `rtmp2sink` (and TLS for `rtmps://`) should be in the Flatpak runtime: check with `gst-inspect-1.0` in the SDK before choosing. The packets are AVCC H.264 and raw AAC (see `src/media/README.md`). Test against a local controlled endpoint on loopback with synthetic media, and show that what it receives decodes.
2. **P1 follow-ups** (after P5 is done): pass the Wayland window handle to the ScreenCast portal as `parent_window` (the field exists; the UI side is not yours: expose a provider in `ScreenCastDeps` and document how P6 should fill it), and support the portal's `restore_token` with `persist_mode` so the picker is not shown on every start. Do not touch `pipewire_receiver.cpp` (P3 agent owns it this round).

## P3 agent: efficiency

Goal: the same result for less CPU, memory and latency, **without changing behavior**. Measure first, change second, measure again.

1. Build a repeatable benchmark (headless, no desktop, no picker): a synthetic 3840×2160 screen at 30 fps plus a 1280×720 camera and a tone, through the media engine with the real encoders, reporting CPU time per second of media (user+sys), per-stage cost (receiver copy, compose, preview hand-off, encode), peak memory, and dropped/skipped frames. Put it under `tests/media/` as a manual tool (not a registered test) and document the numbers you got.
2. Known facts to start from: composing a 4K frame into 1280×720 costs ~13.7 ms (scalar 3×3 sampling, `src/media/compositor.cpp`); the screen receiver copies every 4K frame (33 MB) out of a mapped DMA-BUF before the engine decides whether it needs it; the engine composes at 30 fps although the source may deliver more (the receiver now asks for at most 30 fps); `x264enc` already runs with `tune=zerolatency speed-preset=veryfast bframes=0` (`src/media/encoder.cpp`), so encoder tuning is about threads and bitrate/quality trade-offs, not the obvious presets; the camera path decodes MJPG and converts on the loop thread.
3. Candidates, in the order the measurements justify: skip the copy for frames the engine will not use; copy once and share; downscale during the copy; fixed-point or SIMD/multi-threaded scaling and conversion; avoid per-frame allocation (buffer pools); encoder tuning (`sliced-threads`, thread count, `speed-preset` against bitrate) with a quality check; reducing wakeups; making the preview cheaper when the window is hidden or the preview is slower than the engine. Anything that changes output (scaling quality, encoder preset) needs a stated before/after and a reason.
4. You own `pipewire_receiver.cpp` (screen), `pipewire_backend.cpp` and `video_convert.cpp` (camera) this round, because the biggest costs sit there. The existing tests must keep passing; add tests for what you change.
5. Report a before/after table. Say plainly what did not help.

## P6 agent: P4 recording, folder chooser, UI states

1. **P4** as in `work-packets.md`: accept an authorized save location and write a **distinct file** per recording (open, write, finalize, report the saved path); Matroska as the first container (report any constraint that changes that choice); an independent writer queue so a slow disk never stalls the other output; partial files reported distinct from a successful save; repeated recordings; an unwritable path; graceful finalization on stop and on shutdown. Packets are AVCC H.264 and raw AAC; the first packets are codec configuration (see `src/media/README.md`). Verify the file with a media probe (`gst-discoverer-1.0` or a decode) in a test.
2. **Folder chooser**: the Flatpak has no filesystem access, so the recording location must come from the file chooser portal (`org.freedesktop.portal.FileChooser`, select a directory), whose result is a path the app can write to through the document portal. Add it as a hook the studio calls (see `StudioHooks`); put the portal client where it fits your ownership and say where. Do not make it block the UI thread.
3. **UI**: make sure the studio shows recording and streaming states and failures (including "no encoder", saved path, partial file) for the real adapters, and measure the studio's idle CPU (window open, nothing changing). Fix redraw work that is not needed.
