#include "flv_decode.hpp"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include <algorithm>
#include <cmath>

namespace obsunix::streaming::testing {

double DecodedFlv::audio_rms(double from_s, double to_s) const {
  if (sample_rate == 0 || channels == 0) return 0;
  const auto lo = static_cast<std::size_t>(std::max(0.0, from_s) * sample_rate) * channels;
  const auto hi = std::min(samples.size(), static_cast<std::size_t>(to_s * sample_rate) * channels);
  if (hi <= lo) return 0;
  double sum = 0;
  for (std::size_t i = lo; i < hi; ++i) sum += double(samples[i]) * samples[i];
  return std::sqrt(sum / double(hi - lo));
}

DecodedFlv decode_flv(const std::vector<std::uint8_t>& flv) {
  DecodedFlv out;
  gst_init(nullptr, nullptr);
  GError* err = nullptr;
  GstElement* pipeline = gst_parse_launch(
      "appsrc name=src format=bytes ! flvdemux name=d "
      "d.video ! decodebin ! videoconvert ! video/x-raw,format=BGRA ! appsink name=v sync=false "
      "d.audio ! decodebin ! audioconvert ! audio/x-raw,format=F32LE,layout=interleaved ! "
      "appsink name=a sync=false",
      &err);
  if (!pipeline || err) {
    if (err) g_error_free(err);
    return out;
  }
  GstElement* src = gst_bin_get_by_name(GST_BIN(pipeline), "src");
  GstElement* vsink = gst_bin_get_by_name(GST_BIN(pipeline), "v");
  GstElement* asink = gst_bin_get_by_name(GST_BIN(pipeline), "a");

  gst_element_set_state(pipeline, GST_STATE_PLAYING);
  GstBuffer* all = gst_buffer_new_memdup(flv.data(), flv.size());
  gst_app_src_push_buffer(GST_APP_SRC(src), all);
  gst_app_src_end_of_stream(GST_APP_SRC(src));

  GstBus* bus = gst_element_get_bus(pipeline);
  bool eos = false;
  while (!eos) {
    // Drain both sinks while waiting for the end of the stream.
    for (GstElement* sink : {vsink, asink}) {
      while (GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 0)) {
        GstBuffer* buf = gst_sample_get_buffer(s);
        GstCaps* caps = gst_sample_get_caps(s);
        GstMapInfo map;
        if (buf && caps && gst_buffer_map(buf, &map, GST_MAP_READ)) {
          if (sink == vsink) {
            GstVideoInfo info;
            if (gst_video_info_from_caps(&info, caps)) {
              DecodedFlv::Picture p;
              p.pts_ns = GST_BUFFER_PTS(buf);
              p.width = info.width;
              p.height = info.height;
              const auto stride = static_cast<std::size_t>(info.stride[0]);
              const auto at = (info.height / 2) * stride + (info.width / 2) * 4;
              if (at + 3 < map.size) {
                p.b = map.data[at];
                p.g = map.data[at + 1];
                p.r = map.data[at + 2];
              }
              out.pictures.push_back(p);
            }
          } else {
            const GstStructure* st = gst_caps_get_structure(caps, 0);
            gint rate = 0, ch = 0;
            gst_structure_get_int(st, "rate", &rate);
            gst_structure_get_int(st, "channels", &ch);
            out.sample_rate = static_cast<std::uint32_t>(rate);
            out.channels = static_cast<std::uint32_t>(ch);
            const auto* f = reinterpret_cast<const float*>(map.data);
            out.samples.insert(out.samples.end(), f, f + map.size / sizeof(float));
          }
          gst_buffer_unmap(buf, &map);
        }
        gst_sample_unref(s);
      }
    }
    GstMessage* m = gst_bus_timed_pop_filtered(
        bus, 5 * GST_MSECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    if (m) {
      eos = true;
      out.ok = GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
      gst_message_unref(m);
    }
  }
  // Pull what is left after EOS.
  for (GstElement* sink : {vsink, asink}) {
    while (GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 0)) {
      GstBuffer* buf = gst_sample_get_buffer(s);
      GstCaps* caps = gst_sample_get_caps(s);
      GstMapInfo map;
      if (buf && caps && gst_buffer_map(buf, &map, GST_MAP_READ)) {
        if (sink == vsink) {
          GstVideoInfo info;
          if (gst_video_info_from_caps(&info, caps)) {
            DecodedFlv::Picture p;
            p.pts_ns = GST_BUFFER_PTS(buf);
            p.width = info.width;
            p.height = info.height;
            const auto at = (info.height / 2) * static_cast<std::size_t>(info.stride[0]) + (info.width / 2) * 4;
            if (at + 3 < map.size) { p.b = map.data[at]; p.g = map.data[at + 1]; p.r = map.data[at + 2]; }
            out.pictures.push_back(p);
          }
        } else {
          const auto* f = reinterpret_cast<const float*>(map.data);
          out.samples.insert(out.samples.end(), f, f + map.size / sizeof(float));
        }
        gst_buffer_unmap(buf, &map);
      }
      gst_sample_unref(s);
    }
  }
  gst_object_unref(bus);
  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(src);
  gst_object_unref(vsink);
  gst_object_unref(asink);
  gst_object_unref(pipeline);
  return out;
}

}  // namespace obsunix::streaming::testing
