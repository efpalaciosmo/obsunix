#include "obsunix/screencast/pipewire_receiver.hpp"

#include <pipewire/pipewire.h>
#include <spa/debug/types.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/type-info.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>

#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <mutex>
#include <optional>
#include <string>

#include "screen_frame_pool.hpp"

namespace obsunix::screencast {
namespace {

struct FormatMapping {
  PixelFormat format;
  bool padding_alpha;
};

std::optional<FormatMapping> map_format(spa_video_format f) {
  switch (f) {
    case SPA_VIDEO_FORMAT_BGRA: return FormatMapping{PixelFormat::Bgra8, false};
    case SPA_VIDEO_FORMAT_BGRx: return FormatMapping{PixelFormat::Bgra8, true};
    case SPA_VIDEO_FORMAT_RGBA: return FormatMapping{PixelFormat::Rgba8, false};
    case SPA_VIDEO_FORMAT_RGBx: return FormatMapping{PixelFormat::Rgba8, true};
    default: return std::nullopt;
  }
}

void init_pipewire_once() {
  static std::once_flag once;
  std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

class Receiver final : public StreamReceiver {
 public:
  Receiver(const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps)
      : clock_(clock), max_fps_(std::move(max_fps)) {}

  ~Receiver() override {
    if (!loop_) return;
    // Stop the thread first: after this no callback can run, so the objects
    // can be destroyed from here without locking or re-entry.
    stopping_ = true;
    pw_thread_loop_stop(loop_);
    if (stream_) {
      spa_hook_remove(&stream_hook_);
      pw_stream_destroy(stream_);
    }
    if (core_) {
      spa_hook_remove(&core_hook_);
      pw_core_disconnect(core_);  // closes the remote descriptor
    }
    if (context_) pw_context_destroy(context_);
    pw_thread_loop_destroy(loop_);
  }

  void connect(UniqueFd remote, std::uint32_t node_id,
               std::weak_ptr<StreamListener> listener) override {
    listener_ = std::move(listener);
    init_pipewire_once();

    loop_ = pw_thread_loop_new("obsunix-screencast", nullptr);
    if (!loop_) return report_unavailable("Could not create the PipeWire thread loop");
    context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
    if (!context_) return report_unavailable("Could not create a PipeWire context");
    if (pw_thread_loop_start(loop_) < 0) return report_unavailable("Could not start PipeWire");

    pw_thread_loop_lock(loop_);
    // The core takes the descriptor and closes it when it disconnects.
    core_ = pw_context_connect_fd(context_, remote.release(), nullptr, 0);
    if (!core_) {
      pw_thread_loop_unlock(loop_);
      return report_unavailable("Could not connect to the PipeWire remote");
    }
    static const pw_core_events core_events = [] {
      pw_core_events e{};
      e.version = PW_VERSION_CORE_EVENTS;
      e.error = &Receiver::on_core_error;
      return e;
    }();
    pw_core_add_listener(core_, &core_hook_, &core_events, this);

    stream_ = pw_stream_new(
        core_, "obsunix-screen",
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                          PW_KEY_MEDIA_ROLE, "Screen", nullptr));
    if (!stream_) {
      pw_thread_loop_unlock(loop_);
      return report_unavailable("Could not create a PipeWire stream");
    }
    static const pw_stream_events stream_events = [] {
      pw_stream_events e{};
      e.version = PW_VERSION_STREAM_EVENTS;
      e.state_changed = &Receiver::on_state_changed;
      e.param_changed = &Receiver::on_param_changed;
      e.process = &Receiver::on_process;
      return e;
    }();
    pw_stream_add_listener(stream_, &stream_hook_, &stream_events, this);

    std::uint8_t storage[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const spa_rectangle def_size{1920, 1080}, min_size{1, 1}, max_size{16384, 16384};
    // Frames beyond the rate the media engine composes at are read and copied
    // (33 MB each at 4K) only to be dropped. Ask the compositor for no more
    // than that; a source that is slower is still accepted.
    const spa_fraction max_rate{max_fps_ ? max_fps_->load() : 30u, 1};
    const spa_fraction def_rate = max_rate, min_rate{0, 1};
    // Two offers, preferred first. Some compositors (niri) share DMA-BUFs only;
    // linear ones can be mapped and copied by the CPU, so that is the single
    // modifier we accept. Others share plain memory, which needs no modifier.
    const spa_pod* params[2];
    params[0] = build_format(builder, true, def_size, min_size, max_size, def_rate, min_rate,
                             max_rate);
    params[1] = build_format(builder, false, def_size, min_size, max_size, def_rate, min_rate,
                             max_rate);

    const int rc = pw_stream_connect(
        stream_, PW_DIRECTION_INPUT, node_id,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
        params, 2);
    pw_thread_loop_unlock(loop_);
    if (rc < 0) {
      report_unavailable(std::string("Could not connect to the shared stream: ") + spa_strerror(rc));
    }
  }

 private:
  // ---- PipeWire callbacks (loop thread) ----

  static void on_core_error(void* data, uint32_t id, int, int res, const char* message) {
    auto* self = static_cast<Receiver*>(data);
    if (self->stopping_ || id != PW_ID_CORE) return;
    // The remote went away (compositor or PipeWire restarted).
    if (res == -EPIPE) self->end({ErrorKind::InputLost, "The PipeWire connection closed"});
    else self->end({ErrorKind::Internal, std::string("PipeWire error: ") + (message ? message : "")});
  }

  static void on_state_changed(void* data, pw_stream_state, pw_stream_state state,
                               const char* error) {
    auto* self = static_cast<Receiver*>(data);
    if (self->stopping_) return;
    switch (state) {
      case PW_STREAM_STATE_ERROR:
        self->end({self->announced_ ? ErrorKind::InputLost : ErrorKind::Unavailable,
                   std::string("The shared stream failed") + (error ? std::string(": ") + error : "")});
        break;
      case PW_STREAM_STATE_UNCONNECTED:
        // Only meaningful after we were connected: the node went away.
        if (self->announced_) self->end({ErrorKind::InputLost, "The shared stream ended"});
        break;
      case PW_STREAM_STATE_STREAMING:
        self->announce();
        break;
      default: break;
    }
  }

  static constexpr std::uint64_t kModifierLinear = 0;  // DRM_FORMAT_MOD_LINEAR

  static const spa_pod* build_format(spa_pod_builder& b, bool dmabuf, const spa_rectangle& def_size,
                                     const spa_rectangle& min_size, const spa_rectangle& max_size,
                                     const spa_fraction& def_rate, const spa_fraction& min_rate,
                                     const spa_fraction& max_rate) {
    spa_pod_frame object;
    spa_pod_builder_push_object(&b, &object, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                        SPA_FORMAT_VIDEO_format,
                        SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                                               SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx,
                                               SPA_VIDEO_FORMAT_RGBA),
                        0);
    if (dmabuf) {
      // Mandatory: a producer that cannot give linear buffers must not match.
      spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
      spa_pod_builder_long(&b, static_cast<std::int64_t>(kModifierLinear));
    }
    spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size,
                        SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
                        SPA_FORMAT_VIDEO_framerate,
                        SPA_POD_CHOICE_RANGE_Fraction(&def_rate, &min_rate, &max_rate), 0);
    return static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &object));
  }

  static void on_param_changed(void* data, uint32_t id, const spa_pod* param) {
    auto* self = static_cast<Receiver*>(data);
    if (self->stopping_ || !param || id != SPA_PARAM_Format) return;

    spa_video_info info{};
    if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0 ||
        info.media_type != SPA_MEDIA_TYPE_video || info.media_subtype != SPA_MEDIA_SUBTYPE_raw ||
        spa_format_video_raw_parse(param, &info.info.raw) < 0) {
      return;
    }
    const auto mapped = map_format(info.info.raw.format);
    if (!mapped) {
      self->end({ErrorKind::Unavailable, "The compositor chose an unsupported pixel format"});
      return;
    }
    StreamFormat f;
    f.width = info.info.raw.size.width;
    f.height = info.info.raw.size.height;
    f.pixel_format = mapped->format;
    f.padding_alpha = mapped->padding_alpha;
    f.description = std::string(spa_debug_type_find_short_name(spa_type_video_format,
                                                               info.info.raw.format)) +
                    " " + std::to_string(f.width) + "x" + std::to_string(f.height) +
                    ", memory-backed";
    const bool dmabuf = (info.info.raw.flags & SPA_VIDEO_FLAG_MODIFIER) != 0;
    if (dmabuf && info.info.raw.modifier != kModifierLinear) {
      self->end({ErrorKind::Unavailable, "The compositor chose a tiled buffer layout"});
      return;
    }
    if (dmabuf) f.description.replace(f.description.find("memory-backed"), 13, "DMA-BUF (linear)");
    self->format_ = f;
    self->dmabuf_ = dmabuf;

    // Buffers of the kind that was negotiated, and a header with timestamps.
    std::uint8_t storage[512];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const spa_pod* params[2];
    params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_dataType,
        SPA_POD_CHOICE_FLAGS_Int(dmabuf ? (1 << SPA_DATA_DmaBuf)
                                        : ((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd)))));
    params[1] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
        SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_header))));
    pw_stream_update_params(self->stream_, params, 2);
  }

  static void on_process(void* data) {
    auto* self = static_cast<Receiver*>(data);
    if (self->stopping_) return;
    // Keep only the newest queued buffer; older ones go straight back.
    pw_buffer* newest = nullptr;
    while (pw_buffer* next = pw_stream_dequeue_buffer(self->stream_)) {
      if (newest) pw_stream_queue_buffer(self->stream_, newest);
      newest = next;
    }
    if (!newest) return;
    self->deliver(newest->buffer);
    pw_stream_queue_buffer(self->stream_, newest);
  }

  // ---- helpers (loop thread) ----

  void deliver(const spa_buffer* buffer) {
    if (!format_ || !announced_ || buffer->n_datas < 1) return;
    const spa_data& d = buffer->datas[0];
    if (!d.chunk) return;
    if (d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) return;
    // A DMA-BUF's chunk and maxsize are placeholders for some producers (niri
    // reports 1 for both), so only plain memory buffers are checked against them.
    if (!dmabuf_ && d.chunk->size == 0) return;

    const std::uint32_t stride =
        d.chunk->stride > 0 ? static_cast<std::uint32_t>(d.chunk->stride) : format_->width * 4;
    const std::size_t needed = static_cast<std::size_t>(stride) * format_->height;
    const std::size_t offset = d.chunk->offset;

    // A DMA-BUF is not mapped by PipeWire: map it for reading, bracketed by the
    // sync ioctls so the GPU's writes are visible, and unmap when done.
    const void* base = d.data;
    std::size_t available = d.maxsize;
    void* mapped = MAP_FAILED;
    std::size_t mapped_size = 0;
    bool synced = false;
    const int fd = static_cast<int>(d.fd);
    if (dmabuf_) {
      if (d.type != SPA_DATA_DmaBuf || fd < 0) return;
      const off_t real = ::lseek(fd, 0, SEEK_END);  // the buffer's true size
      if (real <= 0) return;
      available = static_cast<std::size_t>(real);
      if (offset > available || needed > available - offset) return;
      mapped_size = available;
      mapped = ::mmap(nullptr, mapped_size, PROT_READ, MAP_SHARED, fd, 0);
      if (mapped == MAP_FAILED) return;
      dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
      synced = ::ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) == 0;
      base = mapped;
    }
    struct Unmap {
      void* mapped;
      std::size_t size;
      int fd;
      bool synced;
      ~Unmap() {
        if (mapped == MAP_FAILED) return;
        if (synced) {
          dma_buf_sync sync{DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ};
          ::ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
        }
        ::munmap(mapped, size);
      }
    } unmap{mapped, mapped_size, fd, synced};
    if (!base || offset > available || needed > available - offset) return;

    auto storage = frame_pool_.copy({static_cast<const std::byte*>(base) + offset, needed});

    MediaTime pts = clock_.now();
    if (const auto* h = static_cast<const spa_meta_header*>(
            spa_buffer_find_meta_data(buffer, SPA_META_Header, sizeof(spa_meta_header)))) {
      // CLOCK_MONOTONIC nanoseconds, the same timeline as SteadyClock. Some
      // compositors report 0; those frames take the arrival time instead.
      if (h->pts > 0) pts = MediaTime(h->pts);
    }

    VideoFrame frame;
    frame.width = format_->width;
    frame.height = format_->height;
    frame.format = format_->pixel_format;
    frame.pts = pts;
    frame.planes[0] = {0, stride};
    frame.storage = std::move(storage);
    if (auto l = listener_.lock()) l->frame(frame);
  }

  void announce() {
    if (announced_ || !format_) return;
    announced_ = true;
    if (auto l = listener_.lock()) l->connected(*format_);
  }

  void end(Reason reason) {
    if (ended_.exchange(true)) return;
    if (auto l = listener_.lock()) l->ended(std::move(reason));
  }

  // Failure during connect(): reported once, from the caller's thread.
  void report_unavailable(std::string message) {
    end({ErrorKind::Unavailable, std::move(message)});
  }

  const Clock& clock_;
  std::shared_ptr<const std::atomic<std::uint32_t>> max_fps_;
  std::weak_ptr<StreamListener> listener_;
  pw_thread_loop* loop_ = nullptr;
  pw_context* context_ = nullptr;
  pw_core* core_ = nullptr;
  pw_stream* stream_ = nullptr;
  spa_hook core_hook_{};
  spa_hook stream_hook_{};
  std::atomic<bool> stopping_{false};
  std::optional<StreamFormat> format_;
  ScreenFramePool frame_pool_;
  bool announced_ = false;
  bool dmabuf_ = false;
  std::atomic<bool> ended_{false};
};

class Factory final : public StreamReceiverFactory {
 public:
  Factory(const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps)
      : clock_(clock), max_fps_(std::move(max_fps)) {}
  std::shared_ptr<StreamReceiver> create() override {
    return std::make_shared<Receiver>(clock_, max_fps_);
  }

 private:
  const Clock& clock_;
  std::shared_ptr<const std::atomic<std::uint32_t>> max_fps_;
};

}  // namespace

std::shared_ptr<StreamReceiverFactory> make_pipewire_receiver_factory(
    const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps) {
  return std::make_shared<Factory>(clock, std::move(max_fps));
}

}  // namespace obsunix::screencast
