// Manual check of the zero-copy screen path (not a registered test: it needs a
// running PipeWire with a session manager and a GPU). A stand-in compositor
// publishes linear DMA-BUFs; the real receiver takes them; the GPU compositor
// reads them where they are.
//
//   packaging/flatpak/dev.sh build-flatpak/tests/screencast/obsunix-screencast-loopback [--copy|--rates]
//
// With --copy the receiver copies each frame into memory, the path used without
// a GPU. Exit status 0: frames arrived, were left in their DMA-BUFs (or copied),
// showed the colour that was drawn, and held buffers came back.

#include <fcntl.h>
#include <gbm.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <dirent.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include "obsunix/media/gpu_compositor.hpp"
#include "obsunix/screencast/pipewire_receiver.hpp"

using namespace obsunix;
using namespace std::chrono_literals;

namespace {

constexpr int kWidth = 3840, kHeight = 2160;

// ---------------------------------------------------- stand-in compositor ----

struct Producer {
  gbm_device* gbm = nullptr;
  pw_thread_loop* loop = nullptr;
  pw_stream* stream = nullptr;
  spa_source* timer = nullptr;
  spa_hook hook{};
  std::atomic<std::uint32_t> sent{0};

  static void on_param(void* data, uint32_t id, const spa_pod* param) {
    if (!param || id != SPA_PARAM_Format) return;
    std::uint8_t storage[512];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const spa_pod* params[1] = {static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(8, 2, 16),
        SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_DmaBuf)))};
    pw_stream_update_params(static_cast<Producer*>(data)->stream, params, 1);
  }

  static void on_add_buffer(void* data, pw_buffer* buffer) {
    auto* self = static_cast<Producer*>(data);
    gbm_bo* bo = gbm_bo_create(self->gbm, kWidth, kHeight, GBM_FORMAT_XRGB8888,
                               GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING);
    spa_data& d = buffer->buffer->datas[0];
    d.type = SPA_DATA_DmaBuf;
    d.flags = SPA_DATA_FLAG_READWRITE;
    d.fd = bo ? gbm_bo_get_fd(bo) : -1;
    d.maxsize = 1;  // placeholders, as niri sends them
    d.data = nullptr;
    buffer->user_data = bo;
  }

  static void on_remove_buffer(void*, pw_buffer* buffer) {
    if (buffer->user_data) gbm_bo_destroy(static_cast<gbm_bo*>(buffer->user_data));
    if (buffer->buffer->datas[0].fd >= 0) ::close(static_cast<int>(buffer->buffer->datas[0].fd));
  }

  // Fills a buffer with a grey that counts frames and hands it over.
  static void on_timer(void* data, uint64_t) {
    auto* self = static_cast<Producer*>(data);
    pw_buffer* buffer = pw_stream_dequeue_buffer(self->stream);
    if (!buffer) return;  // all of them are out
    auto* bo = static_cast<gbm_bo*>(buffer->user_data);
    std::uint32_t stride = 0;
    void* map_data = nullptr;
    auto* pixels = static_cast<std::uint8_t*>(
        gbm_bo_map(bo, 0, 0, kWidth, kHeight, GBM_BO_TRANSFER_WRITE, &stride, &map_data));
    const std::uint32_t n = self->sent.load() + 1;
    if (pixels) {
      for (int y = 0; y < kHeight; ++y) std::memset(pixels + std::size_t{stride} * y, n % 250, kWidth * 4);
      gbm_bo_unmap(bo, map_data);
      spa_data& d = buffer->buffer->datas[0];
      d.chunk->offset = 0;
      d.chunk->size = 1;
      d.chunk->stride = static_cast<std::int32_t>(gbm_bo_get_stride(bo));
      d.chunk->flags = 0;
      self->sent = n;
    }
    pw_stream_queue_buffer(self->stream, buffer);
    pw_stream_trigger_process(self->stream);
  }

  static void on_state(void* data, pw_stream_state, pw_stream_state state, const char* error) {
    auto* self = static_cast<Producer*>(data);
    if (error) std::fprintf(stderr, "producer: %s\n", error);
    timespec period{0, 16'666'667}, off{0, 0};
    pw_loop_update_timer(pw_thread_loop_get_loop(self->loop), self->timer,
                         state == PW_STREAM_STATE_STREAMING ? &period : &off, &period, false);
  }

  bool start() {
    const int device = ::open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    gbm = device >= 0 ? gbm_create_device(device) : nullptr;
    if (!gbm) return false;
    loop = pw_thread_loop_new("fake-compositor", nullptr);
    auto* context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
    pw_thread_loop_start(loop);
    pw_thread_loop_lock(loop);
    auto* core = pw_context_connect(context, nullptr, 0);
    if (!core) {
      pw_thread_loop_unlock(loop);
      return false;
    }
    timer = pw_loop_add_timer(pw_thread_loop_get_loop(loop), &on_timer, this);
    stream = pw_stream_new(core, "obsunix-loopback",
                           pw_properties_new(PW_KEY_MEDIA_CLASS, "Video/Source", nullptr));
    static const pw_stream_events events = [] {
      pw_stream_events e{};
      e.version = PW_VERSION_STREAM_EVENTS;
      e.state_changed = &on_state;
      e.param_changed = &on_param;
      e.add_buffer = &on_add_buffer;
      e.remove_buffer = &on_remove_buffer;
      return e;
    }();
    pw_stream_add_listener(stream, &hook, &events, this);

    std::uint8_t storage[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const spa_rectangle size{kWidth, kHeight};
    const spa_fraction rate{0, 1}, max_rate{60, 1};
    spa_pod_frame object;
    spa_pod_builder_push_object(&b, &object, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
                        SPA_FORMAT_VIDEO_format, SPA_POD_Id(SPA_VIDEO_FORMAT_BGRx), 0);
    spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
    spa_pod_builder_long(&b, 0);
    spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size),
                        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&rate),
                        SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_Fraction(&max_rate), 0);
    const spa_pod* params[1] = {static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &object))};
    const int rc = pw_stream_connect(
        stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_ALLOC_BUFFERS), params, 1);
    pw_thread_loop_unlock(loop);
    return rc >= 0;
  }

  std::uint32_t node_id() {
    for (int i = 0; i < 200; ++i) {
      pw_thread_loop_lock(loop);
      const std::uint32_t id = pw_stream_get_node_id(stream);
      pw_thread_loop_unlock(loop);
      if (id != SPA_ID_INVALID) return id;
      std::this_thread::sleep_for(10ms);
    }
    return SPA_ID_INVALID;
  }
};

// ------------------------------------------------------------- the consumer ----

struct Listener final : screencast::StreamListener {
  std::mutex mutex;
  std::deque<VideoFrame> held;  // the newest three, like an engine holds a few
  std::atomic<std::uint32_t> frames{0}, direct{0};
  void connected(const screencast::StreamFormat& f) override {
    std::printf("connected: %s\n", f.description.c_str());
  }
  void frame(const VideoFrame& f) override {
    ++frames;
    direct += f.storage->dmabuf().has_value();
    std::lock_guard lock(mutex);
    held.push_back(f);
    while (held.size() > 3) held.pop_front();
  }
  void ended(Reason r) override { std::printf("ended: %s\n", r.message.c_str()); }
};

// CPU time used so far by the thread of this process with that name.
double thread_cpu_ms(const std::string& name) {
  double ms = 0;
  DIR* tasks = ::opendir("/proc/self/task");
  while (tasks) {
    const dirent* entry = ::readdir(tasks);
    if (!entry) break;
    const std::string base = std::string("/proc/self/task/") + entry->d_name;
    std::ifstream comm(base + "/comm");
    std::string found;
    std::getline(comm, found);
    if (found.empty() || name.compare(0, found.size(), found) != 0) continue;
    std::ifstream stat(base + "/schedstat");  // first field: nanoseconds on a CPU
    double ns = 0;
    stat >> ns;
    ms += ns / 1e6;
  }
  if (tasks) ::closedir(tasks);
  return ms;
}

int connect_to_pipewire() {
  const char* runtime = std::getenv("XDG_RUNTIME_DIR");
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::snprintf(address.sun_path, sizeof(address.sun_path), "%s/pipewire-0", runtime ? runtime : "");
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) return fd;
  ::close(fd);
  return -1;
}

}  // namespace

int main(int argc, char** argv) {
  const bool copy = argc > 1 && std::string(argv[1]) == "--copy";
  pw_init(nullptr, nullptr);
  Producer producer;
  if (!producer.start()) {
    std::printf("no PipeWire or no GPU buffers here\n");
    return 1;
  }
  const std::uint32_t node = producer.node_id();
  std::printf("stand-in compositor: node %u\n", node);

  auto gpu = media::GpuCompositor::create();
  if (!gpu) {
    std::printf("no GPU compositor\n");
    return 1;
  }

  SteadyClock clock;
  auto rate = std::make_shared<std::atomic<std::uint32_t>>(60);
  auto factory = screencast::make_pipewire_receiver_factory(clock, rate, [copy] { return !copy; });
  auto listener = std::make_shared<Listener>();
  auto receiver = factory->create();
  receiver->connect(screencast::UniqueFd(connect_to_pipewire()), node, listener);

  if (argc > 1 && std::string(argv[1]) == "--rates") {
    // The producer sends 60 Hz throughout, on the same PipeWire connection.
    std::this_thread::sleep_for(500ms);
    bool ok = true;
    for (auto fps : {30u, 60u, 30u}) {
      rate->store(fps);
      const auto before = listener->frames.load();
      std::this_thread::sleep_for(2s);
      const auto count = listener->frames.load() - before;
      std::printf("requested %u fps, received %u frames in 2 s\n", fps, count);
      ok &= count >= fps * 18 / 10 && count <= fps * 2 + 2;
    }
    receiver.reset();
    std::fflush(stdout);
    std::_Exit(ok ? 0 : 1);
  }

  const auto plan = media::plan_canvas(
      {1920, 1080}, preset_canvas(Layout::ScreenOnly, CanvasId::Horizontal),
      media::Size{kWidth, kHeight}, std::nullopt);
  int composed = 0, wrong = 0;
  double compose_ms = 0;
  for (int i = 0; i < 300; ++i) {
    std::this_thread::sleep_for(16ms);
    VideoFrame frame;
    {
      std::lock_guard lock(listener->mutex);
      if (listener->held.empty()) continue;
      frame = listener->held.back();
    }
    const auto before = std::chrono::steady_clock::now();
    const auto out = gpu->compose({1920, 1080}, plan, &frame, nullptr, MediaTime{});
    compose_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
    if (!out) {
      ++wrong;
      continue;
    }
    ++composed;
    // The grey of the GPU's picture is the grey in the buffer, read by the CPU.
    wrong += out->storage->bytes()[0] != frame.storage->bytes()[0];
  }
  const std::uint32_t sent = producer.sent, frames = listener->frames, direct = listener->direct;
  const double receiver_ms = thread_cpu_ms("obsunix-screencast");
  std::printf("per frame: receiver thread %.2f ms CPU, GPU composition %.2f ms\n",
              frames ? receiver_ms / frames : 0.0, composed ? compose_ms / composed : 0.0);

  // Frames may outlive their receiver.
  receiver.reset();
  VideoFrame last;
  {
    std::lock_guard lock(listener->mutex);
    if (!listener->held.empty()) last = listener->held.back();
    listener->held.clear();
  }
  const bool readable = last.storage && !last.storage->bytes().empty();
  last = {};

  std::printf("sent %u, received %u, left in their DMA-BUF %u, composed %d, wrong %d, "
              "readable after disconnect: %s\n",
              sent, frames, direct, composed, wrong, readable ? "yes" : "no");
  const bool placed = copy ? direct == 0 : direct > frames * 9 / 10;
  // Copying out of graphics memory can be so slow that most frames are lost.
  // That is what --copy shows, not a fault of the check.
  const bool ok = (copy ? frames > 0 : frames > 200) && composed > 200 && placed && wrong == 0 &&
                  readable;
  std::printf("%s\n", ok ? "loopback ok" : "loopback FAILED");
  std::fflush(stdout);
  std::_Exit(ok ? 0 : 1);  // the stand-in compositor is not torn down
}
