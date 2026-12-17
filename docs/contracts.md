# Component boundaries and shared contracts

P0 owns the initial definitions and records the agreed revision. These are behavioral contracts for independent implementation. P0 selects the exact headers, names, and build targets after inspecting the implementation checkout. The adopted headers, names, and targets are in [foundation.md](foundation.md).

## Dependency direction

| Component | Owns | Uses |
| --- | --- | --- |
| Core | Scene state, source and output coordination, commands, event delivery | Adapter interfaces and common value types |
| Portal and screen capture | D-Bus portal request and session lifecycle, authorized PipeWire remote, source availability | Capture interfaces and frame values |
| Camera and mic | Device discovery and selection, media delivery, input status and gain/mute integration | Capture and audio interfaces |
| Media engine | Video composition, audio/video timing, preview frames, encoding, packet distribution | Source frames and scene settings |
| Recording | File selection result, file muxing lifecycle, final path and write errors | Encoded packet stream and output interface |
| Streaming | RTMP(S) session, destination validation, redaction, network errors | Encoded packet stream and output interface |
| Wayland/EGL studio | Window and input, preview presentation, controls, status | Core commands, snapshots, and preview subscription |
| Packaging | Runtime selection, desktop metadata, packaged dependency checks | Application entry point and runtime dependency list |

Core commands and state carry application values. D-Bus proxies, PipeWire handles, GStreamer objects, and Wayland/EGL handles stay inside the implementation modules that own them. The app bootstrap wires concrete adapters to the core.

## Commands and events

- Commands include listing and selecting sources, opening or replacing a screen share, removing a source, changing layout, setting mic gain or mute, and starting or stopping each output.
- The core exposes a consistent initial snapshot and subsequent state updates. A client that subscribes during an operation can determine what is pending and what is active.
- Updates identify the affected source or output, the session that produced the event, and a user-facing reason when available. Ignore late events from replaced sessions.
- Permission prompts, device opens, connections, and file finalization can finish asynchronously. The UI renders the result from core state. On canceled replacement, keep the previous source when it is still valid.
- Suggested source states are disabled, selecting or opening, active, unavailable, and failed. Suggested recording states are idle, starting, recording, finalizing, saved, and failed. Suggested stream states are idle, connecting, live, stopping, and failed. P0 can refine the state representation while preserving these observable distinctions.
- Since `obsunix-contract/2`: scenes (`SceneId`) place the screen and camera independently on a horizontal and a vertical canvas (`CanvasId`); each streaming destination (`DestinationId`) has its own canvas, session and state, including reconnecting. See `include/obsunix/scene.hpp`, `state.hpp`, and `commands.hpp`.
- Since `obsunix-contract/3`: `VideoSettings` (resolution, frame rate, bitrate) is core state, changed only while no output is busy, and applies to both canvases; a host with a secret store reads keys with `Core::stream_key` and returns them with `RestoreStreamKey`.
- Since `obsunix-contract/4`: system audio is a fourth source slot (`SourceSlot::SystemAudio`, with its own volume and mute); `AudioSink::on_audio_block` names the slot; `CoreAdapters::system_audio` is optional. Scenes hold text and image overlays (`AddOverlay`, `UpdateOverlay`, `SetOverlayBox`, `RemoveOverlay`), drawn above the sources on each canvas. Outputs still need a visible video source. Platform accounts and chat are a separate interface (`accounts.hpp`) that the core does not know about.
- Since `obsunix-contract/5`: `Accounts` sets up YouTube broadcasts (`prepare_live`, `ingest`, `set_visibility`; `AccountState::live`). The stream key is returned by `ingest()` and is never part of a snapshot.
- Since `obsunix-contract/6`: `UndoSceneEdit` and `RedoSceneEdit` restore scene lists and their active scene, leaving audio and output settings alone. `SceneState` exposes `can_undo` and `can_redo`. Use a distinct nonzero `gesture` per drag in `SetLayer` and `SetOverlayBox` to group its updates. The last 100 edits are kept in memory only.
- Since `obsunix-contract/7`, `SetMicNoiseSuppression` changes `scene.mic.noise_suppression` across scenes. P7 persists the preference (off in older settings), P6 exposes it in the mixer and P3 filters only the microphone before gain and the shared mix. Verify mute, source replacement and unaffected system audio with the filter enabled.
- Since `obsunix-contract/8`, the studio passes the confirmed `YouTubeBroadcast` (title, description and visibility) to `Accounts::prepare_live`. Pass `std::nullopt` for ingest only. The account exposes `next_broadcast` separately from the title of an existing event. Canceling the review leaves the defaults and the network untouched.

## Media exchange

| Contract | Required behavior |
| --- | --- |
| Source identity | A selection identifies the device or portal stream and the current capture session. A PipeWire object ID, object serial, and portal file descriptor have distinct roles. |
| Video frame | Publish dimensions, pixel format, presentation timestamp, and a reference to the frame storage with a defined lifetime. Begin with a memory-backed fixture, including plane offsets and strides where relevant. Texture or DMA-BUF adapters must preserve the same composition behavior. A DMA-BUF storage describes its buffer with `FrameStorage::dmabuf()`, answers `size()` without mapping, and maps only when `bytes()` is asked for. |
| Audio block | Publish sample rate, channel layout, frame count, timestamp, and lifetime. Apply the current mic gain and mute. Represent disconnected or muted input as silence in outputs that continue. |
| Clock | Convert source timestamps to a shared monotonic media timeline. Preview redraw timing follows the shell. Encoding stays driven by the media clock when the window is occluded or minimized. |
| Preview | Publish the composed scene before output-specific encoding. An overloaded UI retains the newest available frame. It may skip older frames without affecting outputs. |
| Encoded packets | Preserve codec configuration, timestamps, track identity, and keyframe information. A new output receives the required headers and begins on a decodable video boundary. Each output rebases timestamps consistently while preserving audio/video alignment. |
| Output isolation | Recording and streaming run with independent lifecycle and bounded buffering. A stalled network sink cannot block recording indefinitely. Closing one output leaves the other's subscription active. |
| Shutdown | Stop new intake for the affected output, release or drain its queue according to its stop behavior, then finish or report failure. Emit recording saved only after the file has finalized successfully. |

## Privacy and error behavior

- Screen and camera permission flows go through the selected desktop integration. Source access is released on stop or app shutdown.
- Destination secrets stay out of UI error text, diagnostic logs, and fixtures. Mask the key in the UI. Persistent storage is a later product decision.
- Errors distinguish cancellation, permission denial, lost input, and failed output where the backend supplies that information. Preserve enough context to suggest the next user action.
- The media layer treats loss of one source and failure of one output as local events. Follow the [product behavior](product-spec.md) for which remaining sources are visible or audible.

## Shared build and change ownership

The integration owner owns public headers, root Meson registration, app composition, and end-to-end fixtures. Feature agents own build fragments and focused fixtures within their assigned paths. P0 should register stable component targets with substitute adapters so feature agents can build before all concrete modules land.

For any shared change, describe the behavior that must change, packets affected, migration impact, and an acceptance case. Publish the updated contract and baseline before merging a dependent implementation. If a packet can proceed with the current contract and a fixture, prefer that path while review is pending.
