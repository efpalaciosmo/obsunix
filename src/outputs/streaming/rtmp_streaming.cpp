// RTMP(S) publishing through GStreamer: appsrc (AVCC H.264 / raw AAC) ->
// h264parse / aacparse -> flvmux -> rtmp2sink. See README.md.

#include <gio/gio.h>
#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasesink.h>
#include <gst/gst.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <mutex>
#include <thread>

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

// What a failure of the backend says to the user. The backend's own text is
// never shown: it can quote the stream name, which is the key.
struct Classified {
  ErrorKind kind;
  std::string message;
};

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

class Session final : public PacketSink {
 public:
  Session(Destination dest, std::string key, SessionId id, StreamEvents& events,
          PacketDistributor& distributor, RtmpOptions options)
      : dest_(std::move(dest)),
        key_(std::move(key)),
        id_(id),
        events_(events),
        distributor_(distributor),
        options_(options) {}

  ~Session() override {
    request_stop();
    if (worker_.joinable()) worker_.join();
  }

  void begin() { worker_ = std::thread([this] { run(); }); }

  // The worker detaches and closes the connection. Stop stays asynchronous,
  // including when a packet callback or a network operation is in progress.
  void request_stop() { stop_requested_.store(true); }

  bool finished() const { return finished_.load(); }
  SessionId id() const { return id_; }

  // Engine delivery thread. Never blocks and never calls the core.
  void on_packet(const EncodedPacket& p) override {
    if (stop_requested_.load() || !p.data || p.data->empty()) return;
    if (p.codec_config) {
      on_config(p);
    } else {
      on_media(p);
    }
  }

 private:
  // ---- packet intake ---------------------------------------------------------

  void on_config(const EncodedPacket& p) {
    const bool video = p.track == TrackKind::Video;
    GstElement* src = video ? vsrc_ : asrc_;
    if (!src || (video ? have_vconfig_ : have_aconfig_)) return;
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

  // ---- worker ------------------------------------------------------------------

  bool build() {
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
                 "application", dest_.application.c_str(), "stream", key_.c_str(), "sync", FALSE, nullptr);
    if (dest_.secure && options_.accept_untrusted_certificates) {
      g_object_set(sink_, "tls-validation-flags", 0, nullptr);
    }
    return gst_element_link(vsrc_, vparse) && gst_element_link(asrc_, aparse) &&
           gst_element_link(vparse, mux) && gst_element_link(aparse, mux) && gst_element_link(mux, sink_);
  }

  void run() {
    if (stop_requested_.load()) return finish_stopped();
    if (!build()) {
      return finish_failed(Reason{ErrorKind::Unavailable, "The streaming pipeline could not be created"});
    }
    bus_.reset(gst_element_get_bus(pipeline_.get()));
    if (gst_element_set_state(pipeline_.get(), GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
      return finish_failed(Reason{ErrorKind::OutputFailed, "The streaming pipeline could not start"});
    }
    if (stop_requested_.load()) return finish_stopped();
    distributor_.attach(OutputKind::Streaming, *this);
    attached_ = true;

    const auto started = Clock::now();
    auto last_progress = started;
    guint64 last_out = 0;
    while (!stop_requested_.load()) {
      if (bad_audio_config_.load()) {
        return finish_failed(Reason{ErrorKind::OutputFailed,
                                    "The audio encoder produced a configuration the stream cannot use"});
      }
      if (overflow_.load()) {
        return finish_failed(Reason{ErrorKind::OutputFailed,
                                    "The network cannot keep up with the stream, so it was stopped"});
      }
      if (MessageRef msg{gst_bus_timed_pop_filtered(
              bus_.get(), 50 * GST_MSECOND, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))}) {
        if (stop_requested_.load()) break;
        if (GST_MESSAGE_TYPE(msg.get()) == GST_MESSAGE_ERROR) return finish_failed(classify(msg.get()));
        return finish_failed(Reason{ErrorKind::OutputFailed, "The destination closed the connection"});
      }
      if (stop_requested_.load()) break;
      if (auto failure = poll_progress(started, last_progress, last_out)) {
        return finish_failed(std::move(*failure));
      }
    }
    finish_stopped();
  }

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

  std::optional<Reason> poll_progress(Clock::time_point started, Clock::time_point& last_progress,
                                      guint64& last_out) {
    const auto now = Clock::now();
    const guint64 out = out_bytes();
    if (out > last_out) {
      // rtmp2sink exposes connection stats only after publish is acknowledged.
      // Require traffic to keep advancing after media started entering the mux.
      if (!live_ && last_out > 0 && rendered_buffers() > 0) {
        live_ = true;
        events_.live(id_);
      }
      last_out = out;
      last_progress = now;
    }
    if (!live_ && now - started >= options_.connect_timeout) {
      return Reason{ErrorKind::OutputFailed, "The destination did not accept the stream in time"};
    }
    if (live_ && now - last_progress >= options_.stall_timeout &&
        (gst_app_src_get_current_level_bytes(GST_APP_SRC(vsrc_)) != 0 ||
         gst_app_src_get_current_level_bytes(GST_APP_SRC(asrc_)) != 0)) {
      return Reason{ErrorKind::OutputFailed, "The connection stopped sending media"};
    }
    return std::nullopt;
  }

  Classified classify_text(const std::string& low) const {
    if (low.find("certificate") != std::string::npos || low.find("tls") != std::string::npos) {
      return {ErrorKind::OutputFailed, "The secure connection to " + dest_.host + " could not be established (TLS or certificate problem)"};
    }
    if (low.find("refused") != std::string::npos) return {ErrorKind::OutputFailed, "Connection refused by " + dest_.host};
    return {ErrorKind::OutputFailed, "The stream to " + dest_.host + " failed"};
  }

  Reason classify(GstMessage* msg) {
    GError* err = nullptr;
    gst_message_parse_error(msg, &err, nullptr);
    std::string low = err && err->message ? err->message : "";
    for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    g_clear_error(&err);
    const auto c = classify_text(low);
    return Reason{c.kind, c.message};
  }

  void detach() {
    if (!attached_) return;
    distributor_.detach(OutputKind::Streaming);
    attached_ = false;
  }

  void teardown() {
    if (pipeline_) {
      gst_element_set_state(pipeline_.get(), GST_STATE_NULL);
      pipeline_.reset();
    }
    bus_.reset();
  }

  void finish_failed(Reason r) {
    if (stop_requested_.load()) return finish_stopped();
    detach();
    teardown();
    r.message = redact(std::move(r.message), key_);
    key_.clear();
    finished_.store(true);
    events_.failed(id_, std::move(r));
  }

  void finish_stopped() {
    detach();
    // An established destination can receive the orderly close commands.
    // During connection, NULL cancels the pending work without waiting for EOS.
    if (live_ && pipeline_) {
      gst_app_src_end_of_stream(GST_APP_SRC(vsrc_));
      gst_app_src_end_of_stream(GST_APP_SRC(asrc_));
      MessageRef m{gst_bus_timed_pop_filtered(
          bus_.get(), std::chrono::duration_cast<std::chrono::nanoseconds>(options_.stop_timeout).count(),
          static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR))};
    }
    teardown();
    key_.clear();
    finished_.store(true);
    events_.stopped(id_);
  }

  Destination dest_;
  std::string key_;
  SessionId id_;
  StreamEvents& events_;
  PacketDistributor& distributor_;
  RtmpOptions options_;

  std::thread worker_;
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> overflow_{false};
  std::atomic<bool> bad_audio_config_{false};
  std::atomic<bool> finished_{false};
  bool attached_ = false;
  bool live_ = false;

  GstRef<GstElement> pipeline_;
  GstRef<GstBus> bus_;
  GstElement* vsrc_ = nullptr;
  GstElement* asrc_ = nullptr;
  GstElement* sink_ = nullptr;
  bool have_vconfig_ = false;
  bool have_aconfig_ = false;
  std::optional<MediaTime> base_;
};

class RtmpStreaming final : public StreamingAdapter {
 public:
  RtmpStreaming(PacketDistributor& distributor, RtmpOptions options)
      : distributor_(distributor), options_(options) {}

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
    if (session_ && !session_->finished()) {
      events.failed(request.session, Reason{ErrorKind::Rejected, "Stop the existing stream before starting another"});
      return;
    }
    session_ = std::make_unique<Session>(std::move(*dest), request.key, request.session, events,
                                         distributor_, options_);
    session_->begin();
  }

  void stop(SessionId id) override {
    if (session_ && session_->id() == id) session_->request_stop();
  }

 private:
  PacketDistributor& distributor_;
  RtmpOptions options_;
  std::unique_ptr<Session> session_;
};

}  // namespace

std::unique_ptr<StreamingAdapter> make_rtmp_streaming(PacketDistributor& distributor, RtmpOptions options) {
  return std::make_unique<RtmpStreaming>(distributor, options);
}

}  // namespace obsunix::streaming
