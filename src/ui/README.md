# P6 — Native studio shell

Contract revision used: `obsunix-contract/1`. Owned paths: `src/ui/`, `tests/ui/`. No shared header, root
build file, or app bootstrap was changed.

## What is here

| Layer | Files | Depends on |
| --- | --- | --- |
| Presentation model | `model.{hpp,cpp}` | core state types only. `build_view(Snapshot, LocalUi)` is a pure function. |
| Controller | `controller.{hpp,cpp}` | core commands and `StateObserver`. The only place the UI talks to the core. |
| Layout | `frame.{hpp,cpp}`, `draw.hpp`, `theme.hpp`, `text.{hpp,cpp}` | nothing. Produces a `DrawList` plus hit regions. |
| Rendering | `font`, `raster` (CPU), `gl_renderer` (GLES2) | FreeType + fontconfig; EGL for GLES. |
| Window | `studio_window.cpp`, `studio.hpp` | Wayland, EGL, xkbcommon, wayland-cursor. |
| Demo | `demo/` → `obsunix-studio-demo` | fixtures (fake core). |

`obsunix_ui_dep` is what P7 links. Without the window libraries it still builds and `run_studio()` returns an
error saying the window is unavailable; the model, controller, layout and CPU renderer are always built.

## Integrating (P7)

```cpp
PreviewMailbox preview;                        // the media engine publishes into it
obsunix::ui::StudioConfig config;              // title, app id, font, hooks, mic level callback
auto exit = obsunix::ui::run_studio(core, clock, preview, config);
core.shutdown();                               // outputs are idle by the time run_studio returns
```

`run_studio()` subscribes to the core, installs the core's wake handler, and pumps the core on the calling
thread; do not pump it elsewhere. It returns when the window closes and `Snapshot::outputs_idle()` holds.

Hooks and feeds the host supplies (all optional):

* **Browse…** uses the desktop FileChooser portal to choose a recording directory when GIO is available.
  The window supplies the controller with a chooser hook and forwards the returned document path on the
  studio thread. Canceling retains the existing location.
* `StudioConfig::hooks.open_folder` — reveal a saved recording's folder. Unset hides the button. A sandboxed
  build should implement this with the OpenURI/OpenDirectory portal (P8/P7); the demo uses `xdg-open`.
* `StudioConfig::mic_level` — microphone input level 0..1, polled while the mic is active and not muted. The
  contract has no level path yet; P2/P3 should expose one (an atomic float is enough).
* Preview: `PreviewMailbox` as defined in `include/obsunix/preview.hpp`; BGRA, RGBA, NV12 and I420 frames
  are displayed. The window shows the number of frames the mailbox replaced before display.

## Behavior notes

* **Pending vs confirmed.** The UI never changes what it shows ahead of the core. A submitted command marks its
  control pending; the confirmed value stays visible until the update arrives. The core emits nothing for a
  command that changes nothing, so there is no acknowledgement to wait for; the controller ends the pending
  period with `settle()` after each `Core::pump()` (the window does this itself).
* **Independent outputs.** The recording and stream buttons issue only their own `Start*`/`Stop*`. Starting
  sends the typed save location or destination first (same pump, FIFO order), then the start command.
* **Stream key.** The typed key lives only in the controller, reaches the core in `SetDestination`, and is
  drawn only as bullets (or the core's fixed mask). It is not in the view model, the draw list or any log.
* **Closing with an output active** opens a modal: *Keep studio open* or *Stop and close*. The latter issues
  only the stops that apply and the window closes once `outputs_idle()`.
* **Unavailable window.** The loop never blocks on drawing (swap interval 0, `wl_surface.frame` pacing), so an
  occluded window keeps pumping the core and simply stops painting.
* **Scaling.** Layout is in logical pixels; the renderers apply the scale (fractional via
  `wp_fractional_scale_v1` + `wp_viewporter`, else the integer buffer scale). Minimum window is `kMinWindow`
  (1080×660) and is announced to the compositor.
* **Fonts.** `JetBrainsMono Nerd Font` through fontconfig; any fallback fontconfig picks otherwise.

Keyboard: `Tab`/`Shift+Tab` move focus; `Enter`/`Space` press; `←`/`→` switch layout or adjust the gain
(`Home`/`End` for the ends); `Esc` closes a menu, dialog or notice; `Ctrl+V` pastes into a text field;
`Ctrl+Q`/`Ctrl+W` request close.

## Building

```sh
meson setup build && meson compile -C build && meson test -C build --suite ui
meson test -C build --suite ui-gl            # GLES vs CPU renderer; needs an EGL driver
build/src/ui/obsunix-studio-demo --list
build/src/ui/obsunix-studio-demo --dump /tmp/shots [--scale 1.5] [--only live]   # PNG per state
build/src/ui/obsunix-studio-demo --window                                          # interactive, fake core
```

Window build needs, in addition to the core's toolchain: `wayland-client`, `wayland-egl`, `wayland-cursor`,
`egl`, `xkbcommon`, `wayland-scanner`, `wayland-protocols` (≥ 1.31 for fractional-scale), `freetype2`,
`fontconfig`. libGLESv2 is **not** linked; GL entry points come from `eglGetProcAddress`. On the Fedora atomic
host the Wayland/EGL/xkbcommon development files are not installed, so install them in the development
Distrobox (this packet was built against the Flatpak GNOME SDK headers instead; Fedora package names not
checked). Runtime dependencies for P8:
libwayland-client/egl/cursor, libEGL, libxkbcommon, libfreetype, libfontconfig, a cursor theme.

## Verification

Done here: view model, controller, layout invariants (bounds, overlap, scale independence, modality), text and
conversion helpers, and CPU rendering — 59 cases (`--suite ui`). All 16 demo scenarios render to PNG. The GLES
renderer was compared with the CPU renderer offscreen on a real GPU at scales 1, 1.25 and 2. The window maps on
niri with the right title, app id and size, and runs without errors for several seconds.

**Not verified, needs a person at a running session:** pointer and keyboard input on the real window (nothing
could inject input), key repeat, cursor shapes, clipboard paste, behavior at real fractional-scale outputs,
resizing, minimizing/occlusion, and the visual result in the window itself (only offscreen pictures were
inspected). Sanitizer builds were not possible (no libasan on the host); `_GLIBCXX_ASSERTIONS` was on.
