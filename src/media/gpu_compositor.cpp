#include "obsunix/media/gpu_compositor.hpp"

#ifndef OBSUNIX_MEDIA_HAVE_EGL

namespace obsunix::media {
struct GpuCompositor::Impl {
  std::string renderer;
};
GpuCompositor::GpuCompositor(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
GpuCompositor::~GpuCompositor() = default;
std::unique_ptr<GpuCompositor> GpuCompositor::create(std::string* why) {
  if (why) *why = "built without EGL";
  return nullptr;
}
std::optional<VideoFrame> GpuCompositor::compose(Size, const std::vector<Placement>&,
                                                 const VideoFrame*, const VideoFrame*, MediaTime,
                                                 EncoderTarget*, bool) {
  return std::nullopt;
}
const std::string& GpuCompositor::renderer() const noexcept { return impl_->renderer; }
bool GpuCompositor::imports_dmabuf() const noexcept { return false; }
}  // namespace obsunix::media

#else

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>  // after gl3.h, which declares what it uses

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>

#include "output_pool.hpp"

namespace obsunix::media {

namespace {

#define OBSUNIX_GPU_FUNCTIONS(X)                                                                  \
  X(CreateShader) X(ShaderSource) X(CompileShader) X(GetShaderiv) X(DeleteShader)                 \
  X(CreateProgram) X(AttachShader) X(LinkProgram) X(GetProgramiv) X(DeleteProgram) X(UseProgram)  \
  X(GetUniformLocation) X(Uniform1i) X(Uniform2i) X(DrawArrays) X(GenTextures) X(DeleteTextures)  \
  X(BindTexture) X(ActiveTexture) X(TexImage2D) X(TexSubImage2D) X(TexParameteri) X(PixelStorei)  \
  X(GenFramebuffers) X(DeleteFramebuffers) X(BindFramebuffer) X(FramebufferTexture2D)             \
  X(CheckFramebufferStatus) X(Viewport) X(Scissor) X(Enable) X(Disable) X(BlendFunc)              \
  X(ClearColor) X(Clear) X(ReadPixels) X(GetError) X(GetString) X(GetIntegerv) X(Finish)

struct Gl {
#define X(name) decltype(&gl##name) name = nullptr;
  OBSUNIX_GPU_FUNCTIONS(X)
#undef X
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC EGLImageTargetTexture2DOES = nullptr;

  bool load() {
    bool ok = true;
#define X(name)                                                              \
  name = reinterpret_cast<decltype(&gl##name)>(eglGetProcAddress("gl" #name)); \
  ok = ok && name;
    OBSUNIX_GPU_FUNCTIONS(X)
#undef X
    EGLImageTargetTexture2DOES = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
        eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    return ok;
  }
};

// One triangle that covers the viewport, which is set to the destination
// rectangle. Framebuffer row 0 is the top of the picture, so reading the pixels
// back needs no flip.
constexpr const char* kVertex = R"(#version 300 es
void main() {
  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The filters and BT.709 conversion of compositor.cpp, in the same integer
// arithmetic. The output channels are written as B, G, R so that an RGBA
// read-back yields BGRA bytes.
constexpr const char* kSource = R"(#version 300 es
precision highp float;
precision highp int;
uniform sampler2D u_p0;
uniform sampler2D u_p1;
uniform sampler2D u_p2;
uniform int u_layout;  // 0: texels are already B,G,R  1: R,G,B  2: NV12  3: I420
uniform ivec2 u_src;
uniform ivec2 u_origin;
uniform ivec2 u_size;
out vec4 color;

int byte_of(float v) { return int(v * 255.0 + 0.5); }

ivec3 fetch(ivec2 p) {
  if (u_layout < 2) {
    vec3 t = texelFetch(u_p0, p, 0).rgb;
    if (u_layout == 1) t = t.bgr;
    return ivec3(byte_of(t.r), byte_of(t.g), byte_of(t.b));
  }
  int y = byte_of(texelFetch(u_p0, p, 0).r);
  int u, v;
  if (u_layout == 2) {
    vec2 c = texelFetch(u_p1, p / 2, 0).rg;
    u = byte_of(c.r);
    v = byte_of(c.g);
  } else {
    u = byte_of(texelFetch(u_p1, p / 2, 0).r);
    v = byte_of(texelFetch(u_p2, p / 2, 0).r);
  }
  int c = 298 * (y - 16);
  int d = u - 128;
  int e = v - 128;
  return clamp(ivec3((c + 541 * d + 128) >> 8, (c - 55 * d - 136 * e + 128) >> 8,
                     (c + 459 * e + 128) >> 8), 0, 255);
}

// Up to three source positions and weights (of 256) along one axis: make_taps()
// of compositor.cpp. The products stay within 32 bits up to 16384 pixels.
int taps(int d, int src, int dst, out ivec3 index, out ivec3 weight) {
  index = ivec3(0);
  weight = ivec3(0);
  if (src <= dst) {
    int numerator = (2 * d + 1) * src - dst;
    int denominator = 2 * dst;
    int base = numerator >= 0 ? numerator / denominator : -1;
    int frac = ((numerator - base * denominator) * 512 + denominator) / (2 * denominator);
    index.x = clamp(base, 0, src - 1);
    index.y = clamp(base + 1, 0, src - 1);
    weight = ivec3(256 - frac, frac, 0);
    return frac == 0 ? 1 : 2;
  }
  int n = min(3, (src + dst - 1) / dst);
  for (int k = 0; k < n; ++k) {
    index[k] = min((2 * n * d + 2 * k + 1) * src / (2 * n * dst), src - 1);
    weight[k] = 256 / n;
  }
  weight.x += 256 - (256 / n) * n;
  return n;
}

void main() {
  ivec2 d = ivec2(gl_FragCoord.xy) - u_origin;
  ivec3 xi, xw, yi, yw;
  int nx = taps(d.x, u_src.x, u_size.x, xi, xw);
  int ny = taps(d.y, u_src.y, u_size.y, yi, yw);
  ivec3 sum = ivec3(32768);
  for (int j = 0; j < ny; ++j) {
    for (int i = 0; i < nx; ++i) sum += fetch(ivec2(xi[i], yi[j])) * (xw[i] * yw[j]);
  }
  color = vec4(vec3(clamp(sum >> 16, 0, 255)) / 255.0, 1.0);
}
)";

// A premultiplied BGRA picture of exactly the destination's size.
constexpr const char* kOverlay = R"(#version 300 es
precision highp float;
uniform sampler2D u_p0;
uniform ivec2 u_origin;
uniform bool u_to_va;
out vec4 color;
void main() {
  vec4 pixel = texelFetch(u_p0, ivec2(gl_FragCoord.xy) - u_origin, 0);
  color = u_to_va ? pixel.bgra : pixel;
}
)";

constexpr std::uint32_t fourcc(char a, char b, char c, char d) {
  return static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b) << 8 |
         static_cast<std::uint32_t>(c) << 16 | static_cast<std::uint32_t>(d) << 24;
}

bool has_extension(const char* list, const char* name) {
  if (!list) return false;
  const std::size_t n = std::strlen(name);
  for (const char* at = std::strstr(list, name); at; at = std::strstr(at + n, name)) {
    if ((at == list || at[-1] == ' ') && (at[n] == ' ' || at[n] == '\0')) return true;
  }
  return false;
}

// A display that needs no window, shared by every compositor of the process and
// never terminated: Mesa's surfaceless platform, or the first EGL device (the
// NVIDIA driver).
EGLDisplay headless_display() {
  static std::once_flag once;
  static EGLDisplay display = EGL_NO_DISPLAY;
  std::call_once(once, [] {
    const char* client = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    const auto get = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (!get) return;
    const auto usable = [](EGLDisplay d) {
      return d != EGL_NO_DISPLAY && eglInitialize(d, nullptr, nullptr);
    };
    if (has_extension(client, "EGL_MESA_platform_surfaceless")) {
      const EGLDisplay d = get(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
      if (usable(d)) {
        display = d;
        return;
      }
    }
    const auto query = reinterpret_cast<PFNEGLQUERYDEVICESEXTPROC>(
        eglGetProcAddress("eglQueryDevicesEXT"));
    if (!query || !has_extension(client, "EGL_EXT_platform_device")) return;
    std::array<EGLDeviceEXT, 8> devices{};
    EGLint count = 0;
    if (!query(static_cast<EGLint>(devices.size()), devices.data(), &count)) return;
    for (EGLint i = 0; i < count; ++i) {
      const EGLDisplay d = get(EGL_PLATFORM_DEVICE_EXT, devices[i], nullptr);
      if (usable(d)) {
        display = d;
        return;
      }
    }
  });
  return display;
}

struct Texture {
  GLuint id = 0;
  int width = 0, height = 0;
  GLenum format = 0;
};

struct Source {
  std::shared_ptr<const FrameStorage> storage;  // what the textures show
  std::array<Texture, 3> planes{};
  EGLImageKHR image = EGL_NO_IMAGE_KHR;
  GLuint imported = 0;  // texture on `image`
  int layout = 0;
};

struct Picture {
  Texture texture;
  std::uint64_t used = 0;  // the last composition that drew it
};

}  // namespace

struct GpuCompositor::Impl {
  Gl gl;
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  PFNEGLCREATEIMAGEKHRPROC create_image = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroy_image = nullptr;
  std::string renderer;
  bool dmabuf = false;
  GLint max_texture = 0;

  GLuint source_program = 0, overlay_program = 0;
  GLint u_layout = -1, u_src = -1, u_origin = -1, u_size = -1, u_overlay_origin = -1;
  GLint u_to_va = -1;
  GLuint framebuffer = 0;
  std::map<std::uint64_t, Texture> targets;  // by canvas size
  std::array<Source, 2> sources;             // screen, camera
  std::map<std::shared_ptr<const FrameStorage>, Picture> pictures;  // overlays
  std::uint64_t composition = 0;
  std::shared_ptr<OutputPool> pool = std::make_shared<OutputPool>();

  // Binds the context to the calling thread for the duration of one call.
  struct Current {
    const Impl& impl;
    bool ok;
    explicit Current(const Impl& i)
        : impl(i), ok(eglMakeCurrent(i.display, EGL_NO_SURFACE, EGL_NO_SURFACE, i.context)) {}
    ~Current() {
      if (ok) eglMakeCurrent(impl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
  };

  ~Impl() {
    if (context == EGL_NO_CONTEXT) return;
    {
      const Current current(*this);
      if (current.ok) {
        for (Source& s : sources) release(s);
        for (auto& [key, p] : pictures) gl.DeleteTextures(1, &p.texture.id);
        for (auto& [key, t] : targets) gl.DeleteTextures(1, &t.id);
        if (framebuffer) gl.DeleteFramebuffers(1, &framebuffer);
        if (source_program) gl.DeleteProgram(source_program);
        if (overlay_program) gl.DeleteProgram(overlay_program);
      }
    }
    eglDestroyContext(display, context);
  }

  GLuint program(const char* fragment) {
    const auto compile = [&](GLenum type, const char* text) -> GLuint {
      const GLuint shader = gl.CreateShader(type);
      gl.ShaderSource(shader, 1, &text, nullptr);
      gl.CompileShader(shader);
      GLint ok = 0;
      gl.GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
      if (ok) return shader;
      gl.DeleteShader(shader);
      return 0;
    };
    const GLuint vertex = compile(GL_VERTEX_SHADER, kVertex);
    const GLuint pixel = compile(GL_FRAGMENT_SHADER, fragment);
    GLuint id = 0;
    if (vertex && pixel) {
      id = gl.CreateProgram();
      gl.AttachShader(id, vertex);
      gl.AttachShader(id, pixel);
      gl.LinkProgram(id);
      GLint ok = 0;
      gl.GetProgramiv(id, GL_LINK_STATUS, &ok);
      if (!ok) {
        gl.DeleteProgram(id);
        id = 0;
      }
    }
    if (vertex) gl.DeleteShader(vertex);
    if (pixel) gl.DeleteShader(pixel);
    return id;
  }

  void new_texture(GLuint* id) {
    gl.GenTextures(1, id);
    gl.BindTexture(GL_TEXTURE_2D, *id);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }

  // Copies one plane of memory into `t`, whose storage is reused while the size
  // stays the same.
  bool upload(Texture& t, int width, int height, int bytes_per_texel, std::size_t stride,
              const std::byte* data) {
    if (width > max_texture || height > max_texture || stride % bytes_per_texel != 0) return false;
    const GLenum internal = bytes_per_texel == 4 ? GL_RGBA8 : bytes_per_texel == 2 ? GL_RG8 : GL_R8;
    const GLenum format = bytes_per_texel == 4 ? GL_RGBA : bytes_per_texel == 2 ? GL_RG : GL_RED;
    if (!t.id) new_texture(&t.id);
    gl.BindTexture(GL_TEXTURE_2D, t.id);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(stride / bytes_per_texel));
    if (t.width != width || t.height != height || t.format != internal) {
      gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal), width, height, 0, format,
                    GL_UNSIGNED_BYTE, data);
      t.width = width;
      t.height = height;
      t.format = internal;
    } else {
      gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, format, GL_UNSIGNED_BYTE, data);
    }
    gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    return true;
  }

  void drop_image(Source& s) {
    if (s.imported) gl.DeleteTextures(1, &s.imported);
    if (s.image != EGL_NO_IMAGE_KHR) destroy_image(display, s.image);
    s.imported = 0;
    s.image = EGL_NO_IMAGE_KHR;
  }

  void release(Source& s) {
    drop_image(s);
    for (Texture& t : s.planes) {
      if (t.id) gl.DeleteTextures(1, &t.id);
      t = {};
    }
    s.storage.reset();
  }

  bool bind_image(Source& s, Size size, const DmaBuf* buffer, std::uint32_t format) {
    const EGLint attributes[] = {
        EGL_WIDTH, static_cast<EGLint>(size.width),
        EGL_HEIGHT, static_cast<EGLint>(size.height),
        EGL_LINUX_DRM_FOURCC_EXT, static_cast<EGLint>(format),
        EGL_DMA_BUF_PLANE0_FD_EXT, buffer->fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, static_cast<EGLint>(buffer->offset),
        EGL_DMA_BUF_PLANE0_PITCH_EXT, static_cast<EGLint>(buffer->stride),
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, static_cast<EGLint>(buffer->modifier & 0xffffffffu),
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, static_cast<EGLint>(buffer->modifier >> 32),
        EGL_NONE};
    const EGLImageKHR image =
        create_image(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
    if (image == EGL_NO_IMAGE_KHR) return false;
    while (gl.GetError() != GL_NO_ERROR) {}
    GLuint texture = 0;
    new_texture(&texture);
    gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, static_cast<GLeglImageOES>(image));
    if (gl.GetError() != GL_NO_ERROR) {
      gl.DeleteTextures(1, &texture);
      destroy_image(display, image);
      return false;
    }
    drop_image(s);
    s.image = image;
    s.imported = texture;
    s.layout = 1;  // the driver hands the texels out as R, G, B
    return true;
  }

  bool import(Source& s, const VideoFrame& f) {
    if (!dmabuf) return false;
    const auto buffer = f.storage->dmabuf();
    if (!buffer) return false;
    std::uint32_t format = 0;
    if (f.format == PixelFormat::Bgra8) format = fourcc('X', 'R', '2', '4');
    else if (f.format == PixelFormat::Rgba8) format = fourcc('X', 'B', '2', '4');
    else return false;
    return bind_image(s, {f.width, f.height}, &*buffer, format);
  }

  // The composition texture stores BGRA in GL's RGBA order. Write native
  // ARGB8888 on the encoder's own surface, without mapping it on the CPU.
  bool write_surface(Size size, const DmaBuf& buffer) {
    Source output;
    if (!dmabuf || !bind_image(output, size, &buffer, fourcc('A', 'R', '2', '4'))) return false;
    const auto texture = targets.at(std::uint64_t{size.width} << 32 | size.height).id;
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output.imported, 0);
    bool ok = gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
      gl.Viewport(0, 0, size.width, size.height);
      gl.UseProgram(overlay_program);
      gl.Uniform2i(u_overlay_origin, 0, 0);
      gl.Uniform1i(u_to_va, 1);
      gl.ActiveTexture(GL_TEXTURE0);
      gl.BindTexture(GL_TEXTURE_2D, texture);
      gl.DrawArrays(GL_TRIANGLES, 0, 3);
      gl.Uniform1i(u_to_va, 0);
      gl.Finish();  // VA and the capture buffer owner may immediately reuse the pixels
      ok = gl.GetError() == GL_NO_ERROR;
    }
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    drop_image(output);
    return ok;
  }

  // Brings the textures of a source up to date with `f`.
  bool take(Source& s, const VideoFrame& f) {
    if (s.storage == f.storage) return true;
    s.storage.reset();
    if (import(s, f)) {
      s.storage = f.storage;
      return true;
    }
    // A buffer that cannot be imported is not tried again for later frames.
    if (f.storage->dmabuf()) dmabuf = false;
    drop_image(s);
    if (f.storage->bytes().empty()) return false;
    const int w = static_cast<int>(f.width), h = static_cast<int>(f.height);
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    const auto plane = [&](int i, int pw, int ph, int bpp) {
      return upload(s.planes[i], pw, ph, bpp, f.planes[i].stride, f.plane_bytes(i).data());
    };
    bool ok = false;
    switch (f.format) {
      case PixelFormat::Bgra8:
      case PixelFormat::Rgba8:
        s.layout = f.format == PixelFormat::Bgra8 ? 0 : 1;
        ok = plane(0, w, h, 4);
        break;
      case PixelFormat::Nv12:
        s.layout = 2;
        ok = plane(0, w, h, 1) && plane(1, cw, ch, 2);
        break;
      case PixelFormat::I420:
        s.layout = 3;
        ok = plane(0, w, h, 1) && plane(1, cw, ch, 1) && plane(2, cw, ch, 1);
        break;
    }
    if (ok) s.storage = f.storage;
    return ok;
  }

  bool bind_target(Size canvas) {
    Texture& t = targets[std::uint64_t{canvas.width} << 32 | canvas.height];
    const bool created = !t.id;
    if (created) {
      new_texture(&t.id);
      gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(canvas.width),
                    static_cast<GLsizei>(canvas.height), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.id, 0);
    return gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  }

  void draw_source(const Source& s, const VideoFrame& f, const Rect& dst) {
    gl.UseProgram(source_program);
    for (int i = 0; i < 3; ++i) {
      gl.ActiveTexture(GL_TEXTURE0 + i);
      gl.BindTexture(GL_TEXTURE_2D, i == 0 && s.imported ? s.imported : s.planes[i].id);
    }
    gl.Uniform1i(u_layout, s.layout);
    gl.Uniform2i(u_src, static_cast<GLint>(f.width), static_cast<GLint>(f.height));
    gl.Uniform2i(u_origin, dst.x, dst.y);
    gl.Uniform2i(u_size, static_cast<GLint>(dst.width), static_cast<GLint>(dst.height));
    gl.Viewport(dst.x, dst.y, static_cast<GLsizei>(dst.width), static_cast<GLsizei>(dst.height));
    gl.DrawArrays(GL_TRIANGLES, 0, 3);
  }

  bool draw_overlay(const Placement& p) {
    const auto& dst = p.destination;
    const std::size_t stride = std::size_t{dst.width} * 4;
    Picture& picture = pictures[p.overlay];
    if (!picture.texture.id) {
      const auto pixels = p.overlay->bytes();
      if (pixels.size() < stride * dst.height ||
          !upload(picture.texture, static_cast<int>(dst.width), static_cast<int>(dst.height), 4,
                  stride, pixels.data())) {
        return false;
      }
    }
    picture.used = composition;
    gl.UseProgram(overlay_program);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, picture.texture.id);
    gl.Uniform2i(u_overlay_origin, dst.x, dst.y);
    gl.Viewport(dst.x, dst.y, static_cast<GLsizei>(dst.width), static_cast<GLsizei>(dst.height));
    gl.Enable(GL_BLEND);
    gl.BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl.DrawArrays(GL_TRIANGLES, 0, 3);
    gl.Disable(GL_BLEND);
    return true;
  }

  // Overlay pictures that no canvas has drawn for a while are forgotten.
  void trim_pictures() {
    for (auto it = pictures.begin(); it != pictures.end();) {
      if (composition - it->second.used > 240) {
        gl.DeleteTextures(1, &it->second.texture.id);
        it = pictures.erase(it);
      } else {
        ++it;
      }
    }
  }
};

GpuCompositor::GpuCompositor(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
GpuCompositor::~GpuCompositor() = default;

std::unique_ptr<GpuCompositor> GpuCompositor::create(std::string* why) {
  const auto fail = [&](const char* reason) -> std::unique_ptr<GpuCompositor> {
    if (why) *why = reason;
    return nullptr;
  };
  auto impl = std::make_unique<Impl>();
  Impl& m = *impl;
  m.display = headless_display();
  if (m.display == EGL_NO_DISPLAY) return fail("no EGL display without a window");
  const char* extensions = eglQueryString(m.display, EGL_EXTENSIONS);
  if (!has_extension(extensions, "EGL_KHR_surfaceless_context")) {
    return fail("EGL cannot draw without a surface");
  }
  if (!eglBindAPI(EGL_OPENGL_ES_API)) return fail("no OpenGL ES");
  EGLConfig config = EGL_NO_CONFIG_KHR;
  if (!has_extension(extensions, "EGL_KHR_no_config_context")) {
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(m.display, wanted, &config, 1, &count) || count < 1) {
      return fail("no EGL configuration");
    }
  }
  const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  m.context = eglCreateContext(m.display, config, EGL_NO_CONTEXT, version);
  if (m.context == EGL_NO_CONTEXT) return fail("no OpenGL ES 3 context");

  const Impl::Current current(m);
  if (!current.ok || !m.gl.load()) return fail("OpenGL ES 3 is not usable");
  const auto* name = reinterpret_cast<const char*>(m.gl.GetString(GL_RENDERER));
  m.renderer = name ? name : "unknown GPU";
  for (const char* software : {"llvmpipe", "softpipe", "SWR", "Software"}) {
    if (m.renderer.find(software) != std::string::npos) return fail("only a software renderer");
  }
  m.gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &m.max_texture);
  m.source_program = m.program(kSource);
  m.overlay_program = m.program(kOverlay);
  if (!m.source_program || !m.overlay_program) return fail("the shaders did not compile");
  const auto uniform = [&](GLuint program, const char* n) {
    return m.gl.GetUniformLocation(program, n);
  };
  m.u_layout = uniform(m.source_program, "u_layout");
  m.u_src = uniform(m.source_program, "u_src");
  m.u_origin = uniform(m.source_program, "u_origin");
  m.u_size = uniform(m.source_program, "u_size");
  m.u_overlay_origin = uniform(m.overlay_program, "u_origin");
  m.u_to_va = uniform(m.overlay_program, "u_to_va");
  m.gl.UseProgram(m.source_program);
  m.gl.Uniform1i(uniform(m.source_program, "u_p0"), 0);
  m.gl.Uniform1i(uniform(m.source_program, "u_p1"), 1);
  m.gl.Uniform1i(uniform(m.source_program, "u_p2"), 2);
  m.gl.GenFramebuffers(1, &m.framebuffer);

  m.create_image =
      reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  m.destroy_image =
      reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  m.dmabuf = m.create_image && m.destroy_image && m.gl.EGLImageTargetTexture2DOES &&
             has_extension(extensions, "EGL_EXT_image_dma_buf_import") &&
             has_extension(extensions, "EGL_EXT_image_dma_buf_import_modifiers");
  return std::unique_ptr<GpuCompositor>(new GpuCompositor(std::move(impl)));
}

std::optional<VideoFrame> GpuCompositor::compose(Size canvas, const std::vector<Placement>& plan,
                                                 const VideoFrame* screen, const VideoFrame* camera,
                                                 MediaTime pts, EncoderTarget* target, bool readback) {
  Impl& m = *impl_;
  const Impl::Current current(m);
  if (!current.ok || canvas.width == 0 || canvas.height == 0 ||
      canvas.width > static_cast<std::uint32_t>(m.max_texture) ||
      canvas.height > static_cast<std::uint32_t>(m.max_texture)) {
    return std::nullopt;
  }
  while (m.gl.GetError() != GL_NO_ERROR) {}
  ++m.composition;
  if (!m.bind_target(canvas)) return std::nullopt;
  const auto w = static_cast<GLsizei>(canvas.width), h = static_cast<GLsizei>(canvas.height);
  m.gl.Viewport(0, 0, w, h);
  m.gl.Enable(GL_SCISSOR_TEST);
  m.gl.Scissor(0, 0, w, h);
  m.gl.ClearColor(0, 0, 0, 1);
  m.gl.Clear(GL_COLOR_BUFFER_BIT);

  for (const Placement& p : plan) {
    if (p.overlay) {
      if (!m.draw_overlay(p)) return std::nullopt;
      continue;
    }
    const bool is_screen = p.slot == SourceSlot::Screen;
    const VideoFrame* f = is_screen ? screen : camera;
    if (!f || !is_valid_frame(*f)) continue;
    Source& source = m.sources[is_screen ? 0 : 1];
    if (!m.take(source, *f)) return std::nullopt;
    m.draw_source(source, *f, p.destination);
  }

  m.trim_pictures();
  if (m.gl.GetError() != GL_NO_ERROR) return std::nullopt;
  if (target) {
    target->written = m.write_surface(canvas, target->buffer);
    if (target->written && !readback) return VideoFrame{};
  }
  const std::size_t stride = std::size_t{canvas.width} * 4;
  auto storage = m.pool->take(stride * canvas.height);
  m.gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
  m.gl.ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, storage->writable());
  if (m.gl.GetError() != GL_NO_ERROR) return std::nullopt;

  VideoFrame out;
  out.width = canvas.width;
  out.height = canvas.height;
  out.format = PixelFormat::Bgra8;
  out.pts = pts;
  out.planes[0] = {0, static_cast<std::uint32_t>(stride)};
  out.storage = std::move(storage);
  return out;
}

const std::string& GpuCompositor::renderer() const noexcept { return impl_->renderer; }
bool GpuCompositor::imports_dmabuf() const noexcept { return impl_->dmabuf; }

}  // namespace obsunix::media

#endif
