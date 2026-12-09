// RTMP(S) publishing through GStreamer: appsrc (AVCC H.264 / raw AAC) ->
// h264parse / aacparse -> flvmux -> rtmp2sink. See README.md.

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <list>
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
  std::call_once(once, [] { gst_init(nullptr, nullptr); });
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

enum class Phase { Connecting, Live, Stopping, Done };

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

  // Detaches from the engine right away (so a later session can attach) and
  // asks the worker to close the connection and report stopped.
  void request_stop() {
    detach_once();
    {
      std::lock_guard l(mu_);
      stop_requested_ = true;
    }
    cv_.notify_all();
  }

  bool finished() const { return finished_.load(); }
  SessionId id() const { return id_; }

  // Engine delivery thread. Never blocks and never calls the core.
  void on_packet(const EncodedPacket& p) override {
    if (closed_.load() || !p.data || p.data->empty()) return;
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
        problem("The audio encoder produced a configuration the stream cannot use");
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
    if (over_bound(src)) {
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
    pushed_.store(true);
  }

  bool over_bound(GstElement* src) const {
    guint64 bytes = 0, time = 0;
    g_object_get(src, "current-level-bytes", &bytes, "current-level-time", &time, nullptr);
    return bytes > options_.max_queued_bytes ||
           time > static_cast<guint64>(std::chrono::nanoseconds(options_.max_queued_duration).count());
  }

  void problem(const char* message) {
    std::lock_guard l(mu_);
    if (!pending_failure_) pending_failure_ = Reason{ErrorKind::OutputFailed, message};
    cv_.notify_all();
  }

  // ---- worker ------------------------------------------------------------------

  bool build() {
    pipeline_.reset(gst_pipeline_new("obsunix-rtmp"));
    auto make = [&](const char* factory, const char* name) {
      GstElement* e = gst_element_factory_make(factory, name);
      if (e) gst_bin_add(GST_BIN(pipeline_.get()), e);
      return e;
    };
    vsrc_ = make("appsrc", "vsrc");
    asrc_ = make("appsrc", "asrc");
    GstElement* vparse = make("h264parse", "vparse");
    GstElement* aparse = make("aacparse", "aparse");
    mux_ = make("flvmux", "mux");
    sink_ = make("rtmp2sink", "sink");
    if (!vsrc_ || !asrc_ || !vparse || !aparse || !mux_ || !sink_) return false;

    for (GstElement* s : {vsrc_, asrc_}) {
      g_object_set(s, "format", GST_FORMAT_TIME, "is-live", TRUE, "block", FALSE, "stream-type", 0,
                   "max-bytes", guint64{0}, nullptr);
    }
    g_object_set(mux_, "streamable", TRUE, nullptr);
    g_object_set(sink_, "scheme", dest_.secure ? 1 : 0, "host", dest_.host.c_str(), "port", static_cast<gint>(dest_.port),
                 "application", dest_.application.c_str(), "stream", key_.c_str(), "sync", FALSE, nullptr);
    if (dest_.secure && options_.accept_untrusted_certificates) {
      g_object_set(sink_, "tls-validation-flags", 0, nullptr);
    }
    return gst_element_link(vsrc_, vparse) && gst_element_link(asrc_, aparse) &&
           gst_element_link(vparse, mux_) && gst_element_link(aparse, mux_) && gst_element_link(mux_, sink_);
  }

  void run() {
    if (!build()) {
      finish_failed(Reason{ErrorKind::Unavailable, "The streaming pipeline could not be created"});
      return;
    }
    bus_.reset(gst_element_get_bus(pipeline_.get()));
    gst_element_set_state(pipeline_.get(), GST_STATE_PLAYING);
    {
      std::lock_guard l(attach_mu_);
      if (!detached_) {
        distributor_.attach(OutputKind::Streaming, *this);
        attached_ = true;
      }
    }

    const auto started = Clock::now();
    auto last_progress = Clock::now();
    guint64 last_out = 0;
    while (true) {
      {
        std::lock_guard l(mu_);
        if (stop_requested_) break;
        if (pending_failure_) {
          const Reason r = *pending_failure_;
          return finish_failed(r);
        }
      }
      if (overflow_.load()) {
        return finish_failed(Reason{ErrorKind::OutputFailed,
                                    "The network cannot keep up with the stream, so it was stopped"});
      }
      if (MessageRef msg{gst_bus_timed_pop_filtered(
              bus_.get(), 50 * GST_MSECOND,
              static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS | GST_MESSAGE_STATE_CHANGED |
                                          GST_MESSAGE_ASYNC_DONE))}) {
        switch (GST_MESSAGE_TYPE(msg.get())) {
          case GST_MESSAGE_ERROR: {
            return finish_failed(classify(msg.get()));
          }
          case GST_MESSAGE_EOS:
            return finish_failed(Reason{ErrorKind::OutputFailed, "The destination closed the connection"});
          default:
            trace(msg.get());
            break;
        }
      }
      poll_progress(started, last_progress, last_out);
      if (failure_from_poll_) return finish_failed(*failure_from_poll_);
    }
    finish_stopped();
  }

  void trace(GstMessage* m) {
    if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_STATE_CHANGED && GST_MESSAGE_SRC(m) == GST_OBJECT(sink_)) {
      GstState o, n, p;
      gst_message_parse_state_changed(m, &o, &n, &p);
      std::fprintf(stderr, "[trace] sink %s -> %s\n", gst_element_state_get_name(o), gst_element_state_get_name(n));
    }
    if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ASYNC_DONE) std::fprintf(stderr, "[trace] async done\n");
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

  void poll_progress(Clock::time_point started, Clock::time_point& last_progress, guint64& last_out) {
    const auto now = Clock::now();
    const guint64 out = out_bytes();
    if (out != last_out) {
      last_out = out;
      last_progress = now;
    }
    if (phase_ == Phase::Connecting) {
      if (pushed_.load() && out > 0 && trace_once_) {
        std::fprintf(stderr, "[trace] out bytes %llu\n", static_cast<unsigned long long>(out));
        trace_once_ = false;
      }
      if (now - started > options_.connect_timeout) {
        failure_from_poll_ = Reason{ErrorKind::OutputFailed, "The destination did not accept the stream in time"};
      }
    }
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
    gchar* dbg = nullptr;
    gst_message_parse_error(msg, &err, &dbg);
    std::string low = err && err->message ? err->message : "";
    std::fprintf(stderr, "[trace] ERROR %s | %s\n", low.c_str(), dbg ? dbg : "");
    for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    g_clear_error(&err);
    g_free(dbg);
    const auto c = classify_text(low);
    return Reason{c.kind, c.message};
  }

  void detach_once() {
    std::lock_guard l(attach_mu_);
    if (detached_) return;
    detached_ = true;
    closed_.store(true);
    if (attached_) distributor_.detach(OutputKind::Streaming);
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
    detach_once();
    teardown();
    r.message = redact(std::move(r.message), key_);
    finished_.store(true);
    events_.failed(id_, std::move(r));
  }

  void finish_stopped() {
    // Orderly close: end the streams so rtmp2sink sends deleteStream.
    if (pushed_.load() && pipeline_) {
      gst_app_src_end_of_stream(GST_APP_SRC(vsrc_));
      gst_app_src_end_of_stream(GST_APP_SRC(asrc_));
      MessageRef m{gst_bus_timed_pop_filtered(
          bus_.get(), std::chrono::duration_cast<std::chrono::nanoseconds>(options_.stop_timeout).count(),
          static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR))};
    }
    teardown();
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
  std::mutex mu_;
  std::condition_variable cv_;
  bool stop_requested_ = false;
  std::optional<Reason> pending_failure_;
  std::optional<Reason> failure_from_poll_;
  std::atomic<bool> overflow_{false};
  std::atomic<bool> finished_{false};
  std::atomic<bool> closed_{false};
  std::atomic<bool> pushed_{false};
  bool trace_once_ = true;

  std::mutex attach_mu_;
  bool attached_ = false;
  bool detached_ = false;

  GstRef<GstElement> pipeline_;
  GstRef<GstBus> bus_;
  GstElement* vsrc_ = nullptr;
  GstElement* asrc_ = nullptr;
  GstElement* mux_ = nullptr;
  GstElement* sink_ = nullptr;
  Phase phase_ = Phase::Connecting;
  bool have_vconfig_ = false;
  bool have_aconfig_ = false;
  std::optional<MediaTime> base_;
};

class RtmpStreaming final : public StreamingAdapter {
 public:
  RtmpStreaming(PacketDistributor& distributor, RtmpOptions options)
      : distributor_(distributor), options_(options) {}

  ~RtmpStreaming() override {
    std::list<std::unique_ptr<Session>> sessions;
    {
      std::lock_guard l(mu_);
      sessions.swap(sessions_);
    }
    // Session destructors request the stop and join; nothing is reported
    // afterwards that the owner of the events would not expect.
  }

  void start(const StreamRequest& request, StreamEvents& events) override {
    if (const auto problem = rtmp_backend_problem()) {
      events.failed(request.session, Reason{ErrorKind::Unavailable, *problem});
      return;
    }
    auto dest = parse_endpoint(request.endpoint);
    if (!dest) {
      events.failed(request.session, Reason{ErrorKind::Rejected, dest.error()});
      return;
    }
    if (const auto bad = check_key(request.key)) {
      events.failed(request.session, Reason{ErrorKind::Rejected, *bad});
      return;
    }
    std::lock_guard l(mu_);
    reap();
    auto session = std::make_unique<Session>(std::move(*dest), request.key, request.session, events,
                                             distributor_, options_);
    session->begin();
    sessions_.push_back(std::move(session));
  }

  void stop(SessionId id) override {
    std::lock_guard l(mu_);
    for (auto& s : sessions_) {
      if (s->id() == id) s->request_stop();
    }
  }

 private:
  void reap() {
    sessions_.remove_if([](const std::unique_ptr<Session>& s) { return s->finished(); });
  }

  PacketDistributor& distributor_;
  RtmpOptions options_;
  std::mutex mu_;
  std::list<std::unique_ptr<Session>> sessions_;
};

}  // namespace

std::unique_ptr<StreamingAdapter> make_rtmp_streaming(PacketDistributor& distributor, RtmpOptions options) {
  return std::make_unique<RtmpStreaming>(distributor, options);
}

}  // namespace obsunix::streaming
