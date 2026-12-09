# Integration and verification

The integration owner coordinates revisions and runs product flows. Feature agents can verify owned behavior independently with fixtures. All production changes should converge on the same app entry point and core contracts.

## Parallel development and merge sequence

1. **Publish P0.** Announce the baseline revision, adopted paths, public interfaces, build targets, and fixtures. Work on P1–P6 starts from that shared revision. P8 can prepare the packaging plan as soon as dependency names and the entry point are known.
2. **Integrate the first recording path.** Use P1, microphone support from P2, P3, P4, and P6. Exercise a screen or window plus mic from the studio. Integrate only the portions needed for the first vertical slice where packets can land independently.
3. **Add live output.** Integrate P5 and exercise network failure, independent stopping, and recording finalization while streaming. Use a test destination.
4. **Complete the scene.** Integrate the camera portion of P2 and verify picture-in-picture, camera-only mode, and device loss. Camera work can land early if its interfaces are stable.
5. **Verify the package.** Build and install P8. Repeat the first recording path inside Flatpak, then verify the integrated media features that depend on permissions or packaged plugins.

Agents working on packages or backends can develop in parallel. This sequence defines when to claim each combined behavior verified. Prefer integrating contract changes before consumers. If a packet changes a public type, rerun acceptance for all named consumers.

The present workspace has documentation only. If worktrees are available in the implementation repository, use one per packet from the shared revision. Otherwise, agree on file ownership and a baseline before concurrent edits.

## Milestones

| Milestone | Advance when |
| --- | --- |
| First recording | On niri, select a monitor or window and a microphone. See the composed preview and level. Record a clip and play it with picture and mic audio. |
| Packaged recording | Repeat the flow inside the Flatpak sandbox using its actual runtime and plugins. Verify that the saved file is available at the location chosen through the file portal. |
| One live destination | A controlled RTMP(S) test endpoint receives video and audio. The UI accurately reports connection, publishing, rejection, interruption, and stop. |
| Concurrent outputs | Interrupt streaming while recording remains playable through the interruption. Cause a recording failure while the test endpoint continues receiving media. |
| Complete MVP | Verify the [product feature acceptance criteria](../README.md), including camera layouts, grants and cancellation, mute, source loss, and independent controls. |

## Verification matrix

| Area | Headless or automated checks | Host evidence |
| --- | --- | --- |
| Core coordination | Command and event transitions, stale callbacks, repeated start/stop, independent outputs | App closes only after the selected shutdown action completes |
| Portal and camera | Cancel, deny, replace, session closure, negotiated frame input | niri portal picker, monitor and window, camera allowed and denied |
| Microphone | Gain, mute, silence on input loss, timestamp continuity | Selected real device audible in recording, mute visible and effective during an output |
| Preview and compositor | Layout and source-visibility fixtures, dropped preview frames, timestamped packets | Window resize and scale, keyboard control, preview matches file, output continues while preview is hidden |
| Recording | Decodable fixture file, unwritable path, finalization and output error | Selected file location and playback, interruption behavior where tested |
| Streaming | Controlled endpoint, credential redaction, bad key, stalled connection, stop during connect | RTMP(S) receive test and failure states using the intended backend |
| Packaging | Dependency and manifest review | Installed niri Flatpak with available encoders, capture and file permissions, actual recording and publishing |

Use generated or consented media. Keep secrets out of test records. Label each check as passed, failed, or unverified, and retain the relevant OS, compositor, portal backend, runtime, and output mode. A host tool smoke test confirms the installed tools only. Report distinct evidence for the application, the native build, and the packaged build.

## Review checklist

- The product flow has an acceptance result at the correct level.
- Agent-owned paths and shared contract changes are visible in the review.
- Output failure does not force unrelated outputs to stop.
- Scope and terminology match the product spec.
- Deferred GPU and recovery claims are tied to measurements or identified as unverified.
- The documentation records the actual build, test, and package entry points after they become available.
