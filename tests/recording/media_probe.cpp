#include "media_probe.hpp"

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

#include <cmath>
#include <memory>

namespace obsunix::recording::testing {
namespace {

std::string uri_of(const std::filesystem::path& path) {
  gchar* uri = gst_filename_to_uri(path.c_str(), nullptr);
  std::string out = uri ? uri : "";
  g_free(uri);
  return out;
}

void discover(const std::filesystem::path& path, Probe& probe) {
  GError* err = nullptr;
  GstDiscoverer* d = gst_discoverer_new(10 * GST_SECOND, &err);
  if (!d) {
    probe.error = err ? err->message : "no discoverer";
    if (err) g_error_free(err);
    return;
  }
  GstDiscovererInfo* info = gst_discoverer_discover_uri(d, uri_of(path).c_str(), &err);
  if (info) {
    probe.duration_s = static_cast<double>(gst_discoverer_info_get_duration(info)) / GST_SECOND;
    if (GstDiscovererStreamInfo* top = gst_discoverer_info_get_stream_info(info)) {
      if (GstCaps* caps = gst_discoverer_stream_info_get_caps(top)) {
        probe.container = gst_structure_get_name(gst_caps_get_structure(caps, 0));
        gst_caps_unref(caps);
      }
      gst_discoverer_stream_info_unref(top);
    }
    GList* videos = gst_discoverer_info_get_video_streams(info);
    for (GList* l = videos; l; l = l->next) {
      auto* v = GST_DISCOVERER_VIDEO_INFO(l->data);
      probe.width = static_cast<int>(gst_discoverer_video_info_get_width(v));
      probe.height = static_cast<int>(gst_discoverer_video_info_get_height(v));
      if (GstCaps* caps = gst_discoverer_stream_info_get_caps(GST_DISCOVERER_STREAM_INFO(v))) {
        probe.video_codec = gst_structure_get_name(gst_caps_get_structure(caps, 0));
        gst_caps_unref(caps);
      }
    }
    gst_discoverer_stream_info_list_free(videos);
    GList* audios = gst_discoverer_info_get_audio_streams(info);
    for (GList* l = audios; l; l = l->next) {
      auto* a = GST_DISCOVERER_AUDIO_INFO(l->data);
      probe.audio_rate = static_cast<int>(gst_discoverer_audio_info_get_sample_rate(a));
      probe.audio_channels = static_cast<int>(gst_discoverer_audio_info_get_channels(a));
      if (GstCaps* caps = gst_discoverer_stream_info_get_caps(GST_DISCOVERER_STREAM_INFO(a))) {
        probe.audio_codec = gst_structure_get_name(gst_caps_get_structure(caps, 0));
        gst_caps_unref(caps);
      }
    }
    gst_discoverer_stream_info_list_free(audios);
    g_object_unref(info);
  }
  if (err) {
    probe.error = err->message;
    g_error_free(err);
  }
  g_object_unref(d);
}

}  // namespace

Probe probe_file(const std::filesystem::path& path) {
  Probe probe;
  gst_init(nullptr, nullptr);
  discover(path, probe);

  // Decode everything: video to small BGRA frames (centre pixel kept), audio to F32.
  const std::string launch =
      "filesrc location=\"" + path.string() +
      "\" ! matroskademux name=d "
      "d.video_0 ! queue ! decodebin ! videoconvert ! video/x-raw,format=BGRA ! appsink name=v sync=false async=false wait-on-eos=false max-buffers=0 "
      "d.audio_0 ! queue ! decodebin ! audioconvert ! audioresample ! audio/x-raw,format=F32LE,channels=2,rate=48000 ! "
      "appsink name=a sync=false async=false wait-on-eos=false max-buffers=0";
  GError* err = nullptr;
  GstElement* pipeline = gst_parse_launch(launch.c_str(), &err);
  if (!pipeline) {
    probe.error = err ? err->message : "parse failed";
    if (err) g_error_free(err);
    return probe;
  }
  if (err) g_error_free(err);
  GstElement* vsink = gst_bin_get_by_name(GST_BIN(pipeline), "v");
  GstElement* asink = gst_bin_get_by_name(GST_BIN(pipeline), "a");
  gst_element_set_state(pipeline, GST_STATE_PLAYING);

  GstBus* bus = gst_element_get_bus(pipeline);
  GstMessage* msg = gst_bus_timed_pop_filtered(
      bus, 30 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
  if (!msg) {
    probe.error = "timed out decoding";
  } else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
    GError* e = nullptr;
    gst_message_parse_error(msg, &e, nullptr);
    probe.error = e ? e->message : "decode error";
    if (e) g_error_free(e);
  } else {
    probe.opened = true;
  }
  if (msg) gst_message_unref(msg);
  gst_object_unref(bus);

  while (GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(vsink), 0)) {
    GstBuffer* buf = gst_sample_get_buffer(s);
    GstCaps* caps = gst_sample_get_caps(s);
    const GstStructure* st = gst_caps_get_structure(caps, 0);
    int w = 0, h = 0;
    gst_structure_get_int(st, "width", &w);
    gst_structure_get_int(st, "height", &h);
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_READ) && w > 0 && h > 0) {
      const auto* px = map.data + (static_cast<std::size_t>(h / 2) * static_cast<std::size_t>(w) + static_cast<std::size_t>(w / 2)) * 4;
      probe.frames.push_back({static_cast<double>(GST_BUFFER_PTS(buf)) / GST_SECOND, px[0], px[1], px[2]});
      gst_buffer_unmap(buf, &map);
    }
    gst_sample_unref(s);
  }
  double sum_sq = 0;
  std::uint64_t samples = 0;
  while (GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(asink), 0)) {
    GstBuffer* buf = gst_sample_get_buffer(s);
    if (probe.first_audio_pts_s < 0) probe.first_audio_pts_s = static_cast<double>(GST_BUFFER_PTS(buf)) / GST_SECOND;
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
      const auto* f = reinterpret_cast<const float*>(map.data);
      const std::size_t n = map.size / sizeof(float);
      for (std::size_t i = 0; i < n; ++i) sum_sq += static_cast<double>(f[i]) * f[i];
      samples += n;
      gst_buffer_unmap(buf, &map);
    }
    gst_sample_unref(s);
  }
  probe.audio_seconds = static_cast<double>(samples) / 2.0 / 48000.0;
  probe.audio_rms = samples ? std::sqrt(sum_sq / static_cast<double>(samples)) : 0;

  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(vsink);
  gst_object_unref(asink);
  gst_object_unref(pipeline);
  return probe;
}

}  // namespace obsunix::recording::testing
