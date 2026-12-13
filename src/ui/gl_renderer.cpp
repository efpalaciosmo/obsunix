#include "gl_renderer.hpp"

#include <GLES2/gl2.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>

#include "raster.hpp"
#include "theme.hpp"

namespace obsunix::ui {
namespace {

#define OBSUNIX_GL_FUNCTIONS(X)                                                                   \
  X(CreateShader) X(ShaderSource) X(CompileShader) X(GetShaderiv) X(GetShaderInfoLog)             \
  X(DeleteShader) X(CreateProgram) X(AttachShader) X(LinkProgram) X(GetProgramiv)                  \
  X(GetProgramInfoLog) X(DeleteProgram) X(UseProgram) X(GetAttribLocation)                         \
  X(GetUniformLocation) X(Uniform1f) X(Uniform1i) X(Uniform2f) X(Uniform4f)                        \
  X(EnableVertexAttribArray) X(DisableVertexAttribArray) X(VertexAttribPointer) X(DrawArrays)      \
  X(GenTextures) X(DeleteTextures) X(BindTexture) X(TexImage2D) X(TexSubImage2D)                   \
  X(TexParameteri) X(PixelStorei) X(ActiveTexture) X(Enable) X(Disable) X(BlendFunc)               \
  X(Viewport) X(ClearColor) X(Clear) X(ReadPixels) X(GetString)

struct Gl {
#define X(name) decltype(&gl##name) name = nullptr;
  OBSUNIX_GL_FUNCTIONS(X)
#undef X

  bool load(GlLoader loader, std::string* missing) {
    bool ok = true;
#define X(name)                                                                          \
  name = reinterpret_cast<decltype(&gl##name)>(loader("gl" #name));                       \
  if (!name) {                                                                            \
    ok = false;                                                                           \
    if (missing) *missing = "gl" #name;                                                   \
  }
    OBSUNIX_GL_FUNCTIONS(X)
#undef X
    return ok;
  }
};

constexpr const char* kVertex = R"(
attribute vec2 a_pos;
attribute vec2 a_uv;
uniform vec2 u_view;
varying vec2 v_pos;
varying vec2 v_uv;
void main() {
  v_pos = a_pos;
  v_uv = a_uv;
  gl_Position = vec4(a_pos.x / u_view.x * 2.0 - 1.0, 1.0 - a_pos.y / u_view.y * 2.0, 0.0, 1.0);
}
)";

constexpr const char* kRectFragment = R"(
precision highp float;
uniform vec4 u_rect;
uniform float u_radius;
uniform float u_stroke;
uniform vec4 u_color;
varying vec2 v_pos;
varying vec2 v_uv;
float sd(vec2 p, vec2 c, vec2 h, float r) {
  vec2 q = abs(p - c) - (h - vec2(r));
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
void main() {
  vec2 h = u_rect.zw * 0.5;
  vec2 c = u_rect.xy + h;
  float r = min(u_radius, min(h.x, h.y));
  float cov = clamp(0.5 - sd(v_pos, c, h, r), 0.0, 1.0);
  if (u_stroke > 0.0) {
    float ri = max(r - u_stroke, 0.0);
    cov *= 1.0 - clamp(0.5 - sd(v_pos, c, h - vec2(u_stroke), ri), 0.0, 1.0);
  }
  gl_FragColor = vec4(u_color.rgb, u_color.a * cov);
}
)";

constexpr const char* kTextFragment = R"(
precision mediump float;
uniform sampler2D u_tex;
uniform vec4 u_color;
varying vec2 v_pos;
varying vec2 v_uv;
void main() {
  gl_FragColor = vec4(u_color.rgb, u_color.a * texture2D(u_tex, v_uv).a);
}
)";

constexpr const char* kImageFragment = R"(
precision mediump float;
uniform sampler2D u_tex;
uniform bool u_bgra;
varying vec2 v_pos;
varying vec2 v_uv;
void main() {
  vec3 pixel = texture2D(u_tex, v_uv).rgb;
  gl_FragColor = vec4(u_bgra ? pixel.bgr : pixel, 1.0);
}
)";

struct Program {
  GLuint id = 0;
  GLint pos = -1, uv = -1, view = -1, rect = -1, radius = -1, stroke = -1, color = -1, tex = -1;
};

struct AtlasEntry {
  float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
  int w = 0, h = 0;
};

constexpr int kAtlas = 1024;

float cf(std::uint8_t v) { return static_cast<float>(v) / 255.0f; }

}  // namespace

struct GlRenderer::Impl {
  Gl gl;
  const Font* font = nullptr;
  Program rect, text, image;
  GLint image_bgra = -1;
  struct Picture {
    GLuint texture = 0;
    int w = 0, h = 0;
    bool bgra = false;
  };
  GLuint atlas = 0;
  std::array<Picture, 2> pictures;  // horizontal, vertical
  int pen_x = 1, pen_y = 1, row_h = 0;
  std::map<std::uint64_t, AtlasEntry> glyphs;
  std::vector<std::uint8_t> scratch;

  GLuint compile(GLenum type, const char* source, std::string* error) {
    const GLuint sh = gl.CreateShader(type);
    gl.ShaderSource(sh, 1, &source, nullptr);
    gl.CompileShader(sh);
    GLint ok = 0;
    gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[512] = {};
      gl.GetShaderInfoLog(sh, sizeof log, nullptr, log);
      if (error) *error = std::string("shader: ") + log;
      gl.DeleteShader(sh);
      return 0;
    }
    return sh;
  }

  bool build(Program& p, const char* fragment, std::string* error) {
    const GLuint vs = compile(GL_VERTEX_SHADER, kVertex, error);
    const GLuint fs = compile(GL_FRAGMENT_SHADER, fragment, error);
    if (!vs || !fs) return false;
    p.id = gl.CreateProgram();
    gl.AttachShader(p.id, vs);
    gl.AttachShader(p.id, fs);
    gl.LinkProgram(p.id);
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);
    GLint ok = 0;
    gl.GetProgramiv(p.id, GL_LINK_STATUS, &ok);
    if (!ok) {
      char log[512] = {};
      gl.GetProgramInfoLog(p.id, sizeof log, nullptr, log);
      if (error) *error = std::string("program: ") + log;
      return false;
    }
    p.pos = gl.GetAttribLocation(p.id, "a_pos");
    p.uv = gl.GetAttribLocation(p.id, "a_uv");
    p.view = gl.GetUniformLocation(p.id, "u_view");
    p.rect = gl.GetUniformLocation(p.id, "u_rect");
    p.radius = gl.GetUniformLocation(p.id, "u_radius");
    p.stroke = gl.GetUniformLocation(p.id, "u_stroke");
    p.color = gl.GetUniformLocation(p.id, "u_color");
    p.tex = gl.GetUniformLocation(p.id, "u_tex");
    return true;
  }

  GLuint make_texture(GLenum format, int w, int h, const void* data) {
    GLuint t = 0;
    gl.GenTextures(1, &t);
    gl.BindTexture(GL_TEXTURE_2D, t);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), w, h, 0, format, GL_UNSIGNED_BYTE, data);
    return t;
  }

  void reset_atlas() {
    glyphs.clear();
    pen_x = pen_y = 1;
    row_h = 0;
    std::vector<std::uint8_t> zero(static_cast<std::size_t>(kAtlas) * kAtlas, 0);
    gl.BindTexture(GL_TEXTURE_2D, atlas);
    gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kAtlas, kAtlas, GL_ALPHA, GL_UNSIGNED_BYTE, zero.data());
  }

  const AtlasEntry* entry(char32_t cp, int px, bool bold) {
    const std::uint64_t key = (static_cast<std::uint64_t>(cp) << 16) |
                              (static_cast<std::uint64_t>(px & 0x7FFF) << 1) | (bold ? 1u : 0u);
    if (auto it = glyphs.find(key); it != glyphs.end()) return &it->second;
    const Glyph& g = font->glyph(cp, px, bold);
    AtlasEntry e;
    e.w = g.width;
    e.h = g.height;
    if (g.width > 0 && g.height > 0) {
      if (pen_x + g.width + 1 > kAtlas) {
        pen_x = 1;
        pen_y += row_h + 1;
        row_h = 0;
      }
      if (pen_y + g.height + 1 > kAtlas) {
        reset_atlas();  // earlier draws are already queued; later ones re-add what they need
      }
      gl.BindTexture(GL_TEXTURE_2D, atlas);
      gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
      gl.TexSubImage2D(GL_TEXTURE_2D, 0, pen_x, pen_y, g.width, g.height, GL_ALPHA, GL_UNSIGNED_BYTE,
                       g.alpha.data());
      e.u0 = static_cast<float>(pen_x) / kAtlas;
      e.v0 = static_cast<float>(pen_y) / kAtlas;
      e.u1 = static_cast<float>(pen_x + g.width) / kAtlas;
      e.v1 = static_cast<float>(pen_y + g.height) / kAtlas;
      pen_x += g.width + 1;
      row_h = std::max(row_h, g.height);
    }
    return &glyphs.emplace(key, e).first->second;
  }

  void quad(const Program& p, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
    const GLfloat v[] = {x0, y0, u0, v0, x1, y0, u1, v0, x0, y1, u0, v1,
                         x1, y0, u1, v0, x1, y1, u1, v1, x0, y1, u0, v1};
    gl.VertexAttribPointer(static_cast<GLuint>(p.pos), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), v);
    if (p.uv >= 0) gl.VertexAttribPointer(static_cast<GLuint>(p.uv), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), v + 2);
    gl.DrawArrays(GL_TRIANGLES, 0, 6);
  }

  void use(const Program& p, float vw, float vh) {
    gl.UseProgram(p.id);
    gl.Uniform2f(p.view, vw, vh);
    gl.EnableVertexAttribArray(static_cast<GLuint>(p.pos));
    if (p.uv >= 0) gl.EnableVertexAttribArray(static_cast<GLuint>(p.uv));
  }

  void draw_rect(Rect r, Color c, float radius, float stroke, float vw, float vh) {
    use(rect, vw, vh);
    gl.Uniform4f(rect.rect, r.x, r.y, r.w, r.h);
    gl.Uniform1f(rect.radius, radius);
    gl.Uniform1f(rect.stroke, stroke);
    gl.Uniform4f(rect.color, cf(c.r), cf(c.g), cf(c.b), cf(c.a));
    quad(rect, r.x - 1, r.y - 1, r.right() + 1, r.bottom() + 1, 0, 0, 0, 0);
  }

  void draw_text(const Text& t, float scale, float vw, float vh) {
    const auto placed = place_text(*font, t, scale);
    if (placed.glyphs.empty()) return;
    use(text, vw, vh);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, atlas);
    gl.Uniform1i(text.tex, 0);
    gl.Uniform4f(text.color, cf(t.color.r), cf(t.color.g), cf(t.color.b), cf(t.color.a));
    for (const auto& pg : placed.glyphs) {
      const AtlasEntry* e = entry(pg.codepoint, placed.px, t.bold);
      if (!e || e->w == 0) continue;
      gl.BindTexture(GL_TEXTURE_2D, atlas);
      quad(text, static_cast<float>(pg.x), static_cast<float>(pg.y), static_cast<float>(pg.x + e->w),
           static_cast<float>(pg.y + e->h), e->u0, e->v0, e->u1, e->v1);
    }
  }

  void upload_preview(Picture& picture, const VideoFrame* frame) {
    const void* pixels = nullptr;
    picture.bgra = false;
    if (frame && frame->width && frame->height) {
      // The engine publishes tightly packed BGRA. Upload those bytes as-is
      // and swap red and blue when sampling the (usually smaller) preview.
      const std::size_t row = std::size_t{frame->width} * 4;
      if ((frame->format == PixelFormat::Bgra8 || frame->format == PixelFormat::Rgba8) &&
          frame->planes[0].stride == row) {
        const auto plane = frame->plane_bytes(0);
        if (plane.size() >= row * frame->height) {
          pixels = plane.data();
          picture.bgra = frame->format == PixelFormat::Bgra8;
        }
      } else if (frame_to_rgba(*frame, scratch)) {
        pixels = scratch.data();
      }
    }
    if (!pixels) {
      picture.w = picture.h = 0;
      return;
    }
    gl.BindTexture(GL_TEXTURE_2D, picture.texture);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const int w = static_cast<int>(frame->width), h = static_cast<int>(frame->height);
    if (w != picture.w || h != picture.h) {
      gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
      picture.w = w;
      picture.h = h;
    } else {
      gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    }
  }

  void draw_preview(const Picture& picture, Rect box, float vw, float vh) {
    if (picture.w == 0 || picture.h == 0) return;
    const Rect dst = letterbox(box, static_cast<float>(picture.w), static_cast<float>(picture.h));
    use(image, vw, vh);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, picture.texture);
    gl.Uniform1i(image.tex, 0);
    gl.Uniform1i(image_bgra, picture.bgra);
    quad(image, dst.x, dst.y, dst.right(), dst.bottom(), 0, 0, 1, 1);
  }
};

GlRenderer::GlRenderer() : impl_(std::make_unique<Impl>()) {}

GlRenderer::~GlRenderer() {
  auto& g = impl_->gl;
  if (impl_->atlas) g.DeleteTextures(1, &impl_->atlas);
  for (const auto& picture : impl_->pictures) {
    if (picture.texture) g.DeleteTextures(1, &picture.texture);
  }
  for (const auto* p : {&impl_->rect, &impl_->text, &impl_->image}) {
    if (p->id) g.DeleteProgram(p->id);
  }
}

std::unique_ptr<GlRenderer> GlRenderer::create(const Font& font, GlLoader loader, std::string* error) {
  std::unique_ptr<GlRenderer> r(new GlRenderer());
  auto& i = *r->impl_;
  std::string missing;
  if (!i.gl.load(loader, &missing)) {
    if (error) *error = "missing OpenGL ES entry point " + missing;
    return nullptr;
  }
  i.font = &font;
  if (!i.build(i.rect, kRectFragment, error) || !i.build(i.text, kTextFragment, error) ||
      !i.build(i.image, kImageFragment, error)) {
    return nullptr;
  }
  i.image_bgra = i.gl.GetUniformLocation(i.image.id, "u_bgra");
  i.atlas = i.make_texture(GL_ALPHA, kAtlas, kAtlas, nullptr);
  i.reset_atlas();
  for (auto& picture : i.pictures) picture.texture = i.make_texture(GL_RGBA, 1, 1, nullptr);
  return r;
}

void GlRenderer::render(const DrawList& ops, int buffer_w, int buffer_h, float scale,
                        const VideoFrame* preview, bool new_preview, const VideoFrame* vertical,
                        bool new_vertical) {
  auto& i = *impl_;
  auto& g = i.gl;
  const float vw = static_cast<float>(buffer_w), vh = static_cast<float>(buffer_h);
  g.Viewport(0, 0, buffer_w, buffer_h);
  const auto* background = ops.empty() ? nullptr : std::get_if<FillRect>(&ops.front());
  const auto clear = background ? background->fill : theme::kDefault.window;
  g.ClearColor(cf(clear.r), cf(clear.g), cf(clear.b), 1.0f);
  g.Clear(GL_COLOR_BUFFER_BIT);
  g.Enable(GL_BLEND);
  g.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  if (new_preview) i.upload_preview(i.pictures[0], preview);
  if (new_vertical) i.upload_preview(i.pictures[1], vertical);

  const auto sc = [scale](Rect r) { return Rect{r.x * scale, r.y * scale, r.w * scale, r.h * scale}; };
  for (const auto& op : ops) {
    if (const auto* f = std::get_if<FillRect>(&op)) {
      i.draw_rect(sc(f->rect), f->fill, f->radius * scale, 0, vw, vh);
    } else if (const auto* s = std::get_if<StrokeRect>(&op)) {
      i.draw_rect(sc(s->rect), s->color, s->radius * scale, s->width * scale, vw, vh);
    } else if (const auto* t = std::get_if<Text>(&op)) {
      i.draw_text(*t, scale, vw, vh);
    } else if (const auto* p = std::get_if<PreviewSurface>(&op)) {
      i.draw_preview(i.pictures[p->source == 0 ? 0 : 1], sc(p->box), vw, vh);
    }
  }
}

}  // namespace obsunix::ui

namespace obsunix::ui {

Image GlRenderer::read_pixels(int width, int height) {
  Image img;
  img.width = width;
  img.height = height;
  std::vector<std::uint8_t> raw(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
  impl_->gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
  impl_->gl.ReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
  img.rgba.resize(raw.size());
  const std::size_t stride = static_cast<std::size_t>(width) * 4;
  for (int y = 0; y < height; ++y) {  // GL rows run bottom to top
    std::copy_n(&raw[static_cast<std::size_t>(height - 1 - y) * stride], stride,
                &img.rgba[static_cast<std::size_t>(y) * stride]);
  }
  for (std::size_t i = 3; i < img.rgba.size(); i += 4) img.rgba[i] = 255;
  return img;
}

}  // namespace obsunix::ui

namespace obsunix::ui {

std::string GlRenderer::description() const {
  const auto text = [&](GLenum name) {
    const auto* s = impl_->gl.GetString(name);
    return s ? std::string(reinterpret_cast<const char*>(s)) : std::string("?");
  };
  return text(GL_RENDERER) + " (" + text(GL_VERSION) + ")";
}

}  // namespace obsunix::ui
