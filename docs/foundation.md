# P0 foundation: layout, targets, and fixtures

Contract revision: **`obsunix-contract/1`** (`include/obsunix/contract.hpp`). Bump it with any behavioral change to a public header and announce the change using the process in [contracts.md](contracts.md#shared-build-and-change-ownership). The baseline commit or tag is chosen by the integration owner after review.

## Build and test

The supported environment is the Flatpak SDK: run these commands through `packaging/flatpak/dev.sh` (for example `packaging/flatpak/dev.sh test`), which builds into `build-flatpak/`. Outside it:

Requires a C++23 compiler (verified with GCC 16.2), Meson ≥ 1.1, and Ninja. On Fedora atomic, install Meson in the development Distrobox (`dnf install meson`) or in a Python venv (`pip install meson`). The core has no other dependencies.

```sh
meson setup build              # once; add -Dwerror=true to treat warnings as errors
meson compile -C build
meson test -C build --print-errorlogs
meson test -C build --suite core        # or: headless, app, <your packet>
```

Run one test case directly (the harness takes a name substring; `--list` lists cases):

```sh
build/tests/core/obsunix-core-tests --list
build/tests/core/obsunix-core-tests recording_lifecycle
build/tests/headless/obsunix-headless-tests
build/src/app/obsunix --version | --self-check
```

## Directory map

| Path | Owner | Contents |
| --- | --- | --- |
| `meson.build` | P0 / P7 | Root build. Registers core, fixtures, optional component fragments, app, and tests. |
| `include/obsunix/` | P0 | The shared contract: `types`, `ids`, `media`, `adapters`, `commands`, `state`, `core`, `preview`, `format`, `contract`. `obsunix.hpp` includes all of them. |
| `src/core/` | P0 | The core library implementation. |
| `src/app/` | P0 → P7 | `obsunix` executable and `bootstrap.{hpp,cpp}`, which wires adapters to the core. Every backend is currently an "unavailable" stub. |
| `tests/fixtures/` | P0 | Shared fakes, headless client, synthetic media, test harness. |
| `tests/core/`, `tests/headless/` | P0 | Core behavior tests and the headless acceptance demonstration. |
| `src/platform/screencast/`, `src/platform/devices/`, `src/media/`, `src/outputs/recording/`, `src/outputs/streaming/`, `src/ui/`, `packaging/flatpak/` | P1–P6, P8 | Not created yet. |

## Meson targets and dependency names

| Target | Kind | Dependency object |
| --- | --- | --- |
| `obsunix-core` | static library | `obsunix_core_dep` (also puts `include/` on the include path) |
| `obsunix-fixtures` | static library | `obsunix_fixtures_dep` (fakes, headless client, synthetic media, `mini_test.hpp`) |
| `obsunix-test-main` | static library | `obsunix_test_main_dep` (supplies `main()` for `OBSUNIX_TEST` cases) |
| `obsunix-app` | static library | `obsunix_app_dep` |
| `obsunix` | executable | — |
| `obsunix-core-tests`, `obsunix-headless-tests` | executables | — |

**Adding a component without editing the root build.** The root `meson.build` runs `subdir()` on each of these paths when it contains a `meson.build`: `src/platform/screencast`, `src/platform/devices`, `src/media`, `src/outputs/recording`, `src/outputs/streaming`, `src/ui`, `tests/screencast`, `tests/devices`, `tests/media`, `tests/recording`, `tests/streaming`, `tests/ui`, `tests/packaging`. Fragments run after the core and fixtures are defined, so they can use the dependency objects above. Register tests with `test(..., suite: '<packet>')` and declare `<component>_dep` for P7 to link into the app. Adding a new top-level path or linking a component into `obsunix` is a root build change for the integration owner.

## Core interface in one page

* **State.** `Snapshot` holds `SceneState` (layout, mic gain and mute), one `SourceState` for each slot (`Screen`, `Camera`, `Microphone`), `RecordingState`, and `StreamState`. States carry their session id, `reason`, and, for outputs, the media time of the last change.
* **Commands.** `Core::submit(Command)` returns a `CommandId`. The command set is in `commands.hpp`. A command that cannot run produces a `CommandRejected` update and changes nothing.
* **Updates.** `Core::subscribe(StateObserver&)` delivers the current `Snapshot`, then each `Update` (`sequence`, optional `cause`, one `Event`). A snapshot at sequence N plus all updates after N reproduces the core's state; `apply_update()` does the folding for clients.
* **Threading.** `submit()` and adapter completions (`*Events`) are thread-safe and only enqueue. Everything else runs on the thread that calls `pump()`. The core reads no wall clock and generates ids from counters, so the same inputs produce the same updates.
* **Sessions.** Each open or output start gets a fresh `SessionId`. Events naming a session that is no longer pending or current are ignored. Replacement keeps the current source until the new one opens; cancel or failure of a replacement leaves the current source selected, with the outcome in `SourceState::reason`.
* **Adapters** (`adapters.hpp`): `CaptureAdapter` (one instance per slot or shared), `RecordingAdapter`, `StreamingAdapter`; each receives its `*Events` object with `open()` or `start()`. `close()` and `stop()` are idempotent. `VideoSink`, `AudioSink`, `PacketSink`, and `PacketDistributor` define media exchange; the core does not touch media. Output adapters attach to the distributor in `start()` and detach on stop; the bootstrap passes it to them at construction.
* **Media values** (`media.hpp`): `VideoFrame` (shared `FrameStorage`, plane offsets and strides, `MediaTime` pts), `AudioBlock` (interleaved float, shared ownership), `EncodedPacket` (track id, keyframe, codec-config flag, dts/pts), `Clock`. `apply_mic_settings()` implements gain and mute (muted becomes silence with unchanged shape and timing). `PreviewMailbox` implements newest-frame-wins preview hand-off.
* **Secrets.** The stream key reaches only `StreamingAdapter::start`. State shows `key_set` and a fixed mask; the core redacts the key from stream failure messages.

## Fixture entry points

All in namespace `obsunix::testing`; headers under `tests/fixtures/include/obsunix/testing/`.

| Header | Use |
| --- | --- |
| `fakes.hpp` | `FakeBackends` (clock plus a fake for each adapter and `adapters()` for `Core`), `FakeCapture`, `FakeRecording`, `FakeStreaming`, `ManualClock`, `CollectingPacketSink`. Fakes record calls; `Mode`/`auto_*` flags complete requests immediately, otherwise call `complete_open()`, `cancel()`, `fail()`, `lose()`, `started()`, `saved()`, `live()`, `stopped()` yourself. |
| `headless_client.hpp` | `HeadlessClient`: subscribes, `issue()` submits and pumps, `state()` is rebuilt from updates, `mirrors_core()`, `transcript()`, `rejection(id)`. |
| `synthetic_media.hpp` | `make_test_video_frame()`, `make_sine_block()`, `make_encoded_fixture()` (config packets, keyframe every GOP, interleaved audio; placeholder payloads, not decodable). |
| `mini_test.hpp` | `OBSUNIX_TEST`, `CHECK`, `CHECK_EQ`, `REQUIRE`, `REQUIRE_EQ`. |

Minimal pattern for a packet's own test:

```cpp
FakeBackends fakes;
fakes.screen.mode = FakeCapture::Mode::Succeed;
Core core(fakes.adapters(), fakes.clock);
HeadlessClient client(core);
client.issue(SelectSource{SourceSlot::Screen, std::nullopt});
CHECK_EQ(client.state().source(SourceSlot::Screen).status, SourceStatus::Active);
```

A packet that implements an adapter tests it directly against the adapter interface and the `*Events` objects from `core.capture_events()`, `core.recording_events()`, or `core.stream_events()`, or substitutes the matching fake in a `Core` to test the consumer.

## Not covered by P0

Concrete capture, device, media, output, and UI code; mic gain ramping (gain and mute changes apply per block); timestamp conversion from source clocks to the media timeline (only the `Clock` interface exists); `PacketDistributor` has no implementation (P3); Flatpak runtime and dependency names (P8). Sanitizer runs were not possible on the development host (see handoff).
