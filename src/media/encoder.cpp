#include "encoder.hpp"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video-event.h>

#ifdef OBSUNIX_MEDIA_HAVE_VA
#include <gst/va/gstva.h>
#include <va/va_drmcommon.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>

#include "obsunix/media/gpu_compositor.hpp"

namespace obsunix::media {

namespace {

constexpr std::array<const char*, 2> kSoftwareVideo = {"x264enc", "openh264enc"};
constexpr std::array<const char*, 3> kAudio = {"avenc_aac", "fdkaacenc", "voaacenc"};

bool element_exists(const char* name) {
  GstElementFactory* f = gst_element_factory_find(name);
  if (!f) return false;
  gst_object_unref(f);
  return true;
}

// ---------------------------------------------------------- GPU encoders ----

enum class Family { Software, Nvidia, Va, QuickSync };

Family family_of(const std::string& element) {
  if (element.starts_with("nv")) return Family::Nvidia;
  if (element.starts_with("qsv")) return Family::QuickSync;
  // vah264enc, vah264lpenc, and varenderD129h264enc for a second device.
  if (element.starts_with("va") &&
      (element.ends_with("h264enc") || element.ends_with("h264lpenc"))) {
    return Family::Va;
  }
  return Family::Software;
}

// Every VA-API H.264 encoder registered: one per capable device, the full
// encoders before the low-power ones.
std::vector<std::string> va_encoders() {
  std::vector<std::string> out;
  GList* all = gst_registry_get_feature_list(gst_registry_get(), GST_TYPE_ELEMENT_FACTORY);
  for (GList* l = all; l; l = l->next) {
    const std::string name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(l->data));
    if (family_of(name) == Family::Va) out.push_back(name);
  }
  gst_plugin_feature_list_free(all);
  std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
    const auto key = [](const std::string& n) {
      return std::pair{n.ends_with("lpenc"), n.size()};
    };
    return key(a) != key(b) ? key(a) < key(b) : a < b;
  });
  return out;
}

// Installed GPU encoders, best choice first.
std::vector<std::string> hardware_video_encoders() {
  std::vector<std::string> out;
  for (const char* n : {"nvcudah264enc", "nvautogpuh264enc", "nvh264enc"}) {
    if (element_exists(n)) out.emplace_back(n);
  }
  for (auto& n : va_encoders()) out.push_back(std::move(n));
  if (element_exists("qsvh264enc")) out.emplace_back("qsvh264enc");
  return out;
}

// Ways to get BGRA into the encoder, the one that keeps the work on the GPU first.
std::vector<std::string> conversions_for(const std::string& element) {
  const Family family = family_of(element);
  if (family == Family::Software) return {"videoconvert ! video/x-raw,format=I420"};
  std::vector<std::string> out;
  if (family == Family::Nvidia) {
    if (element_exists("cudaupload") && element_exists("cudaconvert")) {
      out.emplace_back("cudaupload ! cudaconvert ! video/x-raw(memory:CUDAMemory),format=NV12");
    }
  } else {
    // The postprocessor of the encoder's own device: va[renderDNNN]postproc.
    std::string postproc = "vapostproc";
    if (family == Family::Va) {
      postproc = element.substr(0, element.rfind("h264")) + "postproc";
    }
    if (element_exists(postproc.c_str())) {
      out.push_back(postproc + " ! video/x-raw(memory:VAMemory),format=NV12");
    }
  }
  out.emplace_back("videoconvert ! video/x-raw,format=NV12");
  return out;
}

// Sets a property when this version of the element has it (and, for an enum,
// when it has that value), so one list serves several encoder generations.
void set_if_present(GstElement* element, const char* name, const std::string& value) {
  GParamSpec* spec = g_object_class_find_property(G_OBJECT_GET_CLASS(element), name);
  if (!spec || !(spec->flags & G_PARAM_WRITABLE)) return;
  if (G_IS_PARAM_SPEC_ENUM(spec) &&
      !g_enum_get_value_by_nick(G_PARAM_SPEC_ENUM(spec)->enum_class, value.c_str())) {
    return;
  }
  gst_util_set_object_arg(G_OBJECT(element), name, value.c_str());
}

// Live streaming settings for a GPU encoder: constant bitrate, no B-frames, no
// look-ahead, a keyframe at the configured interval.
void tune_hardware_encoder(GstElement* enc, const std::string& element, const EncoderConfig& c) {
  const std::string interval = std::to_string(c.keyframe_interval_frames);
  set_if_present(enc, "bitrate", std::to_string(c.video_bitrate_kbps));
  for (const char* n : {"b-frames", "bframes"}) set_if_present(enc, n, "0");
  switch (family_of(element)) {
    case Family::Nvidia:
      set_if_present(enc, "gop-size", interval);
      set_if_present(enc, "rate-control", "cbr");
      set_if_present(enc, "rc-mode", "cbr");
      set_if_present(enc, "preset", element == "nvh264enc" ? "low-latency-hq" : "p4");
      set_if_present(enc, "tune", "low-latency");
      set_if_present(enc, "zerolatency", "true");
      set_if_present(enc, "zero-reorder-delay", "true");
      break;
    case Family::Va:
      set_if_present(enc, "key-int-max", interval);
      set_if_present(enc, "rate-control", "cbr");
      break;
    case Family::QuickSync:
      set_if_present(enc, "gop-size", interval);
      set_if_present(enc, "rate-control", "cbr");
      set_if_present(enc, "low-latency", "true");
      break;
    case Family::Software: break;
  }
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
  }
  return s.str();  // GPU encoders are set up by tune_hardware_encoder()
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
  out = hardware_video_encoders();
  for (const char* n : kSoftwareVideo) if (element_exists(n)) out.emplace_back(n);
  return out;
}

std::vector<std::string> installed_audio_encoders() {
  std::vector<std::string> out;
  if (!ensure_gstreamer()) return out;
  for (const char* n : kAudio) if (element_exists(n)) out.emplace_back(n);
  return out;
}

namespace {

// Whether the encoder really produces H.264 here: a driver can register an
// element and still refuse to encode.
bool encodes_a_picture(const EncoderInfo& info) {
  EncoderConfig c;
  c.audio = false;
  c.width = 640;
  c.height = 360;
  c.video_bitrate_kbps = 1000;
  c.blocking = true;
  std::atomic<int> configs{0}, keyframes{0};
  EncoderPipeline::Callbacks callbacks;
  callbacks.config = [&](EncodedPacket) { ++configs; };
  callbacks.packet = [&](EncodedPacket p) { keyframes += p.keyframe; };
  auto pipeline = EncoderPipeline::create(c, info, MediaTime{}, std::move(callbacks));
  if (!pipeline) return false;
  VideoFrame frame;
  frame.width = c.width;
  frame.height = c.height;
  frame.planes[0] = {0, c.width * 4};
  frame.storage = std::make_shared<MemoryFrameStorage>(
      std::vector<std::byte>(std::size_t{c.width} * c.height * 4));
  // Fewer frames than the input queue holds, so a dead encoder cannot block.
  for (int n = 0; n < 3; ++n) {
    (*pipeline)->push_video(frame, MediaTime(n * 1'000'000'000LL / c.fps));
  }
  return (*pipeline)->finish() && configs > 0 && keyframes > 0;
}

// The first conversion with which `element` encodes, if any. Cached: the answer
// does not change while the program runs.
std::optional<std::string> working_conversion(const std::string& element,
                                              const std::string& audio) {
  static std::mutex mutex;
  static std::map<std::string, std::optional<std::string>> known;
  std::lock_guard lock(mutex);
  if (const auto found = known.find(element); found != known.end()) return found->second;
  std::optional<std::string> works;
  for (const auto& conversion : conversions_for(element)) {
    if (encodes_a_picture({element, audio, true, conversion})) {
      works = conversion;
      break;
    }
  }
  known.emplace(element, works);
  return works;
}

}  // namespace

std::expected<EncoderInfo, Reason> select_encoders(const std::string& video_override,
                                                   const std::string& audio_override,
                                                   bool allow_hardware) {
  if (auto g = ensure_gstreamer(); !g) return std::unexpected(g.error());
  EncoderInfo info;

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

  if (!video_override.empty() && video_override != "software") {
    if (!element_exists(video_override.c_str()))
      return std::unexpected(Reason{ErrorKind::Unavailable, "video encoder '" + video_override + "' is not installed"});
    info.video_element = video_override;
    info.hardware = family_of(video_override) != Family::Software;
    // Named explicitly: use it even if the test fails, so the failure is seen.
    info.video_convert = info.hardware
                             ? working_conversion(video_override, info.audio_element)
                                   .value_or(conversions_for(video_override).front())
                             : conversions_for(video_override).front();
    return info;
  }

  if (video_override.empty() && allow_hardware) {
    for (const auto& element : hardware_video_encoders()) {
      if (const auto conversion = working_conversion(element, info.audio_element)) {
        info.video_element = element;
        info.video_convert = *conversion;
        info.hardware = true;
        return info;
      }
    }
  }
  for (const char* n : kSoftwareVideo) {
    if (element_exists(n)) {
      info.video_element = n;
      info.video_convert = conversions_for(n).front();
      return info;
    }
  }
  return std::unexpected(Reason{ErrorKind::Unavailable, "no usable H.264 encoder (GPU, x264enc or openh264enc) is installed"});
}

// ------------------------------------------------------------ pipeline ----

#ifdef OBSUNIX_MEDIA_HAVE_VA
namespace {

// Use the postprocessor's display rather than guessing a render node. A
// surface can be reused only after every downstream buffer has let go of it.
struct VaTargets {
  struct Surface {
    EncoderTarget target;
    GstMemory* memory = nullptr;
    ~Surface() {
      if (target.buffer.fd >= 0) ::close(target.buffer.fd);
      if (memory) gst_memory_unref(memory);
    }
  };
  GstAllocator* allocator = nullptr;
  std::array<Surface, 8> pool;
  Surface* current = nullptr;
  bool enabled = false;
  bool va_caps = false;

  ~VaTargets() {
    if (allocator) gst_object_unref(allocator);
  }

  bool init(GstElement* src, const EncoderConfig& cfg) {
    GstPad* pad = gst_element_get_static_pad(src, "src");
    GstQuery* query = gst_query_new_context(GST_VA_DISPLAY_HANDLE_CONTEXT_TYPE_STR);
    GstContext* context = nullptr;
    if (gst_pad_peer_query(pad, query)) gst_query_parse_context(query, &context);
    GstVaDisplay* display = nullptr;
    if (context) {
      const char* path = gst_structure_get_string(gst_context_get_structure(context), "path");
      gst_context_get_va_display(context, "obsunix", path, &display);
    }
    gst_query_unref(query);
    gst_object_unref(pad);
    if (!display) return false;
    auto* formats = g_array_new(FALSE, FALSE, sizeof(GstVideoFormat));
    GstVideoFormat format = GST_VIDEO_FORMAT_BGRA;
    g_array_append_val(formats, format);
    allocator = gst_va_allocator_new(display, formats);
    gst_object_unref(display);
    GstVideoInfo info;
    return allocator && gst_video_info_set_format(&info, format, cfg.width, cfg.height) &&
           gst_va_allocator_set_format(allocator, &info, VA_SURFACE_ATTRIB_USAGE_HINT_VPP_READ,
                                       GST_VA_FEATURE_DISABLED);
  }

  bool allocate(Surface& s) {
    s.memory = gst_va_allocator_alloc(allocator);
    if (!s.memory) return false;
    auto display = gst_va_display_get_va_dpy(gst_va_allocator_peek_display(allocator));
    VADRMPRIMESurfaceDescriptor desc{};
    if (vaExportSurfaceHandle(display, gst_va_memory_get_surface(s.memory),
                              VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                              VA_EXPORT_SURFACE_WRITE_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                              &desc) != VA_STATUS_SUCCESS) return false;
    const auto& layer = desc.layers[0];
    if (desc.num_objects != 1 || desc.num_layers != 1 || layer.num_planes != 1 ||
        layer.drm_format != VA_FOURCC('A', 'R', '2', '4')) {
      for (unsigned n = 0; n < desc.num_objects; ++n) ::close(desc.objects[n].fd);
      return false;
    }
    s.target.buffer = {desc.objects[0].fd, layer.offset[0], layer.pitch[0], desc.objects[0].drm_format_modifier};
    return true;
  }

  EncoderTarget* prepare(GstElement* src, const EncoderConfig& cfg) {
    if (current && !current->target.written) enabled = false;  // EGL refused the export
    current = nullptr;
    if (!enabled) return nullptr;
    if (!allocator && !init(src, cfg)) {
      enabled = false;
      return nullptr;
    }
    for (auto& s : pool) {
      if (s.memory && GST_MINI_OBJECT_REFCOUNT_VALUE(s.memory) != 1) continue;
      // VPP may still be reading a surface after dropping its input buffer.
      if (s.memory) {
        auto display = gst_va_display_get_va_dpy(gst_va_allocator_peek_display(allocator));
        if (vaSyncSurface(display, gst_va_memory_get_surface(s.memory)) != VA_STATUS_SUCCESS) continue;
      } else if (!allocate(s)) {
        enabled = false;
        return nullptr;
      }
      current = &s;
      s.target.written = false;
      return &s.target;
    }
    return nullptr;
  }

  GstBuffer* buffer(GstElement* src) {
    const bool direct = current && current->target.written;
    if (direct != va_caps) {
      auto* caps = gst_caps_make_writable(gst_app_src_get_caps(GST_APP_SRC(src)));
      gst_caps_set_features(caps, 0, direct ? gst_caps_features_new("memory:VAMemory", nullptr) : nullptr);
      gst_app_src_set_caps(GST_APP_SRC(src), caps);
      gst_caps_unref(caps);
      va_caps = direct;
    }
    if (!direct) return nullptr;
    GstBuffer* buf = gst_buffer_new();
    gst_buffer_append_memory(buf, gst_memory_ref(current->memory));
    return buf;
  }
};
}  // namespace
#endif

struct EncoderPipeline::Impl {
#ifdef OBSUNIX_MEDIA_HAVE_VA
  VaTargets targets;
#endif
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
  // GPU encoders are never given a size near their limits: an AMD video engine
  // was hung by one, which resets it for every program using it.
  if (c.video && family_of(info.video_element) != Family::Software &&
      (c.width < 256 || c.height < 128 || c.width > 4096 || c.height > 4096)) {
    return std::unexpected(Reason{ErrorKind::Unavailable,
                                  "the picture size is outside what GPU encoders are used for"});
  }
  const std::uint64_t frame_bytes = std::uint64_t{c.width} * c.height * 4;
  std::ostringstream d;
  if (c.video) {
    d << "appsrc name=vsrc format=time is-live=false do-timestamp=false block="
      << (c.blocking ? "true" : "false") << (c.blocking ? "" : " leaky-type=downstream")
      << " max-bytes=" << frame_bytes * 4
      << " caps=video/x-raw,format=BGRA,width=" << c.width << ",height=" << c.height
      << ",framerate=" << c.fps << "/1";
    // The size is repeated so that a GPU converter cannot scale on its own.
    d << " ! " << info.video_convert << ",width=" << c.width << ",height=" << c.height;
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
    tune_hardware_encoder(impl->venc, info.video_element, c);
#ifdef OBSUNIX_MEDIA_HAVE_VA
    impl->targets.enabled = family_of(info.video_element) == Family::Va &&
                            info.video_convert.find("postproc") != std::string::npos;
#endif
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

EncoderTarget* EncoderPipeline::prepare_target() {
#ifdef OBSUNIX_MEDIA_HAVE_VA
  return impl_->targets.prepare(impl_->vsrc, impl_->config);
#else
  return nullptr;
#endif
}

bool EncoderPipeline::push_video(const VideoFrame& frame, MediaTime pts) {
  Impl& i = *impl_;
  if (i.finished.load() || !i.vsrc) return false;
  GstBuffer* buf = nullptr;
#ifdef OBSUNIX_MEDIA_HAVE_VA
  buf = i.targets.buffer(i.vsrc);
#endif
  const bool direct = buf != nullptr;
  if (!buf) {
    if (!frame.storage) return false;
    const auto bytes = frame.storage->bytes();
    auto* holder = new std::shared_ptr<const FrameStorage>(frame.storage);
    buf = gst_buffer_new_wrapped_full(
        GST_MEMORY_FLAG_READONLY, const_cast<std::byte*>(bytes.data()), bytes.size(), 0,
        bytes.size(), holder,
        [](gpointer p) { delete static_cast<std::shared_ptr<const FrameStorage>*>(p); });
  }
  GST_BUFFER_PTS(buf) = to_gst(pts);
  GST_BUFFER_DTS(buf) = GST_BUFFER_PTS(buf);
  GST_BUFFER_DURATION(buf) = GST_SECOND / i.config.fps;
  i.video_pushed.fetch_add(1, std::memory_order_relaxed);
  return gst_app_src_push_buffer(GST_APP_SRC(i.vsrc), buf) == GST_FLOW_OK && direct;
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
