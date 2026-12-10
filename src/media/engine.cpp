#include "obsunix/media/engine.hpp"

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

#include "encoder.hpp"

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

}  // namespace

struct MediaEngine::Impl {
  Impl(const MediaConfig& c, Clock& clk, PreviewMailbox& pv)
      : cfg(c),
        clock(clk),
        preview(pv),
        compositor(c.width, c.height),
        timeline(c.audio_sample_rate, c.audio_chunk_frames,
                 c.audio_sample_rate * c.audio_prefill_ms / 1000,
                 c.audio_sample_rate * c.audio_max_buffer_ms / 1000),
        encoders(select_encoders(c.video_encoder, c.audio_encoder)) {}

  MediaConfig cfg;
  Clock& clock;
  PreviewMailbox& preview;
  Compositor compositor;
  AudioTimeline timeline;
  std::expected<EncoderInfo, Reason> encoders;
  std::unique_ptr<PacketRouter> router;

  // ---- scene and sources ----
  std::atomic<Layout> layout{Layout::ScreenOnly};
  std::mutex src_mutex;
  std::optional<VideoFrame> frames[2];  // Screen, Camera
  SessionId active[3];
  std::uint64_t retired[3] = {0, 0, 0};  // sessions <= this value are never adopted
  std::atomic<std::uint64_t> rejected{0};

  // ---- timeline driver ----
  std::mutex tick_mutex;
  bool started = false;
  MediaTime origin{};
  std::int64_t next_video = 0;
  std::int64_t next_audio = 0;
  std::unique_ptr<EncoderPipeline> encoder;
  bool encoder_broken = false;
  std::atomic<bool> demand{false};
  std::atomic<bool> keyframe_wanted{false};
  std::atomic<bool> encoder_fault{false};

  struct ComposeCache {
    bool valid = false;
    Layout layout = Layout::ScreenOnly;
    std::shared_ptr<const FrameStorage> screen, camera;
    VideoFrame result;
  } cache;

  std::atomic<std::uint64_t> frames_composed{0}, compositions{0}, frames_skipped{0};
  std::atomic<std::uint64_t> video_packets{0}, audio_packets{0}, keyframes{0};
  std::atomic<bool> encoder_running{false};

  std::thread thread;
  std::mutex run_mutex;
  std::condition_variable run_cv;
  bool stop_flag = false;

  std::mutex fault_mutex;
  std::function<void(const Reason&)> fault_handler;

  void report_fault(const Reason& reason) {
    std::function<void(const Reason&)> h;
    {
      std::lock_guard lock(fault_mutex);
      h = fault_handler;
    }
    if (h) h(reason);
  }

  // ---- encoder lifecycle (tick thread only) ----
  void reconcile_encoder() {
    const bool want = demand.load();
    if (!want) {
      encoder_broken = false;
      encoder_fault.store(false);
      if (encoder) {
        encoder.reset();
        router->reset_stream();
        encoder_running.store(false);
      }
      return;
    }
    if (encoder && encoder_fault.load()) {
      encoder.reset();
      router->reset_stream();
      encoder_running.store(false);
      encoder_broken = true;
    }
    if (!encoder && !encoder_broken) {
      if (!encoders) {
        encoder_broken = true;
        report_fault(encoders.error());
        return;
      }
      EncoderConfig ec;
      ec.width = cfg.width;
      ec.height = cfg.height;
      ec.fps = cfg.fps;
      ec.video_bitrate_kbps = cfg.video_bitrate_kbps;
      ec.audio_bitrate_kbps = cfg.audio_bitrate_kbps;
      ec.sample_rate = cfg.audio_sample_rate;
      ec.keyframe_interval_frames = cfg.keyframe_interval_frames;
      ec.blocking = !cfg.run_thread;

      EncoderPipeline::Callbacks cbs;
      cbs.config = [this](EncodedPacket p) { router->publish_config(p); };
      cbs.packet = [this](EncodedPacket p) {
        if (p.track == TrackKind::Video) {
          video_packets.fetch_add(1, std::memory_order_relaxed);
          if (p.keyframe) keyframes.fetch_add(1, std::memory_order_relaxed);
        } else {
          audio_packets.fetch_add(1, std::memory_order_relaxed);
        }
        router->publish(p);
      };
      cbs.fault = [this](Reason r) {
        encoder_fault.store(true);
        report_fault(r);
      };
      auto made = EncoderPipeline::create(ec, *encoders, origin, std::move(cbs));
      if (!made) {
        encoder_broken = true;
        report_fault(made.error());
        return;
      }
      encoder = std::move(*made);
      encoder_running.store(true);
      keyframe_wanted.store(false);  // the first frame is a keyframe
    }
    if (encoder && keyframe_wanted.exchange(false)) encoder->request_keyframe();
  }

  // ---- one step of the media clock ----
  MediaTime advance(MediaTime now) {
    std::lock_guard tick(tick_mutex);
    if (!started) return now + milliseconds(10);
    reconcile_encoder();

    const MediaTime rel = now - origin;
    const std::int64_t fps = cfg.fps;
    const std::int64_t chunk = cfg.audio_chunk_frames;
    const std::int64_t rate = cfg.audio_sample_rate;
    auto video_pts = [&](std::int64_t n) { return MediaTime(scale_ns(n, fps)); };
    auto audio_pts = [&](std::int64_t m) { return MediaTime(scale_ns(m * chunk, rate)); };

    // Audio first: an offline (blocking) encoder only reaches PLAYING once both
    // branches have data, so the first chunk must not wait behind blocked video.
    // One chunk per audio period; silence when the mic has nothing.
    {
      const std::int64_t complete = count_in(rel.count(), rate) / chunk;
      if (complete - next_audio > kMaxAudioCatchup) next_audio = complete - 1;
      while (rel >= audio_pts(next_audio + 1)) {
        const MediaTime at = audio_pts(next_audio);
        AudioBlock block = timeline.pull(origin + at);
        if (encoder) encoder->push_audio(block, at);
        ++next_audio;
      }
    }

    // Video: one scene frame per tick of the frame clock. The preview and the
    // encoder receive the same composed frame.
    if (rel >= video_pts(next_video)) {
      const std::int64_t due = count_in(rel.count(), fps) - next_video + 1;
      if (due > kMaxVideoCatchup) {
        next_video += due - 1;
        frames_skipped.fetch_add(static_cast<std::uint64_t>(due - 1), std::memory_order_relaxed);
      }
      compose_if_changed();
      while (rel >= video_pts(next_video)) {
        VideoFrame f = cache.result;
        const MediaTime at = video_pts(next_video);
        f.pts = origin + at;
        preview.publish(f);
        if (encoder) encoder->push_video(f, at);
        frames_composed.fetch_add(1, std::memory_order_relaxed);
        ++next_video;
      }
    }

    return origin + std::min(video_pts(next_video), audio_pts(next_audio + 1));
  }

  void compose_if_changed() {
    std::optional<VideoFrame> s, c;
    {
      std::lock_guard lock(src_mutex);
      s = frames[0];
      c = frames[1];
    }
    const Layout l = layout.load();
    const auto* sp = s ? s->storage.get() : nullptr;
    const auto* cp = c ? c->storage.get() : nullptr;
    if (cache.valid && cache.layout == l && cache.screen.get() == sp && cache.camera.get() == cp) return;

    cache.result = compositor.compose(l, s ? &*s : nullptr, c ? &*c : nullptr, MediaTime{});
    cache.layout = l;
    cache.screen = s ? s->storage : nullptr;
    cache.camera = c ? c->storage : nullptr;
    cache.valid = true;
    compositions.fetch_add(1, std::memory_order_relaxed);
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
    const MediaConfig& config, Clock& clock, PreviewMailbox& preview) {
  if (config.width < 16 || config.height < 16 || config.width > 8192 || config.height > 8192 ||
      config.width % 2 != 0 || config.height % 2 != 0 || config.fps == 0 || config.fps > 120 ||
      config.audio_sample_rate == 0 || config.audio_chunk_frames == 0 ||
      config.keyframe_interval_frames == 0) {
    return std::unexpected(Reason{ErrorKind::Rejected, "invalid media configuration"});
  }
  auto impl = std::make_unique<Impl>(config, clock, preview);
  Impl* raw = impl.get();
  PacketRouter::Hooks hooks;
  hooks.demand_changed = [raw](bool demand) {
    raw->demand.store(demand);
    raw->run_cv.notify_all();
  };
  hooks.keyframe_wanted = [raw] {
    raw->keyframe_wanted.store(true);
    raw->run_cv.notify_all();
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
    i.cache.valid = false;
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
    if (i.encoder) i.encoder->finish();  // flush: queued packets reach the outputs
  }
  i.router->drain(std::chrono::seconds(2));
  i.router->shutdown();  // sets demand=false through the hook
  {
    std::lock_guard tick(i.tick_mutex);
    i.encoder.reset();
    i.router->reset_stream();
    i.encoder_running.store(false);
    i.encoder_broken = false;
    i.encoder_fault.store(false);
    i.demand.store(false);
  }
}

MediaTime MediaEngine::advance_to(MediaTime now) { return impl_->advance(now); }

void MediaEngine::set_layout(Layout layout) { impl_->layout.store(layout); }
Layout MediaEngine::layout() const { return impl_->layout.load(); }
void MediaEngine::set_mic_settings(MicSettings mic) { impl_->timeline.set_mic(mic); }

void MediaEngine::activate_source(SourceSlot slot, SessionId session) {
  Impl& i = *impl_;
  const auto s = slot_index(slot);
  bool changed = false;
  {
    std::lock_guard lock(i.src_mutex);
    changed = i.active[s] != session;
    i.active[s] = session;
  }
  if (changed && slot == SourceSlot::Microphone) i.timeline.reset();
}

void MediaEngine::clear_source(SourceSlot slot, SessionId session) {
  Impl& i = *impl_;
  const auto s = slot_index(slot);
  {
    std::lock_guard lock(i.src_mutex);
    if (i.active[s] != session) return;
    i.active[s] = {};
    i.retired[s] = std::max(i.retired[s], session.value);
    if (slot != SourceSlot::Microphone) i.frames[s].reset();
  }
  if (slot == SourceSlot::Microphone) i.timeline.reset();
}

void MediaEngine::on_video_frame(SourceSlot slot, SessionId session, const VideoFrame& frame) {
  Impl& i = *impl_;
  if (slot == SourceSlot::Microphone || !is_valid_frame(frame)) {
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

void MediaEngine::on_audio_block(SessionId session, const AudioBlock& block) {
  Impl& i = *impl_;
  const auto s = slot_index(SourceSlot::Microphone);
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
  i.timeline.push(block);
}

void MediaEngine::attach(OutputKind output, PacketSink& sink) { impl_->router->attach(output, sink); }
void MediaEngine::detach(OutputKind output) { impl_->router->detach(output); }
void MediaEngine::subscribe(CanvasId canvas, PacketSink& sink) {
  impl_->router->subscribe(canvas, sink);
}
void MediaEngine::unsubscribe(PacketSink& sink) { impl_->router->unsubscribe(sink); }

std::expected<std::string, Reason> MediaEngine::encoder_summary() const {
  if (!impl_->encoders) return std::unexpected(impl_->encoders.error());
  return impl_->encoders->video_element + " + " + impl_->encoders->audio_element +
         (impl_->encoders->hardware ? " (hardware)" : " (software)");
}

void MediaEngine::set_fault_handler(std::function<void(const Reason&)> handler) {
  std::lock_guard lock(impl_->fault_mutex);
  impl_->fault_handler = std::move(handler);
}

MediaStats MediaEngine::stats() const {
  const Impl& i = *impl_;
  MediaStats s;
  s.frames_composed = i.frames_composed.load();
  s.compositions = i.compositions.load();
  s.frames_skipped = i.frames_skipped.load();
  s.source_frames_rejected = i.rejected.load();
  s.preview_frames_dropped = i.preview.dropped();
  s.video_packets = i.video_packets.load();
  s.audio_packets = i.audio_packets.load();
  s.keyframes = i.keyframes.load();
  s.encoder_running = i.encoder_running.load();
  s.layout = i.layout.load();
  s.mic = i.timeline.mic();
  s.audio = i.timeline.stats();
  s.recording = i.router->stats(OutputKind::Recording);
  s.streaming = i.router->stats(OutputKind::Streaming);
  return s;
}

const MediaConfig& MediaEngine::config() const noexcept { return impl_->cfg; }

}  // namespace obsunix::media
