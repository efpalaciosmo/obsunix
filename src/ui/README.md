# Studio UI

Contract revision used: `obsunix-contract/6`. Owned paths: `src/ui/`, `tests/ui/`.

## What is here

| Layer | Files | Depends on |
| --- | --- | --- |
| Presentation model | `model.{hpp,cpp}` | core state types only. `build_view(Snapshot, LocalUi)` is a pure function. |
| Controller | `controller.{hpp,cpp}` | core commands and `StateObserver`. The only place the UI talks to the core. |
| Layer geometry | `layers.{hpp,cpp}` | `LayerRect` only. Hit testing, moving and resizing layers. |
| Layout | `frame.{hpp,cpp}`, `draw.hpp`, `theme.hpp`, `text.{hpp,cpp}` | nothing. Produces a `DrawList` plus hit regions. |
| Rendering | `font`, `raster` (CPU), `gl_renderer` (GLES2) | FreeType + fontconfig; EGL for GLES. |
| Window | `studio_window.cpp`, `studio.hpp` | Wayland, EGL, xkbcommon, wayland-cursor. |
| Demo | `demo/` → `obsunix-studio-demo` | fixtures (fake core). |

`obsunix_ui_dep` is what the application links. Without the window libraries it still builds and
`run_studio()` returns an error saying the window is unavailable; the model, controller, layout and CPU
renderer are always built.

## The window

* **Left: scenes and layers.** Scenes can be switched, created, duplicated, renamed and removed (removal
  asks first; the last scene stays). The layer panel edits one canvas at a time: show/hide, select, swap the
  order and *Fill canvas*. Everything stays available while recording and broadcasting.
* **Center: both canvases** (16:9 and 9:16), layout presets, sources and microphone. Drag a layer to move
  it, drag a corner of the selected layer to resize it. A layer without a picture is drawn as a labelled
  box, so scenes can be composed before any source or video exists. A preset is highlighted only while
  both canvases still match it.
* **Scene history.** **Undo** and **Redo** above the scene list (Ctrl+Z, Ctrl+Shift+Z or Ctrl+Y) step
  through scene, layer and overlay edits; a whole drag is one step. Audio and output settings are not
  part of it.
* **Right: video, recording and broadcast.** The video card shows resolution, frame rate and bitrate;
  *Change…* opens them (1080p/720p/480p, 24/30/60, automatic or fixed bitrate), locked while an output runs.
  The destination editor offers YouTube, Twitch, Facebook or a custom server. The Twitch preset is its
  global RTMP ingest, without TLS. Each destination has its own switch, canvas (16:9 or 9:16), state,
  elapsed time, failure or reconnection reason, *Retry* and *Edit*. One button starts or stops the
  broadcast. A destination cannot be edited or removed while it is connecting, live, reconnecting or
  stopping; switch it off first.

Long scene and destination lists are paged. The list follows the active scene and the focused row.

## Integrating

```cpp
PreviewMailbox preview;                        // horizontal canvas
PreviewMailbox vertical;                       // vertical canvas
obsunix::ui::StudioConfig config;              // title, app id, font, hooks, mic level callback
config.vertical_preview = &vertical;           // optional; must outlive run_studio()
auto exit = obsunix::ui::run_studio(core, clock, preview, config);
core.shutdown();                               // outputs are idle by the time run_studio returns
```

`run_studio()` subscribes to the core, installs the core's wake handler, and pumps the core on the calling
thread; do not pump it elsewhere. It returns when the window closes and `Snapshot::outputs_idle()` holds.

Hooks and feeds the host supplies (all optional):

* **Browse…** uses the desktop FileChooser portal to choose a recording directory when GIO is available.
  The window supplies the controller with a chooser hook and forwards the returned document path on the
  studio thread. Canceling retains the existing location.
* **Recover…** picks an interrupted MKV and calls `StudioConfig::recover` on the chooser worker.
  The result goes to **Save to**. The recording card shows the recovered path or an error.
  `hooks.low_space_session` identifies the active recording to warn about low space.
* `StudioConfig::hooks.open_folder`: reveal a saved recording's folder. Unset hides the button. A sandboxed
  build should implement this with the OpenURI/OpenDirectory portal; the demo uses `xdg-open`.
* `StudioConfig::hooks.usage`: CPU, GPU and encoded bitrate figures, polled once a second and drawn at the
  right of the bottom bar. A figure left unset is not shown.
* `StudioConfig::mic_level`: microphone input level 0..1, polled while the mic is active and not muted.
* Preview: `PreviewMailbox` as defined in `include/obsunix/preview.hpp`; BGRA, RGBA, NV12 and I420 frames
  are displayed. The window shows the number of frames the mailboxes replaced before display.

## Behavior notes

* **Pending vs confirmed.** The UI does not change what it shows ahead of the core, except for what follows
  the hand: the gain slider and a layer being moved or resized. A submitted command marks its control
  pending; the confirmed value stays visible until the update arrives. The core emits nothing for a command
  that changes nothing, so the controller ends the pending period with `settle()` after each `Core::pump()`
  (the window does this itself).
* **Layer edits** send at most one `SetLayer` per pump; `settle()` sends the newest geometry still unsent.
  `Esc` during a drag restores where the layer was.
* **Independent outputs.** Recording and broadcast buttons issue only their own `Start*`/`Stop*`. Starting a
  recording sends the typed save location first (same pump, FIFO order).
* **Destinations.** Nothing is sent until the editor is confirmed. An empty key field keeps the stored key.
  *Retry* is off then on, as the core defines it. Saving a destination that is on while the broadcast runs
  reconnects it, because the core leaves an updated destination idle.
* **Stream keys.** A typed key lives only in the editor, reaches the core in `AddDestination` or
  `UpdateDestination`, and is drawn only as bullets. The destination list shows the server's host and port
  only, never the path, query or user info, in case a key was pasted into the URL. The editor does show the
  server URL as typed.
* **Closing with an output active** opens a modal: *Keep studio open* or *Stop and close*. The latter issues
  only the stops that apply and the window closes once `outputs_idle()`. *Keep studio open* stays available
  while they stop and cancels the close.
* **Go-live check.** *Start broadcast* first lists what looks unintended: no microphone, a muted one, volume
  at 0%, no signal for 3 s (level at or under −59 dBFS), or a visible layer of a canvas about to be sent whose
  source has no picture. *Cancel* has the focus; *Go live anyway* starts. With nothing to say, or when no
  destination could start (the core says why), it goes straight to the core. Turning a destination on during a
  broadcast does not ask.
* **Signals.** `SIGINT`, `SIGTERM` and `SIGHUP` stop the outputs without asking and close once the recording is
  finalized. The same signal a second time ends the process at once.
* **Overlays.** The *Overlays* card lists those of the active scene, top first; the switch acts on the
  canvas being edited. A chosen overlay is moved and resized on the preview like a layer, and is picked
  before the layers under it. A new one is placed clear of the others and selected.
* **System audio.** Off until captured; then it has the same volume, meter and mute as the microphone.
* **Chat and accounts** appear only when the host passes `StudioHooks::accounts`: a *Chat* tab in the
  broadcast card and a dialog that signs in (device code) and then changes the title.
  For YouTube the controller also keeps the *YouTube account* destination and holds *Start broadcast* until
  the broadcast exists (`src/platform/accounts/README.md`). A typed client
  secret is drawn only as bullets. `open_uri` is only ever given an `https` address.
* **Unavailable window.** The loop never blocks on drawing (swap interval 0, `wl_surface.frame` pacing), so an
  occluded window keeps pumping the core and simply stops painting.
* **Idle cost.** A repeated picture with a new timestamp needs no upload or redraw. While waiting for
  Wayland's frame callback the window leaves previews in the mailboxes, so the engine can suspend
  composition of unwatched canvases that have no output.
* **Scaling.** Layout is in logical pixels; the renderers apply the scale (fractional via
  `wp_fractional_scale_v1` + `wp_viewporter`, else the integer buffer scale). Minimum window is `kMinWindow`
  (940×660, so it fits half of a 1920-wide output) and is announced to the compositor. Well below it, the center
  column is not usable.
* **Fonts.** `JetBrainsMono Nerd Font` through fontconfig; any fallback fontconfig picks otherwise.

## Keyboard

| Keys | Where | Effect |
| --- | --- | --- |
| `Tab` / `Shift+Tab` | everywhere | move focus |
| `Enter` / `Space` | focused control | press |
| `↑` / `↓` | scene or destination rows | move between rows |
| `←` / `→` | layout presets, canvas selector | move within the group |
| `←` / `→`, `Home` / `End` | gain slider | adjust |
| `Delete` | focused scene | remove (asks first) |
| arrows | focused canvas | move the selected layer or overlay by 1% (`Ctrl`: 5%) |
| `Shift`+arrows | focused canvas | resize the selected layer or overlay by 1% (`Ctrl`: 5%) |
| `Enter` / `Space` | focused canvas | select the next layer or overlay |
| `Enter` / `Esc` | text field in a dialog | confirm / cancel |
| `Ctrl+Backspace` | text field | delete up to the cursor |
| `Ctrl+V` | text field | paste |
| `Esc` | menu, dialog, notice, drag | close or cancel |
| `Ctrl+Q` / `Ctrl+W` | everywhere | request close |

## Building

```sh
packaging/flatpak/dev.sh meson setup build-flatpak -Dwerror=true    # first time
packaging/flatpak/dev.sh meson compile -C build-flatpak -j4
packaging/flatpak/dev.sh meson test -C build-flatpak --no-rebuild --suite ui --suite ui-gl
build-flatpak/src/ui/obsunix-studio-demo --list
build-flatpak/src/ui/obsunix-studio-demo --dump DIR [--scale 1.5] [--size 940x660] [--only live]
build-flatpak/src/ui/obsunix-studio-demo --window                   # interactive, fake core
```

Run the demo through `packaging/flatpak/dev.sh` when the host lacks the libraries. The window build needs
`wayland-client`, `wayland-egl`, `wayland-cursor`, `egl`, `xkbcommon`, `wayland-scanner`,
`wayland-protocols` (≥ 1.31 for fractional-scale), `freetype2` and `fontconfig`. libGLESv2 is **not** linked;
GL entry points come from `eglGetProcAddress`.

## Verification

Automated, against the real core with fake adapters: view model, controller, layer geometry and editing
(pointer and keyboard, one `SetLayer` per pump), two prepared scenes switched during a recording, three
destinations through add, edit, remove, enable, canvas, reconnecting, failure, start and stop, keys absent
from the draw list, layout invariants and CPU rendering. The go-live check and the stop requests are covered at
the controller; the signal handlers themselves have not been exercised in a running window. Demo scenarios render to PNG and were inspected at
1280×800 and 940×660; the GLES renderer is compared with the CPU renderer offscreen.

**Not verified, needs a person at a running session:** pointer and keyboard input on the real window, the
feel of dragging and resizing, cursor shapes, clipboard paste, key repeat, real fractional-scale outputs,
window resizing and occlusion, and the visual result in the window itself. Real vertical video and real
multi-destination streaming have not been run with this UI.

**Preview cost.** The GLES renderer uploads the engine's packed BGRA directly and swaps red and blue
in the fragment shader. Padded rows and YUV still use `frame_to_rgba`. In GNOME SDK 51 on a Radeon
RX 9060 XT, uploading and drawing two synthetic previews (1920×1080 and 1080×1920) into a 1280×800
EGL pbuffer took 0.83 ms per pair, down from 4.12 ms (median of three 120-pair runs, wall time with
`glFinish` at the run boundaries). This excludes composition, window chrome and presentation.
