#include "synthetic_distributor.hpp"

#include <gst/app/gstappsink.h>
#include <gst/gst.h>

#include <chrono>
#include <string>

namespace obsunix::streaming::testing {
namespace {

using Bytes = std::vector<std::byte>;
constexpr MediaTime kFrame{1'000'000'000 / 30};
constexpr MediaTime kAudioFrame{1024LL * 1'000'000'000 / 48000};

Bytes copy(GstBuffer* buffer) {
  Bytes out(gst_buffer_get_size(buffer));
  gst_buffer_extract(buffer, 0, out.data(), out.size());
  return out;
}

// Runs a finite pipeline ending in "appsink name=out" and collects its
// codec_data and access units.
bool encode(const std::string& description, TrackKind track, EncodedPacket& config,
            std::vector<EncodedPacket>& packets) {
  gst_init(nullptr, nullptr);
  GError* error = nullptr;
  GstElement* pipeline = gst_parse_launch(description.c_str(), &error);
  if (!pipeline || error) {
    g_clear_error(&error);
    if (pipeline) gst_object_unref(pipeline);
    return false;
  }
  GstElement* sink = gst_bin_get_by_name(GST_BIN(pipeline), "out");
  gst_element_set_state(pipeline, GST_STATE_PLAYING);
  const Codec codec = track == TrackKind::Video ? Codec::H264 : Codec::Aac;
  while (GstSample* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND)) {
    if (!config.data) {
      const GstStructure* caps = gst_caps_get_structure(gst_sample_get_caps(sample), 0);
      if (const GValue* value = gst_structure_get_value(caps, "codec_data")) {
        config.track = track;
        config.codec = codec;
        config.codec_config = true;
        config.data = std::make_shared<const Bytes>(copy(gst_value_get_buffer(value)));
      }
    }
    GstBuffer* buffer = gst_sample_get_buffer(sample);
    EncodedPacket p;
    p.track = track;
    p.codec = codec;
    p.keyframe = track == TrackKind::Video && !GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
    p.duration = track == TrackKind::Video ? kFrame : kAudioFrame;
    p.data = std::make_shared<const Bytes>(copy(buffer));
    packets.push_back(std::move(p));
    gst_sample_unref(sample);
  }
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(sink);
  gst_object_unref(pipeline);
  return config.data && !packets.empty() && (track == TrackKind::Audio || packets.front().keyframe);
}

// 30 frames starting with the only keyframe, so repeating them gives one
// keyframe per second.
std::string video_pipeline(const char* color, CanvasId canvas) {
  const bool horizontal = canvas == CanvasId::Horizontal;
  return std::string("videotestsrc num-buffers=30 pattern=solid-color foreground-color=") + color +
         " ! video/x-raw,width=" + (horizontal ? "320,height=180" : "180,height=320") +
         ",framerate=30/1 ! videoconvert ! x264enc tune=zerolatency key-int-max=60 bframes=0"
         " ! h264parse ! video/x-h264,stream-format=avc,alignment=au ! appsink name=out sync=false";
}

// An H.264 filler NAL unit in AVCC form.
Bytes padded(const Bytes& unit, std::size_t padding) {
  Bytes out = unit;
  const auto length = static_cast<std::uint32_t>(padding + 2);
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::byte>(length >> shift));
  out.push_back(std::byte{0x0c});
  out.insert(out.end(), padding, std::byte{0xff});
  out.push_back(std::byte{0x80});
  return out;
}

}  // namespace

SyntheticDistributor::SyntheticDistributor(std::size_t vertical_padding) {
  auto& horizontal = video_[canvas_index(CanvasId::Horizontal)];
  auto& vertical = video_[canvas_index(CanvasId::Vertical)];
  ok_ = encode(video_pipeline("0xffff0000", CanvasId::Horizontal), TrackKind::Video, horizontal.config,
               horizontal.packets) &&
        encode(video_pipeline("0xff0000ff", CanvasId::Vertical), TrackKind::Video, vertical.config,
               vertical.packets) &&
        encode("audiotestsrc num-buffers=47 wave=sine freq=440 volume=0.5 samplesperbuffer=1024"
               " ! audio/x-raw,rate=48000,channels=2 ! audioconvert ! avenc_aac ! aacparse"
               " ! audio/mpeg,stream-format=raw ! appsink name=out sync=false",
               TrackKind::Audio, audio_.config, audio_.packets);
  if (!ok_) return;
  if (vertical_padding) {
    for (auto& p : vertical.packets) p.data = std::make_shared<const Bytes>(padded(*p.data, vertical_padding));
  }
  for (const auto canvas : kAllCanvases) router_.publish_config(video_[canvas_index(canvas)].config, canvas);
  router_.publish_config(audio_.config);
  feeder_ = std::thread([this] { feed(); });
}

SyntheticDistributor::~SyntheticDistributor() {
  feeding_ = false;
  if (feeder_.joinable()) feeder_.join();
  router_.shutdown();
}

void SyntheticDistributor::subscribe(CanvasId canvas, PacketSink& sink) {
  ++made_[canvas_index(canvas)];
  router_.subscribe(canvas, sink);
}

void SyntheticDistributor::unsubscribe(PacketSink& sink) { router_.unsubscribe(sink); }

void SyntheticDistributor::feed() {
  constexpr MediaTime kOrigin = std::chrono::seconds(100);
  const auto started = std::chrono::steady_clock::now();
  std::size_t video = 0, audio = 0;
  const auto emit = [&](const Clip& clip, std::size_t n, MediaTime at, CanvasId canvas) {
    EncodedPacket p = clip.packets[n % clip.packets.size()];
    p.pts = p.dts = kOrigin + at;
    router_.publish(p, canvas);
  };
  while (feeding_) {
    const MediaTime now = std::chrono::steady_clock::now() - started;
    for (; kAudioFrame * audio <= now; ++audio) emit(audio_, audio, kAudioFrame * audio, CanvasId::Horizontal);
    for (; kFrame * video <= now; ++video) {
      for (const auto canvas : kAllCanvases) {
        emit(video_[canvas_index(canvas)], video, kFrame * video, canvas);
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

}  // namespace obsunix::streaming::testing
