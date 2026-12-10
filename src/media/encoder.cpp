#include "encoder.hpp"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video-event.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <sstream>

namespace obsunix::media {

namespace {

constexpr std::array<const char*, 2> kSoftwareVideo = {"x264enc", "openh264enc"};
constexpr std::array<const char*, 2> kHardwareVideo = {"vah264enc", "nvh264enc"};
constexpr std::array<const char*, 3> kAudio = {"avenc_aac", "fdkaacenc", "voaacenc"};

bool element_exists(const char* name) {
  GstElementFactory* f = gst_element_factory_find(name);
  if (!f) return false;
  gst_object_unref(f);
  return true;
}

std::string video_encoder_description(const std::string& element, const EncoderConfig& c) {
  std::ostringstream s;
  s << element << " name=venc";
  if (element == "x264enc") {
    s << " bitrate=" << c.video_bitrate_kbps << " key-int-max=" << c.keyframe_interval_frames
      << " bframes=0 tune=zerolatency speed-preset=veryfast byte-stream=false";
  } else if (element == "openh264enc") {
    s << " bitrate=" << c.video_bitrate_kbps * 1000u << " gop-size=" << c.keyframe_interval_frames
      << " rate-control=bitrate enable-frame-skip=false";
  } else if (element == "vah264enc") {
    s << " bitrate=" << c.video_bitrate_kbps << " key-int-max=" << c.keyframe_interval_frames
      << " b-frames=0";
  } else if (element == "nvh264enc") {  // not yet evaluated on hardware
    s << " bitrate=" << c.video_bitrate_kbps << " gop-size=" << c.keyframe_interval_frames
      << " bframes=0 zerolatency=true";
  }
  return s.str();
}

std::string audio_encoder_description(const std::string& element, const EncoderConfig& c) {
  std::ostringstream s;
  s << element << " name=aenc bitrate=" << c.audio_bitrate_kbps * 1000u;
  return s.str();
}

MediaTime to_media(GstClockTime t) { return MediaTime(static_cast<std::int64_t>(t)); }

GstClockTime to_gst(MediaTime t) {
  return t.count() < 0 ? 0 : static_cast<GstClockTime>(t.count());
}

}  // namespace

std::expected<void, Reason> ensure_gstreamer() {
  static std::once_flag once;
  static bool ok = false;
  static std::string message;
  std::call_once(once, [] {
    GError* err = nullptr;
    ok = gst_init_check(nullptr, nullptr, &err);
    if (!ok) {
      message = err ? err->message : "GStreamer initialization failed";
      if (err) g_error_free(err);
    }
  });
  if (!ok) return std::unexpected(Reason{ErrorKind::Unavailable, message});
  return {};
}

std::vector<std::string> installed_video_encoders() {
  std::vector<std::string> out;
  if (!ensure_gstreamer()) return out;
  for (const char* n : kSoftwareVideo) if (element_exists(n)) out.emplace_back(n);
  for (const char* n : kHardwareVideo) if (element_exists(n)) out.emplace_back(n);
  return out;
}

std::vector<std::string> installed_audio_encoders() {
  std::vector<std::string> out;
  if (!ensure_gstreamer()) return out;
  for (const char* n : kAudio) if (element_exists(n)) out.emplace_back(n);
  return out;
}

std::expected<EncoderInfo, Reason> select_encoders(const std::string& video_override,
                                                   const std::string& audio_override) {
  if (auto g = ensure_gstreamer(); !g) return std::unexpected(g.error());
  EncoderInfo info;

  if (!video_override.empty()) {
    if (!element_exists(video_override.c_str()))
      return std::unexpected(Reason{ErrorKind::Unavailable, "video encoder '" + video_override + "' is not installed"});
    info.video_element = video_override;
    info.hardware = std::find(kHardwareVideo.begin(), kHardwareVideo.end(), video_override) != kHardwareVideo.end();
  } else {
    for (const char* n : kSoftwareVideo) {
      if (element_exists(n)) { info.video_element = n; break; }
    }
    if (info.video_element.empty())
      return std::unexpected(Reason{ErrorKind::Unavailable, "no software H.264 encoder (x264enc or openh264enc) is installed"});
  }

  if (!audio_override.empty()) {
    if (!element_exists(audio_override.c_str()))
      return std::unexpected(Reason{ErrorKind::Unavailable, "audio encoder '" + audio_override + "' is not installed"});
    info.audio_element = audio_override;
  } else {
    for (const char* n : kAudio) {
      if (element_exists(n)) { info.audio_element = n; break; }
    }
    if (info.audio_element.empty())
      return std::unexpected(Reason{ErrorKind::Unavailable, "no AAC encoder (avenc_aac, fdkaacenc or voaacenc) is installed"});
  }
  return info;
}

// ------------------------------------------------------------ pipeline ----

struct EncoderPipeline::Impl {
  EncoderConfig config;
  MediaTime origin{};
  Callbacks callbacks;

  GstElement* pipeline = nullptr;
  GstElement* vsrc = nullptr;
  GstElement* asrc = nullptr;
  GstElement* venc = nullptr;
  GstElement* vsink = nullptr;
  GstElement* asink = nullptr;

  std::atomic<std::uint64_t> video_pushed{0};
  std::atomic<bool> faulted{false};
  std::atomic<bool> finished{false};
  std::vector<std::byte> last_config[2];  // by track
  bool have_config[2] = {false, false};

  ~Impl() {
    if (pipeline) {
      gst_element_set_state(pipeline, GST_STATE_NULL);
      gst_object_unref(pipeline);
    }
    if (vsrc) gst_object_unref(vsrc);
    if (asrc) gst_object_unref(asrc);
    if (venc) gst_object_unref(venc);
    if (vsink) gst_object_unref(vsink);
    if (asink) gst_object_unref(asink);
  }

  GstFlowReturn on_sample(GstAppSink* sink, TrackKind track) {
    GstSample* sample = gst_app_sink_pull_sample(sink);
    if (!sample) return GST_FLOW_EOS;

    // Codec configuration travels in the caps (avc codec_data / AAC ASC).
    if (GstCaps* caps = gst_sample_get_caps(sample); caps && gst_caps_get_size(caps) > 0) {
      const GstStructure* st = gst_caps_get_structure(caps, 0);
      const GValue* cd = gst_structure_get_value(st, "codec_data");
      if (cd && GST_VALUE_HOLDS_BUFFER(cd)) {
        GstBuffer* b = gst_value_get_buffer(cd);
        GstMapInfo m;
        if (gst_buffer_map(b, &m, GST_MAP_READ)) {
          std::vector<std::byte> bytes(m.size);
          std::memcpy(bytes.data(), m.data, m.size);
          gst_buffer_unmap(b, &m);
          const int t = track == TrackKind::Video ? 0 : 1;
          if (!have_config[t] || bytes != last_config[t]) {
            have_config[t] = true;
            last_config[t] = bytes;
            EncodedPacket cfg;
            cfg.track = track;
            cfg.track_id = track == TrackKind::Video ? 1 : 2;
            cfg.codec = track == TrackKind::Video ? Codec::H264 : Codec::Aac;
            cfg.codec_config = true;
            cfg.data = std::make_shared<const std::vector<std::byte>>(std::move(bytes));
            if (callbacks.config) callbacks.config(std::move(cfg));
          }
        }
      }
    }

    GstBuffer* buf = gst_sample_get_buffer(sample);
    if (buf) {
      GstMapInfo m;
      if (gst_buffer_map(buf, &m, GST_MAP_READ)) {
        EncodedPacket p;
        p.track = track;
        p.track_id = track == TrackKind::Video ? 1 : 2;
        p.codec = track == TrackKind::Video ? Codec::H264 : Codec::Aac;
        GstClockTime pts = GST_BUFFER_PTS_IS_VALID(buf) ? GST_BUFFER_PTS(buf) : GST_BUFFER_DTS(buf);
        GstClockTime dts = GST_BUFFER_DTS_IS_VALID(buf) ? GST_BUFFER_DTS(buf) : pts;
        // Some encoders shift the timestamps of what they emit (x264enc adds
        // 1000 h so that DTS never goes negative) and move the segment to
        // match, so the video running time is the time that was pushed, even if
        // the leaky input queue dropped the first frames.
        if (track == TrackKind::Video) {
          if (const GstSegment* segment = gst_sample_get_segment(sample);
              segment && segment->format == GST_FORMAT_TIME) {
            pts = gst_segment_to_running_time(segment, GST_FORMAT_TIME, pts);
            dts = gst_segment_to_running_time(segment, GST_FORMAT_TIME, dts);
            if (!GST_CLOCK_TIME_IS_VALID(dts)) dts = pts;
          }
        }
        p.pts = origin + to_media(pts);
        p.dts = origin + to_media(dts);
        if (GST_BUFFER_DURATION_IS_VALID(buf)) p.duration = to_media(GST_BUFFER_DURATION(buf));
        p.keyframe = track == TrackKind::Video && !GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT);
        auto data = std::make_shared<std::vector<std::byte>>(m.size);
        std::memcpy(data->data(), m.data, m.size);
        p.data = std::move(data);
        gst_buffer_unmap(buf, &m);
        if (callbacks.packet) callbacks.packet(std::move(p));
      }
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
  }
};

namespace {

GstFlowReturn video_sample(GstAppSink* s, gpointer user) {
  return static_cast<EncoderPipeline::Impl*>(user)->on_sample(s, TrackKind::Video);
}
GstFlowReturn audio_sample(GstAppSink* s, gpointer user) {
  return static_cast<EncoderPipeline::Impl*>(user)->on_sample(s, TrackKind::Audio);
}

GstBusSyncReply on_bus_message(GstBus*, GstMessage* msg, gpointer user) {
  auto* impl = static_cast<EncoderPipeline::Impl*>(user);
  if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR && !impl->finished.load()) {
    GError* err = nullptr;
    gst_message_parse_error(msg, &err, nullptr);
    std::string text = err ? err->message : "encoder pipeline error";
    if (err) g_error_free(err);
    if (!impl->faulted.exchange(true) && impl->callbacks.fault)
      impl->callbacks.fault(Reason{ErrorKind::Internal, "media encoder failed: " + text});
  }
  return GST_BUS_PASS;
}

}  // namespace

EncoderPipeline::EncoderPipeline(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
EncoderPipeline::~EncoderPipeline() = default;

std::expected<std::unique_ptr<EncoderPipeline>, Reason> EncoderPipeline::create(
    const EncoderConfig& c, const EncoderInfo& info, MediaTime origin, Callbacks callbacks) {
  if (auto g = ensure_gstreamer(); !g) return std::unexpected(g.error());

  if (!c.video && !c.audio) return std::unexpected(Reason{ErrorKind::Internal, "encoder graph with no track"});
  const std::uint64_t frame_bytes = std::uint64_t{c.width} * c.height * 4;
  std::ostringstream d;
  if (c.video) {
    d << "appsrc name=vsrc format=time is-live=false do-timestamp=false block="
      << (c.blocking ? "true" : "false") << (c.blocking ? "" : " leaky-type=downstream")
      << " max-bytes=" << frame_bytes * 4
      << " caps=video/x-raw,format=BGRA,width=" << c.width << ",height=" << c.height
      << ",framerate=" << c.fps << "/1";
    if (info.video_element == "vah264enc") {
      // VA-API takes NV12, not the I420 used by the software encoders. Keep the
      // converted picture on the GPU when the matching postprocessor is present.
      d << (element_exists("vapostproc")
                ? " ! vapostproc ! video/x-raw(memory:VAMemory),format=NV12"
                : " ! videoconvert ! video/x-raw,format=NV12");
    } else {
      d << " ! videoconvert ! video/x-raw,format=I420";
    }
    d << " ! " << video_encoder_description(info.video_element, c)
      << " ! h264parse ! video/x-h264,stream-format=avc,alignment=au"
         " ! appsink name=vsink sync=false emit-signals=false ";
  }
  if (c.audio) {
    d << "appsrc name=asrc format=time is-live=false do-timestamp=false block="
      << (c.blocking ? "true" : "false") << " max-bytes=4194304 caps=audio/x-raw,format=F32LE,layout=interleaved,rate="
      << c.sample_rate << ",channels=2"
      << " ! audioconvert ! audioresample ! "
      << audio_encoder_description(info.audio_element, c)
      << " ! aacparse ! audio/mpeg,mpegversion=4,stream-format=raw"
         " ! appsink name=asink sync=false emit-signals=false";
  }

  GError* err = nullptr;
  GstElement* pipeline = gst_parse_launch(d.str().c_str(), &err);
  if (!pipeline || err) {
    std::string text = err ? err->message : "could not build the encoder graph";
    if (err) g_error_free(err);
    if (pipeline) gst_object_unref(pipeline);
    return std::unexpected(Reason{ErrorKind::Unavailable, "media encoder unavailable: " + text});
  }

  auto impl = std::make_unique<Impl>();
  impl->config = c;
  impl->origin = origin;
  impl->callbacks = std::move(callbacks);
  impl->pipeline = pipeline;
  auto find = [&](const char* name) { return gst_bin_get_by_name(GST_BIN(pipeline), name); };
  if (c.video) {
    impl->vsrc = find("vsrc");
    impl->venc = find("venc");
    impl->vsink = find("vsink");
    if (!impl->vsrc || !impl->venc || !impl->vsink) {
      return std::unexpected(Reason{ErrorKind::Internal, "encoder graph is missing an element"});
    }
    GstAppSinkCallbacks cbs{};
    cbs.new_sample = video_sample;
    gst_app_sink_set_callbacks(GST_APP_SINK(impl->vsink), &cbs, impl.get(), nullptr);
  }
  if (c.audio) {
    impl->asrc = find("asrc");
    impl->asink = find("asink");
    if (!impl->asrc || !impl->asink) {
      return std::unexpected(Reason{ErrorKind::Internal, "encoder graph is missing an element"});
    }
    GstAppSinkCallbacks cbs{};
    cbs.new_sample = audio_sample;
    gst_app_sink_set_callbacks(GST_APP_SINK(impl->asink), &cbs, impl.get(), nullptr);
  }

  GstBus* bus = gst_element_get_bus(pipeline);
  gst_bus_set_sync_handler(bus, on_bus_message, impl.get(), nullptr);
  gst_object_unref(bus);

  if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
    return std::unexpected(Reason{ErrorKind::Unavailable, "media encoder could not start"});
  }
  return std::unique_ptr<EncoderPipeline>(new EncoderPipeline(std::move(impl)));
}

void EncoderPipeline::push_video(const VideoFrame& frame, MediaTime pts) {
  Impl& i = *impl_;
  if (i.finished.load() || !i.vsrc || !frame.storage) return;
  const auto bytes = frame.storage->bytes();
  auto* holder = new std::shared_ptr<const FrameStorage>(frame.storage);
  GstBuffer* buf = gst_buffer_new_wrapped_full(
      GST_MEMORY_FLAG_READONLY, const_cast<std::byte*>(bytes.data()), bytes.size(), 0,
      bytes.size(), holder,
      [](gpointer p) { delete static_cast<std::shared_ptr<const FrameStorage>*>(p); });
  GST_BUFFER_PTS(buf) = to_gst(pts);
  GST_BUFFER_DTS(buf) = GST_BUFFER_PTS(buf);
  GST_BUFFER_DURATION(buf) = GST_SECOND / i.config.fps;
  i.video_pushed.fetch_add(1, std::memory_order_relaxed);
  gst_app_src_push_buffer(GST_APP_SRC(i.vsrc), buf);
}

void EncoderPipeline::push_audio(const AudioBlock& chunk, MediaTime pts) {
  Impl& i = *impl_;
  if (i.finished.load() || !i.asrc) return;
  const auto samples = chunk.interleaved();
  const std::size_t size = samples.size_bytes();
  if (size == 0) return;
  GstBuffer* buf = gst_buffer_new_allocate(nullptr, size, nullptr);
  gst_buffer_fill(buf, 0, samples.data(), size);
  GST_BUFFER_PTS(buf) = to_gst(pts);
  GST_BUFFER_DTS(buf) = GST_BUFFER_PTS(buf);
  GST_BUFFER_DURATION(buf) = gst_util_uint64_scale(chunk.frame_count, GST_SECOND, chunk.sample_rate);
  gst_app_src_push_buffer(GST_APP_SRC(i.asrc), buf);
}

void EncoderPipeline::request_keyframe() {
  if (impl_->finished.load() || !impl_->venc) return;
  gst_element_send_event(impl_->venc,
                         gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
}

bool EncoderPipeline::finish() {
  Impl& i = *impl_;
  if (i.finished.exchange(true)) return true;
  if (i.vsrc) gst_app_src_end_of_stream(GST_APP_SRC(i.vsrc));
  if (i.asrc) gst_app_src_end_of_stream(GST_APP_SRC(i.asrc));
  GstBus* bus = gst_element_get_bus(i.pipeline);
  bool ok = false;
  GstMessage* m = gst_bus_timed_pop_filtered(
      bus, 5 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
  if (m) {
    ok = GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
    gst_message_unref(m);
  }
  gst_object_unref(bus);
  return ok;
}

std::uint64_t EncoderPipeline::video_frames_pushed() const {
  return impl_->video_pushed.load();
}

}  // namespace obsunix::media
