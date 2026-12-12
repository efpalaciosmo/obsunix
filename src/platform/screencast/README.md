# P1 — Screen and window capture

Implements `CaptureAdapter` for `SourceSlot::Screen` with the XDG ScreenCast portal and PipeWire. Contract revision used: `obsunix-contract/1`.

## Use (P7)

Link `obsunix_screencast_dep` and construct the adapter where the app wires adapters to the core:

```cpp
#include "obsunix/screencast/screencast.hpp"

SteadyClock clock;
auto screen = obsunix::screencast::make_desktop_screencast_adapter(&video_sink, clock);
// pass *screen as CoreAdapters::screen
```

With the optional shared atomic frame rate, the receiver negotiates up to 60 fps once and follows the live 30/60 setting before copying pixels. The PipeWire loop keeps only the latest pending buffer and delivers it on a timer even if the desktop stops changing. The source may deliver less than requested. Without this argument the receiver offers up to 30 fps.

`packaging/flatpak/dev.sh build-flatpak/tests/screencast/obsunix-screencast-loopback --rates` checks 30 → 60 → 30 fps on one PipeWire connection with a synthetic 60 Hz DMA-BUF producer. It needs a running PipeWire session manager and GPU.

`video_sink` receives `on_video_frame(SourceSlot::Screen, session, frame)` for opened sessions only. The adapter owns two threads (a GLib loop for D-Bus, a PipeWire loop per open stream) and a small release thread. `backend_support()` reports whether this build has the portal client and the PipeWire receiver. A build without either still returns a working adapter whose `open` fails with `Unavailable` and a message naming the missing part.

## Layout

| File | Role |
| --- | --- |
| `include/obsunix/screencast/screencast.hpp` | Entry point and `backend_support()`. |
| `include/obsunix/screencast/screencast_adapter.hpp`, `screencast_adapter.cpp` | `CaptureAdapter` over a `PortalClient` and a `StreamReceiverFactory`; all session logic. |
| `include/obsunix/screencast/portal.hpp` | `PortalClient`/`PortalListener`: the portal flow as one async request with one outcome. |
| `include/obsunix/screencast/stream_receiver.hpp` | `StreamReceiver`/`StreamListener`: one PipeWire node, negotiated format, frames. |
| `gdbus_portal.cpp` | Portal client over GIO (needs `gio-2.0`). |
| `pipewire_receiver.cpp`, `screen_frame_pool.hpp` | PipeWire receiver and reusable backing memory for frame copies. |

## Behavior

| Situation | Reported to the core |
| --- | --- |
| Picker confirmed, stream negotiated | `opened` with `share_kind` Display or Window and `stream.pipewire_node_id`. Not reported earlier: `opened` waits for the negotiated format, so frames follow. |
| Picker dismissed (portal response 1) | `cancelled` |
| Portal refuses the share (response 2 at `Start`) or `AccessDenied` | `failed(PermissionDenied)` |
| Portal or PipeWire not running, request cannot be served | `failed(Unavailable)` |
| User stops sharing, window closes, compositor restarts (`Session.Closed`, node removed, remote closed) | `lost(InputLost)`, once |
| Stream breaks before `opened` | `failed`, never `lost` |
| `close(session)` | Dismisses a pending picker, closes the portal session, disconnects PipeWire, closes the descriptor. Synchronous and idempotent; nothing is reported or delivered afterward, even from a callback already in flight. |
| Session ends on its own (cancel, failure, loss) | Resources are released right away without waiting for `close`, because the core does not call `close` after those events. |
| Replacement | A second `open` runs next to the current session. Each has its own portal session and receiver. Cancelling or failing the second leaves the first untouched. |

## Decisions and limits

- The portal picker always chooses the source. `list_sources` returns nothing and `OpenRequest::device_id` is ignored for the screen slot. Restore tokens are not used.
- `stream.pipewire_object_serial` stays unset: the portal does not report it, and the node id has a different role.
- Frames are requested as BGRx, BGRA, RGBx, or RGBA. While the sink can read them on the GPU (the `direct` argument), linear DMA-BUF frames are not copied: the frame holds its own descriptor of the compositor's buffer, which goes back to PipeWire when the last copy of the frame is gone, and is mapped only if the CPU asks for its bytes. Eight buffers are requested and at least three are always left to the compositor; beyond that, frames are copied. Otherwise linear DMA-BUFs are mapped and copied into CPU memory, and plain memory (`SPA_DATA_MemPtr`/`MemFd`) follows the same copy path. Copying a 4K buffer that sits in a discrete GPU's memory is very slow (763 ms a frame in `loopback.cpp`, against 1 ms in place). The receiver keeps at most one spare allocation for the current frame size. A copy can outlive the PipeWire buffer and is reusable only after every consumer releases it. For BGRx and RGBx the fourth byte is padding (`StreamFormat::padding_alpha`), which composition ignores. Cropping and cursor metadata are not applied; the cursor is embedded when the portal supports it.
- `pts` is the buffer header timestamp (CLOCK_MONOTONIC, the same timeline as `SteadyClock`); a buffer without one is stamped with `clock.now()` on arrival. Conversion onto the shared media timeline remains P3's.
- When several frames are queued, only the newest is delivered.
- The studio window exports itself with xdg-foreign and the adapter reads that identifier at every
  open, so the picker opens over the studio. It is empty on a compositor without xdg-foreign.

## Tests

```sh
meson test -C build --suite screencast --print-errorlogs
build/tests/screencast/obsunix-screencast-tests --list
```

- `test_adapter.cpp`: the adapter against fake portal and PipeWire backends and, in one case, the real `Core` — success, denial, cancellation, share lost, stream lost, failure before open, `close` at each phase, late callbacks after `close`, descriptor closure, replacement, destruction with open sessions, other slots.
- `test_frame_pool.cpp`: frame copies stay intact while referenced, including through a resize and receiver destruction. A buffer released on another thread can be reused.
- `test_gdbus_portal.cpp`: the real GDBus client against `mock_portal.hpp`, a scriptable portal service on a private peer-to-peer connection (no bus daemon or desktop needed) — request order and options, source types and cursor mode limited to what the portal advertises, returned file descriptor, user cancel, refusal, close during the picker, `Session.Closed`, missing service, concurrent flows, destruction with a pending picker.
- `loopback.cpp` (`obsunix-screencast-loopback`): manual check of the zero-copy path against a stand-in compositor on the running PipeWire, with real GPU buffers; `--copy` runs the copy path. Not a registered test.
- `probe.cpp` (`obsunix-screencast-probe`): manual host check. It shows the real picker, then counts frames. It is not a registered test.
