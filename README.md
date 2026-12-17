# OBSUnix product specification

OBSUnix is a proposed Linux desktop app for creators who want to record or broadcast a screen, a camera, and a microphone from one window. A user chooses what viewers will see and hear, checks the composed preview, then saves the session locally, sends it to live destinations, or does both. The workflow is based on the [MiduLive behaviors verified in source](#midulive-implementation-reference).

The first release covers one horizontal scene, local recording, and one RTMP or RTMPS destination. [Round 3](docs/round-3.md) has since added saved scenes, a vertical canvas, and several destinations; where the sections below describe one scene or one destination, they record the first release. The streaming core should be reusable by another UI. The selected direction is C++ with a custom Wayland/EGL desktop shell, niri as the first test environment, and Flatpak as the first distribution format. GStreamer is the first media backend to validate. See the [native architecture research](NATIVE-ARCHITECTURE.md) for the Luciole code review and Linux media options. Detailed defaults and recovery behaviors are proposals for review.

For implementation and parallel agent assignments, see the [engineering handbook](docs/README.md).

## Supported environments

OBSUnix is for Linux desktops running Wayland.

| Environment | Status |
| --- | --- |
| niri on Wayland (Fedora atomic, GNOME portal backend) | Primary development and test environment. |
| GNOME, KDE Plasma and other Wayland desktops | Not tested yet. |
| X11 | Not supported. The app is a native Wayland client with no X11 fallback. |

It needs PipeWire, EGL/GLES, and `xdg-desktop-portal` with a backend that provides the ScreenCast portal (screen and window capture). The camera goes through the Camera portal.

## Install with Flatpak

OBSUnix is not on Flathub yet, so the package is built from source and installed for the current user.

1. Add Flathub and install Flatpak Builder:

   ```sh
   flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
   flatpak install --user flathub org.flatpak.Builder
   ```

2. Clone the repository, then build and install. The script downloads the GNOME 51 runtime and SDK from Flathub if they are missing:

   ```sh
   git clone https://github.com/efpalaciosmo/obsunix.git
   cd obsunix
   packaging/flatpak/build.sh
   ```

3. Run it from your app launcher or from a terminal:

   ```sh
   flatpak run org.obsunix.OBSUnix
   ```

To update, run `git pull` and `packaging/flatpak/build.sh` again. To uninstall, run `flatpak uninstall --user org.obsunix.OBSUnix`.

If something does not work, `flatpak run org.obsunix.OBSUnix --backends` shows what the app detects and `--encode-check` tests video and audio encoding. Permissions and packaging details are in [packaging/flatpak/README.md](packaging/flatpak/README.md).

## Main workflows

| Workflow | Steps | Outcome |
| --- | --- | --- |
| Record a tutorial | Select a window or display, add a microphone and optionally a camera, check the preview and mic level, then start and stop recording. | The desktop app shows where the recording was saved and offers a way to open its folder. |
| Go live | Set up the scene, enter the destination URL and stream key, then select **Go live**. | The app shows connection progress, confirms when it is sending media, and exposes a stop control. |
| Stream and keep a copy | Start the stream and the recording in either order. Adjust the scene during the session and stop each output when needed. | The live destination and local file receive the same composition and mic settings while their output periods overlap. |

## MVP features

### 1. Screen and window capture

- Users can add one display or one window through the desktop's source picker and see the selected source in the studio.
- Users can replace or remove the source during preview, recording, or streaming. If they cancel a replacement picker, the current source stays selected.
- If permission is denied or a shared window closes, the source shows what happened and offers a way to select it again. A camera already in the scene can continue.
- The UI distinguishes sharing an entire display from sharing a window so users can confirm what they are sending.

**Acceptance criteria**

Select a window, verify that the preview shows the selected window, then close it while the camera is enabled. The camera remains visible and the screen source reports that sharing ended.

### 2. Camera capture

- Users can select one camera, enable it, switch to another camera, or remove it. The camera can fill the scene or sit over the screen as picture-in-picture.
- Turning off the camera removes it from the preview and active outputs and releases the device. The app distinguishes permission denial, an unavailable device, and an unplugged camera where the platform provides that information.
- If a camera is disconnected during a session, any active screen and mic sources continue. The user can choose another camera from the same controls.

**Acceptance criteria**

Enable a camera, add it to a shared screen, and turn it off during a recording. The saved file shows the overlay disappearing while the screen and mic continue.

### 3. Microphone capture and controls

- Users can choose one microphone, see its input level before starting, adjust its volume, and mute or unmute it. The selected device and mute state are visible in the studio.
- Turn on **Mic filter** in **Audio mixer** (**FX** in a narrow panel) for local [DeepFilterNet](https://github.com/Rikorose/DeepFilterNet) noise suppression. The setting starts off and persists across launches. The meter shows the filtered microphone level once the model is ready. Desktop audio stays separate.
- The microphone routes to the recording and stream. The preview shows the level without playing the microphone back through the speakers.
- Device changes and mute changes take effect during an active session. If the microphone disconnects, video continues and the UI prompts the user to pick another device.
- Both outputs can run with the microphone disabled.

**Acceptance criteria**

Record a short sample while speaking, mute the mic partway through, and play the file. The first segment contains the microphone and the muted segment is silent.

### 4. Scene layout and preview

- The studio has one scene with three layouts named **Screen only**, **Camera only**, and **Screen with camera overlay**. Each layout identifies which video sources it will show. In either single-source layout, only the selected source can appear.
- The preview reflects the final framing, source visibility, and aspect ratio that both outputs use. Changes apply while recording or streaming.
- With picture-in-picture selected, an unavailable camera leaves the screen visible. An unavailable screen leaves the camera visible if it is active. If the selected layout has no available video, the studio displays an empty state.
- Users need an available video source to start an output. If the last visible video source is lost during an active session, the proposed behavior is to show a blank frame, keep available mic audio, and allow the user to select a replacement.

**Acceptance criteria**

Switch from picture-in-picture to camera-only during a recording. The preview and resulting file show the same change, and the screen is no longer visible.

### 5. Local recording

- Users can select a save location and start or stop recording from the studio. A visible recording indicator and elapsed time show whether recording is active.
- Recording captures the composed video and audible microphone from the moment recording starts. It works without an internet connection or a configured live destination.
- Stopping enters a finalizing state. Once the file is ready, the studio shows its location. Each session gets a distinct filename to avoid overwriting an existing file.
- The studio surfaces an unwritable location or a full disk as a recording error. If a partial file exists, its status is identified so the user can distinguish it from a completed recording.
- When the filesystem reports available space, the studio warns at 512 MiB and stops recording at 64 MiB to allow finalization.
- After an interruption, choose a save folder and use **Recover…** to rebuild an MKV, or run `obsunix --recover FILE` to write beside the original. [Recovery details](src/outputs/recording/README.md#recover-an-interrupted-recording)

**Acceptance criteria**

Record two short clips to the same folder. Both files open in a media player with the expected picture and audio. Attempting to record to an unwritable folder gives the user a clear error and a way to choose another folder.

### 6. Live streaming to one destination

- Users enter a provider's RTMP or RTMPS endpoint and stream key. The key is masked in the studio and excluded from user-visible logs and error messages.
- **Go live** checks that the destination and stream key are present. A preflight warning identifies a muted or silent microphone or an expected source with no image. The user can continue past these warnings when the setup is intentional.
- The UI distinguishes **Connecting**, **Live**, **Stopping**, and **Failed**. Live means the destination accepted the publish request and the app is sending media. The provider may have its own step to make the stream publicly visible.
- Users can stop the stream from the studio. If a destination rejects the connection or the network drops, the user sees an actionable error and can retry. Error messages should avoid claiming a specific cause when the provider supplies only a generic failure.
- With a signed-in **YouTube account** destination, **Start broadcast** opens a review of the title, optional description and visibility. Choose **Public**, **Unlisted** or **Private**, then confirm with **Go live**. See [YouTube setup](src/platform/accounts/README.md#going-live-on-youtube).

**Acceptance criteria**

Connect to a test endpoint and confirm that it receives the previewed video and mic audio. Test a rejected connection and a network interruption, then verify that the user can try again without restarting OBSUnix.

### 7. Recording and streaming together

- Recording and streaming have independent controls, indicators, and elapsed times. Users can start either output first and stop either without ending the other.
- Output failures are reported on the affected output. A lost stream connection lets recording continue, and an unwritable recording destination lets streaming continue.
- If the user closes the app while an output is active, the proposed behavior is to offer to keep the studio open or stop the outputs and close once the recording has finalized.

**Acceptance criteria**

Start both outputs, interrupt the stream, and then stop recording. The recording contains footage after the interruption and opens successfully. Repeat with a recording failure and verify that the receiving endpoint still gets the stream.

## Studio workspace

The supplied MiduLive screenshot shows a preview-led production workspace. Horizontal and vertical canvases occupy the upper area. Scenes, Sources, Audio Mixer, Destinations, and Controls are grouped beneath them, with session and performance information along the bottom. The proposed OBSUnix workspace follows the same workflow with a layout sized for one canvas and one destination.

| Area | OBSUnix first release | Expansion shown by the reference |
| --- | --- | --- |
| Main preview | A large horizontal canvas shows the composed video. Screen-only, camera-only, and picture-in-picture are available from a layout selector beside the preview. An empty state points to the source controls. | Side-by-side horizontal and vertical canvases with independent layouts. |
| Sources | A row for the shared window or display and a row for the camera. Each shows its selection and capture state, with controls to choose, replace, or remove it. Errors stay on the affected row. | Ordered layers, visibility and lock controls, and sources such as titles, images, browser overlays, and chat. |
| Scenes | The layout selector handles the single editable scene in the first release. | Named scenes such as Starting soon, Coding, and Be right back, with controls to create, rename, duplicate, and switch. |
| Audio mixer | A microphone row shows the selected device, signal level, volume, and mute state. It remains visible while changing sources or layouts. | Separate system-audio controls and a master output meter. |
| Destination | One destination card shows the endpoint name and connection state. The endpoint and masked stream key can be edited before going live. | Multiple named destinations with enable switches and canvas assignments. |
| Output controls | Separate **Go live** and **Start recording** buttons switch to stop actions when active. The controls show connecting and finalizing states, plus a saved-file action when recording finishes. | Scene transitions and a summary of video and audio encoding settings. |
| Status | Live and recording indicators and their elapsed times remain visible while editing. Idle, active, and failed outputs have distinct text states. | Frame rate, bitrate, and hardware usage metrics. |

In the proposed layout, the preview gets most of the window, with Sources and Audio below. The destination and output controls sit together to the right so the user can check the connection and stop either output without leaving the preview. Exact panel sizing, visual style, and whether the controls can be rearranged are design decisions.

**Acceptance criteria**

From one window, the user can confirm what viewers will see, check the microphone level, identify the destination, and start or stop recording and streaming independently. While both outputs are active, a stream error is visible beside the destination and the recording indicator remains visible.

The first compatibility target is niri on Wayland. GNOME, KDE, and X11 are open release-scope decisions.

## Framework-agnostic design

| Component | Responsibility |
| --- | --- |
| Capture adapters | Discover or request screen, window, camera, and microphone sources. Surface availability, permission, and device changes. |
| Streaming core | Own the scene and mic settings, produce preview media, and manage the recording and streaming lifecycles. |
| Output adapters | Save a recording or publish media to the configured endpoint. Report progress, completion, and errors to the core. |
| Desktop UI | Translate user actions into core commands and render the resulting state, preview, and errors. |

The core interface needs commands for source selection, layout and mic changes, and starting and stopping each output. A client should be able to query current state and receive updates such as source loss, preview availability, connection progress, and recording completion. A second UI or a test harness should be able to exercise the same operations. An in-process library and a local service are both options.

## MiduLive implementation reference

These behaviors were checked in MiduLive’s source at [`36a3769b`](https://github.com/midudev/midulive/commit/36a3769b5fbed539c5038f538d787c41d3241ac5). They explain which parts of the reference app inform OBSUnix and which capabilities could expand it later.

- **Scene editor.** MiduLive lets users create, duplicate, rename, and delete scenes, reorder layers, and move or fit sources in the preview. The editor also implements undo and redo. OBSUnix currently proposes one scene and preset layouts. [Scene and source controls](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/main_view.rs#L975-L1159) · [Editing tests](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/ui_tests/editing.rs#L9-L49)
- **Capture and mixing.** Display sources can include the cursor. The reference mixer has microphone, system, and master meters, and the engine can reopen stalled mic and camera captures. The first OBSUnix release covers a microphone and manual device reselection. [Capture source model](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/config.rs#L830-L856) · [Device recovery](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/core.rs#L780-L818) · [Audio meters](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/core.rs#L1328-L1345)
- **Going live.** MiduLive uses a press-and-hold control and shows a checklist when sources, the mic, or destination settings may need attention. Its RTMP client waits for the server to acknowledge publishing before reporting a successful connection. [Broadcast control](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/main_view.rs#L2826-L2851) · [Preflight checks](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/main_view.rs#L3029-L3072) · [Publish acknowledgement](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/rtmp.rs#L480-L513)
- **Output reliability.** Each MiduLive destination reports its own state and can reconnect with backoff. Recording and streaming stop through separate engine methods. The OBSUnix MVP keeps output independence and proposes manual retry. [Destination reconnect worker](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/output.rs#L546-L603) · [Output lifecycle](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/core.rs#L1257-L1326)
- **Recording quality and recovery.** MiduLive writes the main canvas to MP4, checks free space, and checkpoints a playable index while writing. It can share the stream encoder or run a separate recording encoder when a dedicated quality preset is selected. OBSUnix shares the encoder and can rebuild interrupted Matroska recordings. [Recording worker](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/recorder.rs#L50-L125) · [Interrupted recording test](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/recorder.rs#L1035-L1080) · [Recording encoder selection](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/engine/core.rs#L991-L1047)
- **Multiple canvases and destinations.** The same source can have independent position and visibility on the horizontal and vertical canvases. Each configured destination has its own canvas assignment. MiduLive can enable or disable a destination during an active stream. [Canvas editing test](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/ui_tests/canvases.rs#L12-L53) · [Destination model](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/config.rs#L170-L190) · [Live destination controls](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/main_view.rs#L486-L550)
- **Overlays and platform tools.** The source model includes images, video, color, text, countdowns, pages, chat feeds, and Twitch alerts. The live panel can show an individual chat message on the canvas and edit Twitch title, category, language, and tags. [Overlay source types](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/config.rs#L830-L872) · [Chat highlight test](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/live_panel.rs#L1053-L1100) · [Twitch metadata form](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/ui/live_panel.rs#L308-L337)
- **OBS migration.** MiduLive includes a command-line import path that reads an OBS profile and scene collection, maps supported settings and destinations, and collects import notes. [OBS importer](https://github.com/midudev/midulive/blob/36a3769b5fbed539c5038f538d787c41d3241ac5/src/obs_import.rs#L1081-L1149)

## Decisions before implementation

| Decision | What remains open |
| --- | --- |
| Desktop stack and packaging | Validate the media backend, select the Flatpak runtime branch, and confirm the build system and plugins for the custom shell. |
| Linux support | Define public support beyond the initial niri environment, including GNOME, KDE, and X11 scope. |
| Media defaults | Recording format, resolution, frame rate, bitrate, hardware acceleration, and minimum hardware targets. |
| Preferences | Which sources, layout, mic settings, and recording folder persist between launches. Screen access follows the desktop's permission rules. |
| Destination setup | Whether to offer provider presets, save stream keys, or require a confirmation gesture before going live. If keys are saved, choose how to use the operating system's credential storage. |
| Recovery behavior | Confirm the proposed blank-frame and app-close behavior. |

## Later feature candidates

| Feature | What it adds |
| --- | --- |
| Multistreaming | Send one scene to multiple destinations and see connection state per destination. |
| Vertical canvas | Compose a separate 9:16 layout for short-form platforms alongside the horizontal output. |
| Saved scenes and overlays | Switch between prepared layouts and add text, images, countdowns, or web content. |
| Platform integrations | Sign in to set titles or categories and read chat from the studio. |
| Automatic recovery | Retry dropped destinations, recover capture sources, or adjust bitrate during a slow upload. |
| Expanded audio | Capture system or application audio and mix multiple inputs with independent controls. |
| Camera effects | Apply background removal or other camera processing. |
| OBS migration | Import supported sources and settings from an existing OBS setup and report what needs manual attention. |

## Credits

OBSUnix is inspired by [MiduLive](https://github.com/midudev/midulive), the live streaming app for macOS by [@midudev](https://github.com/midudev). Thanks for building it in the open.

## License

OBSUnix is released into the public domain under [The Unlicense](LICENSE). Third-party components, such as DeepFilterNet and the Flatpak runtime, keep their own licenses. MiduLive is a separate project licensed under GPL-3.0.
