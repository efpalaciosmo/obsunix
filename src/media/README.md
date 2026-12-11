# Media engine (packet P3)

Composition of the horizontal and vertical canvases, timing, previews, and
software H.264/AAC encoding behind the core's `VideoSink`, `AudioSink`, and
`PacketDistributor` interfaces. Contract revision used: `obsunix-contract/4`. No
public header under `include/obsunix/` was changed.

## Entry points

Namespace `obsunix::media`; headers in `src/media/include/obsunix/media/`.

| Header | Purpose |
| --- | --- |
| `engine.hpp` | `MediaEngine` (implements `VideoSink`, `AudioSink`, `PacketDistributor`), `MediaConfig`, `MediaStats`. |
| `core_binder.hpp` | `CoreMediaBinder`: a `StateObserver` that mirrors the active scene, mic gain/mute, and the active capture session per slot from the core into the engine. |
| `compositor.hpp` | `plan_canvas()` (pure layer geometry) and `Compositor` (software scaler with clipping). |
| `audio_timeline.hpp` | `AudioTimeline`: mic blocks to continuous AAC-sized stereo chunks with gain/mute. |
| `packet_router.hpp` | `PacketRouter`: per-output queues and keyframe/config attach rules. |

Meson targets: `obsunix-media-core` (`obsunix_media_core_dep`, no dependencies)
and `obsunix-media` (`obsunix_media_dep`, needs GStreamer ≥ 1.22: `gstreamer-1.0`,
`-app-1.0`, `-video-1.0`, `-audio-1.0`). Without GStreamer headers only the core
library and its tests are built, and `obsunix_media_dep` is not defined.
The root build is untouched; `src/media` and `tests/media` are already in its
optional component list. P7 links `obsunix_media_dep` into the app.

Wiring (P7):

```cpp
PreviewMailbox preview, vertical;                // shared with the studio shell
auto engine = MediaEngine::create(MediaConfig{}, clock, preview, &vertical);
CoreMediaBinder binder(**engine);
core.subscribe(binder);
(*engine)->start();
// capture adapters:   deliver to the engine as their VideoSink / AudioSink
// output adapters:    construct with the engine as their PacketDistributor
// before StartRecording/StartBroadcast: check (*engine)->encoder_summary()
(*engine)->set_fault_handler([&](const Reason& r, std::optional<CanvasId> canvas) { /* encoder missing or died */ });
```

## Behavior

* **Timeline.** One media clock (the injected `Clock`). The engine produces a picture per canvas every
  1/`fps` s and one 1024-frame audio chunk every 1024/48000 s, independent of when sources
  deliver and of the UI. `advance_to(now)` does the work due; with `run_thread` (default) a thread
  calls it from the clock, otherwise the owner does (tests, offline rendering). After a stall of more
  than 8 frames it skips ahead instead of replaying the backlog (`frames_skipped`).
* **Timestamps.** Preview frames and encoded packets carry absolute `Clock` time:
  `pts = origin + n/fps` for video, `origin + n*1024/48000` for audio, where `origin` is the
  clock reading at `start()`. Outputs rebase by subtracting the first keyframe's pts.
  Source frame `pts` values are not used for composition (latest frame per slot wins, a still
  screen simply repeats); mic blocks are concatenated in arrival order, not placed by pts.
* **Video settings.** `set_video()` changes canvas size, frame rate and bitrate while nothing is being encoded
  (`CoreMediaBinder` passes the core's `VideoSettings`). Previews are published at 30 fps at most. Pictures over
  half a megapixel are scaled in bands on up to four threads. With synthetic sources on a 12-core desktop,
  1080p60 held every frame from a 4K screen, using about 3 cores for the horizontal output and 4.7 with the
  vertical one too (x264 `veryfast`).
* **Two canvases.** The horizontal canvas is `MediaConfig::width`×`height` (1280×720); the vertical one is the
  same size turned on its side (720×1280). Both are composed on the engine thread from the same latest source
  frames, each following its own layers of the scene last given to `set_scene` (the core's active scene).
* **Same picture for both consumers.** Per canvas and tick there is one packed `Bgra8` frame; that
  `VideoFrame` goes to the canvas's `PreviewMailbox` and, sharing its storage without a copy, to its encoder. If
  nothing that is drawn has changed, the previous pixels are reused (same storage pointer, new `pts`), so a
  hidden source never causes work and a UI can skip re-uploading when `storage` is unchanged.
* **Composition on demand.** A canvas is composed while it is encoded or its preview is watched. A preview
  counts as unwatched when the UI has not taken a frame for 2 s (read from `PreviewMailbox::dropped()`); the
  mailbox then repeats the last picture at no cost, redone only when the placement of layers changes. After the
  UI takes a frame again, a fresh one follows on the next tick, so the first frame taken may be old. Without a
  vertical mailbox and without a vertical sink, the vertical canvas is not composed at all.
* **Preview slowdown.** Publishing is non-blocking and newest-wins; encoding and timestamps never wait
  for the UI (`preview_frames_dropped` counts replaced frames).
* **Layers.** Each canvas draws its layers bottom first. A source keeps its aspect ratio, fitted and centered
  in the layer's box (canvas fractions) and clipped to the canvas, on black. A hidden layer, or a source without
  a frame, draws nothing; no other source takes its place. No video at all is a black frame while the mic
  continues. The layout presets are the core's `preset_canvas()`; `set_layout` applies one to both canvases.
* **Audio.** Mic blocks are resampled (linear) to 48 kHz, mono is duplicated to stereo, and a 45 ms jitter
  buffer is filled before real samples are released. The mic gain and mute are applied per 1024-frame chunk
  with `apply_mic_settings`, so a mute takes effect within about 21 ms even for queued audio. Missing input,
  disconnection, or underrun produces silence with unbroken timestamps. Known cost: about 45 ms of fixed mic latency.
* **Sources.** The engine accepts frames and blocks of the slot's current session only (`activate_source`);
  the first session seen is adopted if none was declared. `clear_source` blanks the slot and the ended
  session (and any older id) is never adopted again. During a replacement the old session and its last picture
  stay until the new session's first frame. `CoreMediaBinder` does this from core state.
* **Encoders follow demand.** Each canvas has its own video encoder, created at the next tick after its first
  sink (`subscribe`, or `attach` for the horizontal canvas) and torn down after its last. One audio encoder runs
  while there is any sink, and its packets are shared by both canvases. Sinks of one canvas coming and going
  never restart or force a keyframe on the other. Demand is read from the router on every tick, not tracked
  from callbacks, so concurrent subscribe and unsubscribe cannot leave a sink without an encoder.
  Previewing alone costs no encoding.
* **Attach rules** (`PacketDistributor`): a newly attached sink first receives the video then the audio
  configuration packet, then media beginning at a video keyframe; no packet of either track is older than that
  keyframe. Audio that the audio encoder emitted ahead of that keyframe, but that is not older than it, follows
  it. If the encoder is already running, a keyframe is requested (force-key-unit) when the sink attaches, so the
  wait is one encoder round trip rather than a GOP. Both outputs get the same packet objects (shared payload).
* **Output isolation.** Each sink has a bounded queue (`output_queue_limit_bytes`, 8 MiB) and its own delivery
  thread. A sink that does not return from `on_packet` has its queued media dropped when the bound is exceeded;
  it resumes at the next keyframe (timestamps jump) and is counted in `OutputStats` (`dropped_packets`,
  `resyncs`). The other output and the encoder are unaffected. `detach` returns after the sink's last callback;
  do not call it from inside `on_packet`. Re-attaching a kind replaces its sink and restarts at headers.
* **Shutdown.** `stop()` flushes the encoder (EOS), lets queued packets reach the attached sinks, then
  detaches them. A recording adapter should call `detach` itself before finalizing its file.
* **Faults.** Missing encoders do not stop the preview: `create` succeeds, `encoder_summary()` returns the
  reason, and attaching an output reports `Unavailable` through the fault handler once. An encoder pipeline error
  is reported the same way. A video encoder error names its canvas in the message and silences that canvas's
  sinks only; an audio error silences all of them. They get no more packets until all of them have left and
  attach again.

### System audio and overlays

- **Mix.** Microphone and system audio have their own timelines, volume and mute; each output block
  is their sum, clamped to full scale. There is no limiter or ducking.
- **Overlays** are drawn above the video layers, bottom first, with premultiplied alpha. The
  `OverlayRasterizer` draws each one once per content, style and box size, on the thread that calls
  `set_scene()` or `set_video()`; the media thread only blends. `overlay_raster.cpp` sets text with
  Pango (one line, sized to its box, JetBrainsMono Nerd Font or fontconfig's substitute) and reads
  PNG through cairo and JPEG through libjpeg-turbo, in process, refusing files over 64 MB, 16384
  pixels a side or 40 megapixels. Animated images show nothing but their first frame.

## Selected plugins and formats

Software encoding is the default. The optional VA-API path was exercised in
GNOME SDK 51 (GStreamer 1.28.6); the code needs GStreamer ≥ 1.22.

| Stage | Element chain | Notes |
| --- | --- | --- |
| Video in (one pipeline per canvas) | `appsrc` (BGRA, canvas size, `fps`) → `videoconvert` → I420 | Frame storage is wrapped, not copied. Offline mode blocks; real time drops the oldest queued frame if the encoder falls more than 4 frames behind. |
| H.264 | `x264enc` if installed (`tune=zerolatency speed-preset=veryfast bframes=0`), else `openh264enc` (`rate-control=bitrate`) → `h264parse` → caps `video/x-h264,stream-format=avc,alignment=au` | No B-frames, so `dts == pts`. Defaults: 1280×720, 30 fps, 3000 kbps, keyframe every 60 frames. Fedora ships only `openh264enc` (from `gstreamer1-plugin-openh264` and the Cisco binary). |
| H.264 (opt-in VA-API) | BGRA → `vapostproc` → NV12 in VA memory → `vah264enc` → the same H.264 parser and caps | If `vapostproc` is missing, `videoconvert` supplies NV12 in system memory. Capture and scene composition still run on the CPU. |
| Audio in (one shared pipeline) | `appsrc` (F32LE interleaved stereo 48 kHz) → `audioconvert` → `audioresample` | |
| AAC | first installed of `avenc_aac`, `fdkaacenc`, `voaacenc` → `aacparse` → caps `audio/mpeg,mpegversion=4,stream-format=raw` | AAC-LC, 128 kbps. Fedora: `fdkaacenc` (`gstreamer1-plugins-bad-free-extras`). |
| Output | `appsink` per track | Packets are copied once out of GStreamer into a shared `std::vector<std::byte>`. |

**Packet format assumptions for P4/P5** (this is the contract note to confirm):

* Video `EncodedPacket::data` is **AVCC** (4-byte length-prefixed NAL units, one access unit per packet). The
  `codec_config` video packet carries the `AVCDecoderConfigurationRecord` (`avcC`). Matroska, MP4, and FLV take this form directly.
* Audio packets are **raw AAC access units** (no ADTS); the `codec_config` audio packet carries the
  `AudioSpecificConfig`. Track ids: video 1, audio 2. `duration` is one frame (1/fps; 1024/48000 s).
* Pixel assumptions for sources: alpha is ignored for `Bgra8`/`Rgba8`; `Nv12`/`I420` are BT.709 limited range; planes follow
  `VideoPlane` offsets and strides; frames whose planes do not fit their storage are rejected.
* `MediaConfig::video_encoder` accepts an explicit encoder name. For the studio,
  `--backends`, and `--encode-check`, set `OBSUNIX_VIDEO_ENCODER=vah264enc` to use
  the VA-API path. NVENC was not tested.

## Build and test

```sh
meson setup build -Dwerror=true
meson compile -C build
meson test -C build --suite media          # media-core (no GStreamer) + media-engine
build/tests/media/obsunix-media-engine-tests --list
```

The engine tests need an H.264 encoder/decoder and an AAC encoder/decoder in GStreamer (software encoders
as above; decoding through `decodebin`, e.g. `openh264dec` and `fdkaacdec`). They decode the engine's own packets
and check pixels and audio levels.

### Synthetic pipeline benchmark

```sh
packaging/flatpak/dev.sh build
packaging/flatpak/dev.sh build-flatpak/tests/media/obsunix-media-bench --seconds 8 --warmup 2
```

Measured in GNOME SDK 51 on a 12-thread host using a synthetic 4K screen,
720p MJPEG camera, and tone at the default 720p/30 fps output
(`x264enc` and `avenc_aac`). The optimized compositor uses fixed loop bounds
for the existing three-tap filter and resolves packed RGB channel offsets
before sampling.

| Measurement | Before | After |
| --- | ---: | ---: |
| Screen-only composition, wall ms/frame | 13.65 | 11.02 |
| Screen and camera composition, wall ms/frame | 14.56 | 11.73 |
| Camera-only composition, wall ms/frame | 0.38 | 0.39 |
| Total CPU ms per second of media | 1062 | 975 |
| Video / audio packets in 8 s | 240 / 375 | 240 / 375 |
| Skipped scene ticks / dropped preview frames | 0 / 0 | 0 / 0 |

The screen feeder models a CPU copy; it does not measure a real PipeWire
stream or a Wayland window. Memory includes the benchmark's synthetic inputs.

### Screen buffer reuse and VA-API

The screen receiver now copies into a reusable allocation once the last reader
releases it. This follows `grecorder`'s rule of retaining frame memory until
its consumers finish; OBSUnix still returns PipeWire's original buffer promptly.
In three before/after runs the median peak RSS dropped from 486 to 455 MiB.
Total CPU varied across runs, so there was no reproducible CPU reduction from
the pool alone.

Using the pool in both modes, the optional VA-API path reduced CPU from
899–916 to 635–657 ms per second of media in two paired runs (about 28–29%).
Both modes produced 240 video and 375 audio packets per 8-second measurement,
with no skipped scene ticks or dropped preview frames. The VA-API stream
averaged 3.29 Mb/s versus 3.09 Mb/s with x264; image quality was not compared.

```sh
packaging/flatpak/dev.sh test
packaging/flatpak/dev.sh 'env OBSUNIX_VIDEO_ENCODER=vah264enc build-flatpak/src/app/obsunix --encode-check'
packaging/flatpak/dev.sh build-flatpak/tests/media/obsunix-media-bench --seconds 8 --warmup 2 --pipeline-only --fresh-screen-copy
packaging/flatpak/dev.sh build-flatpak/tests/media/obsunix-media-bench --seconds 8 --warmup 2 --pipeline-only
packaging/flatpak/dev.sh build-flatpak/tests/media/obsunix-media-bench --seconds 8 --warmup 2 --pipeline-only --video-encoder vah264enc
packaging/flatpak/dev.sh 'env OBSUNIX_TEST_VIDEO_ENCODER=vah264enc meson test -C build-flatpak --no-rebuild --print-errorlogs "concurrent outputs"'
```

With VA-API, the concurrent-output test still decoded the recording after a
loopback RTMP disconnect and verified that the stream survives a local
recording failure. Real desktop capture has not been measured with this path.

### Cost of the second canvas

Same inputs and host as above (6 cores, 12 threads), camera overlay preset on
both canvases, 10 s windows, medians of three runs (two for the preview-only and
VA-API rows). CPU is milliseconds per second of media for the whole process,
including the benchmark's synthetic feeders. "Fill" enlarges the screen until it
covers the vertical canvas, cropping its sides.

| Horizontal output plus | x264 total / engine thread | VA-API total / engine thread |
| --- | ---: | ---: |
| one-canvas engine before this change | 879 / 372 | 659 / 389 |
| nothing on vertical | 912 / 398 | 661 / 398 |
| vertical preview, not encoded | 1038 / 556 | not measured |
| vertical encoded | 1278 / 527 | 803 / 524 |
| vertical encoded, fill | 1414 / 611 | 888 / 609 |

| No output, previews taken at 60 Hz | Total / engine thread |
| --- | ---: |
| horizontal only | 653 / 416 |
| both canvases | 760 / 527 |
| neither preview taken | 242 / 4 |

No run skipped a frame tick, and each encoded canvas produced 30 packets a
second. Per composed picture: horizontal 12.3 ms (11.7 before; the layer code is
about 5 % slower in this stage for the same pixels), vertical 4.5 ms with the
preset and 7.2 ms filled. Both are composed on the engine thread, so the heaviest
measured case uses about 20 ms of the 33 ms frame period. Encoding the second
canvas added about 55 MiB of peak memory.

```sh
packaging/flatpak/dev.sh build-flatpak/tests/media/obsunix-media-bench --stages-only
packaging/flatpak/dev.sh build-flatpak/tests/media/obsunix-media-bench --seconds 10 --pipeline-only --vertical output
packaging/flatpak/dev.sh build-flatpak/tests/media/obsunix-media-bench --seconds 10 --pipeline-only --vertical output --vertical-framing fill
```

## Limitations and open checks

* A/V alignment relies on arrival order for the mic (fixed ≈ 45 ms of audio latency). Placing mic audio by its capture timestamp
  needs P2/P1 to stamp from the shared `Clock`; revisit at P7 integration.
* No source-clock conversion, drift correction between the mic's clock and the media clock beyond bounded-buffer trimming
  (`overflow_frames`), gain ramping, or level metering (P2).
* Composition of both canvases is single-threaded software; see the measurements above. DMA-BUF/GPU import is not attempted.
* Encoder faults are reported once; there is no automatic restart. The fault handler does not say which
  canvas failed except in the message.
* Both canvases use the same video bitrate.
