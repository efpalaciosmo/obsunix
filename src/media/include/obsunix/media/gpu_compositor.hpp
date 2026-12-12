#pragma once

// The compositor of compositor.hpp run on the GPU through EGL and OpenGL ES 3,
// without a window: the same plan, the same filters, and a packed BGRA frame in
// memory as the result. It works with any vendor's driver; no EGL or GL type
// appears here.

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "obsunix/media.hpp"
#include "obsunix/media/compositor.hpp"

namespace obsunix::media {

// A borrowed, writable DRM ARGB8888 encoder surface. On success `written`
// is set and a caller that doesn't need a preview can skip the CPU picture.
struct EncoderTarget {
  DmaBuf buffer;
  bool written = false;
};

class GpuCompositor {
 public:
  // Null, with the reason in `why`, when there is no usable GPU: no EGL or
  // OpenGL ES 3, or only a software renderer, which would be slower than
  // Compositor.
  static std::unique_ptr<GpuCompositor> create(std::string* why = nullptr);
  ~GpuCompositor();
  GpuCompositor(const GpuCompositor&) = delete;
  GpuCompositor& operator=(const GpuCompositor&) = delete;

  // As Compositor::compose for a canvas of size `canvas`. Nothing when the GPU
  // could not draw it; compose it in software then. One thread at a time.
  std::optional<VideoFrame> compose(Size canvas, const std::vector<Placement>& plan,
                                    const VideoFrame* screen, const VideoFrame* camera,
                                    MediaTime pts, EncoderTarget* target = nullptr,
                                    bool readback = true);

  // The driver's name for the GPU.
  const std::string& renderer() const noexcept;

  // True while source frames held in a DMA-BUF can be read where they are,
  // without a copy through memory.
  bool imports_dmabuf() const noexcept;

 private:
  struct Impl;
  explicit GpuCompositor(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace obsunix::media
