// RTMP(S) publishing through GStreamer: appsrc (AVCC H.264 / raw AAC) ->
// h264parse / aacparse -> flvmux -> rtmp2sink. See README.md.
//
// RtmpStreaming holds any number of Sessions, one per destination. A Session
// owns a worker thread and runs one Connection after another; a Connection is
// one attempt with its own pipeline, queues and packet subscription. Sessions
// share nothing that can fail.

#include <gio/gio.h>
#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasesink.h>
#include <gst/gst.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "obsunix/streaming/rtmp_streaming.hpp"

namespace obsunix::streaming {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct GstDeleter {
  void operator()(gpointer p) const { if (p) gst_object_unref(p); }
};
template <typename T>
using GstRef = std::unique_ptr<T, GstDeleter>;
struct MessageDeleter {
  void operator()(GstMessage* m) const { if (m) gst_message_unref(m); }
};
using MessageRef = std::unique_ptr<GstMessage, MessageDeleter>;

void ensure_gst() {
  static std::once_flag once;
  std::call_once(once, [] {
    gst_init(nullptr, nullptr);
    // The plugin's debug output includes the publish name and AMF commands.
    gst_debug_set_threshold_for_name("rtmp*", GST_LEVEL_NONE);
    gst_debug_set_threshold_for_name("amf*", GST_LEVEL_NONE);
    // GStreamer logs the text of every posted error here, and rtmp2sink's text
    // quotes the server's reply, which can repeat the publish name.
    gst_debug_set_threshold_for_name("GST_ERROR_SYSTEM", GST_LEVEL_NONE);
  });
}

bool have_element(const char* name) {
  GstRef<GstElementFactory> f(gst_element_factory_find(name));
  return static_cast<bool>(f);
}

// AudioSpecificConfig: 5 bits object type, 4 bits frequency index, 4 bits
// channel configuration (the explicit-frequency escape is not produced by the
// encoders in use).
bool parse_asc(const std::vector<std::byte>& asc, int& rate, int& channels) {
  static constexpr int kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                   22050, 16000, 12000, 11025, 8000,  7350};
  if (asc.size() < 2) return false;
  const unsigned b0 = std::to_integer<unsigned>(asc[0]), b1 = std::to_integer<unsigned>(asc[1]);
  const unsigned index = ((b0 & 7) << 1) | (b1 >> 7);
  const unsigned config = (b1 >> 3) & 15;
  if (index >= std::size(kRates) || config == 0 || config > 7) return false;
  rate = kRates[index];
  channels = config == 7 ? 8 : static_cast<int>(config);
  return true;
}

GstBuffer* make_buffer(const std::vector<std::byte>& bytes) {
  return gst_buffer_new_memdup(bytes.data(), bytes.size());
}

}  // namespace

std::optional<std::string> rtmp_backend_problem() {
  ensure_gst();
  for (const char* e : {"appsrc", "h264parse", "aacparse", "flvmux", "rtmp2sink"}) {
    if (!have_element(e)) {
      return std::string("The GStreamer element '") + e + "' needed for streaming is not installed";
    }
  }
  return std::nullopt;
}

namespace {

// Why a connection ended without being asked to.
struct Failure {
  Reason reason;
  bool permanent = false;  // another attempt cannot succeed
};

Failure output_failure(std::string message) {
  return {Reason{ErrorKind::OutputFailed, std::move(message)}, false};
}

// One attempt to publish: a pipeline and the sink that feeds it. A new
// connection starts from nothing, so every subscription begins with the codec
// configuration and a keyframe. Only on_packet runs on another thread.
class Connection final : public PacketSink {
 public:
  Connection(const Destination& dest, const RtmpOptions& options) : dest_(dest), options_(options) {}

  ~Connection() override {
    if (pipeline_) gst_element_set_state(pipeline_.get(), GST_STATE_NULL);
  }

  bool build(const std::string& key) {
    pipeline_.reset(gst_pipeline_new("obsunix-rtmp"));
    if (!pipeline_) return false;
    auto make = [&](const char* factory, const char* name) {
      GstElement* e = gst_element_factory_make(factory, name);
      if (e) gst_bin_add(GST_BIN(pipeline_.get()), e);
      return e;
    };
    vsrc_ = make("appsrc", "vsrc");
    asrc_ = make("appsrc", "asrc");
    GstElement* vparse = make("h264parse", "vparse");
    GstElement* aparse = make("aacparse", "aparse");
    GstElement* mux = make("flvmux", "mux");
    sink_ = make("rtmp2sink", "sink");
    if (!vsrc_ || !asrc_ || !vparse || !aparse || !mux || !sink_) return false;

    for (GstElement* s : {vsrc_, asrc_}) {
      g_object_set(s, "format", GST_FORMAT_TIME, "is-live", TRUE, "block", FALSE, "stream-type", 0,
                   "max-bytes", guint64{0}, nullptr);
    }
    g_object_set(mux, "streamable", TRUE, nullptr);
    g_object_set(sink_, "scheme", dest_.secure ? 1 : 0, "host", dest_.host.c_str(), "port", static_cast<gint>(dest_.port),
                 "application", dest_.application.c_str(), "stream", key.c_str(), "sync", FALSE, nullptr);
    if (dest_.secure && options_.accept_untrusted_certificates) {
      g_object_set(sink_, "tls-validation-flags", 0, nullptr);
    }
    return gst_element_link(vsrc_, vparse) && gst_element_link(asrc_, aparse) &&
           gst_element_link(vparse, mux) && gst_element_link(aparse, mux) && gst_element_link(mux, sink_);
  }

  bool play() {
    bus_.reset(gst_element_get_bus(pipeline_.get()));
    if (gst_element_set_state(pipeline_.get(), GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) return false;
    started_ = last_progress_ = Clock::now();
    return true;
  }

  // Distributor delivery thread. Never blocks and never calls the core.
  void on_packet(const EncodedPacket& p) override {
    if (!p.data || p.data->empty()) return;
    if (p.codec_config) {
      on_config(p);
    } else {
      on_media(p);
    }
  }

  // Waits briefly for news from the pipeline. Nothing means it is still running.
  std::optional<Failure> poll() {
    if (bad_audio_config_.load()) {
      return Failure{Reason{ErrorKind::OutputFailed,
                            "The audio encoder produced a configuration the stream cannot use"},
                     true};
    }
    if (overflow_.load()) return output_failure("The network cannot keep up with the stream");
    if (MessageRef msg{gst_bus_timed_pop_filtered(
            bus_.get(), 50 * GST_MSECOND, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))}) {
      if (GST_MESSAGE_TYPE(msg.get()) == GST_MESSAGE_ERROR) return classify(msg.get());
      return output_failure("The destination closed the connection");
    }
    return check_progress();
  }

  bool live() const { return live_since_.has_value(); }

  bool was_live_for(std::chrono::milliseconds duration) const {
    return live_since_ && Clock::now() - *live_since_ >= duration;
  }

  // An established destination can receive the orderly close commands. During
  // connection, destruction cancels the pending work without waiting for EOS.
  // Call after unsubscribing.
  void finish_stream() {
    if (!live()) return;
    gst_app_src_end_of_stream(GST_APP_SRC(vsrc_));
    gst_app_src_end_of_stream(GST_APP_SRC(asrc_));
    MessageRef m{gst_bus_timed_pop_filtered(
        bus_.get(), std::chrono::duration_cast<std::chrono::nanoseconds>(options_.stop_timeout).count(),
        static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR))};
  }

 private:
  // ---- packet intake ---------------------------------------------------------

  void on_config(const EncodedPacket& p) {
    const bool video = p.track == TrackKind::Video;
    GstElement* src = video ? vsrc_ : asrc_;
    if (video ? have_vconfig_ : have_aconfig_) return;
    GstBuffer* cfg = make_buffer(*p.data);
    GstCaps* caps = nullptr;
    if (video) {
      caps = gst_caps_new_simple("video/x-h264", "stream-format", G_TYPE_STRING, "avc", "alignment",
                                 G_TYPE_STRING, "au", "codec_data", GST_TYPE_BUFFER, cfg, nullptr);
    } else {
      int rate = 0, channels = 0;
      if (!parse_asc(*p.data, rate, channels)) {
        gst_buffer_unref(cfg);
        bad_audio_config_.store(true);
        return;
      }
      caps = gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "stream-format", G_TYPE_STRING,
                                 "raw", "codec_data", GST_TYPE_BUFFER, cfg, "rate", G_TYPE_INT, rate,
                                 "channels", G_TYPE_INT, channels, nullptr);
    }
    gst_buffer_unref(cfg);
    gst_app_src_set_caps(GST_APP_SRC(src), caps);
    gst_caps_unref(caps);
    (video ? have_vconfig_ : have_aconfig_) = true;
  }

  void on_media(const EncodedPacket& p) {
    const bool video = p.track == TrackKind::Video;
    if (!(video ? have_vconfig_ : have_aconfig_)) return;
    if (!base_) {
      if (!(video && p.keyframe)) return;  // the stream starts at a video keyframe
      base_ = p.pts;
    }
    if (p.pts < *base_) return;  // older than the first keyframe: not part of this stream

    GstElement* src = video ? vsrc_ : asrc_;
    if (over_bound(p.data->size(), p.duration)) {
      overflow_.store(true);
      return;
    }
    GstBuffer* buf = make_buffer(*p.data);
    const auto rel = [&](MediaTime t) { return static_cast<guint64>(std::max<std::int64_t>(0, (t - *base_).count())); };
    GST_BUFFER_PTS(buf) = rel(p.pts);
    GST_BUFFER_DTS(buf) = rel(p.dts.count() ? p.dts : p.pts);
    GST_BUFFER_DURATION(buf) = static_cast<guint64>(std::max<std::int64_t>(0, p.duration.count()));
    if (video && !p.keyframe) GST_BUFFER_FLAG_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT);
    gst_app_src_push_buffer(GST_APP_SRC(src), buf);
  }

  bool over_bound(std::size_t added_bytes, MediaTime added_time) const {
    const auto bytes = gst_app_src_get_current_level_bytes(GST_APP_SRC(vsrc_)) +
                       gst_app_src_get_current_level_bytes(GST_APP_SRC(asrc_));
    const auto time = std::max(gst_app_src_get_current_level_time(GST_APP_SRC(vsrc_)),
                               gst_app_src_get_current_level_time(GST_APP_SRC(asrc_)));
    const auto limit = std::chrono::nanoseconds(options_.max_queued_duration).count();
    return added_bytes + bytes > options_.max_queued_bytes ||
           time + static_cast<guint64>(std::max(MediaTime::zero(), added_time).count()) >
               static_cast<guint64>(std::max<std::int64_t>(0, limit));
  }

  // ---- pipeline state ----------------------------------------------------------

  guint64 out_bytes() const {
    GstStructure* st = nullptr;
    g_object_get(sink_, "stats", &st, nullptr);
    guint64 out = 0;
    if (st) {
      gst_structure_get_uint64(st, "out-bytes-total", &out);
      gst_structure_free(st);
    }
    return out;
  }

  guint64 rendered_buffers() const {
    GstStructure* stats = gst_base_sink_get_stats(GST_BASE_SINK(sink_));
    guint64 rendered = 0;
    gst_structure_get_uint64(stats, "rendered", &rendered);
    gst_structure_free(stats);
    return rendered;
  }

  std::optional<Failure> check_progress() {
    const auto now = Clock::now();
    const guint64 out = out_bytes();
    if (out > last_out_) {
      // rtmp2sink exposes connection stats only after publish is acknowledged.
      // Require traffic to keep advancing after media started entering the mux.
      if (!live() && last_out_ > 0 && rendered_buffers() > 0) live_since_ = now;
      last_out_ = out;
      last_progress_ = now;
    }
    if (!live() && now - started_ >= options_.connect_timeout) {
      return output_failure("The destination did not accept the stream in time");
    }
    if (live() && now - last_progress_ >= options_.stall_timeout &&
        (gst_app_src_get_current_level_bytes(GST_APP_SRC(vsrc_)) != 0 ||
         gst_app_src_get_current_level_bytes(GST_APP_SRC(asrc_)) != 0)) {
      return output_failure("The connection stopped sending media");
    }
    return std::nullopt;
  }

  // The backend's own text is never shown: it can quote the stream name, which
  // is the key.
  Failure classify(GstMessage* msg) const {
    GError* err = nullptr;
    gst_message_parse_error(msg, &err, nullptr);
    std::string low = err && err->message ? err->message : "";
    for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    g_clear_error(&err);
    if (low.find("certificate") != std::string::npos || low.find("tls") != std::string::npos) {
      return output_failure("The secure connection to " + dest_.host +
                            " could not be established (TLS or certificate problem)");
    }
    if (low.find("refused") != std::string::npos) return output_failure("Connection refused by " + dest_.host);
    return output_failure("The stream to " + dest_.host + " failed");
  }

  const Destination& dest_;
  const RtmpOptions& options_;

  GstRef<GstElement> pipeline_;
  GstRef<GstBus> bus_;
  GstElement* vsrc_ = nullptr;
  GstElement* asrc_ = nullptr;
  GstElement* sink_ = nullptr;

  // Written by on_packet only.
  bool have_vconfig_ = false;
  bool have_aconfig_ = false;
  std::optional<MediaTime> base_;
  std::atomic<bool> overflow_{false};
  std::atomic<bool> bad_audio_config_{false};

  // Worker thread only.
  Clock::time_point started_{};
  Clock::time_point last_progress_{};
  std::optional<Clock::time_point> live_since_;
  guint64 last_out_ = 0;
};

// One destination, from start() until its terminal event.
class Session {
 public:
  Session(Destination dest, StreamRequest request, StreamEvents& events, PacketDistributor& distributor,
          std::mutex& distributor_mutex, const RtmpOptions& options)
      : dest_(std::move(dest)),
        key_(std::move(request.key)),
        id_(request.session),
        canvas_(request.canvas),
        events_(events),
        distributor_(distributor),
        distributor_mutex_(distributor_mutex),
        options_(options) {}

  ~Session() {
    request_stop();
    if (worker_.joinable()) worker_.join();
  }

  void begin() { worker_ = std::thread([this] { run(); }); }

  // The worker unsubscribes and closes the connection. Stop stays asynchronous,
  // including when a packet callback or a network operation is in progress.
  void request_stop() {
    {
      std::lock_guard lock(mutex_);
      stop_requested_.store(true);
    }
    wake_.notify_all();
  }

  // The terminal event is being or has been reported, and joining cannot
  // deadlock.
  bool reapable() const { return finished_.load() && worker_.get_id() != std::this_thread::get_id(); }
  SessionId id() const { return id_; }

 private:
  // Connects until stopped. A session that was never live ends with its first
  // failure; one that was live retries with capped exponential backoff.
  void run() {
    const auto first_delay = std::max(options_.reconnect_initial_delay, std::chrono::milliseconds(10));
    const auto max_delay = std::max(options_.reconnect_max_delay, first_delay);
    auto delay = first_delay;
    bool been_live = false;

    while (!stop_requested_.load()) {
      bool stable = false;
      std::optional<Failure> failure = publish(been_live, stable);
      if (!failure || stop_requested_.load()) break;
      failure->reason.message = redact(std::move(failure->reason.message), key_);
      if (!been_live || failure->permanent) return finish_failed(std::move(failure->reason));

      if (stable) delay = first_delay;
      events_.reconnecting(id_, std::move(failure->reason));
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, delay, [this] { return stop_requested_.load(); });
      delay = delay > max_delay / 2 ? max_delay : delay * 2;
    }
    finish_stopped();
  }

  // Runs one connection to its end. Returns why it ended, or nothing when stop
  // was requested. `stable` tells whether it stayed live long enough to restart
  // the backoff.
  std::optional<Failure> publish(bool& been_live, bool& stable) {
    Connection connection(dest_, options_);
    if (!connection.build(key_)) {
      return Failure{Reason{ErrorKind::Unavailable, "The streaming pipeline could not be created"}, true};
    }
    if (!connection.play()) return output_failure("The streaming pipeline could not start");
    if (stop_requested_.load()) return std::nullopt;

    {
      std::lock_guard lock(distributor_mutex_);
      distributor_.subscribe(canvas_, connection);
    }
    std::optional<Failure> failure;
    bool reported_live = false;
    while (!failure && !stop_requested_.load()) {
      failure = connection.poll();
      if (!failure && !reported_live && connection.live() && !stop_requested_.load()) {
        reported_live = been_live = true;
        events_.live(id_);
      }
    }
    stable = connection.was_live_for(options_.reconnect_reset_after);
    {
      std::lock_guard lock(distributor_mutex_);
      distributor_.unsubscribe(connection);
    }
    if (stop_requested_.load()) {
      if (!failure) connection.finish_stream();
      return std::nullopt;
    }
    return failure;
  }

  void finish_failed(Reason r) {
    key_.clear();
    finished_.store(true);
    events_.failed(id_, std::move(r));
  }

  void finish_stopped() {
    key_.clear();
    finished_.store(true);
    events_.stopped(id_);
  }

  const Destination dest_;
  std::string key_;
  const SessionId id_;
  const CanvasId canvas_;
  StreamEvents& events_;
  PacketDistributor& distributor_;
  std::mutex& distributor_mutex_;
  const RtmpOptions& options_;

  std::thread worker_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> finished_{false};
};

class RtmpStreaming final : public StreamingAdapter {
 public:
  RtmpStreaming(PacketDistributor& distributor, RtmpOptions options)
      : distributor_(distributor), options_(options) {}

  // Every session is told to stop before any is joined, so they close together.
  ~RtmpStreaming() override {
    std::vector<std::unique_ptr<Session>> sessions;
    {
      std::lock_guard lock(mutex_);
      sessions.swap(sessions_);
    }
    for (auto& session : sessions) session->request_stop();
  }

  void start(const StreamRequest& request, StreamEvents& events) override {
    auto dest = parse_endpoint(request.endpoint);
    if (!dest) {
      events.failed(request.session, Reason{ErrorKind::Rejected, dest.error()});
      return;
    }
    if (const auto bad = check_key(request.key)) {
      events.failed(request.session, Reason{ErrorKind::Rejected, *bad});
      return;
    }
    if (const auto problem = rtmp_backend_problem()) {
      events.failed(request.session, Reason{ErrorKind::Unavailable, *problem});
      return;
    }
    if (dest->secure && !g_tls_backend_supports_tls(g_tls_backend_get_default())) {
      events.failed(request.session, Reason{ErrorKind::Unavailable, "The TLS backend needed for RTMPS is not installed"});
      return;
    }
    std::vector<std::unique_ptr<Session>> finished;  // joined outside the lock
    std::lock_guard lock(mutex_);
    for (auto& session : sessions_) {
      if (session->reapable()) finished.push_back(std::move(session));
    }
    std::erase(sessions_, nullptr);
    sessions_.push_back(std::make_unique<Session>(std::move(*dest), request, events, distributor_,
                                                  distributor_mutex_, options_));
    sessions_.back()->begin();
  }

  void stop(SessionId id) override {
    std::lock_guard lock(mutex_);
    for (auto& session : sessions_) {
      if (session->id() == id) session->request_stop();
    }
  }

 private:
  PacketDistributor& distributor_;
  const RtmpOptions options_;
  // Orders subscribe and unsubscribe across sessions, so the distributor sees
  // its first and last subscriber in the order they happened.
  std::mutex distributor_mutex_;
  // start() runs on the core thread; stop() can also come from an encoder
  // fault on another thread.
  std::mutex mutex_;
  std::vector<std::unique_ptr<Session>> sessions_;
};

}  // namespace

std::unique_ptr<StreamingAdapter> make_rtmp_streaming(PacketDistributor& distributor, RtmpOptions options) {
  return std::make_unique<RtmpStreaming>(distributor, options);
}

}  // namespace obsunix::streaming
