# Round 3: studio and scenes, two canvases, multistream

## Integration checkpoint

The three branches are integrated. The single-destination API is gone, the
vertical preview is wired, scenes are saved, and a video encoder fault stays on
its canvas. The SDK suite passed 128/128 over eight repeats, and the package
builds and passes `--self-check`, `--backends` and `--encode-check` without being
installed. Since then destinations are saved (keys in the desktop keyring), the
go-live check from the product specification is in, and RTMPS is tested on
loopback. Open: the [desktop acceptance on niri](../src/app/README.md#desktop-acceptance)
with the installed package, real services, and idle CPU of the studio with two
previews.

The rest of this page is the assignment the agents started from.

Baseline: branch `integration/round-3` at the commit that adds this file, under
`obsunix-contract/2`. It builds with `-Werror` and passes 15/15 in the GNOME SDK 51.

## What the contract already gives you

Read `include/obsunix/{scene,state,commands,adapters,types,ids}.hpp` and
`tests/core/test_studio.cpp`. The core behavior below is implemented and tested.

- **Scenes** (`SceneState::scenes`, `active`): each `Scene` places the screen and
  camera independently on `CanvasId::Horizontal` and `Vertical`. A `Layer` has a
  box in canvas fractions, a visibility flag, and its position in the bottom-first
  array. The source is fitted and centered inside the box and clipped to the
  canvas. A hidden layer, or a source without a frame, draws nothing: there is no
  "camera fills the canvas" fallback any more. `canvas_size()` gives 1280x720 and
  720x1280. `SetLayout` applies a preset to the active scene.
- **Destinations** (`Snapshot::destinations`, `broadcasting`): one session per
  destination through the same `StreamingAdapter`, with
  `StreamRequest::destination` and `canvas`. `StreamEvents::reconnecting` is not
  terminal; `live` follows it again.
- **Packets**: `PacketDistributor::subscribe(canvas, sink)` / `unsubscribe(sink)`
  give any number of independent subscribers per canvas, sharing one encoding.
  `PacketRouter` already implements this and routes video by canvas
  (`publish(packet, canvas)`). The engine does not encode the vertical canvas yet.
- The single-destination API (`Snapshot::stream`, `SetDestination`,
  `StartStreaming`, `StopStreaming`) is transitional. The integrator removes it
  after the round. Do not build new behavior on it.
- Scene persistence is the integrator's (`src/app`); the core accepts saved scenes
  in its constructor.

## Assignments

| Agent | Worktree / branch | Edits only |
| --- | --- | --- |
| Studio | `../obsunix-r3-studio` / `feature/r3-studio` | `src/ui/`, `tests/ui/` |
| Canvases | `../obsunix-r3-canvases` / `feature/r3-canvases` | `src/media/`, `tests/media/` |
| Multistream | `../obsunix-r3-multistream` / `feature/r3-multistream` | `src/outputs/streaming/`, `tests/streaming/` |

The integrator owns `include/obsunix/`, `src/core/`, `src/app/`,
`src/outputs/recording/`, `tests/core/`, `tests/integration/`, root build files and
`packaging/`.

## Seams between agents

Use these names exactly; the integrator wires them in `src/app`.

- `media::MediaEngine::create(config, clock, PreviewMailbox& horizontal,
  PreviewMailbox* vertical = nullptr)` (Canvases).
- `media::CoreMediaBinder` applies the active scene to the engine; no app change
  needed for scene edits (Canvases).
- `ui::StudioConfig::vertical_preview` (`PreviewMailbox*`, default null). The
  horizontal mailbox stays a parameter of `run_studio` (Studio).
- `streaming::make_rtmp_streaming(PacketDistributor&, RtmpOptions)` keeps its
  signature; the adapter it returns runs many sessions (Multistream).

## Studio

Turn the single-scene window into a studio.

- Scene list: create, duplicate, rename, remove, switch. Switching and editing stay
  available while recording and broadcasting.
- Layer panel for the canvas being edited: move, resize, reorder, show and hide the
  screen and camera. Direct manipulation on the preview plus keyboard control.
  While dragging, submit at most one `SetLayer` per pump (see the gain slider).
- Both canvases visible or switchable, with the vertical preview from
  `vertical_preview`. Without frames, draw the layer boxes so the editor is usable
  with synthetic data.
- Destinations panel replacing the single-destination fields: add, edit, remove,
  enable, canvas assignment, per-destination state (including Reconnecting and the
  failure reason), start and stop of the broadcast. Keys are never shown.
- Keep Adwaita Dark with accent `#ff7800` and the existing keyboard focus rules.
  Idle CPU must not regress.

Acceptance (tests in `tests/ui/` against the real core with fake adapters):
prepare "Empezamos pronto" and "En directo" with different compositions, switch
between them during a recording, and manage three destinations. Check the rendered
screenshots from the CPU renderer by looking at them.

## Canvases

- Compose both canvases from the same latest source frames, following the active
  scene's layers.
- One video encoder per canvas, running only while that canvas has a subscriber;
  audio encoded once for all. Keyframe requests and demand are per canvas.
  Subscribing or unsubscribing on one canvas must not restart the other's encoder.
- Vertical preview into the second mailbox. `attach(OutputKind::Recording)` stays
  the horizontal canvas.
- Do not compose a canvas nobody watches or encodes, and report the CPU cost of two
  canvases with `tests/media/bench_pipeline.cpp`.

Acceptance (tests in `tests/media/`): with a synthetic screen and camera, move or
hide the camera only on vertical; both previews and both decoded outputs show
different framing, and the horizontal one is unchanged. Switching the active scene
while a horizontal sink is subscribed shows up in the decoded video.

## Multistream

- Several concurrent RTMP(S) sessions, each with its own pipeline, bounded queue
  and `subscribe(request.canvas, sink)` subscription. No shared failure path.
- A session that was live and drops reports `reconnecting` and retries with capped
  exponential backoff (configurable in `RtmpOptions`) until stopped, then reports
  `live` again. Every new connection resubscribes so it starts with codec
  configuration and a keyframe. A destination that rejects before ever going live
  fails terminally.
- `stop` works while connecting, live and reconnecting. Destruction with many
  sessions does not hang.
- No key in any message or log, including when two destinations differ only by key.

Acceptance (tests in `tests/streaming/`): with a simulated distributor (synthetic
horizontal and vertical packets) and loopback servers, publish two horizontal
destinations and one vertical; cut one horizontal; the other two keep receiving
without a gap or reconnect, and the cut one reconnects and decodes.

## Rules for all three

- Work only in your worktree and branch, and commit there. Do not touch `main`,
  other worktrees or branches. Do not push.
- Read `AGENTS.md`, `docs/AGENTS.md` and the README of the code you change; update
  that README.
- Build and test inside the Flatpak SDK, limiting parallelism because three agents
  share the machine:

  ```sh
  packaging/flatpak/dev.sh meson setup build-flatpak -Dwerror=true   # first time
  packaging/flatpak/dev.sh meson compile -C build-flatpak -j4
  packaging/flatpak/dev.sh meson test -C build-flatpak --no-rebuild --print-errorlogs
  ```

- Do not edit integrator paths. If you need a change there, describe it under
  "Requests to the integrator" with the exact change and why.
- This is a person's desktop: no pickers, permission prompts or visible windows, no
  camera or microphone captures saved. Loopback and synthetic endpoints only.
- Code, comments and docs in English.

## Report

Branch and commits; test results; what was verified and how; what was not;
requests to the integrator; follow-ups.
