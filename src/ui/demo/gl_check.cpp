// Offscreen check of the GLES renderer: renders each demo scenario through
// EGL + GLES2 into a pbuffer, reads it back, compares with the CPU renderer,
// and writes both pictures. Needs a working EGL driver but no compositor.

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <cmath>
#include <cstdio>
#include <filesystem>

#include "gl_renderer.hpp"
#include "rig.hpp"

namespace obsunix::ui::demo {

void for_each_scenario(const std::function<void(const char*, const std::function<void(Rig&)>&)>& fn);

namespace {
void* loader(const char* name) { return reinterpret_cast<void*>(eglGetProcAddress(name)); }
}  // namespace

int run_gl_dump(const std::string& dir, const std::string& only, float scale) {
  const auto get_platform_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
      eglGetProcAddress("eglGetPlatformDisplayEXT"));
  EGLDisplay display = EGL_NO_DISPLAY;
  if (get_platform_display) display = get_platform_display(0x31DD /*EGL_PLATFORM_SURFACELESS_MESA*/, EGL_DEFAULT_DISPLAY, nullptr);
  if (display == EGL_NO_DISPLAY) display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint major, minor;
  if (display == EGL_NO_DISPLAY || !eglInitialize(display, &major, &minor)) {
    std::fprintf(stderr, "gl-dump: EGL is not available here\n");
    return 2;
  }
  eglBindAPI(EGL_OPENGL_ES_API);
  const EGLint cfg_attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig config;
  EGLint n = 0;
  if (!eglChooseConfig(display, cfg_attrs, &config, 1, &n) || n < 1) {
    std::fprintf(stderr, "gl-dump: no pbuffer-capable ES2 config\n");
    return 2;
  }
  const Size size{1280, 800};
  const int bw = static_cast<int>(std::lround(size.w * scale)), bh = static_cast<int>(std::lround(size.h * scale));
  const EGLint pb_attrs[] = {EGL_WIDTH, bw, EGL_HEIGHT, bh, EGL_NONE};
  EGLSurface surface = eglCreatePbufferSurface(display, config, pb_attrs);
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctx_attrs);
  if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT ||
      !eglMakeCurrent(display, surface, surface, context)) {
    std::fprintf(stderr, "gl-dump: cannot make a context current\n");
    return 2;
  }

  std::filesystem::create_directories(dir);
  int status = 0, count = 0;
  for_each_scenario([&](const char* name, const std::function<void(Rig&)>& setup) {
    if (!only.empty() && only != name) return;
    Rig rig;
    rig.scale = scale;
    rig.size = size;
    setup(rig);
    rig.ctl.tick();
    rig.current_preview();
    rig.layout();
    std::string error;
    auto renderer = GlRenderer::create(*rig.font, loader, &error);
    if (!renderer) {
      std::fprintf(stderr, "gl-dump: %s\n", error.c_str());
      status = 1;
      return;
    }
    static bool announced = false;
    if (!announced) {
      std::printf("GL: %s\n", renderer->description().c_str());
      announced = true;
    }
    const VideoFrame* horizontal = rig.preview ? &*rig.preview : nullptr;
    const VideoFrame* vertical = rig.vertical ? &*rig.vertical : nullptr;
    renderer->render(rig.frame.ops, bw, bh, scale, horizontal, true, vertical, true);
    const Image gl = renderer->read_pixels(bw, bh);
    const Image cpu = render(rig.frame.ops, size, scale, rig.font.get(), horizontal, vertical);

    // Mean absolute difference per channel, and the share of pixels that differ visibly.
    double sum = 0;
    std::size_t big = 0;
    for (std::size_t i = 0; i < gl.rgba.size(); i += 4) {
      int worst = 0;
      for (int c = 0; c < 3; ++c) {
        const int d = std::abs(static_cast<int>(gl.rgba[i + c]) - static_cast<int>(cpu.rgba[i + c]));
        sum += d;
        worst = std::max(worst, d);
      }
      if (worst > 24) ++big;
    }
    const double mean = sum / static_cast<double>(gl.rgba.size() / 4 * 3);
    const double share = static_cast<double>(big) / static_cast<double>(gl.rgba.size() / 4);
    std::printf("%-20s mean diff %.2f/255, %.3f%% of pixels differ by >24\n", name, mean, share * 100);
    if (mean > 2.0 || share > 0.01) status = 1;
    write_png((std::filesystem::path(dir) / (std::string(name) + ".gl.png")).string(), gl);
    ++count;
  });
  eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglTerminate(display);
  return count > 0 ? status : 1;
}

}  // namespace obsunix::ui::demo
