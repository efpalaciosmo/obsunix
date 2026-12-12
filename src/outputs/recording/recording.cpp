#include "obsunix/recording/recording.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <deque>
#include <expected>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace obsunix::recording {
namespace {

namespace fs = std::filesystem;
using Payload = std::shared_ptr<const std::vector<std::byte>>;

constexpr std::uintmax_t kWarnBytes = 512ull << 20;
constexpr std::uintmax_t kReserveBytes = 64ull << 20;  // queue, mux buffers and final index

std::optional<std::uintmax_t> available_bytes(const fs::path& folder) {
  std::error_code ec;
  const auto space = fs::space(folder, ec);
  if (ec || space.capacity == 0 || space.available == std::uintmax_t(-1)) return std::nullopt;
  return space.available;
}

std::once_flag g_gst_once;
bool g_gst_ok = false;
std::string g_gst_error;

bool init_gstreamer(std::string* error) {
  std::call_once(g_gst_once, [] {
    GError* err = nullptr;
    g_gst_ok = gst_init_check(nullptr, nullptr, &err) != FALSE;
    if (!g_gst_ok) {
      g_gst_error = err ? err->message : "GStreamer could not be initialized";
      if (err) g_error_free(err);
    }
  });
  if (!g_gst_ok && error) *error = g_gst_error;
  return g_gst_ok;
}

std::string missing_elements() {
  std::string missing;
  for (const char* name : {"appsrc", "h264parse", "aacparse", "matroskamux", "filesink"}) {
    if (GstElementFactory* f = gst_element_factory_find(name)) {
      gst_object_unref(f);
    } else {
      if (!missing.empty()) missing += ", ";
      missing += name;
    }
  }
  return missing;
}

// ------------------------------------------------------------ file claim ----

Reason reason_for_errno(int e, const fs::path& folder) {
  const std::string where = "\"" + folder.string() + "\"";
  switch (e) {
    case EACCES:
    case EPERM:
      return {ErrorKind::PermissionDenied, "No permission to write in the save folder " + where};
    case ENOENT:
      return {ErrorKind::OutputFailed, "The save folder " + where + " does not exist"};
    case ENOTDIR:
      return {ErrorKind::OutputFailed, "The save location " + where + " is not a folder"};
    case EROFS:
      return {ErrorKind::OutputFailed, "The save folder " + where + " is read-only"};
    case ENOSPC:
    case EDQUOT:
      return {ErrorKind::OutputFailed, "There is no space left in the save folder " + where};
    default:
      return {ErrorKind::OutputFailed,
              "Cannot create a file in the save folder " + where + ": " + std::strerror(e)};
  }
}

// Creates the (empty) recording file with O_EXCL so two recordings never share
// a name, even when started in the same second or from two processes.
std::expected<fs::path, Reason> claim_file(const fs::path& folder, const std::string& prefix,
                                           std::chrono::system_clock::time_point when) {
  struct stat st {};
  if (folder.empty()) {
    return std::unexpected(Reason{ErrorKind::OutputFailed, "No save folder was chosen"});
  }
  if (::stat(folder.c_str(), &st) != 0) return std::unexpected(reason_for_errno(errno, folder));
  if (!S_ISDIR(st.st_mode)) return std::unexpected(reason_for_errno(ENOTDIR, folder));

  const std::time_t t = std::chrono::system_clock::to_time_t(when);
  std::tm local{};
  ::localtime_r(&t, &local);
  char stamp[32];
  std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", &local);

  for (int n = 1; n < 1000; ++n) {
    std::string name = prefix + "-" + stamp;
    if (n > 1) name += "-" + std::to_string(n);
    name += ".mkv";
    const fs::path path = folder / name;
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd >= 0) {
      ::close(fd);
      return path;
    }
    if (errno != EEXIST) return std::unexpected(reason_for_errno(errno, folder));
  }
  return std::unexpected(
      Reason{ErrorKind::OutputFailed, "Too many recordings with the same name in the save folder"});
}

std::uintmax_t size_of(const fs::path& path) {
  std::error_code ec;
  const auto size = fs::file_size(path, ec);
  return ec ? 0 : size;
}

// ----------------------------------------------------------- AAC config ----

// AudioSpecificConfig: 5 bits object type, 4 bits sampling index (or 24 bits
// explicit rate), 4 bits channel configuration.
struct AudioParams {
  int rate = 48000;
  int channels = 2;
};

AudioParams parse_audio_specific_config(const std::vector<std::byte>& cfg) {
  static constexpr int rates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                  22050, 16000, 12000, 11025, 8000,  7350};
  AudioParams out;
  if (cfg.size() < 2) return out;
  const auto b0 = std::to_integer<unsigned>(cfg[0]);
  const auto b1 = std::to_integer<unsigned>(cfg[1]);
  const unsigned index = ((b0 & 0x07u) << 1) | (b1 >> 7);
  if (index < std::size(rates)) out.rate = rates[index];
  const unsigned channel_config = (b1 >> 3) & 0x0Fu;
  if (channel_config >= 1 && channel_config <= 6) out.channels = static_cast<int>(channel_config);
  if (channel_config == 7) out.channels = 8;
  return out;
}

// ---------------------------------------------------------------- session ----

struct Item {
  EncodedPacket packet;
};

// One recording: its file, its writer thread, its queue and its GStreamer
// pipeline. Everything blocking happens on the writer thread; on_packet() only
// queues.
class Session final : public PacketSink {
 public:
  Session(SessionId id, fs::path folder, PacketDistributor& distributor, RecordingEvents& events,
          const RecordingOptions& options)
      : id_(id),
        folder_(std::move(folder)),
        distributor_(distributor),
        options_(options),
        events_(&events) {}

  ~Session() override { join(); }

  void begin() {
    attached_ = true;
    distributor_.attach(OutputKind::Recording, *this);
    thread_ = std::thread([this] { run(); });
  }

  // Intake stops now; the writer drains what it has, finalizes, and reports.
  // Returns after the distributor can no longer call on_packet().
  void request_stop() {
    {
      std::lock_guard lock(mu_);
      stop_ = true;
      closed_ = true;
    }
    cv_.notify_all();
    detach_once();
  }

  // After this the session reports nothing (the core may be gone).
  void silence() {
    std::lock_guard lock(events_mu_);
    events_ = nullptr;
  }

  void join() {
    if (thread_.joinable()) thread_.join();
  }

  bool finished() const { return finished_.load(); }

  // PacketSink. Never blocks beyond a short lock.
  void on_packet(const EncodedPacket& packet) override {
    if (!packet.data || packet.data->empty()) return;
    const std::size_t bytes = packet.data->size();
    {
      std::lock_guard lock(mu_);
      if (closed_) return;
      if (inflight_.load() + bytes > options_.queue_limit_bytes) {
        overflow_ = true;
        closed_ = true;
      } else {
        inflight_ += bytes;
        queue_.push_back(Item{packet});
      }
    }
    cv_.notify_one();
  }

 private:
  // ---- reporting ----
  void report_started() {
    std::lock_guard lock(events_mu_);
    if (events_) events_->started(id_);
  }
  void report_saved() {
    std::lock_guard lock(events_mu_);
    if (events_) events_->saved(id_, path_);
  }
  void report_failed(Reason reason, std::optional<fs::path> partial) {
    std::lock_guard lock(events_mu_);
    if (events_) events_->failed(id_, std::move(reason), std::move(partial));
  }

  void detach_once() {
    if (attached_.exchange(false)) distributor_.detach(OutputKind::Recording);
  }

  void set_error(std::string text) {
    {
      std::lock_guard lock(mu_);
      if (error_.empty()) error_ = std::move(text);
    }
    cv_.notify_all();
  }

  // ---- the writer thread ----
  bool space_critical() {
    const auto bytes = options_.available_bytes ? options_.available_bytes(folder_) : available_bytes(folder_);
    if (!bytes) return false;  // some portal mounts do not expose free space
    if (options_.low_space) options_.low_space(id_, *bytes <= kWarnBytes);
    return *bytes <= kReserveBytes;
  }

  void run() {
    if (space_critical()) {
      detach_once();
      report_failed({ErrorKind::OutputFailed, "Low disk space. Recording needs more than 64 MiB free."},
                    std::nullopt);
      finished_ = true;
      return;
    }
    auto claimed = claim_file(folder_, options_.file_prefix,
                              options_.clock ? options_.clock() : std::chrono::system_clock::now());
    if (!claimed) {
      detach_once();
      report_failed(claimed.error(), std::nullopt);
      finished_ = true;
      return;
    }
    path_ = *claimed;
    report_started();
    if (const auto missing = missing_elements(); !missing.empty()) {
      detach_once();
      std::error_code ec;
      fs::remove(path_, ec);
      report_failed({ErrorKind::Unavailable,
                     "Recording needs GStreamer elements that are not installed: " + missing},
                    std::nullopt);
      finished_ = true;
      return;
    }

    const auto deadline = std::chrono::steady_clock::now() + options_.first_packet_timeout;
    auto check_at = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    for (;;) {
      std::deque<Item> batch;
      bool timed_out = false;
      {
        std::unique_lock lock(mu_);
        const auto ready = [&] { return !queue_.empty() || stop_ || overflow_ || !error_.empty(); };
        if (built_) {
          cv_.wait_until(lock, check_at, ready);
        } else if (!cv_.wait_until(lock, deadline, ready)) {
          timed_out = true;
        }
        batch.swap(queue_);
      }
      for (Item& item : batch) handle(item);

      if (built_ && std::chrono::steady_clock::now() >= check_at) {
        if (space_critical()) {
          low_space_stop_ = true;
          request_stop();  // drain the accepted packets, then write the index
        }
        check_at = std::chrono::steady_clock::now() + std::chrono::seconds(1);
      }

      std::lock_guard lock(mu_);
      if (!error_.empty()) break;
      if (timed_out) {
        timeout_ = true;
        break;
      }
      if ((stop_ || overflow_) && queue_.empty()) break;
    }
    finish();
  }

  void handle(Item& item) {
    const EncodedPacket& p = item.packet;
    const std::size_t bytes = p.data->size();
    if (p.codec_config) {
      (p.track == TrackKind::Video ? video_config_ : audio_config_) = p.data;
      inflight_ -= bytes;
      return;
    }
    if (!built_) {
      pending_.push_back(std::move(item));
      try_build();
      return;
    }
    push(item);
  }

  // The pipeline needs both configurations (for the container's track headers)
  // and the first video keyframe (the time origin).
  void try_build() {
    if (pipeline_ || !video_config_ || !audio_config_) return;
    for (const Item& it : pending_) {
      if (it.packet.track == TrackKind::Video && it.packet.keyframe) {
        base_ = it.packet.pts;
        break;
      }
    }
    if (!base_) return;
    if (std::string error = build_pipeline(); !error.empty()) {
      set_error(std::move(error));
      return;
    }
    built_ = true;
    std::vector<Item> pending;
    pending.swap(pending_);
    for (Item& it : pending) push(it);
  }

  void discard(const Item& item) { inflight_ -= item.packet.data->size(); }

  void push(Item& item) {
    const EncodedPacket& p = item.packet;
    const bool video = p.track == TrackKind::Video;
    if (video && !video_started_) {
      if (!p.keyframe) return discard(item);
      video_started_ = true;
    }
    auto rebase = [&](MediaTime t) { return t - *base_; };
    if (!video && rebase(p.pts) < MediaTime::zero()) return discard(item);  // before the keyframe
    const auto pts = std::max(rebase(p.pts), MediaTime::zero());
    const auto dts = std::max(rebase(p.dts), MediaTime::zero());

    const std::size_t size = p.data->size();
    auto* holder = new Payload(p.data);
    GstMemory* memory = gst_memory_new_wrapped(
        GST_MEMORY_FLAG_READONLY, const_cast<std::byte*>((*holder)->data()), size, 0, size, holder,
        [](gpointer data) { delete static_cast<Payload*>(data); });
    GstBuffer* buffer = gst_buffer_new();
    gst_buffer_append_memory(buffer, memory);
    GST_BUFFER_PTS(buffer) = static_cast<GstClockTime>(pts.count());
    GST_BUFFER_DTS(buffer) = static_cast<GstClockTime>(dts.count());
    if (p.duration > MediaTime::zero()) {
      GST_BUFFER_DURATION(buffer) = static_cast<GstClockTime>(p.duration.count());
    }
    if (video && !p.keyframe) GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);

    const GstFlowReturn flow = gst_app_src_push_buffer(GST_APP_SRC(video ? video_src_ : audio_src_), buffer);
    if (flow != GST_FLOW_OK && flow != GST_FLOW_FLUSHING) {
      set_error(std::string("The muxer stopped accepting data (") + gst_flow_get_name(flow) + ")");
    }
  }

  // ---- GStreamer ----
  static GstPadProbeReturn on_consumed(GstPad*, GstPadProbeInfo* info, gpointer self) {
    if (GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info)) {
      static_cast<Session*>(self)->inflight_ -= gst_buffer_get_size(buffer);
    }
    return GST_PAD_PROBE_OK;
  }

  static GstPadProbeReturn on_write(GstPad*, GstPadProbeInfo*, gpointer self) {
    static_cast<Session*>(self)->options_.before_write();
    return GST_PAD_PROBE_OK;
  }

  static GstBusSyncReply on_bus(GstBus*, GstMessage* message, gpointer self) {
    auto* session = static_cast<Session*>(self);
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
      GError* err = nullptr;
      gchar* debug = nullptr;
      gst_message_parse_error(message, &err, &debug);
      std::string text = err ? err->message : "unknown error";
      if (debug) {
        const char* system = std::strstr(debug, "system error: ");
        if (system) text += std::string(" (") + (system + 14) + ")";
      }
      if (err) g_error_free(err);
      g_free(debug);
      session->set_error("Writing the recording failed: " + text);
    } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS &&
               GST_MESSAGE_SRC(message) == GST_OBJECT(session->pipeline_)) {
      {
        std::lock_guard lock(session->mu_);
        session->eos_ = true;
      }
      session->cv_.notify_all();
    }
    gst_message_unref(message);
    return GST_BUS_DROP;
  }

  static GstBuffer* config_buffer(const std::vector<std::byte>& data) {
    return gst_buffer_new_memdup(data.data(), data.size());
  }

  // Returns an error text, or empty on success.
  std::string build_pipeline() {
    pipeline_ = gst_pipeline_new("recording");
    if (!pipeline_) return "The recording pipeline could not be created";
    video_src_ = gst_element_factory_make("appsrc", "video-src");
    audio_src_ = gst_element_factory_make("appsrc", "audio-src");
    GstElement* video_parse = gst_element_factory_make("h264parse", nullptr);
    GstElement* audio_parse = gst_element_factory_make("aacparse", nullptr);
    GstElement* mux = gst_element_factory_make("matroskamux", nullptr);
    GstElement* sink = gst_element_factory_make("filesink", nullptr);
    if (!video_src_ || !audio_src_ || !video_parse || !audio_parse || !mux || !sink) {
      for (auto* element : {video_src_, audio_src_, video_parse, audio_parse, mux, sink}) {
        if (element) gst_object_unref(element);
      }
      video_src_ = audio_src_ = nullptr;
      return "A GStreamer element needed for recording could not be created";
    }

    GstBuffer* video_cfg = config_buffer(*video_config_);
    GstCaps* video_caps =
        gst_caps_new_simple("video/x-h264", "stream-format", G_TYPE_STRING, "avc", "alignment",
                            G_TYPE_STRING, "au", "codec_data", GST_TYPE_BUFFER, video_cfg, nullptr);
    gst_buffer_unref(video_cfg);
    const AudioParams audio = parse_audio_specific_config(*audio_config_);
    GstBuffer* audio_cfg = config_buffer(*audio_config_);
    GstCaps* audio_caps = gst_caps_new_simple(
        "audio/mpeg", "mpegversion", G_TYPE_INT, 4, "stream-format", G_TYPE_STRING, "raw", "framed",
        G_TYPE_BOOLEAN, TRUE, "rate", G_TYPE_INT, audio.rate, "channels", G_TYPE_INT, audio.channels,
        "codec_data", GST_TYPE_BUFFER, audio_cfg, nullptr);
    gst_buffer_unref(audio_cfg);

    for (GstElement* src : {video_src_, audio_src_}) {
      g_object_set(src, "format", GST_FORMAT_TIME, "is-live", FALSE, "block", FALSE, "max-bytes",
                   static_cast<guint64>(0), "stream-type", GST_APP_STREAM_TYPE_STREAM, nullptr);
    }
    g_object_set(video_src_, "caps", video_caps, nullptr);
    g_object_set(audio_src_, "caps", audio_caps, nullptr);
    gst_caps_unref(video_caps);
    gst_caps_unref(audio_caps);
    g_object_set(mux, "writing-app", "OBSUnix", nullptr);
    // Avoid an extra user-space buffer so write errors reach the session
    // while it is still recording. The OS can still cache disk writes.
    gst_util_set_object_arg(G_OBJECT(sink), "buffer-mode", "unbuffered");
    // The file is written as fast as the disk takes it, not at playback speed.
    g_object_set(sink, "location", path_.c_str(), "sync", FALSE, "async", FALSE, nullptr);

    gst_bin_add_many(GST_BIN(pipeline_), video_src_, video_parse, audio_src_, audio_parse, mux, sink,
                     nullptr);
    if (!gst_element_link_many(video_src_, video_parse, mux, sink, nullptr) ||
        !gst_element_link_many(audio_src_, audio_parse, mux, nullptr)) {
      return "The recording pipeline could not be linked (unsupported codec parameters)";
    }

    for (GstElement* src : {video_src_, audio_src_}) {
      GstPad* pad = gst_element_get_static_pad(src, "src");
      gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, on_consumed, this, nullptr);
      gst_object_unref(pad);
    }
    if (options_.before_write) {
      GstPad* pad = gst_element_get_static_pad(sink, "sink");
      gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
                        on_write, this, nullptr);
      gst_object_unref(pad);
    }

    GstBus* bus = gst_element_get_bus(pipeline_);
    gst_bus_set_sync_handler(bus, on_bus, this, nullptr);
    gst_object_unref(bus);

    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
      std::lock_guard lock(mu_);
      return error_.empty() ? "The recording file could not be opened for writing" : error_;
    }
    return {};
  }

  void teardown() {
    if (!pipeline_) return;
    gst_element_set_state(pipeline_, GST_STATE_NULL);  // closes the file
    GstBus* bus = gst_element_get_bus(pipeline_);
    gst_bus_set_sync_handler(bus, nullptr, nullptr, nullptr);
    gst_object_unref(bus);
    gst_object_unref(pipeline_);
    pipeline_ = nullptr;
    video_src_ = audio_src_ = nullptr;
  }

  // Finishes the file (when there is one worth finishing), detaches, reports.
  void finish() {
    std::string error;
    bool overflow = false, timeout = false;
    {
      std::lock_guard lock(mu_);
      error = error_;
      overflow = overflow_;
      timeout = timeout_;
    }

    bool finalize_failed = false;
    if (built_ && error.empty()) {
      gst_app_src_end_of_stream(GST_APP_SRC(video_src_));
      gst_app_src_end_of_stream(GST_APP_SRC(audio_src_));
      std::unique_lock lock(mu_);
      const bool done = cv_.wait_for(lock, options_.finalize_timeout,
                                     [&] { return eos_ || !error_.empty(); });
      finalize_failed = !done || !eos_;
    }
    if (pipeline_) {
      teardown();
      std::lock_guard lock(mu_);
      if (!error_.empty()) error = error_;
    }
    detach_once();

    // Nothing was ever written: no file is left behind and nothing is "partial".
    if (!built_) {
      std::error_code ec;
      fs::remove(path_, ec);
      std::string why;
      if (!error.empty()) {
        why = error;
      } else if (timeout) {
        why = "No audio or video arrived from the encoder, so nothing was recorded";
      } else {
        why = "The recording was stopped before any audio or video arrived";
      }
      report_failed({ErrorKind::OutputFailed, std::move(why)}, std::nullopt);
      finished_ = true;
      return;
    }

    std::optional<Reason> failure;
    if (!error.empty()) {
      failure = Reason{ErrorKind::OutputFailed, error};
    } else if (overflow) {
      failure = Reason{ErrorKind::OutputFailed,
                       "The disk could not keep up with the recording; it was stopped and the file "
                       "was closed at that point"};
    } else if (finalize_failed) {
      failure = Reason{ErrorKind::OutputFailed, "The recording file could not be finished in time"};
    } else if (size_of(path_) == 0) {
      failure = Reason{ErrorKind::OutputFailed, "The recording file is empty"};
    } else if (low_space_stop_) {
      failure = Reason{ErrorKind::OutputFailed, "Low disk space. Recording stopped early and was finalized."};
    }

    if (!failure) {
      report_saved();
    } else if (size_of(path_) > 0) {
      report_failed(std::move(*failure), path_);
    } else {
      std::error_code ec;
      fs::remove(path_, ec);
      report_failed(std::move(*failure), std::nullopt);
    }
    finished_ = true;
  }

  const SessionId id_;
  const fs::path folder_;
  PacketDistributor& distributor_;
  const RecordingOptions options_;

  std::mutex events_mu_;
  RecordingEvents* events_;

  std::atomic<bool> attached_{false};
  std::atomic<bool> finished_{false};
  std::thread thread_;

  // Intake side: guarded by mu_.
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Item> queue_;
  bool closed_ = false;   // no more packets are accepted
  bool stop_ = false;
  bool overflow_ = false;
  bool timeout_ = false;
  bool eos_ = false;
  std::string error_;
  std::atomic<std::size_t> inflight_{0};  // queued, pending, or inside the pipeline's appsrc

  // Writer thread only.
  fs::path path_;
  bool built_ = false;
  bool low_space_stop_ = false;
  bool video_started_ = false;
  std::optional<MediaTime> base_;
  Payload video_config_, audio_config_;
  std::vector<Item> pending_;  // media waiting for the pipeline
  GstElement* pipeline_ = nullptr;
  GstElement* video_src_ = nullptr;
  GstElement* audio_src_ = nullptr;
};

// Remux the complete packets before a truncated tail. Both branches must
// actually deliver media: EOS and a nonempty Matroska header alone are not
// evidence of a usable recording.
std::string remux(const fs::path& input, const fs::path& output, std::stop_token stop) {
  GError* error = nullptr;
  GstElement* pipeline = gst_parse_launch(
      "filesrc name=input ! matroskademux name=d "
      "d.video_0 ! queue ! h264parse name=video ! m.video_0 "
      "d.audio_0 ! queue ! aacparse name=audio ! m.audio_0 "
      "matroskamux name=m writing-app=OBSUnix ! filesink name=output sync=false",
      &error);
  if (error || !pipeline) {
    if (pipeline) gst_object_unref(pipeline);
    g_clear_error(&error);
    return "Recovery needs the GStreamer Matroska, H.264 and AAC plugins.";
  }
  auto element = [&](const char* name) { return gst_bin_get_by_name(GST_BIN(pipeline), name); };
  auto* src = element("input");
  auto* sink = element("output");
  g_object_set(src, "location", input.c_str(), nullptr);
  g_object_set(sink, "location", output.c_str(), nullptr);
  gst_object_unref(src);
  gst_object_unref(sink);

  std::atomic<bool> keyframe{false}, audio{false};
  auto watch = [&](const char* name, std::atomic<bool>& seen) {
    auto* parser = element(name);
    auto* pad = gst_element_get_static_pad(parser, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER,
        [](GstPad*, GstPadProbeInfo* info, gpointer data) {
          if (GST_BUFFER_FLAG_IS_SET(GST_PAD_PROBE_INFO_BUFFER(info), GST_BUFFER_FLAG_DELTA_UNIT))
            return GST_PAD_PROBE_OK;
          static_cast<std::atomic<bool>*>(data)->store(true);
          return GST_PAD_PROBE_REMOVE;
        }, &seen, nullptr);
    gst_object_unref(pad);
    gst_object_unref(parser);
  };
  watch("video", keyframe);
  watch("audio", audio);
  auto* bus = gst_element_get_bus(pipeline);
  std::string failure = "No recoverable H.264 video and AAC audio were found.";
  if (gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
    auto progress = std::chrono::steady_clock::now();
    std::uintmax_t written = 0;
    while (!stop.stop_requested()) {
      auto* msg = gst_bus_timed_pop_filtered(bus, 250 * GST_MSECOND,
          static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
      if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
          gst_message_parse_error(msg, &error, nullptr);
          if (error) failure = error->message;
          g_clear_error(&error);
        } else if (keyframe && audio) {
          failure.clear();
        }
        gst_message_unref(msg);
        break;
      }
      // A missing track can leave an unlinked mux pad waiting forever.
      const auto size = size_of(output);
      if (size != written) progress = std::chrono::steady_clock::now();
      written = size;
      if (std::chrono::steady_clock::now() - progress > std::chrono::seconds(10)) break;
    }
  }
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(bus);
  gst_object_unref(pipeline);
  return stop.stop_requested() ? "Recovery canceled." : failure;
}

// ---------------------------------------------------------------- adapter ----

class MatroskaRecording final : public RecordingAdapter {
 public:
  MatroskaRecording(PacketDistributor& distributor, RecordingOptions options)
      : distributor_(distributor), options_(std::move(options)) {}

  ~MatroskaRecording() override {
    std::map<std::uint64_t, std::shared_ptr<Session>> sessions;
    {
      std::lock_guard lock(mu_);
      sessions.swap(sessions_);
    }
    // Shutdown: finalize what is running and report nothing (the core may be gone).
    for (auto& [id, session] : sessions) session->silence();
    for (auto& [id, session] : sessions) session->request_stop();
    for (auto& [id, session] : sessions) session->join();
  }

  void start(const RecordingRequest& request, RecordingEvents& events) override {
    auto session = std::make_shared<Session>(request.session, request.location, distributor_, events, options_);
    {
      std::lock_guard lock(mu_);
      reap_locked();
      sessions_[request.session.value] = session;
    }
    session->begin();
  }

  void stop(SessionId session) override {
    std::shared_ptr<Session> found;
    {
      std::lock_guard lock(mu_);
      if (const auto it = sessions_.find(session.value); it != sessions_.end()) found = it->second;
    }
    if (found) found->request_stop();
  }

 private:
  void reap_locked() {
    for (auto it = sessions_.begin(); it != sessions_.end();) {
      if (it->second->finished()) {
        it->second->join();
        it = sessions_.erase(it);
      } else {
        ++it;
      }
    }
  }

  PacketDistributor& distributor_;
  const RecordingOptions options_;
  std::mutex mu_;
  std::map<std::uint64_t, std::shared_ptr<Session>> sessions_;
};

}  // namespace

std::expected<fs::path, std::string> recover_file(const fs::path& input, const fs::path& folder,
                                                  std::stop_token stop) {
  std::error_code ec;
  if (!fs::is_regular_file(input, ec) || !size_of(input))
    return std::unexpected("Choose a nonempty OBSUnix recording.");
  if (const auto free = available_bytes(folder);
      free && (*free <= kReserveBytes || size_of(input) > *free - kReserveBytes))
    return std::unexpected("Not enough space for a recovered copy. Choose another save folder.");
  std::string error;
  if (!init_gstreamer(&error)) return std::unexpected(error);
  auto path = claim_file(folder, "OBSUnix-Recovered", std::chrono::system_clock::now());
  if (!path) return std::unexpected(path.error().message);
  error = remux(input, *path, stop);
  if (!error.empty() || !size_of(*path)) {
    fs::remove(*path, ec);
    return std::unexpected(error.empty() ? "The recovered file was empty." : error);
  }
  return *path;
}

std::string check_support() {
  std::string error;
  if (!init_gstreamer(&error)) return error;
  const auto missing = missing_elements();
  return missing.empty() ? std::string{} : "Missing GStreamer elements: " + missing;
}

std::unique_ptr<RecordingAdapter> make_recording(PacketDistributor& distributor,
                                                 RecordingOptions options, std::string* error) {
  if (!init_gstreamer(error)) return nullptr;
  return std::make_unique<MatroskaRecording>(distributor, std::move(options));
}

}  // namespace obsunix::recording
