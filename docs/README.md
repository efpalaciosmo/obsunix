# OBSUnix implementation handbook

This handbook is for the person coordinating parallel feature agents and for agents taking a work packet. OBSUnix is a C++23 desktop studio with a custom Wayland/EGL shell, niri as the first test environment, and Flatpak as the first distribution target. GStreamer is the first media backend to validate. The core exposes the same operations to the native UI and a headless test harness.

| Document | Use it for |
| --- | --- |
| [Product specification](product-spec.md) | User workflows, feature behavior, and MVP acceptance criteria. |
| [Native architecture research](../NATIVE-ARCHITECTURE.md) | Luciole and OBS Studio source references, Linux media options, and current-machine evidence. |
| [Agent instructions](AGENTS.md) | How to start a packet, make changes, and hand it back. |
| [Architecture and contracts](contracts.md) | Component boundaries and behavior other packets can rely on. |
| [P0 foundation](foundation.md) | Adopted directory layout, build targets, commands, core interface summary, and fixture entry points. |
| [Parallel work packets](work-packets.md) | Assignable feature briefs, ownership, dependencies, and handoff criteria. |
| [Integration and verification](integration.md) | Merge order, cross-feature checks, and what counts as a verified milestone. |
| [Parallel CLI guide](parallel-cli.md) | Run Codex, OpenCode, and Claude Code in separate worktrees. |

## Start here

1. Assign one integration owner and start **P0 — Foundation and contracts**. Give each other agent one named packet.
2. In parallel, agents can review their packet, identify dependencies, and design test fixtures. Share the P0 baseline before feature branches implement against shared types or build targets.
3. Start **P1–P6** from that baseline. Each packet uses the shared contracts and its own fixtures to develop independently.
4. The integration owner runs **P7 — First vertical slice** when the capture, audio, preview, and recording paths are ready. Streaming and camera have their own integration checkpoints and join the full MVP after they pass.
5. Start **P8 — Flatpak** once the entry point and dependency names are agreed. Verify inside the sandbox once the first vertical slice runs.

P0 is implemented. [foundation.md](foundation.md) records the adopted paths, build targets, commands, and fixture entry points. Paths for packets P1–P6 and P8 remain proposals until those packets land.
