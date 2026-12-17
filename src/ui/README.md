# Studio UI

Contract revision used: `obsunix-contract/8`. Owned paths: `src/ui/`, `tests/ui/`.

## What is here

| Layer | Files | Depends on |
| --- | --- | --- |
| Presentation model | `model.{hpp,cpp}` | core state types only. `build_view(Snapshot, LocalUi)` is a pure function. |
| Controller | `controller.{hpp,cpp}` | core commands and `StateObserver`. The only place the UI talks to the core. |
| Layer geometry | `layers.{hpp,cpp}` | `LayerRect` only. Hit testing, moving and resizing layers. |
| Layout | `frame.{hpp,cpp}`, `dock.hpp`, `draw.hpp`, `theme.hpp`, `text.{hpp,cpp}` | nothing. Produces a `DrawList` plus hit regions. |
| Rendering | `font`, `raster` (CPU), `gl_renderer` (GLES2) | FreeType + fontconfig; EGL for GLES. |
| Window | `studio_window.cpp`, `studio.hpp` | Wayland, EGL, xkbcommon, wayland-cursor. |
| Demo | `demo/` → `obsunix-studio-demo` | fixtures (fake core). |

`obsunix_ui_dep` is what the application links. Without the window libraries it still builds and
`run_studio()` returns an error saying the window is unavailable; the model, controller, layout and CPU
renderer are always built.

## The window

* **Appearance** follows the desktop light or dark preference and accent through the XDG
  Settings portal. Changes apply on the next one-second tick. Missing preferences fall back
  independently to dark mode and OBSUnix orange. Without GIO the studio uses both defaults.
  For reproducible screenshots, the demo’s `--dump` defaults to dark. Use `--theme light`
  or `--theme desktop` to preview the other palettes.
* **Toolbar** shows the active scene, layout presets and the canvas being edited. The preset
  highlight follows both canvases. Undo and Redo (Ctrl+Z, Ctrl+Shift+Z or Ctrl+Y) step through
  scene, layer and overlay edits. A whole drag is one step. The sliders icon opens video settings.
* **Panels** opens from the grid icon between fullscreen and video settings. Switch any panel
  off or on, or use *Reset layout* to restore all five and their default sizes. Drag the vertical
  dividers to trade width between adjacent panels and the upper edge to change the dock height.
  At minimum width, hide a panel to free space for the others. Layout changes last for this session.
* **Previews** show horizontal (16:9) and vertical (9:16) at the same height. Drag a layer to
  move it or drag a corner to resize it. Labelled boxes stand in for missing pictures.
  The fullscreen icon or F11 shows the selected canvas without handles or studio controls.
  Click the picture or press Esc to return. Outputs keep running while in fullscreen.
* **Scenes** lets you switch, create, duplicate, rename and remove scenes. Removal asks first
  and the last scene stays.
* **Sources** lists layers in stacking order. Choose a source under its name, use the eye to
  change visibility, or drag the screen or camera name onto the other row to reorder them.
  The arrows provide the same action. Overlays stay above these two sources. *Fill canvas* applies to the selected layer
  or overlay on the canvas being edited. Scene edits stay available during a broadcast or recording.
* **Audio mixer** groups the microphone and desktop audio with their device, level, mute and gain.
  **Mic filter** (**FX** in a narrow panel) toggles DeepFilterNet. Its tooltip describes the effect and reports when the engine falls back to unfiltered audio after a failure.
* **Destinations** shows the canvas, switch and connection state of each destination. Hover over
  the switch or focus it to see the public server address. Platform icons use the server host.
  Other endpoints use the generic broadcast symbol. The editor offers YouTube, Twitch,
  Facebook or a custom server. The Twitch preset uses its global RTMP ingest without TLS.
  Switch off a busy destination before editing or removing it.
* **Controls** starts and stops broadcasting and recording independently and holds the recording
  folder and recovery actions. Recording details and errors appear under the previews.
* **Status bar** shows session state, hints for compact controls, video format and available usage
  figures. Resolution, frame rate and bitrate are locked while an output runs.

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
  The result goes to **Save to**. The preview caption shows the recovered path or an error.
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
  source has no picture. A signed-in *YouTube account* destination adds title, description and
  visibility to the same confirmation, even without warnings. Enabling or retrying that destination
  during a broadcast also opens the review. Other destinations keep their existing flow.
* **Signals.** `SIGINT`, `SIGTERM` and `SIGHUP` stop the outputs without asking and close once the recording is
  finalized. The same signal a second time ends the process at once.
* **Overlays.** The *Overlays* section in Sources lists those of the active scene, top first; the switch acts on the
  canvas being edited. A chosen overlay is moved and resized on the preview like a layer, and is picked
  before the layers under it. A new one is placed clear of the others and selected.
* **System audio.** Off until captured; then it has the same volume, meter and mute as the microphone.
* **Chat and accounts** appear only when the host passes `StudioHooks::accounts`: a *Chat* tab in the
  Destinations panel and a dialog that signs in (device code) and then changes the title.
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
  (940×660, so it fits half of a 1920-wide output) and is announced to the compositor. The dock requires that minimum width.
* **Fonts.** The window and demo use the fontconfig `sans-serif` family by default.

## Keyboard

| Keys | Where | Effect |
| --- | --- | --- |
| `F11` | studio or fullscreen preview | enter or leave fullscreen |
| `←` / `→` | focused vertical divider | change adjacent panel widths |
| `↑` / `↓` | focused dock edge | change dock height |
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
from the draw list, layout invariants and CPU rendering. Tests cover all 32 combinations of visible
panels, resizing and reset, drag cancellation, source ordering, tooltips and fullscreen canvas selection. The go-live check and the stop requests are covered at
the controller; the signal handlers themselves have not been exercised in a running window. Demo scenarios render to PNG and were inspected at
1280×800 and 940×660; the GLES renderer is compared with the CPU renderer offscreen.

**Not verified, needs a person at a running session:** pointer and keyboard input on the real window, the
feel of dragging and resizing, cursor shapes, clipboard paste, key repeat, real fractional-scale outputs,
fullscreen transitions, window resizing and occlusion, and the visual result in the window itself. Real vertical video and real
multi-destination streaming have not been run with this UI.

**Preview cost.** The GLES renderer uploads the engine's packed BGRA directly and swaps red and blue
in the fragment shader. Padded rows and YUV still use `frame_to_rgba`. In GNOME SDK 51 on a Radeon
RX 9060 XT, uploading and drawing two synthetic previews (1920×1080 and 1080×1920) into a 1280×800
EGL pbuffer took 0.83 ms per pair, down from 4.12 ms (median of three 120-pair runs, wall time with
`glFinish` at the run boundaries). This excludes composition, window chrome and presentation.
