#include "decode_support.hpp"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace obsunix::media::testing {

namespace {

struct Pipeline {
  GstElement* pipeline = nullptr;
  GstElement* src = nullptr;
  GstElement* sink = nullptr;
  ~Pipeline() {
    if (pipeline) {
      gst_element_set_state(pipeline, GST_STATE_NULL);
      gst_object_unref(pipeline);
    }
    if (src) gst_object_unref(src);
    if (sink) gst_object_unref(sink);
  }
};

GstBuffer* buffer_from(const std::vector<std::byte>& bytes) {
  GstBuffer* b = gst_buffer_new_allocate(nullptr, bytes.size(), nullptr);
  gst_buffer_fill(b, 0, bytes.data(), bytes.size());
  return b;
}

// Pushes every media packet of `track`, then collects what the decoder emits.
template <typename OnSample>
bool run(const std::vector<EncodedPacket>& packets, TrackKind track, const char* caps_name,
         const char* caps_extra, const std::string& tail, OnSample on_sample) {
  const EncodedPacket* config = nullptr;
  for (const auto& p : packets)
    if (p.track == track && p.codec_config) { config = &p; break; }
  if (!config || !config->data) return false;

  gst_init(nullptr, nullptr);
  std::string desc = "appsrc name=src format=time is-live=false ! decodebin ! " + tail +
                     " ! appsink name=sink sync=false";
  GError* err = nullptr;
  Pipeline pl;
  pl.pipeline = gst_parse_launch(desc.c_str(), &err);
  if (!pl.pipeline || err) {
    if (err) g_error_free(err);
    return false;
  }
  pl.src = gst_bin_get_by_name(GST_BIN(pl.pipeline), "src");
  pl.sink = gst_bin_get_by_name(GST_BIN(pl.pipeline), "sink");

  GstBuffer* cd = buffer_from(*config->data);
  GstCaps* caps = gst_caps_from_string(caps_extra);
  gst_caps_set_simple(caps, "codec_data", GST_TYPE_BUFFER, cd, nullptr);
  gst_buffer_unref(cd);
  (void)caps_name;
  g_object_set(pl.src, "caps", caps, nullptr);
  gst_caps_unref(caps);

  if (gst_element_set_state(pl.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) return false;

  MediaTime first{};
  bool have_first = false;
  for (const auto& p : packets) {
    if (p.track != track || p.codec_config || !p.data) continue;
    if (!have_first) { first = p.pts; have_first = true; }
    GstBuffer* b = buffer_from(*p.data);
    const auto rel = std::max<std::int64_t>(0, (p.pts - first).count());
    GST_BUFFER_PTS(b) = static_cast<GstClockTime>(rel);
    GST_BUFFER_DTS(b) = GST_BUFFER_PTS(b);
    if (p.duration.count() > 0) GST_BUFFER_DURATION(b) = static_cast<GstClockTime>(p.duration.count());
    if (track == TrackKind::Video && !p.keyframe) GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
    gst_app_src_push_buffer(GST_APP_SRC(pl.src), b);
  }
  gst_app_src_end_of_stream(GST_APP_SRC(pl.src));

  for (;;) {
    GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(pl.sink), 5 * GST_SECOND);
    if (!s) break;
    on_sample(s);
    gst_sample_unref(s);
  }
  return true;
}

}  // namespace

std::vector<DecodedFrame> decode_video(const std::vector<EncodedPacket>& packets) {
  std::vector<DecodedFrame> frames;
  const bool ok = run(packets, TrackKind::Video, "video", "video/x-h264,stream-format=avc,alignment=au",
                      "videoconvert ! video/x-raw,format=BGRA", [&](GstSample* s) {
    GstBuffer* b = gst_sample_get_buffer(s);
    GstCaps* caps = gst_sample_get_caps(s);
    const GstStructure* st = gst_caps_get_structure(caps, 0);
    int w = 0, h = 0;
    gst_structure_get_int(st, "width", &w);
    gst_structure_get_int(st, "height", &h);
    GstMapInfo m;
    if (!gst_buffer_map(b, &m, GST_MAP_READ)) return;
    DecodedFrame f;
    f.width = static_cast<std::uint32_t>(w);
    f.height = static_cast<std::uint32_t>(h);
    f.pts = MediaTime(GST_BUFFER_PTS_IS_VALID(b) ? static_cast<std::int64_t>(GST_BUFFER_PTS(b)) : 0);
    f.bgra.assign(m.data, m.data + m.size);
    gst_buffer_unmap(b, &m);
    frames.push_back(std::move(f));
  });
  if (!ok) frames.clear();
  return frames;
}

DecodedAudio decode_audio(const std::vector<EncodedPacket>& packets) {
  DecodedAudio out;
  out.sample_rate = 48000;
  out.channels = 2;
  const bool ok = run(packets, TrackKind::Audio, "audio",
                      "audio/mpeg,mpegversion=(int)4,stream-format=raw,rate=(int)48000,channels=(int)2",
                      "audioconvert ! audioresample ! "
                      "audio/x-raw,format=F32LE,layout=interleaved,rate=48000,channels=2",
                      [&](GstSample* s) {
    GstBuffer* b = gst_sample_get_buffer(s);
    GstMapInfo m;
    if (!gst_buffer_map(b, &m, GST_MAP_READ)) return;
    const auto* f = reinterpret_cast<const float*>(m.data);
    out.samples.insert(out.samples.end(), f, f + m.size / sizeof(float));
    gst_buffer_unmap(b, &m);
  });
  if (!ok) out.samples.clear();
  return out;
}

double DecodedAudio::rms(double from, double to) const {
  const auto a = static_cast<std::size_t>(std::max(0.0, from) * sample_rate) * channels;
  const auto b = std::min(samples.size(), static_cast<std::size_t>(to * sample_rate) * channels);
  if (a >= b) return 0.0;
  double sum = 0;
  for (std::size_t i = a; i < b; ++i) sum += double(samples[i]) * samples[i];
  return std::sqrt(sum / static_cast<double>(b - a));
}

}  // namespace obsunix::media::testing
