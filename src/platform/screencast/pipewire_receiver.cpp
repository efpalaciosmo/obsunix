#include "obsunix/screencast/pipewire_receiver.hpp"

#include <pipewire/pipewire.h>
#include <spa/debug/types.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/type-info.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>

#include <fcntl.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <map>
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

// The PipeWire buffers that frames still refer to. Owned by the receiver; frames
// can outlive it and then have nothing to give back.
struct Loans {
  std::mutex mutex;         // guards `loop`
  pw_loop* loop = nullptr;  // null once the receiver is going away
  // Loop thread only.
  pw_stream* stream = nullptr;
  std::map<pw_buffer*, std::uint64_t> out;
  std::uint64_t serial = 0;

  struct Return {
    pw_buffer* buffer;
    std::uint64_t serial;
  };

  // On the loop thread. A buffer that was renegotiated away is not in `out`.
  static int give_back(spa_loop*, bool, uint32_t, const void* data, size_t, void* user) {
    auto* self = static_cast<Loans*>(user);
    const auto& r = *static_cast<const Return*>(data);
    const auto found = self->out.find(r.buffer);
    if (found == self->out.end() || found->second != r.serial) return 0;
    self->out.erase(found);
    pw_stream_queue_buffer(self->stream, r.buffer);
    return 0;
  }
};

// A frame that stayed in the compositor's DMA-BUF. It has its own descriptor, so
// the memory is valid however long the frame lives; the pixels are stable until
// the buffer goes back, which happens when this is destroyed.
class DmaBufStorage final : public FrameStorage {
 public:
  DmaBufStorage(UniqueFd fd, DmaBuf buffer, std::size_t size, std::weak_ptr<Loans> loans,
                Loans::Return loan)
      : fd_(std::move(fd)), buffer_(buffer), size_(size), loans_(std::move(loans)), loan_(loan) {
    buffer_.fd = fd_.get();
  }

  ~DmaBufStorage() override {
    if (mapped_ != MAP_FAILED) {
      sync(DMA_BUF_SYNC_END);
      ::munmap(mapped_, mapped_size_);
    }
    if (auto loans = loans_.lock()) {
      std::lock_guard lock(loans->mutex);
      // Queued to the loop, never waiting for it: the caller may hold locks.
      if (loans->loop) {
        pw_loop_invoke(loans->loop, &Loans::give_back, 0, &loan_, sizeof(loan_), false, loans.get());
      }
    }
  }

  // Mapped only if the pixels are wanted by the CPU after all.
  std::span<const std::byte> bytes() const noexcept override {
    std::call_once(once_, [this] {
      mapped_size_ = buffer_.offset + size_;
      mapped_ = ::mmap(nullptr, mapped_size_, PROT_READ, MAP_SHARED, fd_.get(), 0);
      if (mapped_ != MAP_FAILED) sync(DMA_BUF_SYNC_START);
    });
    if (mapped_ == MAP_FAILED) return {};
    return {static_cast<const std::byte*>(mapped_) + buffer_.offset, size_};
  }
  std::size_t size() const noexcept override { return size_; }
  std::optional<DmaBuf> dmabuf() const noexcept override { return buffer_; }

 private:
  void sync(std::uint64_t phase) const noexcept {
    dma_buf_sync s{phase | DMA_BUF_SYNC_READ};
    ::ioctl(fd_.get(), DMA_BUF_IOCTL_SYNC, &s);
  }

  UniqueFd fd_;
  DmaBuf buffer_;
  std::size_t size_;
  std::weak_ptr<Loans> loans_;
  Loans::Return loan_;
  mutable std::once_flag once_;
  mutable void* mapped_ = MAP_FAILED;
  mutable std::size_t mapped_size_ = 0;
};

// Buffers asked for, and how many the compositor keeps while others are lent.
constexpr int kBuffers = 8;
constexpr int kLeftToProducer = 3;

void init_pipewire_once() {
  static std::once_flag once;
  std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

class Receiver final : public StreamReceiver {
 public:
  Receiver(const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps,
           std::function<bool()> direct)
      : clock_(clock), max_fps_(std::move(max_fps)), direct_(std::move(direct)) {}

  ~Receiver() override {
    if (!loop_) return;
    // Stop the thread first: after this no callback can run, so the objects
    // can be destroyed from here without locking or re-entry.
    stopping_ = true;
    {
      // Frames still out must not reach the loop once it is gone.
      std::lock_guard lock(loans_->mutex);
      loans_->loop = nullptr;
    }
    pw_thread_loop_stop(loop_);
    if (timer_) pw_loop_destroy_source(pw_thread_loop_get_loop(loop_), timer_);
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
      e.add_buffer = &Receiver::on_add_buffer;
      e.remove_buffer = &Receiver::on_remove_buffer;
      return e;
    }();
    pw_stream_add_listener(stream_, &stream_hook_, &stream_events, this);
    {
      std::lock_guard lock(loans_->mutex);
      loans_->loop = pw_thread_loop_get_loop(loop_);
    }
    loans_->stream = stream_;

    std::uint8_t storage[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const spa_rectangle def_size{1920, 1080}, min_size{1, 1}, max_size{16384, 16384};
    // A fixed-rate producer may keep the initial negotiation for the entire
    // portal grant. Negotiate headroom once and pace delivery before copying.
    if (max_fps_) timer_ = pw_loop_add_timer(pw_thread_loop_get_loop(loop_), on_timer, this);
    const spa_fraction max_rate{max_fps_ ? 60u : 30u, 1};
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
        // A few spare ones, so that lending some does not starve the compositor.
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(kBuffers, 2, 16),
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
    while (pw_buffer* next = pw_stream_dequeue_buffer(self->stream_)) {
      if (self->pending_) pw_stream_queue_buffer(self->stream_, self->pending_);
      self->pending_ = next;
    }
    self->dispatch();
  }

  static void on_timer(void* data, std::uint64_t) {
    auto* self = static_cast<Receiver*>(data);
    if (!self->stopping_) self->dispatch();
  }

  void dispatch() {
    if (!pending_) return;
    if (timer_) {
      const auto rate = std::clamp(max_fps_->load(), 1u, 60u);
      const auto now = clock_.now();
      const auto period = MediaTime(1'000'000'000 / rate);
      if (rate != last_rate_) {
        last_rate_ = rate;
        due_ = now;
      }
      // Keep the last change even if the desktop goes still before the
      // deadline. A newer buffer can replace it without any pixel copy.
      if (now < due_) {
        timespec delay{0, (due_ - now).count()};
        if (pw_loop_update_timer(pw_thread_loop_get_loop(loop_), timer_, &delay, nullptr, false) >= 0)
          return;
      }
      due_ = now - due_ >= period ? now + period : due_ + period;
    }
    auto* newest = pending_;
    pending_ = nullptr;
    if (!deliver(newest)) pw_stream_queue_buffer(stream_, newest);
  }

  static void on_add_buffer(void* data, pw_buffer*) { ++static_cast<Receiver*>(data)->buffers_; }

  static void on_remove_buffer(void* data, pw_buffer* buffer) {
    auto* self = static_cast<Receiver*>(data);
    --self->buffers_;
    if (self->pending_ == buffer) self->pending_ = nullptr;
    self->loans_->out.erase(buffer);
  }

  // ---- helpers (loop thread) ----

  // True when the frame kept the buffer, which then comes back by itself.
  bool deliver(pw_buffer* lent) {
    const spa_buffer* buffer = lent->buffer;
    if (!format_ || !announced_ || buffer->n_datas < 1) return false;
    const spa_data& d = buffer->datas[0];
    if (!d.chunk) return false;
    if (d.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) return false;
    // A DMA-BUF's chunk and maxsize are placeholders for some producers (niri
    // reports 1 for both), so only plain memory buffers are checked against them.
    if (!dmabuf_ && d.chunk->size == 0) return false;

    const std::uint32_t stride =
        d.chunk->stride > 0 ? static_cast<std::uint32_t>(d.chunk->stride) : format_->width * 4;
    const std::size_t needed = static_cast<std::size_t>(stride) * format_->height;
    const std::size_t offset = d.chunk->offset;

    if (dmabuf_ && lend(lent, d, stride, needed, offset)) return true;

    // A DMA-BUF is not mapped by PipeWire: map it for reading, bracketed by the
    // sync ioctls so the GPU's writes are visible, and unmap when done.
    const void* base = d.data;
    std::size_t available = d.maxsize;
    void* mapped = MAP_FAILED;
    std::size_t mapped_size = 0;
    bool synced = false;
    const int fd = static_cast<int>(d.fd);
    if (dmabuf_) {
      if (d.type != SPA_DATA_DmaBuf || fd < 0) return false;
      const off_t real = ::lseek(fd, 0, SEEK_END);  // the buffer's true size
      if (real <= 0) return false;
      available = static_cast<std::size_t>(real);
      if (offset > available || needed > available - offset) return false;
      mapped_size = available;
      mapped = ::mmap(nullptr, mapped_size, PROT_READ, MAP_SHARED, fd, 0);
      if (mapped == MAP_FAILED) return false;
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
    if (!base || offset > available || needed > available - offset) return false;

    publish(buffer, stride,
            frame_pool_.copy({static_cast<const std::byte*>(base) + offset, needed}));
    return false;
  }

  // Publishes a DMA-BUF frame without copying it, if that is wanted and the
  // compositor has buffers to spare.
  bool lend(pw_buffer* lent, const spa_data& d, std::uint32_t stride, std::size_t needed,
            std::size_t offset) {
    if (!direct_ || !direct_() || d.type != SPA_DATA_DmaBuf) return false;
    if (static_cast<int>(loans_->out.size()) + kLeftToProducer >= buffers_) return false;
    const int fd = static_cast<int>(d.fd);
    const off_t real = fd < 0 ? 0 : ::lseek(fd, 0, SEEK_END);
    if (real <= 0 || offset > static_cast<std::size_t>(real) ||
        needed > static_cast<std::size_t>(real) - offset) {
      return false;
    }
    UniqueFd own(::fcntl(fd, F_DUPFD_CLOEXEC, 0));
    if (own.get() < 0) return false;
    const Loans::Return loan{lent, ++loans_->serial};
    loans_->out[lent] = loan.serial;
    const DmaBuf layout{-1, static_cast<std::uint32_t>(offset), stride, kModifierLinear};
    publish(lent->buffer, stride,
            std::make_shared<DmaBufStorage>(std::move(own), layout, needed, loans_, loan));
    return true;
  }

  void publish(const spa_buffer* buffer, std::uint32_t stride,
               std::shared_ptr<const FrameStorage> storage) {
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
  spa_source* timer_ = nullptr;
  pw_buffer* pending_ = nullptr;
  MediaTime due_{};
  std::uint32_t last_rate_ = 0;
  spa_hook core_hook_{};
  spa_hook stream_hook_{};
  std::atomic<bool> stopping_{false};
  std::optional<StreamFormat> format_;
  ScreenFramePool frame_pool_;
  std::function<bool()> direct_;
  std::shared_ptr<Loans> loans_ = std::make_shared<Loans>();
  int buffers_ = 0;  // negotiated; loop thread
  bool announced_ = false;
  bool dmabuf_ = false;
  std::atomic<bool> ended_{false};
};

class Factory final : public StreamReceiverFactory {
 public:
  Factory(const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps,
          std::function<bool()> direct)
      : clock_(clock), max_fps_(std::move(max_fps)), direct_(std::move(direct)) {}
  std::shared_ptr<StreamReceiver> create() override {
    return std::make_shared<Receiver>(clock_, max_fps_, direct_);
  }

 private:
  const Clock& clock_;
  std::shared_ptr<const std::atomic<std::uint32_t>> max_fps_;
  std::function<bool()> direct_;
};

}  // namespace

std::shared_ptr<StreamReceiverFactory> make_pipewire_receiver_factory(
    const Clock& clock, std::shared_ptr<const std::atomic<std::uint32_t>> max_fps,
    std::function<bool()> direct) {
  return std::make_shared<Factory>(clock, std::move(max_fps), std::move(direct));
}

}  // namespace obsunix::screencast
