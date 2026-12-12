// Manual benchmark of the whole media path (not a registered test).
//
//   synthetic 3840x2160 screen + 1280x720 camera + a tone
//     -> the real MediaEngine (composition of one or two canvases, preview hand-off)
//     -> the real GStreamer encoders (videoconvert + H.264, AAC)
//     -> a sink that only counts bytes
//
// Nothing needs a desktop, a picker, a camera, or a microphone, and nothing is
// stored. The sources feed the engine the way the real adapters do: every
// screen frame is copied out of a mapped buffer by the receiver's frame pool,
// and each camera frame is decoded or converted into fresh memory as on the
// camera's PipeWire loop thread. See src/media/README.md for the measurements.
//
//   obsunix-media-bench [--seconds N] [--warmup N] [--screen WxH] [--camera WxH]
//                       [--camera-format mjpg|yuy2|nv12] [--canvas WxH] [--fps N] [--bitrate KBPS]
//                       [--layout overlay|screen|camera] [--screen-fps N]
//                       [--preview-hz N] [--outputs none|one|both]
//                       [--vertical off|preview|output] [--vertical-framing preset|fill]
//                       [--stages-only|--pipeline-only] [--threads]
//                       [--fresh-screen-copy] [--video-encoder NAME] [--no-gpu]

#include <dirent.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "encoder.hpp"
#include "obsunix/media/engine.hpp"
#include "screen_frame_pool.hpp"

#ifdef OBSUNIX_BENCH_DEVICES
#include "obsunix/devices/video_convert.hpp"
#endif
#ifdef OBSUNIX_BENCH_TURBOJPEG
#include <turbojpeg.h>
#endif

using namespace obsunix;
using namespace obsunix::media;
using Steady = std::chrono::steady_clock;

namespace {

// ------------------------------------------------------------ utilities ----

struct Options {
  double seconds = 10;
  double warmup = 2;
  Size screen{3840, 2160};
  Size camera{1280, 720};
  Size canvas{1280, 720};
  std::string camera_format = "mjpg";
  std::string layout = "overlay";
  int screen_fps = 30;
  int fps = 30;
  int bitrate = 3000;
  int camera_fps = 30;
  int preview_hz = 60;  // 0: nobody takes the preview (window hidden)
  std::string outputs = "one";       // sinks on the horizontal canvas
  std::string vertical = "off";      // off, preview (mailbox only), output (and a sink)
  std::string framing = "preset";    // vertical: preset, or fill (screen cropped to the canvas)
  bool stages = true;
  bool pipeline = true;
  bool show_threads = false;
  bool use_gpu = true;
  bool fresh_screen_copy = false;
  std::string video_encoder;
};

Size parse_size(const std::string& s) {
  unsigned w = 0, h = 0;
  if (std::sscanf(s.c_str(), "%ux%u", &w, &h) != 2) {
    std::fprintf(stderr, "bad size '%s'\n", s.c_str());
    std::exit(2);
  }
  return {w, h};
}

struct Cpu {
  double user = 0, sys = 0;
  double total() const { return user + sys; }
};
Cpu process_cpu() {
  rusage r{};
  getrusage(RUSAGE_SELF, &r);
  return {static_cast<double>(r.ru_utime.tv_sec) + static_cast<double>(r.ru_utime.tv_usec) / 1e6,
          static_cast<double>(r.ru_stime.tv_sec) + static_cast<double>(r.ru_stime.tv_usec) / 1e6};
}
Cpu thread_cpu_now() {
  rusage r{};
  getrusage(RUSAGE_THREAD, &r);
  return {static_cast<double>(r.ru_utime.tv_sec) + static_cast<double>(r.ru_utime.tv_usec) / 1e6,
          static_cast<double>(r.ru_stime.tv_sec) + static_cast<double>(r.ru_stime.tv_usec) / 1e6};
}

// CPU time per thread (by name) from /proc, in seconds.
struct ThreadCpu {
  std::string name;
  double user = 0, sys = 0;
};
std::map<long, ThreadCpu> thread_cpu() {
  std::map<long, ThreadCpu> out;
  const double tick = static_cast<double>(sysconf(_SC_CLK_TCK));
  std::string dir = "/proc/self/task";
  if (DIR* d = opendir(dir.c_str())) {
    while (const dirent* e = readdir(d)) {
      const long tid = std::atol(e->d_name);
      if (tid <= 0) continue;
      std::ifstream f(dir + "/" + std::to_string(tid) + "/stat");
      std::string text;
      std::getline(f, text);
      const auto lp = text.find('('), rp = text.rfind(')');
      if (lp == std::string::npos || rp == std::string::npos) continue;
      ThreadCpu t;
      t.name = text.substr(lp + 1, rp - lp - 1);
      std::istringstream rest(text.substr(rp + 2));
      std::string tok;
      unsigned long ut = 0, st = 0;
      for (int i = 3; i <= 15 && (rest >> tok); ++i) {
        if (i == 14) ut = std::strtoul(tok.c_str(), nullptr, 10);
        if (i == 15) st = std::strtoul(tok.c_str(), nullptr, 10);
      }
      t.user = ut / tick;
      t.sys = st / tick;
      out[tid] = t;
    }
    closedir(d);
  }
  return out;
}

long rss_kb() {
  std::ifstream f("/proc/self/statm");
  long size = 0, resident = 0;
  f >> size >> resident;
  return resident * (sysconf(_SC_PAGESIZE) / 1024);
}
long hwm_kb() {
  std::ifstream f("/proc/self/status");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("VmHWM:", 0) == 0) return std::atol(line.c_str() + 6);
  }
  return 0;
}

void set_thread_name(const char* name) { pthread_setname_np(pthread_self(), name); }

// -------------------------------------------------------- synthetic media ----

std::uint32_t hash32(std::uint32_t x) {
  x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
  return x;
}

// Desktop-like BGRA picture: a gradient wallpaper, a static "text" area (fine
// detail), a scrolling list, and a moving "video" patch, so every phase
// differs and the encoder has real motion to code.
void fill_scene(std::uint8_t* p, std::uint32_t w, std::uint32_t h, std::size_t stride, int phase) {
  for (std::uint32_t y = 0; y < h; ++y) {
    std::uint8_t* row = p + y * stride;
    for (std::uint32_t x = 0; x < w; ++x) {
      std::uint8_t* px = row + x * 4;
      std::uint8_t b = static_cast<std::uint8_t>(40 + (x * 90) / w);
      std::uint8_t g = static_cast<std::uint8_t>(40 + (y * 120) / h);
      std::uint8_t r = static_cast<std::uint8_t>(60 + ((x + y) * 60) / (w + h));
      // Static text-like window.
      if (x > w / 16 && x < w / 2 && y > h / 8 && y < h / 2) {
        const std::uint32_t lineno = (y - h / 8 + static_cast<std::uint32_t>(phase) * 3) / 28;
        const std::uint32_t hh = hash32((x / 9) * 2654435761u + lineno * 97u);
        const bool ink = ((y - h / 8 + static_cast<std::uint32_t>(phase) * 3) % 28) < 16 && (hh & 3) != 0 &&
                         ((x % 9) < 6);
        b = g = r = ink ? 30 : 235;
      }
      // Moving video patch.
      const std::uint32_t vx = w / 2 + (static_cast<std::uint32_t>(phase) * 37) % (w / 3);
      const std::uint32_t vy = h / 2 + (static_cast<std::uint32_t>(phase) * 11) % (h / 6);
      if (x >= vx && x < vx + w / 6 && y >= vy && y < vy + h / 4) {
        const std::uint32_t t = hash32(((x - vx) / 4) * 31u + ((y - vy) / 4) * 17u +
                                       static_cast<std::uint32_t>(phase) * 1013u);
        b = static_cast<std::uint8_t>(t);
        g = static_cast<std::uint8_t>(t >> 8);
        r = static_cast<std::uint8_t>(t >> 16);
      }
      px[0] = b; px[1] = g; px[2] = r; px[3] = 0xFF;
    }
  }
}

// A webcam-like picture: smooth gradients with a moving blob and light noise.
void fill_camera(std::uint8_t* p, std::uint32_t w, std::uint32_t h, std::size_t stride, int phase) {
  const double cx = w * (0.3 + 0.4 * std::fmod(phase * 0.01, 1.0)), cy = h * 0.5;
  for (std::uint32_t y = 0; y < h; ++y) {
    for (std::uint32_t x = 0; x < w; ++x) {
      std::uint8_t* px = p + y * stride + x * 4;
      const double d = std::hypot(x - cx, y - cy) / h;
      const int v = static_cast<int>(200 - 300 * d);
      const int n = static_cast<int>(hash32(x * 7919u + y * 104729u + static_cast<std::uint32_t>(phase)) & 7);
      px[0] = static_cast<std::uint8_t>(std::clamp(v / 2 + n + 30, 0, 255));
      px[1] = static_cast<std::uint8_t>(std::clamp(v + n, 0, 255));
      px[2] = static_cast<std::uint8_t>(std::clamp(v / 3 + static_cast<int>(x * 60 / w) + n, 0, 255));
      px[3] = 0xFF;
    }
  }
}

// A pixel buffer behind a mapping, as a DMA-BUF is: read-only, shared, file
// backed (memfd). Reading it is the closest stand-in for the receiver's read.
class MappedSource {
 public:
  explicit MappedSource(std::size_t size) : size_(size) {
    fd_ = memfd_create("obsunix-bench", 0);
    if (fd_ < 0 || ftruncate(fd_, static_cast<off_t>(size)) != 0) {
      std::perror("memfd");
      std::exit(1);
    }
    rw_ = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    ro_ = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd_, 0);
  }
  ~MappedSource() {
    munmap(rw_, size_);
    munmap(ro_, size_);
    close(fd_);
  }
  void* writable() const { return rw_; }
  const void* readable() const { return ro_; }
  std::size_t size() const { return size_; }

 private:
  std::size_t size_;
  int fd_ = -1;
  void* rw_ = nullptr;
  void* ro_ = nullptr;
};

// -------------------------------------------------------------- camera ----

// What the camera's PipeWire loop thread does for one frame, with the same
// buffers a webcam would deliver.
class CameraSource {
 public:
  CameraSource(Size size, const std::string& format) : size_(size), format_(format) {
    std::vector<std::uint8_t> bgra(std::size_t{size.width} * size.height * 4);
    fill_camera(bgra.data(), size.width, size.height, std::size_t{size.width} * 4, 0);
    if (format == "yuy2" || format == "nv12") {
      // BT.601 limited-range forward conversion, enough for a plausible buffer.
      raw_.resize(std::size_t{size.width} * size.height * 2);
      std::vector<std::uint8_t> y(std::size_t{size.width} * size.height);
      for (std::size_t i = 0; i < y.size(); ++i) {
        const auto* px = &bgra[i * 4];
        y[i] = static_cast<std::uint8_t>(16 + ((66 * px[2] + 129 * px[1] + 25 * px[0] + 128) >> 8));
      }
      if (format == "yuy2") {
        for (std::size_t i = 0; i + 1 < y.size(); i += 2) {
          raw_[i * 2] = y[i]; raw_[i * 2 + 1] = 128; raw_[i * 2 + 2] = y[i + 1]; raw_[i * 2 + 3] = 128;
        }
      } else {
        std::copy(y.begin(), y.end(), raw_.begin());
        std::fill(raw_.begin() + static_cast<std::ptrdiff_t>(y.size()), raw_.end(), std::uint8_t{128});
      }
    } else if (format == "mjpg") {
#ifdef OBSUNIX_BENCH_TURBOJPEG
      tjhandle c = tj3Init(TJINIT_COMPRESS);
      tj3Set(c, TJPARAM_QUALITY, 85);
      tj3Set(c, TJPARAM_SUBSAMP, TJSAMP_422);
      unsigned char* buf = nullptr;
      size_t len = 0;
      if (tj3Compress8(c, bgra.data(), static_cast<int>(size.width), static_cast<int>(size.width) * 4,
                       static_cast<int>(size.height), TJPF_BGRA, &buf, &len) != 0) {
        std::fprintf(stderr, "jpeg encode failed\n");
        std::exit(1);
      }
      raw_.assign(buf, buf + len);
      tj3Free(buf);
      tj3Destroy(c);
#else
      std::fprintf(stderr, "this build has no libturbojpeg: use --camera-format yuy2\n");
      std::exit(2);
#endif
    }
#if defined(OBSUNIX_BENCH_DEVICES) && defined(OBSUNIX_BENCH_TURBOJPEG)
    decoder_ = devices::make_mjpeg_decoder();
#endif
  }

  // One delivered frame, as the loop thread would build it.
  VideoFrame frame([[maybe_unused]] int phase) {
    std::vector<std::byte> out;
    std::uint32_t w = size_.width, h = size_.height;
#ifdef OBSUNIX_BENCH_DEVICES
    if (format_ == "mjpg") {
#ifdef OBSUNIX_BENCH_TURBOJPEG
      decoder_->decode(raw_.data(), raw_.size(), out, w, h);
#endif
    } else if (format_ == "yuy2") {
      out.resize(std::size_t{w} * h * 4);
      devices::yuy2_to_bgra(raw_.data(), std::size_t{w} * 2, w, h,
                            reinterpret_cast<std::uint8_t*>(out.data()), std::size_t{w} * 4);
    } else {
      out.resize(std::size_t{w} * h * 4);
      devices::nv12_to_bgra(raw_.data(), w, raw_.data() + std::size_t{w} * h, w, w, h,
                            reinterpret_cast<std::uint8_t*>(out.data()), std::size_t{w} * 4);
    }
#else
    out.assign(std::size_t{w} * h * 4, std::byte{static_cast<unsigned char>(phase)});
#endif
    VideoFrame f;
    f.width = w;
    f.height = h;
    f.format = PixelFormat::Bgra8;
    f.planes[0] = {0, w * 4};
    f.storage = std::make_shared<MemoryFrameStorage>(std::move(out));
    return f;
  }

 private:
  Size size_;
  std::string format_;
  std::vector<std::uint8_t> raw_;
#if defined(OBSUNIX_BENCH_DEVICES) && defined(OBSUNIX_BENCH_TURBOJPEG)
  std::unique_ptr<devices::MjpegDecoder> decoder_;
#endif
};

// ------------------------------------------------------------- the sink ----

class CountingSink final : public PacketSink {
 public:
  void on_packet(const EncodedPacket& p) override {
    if (p.codec_config) return;
    (p.track == TrackKind::Video ? video_bytes_ : audio_bytes_) += p.data ? p.data->size() : 0;
    (p.track == TrackKind::Video ? video_packets_ : audio_packets_)++;
  }
  std::atomic<std::uint64_t> video_bytes_{0}, audio_bytes_{0}, video_packets_{0}, audio_packets_{0};
};

// -------------------------------------------------------------- scenes ----

Layout layout_of(const Options& o) {
  return o.layout == "screen"   ? Layout::ScreenOnly
         : o.layout == "camera" ? Layout::CameraOnly
                                : Layout::ScreenWithCameraOverlay;
}

// The vertical canvas of `o`. "fill" enlarges the screen until it covers the
// canvas, cropping its sides: the most expensive framing, since every canvas
// pixel is then scaled from the screen.
CanvasScene vertical_scene(const Options& o) {
  CanvasScene scene = preset_canvas(layout_of(o), CanvasId::Vertical);
  if (o.framing == "fill") {
    const float width = static_cast<float>(o.screen.width) / o.screen.height *
                        static_cast<float>(o.canvas.width) / o.canvas.height;
    scene.layer(SourceSlot::Screen).rect = {(1.0f - width) / 2, 0.0f, width, 1.0f};
  }
  return scene;
}

// ----------------------------------------------------- stage microbenches ----

struct Timing {
  double wall_ms = 0;  // per call
  double cpu_ms = 0;   // per call, this thread (user+sys)
};

template <typename F>
Timing time_calls(int reps, F&& f) {
  f();  // warm up caches and allocators
  const auto t0 = Steady::now();
  const Cpu c0 = thread_cpu_now();
  for (int i = 0; i < reps; ++i) f();
  const Cpu c1 = thread_cpu_now();
  const auto t1 = Steady::now();
  return {std::chrono::duration<double, std::milli>(t1 - t0).count() / reps,
          (c1.total() - c0.total()) * 1000.0 / reps};
}

void row(const char* name, const Timing& t, const char* note = "") {
  std::printf("  %-44s wall %8.3f ms   cpu %8.3f ms   %s\n", name, t.wall_ms, t.cpu_ms, note);
}

void run_stages(const Options& o) {
  std::printf("\n== Stage costs (one call, this thread, mean of repeated calls) ==\n");

  // Compare the old fresh allocation with the receiver's current buffer pool.
  const std::size_t bytes = std::size_t{o.screen.width} * o.screen.height * 4;
  MappedSource src(bytes);
  fill_scene(static_cast<std::uint8_t*>(src.writable()), o.screen.width, o.screen.height,
             std::size_t{o.screen.width} * 4, 1);
  {
    row("screen receiver copy (fresh vector+memcpy)", time_calls(40, [&] {
          std::vector<std::byte> copy(bytes);
          std::memcpy(copy.data(), src.readable(), bytes);
          asm volatile("" : : "r"(copy.data()) : "memory");
         }), "old receiver path");
    screencast::ScreenFramePool pool;
    std::shared_ptr<const FrameStorage> previous;
    row("screen receiver copy (pooled)", time_calls(40, [&] {
          previous = pool.copy({static_cast<const std::byte*>(src.readable()), bytes});
        }), "one previous frame held");
    std::vector<std::byte> reuse(bytes);
    row("screen copy into reused memory (floor)", time_calls(40, [&] {
          std::memcpy(reuse.data(), src.readable(), bytes);
          asm volatile("" : : "r"(reuse.data()) : "memory");
        }), "memcpy bound of normal memory");
  }

  // Composition.
  VideoFrame screen;
  {
    std::vector<std::byte> px(bytes);
    fill_scene(reinterpret_cast<std::uint8_t*>(px.data()), o.screen.width, o.screen.height,
               std::size_t{o.screen.width} * 4, 3);
    screen.width = o.screen.width;
    screen.height = o.screen.height;
    screen.planes[0] = {0, o.screen.width * 4};
    screen.storage = std::make_shared<MemoryFrameStorage>(std::move(px));
  }
  CameraSource cam(o.camera, o.camera_format);
  VideoFrame camera = cam.frame(0);
  Compositor comp(o.canvas.width, o.canvas.height);
  const auto horizontal = [](Layout l) { return preset_canvas(l, CanvasId::Horizontal); };
  row("compose: screen only", time_calls(20, [&] {
        auto f = comp.compose(horizontal(Layout::ScreenOnly), &screen, nullptr, MediaTime{});
      }));
  row("compose: screen + camera overlay", time_calls(20, [&] {
        auto f = comp.compose(horizontal(Layout::ScreenWithCameraOverlay), &screen, &camera, MediaTime{});
      }));
  row("compose: camera only", time_calls(20, [&] {
        auto f = comp.compose(horizontal(Layout::CameraOnly), nullptr, &camera, MediaTime{});
      }));
  Compositor tall(o.canvas.height, o.canvas.width);
  Options vertical = o;
  vertical.layout = "overlay";
  for (const char* framing : {"preset", "fill"}) {
    vertical.framing = framing;
    const CanvasScene scene = vertical_scene(vertical);
    row((std::string("compose: vertical overlay, ") + framing).c_str(),
        time_calls(20, [&] { auto f = tall.compose(scene, &screen, &camera, MediaTime{}); }));
  }

  // Camera frame build (the loop-thread cost).
  row(("camera frame: " + o.camera_format + " -> BGRA").c_str(),
      time_calls(40, [&] { auto f = cam.frame(1); }));

  // Encoder, offline: push frames as fast as it takes them and count CPU.
  auto info = select_encoders(o.video_encoder, "");
  if (!info) {
    std::printf("  encoder: unavailable (%s)\n", info.error().message.c_str());
    return;
  }
  EncoderConfig ec;
  ec.width = o.canvas.width;
  ec.height = o.canvas.height;
  ec.blocking = true;
  std::vector<VideoFrame> scenes;
  for (int i = 0; i < 6; ++i) {
    std::vector<std::byte> px(std::size_t{ec.width} * ec.height * 4);
    fill_scene(reinterpret_cast<std::uint8_t*>(px.data()), ec.width, ec.height, std::size_t{ec.width} * 4, i * 5);
    VideoFrame f;
    f.width = ec.width;
    f.height = ec.height;
    f.planes[0] = {0, ec.width * 4};
    f.storage = std::make_shared<MemoryFrameStorage>(std::move(px));
    scenes.push_back(f);
  }
  const int frames = 150;
  std::atomic<std::uint64_t> vbytes{0}, vpackets{0};
  EncoderPipeline::Callbacks cbs;
  cbs.packet = [&](EncodedPacket p) {
    if (p.track == TrackKind::Video) {
      vbytes += p.data->size();
      ++vpackets;
    }
  };
  cbs.config = [](EncodedPacket) {};
  cbs.fault = [](Reason r) { std::fprintf(stderr, "encoder fault: %s\n", r.message.c_str()); };
  auto enc = EncoderPipeline::create(ec, *info, MediaTime{}, std::move(cbs));
  if (!enc) {
    std::printf("  encoder: %s\n", enc.error().message.c_str());
    return;
  }
  const Cpu p0 = process_cpu();
  const auto t0 = Steady::now();
  std::uint64_t audio_chunks = 0;
  for (int i = 0; i < frames; ++i) {
    const std::int64_t at = std::int64_t{i} * 1'000'000'000 / 30;
    // Audio first, as the engine does: the offline encoder starts only once both tracks have data.
    while (static_cast<std::int64_t>(audio_chunks * 1024 * 1'000'000'000 / 48000) <= at) {
      auto samples = std::make_shared<std::vector<float>>(1024 * 2);
      for (std::size_t k = 0; k < 1024; ++k) {
        (*samples)[2 * k] = (*samples)[2 * k + 1] =
            0.3f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(audio_chunks * 1024 + k) / 48000.0f);
      }
      AudioBlock b;
      b.frame_count = 1024;
      b.samples = std::move(samples);
      (*enc)->push_audio(b, MediaTime(static_cast<std::int64_t>(audio_chunks * 1024 * 1'000'000'000 / 48000)));
      ++audio_chunks;
    }
    (*enc)->push_video(scenes[i % scenes.size()], MediaTime(at));
  }
  (*enc)->finish();
  const auto t1 = Steady::now();
  const Cpu p1 = process_cpu();
  Timing t{std::chrono::duration<double, std::milli>(t1 - t0).count() / frames,
           (p1.total() - p0.total()) * 1000.0 / frames};
  char note[160];
  std::snprintf(note, sizeof note, "%s %ux%u, all threads; %.0f kbit/s at 30 fps",
                info->video_element.c_str(), ec.width, ec.height,
                static_cast<double>(vbytes.load()) * 8 / (frames / 30.0) / 1000);
  row("encode video+audio (videoconvert, H.264, AAC)", t, note);
}

// ------------------------------------------------------------ pipeline ----

struct Totals {
  std::uint64_t screen_fed = 0, screen_late = 0, cam_fed = 0, cam_late = 0, preview_taken = 0,
                preview_distinct = 0;
  double screen_copy_ms = 0, cam_build_ms = 0;
};

void run_pipeline(const Options& o) {
  std::printf("\n== Pipeline: %ux%u screen @%d + %ux%u %s camera @%d + tone -> %ux%u, %s outputs, "
              "vertical %s (%s), preview %d Hz, %.0f s (+%.0f s warm-up) ==\n",
              o.screen.width, o.screen.height, o.screen_fps, o.camera.width, o.camera.height,
              o.camera_format.c_str(), o.camera_fps, o.canvas.width, o.canvas.height, o.outputs.c_str(),
              o.vertical.c_str(), o.framing.c_str(), o.preview_hz, o.seconds, o.warmup);

  // Source pictures: a few distinct phases, behind a mapping like a DMA-BUF.
  constexpr int kPhases = 4;
  const std::size_t sbytes = std::size_t{o.screen.width} * o.screen.height * 4;
  std::vector<std::unique_ptr<MappedSource>> screens;
  for (int i = 0; i < kPhases; ++i) {
    screens.push_back(std::make_unique<MappedSource>(sbytes));
    fill_scene(static_cast<std::uint8_t*>(screens.back()->writable()), o.screen.width, o.screen.height,
               std::size_t{o.screen.width} * 4, i * 7);
  }
  CameraSource camera(o.camera, o.camera_format);
  const long baseline_kb = rss_kb();

  SteadyClock clock;
  PreviewMailbox preview, vertical_preview;
  MediaConfig cfg;
  cfg.width = o.canvas.width;
  cfg.height = o.canvas.height;
  cfg.fps = static_cast<std::uint32_t>(o.fps);
  cfg.video_bitrate_kbps = static_cast<std::uint32_t>(o.bitrate);
  cfg.keyframe_interval_frames = 2 * cfg.fps;
  cfg.video_encoder = o.video_encoder;
  cfg.use_gpu = o.use_gpu;
  auto made = MediaEngine::create(cfg, clock, preview, o.vertical == "off" ? nullptr : &vertical_preview);
  if (!made) {
    std::fprintf(stderr, "engine: %s\n", made.error().message.c_str());
    return;
  }
  MediaEngine& engine = **made;
  std::printf("  encoders: %s\n", engine.encoder_summary() ? engine.encoder_summary()->c_str() : "none");
  engine.set_fault_handler([](const Reason& r, auto) { std::fprintf(stderr, "engine fault: %s\n", r.message.c_str()); });
  Scene scene;
  apply_preset(scene, layout_of(o));
  scene.canvas(CanvasId::Vertical) = vertical_scene(o);
  engine.set_scene(scene);
  constexpr SessionId kScreen{1}, kCam{2}, kMic{3};
  engine.activate_source(SourceSlot::Screen, kScreen);
  engine.activate_source(SourceSlot::Camera, kCam);
  engine.activate_source(SourceSlot::Microphone, kMic);

  CountingSink rec, stream, tall;
  if (o.outputs != "none") engine.attach(OutputKind::Recording, rec);
  if (o.outputs == "both") engine.attach(OutputKind::Streaming, stream);
  if (o.vertical == "output") engine.subscribe(CanvasId::Vertical, tall);
  engine.start();

  Totals tot;
  std::atomic<bool> stop{false};
  std::atomic<long> peak_kb{baseline_kb};
  std::mutex totals_mutex;

  auto paced = [&](double fps, const char* name, auto&& body, std::uint64_t& late) {
    set_thread_name(name);
    const auto period = std::chrono::nanoseconds(static_cast<std::int64_t>(1e9 / fps));
    auto next = Steady::now();
    for (std::uint64_t n = 0; !stop.load(); ++n) {
      std::this_thread::sleep_until(next);
      if (stop.load()) break;
      body(n);
      next += period;
      if (Steady::now() > next + period) {  // more than a period behind: skip ahead
        ++late;
        next = Steady::now();
      }
    }
  };

  std::thread screen_thread([&] {
    screencast::ScreenFramePool pool;
    std::uint64_t late = 0, fed = 0;
    double copy_ms = 0;
    paced(o.screen_fps, "bench-screen", [&](std::uint64_t n) {
      const auto t0 = Steady::now();
      const auto* pixels = static_cast<const std::byte*>(screens[n % kPhases]->readable());
      VideoFrame f;
      f.width = o.screen.width;
      f.height = o.screen.height;
      f.planes[0] = {0, o.screen.width * 4};
      if (o.fresh_screen_copy) {
        std::vector<std::byte> copy(sbytes);
        std::memcpy(copy.data(), pixels, sbytes);
        f.storage = std::make_shared<MemoryFrameStorage>(std::move(copy));
      } else {
        f.storage = pool.copy({pixels, sbytes});
      }
      f.pts = clock.now();
      copy_ms += std::chrono::duration<double, std::milli>(Steady::now() - t0).count();
      engine.on_video_frame(SourceSlot::Screen, kScreen, f);
      ++fed;
    }, late);
    std::lock_guard l(totals_mutex);
    tot.screen_fed = fed; tot.screen_late = late; tot.screen_copy_ms = copy_ms;
  });
  std::thread camera_thread([&] {
    std::uint64_t late = 0, fed = 0;
    double ms = 0;
    paced(o.camera_fps, "bench-camera", [&](std::uint64_t n) {
      const auto t0 = Steady::now();
      VideoFrame f = camera.frame(static_cast<int>(n));
      f.pts = clock.now();
      ms += std::chrono::duration<double, std::milli>(Steady::now() - t0).count();
      engine.on_video_frame(SourceSlot::Camera, kCam, f);
      ++fed;
    }, late);
    std::lock_guard l(totals_mutex);
    tot.cam_fed = fed; tot.cam_late = late; tot.cam_build_ms = ms;
  });
  std::thread audio_thread([&] {
    std::uint64_t late = 0;
    std::uint64_t phase = 0;
    paced(50, "bench-audio", [&](std::uint64_t) {  // 20 ms blocks
      auto samples = std::make_shared<std::vector<float>>(960 * 2);
      for (std::size_t i = 0; i < 960; ++i) {
        const float v = 0.3f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(phase++) / 48000.0f);
        (*samples)[2 * i] = (*samples)[2 * i + 1] = v;
      }
      AudioBlock b;
      b.frame_count = 960;
      b.sample_rate = 48000;
      b.layout = ChannelLayout::Stereo;
      b.pts = clock.now();
      b.samples = std::move(samples);
      engine.on_audio_block(SourceSlot::Microphone, kMic, b);
    }, late);
  });
  std::thread preview_thread([&] {
    set_thread_name("bench-preview");
    if (o.preview_hz <= 0) return;
    const auto period = std::chrono::nanoseconds(static_cast<std::int64_t>(1e9 / o.preview_hz));
    auto next = Steady::now();
    // An allocator can reuse a released frame's address between preview ticks.
    std::weak_ptr<const FrameStorage> last;
    std::uint64_t taken = 0, distinct = 0;
    while (!stop.load()) {
      std::this_thread::sleep_until(next);
      next += period;
      vertical_preview.take();
      if (auto f = preview.take()) {
        ++taken;
        if (f->storage != last.lock()) ++distinct;
        last = f->storage;
      }
    }
    std::lock_guard l(totals_mutex);
    tot.preview_taken = taken;
    tot.preview_distinct = distinct;
  });
  std::thread sampler([&] {
    set_thread_name("bench-sampler");
    while (!stop.load()) {
      peak_kb = std::max(peak_kb.load(), rss_kb());
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  });

  std::this_thread::sleep_for(std::chrono::duration<double>(o.warmup));
  const Cpu cpu0 = process_cpu();
  const auto thr0 = thread_cpu();
  const MediaStats st0 = engine.stats();
  const auto wall0 = Steady::now();
  peak_kb = rss_kb();

  std::this_thread::sleep_for(std::chrono::duration<double>(o.seconds));

  const auto wall1 = Steady::now();
  const Cpu cpu1 = process_cpu();
  const auto thr1 = thread_cpu();
  const MediaStats st1 = engine.stats();
  const long hwm = hwm_kb();
  const long run_peak = peak_kb.load();

  stop = true;
  screen_thread.join();
  camera_thread.join();
  audio_thread.join();
  preview_thread.join();
  sampler.join();
  engine.stop();

  const double wall = std::chrono::duration<double>(wall1 - wall0).count();
  std::printf("  composition: %s\n", engine.compositor_summary().c_str());
  std::printf("\n  window: %.2f s of media\n", wall);
  std::printf("  CPU time per second of media: %.1f ms user + %.1f ms sys = %.1f ms  (%.1f %% of one core)\n",
              (cpu1.user - cpu0.user) * 1000 / wall, (cpu1.sys - cpu0.sys) * 1000 / wall,
              (cpu1.total() - cpu0.total()) * 1000 / wall, (cpu1.total() - cpu0.total()) * 100 / wall);

  // Per-stage: threads grouped by name.
  std::map<std::string, Cpu> groups;
  for (const auto& [tid, t1] : thr1) {
    Cpu base{};
    if (auto it = thr0.find(tid); it != thr0.end()) base = {it->second.user, it->second.sys};
    const std::string& n = t1.name;
    std::string g;
    if (n == "bench-screen") g = "receiver copy (screen)";
    else if (n == "bench-camera") g = "camera decode/convert";
    else if (n == "bench-audio") g = "bench audio feeder (synthetic tone)";
    else if (n == "bench-preview" || n == "bench-sampler") g = "bench measurement threads";
    else if (n == "obsunix-media") g = "engine thread (compose, preview hand-off, pushes)";
    else g = "encoder and others (GStreamer, ...)";
    groups[g].user += t1.user - base.user;
    groups[g].sys += t1.sys - base.sys;
    if (o.show_threads && (t1.user + t1.sys - base.user - base.sys) > 0.01) {
      std::printf("    thread %-18s tid %ld  %6.1f ms/s\n", n.c_str(), tid,
                  (t1.user + t1.sys - base.user - base.sys) * 1000 / wall);
    }
  }
  std::printf("  per stage (CPU ms per second of media; /proc tick resolution, 10 ms):\n");
  for (const auto& [g, c] : groups) {
    std::printf("    %-52s %7.1f ms  (user %6.1f, sys %6.1f)\n", g.c_str(), c.total() * 1000 / wall,
                c.user * 1000 / wall, c.sys * 1000 / wall);
  }

  const auto d = [](std::uint64_t a, std::uint64_t b) { return a - b; };
  std::printf("  composed pictures (both canvases): %llu in %llu ticks, skipped %llu\n",
              (unsigned long long)d(st1.compositions, st0.compositions),
              (unsigned long long)d(st1.frames_composed, st0.frames_composed),
              (unsigned long long)d(st1.frames_skipped, st0.frames_skipped));
  for (const CanvasId id : kAllCanvases) {
    const auto& a = st1.canvases[canvas_index(id)];
    const auto& b = st0.canvases[canvas_index(id)];
    std::printf("    %-10s composed %llu, video packets %llu, GPU handoffs %llu, preview dropped %llu\n",
                std::string(to_string(id)).c_str(), (unsigned long long)d(a.compositions, b.compositions),
                (unsigned long long)d(a.video_packets, b.video_packets),
                (unsigned long long)d(a.direct_frames, b.direct_frames),
                (unsigned long long)d(a.preview_frames_dropped, b.preview_frames_dropped));
  }
  std::printf("  video packets %llu (expected ~%.0f per encoded canvas), audio packets %llu, keyframes %llu\n",
              (unsigned long long)d(st1.video_packets, st0.video_packets), wall * cfg.fps,
              (unsigned long long)d(st1.audio_packets, st0.audio_packets),
              (unsigned long long)d(st1.keyframes, st0.keyframes));
  std::printf("  preview frames dropped (replaced untaken): %llu; taken %llu, distinct %llu\n",
              (unsigned long long)d(st1.preview_frames_dropped, st0.preview_frames_dropped),
              (unsigned long long)tot.preview_taken, (unsigned long long)tot.preview_distinct);
  std::printf("  source: screen frames fed %llu (late slots %llu), camera %llu (late %llu)\n",
              (unsigned long long)tot.screen_fed, (unsigned long long)tot.screen_late,
              (unsigned long long)tot.cam_fed, (unsigned long long)tot.cam_late);
  if (tot.screen_fed) {
    std::printf("  screen copy: %.2f ms per frame (wall, %s)\n",
                 tot.screen_copy_ms / static_cast<double>(tot.screen_fed),
                 o.fresh_screen_copy ? "fresh allocation" : "receiver pool");
  }
  if (tot.cam_fed) {
    std::printf("  camera build: %.2f ms per frame (wall)\n", tot.cam_build_ms / static_cast<double>(tot.cam_fed));
  }
  if (tall.video_packets_) {
    std::printf("  vertical output: %llu video packets, %.0f kbit/s video (whole run)\n",
                (unsigned long long)tall.video_packets_.load(),
                static_cast<double>(tall.video_bytes_.load()) * 8 / (o.warmup + o.seconds) / 1000);
  }
  if (rec.video_packets_ || stream.video_packets_) {
    const double bits = static_cast<double>(rec.video_bytes_.load()) * 8;
    std::printf("  recording output: %llu video packets, %.0f kbit/s video (whole run)\n",
                (unsigned long long)rec.video_packets_.load(), bits / (o.warmup + o.seconds) / 1000);
  }
  std::printf("  memory: baseline after setup %ld MiB, peak during run %ld MiB, process high-water mark %ld MiB\n",
              baseline_kb / 1024, run_peak / 1024, hwm / 1024);
  std::printf("  (setup holds %d synthetic 4K pictures = %zu MiB that a real session does not)\n", kPhases,
              kPhases * sbytes / (1024 * 1024));
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", a.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--seconds") o.seconds = std::atof(next().c_str());
    else if (a == "--warmup") o.warmup = std::atof(next().c_str());
    else if (a == "--screen") o.screen = parse_size(next());
    else if (a == "--camera") o.camera = parse_size(next());
    else if (a == "--canvas") o.canvas = parse_size(next());
    else if (a == "--camera-format") o.camera_format = next();
    else if (a == "--layout") o.layout = next();
    else if (a == "--screen-fps") o.screen_fps = std::atoi(next().c_str());
    else if (a == "--fps") o.fps = std::atoi(next().c_str());
    else if (a == "--bitrate") o.bitrate = std::atoi(next().c_str());
    else if (a == "--preview-hz") o.preview_hz = std::atoi(next().c_str());
    else if (a == "--outputs") o.outputs = next();
    else if (a == "--vertical") o.vertical = next();
    else if (a == "--vertical-framing") o.framing = next();
    else if (a == "--video-encoder") o.video_encoder = next();
    else if (a == "--no-gpu") o.use_gpu = false;
    else if (a == "--stages-only") o.pipeline = false;
    else if (a == "--pipeline-only") o.stages = false;
    else if (a == "--threads") o.show_threads = true;
    else if (a == "--fresh-screen-copy") o.fresh_screen_copy = true;
    else {
      std::fprintf(stderr, "unknown option %s (see the header of bench_pipeline.cpp)\n", a.c_str());
      return 2;
    }
  }
  if (auto g = ensure_gstreamer(); !g) {
    std::fprintf(stderr, "GStreamer: %s\n", g.error().message.c_str());
    return 1;
  }
  std::printf("OBSUnix media benchmark: %u hardware threads\n", std::thread::hardware_concurrency());
  if (o.stages) run_stages(o);
  if (o.pipeline) run_pipeline(o);
  return 0;
}
