# Parallel work packets

Each packet owns a feature boundary and a focused test surface. The paths below are proposed for the first implementation. P0 resolves the layout and posts the adopted paths before feature agents start changing files. A single agent can take several packets sequentially.

| Packet | Suggested owner | Proposed write scope | Starts after |
| --- | --- | --- | --- |
| P0 Foundation and contracts | Integration owner | Root build, `include/obsunix/`, `src/core/`, `src/app/`, shared fixtures | Implementation authorized |
| P1 Screen and window capture | Linux capture agent | `src/platform/screencast/`, `tests/screencast/` | P0 capture contract |
| P2 Camera and microphone | Device agent | `src/platform/devices/`, `tests/devices/` | P0 capture and audio contracts |
| P3 Composition, timing, and encoding | Media agent | `src/media/`, `tests/media/` | P0 media contracts |
| P4 Local recording | Recording agent | `src/outputs/recording/`, `tests/recording/` | P0 output and packet contracts |
| P5 RTMP(S) streaming | Networking agent | `src/outputs/streaming/`, `tests/streaming/` | P0 output and packet contracts |
| P6 Native studio shell | UI agent | `src/ui/`, `tests/ui/` | P0 commands, state, and preview contracts |
| P7 Application integration | Integration owner | `src/app/`, `tests/integration/`, root build registration | Applicable packet handoffs |
| P8 Flatpak | Packaging agent | `packaging/flatpak/`, `tests/packaging/` | P0 app entry point and dependency names |

## P0 — Foundation and contracts

Establish a C++23 build with the reusable core, an application entry point, and a headless test target. Define source and output state, commands, media values, ownership rules, and the interfaces in [contracts.md](contracts.md). Publish the revision, directory map, target names, fixture entry points, and actual build instructions for the rest of the agents.

**Handoff.** A minimal headless consumer can subscribe to state, issue a command, and receive a deterministic transition through substitutes. A feature agent can build an owned component without starting the studio.

## P1 — Screen and window capture

Implement source capability discovery and the XDG ScreenCast flow. Handle the portal request and session lifecycle, selected node, authorized PipeWire connection, capture cancellation, and cleanup. Deliver frames with the negotiated format and timestamps. Establish the memory-backed path before pursuing DMA-BUF. Keep the current source on canceled replacement when possible.

**Handoff.** A fixture exercises portal success, denial, cancellation, and lost share. On niri, verify a monitor and an individual window when the host session is accessible. Report the portal backend, available source types, and the actual buffer format.

## P2 — Camera and microphone

Discover and select one camera and one microphone. Evaluate the Camera portal path for the Flatpak build and agree on the microphone access method with P8. Support device replacement, source-loss events, and safe teardown. Present mic input levels and honor the shared mute and gain contract in coordination with P3.

**Handoff.** Demonstrate camera and microphone with source fixtures. Verify that replacement and loss update the correct source. Supply a known audio sample for checking gain and mute in the composed output. Record which real-device checks ran.

## P3 — Composition, timing, and encoding

Build the media graph behind the core interface. Compose the screen-only, camera-only, and picture-in-picture layouts. Deliver the visible preview and timestamped H.264/AAC packets from the same scene and audio state. Make software encoding work before evaluating hardware. Define the attachment and keyframe behavior with P4 and P5. Retain media timing during preview slowdown.

**Handoff.** Using generated image and audio inputs, show expected layouts, a mute transition, and a decodable stream. Show that an output attached after preview starts receives headers and a keyframe. Document the selected plugins and frame format assumptions.

## P4 — Local recording

Accept an authorized save location and write a distinct file. Handle open, write, finalization, and saved-file reporting. Use Matroska as the proposed first validation container and report any constraint that changes that choice. Ensure the recording writer has independent buffering and keeps partial-file reporting distinct from successful completion.

**Handoff.** Produce a file from encoded fixtures and verify video, audio, and timestamps with a media probe or player. Demonstrate repeated recording, an unwritable path, and graceful finalization. Identify any recovery behavior still to measure under interruption.

## P5 — RTMP(S) streaming

Validate one endpoint and key, then publish the encoded feed through the selected backend. Set connection states according to actual backend signals. Sanitize errors and diagnostics. Bound network buffering and map a stall or dropped connection to a local streaming failure. Provide manual retry and an independent stop.

**Handoff.** Show that a test endpoint receives a decodable stream and that failures reach the connecting session. Exercise invalid input, rejection, disconnect, and stop while connecting. Use a controlled endpoint and synthetic media. Include the test configuration without credentials.

## P6 — Native studio shell

Build the custom Wayland/EGL window and input handling. Consume preview frames and render Sources, layout, mic meter and controls, destination, recording and streaming controls, and session status. Use the shared state interface and fake core data during development. Verify keyboard navigation, focus, scaling, and the difference between pending and confirmed actions.

**Handoff.** Demonstrate the main window against a fake core in idle, previewing, live, recording, and failure states. Show that stopping either output issues only its corresponding command. Identify any visual or session checks requiring a running compositor.

## P7 — Application integration

Wire concrete adapters to the shared core. Run the first vertical slice with P1, the microphone part of P2, and P3/P4/P6. Use P5 to add streaming and exercise recording/streaming independence. Add the camera and verify the complete scene behavior. Coordinate changes to shared contracts or root build files.

**Handoff.** Publish the tested baseline and acceptance results per milestone using [integration.md](integration.md). Include reproduction conditions for anything that failed or remains unverified.

## P8 — Flatpak

Select a supported runtime branch and package the app with its runtime dependencies. Coordinate portal access and parent window identity with P1/P2/P6. Verify authorized file selection, camera access, mic access, encoder availability, and network permission inside the package. Keep distribution configuration separate from desktop shell and media code.

**Handoff.** Install and run the package on niri. Report the runtime branch, plugin inventory, permission choices, portal behavior, and the result of at least one packaged recording. Check publishing after P5 integration.

## Assignment template

```text
Implement OBSUnix packet <ID and title> using docs/AGENTS.md.
Baseline revision:
Owned paths:
Shared contract revision:
Dependencies or substitutes:
Required acceptance demonstration:
Checks requiring the desktop, hardware, or a test endpoint:
Return the packet handoff with test evidence and remaining integration work.
```
