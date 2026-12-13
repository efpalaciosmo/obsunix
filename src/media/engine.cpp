#include "obsunix/media/engine.hpp"

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "encoder.hpp"
#include "obsunix/media/gpu_compositor.hpp"

namespace obsunix::media {

namespace {

using std::chrono::milliseconds;
constexpr std::int64_t kNs = 1'000'000'000;
constexpr std::int64_t kMaxVideoCatchup = 8;    // frames; beyond this, skip ahead
constexpr std::int64_t kMaxAudioCatchup = 100;  // chunks (~2 s)

// count / per_second seconds in nanoseconds, without overflowing for long runs.
std::int64_t scale_ns(std::int64_t count, std::int64_t per_second) {
  return (count / per_second) * kNs + (count % per_second) * kNs / per_second;
}

// floor(ns * per_second / 1e9) without overflow.
std::int64_t count_in(std::int64_t ns, std::int64_t per_second) {
  return (ns / kNs) * per_second + (ns % kNs) * per_second / kNs;
}

std::optional<Size> size_of(const std::optional<VideoFrame>& f) {
  return f ? std::optional<Size>{Size{f->width, f->height}} : std::nullopt;
}

bool valid_video(std::uint32_t width, std::uint32_t height, std::uint32_t fps) {
  return width >= 16 && height >= 16 && width <= 8192 && height <= 8192 && width % 2 == 0 &&
         height % 2 == 0 && fps > 0 && fps <= 120;
}

// A preview the UI has not taken for this long is not being watched.
constexpr std::uint32_t kUnwatchedAfterSeconds = 2;

// An overlay ready to be drawn on one canvas.
struct ReadyOverlay {
  LayerRect rect;
  VideoFrame picture;
};

// One encode graph. Owned by the tick thread; `fault` is set by GStreamer.
struct EncoderSlot {
  std::unique_ptr<EncoderPipeline> pipeline;
  bool broken = false;  // failed; not retried while it stays wanted
  std::atomic<bool> fault{false};
  std::atomic<bool> produced{false};  // this pipeline has delivered a packet
  std::atomic<bool> refused{false};   // a GPU encoder failed before its first packet
};

// Everything one canvas owns. Tick thread only, except the atomics.
struct Canvas {
  Canvas(CanvasId canvas_id, Size size, PreviewMailbox* mailbox)
      : id(canvas_id), compositor(size.width, size.height), preview(mailbox) {}

  const CanvasId id;
  Compositor compositor;
  PreviewMailbox* const preview;  // null: this canvas has no preview

  // The last composed picture and what it was made from.
  bool composed = false;
  std::vector<Placement> plan;
  std::shared_ptr<const FrameStorage> screen, camera;
  VideoFrame result;
  bool preview_stale = false;

  // Whether the UI takes the preview, learned from the mailbox's drop counter.
  std::uint32_t unclaimed_ticks = 0;
  std::uint64_t seen_drops = 0;

  EncoderSlot video;
  std::atomic<bool> keyframe_wanted{false};

  std::atomic<std::uint64_t> compositions{0}, video_packets{0}, keyframes{0}, encoder_starts{0};
  std::atomic<std::uint64_t> video_bytes{0}, direct_frames{0};
  std::atomic<bool> encoder_running{false};
};

}  // namespace

struct MediaEngine::Impl {
  Impl(const MediaConfig& c, Clock& clk, PreviewMailbox& horizontal, PreviewMailbox* vertical)
      : cfg(c),
        clock(clk),
        canvases{{CanvasId::Horizontal, {c.width, c.height}, &horizontal},
                 {CanvasId::Vertical, {c.height, c.width}, vertical}},
        timeline(c.audio_sample_rate, c.audio_chunk_frames,
                 c.audio_sample_rate * c.audio_prefill_ms / 1000,
                 c.audio_sample_rate * c.audio_max_buffer_ms / 1000),
        system_timeline(c.audio_sample_rate, c.audio_chunk_frames,
                        c.audio_sample_rate * c.audio_prefill_ms / 1000,
                        c.audio_sample_rate * c.audio_max_buffer_ms / 1000),
        encoders(select_encoders(c.video_encoder, c.audio_encoder, c.use_gpu)) {
    apply_preset(scene, Layout::ScreenOnly);
  }

  MediaConfig cfg;
  Clock& clock;
  Canvas canvases[2];  // indexed by canvas_index()
  AudioTimeline timeline;         // microphone
  AudioTimeline system_timeline;  // what the computer plays
  AudioTimeline* audio_timeline(SourceSlot slot) {
    if (slot == SourceSlot::Microphone) return &timeline;
    if (slot == SourceSlot::SystemAudio) return &system_timeline;
    return nullptr;
  }
  // Written by the tick thread only; encoders_mutex guards it against readers.
  std::expected<EncoderInfo, Reason> encoders;
  mutable std::mutex encoders_mutex;
  std::atomic<bool> abandon_gpu_encoder{false};  // it failed while running
  std::unique_ptr<PacketRouter> router;

  // ---- scene and sources ----
  std::mutex src_mutex;
  Scene scene;
  std::vector<ReadyOverlay> overlays[2];  // of `scene`, by canvas_index()
  std::optional<VideoFrame> frames[2];  // Screen, Camera
  SessionId active[kSlotCount];
  std::uint64_t retired[kSlotCount] = {};  // sessions <= this value are never adopted
  std::atomic<std::uint64_t> rejected{0};

  // ---- overlay pictures (the caller's thread, under overlay_mutex) ----
  std::mutex overlay_mutex;
  std::shared_ptr<OverlayRasterizer> rasterizer;
  Scene overlay_scene;            // what the pictures are drawn for
  Size overlay_canvas[2];         // and at which canvas sizes
  std::map<std::string, std::optional<VideoFrame>> drawn;  // the pictures in use

  // Draws the overlays of `overlay_scene` and hands them to the tick thread.
  // Pictures that did not change are not drawn again.
  void draw_overlays() {
    std::vector<ReadyOverlay> ready[2];
    std::map<std::string, std::optional<VideoFrame>> used;
    for (const Overlay& o : overlay_scene.overlays) {
      for (auto canvas : kAllCanvases) {
        const auto i = canvas_index(canvas);
        const OverlayBox& box = o.box(canvas);
        if (!rasterizer || !box.visible || !is_valid(box.rect)) continue;
        const Size size = box_size(overlay_canvas[i], box.rect);
        const std::string key = std::to_string(static_cast<int>(o.kind)) + '/' +
                                std::to_string(static_cast<int>(o.color)) + '/' +
                                std::to_string(o.backdrop) + '/' + std::to_string(size.width) +
                                'x' + std::to_string(size.height) + '/' + o.content;
        auto found = used.find(key);
        if (found == used.end()) {
          const auto before = drawn.find(key);
          found = used.emplace(key, before != drawn.end() ? before->second
                                                          : rasterizer->render(o, size))
                      .first;
        }
        if (found->second) ready[i].push_back({box.rect, *found->second});
      }
    }
    drawn = std::move(used);
    std::lock_guard lock(src_mutex);
    for (std::size_t i = 0; i < 2; ++i) overlays[i] = std::move(ready[i]);
  }

  // ---- timeline driver ----
  std::mutex tick_mutex;
  bool started = false;
  MediaTime origin{};
  std::int64_t next_video = 0;
  std::int64_t next_audio = 0;
  EncoderSlot audio;
  bool unavailable_reported = false;

  std::atomic<std::uint64_t> frames_composed{0}, frames_skipped{0}, audio_packets{0};
  std::atomic<std::uint64_t> audio_bytes{0};
  std::atomic<bool> audio_running{false};

  std::thread thread;
  std::mutex run_mutex;
  std::condition_variable run_cv;
  bool stop_flag = false;

  std::mutex fault_mutex;
  MediaEngine::FaultHandler fault_handler;

  void report_fault(const Reason& reason, std::optional<CanvasId> canvas = std::nullopt) {
    MediaEngine::FaultHandler h;
    {
      std::lock_guard lock(fault_mutex);
      h = fault_handler;
    }
    if (h) h(reason, canvas);
  }

  // ---- encoder lifecycle (tick thread only) ----

  // Tears the pipeline down if it is no longer wanted or has failed.
  static bool retire(EncoderSlot& slot, bool wanted) {
    const bool failed = wanted && slot.pipeline && slot.fault.load();
    if (!wanted) slot.broken = false;
    if (failed) slot.broken = true;
    if (!slot.pipeline || (wanted && !failed)) return false;
    slot.pipeline.reset();
    return true;
  }

  bool launch(EncoderSlot& slot, const EncoderConfig& config, EncoderPipeline::Callbacks callbacks,
              std::optional<CanvasId> canvas = std::nullopt) {
    slot.fault.store(false);
    slot.produced.store(false);
    slot.refused.store(false);
    auto made = EncoderPipeline::create(config, *encoders, origin, callbacks);
    if (!made && config.video && use_software_encoder()) {
      made = EncoderPipeline::create(config, *encoders, origin, std::move(callbacks));
    }
    if (!made) {
      slot.broken = true;
      report_fault(made.error(), canvas);
      return false;
    }
    slot.pipeline = std::move(*made);
    return true;
  }

  // Gives up an automatically chosen GPU encoder. False when there is nothing
  // to give up (already software, or the encoder was named by the caller).
  bool use_software_encoder() {
    if (!cfg.video_encoder.empty() || !encoders || !encoders->hardware) return false;
    auto software = select_encoders({}, cfg.audio_encoder, false);
    if (!software) return false;
    std::lock_guard lock(encoders_mutex);
    encoders = std::move(software);
    return true;
  }

  EncoderConfig encoder_config() const {
    EncoderConfig ec;
    ec.fps = cfg.fps;
    ec.video_bitrate_kbps = cfg.video_bitrate_kbps;
    ec.audio_bitrate_kbps = cfg.audio_bitrate_kbps;
    ec.sample_rate = cfg.audio_sample_rate;
    ec.keyframe_interval_frames = cfg.keyframe_interval_frames;
    ec.blocking = !cfg.run_thread;
    return ec;
  }

  void reconcile_audio(bool wanted) {
    if (retire(audio, wanted)) {
      router->reset_audio();
      audio_running.store(false);
    }
    if (!wanted || audio.pipeline || audio.broken) return;
    EncoderConfig ec = encoder_config();
    ec.video = false;
    EncoderPipeline::Callbacks cbs;
    cbs.config = [this](EncodedPacket p) { router->publish_config(p); };
    cbs.packet = [this](EncodedPacket p) {
      audio_packets.fetch_add(1, std::memory_order_relaxed);
      if (p.data) audio_bytes.fetch_add(p.data->size(), std::memory_order_relaxed);
      router->publish(p);
    };
    cbs.fault = [this](Reason r) {
      audio.fault.store(true);
      report_fault(r);
    };
    if (launch(audio, ec, std::move(cbs))) audio_running.store(true);
  }

  void reconcile_video(Canvas& c, bool wanted) {
    // A GPU encoder that never produced anything is swapped for a software one
    // under the outputs' feet: they are still waiting for their first packet.
    const bool swap = c.video.pipeline && c.video.refused.load();
    if (swap) {
      c.video.pipeline.reset();
      c.encoder_running.store(false);
      router->reset_video(c.id);
    }
    if (swap || abandon_gpu_encoder.exchange(false)) use_software_encoder();
    if (retire(c.video, wanted)) {
      router->reset_video(c.id);
      c.encoder_running.store(false);
    }
    if (!wanted || c.video.broken) return;
    if (c.video.pipeline) {
      if (c.keyframe_wanted.exchange(false)) c.video.pipeline->request_keyframe();
      return;
    }
    EncoderConfig ec = encoder_config();
    ec.audio = false;
    ec.width = c.compositor.canvas().width;
    ec.height = c.compositor.canvas().height;
    EncoderPipeline::Callbacks cbs;
    cbs.config = [this, &c](EncodedPacket p) { router->publish_config(p, c.id); };
    cbs.packet = [this, &c](EncodedPacket p) {
      c.video.produced.store(true, std::memory_order_relaxed);
      c.video_packets.fetch_add(1, std::memory_order_relaxed);
      if (p.data) c.video_bytes.fetch_add(p.data->size(), std::memory_order_relaxed);
      if (p.keyframe) c.keyframes.fetch_add(1, std::memory_order_relaxed);
      router->publish(p, c.id);
    };
    // As chosen now: the other canvas may switch before this one reports.
    const bool gpu_choice = cfg.video_encoder.empty() && encoders->hardware;
    cbs.fault = [this, &c, gpu_choice](Reason r) {
      if (gpu_choice) {
        if (!c.video.produced.load()) {
          c.video.refused.store(true);
          return;
        }
        abandon_gpu_encoder.store(true);
        r.message += "; the next start uses software encoding";
      }
      c.video.fault.store(true);
      r.message += " (" + std::string(to_string(c.id)) + " canvas)";
      report_fault(r, c.id);
    };
    c.keyframe_wanted.store(false);  // the first frame is a keyframe
    if (launch(c.video, ec, std::move(cbs), c.id)) {
      if (c.preview_stale || (gpu && encoders->hardware)) c.composed = false;
      c.encoder_starts.fetch_add(1, std::memory_order_relaxed);
      c.encoder_running.store(true);
    }
  }

  // Demand is read from the router on every tick rather than tracked from
  // callbacks, so sinks coming and going on other threads cannot desynchronize it.
  void reconcile_encoders() {
    const bool wanted[2] = {router->has_outputs(CanvasId::Horizontal),
                            router->has_outputs(CanvasId::Vertical)};
    const bool any = wanted[0] || wanted[1];
    if (!encoders) {
      if (any && !unavailable_reported) report_fault(encoders.error());
      unavailable_reported = any;
      return;
    }
    reconcile_audio(any);
    // Without audio no sink can start, so no picture is encoded either.
    for (Canvas& c : canvases) reconcile_video(c, wanted[canvas_index(c.id)] && !audio.broken);
  }

  // ---- composition (tick thread only) ----

  struct Inputs {
    Scene scene;
    std::vector<ReadyOverlay> overlays[2];
    std::optional<VideoFrame> screen, camera;
  };

  // One GPU compositor for both canvases, so each source picture is handed to
  // the GPU once. Tick thread only.
  std::unique_ptr<GpuCompositor> gpu;
  bool gpu_tried = false;
  int gpu_failures = 0;
  mutable std::mutex gpu_mutex;  // guards gpu_name
  std::string gpu_name;          // empty: composing in software
  std::atomic<bool> gpu_imports{false};

  void use_gpu_name(std::string name) {
    std::lock_guard lock(gpu_mutex);
    gpu_name = std::move(name);
  }

  VideoFrame draw(Canvas& c, const std::vector<Placement>& plan, const VideoFrame* screen,
                  const VideoFrame* camera, bool readback) {
    auto* target = c.video.pipeline ? c.video.pipeline->prepare_target() : nullptr;
    if (gpu && (target || !plan.empty())) {
      auto made = gpu->compose(c.compositor.canvas(), plan, screen, camera, MediaTime{}, target, readback);
      gpu_imports.store(gpu->imports_dmabuf());
      if (made) {
        gpu_failures = 0;
        return std::move(*made);
      }
      if (target) target->written = false;
      // A driver that keeps failing (a reset, say) is left alone.
      if (++gpu_failures >= 5) {
        gpu.reset();
        gpu_imports.store(false);
        use_gpu_name({});
      }
    }
    return c.compositor.compose(plan, screen, camera, MediaTime{});
  }

  void open_gpu() {
    if (gpu_tried || !cfg.use_gpu) return;
    gpu_tried = true;
    gpu = GpuCompositor::create();
    if (!gpu) return;
    gpu_imports.store(gpu->imports_dmabuf());
    use_gpu_name(gpu->renderer());
  }

  // Brings the canvas picture up to date. A canvas that is neither encoded nor
  // watched costs no pixel work: its preview keeps repeating the last picture,
  // which is redone only when the layers themselves change (so a removed source
  // does not linger).
  void compose(Canvas& c, const Inputs& in, bool shown) {
    const bool watched = c.preview && c.unclaimed_ticks < cfg.fps * kUnwatchedAfterSeconds;
    const bool live = c.video.pipeline || watched;
    if (!live && !c.preview) {
      c.composed = false;
      c.screen.reset();
      c.camera.reset();
      c.result = {};
      return;
    }
    auto plan = plan_canvas(c.compositor.canvas(), in.scene.canvas(c.id), size_of(in.screen),
                            size_of(in.camera));
    for (const ReadyOverlay& o : in.overlays[canvas_index(c.id)]) {
      place_overlay(plan, c.compositor.canvas(), o.rect, o.picture);
    }
    // Only the sources that are drawn count: a hidden camera does not redo the canvas.
    std::shared_ptr<const FrameStorage> screen, camera;
    for (const Placement& p : plan) {
      if (p.overlay) continue;  // a changed overlay already changes the plan
      if (p.slot == SourceSlot::Screen) screen = in.screen->storage;
      else camera = in.camera->storage;
    }
    const bool readback = c.preview && ((shown && watched) || !c.result.storage || c.plan != plan);
    if (!c.composed || c.plan != plan || (readback && c.preview_stale) ||
        (live && (c.screen != screen || c.camera != camera))) {
      auto picture = draw(c, plan, in.screen ? &*in.screen : nullptr,
                          in.camera ? &*in.camera : nullptr, readback);
      c.preview_stale = !picture.storage;
      if (picture.storage) c.result = std::move(picture);
      c.plan = plan;
      c.screen = std::move(screen);
      c.camera = std::move(camera);
      c.composed = true;
      c.compositions.fetch_add(1, std::memory_order_relaxed);
    }
    if (!live) {  // do not hold capture buffers for a picture nobody follows
      c.screen.reset();
      c.camera.reset();
    }
  }

  // Publish at most 30 previews/s. Count their intervals in video ticks so
  // the unwatched timeout stays at two seconds even at higher output rates.
  std::uint32_t preview_stride() const { return (cfg.fps + 29) / 30; }

  // Hands the canvas picture to its preview and encoder.
  void deliver(Canvas& c, MediaTime at, bool preview, bool first_preview_of_tick) {
    if (!c.composed || (!c.video.pipeline && !(c.preview && preview))) return;
    VideoFrame f = c.result;
    f.pts = origin + at;
    if (c.preview && preview) {
      c.preview->publish(f);
      const auto drops = c.preview->dropped();
      if (first_preview_of_tick) {
        // A drop here means the UI did not take what the previous tick left.
        const auto timeout = cfg.fps * kUnwatchedAfterSeconds;
        c.unclaimed_ticks = drops == c.seen_drops ? 0 : std::min(c.unclaimed_ticks + preview_stride(), timeout);
      }
      c.seen_drops = drops;
    }
    if (c.video.pipeline && c.video.pipeline->push_video(f, at))
      c.direct_frames.fetch_add(1, std::memory_order_relaxed);
  }

  // The sum of two chunks of the same shape, clamped.
  static AudioBlock mix(AudioBlock a, const AudioBlock& b) {
    const auto first = a.interleaved();
    const auto second = b.interleaved();
    auto sum = std::make_shared<std::vector<float>>(first.begin(), first.end());
    for (std::size_t n = 0; n < sum->size() && n < second.size(); ++n) {
      (*sum)[n] = std::clamp((*sum)[n] + second[n], -1.0f, 1.0f);
    }
    a.samples = std::move(sum);
    return a;
  }

  // ---- one step of the media clock ----
  MediaTime advance(MediaTime now) {
    std::lock_guard tick(tick_mutex);
    if (!started) return now + milliseconds(10);
    open_gpu();
    reconcile_encoders();

    const MediaTime rel = now - origin;
    const std::int64_t fps = cfg.fps;
    const std::int64_t chunk = cfg.audio_chunk_frames;
    const std::int64_t rate = cfg.audio_sample_rate;
    auto video_pts = [&](std::int64_t n) { return MediaTime(scale_ns(n, fps)); };
    auto audio_pts = [&](std::int64_t m) { return MediaTime(scale_ns(m * chunk, rate)); };

    // Audio first, so an output's sound never waits behind video work.
    // One chunk per audio period; silence where a source has nothing.
    {
      const std::int64_t complete = count_in(rel.count(), rate) / chunk;
      if (complete - next_audio > kMaxAudioCatchup) next_audio = complete - 1;
      while (rel >= audio_pts(next_audio + 1)) {
        const MediaTime at = audio_pts(next_audio);
        AudioBlock block = mix(timeline.pull(origin + at), system_timeline.pull(origin + at));
        if (audio.pipeline) audio.pipeline->push_audio(block, at);
        ++next_audio;
      }
    }

    // Video: one picture per canvas and tick of the frame clock, both made from
    // the same source frames. A canvas's preview and encoder get the same one.
    if (rel >= video_pts(next_video)) {
      const std::int64_t due = count_in(rel.count(), fps) - next_video + 1;
      if (due > kMaxVideoCatchup) {
        next_video += due - 1;
        frames_skipped.fetch_add(static_cast<std::uint64_t>(due - 1), std::memory_order_relaxed);
      }
      const auto stride = preview_stride();
      const auto next_preview = (next_video + stride - 1) / stride * stride;
      const bool shown = rel >= video_pts(next_preview);
      if (shown || canvases[0].video.pipeline || canvases[1].video.pipeline) {
        Inputs in;
        {
          std::lock_guard lock(src_mutex);
          in.scene = scene;
          for (std::size_t c = 0; c < 2; ++c) in.overlays[c] = overlays[c];
          in.screen = frames[0];
          in.camera = frames[1];
        }
        for (Canvas& c : canvases) {
          if (c.video.pipeline || shown) compose(c, in, shown);
        }
      }
      for (bool first = true; rel >= video_pts(next_video);) {
        const bool preview = next_video % stride == 0;
        for (Canvas& c : canvases) deliver(c, video_pts(next_video), preview, first);
        if (preview) first = false;
        frames_composed.fetch_add(1, std::memory_order_relaxed);
        ++next_video;
      }
    }

    return origin + std::min(video_pts(next_video), audio_pts(next_audio + 1));
  }

  void run() {
    pthread_setname_np(pthread_self(), "obsunix-media");  // visible in top/perf
    for (;;) {
      const MediaTime next = advance(clock.now());
      std::unique_lock lock(run_mutex);
      if (stop_flag) return;
      auto wait = std::chrono::duration_cast<std::chrono::nanoseconds>(next - clock.now());
      wait = std::clamp<std::chrono::nanoseconds>(wait, milliseconds(1), milliseconds(20));
      run_cv.wait_for(lock, wait, [&] { return stop_flag; });
      if (stop_flag) return;
    }
  }
};

// ------------------------------------------------------------ public API ----

MediaEngine::MediaEngine(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

std::expected<std::unique_ptr<MediaEngine>, Reason> MediaEngine::create(
    const MediaConfig& config, Clock& clock, PreviewMailbox& horizontal, PreviewMailbox* vertical) {
  if (!valid_video(config.width, config.height, config.fps) || config.audio_sample_rate == 0 || config.audio_chunk_frames == 0 ||
      config.keyframe_interval_frames == 0) {
    return std::unexpected(Reason{ErrorKind::Rejected, "invalid media configuration"});
  }
  auto impl = std::make_unique<Impl>(config, clock, horizontal, vertical);
  impl->overlay_canvas[0] = {config.width, config.height};
  impl->overlay_canvas[1] = {config.height, config.width};
  Impl* raw = impl.get();
  PacketRouter::Hooks hooks;
  hooks.keyframe_wanted = [raw](CanvasId canvas) {
    raw->canvases[canvas_index(canvas)].keyframe_wanted.store(true);
  };
  impl->router = std::make_unique<PacketRouter>(config.output_queue_limit_bytes, std::move(hooks));
  return std::unique_ptr<MediaEngine>(new MediaEngine(std::move(impl)));
}

MediaEngine::~MediaEngine() { stop(); }

void MediaEngine::start() {
  Impl& i = *impl_;
  {
    std::lock_guard tick(i.tick_mutex);
    if (i.started) return;
    i.started = true;
    i.origin = i.clock.now();
    i.next_video = 0;
    i.next_audio = 0;
    for (auto& c : i.canvases) {
      c.composed = false;
      c.unclaimed_ticks = 0;
    }
  }
  if (i.cfg.run_thread) {
    {
      std::lock_guard lock(i.run_mutex);
      i.stop_flag = false;
    }
    i.thread = std::thread([&i] { i.run(); });
  }
}

void MediaEngine::stop() {
  Impl& i = *impl_;
  {
    std::lock_guard lock(i.run_mutex);
    i.stop_flag = true;
  }
  i.run_cv.notify_all();
  if (i.thread.joinable()) i.thread.join();

  {
    std::lock_guard tick(i.tick_mutex);
    if (!i.started) {
      i.router->shutdown();
      return;
    }
    i.started = false;
    // Flush: queued packets reach the outputs.
    for (auto& c : i.canvases) {
      if (c.video.pipeline) c.video.pipeline->finish();
    }
    if (i.audio.pipeline) i.audio.pipeline->finish();
  }
  i.router->drain(std::chrono::seconds(2));
  i.router->shutdown();
  {
    std::lock_guard tick(i.tick_mutex);
    for (auto& c : i.canvases) i.reconcile_video(c, false);
    i.reconcile_audio(false);
    i.unavailable_reported = false;
  }
}

MediaTime MediaEngine::advance_to(MediaTime now) { return impl_->advance(now); }

std::expected<void, Reason> MediaEngine::set_video(std::uint32_t width, std::uint32_t height,
                                                   std::uint32_t fps, std::uint32_t bitrate_kbps) {
  if (!valid_video(width, height, fps) || bitrate_kbps == 0) {
    return std::unexpected(Reason{ErrorKind::Rejected, "invalid video settings"});
  }
  Impl& i = *impl_;
  std::lock_guard overlays(i.overlay_mutex);
  std::unique_lock tick(i.tick_mutex);
  if (i.cfg.width == width && i.cfg.height == height && i.cfg.fps == fps &&
      i.cfg.video_bitrate_kbps == bitrate_kbps) {
    return {};
  }
  for (auto& c : i.canvases) i.reconcile_video(c, false);
  i.cfg.width = width;
  i.cfg.height = height;
  i.cfg.fps = fps;
  i.cfg.video_bitrate_kbps = bitrate_kbps;
  i.cfg.keyframe_interval_frames = 2 * fps;
  for (auto& c : i.canvases) {
    const Size size = c.id == CanvasId::Horizontal ? Size{width, height} : Size{height, width};
    c.compositor = Compositor(size.width, size.height);
    c.composed = false;
    c.plan.clear();
    c.screen.reset();
    c.camera.reset();
    c.result = {};
    c.unclaimed_ticks = 0;
  }
  // The frame clock keeps its origin; count it again at the new rate.
  if (i.started) i.next_video = count_in((i.clock.now() - i.origin).count(), fps) + 1;
  tick.unlock();  // drawing must not hold up the media clock
  i.overlay_canvas[0] = {width, height};
  i.overlay_canvas[1] = {height, width};
  i.draw_overlays();
  return {};
}

void MediaEngine::set_scene(const Scene& scene) {
  std::lock_guard overlays(impl_->overlay_mutex);
  {
    std::lock_guard lock(impl_->src_mutex);
    impl_->scene = scene;
  }
  impl_->overlay_scene = scene;
  impl_->draw_overlays();
}

void MediaEngine::set_overlay_rasterizer(std::shared_ptr<OverlayRasterizer> rasterizer) {
  std::lock_guard overlays(impl_->overlay_mutex);
  impl_->rasterizer = std::move(rasterizer);
  impl_->drawn.clear();
  impl_->draw_overlays();
}

void MediaEngine::set_layout(Layout layout) {
  std::lock_guard lock(impl_->src_mutex);
  apply_preset(impl_->scene, layout);
}

Layout MediaEngine::layout() const {
  std::lock_guard lock(impl_->src_mutex);
  return impl_->scene.layout;
}
void MediaEngine::set_mic_settings(MicSettings mic) { impl_->timeline.set_mic(mic); }
std::optional<float> MediaEngine::filtered_mic_level() const {
  return impl_->timeline.filtered_level();
}
void MediaEngine::set_system_audio_settings(MicSettings settings) {
  settings.noise_suppression = false;
  impl_->system_timeline.set_mic(settings);
}

void MediaEngine::activate_source(SourceSlot slot, SessionId session) {
  Impl& i = *impl_;
  const auto s = slot_index(slot);
  bool changed = false;
  {
    std::lock_guard lock(i.src_mutex);
    changed = i.active[s] != session;
    i.active[s] = session;
  }
  if (AudioTimeline* audio = i.audio_timeline(slot); changed && audio) audio->reset();
}

void MediaEngine::clear_source(SourceSlot slot, SessionId session) {
  Impl& i = *impl_;
  const auto s = slot_index(slot);
  {
    std::lock_guard lock(i.src_mutex);
    if (i.active[s] != session) return;
    i.active[s] = {};
    i.retired[s] = std::max(i.retired[s], session.value);
    if (has_picture(slot)) i.frames[s].reset();
  }
  if (AudioTimeline* audio = i.audio_timeline(slot)) audio->reset();
}

void MediaEngine::on_video_frame(SourceSlot slot, SessionId session, const VideoFrame& frame) {
  Impl& i = *impl_;
  if (!has_picture(slot) || !is_valid_frame(frame)) {
    i.rejected.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const auto s = slot_index(slot);
  std::lock_guard lock(i.src_mutex);
  if (!i.active[s]) {
    if (session.value <= i.retired[s]) {
      i.rejected.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    i.active[s] = session;
  } else if (i.active[s] != session) {
    i.rejected.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  i.frames[s] = frame;
}

void MediaEngine::on_audio_block(SourceSlot slot, SessionId session, const AudioBlock& block) {
  Impl& i = *impl_;
  AudioTimeline* audio = i.audio_timeline(slot);
  if (!audio) {
    i.rejected.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const auto s = slot_index(slot);
  {
    std::lock_guard lock(i.src_mutex);
    if (!i.active[s]) {
      if (session.value <= i.retired[s]) {
        i.rejected.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      i.active[s] = session;
    } else if (i.active[s] != session) {
      i.rejected.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  }
  audio->push(block);
}

void MediaEngine::attach(OutputKind output, PacketSink& sink) { impl_->router->attach(output, sink); }
void MediaEngine::detach(OutputKind output) { impl_->router->detach(output); }
void MediaEngine::subscribe(CanvasId canvas, PacketSink& sink) {
  impl_->router->subscribe(canvas, sink);
}
void MediaEngine::unsubscribe(PacketSink& sink) { impl_->router->unsubscribe(sink); }

std::string MediaEngine::compositor_summary() const {
  std::lock_guard lock(impl_->gpu_mutex);
  return impl_->gpu_name.empty() ? "software" : "GPU: " + impl_->gpu_name;
}

bool MediaEngine::reads_dmabuf() const { return impl_->gpu_imports.load(); }

std::expected<std::string, Reason> MediaEngine::encoder_summary() const {
  std::lock_guard lock(impl_->encoders_mutex);
  if (!impl_->encoders) return std::unexpected(impl_->encoders.error());
  return impl_->encoders->video_element + " + " + impl_->encoders->audio_element +
         (impl_->encoders->hardware ? " (hardware)" : " (software)");
}

void MediaEngine::set_fault_handler(FaultHandler handler) {
  std::lock_guard lock(impl_->fault_mutex);
  impl_->fault_handler = std::move(handler);
}

MediaStats MediaEngine::stats() const {
  const Impl& i = *impl_;
  MediaStats s;
  s.frames_composed = i.frames_composed.load();
  s.frames_skipped = i.frames_skipped.load();
  s.source_frames_rejected = i.rejected.load();
  s.audio_packets = i.audio_packets.load();
  s.audio_bytes = i.audio_bytes.load();
  s.encoder_running = i.audio_running.load();
  for (const auto& c : i.canvases) {
    CanvasStats& out = s.canvases[canvas_index(c.id)];
    out.compositions = c.compositions.load();
    out.preview_frames_dropped = c.preview ? c.preview->dropped() : 0;
    out.video_packets = c.video_packets.load();
    out.video_bytes = c.video_bytes.load();
    out.direct_frames = c.direct_frames.load();
    out.keyframes = c.keyframes.load();
    out.encoder_starts = c.encoder_starts.load();
    out.encoder_running = c.encoder_running.load();
    s.compositions += out.compositions;
    s.video_packets += out.video_packets;
    s.keyframes += out.keyframes;
    s.encoder_running = s.encoder_running || out.encoder_running;
  }
  s.preview_frames_dropped = s.canvases[canvas_index(CanvasId::Horizontal)].preview_frames_dropped;
  s.layout = layout();
  s.mic = i.timeline.mic();
  s.audio = i.timeline.stats();
  s.system_audio = i.system_timeline.stats();
  s.recording = i.router->stats(OutputKind::Recording);
  s.streaming = i.router->stats(OutputKind::Streaming);
  return s;
}

const MediaConfig& MediaEngine::config() const noexcept { return impl_->cfg; }

}  // namespace obsunix::media
