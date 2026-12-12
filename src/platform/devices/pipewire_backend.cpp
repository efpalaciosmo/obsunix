#include "obsunix/devices/pipewire_backend.hpp"

#include "obsunix/devices/video_convert.hpp"

#include <pipewire/pipewire.h>
#include <spa/debug/types.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/type-info.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace obsunix::devices {
namespace {

constexpr std::uint32_t kAudioRate = 48000;
constexpr std::uint32_t kAudioChannels = 2;

void init_pipewire_once() {
  static std::once_flag once;
  std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

bool in_sandbox() { return std::filesystem::exists("/.flatpak-info"); }

const char* media_class_for(SourceSlot slot) {
  if (slot == SourceSlot::Camera) return "Video/Source";
  // System audio is captured from an output's monitor.
  return slot == SourceSlot::SystemAudio ? "Audio/Sink" : "Audio/Source";
}

const char* default_label_for(SourceSlot slot) {
  if (slot == SourceSlot::Camera) return "Default camera";
  return slot == SourceSlot::SystemAudio ? "Default output" : "Default microphone";
}

std::string noun_for(SourceSlot slot) {
  if (slot == SourceSlot::Camera) return "The camera";
  return slot == SourceSlot::SystemAudio ? "The system audio" : "The microphone";
}

// ---- device directory ----------------------------------------------------------

// A registry view of one PipeWire remote: the nodes of one media class, kept
// current by the registry events. Used for listing and for resolving labels.
class Directory {
 public:
  ~Directory() {
    if (!loop_) return;
    pw_thread_loop_stop(loop_);
    if (registry_) {
      spa_hook_remove(&registry_hook_);
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry_));
    }
    if (core_) {
      spa_hook_remove(&core_hook_);
      pw_core_disconnect(core_);
    }
    if (context_) pw_context_destroy(context_);
    pw_thread_loop_destroy(loop_);
  }

  // `fd` is taken when >= 0; otherwise the default socket is used. Returns
  // false with `error` set when there is no PipeWire to talk to.
  bool connect(int fd, const char* media_class, std::string* error) {
    media_class_ = media_class;
    init_pipewire_once();
    loop_ = pw_thread_loop_new("obsunix-devices", nullptr);
    if (!loop_) return fail(fd, error, "Could not create the PipeWire thread loop");
    context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
    if (!context_) return fail(fd, error, "Could not create a PipeWire context");
    if (pw_thread_loop_start(loop_) < 0) return fail(fd, error, "Could not start PipeWire");

    pw_thread_loop_lock(loop_);
    core_ = fd >= 0 ? pw_context_connect_fd(context_, fd, nullptr, 0)
                    : pw_context_connect(context_, nullptr, 0);
    if (!core_) {
      pw_thread_loop_unlock(loop_);
      if (error) *error = "PipeWire is not reachable";
      return false;
    }
    static const pw_core_events core_events = [] {
      pw_core_events e{};
      e.version = PW_VERSION_CORE_EVENTS;
      e.done = &Directory::on_done;
      return e;
    }();
    pw_core_add_listener(core_, &core_hook_, &core_events, this);
    registry_ = pw_core_get_registry(core_, PW_VERSION_REGISTRY, 0);
    static const pw_registry_events registry_events = [] {
      pw_registry_events e{};
      e.version = PW_VERSION_REGISTRY_EVENTS;
      e.global = &Directory::on_global;
      e.global_remove = &Directory::on_global_remove;
      return e;
    }();
    pw_registry_add_listener(registry_, &registry_hook_, &registry_events, this);

    // Everything that exists now has been announced once the server answers.
    sync_seq_ = pw_core_sync(core_, PW_ID_CORE, 0);
    const timespec timeout = deadline(2);
    while (!synced_) {
      if (pw_thread_loop_timed_wait_full(loop_, &timeout) != 0) break;
    }
    pw_thread_loop_unlock(loop_);
    return true;
  }

  std::vector<DeviceInfo> list() {
    std::vector<DeviceInfo> out;
    std::lock_guard lock(mu_);
    for (const auto& n : nodes_) out.push_back({n.name, n.label});
    return out;
  }

  std::optional<std::string> label_of(const std::string& name) {
    std::lock_guard lock(mu_);
    for (const auto& n : nodes_) {
      if (n.name == name) return n.label;
    }
    return std::nullopt;
  }

 private:
  struct Node {
    std::uint32_t id;
    std::string name;
    std::string label;
  };

  bool fail(int fd, std::string* error, const char* message) {
    if (fd >= 0) ::close(fd);
    if (error) *error = message;
    return false;
  }

  static timespec deadline(int seconds) {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += seconds;
    return t;
  }

  static void on_done(void* data, uint32_t id, int seq) {
    auto* self = static_cast<Directory*>(data);
    if (id == PW_ID_CORE && seq == self->sync_seq_) {
      self->synced_ = true;
      pw_thread_loop_signal(self->loop_, false);
    }
  }

  static void on_global(void* data, uint32_t id, uint32_t, const char* type, uint32_t,
                        const spa_dict* props) {
    auto* self = static_cast<Directory*>(data);
    if (!props || std::strcmp(type, PW_TYPE_INTERFACE_Node) != 0) return;
    const char* klass = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
    const char* name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
    if (!klass || !name || self->media_class_ != klass) return;
    const char* label = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
    if (!label) label = spa_dict_lookup(props, PW_KEY_NODE_NICK);
    std::lock_guard lock(self->mu_);
    self->nodes_.push_back({id, name, label ? label : name});
  }

  static void on_global_remove(void* data, uint32_t id) {
    auto* self = static_cast<Directory*>(data);
    std::lock_guard lock(self->mu_);
    std::erase_if(self->nodes_, [id](const Node& n) { return n.id == id; });
  }

  std::string media_class_;
  pw_thread_loop* loop_ = nullptr;
  pw_context* context_ = nullptr;
  pw_core* core_ = nullptr;
  pw_registry* registry_ = nullptr;
  spa_hook core_hook_{};
  spa_hook registry_hook_{};
  int sync_seq_ = 0;
  bool synced_ = false;  // loop thread, under the loop lock
  std::mutex mu_;
  std::vector<Node> nodes_;
};

// ---- one capture stream --------------------------------------------------------

// How a negotiated video format reaches us and becomes BGRA.
enum class VideoKind { Bgra, Rgba, Yuy2, Nv12, Mjpeg };

struct FormatMapping {
  VideoKind kind;
  bool padding_alpha;  // BGRx/RGBx: the fourth byte is padding, not alpha
};

std::optional<FormatMapping> map_video_format(spa_video_format f) {
  switch (f) {
    case SPA_VIDEO_FORMAT_BGRA: return FormatMapping{VideoKind::Bgra, false};
    case SPA_VIDEO_FORMAT_BGRx: return FormatMapping{VideoKind::Bgra, true};
    case SPA_VIDEO_FORMAT_RGBA: return FormatMapping{VideoKind::Rgba, false};
    case SPA_VIDEO_FORMAT_RGBx: return FormatMapping{VideoKind::Rgba, true};
    case SPA_VIDEO_FORMAT_YUY2: return FormatMapping{VideoKind::Yuy2, false};
    case SPA_VIDEO_FORMAT_NV12: return FormatMapping{VideoKind::Nv12, false};
    default: return std::nullopt;
  }
}

// Connects to one device and delivers what it produces. It owns its own PipeWire
// connection and thread, so replacing a device never disturbs the one in use.
// The connection is made on a worker thread because the camera portal can wait
// for the user.
class Capture final : public DeviceStream {
 public:
  Capture(SourceSlot slot, std::string device_id, std::string label, const Clock& clock,
          std::shared_ptr<CameraPortal> portal, std::shared_ptr<std::atomic<bool>> access_granted,
          bool flip_horizontal, std::weak_ptr<DeviceListener> listener)
      : slot_(slot), device_id_(std::move(device_id)), label_(std::move(label)), clock_(clock),
        portal_(std::move(portal)), access_granted_(std::move(access_granted)),
        flip_horizontal_(flip_horizontal), listener_(std::move(listener)),
        worker_([this] { start(); }) {}

  ~Capture() override {
    cancel_ = true;
    worker_.join();  // after this nothing else creates PipeWire objects
    if (!loop_) return;
    // Stop the thread first: no callback can run afterwards, so the objects
    // are destroyed from here without locking or re-entry.
    stopping_ = true;
    pw_thread_loop_stop(loop_);
    if (stream_) {
      spa_hook_remove(&stream_hook_);
      pw_stream_destroy(stream_);
    }
    if (core_) {
      spa_hook_remove(&core_hook_);
      pw_core_disconnect(core_);
    }
    if (context_) pw_context_destroy(context_);
    pw_thread_loop_destroy(loop_);
  }

 private:
  // ---- worker thread ----

  void start() {
    init_pipewire_once();
    int fd = -1;  // -1: the default PipeWire socket
    if (slot_ == SourceSlot::Camera) {
      if (portal_) {
        auto remote = portal_->open_remote(cancel_);
        if (!remote) {
          if (remote.error().kind == ErrorKind::Cancelled && cancel_) return;
          return end(remote.error());
        }
        fd = *remote;
        access_granted_->store(true);
      } else if (in_sandbox()) {
        return end({ErrorKind::Unavailable, "The camera needs the desktop's camera portal"});
      }
    }
    if (cancel_) {
      if (fd >= 0) ::close(fd);
      return;
    }

    loop_ = pw_thread_loop_new(slot_ == SourceSlot::Camera        ? "obsunix-camera"
                               : slot_ == SourceSlot::SystemAudio ? "obsunix-system"
                                                                  : "obsunix-mic",
                               nullptr);
    if (!loop_) return abort_connect(fd, "Could not create the PipeWire thread loop");
    context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
    if (!context_) return abort_connect(fd, "Could not create a PipeWire context");
    if (pw_thread_loop_start(loop_) < 0) return abort_connect(fd, "Could not start PipeWire");

    pw_thread_loop_lock(loop_);
    core_ = fd >= 0 ? pw_context_connect_fd(context_, fd, nullptr, 0)
                    : pw_context_connect(context_, nullptr, 0);
    if (!core_) {
      pw_thread_loop_unlock(loop_);
      return end({ErrorKind::Unavailable, slot_ == SourceSlot::Camera
                                              ? "Could not connect to the camera"
                                              : "Could not connect to the audio system "
                                                "(PipeWire is not reachable)"});
    }
    static const pw_core_events core_events = [] {
      pw_core_events e{};
      e.version = PW_VERSION_CORE_EVENTS;
      e.error = &Capture::on_core_error;
      return e;
    }();
    pw_core_add_listener(core_, &core_hook_, &core_events, this);

    const bool video = slot_ == SourceSlot::Camera;
    pw_properties* props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, video ? "Video" : "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, video ? "Camera" : "Production", nullptr);
    if (slot_ == SourceSlot::SystemAudio) {
      pw_properties_set(props, PW_KEY_STREAM_CAPTURE_SINK, "true");
    }
    if (device_id_ != kDefaultDevice) {
      // An explicit choice is not silently replaced by another device.
      pw_properties_set(props, PW_KEY_TARGET_OBJECT, device_id_.c_str());
      pw_properties_set(props, PW_KEY_NODE_DONT_RECONNECT, "true");
    }
    stream_ = pw_stream_new(core_,
                            video                               ? "obsunix-camera"
                            : slot_ == SourceSlot::SystemAudio ? "obsunix-system-audio"
                                                               : "obsunix-microphone",
                            props);
    if (!stream_) {
      pw_thread_loop_unlock(loop_);
      return end({ErrorKind::Unavailable, "Could not create a PipeWire stream"});
    }
    static const pw_stream_events stream_events = [] {
      pw_stream_events e{};
      e.version = PW_VERSION_STREAM_EVENTS;
      e.state_changed = &Capture::on_state_changed;
      e.param_changed = &Capture::on_param_changed;
      e.process = &Capture::on_process;
      return e;
    }();
    pw_stream_add_listener(stream_, &stream_hook_, &stream_events, this);

    std::uint8_t storage[2048];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const spa_pod* params[2];
    int n_params = 1;
    if (video) {
      // The camera's own formats, best first. PipeWire does not convert video
      // for a client, so what is offered is what must be handled: Motion-JPEG
      // (the sizes people use) when a decoder is built, then raw YUV and RGB.
      const spa_rectangle def_size{1280, 720}, min_size{160, 120}, max_size{1920, 1080};
      const spa_fraction def_rate{30, 1}, min_rate{0, 1}, max_rate{120, 1};
      n_params = 0;
      decoder_ = make_mjpeg_decoder();
      mjpeg_ = decoder_ != nullptr;
      if (mjpeg_) {
        params[n_params++] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_mjpg),
            SPA_FORMAT_VIDEO_size,
            SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
            SPA_FORMAT_VIDEO_framerate,
            SPA_POD_CHOICE_RANGE_Fraction(&def_rate, &min_rate, &max_rate)));
      }
      params[n_params++] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
          &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
          SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
          SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
          SPA_FORMAT_VIDEO_format,
          SPA_POD_CHOICE_ENUM_Id(7, SPA_VIDEO_FORMAT_YUY2, SPA_VIDEO_FORMAT_YUY2,
                                 SPA_VIDEO_FORMAT_NV12, SPA_VIDEO_FORMAT_BGRA,
                                 SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_RGBA,
                                 SPA_VIDEO_FORMAT_RGBx),
          SPA_FORMAT_VIDEO_size,
          SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
          SPA_FORMAT_VIDEO_framerate,
          SPA_POD_CHOICE_RANGE_Fraction(&def_rate, &min_rate, &max_rate)));
    } else {
      spa_audio_info_raw info{};
      info.format = SPA_AUDIO_FORMAT_F32;
      info.rate = kAudioRate;
      info.channels = kAudioChannels;
      info.position[0] = SPA_AUDIO_CHANNEL_FL;
      info.position[1] = SPA_AUDIO_CHANNEL_FR;
      params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
    }
    const int rc = pw_stream_connect(
        stream_, PW_DIRECTION_INPUT, PW_ID_ANY,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
        params, static_cast<uint32_t>(n_params));
    pw_thread_loop_unlock(loop_);
    if (rc < 0) {
      end({ErrorKind::Unavailable, std::string("Could not connect to the device: ") +
                                       spa_strerror(rc)});
    }
  }

  void abort_connect(int fd, const char* message) {
    if (fd >= 0) ::close(fd);
    end({ErrorKind::Unavailable, message});
  }

  // ---- PipeWire callbacks (loop thread) ----

  static void on_core_error(void* data, uint32_t id, int, int res, const char* message) {
    auto* self = static_cast<Capture*>(data);
    if (self->stopping_ || id != PW_ID_CORE) return;
    if (res == -EPIPE) {
      self->end({ErrorKind::InputLost, "The PipeWire connection closed"});
    } else {
      self->end({ErrorKind::Internal,
                 std::string("PipeWire error: ") + (message ? message : "")});
    }
  }

  static void on_state_changed(void* data, pw_stream_state, pw_stream_state state,
                               const char* error) {
    auto* self = static_cast<Capture*>(data);
    if (self->stopping_) return;
    switch (state) {
      case PW_STREAM_STATE_ERROR:
        self->end({self->announced_ ? ErrorKind::InputLost : ErrorKind::Unavailable,
                   noun_for(self->slot_) + " stopped working" + (error ? std::string(": ") + error : "")});
        break;
      case PW_STREAM_STATE_UNCONNECTED:
        // After streaming started: the device went away.
        if (self->announced_) {
          self->end({ErrorKind::InputLost, noun_for(self->slot_) + " was disconnected"});
        }
        break;
      case PW_STREAM_STATE_STREAMING:
        self->announce();
        break;
      default: break;
    }
  }

  static void on_param_changed(void* data, uint32_t id, const spa_pod* param) {
    auto* self = static_cast<Capture*>(data);
    if (self->stopping_ || !param || id != SPA_PARAM_Format) return;

    std::uint8_t storage[512];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    if (self->slot_ != SourceSlot::Camera) {
      spa_audio_info_raw info{};
      if (spa_format_audio_raw_parse(param, &info) < 0 || info.format != SPA_AUDIO_FORMAT_F32 ||
          info.channels != kAudioChannels) {
        self->end({ErrorKind::Unavailable, "The audio system chose an unsupported format"});
        return;
      }
      const auto* header = static_cast<const spa_pod*>(spa_pod_builder_add_object(
          &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
          SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
          SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_header))));
      pw_stream_update_params(self->stream_, &header, 1);
      return;
    }

    spa_video_info info{};
    if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0 ||
        info.media_type != SPA_MEDIA_TYPE_video) {
      return;
    }
    if (info.media_subtype == SPA_MEDIA_SUBTYPE_mjpg) {
      if (spa_format_video_mjpg_parse(param, &info.info.mjpg) < 0) return;
      self->kind_ = VideoKind::Mjpeg;
      self->width_ = info.info.mjpg.size.width;
      self->height_ = info.info.mjpg.size.height;
      self->padding_alpha_ = false;
    } else if (info.media_subtype == SPA_MEDIA_SUBTYPE_raw &&
               spa_format_video_raw_parse(param, &info.info.raw) >= 0) {
      const auto mapped = map_video_format(info.info.raw.format);
      if (!mapped) {
        self->end({ErrorKind::Unavailable, "The camera produced an unsupported pixel format"});
        return;
      }
      self->kind_ = mapped->kind;
      self->width_ = info.info.raw.size.width;
      self->height_ = info.info.raw.size.height;
      self->padding_alpha_ = mapped->padding_alpha;
    } else {
      return;
    }

    const spa_pod* params[2];
    params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_dataType,
        SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
    params[1] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_header))));
    pw_stream_update_params(self->stream_, params, 2);
  }

  static void on_process(void* data) {
    auto* self = static_cast<Capture*>(data);
    if (self->stopping_) return;
    if (self->slot_ != SourceSlot::Camera) {
      // Audio is never skipped: deliver every queued block, oldest first.
      while (pw_buffer* buffer = pw_stream_dequeue_buffer(self->stream_)) {
        self->deliver_audio(buffer->buffer);
        pw_stream_queue_buffer(self->stream_, buffer);
      }
      return;
    }
    // Video keeps only the newest queued frame; older ones go straight back.
    pw_buffer* newest = nullptr;
    while (pw_buffer* next = pw_stream_dequeue_buffer(self->stream_)) {
      if (newest) pw_stream_queue_buffer(self->stream_, newest);
      newest = next;
    }
    if (!newest) return;
    self->deliver_video(newest->buffer);
    pw_stream_queue_buffer(self->stream_, newest);
  }

  // ---- helpers (loop thread) ----

  void deliver_audio(const spa_buffer* buffer) {
    if (!announced_ || buffer->n_datas < 1) return;
    const spa_data& d = buffer->datas[0];
    if (!d.data || !d.chunk || d.chunk->size == 0) return;
    const std::size_t frame_bytes = sizeof(float) * kAudioChannels;
    const std::size_t offset = d.chunk->offset;
    if (offset > d.maxsize) return;
    const std::size_t bytes = std::min<std::size_t>(d.chunk->size, d.maxsize - offset);
    const std::size_t frames = bytes / frame_bytes;
    if (frames == 0) return;

    auto samples = std::make_shared<std::vector<float>>(frames * kAudioChannels);
    std::memcpy(samples->data(), static_cast<const std::uint8_t*>(d.data) + offset,
                frames * frame_bytes);
    AudioBlock block;
    block.sample_rate = kAudioRate;
    block.layout = ChannelLayout::Stereo;
    block.frame_count = static_cast<std::uint32_t>(frames);
    // Prefer the capture timestamp to callback timing for clock recovery.
    // Without a header the block ends about now.
    block.pts = clock_.now() - std::chrono::nanoseconds(
                                   std::int64_t{1'000'000'000} * static_cast<std::int64_t>(frames) /
                                   kAudioRate);
    if (const auto* hdr = static_cast<const spa_meta_header*>(
            spa_buffer_find_meta_data(buffer, SPA_META_Header, sizeof(spa_meta_header)))) {
      if (hdr->pts > 0) block.pts = MediaTime(hdr->pts);
    }
    block.samples = std::move(samples);
    if (auto l = listener_.lock()) l->audio(block);
  }

  void deliver_video(const spa_buffer* buffer) {
    if (!announced_ || buffer->n_datas < 1 || width_ == 0) return;
    const spa_data& d = buffer->datas[0];
    if (!d.data || !d.chunk || d.chunk->size == 0 ||
        (d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED)) {
      return;
    }
    const std::size_t offset = d.chunk->offset;
    if (offset >= d.maxsize) return;
    const auto* src = static_cast<const std::uint8_t*>(d.data) + offset;
    const std::size_t avail = std::min<std::size_t>(d.chunk->size, d.maxsize - offset);
    const std::size_t stride_in = d.chunk->stride > 0 ? static_cast<std::size_t>(d.chunk->stride) : 0;

    std::uint32_t w = width_, h = height_;
    std::vector<std::byte> out;
    switch (kind_) {
      case VideoKind::Mjpeg: {
        if (!decoder_ || !decoder_->decode(src, avail, out, w, h)) return;  // drop a bad frame
        break;
      }
      case VideoKind::Yuy2: {
        const std::size_t stride = stride_in ? stride_in : std::size_t{w} * 2;
        if (stride * h > avail || stride < std::size_t{w} * 2) return;
        out.resize(std::size_t{w} * h * 4);
        yuy2_to_bgra(src, stride, w, h, reinterpret_cast<std::uint8_t*>(out.data()), w * 4);
        break;
      }
      case VideoKind::Nv12: {
        const std::size_t stride = stride_in ? stride_in : w;
        const std::uint8_t* uv;
        std::size_t uv_stride = stride;
        if (buffer->n_datas >= 2 && buffer->datas[1].data && buffer->datas[1].chunk) {
          uv = static_cast<const std::uint8_t*>(buffer->datas[1].data) + buffer->datas[1].chunk->offset;
          if (buffer->datas[1].chunk->stride > 0) uv_stride = static_cast<std::size_t>(buffer->datas[1].chunk->stride);
        } else {
          if (stride * h + uv_stride * ((h + 1) / 2) > avail) return;
          uv = src + stride * h;  // one block: the UV plane follows the Y plane
        }
        if (stride < w) return;
        out.resize(std::size_t{w} * h * 4);
        nv12_to_bgra(src, stride, uv, uv_stride, w, h, reinterpret_cast<std::uint8_t*>(out.data()),
                     w * 4);
        break;
      }
      case VideoKind::Bgra:
      case VideoKind::Rgba: {
        const std::size_t stride = stride_in ? stride_in : std::size_t{w} * 4;
        if (stride * h > avail || stride < std::size_t{w} * 4) return;
        out.resize(std::size_t{w} * h * 4);
        for (std::uint32_t row = 0; row < h; ++row) {
          std::memcpy(out.data() + std::size_t{row} * w * 4, src + row * stride, std::size_t{w} * 4);
        }
        if (padding_alpha_) {
          // The fourth byte is padding, not alpha; a camera overlay must be opaque.
          for (std::size_t i = 3; i < out.size(); i += 4) out[i] = std::byte{0xFF};
        }
        break;
      }
    }

    if (flip_horizontal_) {
      flip_horizontal_4bpp(reinterpret_cast<std::uint8_t*>(out.data()), std::size_t{w} * 4, w, h);
    }

    MediaTime pts = clock_.now();
    if (const auto* hdr = static_cast<const spa_meta_header*>(
            spa_buffer_find_meta_data(buffer, SPA_META_Header, sizeof(spa_meta_header)))) {
      if (hdr->pts > 0) pts = MediaTime(hdr->pts);  // CLOCK_MONOTONIC, as SteadyClock
    }
    VideoFrame frame;
    frame.width = w;
    frame.height = h;
    frame.format = kind_ == VideoKind::Rgba ? PixelFormat::Rgba8 : PixelFormat::Bgra8;
    frame.pts = pts;
    frame.planes[0] = {0, w * 4};
    frame.storage = std::make_shared<MemoryFrameStorage>(std::move(out));
    if (auto l = listener_.lock()) l->video(frame);
  }

  void announce() {
    if (announced_) return;
    announced_ = true;
    if (auto l = listener_.lock()) l->opened(label_);
  }

  void end(Reason reason) {
    if (ended_.exchange(true)) return;
    if (auto l = listener_.lock()) l->ended(std::move(reason));
  }

  const SourceSlot slot_;
  const std::string device_id_;
  const std::string label_;
  const Clock& clock_;
  std::shared_ptr<CameraPortal> portal_;
  std::shared_ptr<std::atomic<bool>> access_granted_;
  const bool flip_horizontal_;
  std::weak_ptr<DeviceListener> listener_;

  pw_thread_loop* loop_ = nullptr;
  pw_context* context_ = nullptr;
  pw_core* core_ = nullptr;
  pw_stream* stream_ = nullptr;
  spa_hook core_hook_{};
  spa_hook stream_hook_{};
  std::atomic<bool> cancel_{false};
  std::atomic<bool> stopping_{false};
  std::atomic<bool> ended_{false};
  bool announced_ = false;  // loop thread
  std::uint32_t width_ = 0, height_ = 0;
  VideoKind kind_ = VideoKind::Bgra;
  bool padding_alpha_ = false;
  std::unique_ptr<MjpegDecoder> decoder_;  // loop thread; set before streaming starts
  bool mjpeg_ = false;                     // whether the decoder exists
  std::thread worker_;  // last: starts running start() as soon as it is built
};

// ---- the backend ---------------------------------------------------------------

class Backend final : public DeviceBackend {
 public:
  Backend(SourceSlot slot, const Clock& clock, std::shared_ptr<CameraPortal> portal,
          bool flip_horizontal = false)
      : slot_(slot), clock_(clock), portal_(std::move(portal)), flip_horizontal_(flip_horizontal),
        camera_access_(std::make_shared<std::atomic<bool>>(false)) {}

  std::vector<DeviceInfo> list() override {
    const char* default_label = default_label_for(slot_);
    std::vector<DeviceInfo> out;
    if (auto* dir = directory()) {
      auto nodes = dir->list();
      if (!nodes.empty()) {
        out.push_back({kDefaultDevice, default_label});
        for (auto& n : nodes) out.push_back(std::move(n));
      }
    } else if (slot_ == SourceSlot::Camera && portal_ && portal_->camera_present()) {
      // Access has not been granted yet, so the cameras cannot be listed; the
      // default entry is what asks for it.
      out.push_back({kDefaultDevice, default_label});
    }
    return out;
  }

  std::shared_ptr<DeviceStream> open(const std::string& device_id,
                                     std::weak_ptr<DeviceListener> listener) override {
    std::string label = default_label_for(slot_);
    if (device_id != kDefaultDevice) {
      label = device_id;
      std::lock_guard lock(mu_);
      if (directory_) {
        if (auto l = directory_->label_of(device_id)) label = *l;
      }
    }
    return std::make_shared<Capture>(slot_, device_id, std::move(label), clock_, portal_,
                                     camera_access_, flip_horizontal_, std::move(listener));
  }

 private:
  // The directory of the remote that shows this slot's devices. The microphone
  // one is created on first use. The camera one needs the portal's remote, which
  // is only requested after a camera was opened with the user's consent; the
  // portal remembers that answer, so asking again does not prompt and never
  // blocks the caller on a dialog.
  Directory* directory() {
    std::lock_guard lock(mu_);
    if (directory_) return directory_.get();
    int fd = -1;
    if (slot_ == SourceSlot::Camera) {
      if (!camera_access_->load()) return nullptr;
      if (portal_) {
        static const std::atomic<bool> never{false};
        auto remote = portal_->open_remote(never);
        if (!remote) {
          camera_access_->store(false);  // revoked since: back to asking on open
          return nullptr;
        }
        fd = *remote;
      } else if (in_sandbox()) {
        return nullptr;
      }
    }
    auto dir = std::make_unique<Directory>();
    std::string error;
    if (!dir->connect(fd, media_class_for(slot_), &error)) return nullptr;
    directory_ = std::move(dir);
    return directory_.get();
  }

  const SourceSlot slot_;
  const Clock& clock_;
  std::shared_ptr<CameraPortal> portal_;
  const bool flip_horizontal_;
  std::shared_ptr<std::atomic<bool>> camera_access_;  // shared with the captures
  std::mutex mu_;
  std::unique_ptr<Directory> directory_;
};

}  // namespace

std::shared_ptr<DeviceBackend> make_pipewire_microphone_backend(const Clock& clock) {
  return std::make_shared<Backend>(SourceSlot::Microphone, clock, nullptr);
}

std::shared_ptr<DeviceBackend> make_pipewire_system_audio_backend(const Clock& clock) {
  return std::make_shared<Backend>(SourceSlot::SystemAudio, clock, nullptr);
}

std::shared_ptr<DeviceBackend> make_pipewire_camera_backend(const Clock& clock,
                                                            std::shared_ptr<CameraPortal> portal,
                                                            CameraOptions options) {
  return std::make_shared<Backend>(SourceSlot::Camera, clock, std::move(portal),
                                   options.flip_horizontal);
}

}  // namespace obsunix::devices
