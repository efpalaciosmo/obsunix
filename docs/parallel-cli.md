# Run Codex, OpenCode, and Claude Code in parallel

Use one Git worktree and branch per packet. Start each CLI from its assigned directory in a separate terminal. One person coordinates the baseline and reviews the branches. [Git worktree docs](https://git-scm.com/docs/git-worktree)

## 1. Establish the shared baseline

Run the commands from your own terminal. The managed workspace currently shows an empty, read-only `.git` mount and does not recognize it as a Git repository. Use the actual writable project checkout. For a new repository with no history, initialize it and commit the existing documentation first. If there is already a remote with history, use a writable clone of that repository.

Assign P0 to one session first. For this example Codex implements P0 and hands back the shared interface, fixture, and build targets. Merge or commit the reviewed P0 changes to your integration branch. Verify the baseline before tagging it from that checkout.

```sh
git status --short
git log -1 --oneline
git tag obsunix-p0
```

## 2. Create three worktrees

From the integration checkout, create the following first wave from the same P0 commit.

```sh
git worktree add -b feature/p1-screencast ../obsunix-p1 obsunix-p0
git worktree add -b feature/p3-media ../obsunix-p3 obsunix-p0
git worktree add -b feature/p6-studio ../obsunix-p6 obsunix-p0
git worktree list
```

| CLI | Packet | Independent development input |
| --- | --- | --- |
| Codex | P1 Screen and window capture | Portal response and memory-backed frame fixtures |
| OpenCode | P3 Composition, timing, and encoding | Synthetic screen, camera, and audio fixtures |
| Claude Code | P6 Native studio shell | Fake core state and preview fixture |

The tool assignments are examples. P2, P4, and P5 can start from the same baseline in extra worktrees or take the next free sessions. P8 can prepare packaging once the app entry point and dependency names are stable.

## 3. Launch the agents

Open three terminals in the integration checkout and run one line in each. Starting in the worktree gives each agent its own files and build directory.

```sh
cd ../obsunix-p1 && codex
cd ../obsunix-p3 && opencode
cd ../obsunix-p6 && claude
```

Paste the following instruction, replacing the packet ID with the assigned one.

```text
Implement OBSUnix packet P1 from docs/work-packets.md. Read AGENTS.md,
docs/AGENTS.md, and docs/contracts.md. The shared baseline is obsunix-p0.
Confirm your worktree and branch before editing. Stay within the packet’s
owned paths and use fixtures for unfinished dependencies. Contact the
integration owner if you need to change a shared contract or root build
file. Run the packet’s acceptance checks and return a handoff with the
commit, evidence, and any host checks still pending.
```

Codex and OpenCode discover the root `AGENTS.md`. Claude Code v2.1.277 or newer can load it directly under its default project-instructions setting when there is no applicable `CLAUDE.md` or `CLAUDE.local.md`. If you use a Claude instruction file, include `@AGENTS.md` in it or explicitly tell Claude to read the file. The prompt is the common fallback for all three tools. [Codex instructions](https://learn.chatgpt.com/docs/agent-configuration/agents-md) · [OpenCode instructions](https://opencode.ai/docs/instructions/) · [Claude Code instructions](https://code.claude.com/docs/en/memory#agents-md)

## 4. Review and integrate

Ask each agent to commit its owned changes locally and hand back its branch, test evidence, and any contract questions. Review from the integration checkout.

```sh
git log --oneline obsunix-p0..feature/p1-screencast
git diff --stat obsunix-p0...feature/p1-screencast
```

Review and merge one branch at a time using the [integration plan](integration.md). Run the combined checks after each dependent set lands. Share any changed contract revision with the other agents before they update their worktrees. Keep portal, real device, and live endpoint checks coordinated so two sessions do not contend for the same capture device or test destination.
