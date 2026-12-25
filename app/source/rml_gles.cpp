// Based on RmlUi's GL3 backend, cut down to what the CPU renderer also does.
#ifdef __SWITCH__
#include "rml_gles.h"
#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <new>
#include <switch.h>

namespace {
const char kVertexShader[] = R"(#version 300 es
uniform vec2 u_scale;
uniform vec2 u_translate;
in vec2 a_pos;
in vec4 a_colour;
in vec2 a_uv;
out vec4 v_colour;
out vec2 v_uv;
void main() {
  v_colour = a_colour;
  v_uv = a_uv;
  vec2 p = (a_pos + u_translate) * u_scale;
  gl_Position = vec4(p.x - 1.0, 1.0 - p.y, 0.0, 1.0);
}
)";
const char kFragmentShader[] = R"(#version 300 es
precision mediump float;
uniform sampler2D u_tex;
in vec4 v_colour;
in vec2 v_uv;
out vec4 frag;
void main() { frag = v_colour * texture(u_tex, v_uv); }
)";
enum : GLuint { kPos = 0, kColour = 1, kUv = 2 };

struct Geometry {
  GLuint vao = 0, vbo = 0, ibo = 0;
  GLsizei count = 0;
};
struct Texture {
  GLuint id = 0;
};

struct QuadVertex {
  float x, y;
  uint8_t r, g, b, a;
  float u, v;
};

GLuint compile(GLenum type, const char* src, char* err, size_t err_size) {
  GLuint s = glCreateShader(type);
  if (!s) {
    std::snprintf(err, err_size, "glCreateShader failed");
    return 0;
  }
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = GL_FALSE;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (ok != GL_TRUE) {
    GLsizei n = 0;
    glGetShaderInfoLog(s, GLsizei(err_size), &n, err);
    glDeleteShader(s);
    return 0;
  }
  return s;
}
}  // namespace

void GlesRenderer::logf(const char* fmt, ...) {
  if (!log_) return;
  char line[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  log_(line);
}

bool GlesRenderer::gl_ok(const char* what) {
  GLenum e = glGetError(), first = e;
  while (e != GL_NO_ERROR) e = glGetError();
  if (first == GL_NO_ERROR) return true;
  logf("gpu: %s: GL error 0x%x", what, unsigned(first));
  return false;
}

bool GlesRenderer::init(int w, int h, void (*log)(const char* line)) {
  log_ = log;
  w_ = w;
  h_ = h;
  auto fail = [&](const char* what) {
    logf("gpu: %s (egl 0x%x)", what, unsigned(eglGetError()));
    shutdown();
    return false;
  };
  dpy_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (dpy_ == EGL_NO_DISPLAY) return fail("eglGetDisplay failed");
  EGLint major = 0, minor = 0;
  if (!eglInitialize(dpy_, &major, &minor)) return fail("eglInitialize failed");
  egl_init_ = true;
  if (!eglBindAPI(EGL_OPENGL_ES_API)) return fail("eglBindAPI(GLES) failed");
  const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                             EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_NONE};
  EGLConfig cfg = nullptr;
  EGLint ncfg = 0;
  if (!eglChooseConfig(dpy_, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1 || !cfg) return fail("no RGBA8/GLES3 EGL config");
  surf_ = eglCreateWindowSurface(dpy_, cfg, nwindowGetDefault(), nullptr);
  if (surf_ == EGL_NO_SURFACE) return fail("eglCreateWindowSurface failed");
  const EGLint ctx_attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
  ctx_ = eglCreateContext(dpy_, cfg, EGL_NO_CONTEXT, ctx_attr);
  if (ctx_ == EGL_NO_CONTEXT) return fail("eglCreateContext(GLES 3.0) failed");
  if (!eglMakeCurrent(dpy_, surf_, surf_, ctx_)) return fail("eglMakeCurrent failed");
  // eglSwapBuffers paces the UI thread.
  if (!eglSwapInterval(dpy_, 1)) logf("gpu: eglSwapInterval(1) failed (egl 0x%x); going on", unsigned(eglGetError()));
  const char* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
  const char* ren = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
  logf("gpu: EGL %d.%d, %s, %s", int(major), int(minor), ver ? ver : "?", ren ? ren : "?");

  char err[512] = {};
  GLuint vs = compile(GL_VERTEX_SHADER, kVertexShader, err, sizeof err);
  GLuint fs = vs ? compile(GL_FRAGMENT_SHADER, kFragmentShader, err, sizeof err) : 0;
  if (!vs || !fs) {
    if (vs) glDeleteShader(vs);
    logf("gpu: shader did not compile: %s", err);
    return fail("shader");
  }
  prog_ = glCreateProgram();
  if (prog_) {
    glAttachShader(prog_, vs);
    glAttachShader(prog_, fs);
    glBindAttribLocation(prog_, kPos, "a_pos");
    glBindAttribLocation(prog_, kColour, "a_colour");
    glBindAttribLocation(prog_, kUv, "a_uv");
    glLinkProgram(prog_);
  }
  glDeleteShader(vs);
  glDeleteShader(fs);
  GLint linked = GL_FALSE;
  if (prog_) glGetProgramiv(prog_, GL_LINK_STATUS, &linked);
  if (linked != GL_TRUE) {
    if (prog_) glGetProgramInfoLog(prog_, sizeof err, nullptr, err);
    logf("gpu: program did not link: %s", err);
    return fail("programa");
  }
  u_scale_ = glGetUniformLocation(prog_, "u_scale");
  u_translate_ = glGetUniformLocation(prog_, "u_translate");
  u_tex_ = glGetUniformLocation(prog_, "u_tex");
  glUseProgram(prog_);
  glUniform1i(u_tex_, 0);
  glUniform2f(u_scale_, 2.0f / float(w_), 2.0f / float(h_));

  const uint32_t white = 0xFFFFFFFFu;
  white_ = upload(&white, 1, 1);
  if (!white_) return fail("white texture");

  glGenVertexArrays(1, &quad_vao_);
  glGenBuffers(1, &quad_vbo_);
  if (!quad_vao_ || !quad_vbo_) return fail("quad buffers");
  glBindVertexArray(quad_vao_);
  glBindBuffer(GL_ARRAY_BUFFER, quad_vbo_);
  glBufferData(GL_ARRAY_BUFFER, 4 * sizeof(QuadVertex), nullptr, GL_DYNAMIC_DRAW);
  glEnableVertexAttribArray(kPos);
  glEnableVertexAttribArray(kColour);
  glEnableVertexAttribArray(kUv);
  glVertexAttribPointer(kPos, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex), reinterpret_cast<void*>(offsetof(QuadVertex, x)));
  glVertexAttribPointer(kColour, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(QuadVertex), reinterpret_cast<void*>(offsetof(QuadVertex, r)));
  glVertexAttribPointer(kUv, 2, GL_FLOAT, GL_FALSE, sizeof(QuadVertex), reinterpret_cast<void*>(offsetof(QuadVertex, u)));
  glBindVertexArray(0);
  if (!gl_ok("quad")) return fail("quad");

  scenes_ = make_scenes();
  if (!scenes_) logf("gpu: no off-screen scenes: drawing straight to the window, without transitions");

  // Present one frame now, so a broken window fails here instead of showing a black screen.
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, w_, h_);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  if (!gl_ok("first frame")) return fail("first frame");
  if (!eglSwapBuffers(dpy_, surf_)) return fail("eglSwapBuffers of the first frame failed");
  logf("gpu: ready (%dx%d)", w_, h_);
  return true;
}

bool GlesRenderer::make_scenes() {
  for (int i = 0; i < 2; i++) {
    scene_tex_[i] = upload(nullptr, w_, h_);
    if (!scene_tex_[i]) return false;
    glGenFramebuffers(1, &scene_fbo_[i]);
    if (!scene_fbo_[i]) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_[i]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scene_tex_[i], 0);
    const GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
      logf("gpu: scene %d incomplete (0x%x)", i, unsigned(st));
      return false;
    }
  }
  return gl_ok("cenas");
}

void GlesRenderer::shutdown() {
  if (ctx_ != EGL_NO_CONTEXT && eglGetCurrentContext() == ctx_) {
    for (int i = 0; i < 2; i++) {
      if (scene_fbo_[i]) glDeleteFramebuffers(1, &scene_fbo_[i]);
      if (scene_tex_[i]) glDeleteTextures(1, &scene_tex_[i]);
      scene_fbo_[i] = scene_tex_[i] = 0;
    }
    if (quad_vbo_) glDeleteBuffers(1, &quad_vbo_);
    if (quad_vao_) glDeleteVertexArrays(1, &quad_vao_);
    if (white_) glDeleteTextures(1, &white_);
    if (prog_) glDeleteProgram(prog_);
  }
  quad_vbo_ = quad_vao_ = white_ = prog_ = 0;
  scenes_ = have_old_ = drawn_ = in_frame_ = false;
  cur_ = swap_failures_ = swap_fail_run_ = 0;
  if (dpy_ != EGL_NO_DISPLAY) {
    if (egl_init_) eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (ctx_ != EGL_NO_CONTEXT) eglDestroyContext(dpy_, ctx_);
    if (surf_ != EGL_NO_SURFACE) eglDestroySurface(dpy_, surf_);
    if (egl_init_) eglTerminate(dpy_);
    eglReleaseThread();
  }
  ctx_ = EGL_NO_CONTEXT;
  surf_ = EGL_NO_SURFACE;
  dpy_ = EGL_NO_DISPLAY;
  egl_init_ = false;
}

GLuint GlesRenderer::upload(const uint32_t* px, int w, int h) {
  GLuint id = 0;
  glGenTextures(1, &id);
  if (!id) return 0;
  glBindTexture(GL_TEXTURE_2D, id);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
  if (!gl_ok("textura")) {
    glDeleteTextures(1, &id);
    return 0;
  }
  return id;
}

bool GlesRenderer::begin_frame(bool keep) {
  if (!prog_) return false;
  if (scenes_ && keep && drawn_) {
    cur_ = 1 - cur_;
    have_old_ = true;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, scenes_ ? scene_fbo_[cur_] : 0);
  glViewport(0, 0, w_, h_);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(prog_);
  glEnable(GL_BLEND);
  glBlendEquation(GL_FUNC_ADD);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glActiveTexture(GL_TEXTURE0);
  scissor_ = false;
  in_frame_ = true;
  t_begin_ = armGetSystemTick();
  return true;
}

void GlesRenderer::quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float alpha) {
  const uint8_t a = uint8_t(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
  const QuadVertex q[4] = {{x0, y0, a, a, a, a, u0, v0}, {x1, y0, a, a, a, a, u1, v0},
                           {x0, y1, a, a, a, a, u0, v1}, {x1, y1, a, a, a, a, u1, v1}};
  glBindBuffer(GL_ARRAY_BUFFER, quad_vbo_);
  glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof q, q);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void GlesRenderer::end_frame(const Transition& tr) {
  if (!in_frame_) return;
  in_frame_ = false;
  const uint64_t t_draw = armGetSystemTick();
  glDisable(GL_SCISSOR_TEST);
  if (scenes_) {
    drawn_ = true;
    // GL rows go from bottom to top.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w_, h_);
    glUniform2f(u_translate_, 0.0f, 0.0f);
    glBindVertexArray(quad_vao_);
    const float W = float(w_), H = float(h_);
    auto v_of = [&](float y) { return 1.0f - y / H; };
    glDisable(GL_BLEND);
    if (tr.active() && have_old_) {
      glBindTexture(GL_TEXTURE_2D, scene_tex_[1 - cur_]);
      quad(0, 0, W, H, 0, 1, 1, 0, 1.0f);
      glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      glBindTexture(GL_TEXTURE_2D, scene_tex_[cur_]);
      const float b0 = float(std::clamp(tr.band_y0, 0, h_)), b1 = float(std::clamp(tr.band_y1, tr.band_y0, h_));
      if (b0 > 0) quad(0, 0, W, b0, 0, 1, 1, v_of(b0), tr.mix);
      if (b1 < H) quad(0, b1, W, H, 0, v_of(b1), 1, 0, tr.mix);
      if (b1 > b0) {
        const float s = float(tr.shift), pad = float(std::abs(tr.shift));
        quad(-pad, b0, W + pad, b1, (-pad - s) / W, v_of(b0), (W + pad - s) / W, v_of(b1), tr.mix);
      }
    } else {
      glBindTexture(GL_TEXTURE_2D, scene_tex_[cur_]);
      quad(0, 0, W, H, 0, 1, 1, 0, 1.0f);
    }
    glBindVertexArray(0);
  }
  const uint64_t t_compose = armGetSystemTick();
  const bool swapped = eglSwapBuffers(dpy_, surf_);
  const uint64_t t_swap = armGetSystemTick();
  st_draw_.add(t_draw - t_begin_);
  st_compose_.add(t_compose - t_draw);
  st_swap_.add(t_swap - t_compose);
  st_frames_++;
  if (swapped) {
    swap_fail_run_ = 0;
  } else {
    if (swap_failures_ < 5) logf("gpu: eglSwapBuffers failed (egl 0x%x)", unsigned(eglGetError()));
    swap_failures_++;
    swap_fail_run_++;
  }
}

void GlesRenderer::take_stats(char* out, size_t size) {
  const uint32_t n = st_frames_ ? st_frames_ : 1;
  auto ms = [](uint64_t ticks) { return double(armTicksToNs(ticks)) / 1e6; };
  std::snprintf(out, size, "draw %.1f ms (worst %.1f), compose %.1f (worst %.1f), swap %.1f (worst %.1f)",
                ms(st_draw_.sum / n), ms(st_draw_.max), ms(st_compose_.sum / n), ms(st_compose_.max), ms(st_swap_.sum / n),
                ms(st_swap_.max));
  st_draw_ = st_compose_ = st_swap_ = Phase();
  st_frames_ = 0;
}

Rml::CompiledGeometryHandle GlesRenderer::CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) {
  if (!prog_ || v.empty() || i.empty()) return 0;
  for (int k : i)   // bad indices would read out of bounds
    if (k < 0 || size_t(k) >= v.size()) return 0;
  Geometry* g = new (std::nothrow) Geometry;
  if (!g) return 0;
  glGenVertexArrays(1, &g->vao);
  glGenBuffers(1, &g->vbo);
  glGenBuffers(1, &g->ibo);
  if (g->vao && g->vbo && g->ibo) {
    glBindVertexArray(g->vao);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(v.size() * sizeof(Rml::Vertex)), v.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(i.size() * sizeof(int)), i.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(kPos);
    glEnableVertexAttribArray(kColour);
    glEnableVertexAttribArray(kUv);
    glVertexAttribPointer(kPos, 2, GL_FLOAT, GL_FALSE, sizeof(Rml::Vertex),
                          reinterpret_cast<void*>(offsetof(Rml::Vertex, position)));
    glVertexAttribPointer(kColour, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Rml::Vertex),
                          reinterpret_cast<void*>(offsetof(Rml::Vertex, colour)));
    glVertexAttribPointer(kUv, 2, GL_FLOAT, GL_FALSE, sizeof(Rml::Vertex),
                          reinterpret_cast<void*>(offsetof(Rml::Vertex, tex_coord)));
    glBindVertexArray(0);
    g->count = GLsizei(i.size());
  }
  if (!g->vao || !g->vbo || !g->ibo || !gl_ok("geometria")) {
    ReleaseGeometry(reinterpret_cast<Rml::CompiledGeometryHandle>(g));
    return 0;
  }
  return reinterpret_cast<Rml::CompiledGeometryHandle>(g);
}

void GlesRenderer::ReleaseGeometry(Rml::CompiledGeometryHandle h) {
  Geometry* g = reinterpret_cast<Geometry*>(h);
  if (!g) return;
  if (prog_) {
    if (g->vao) glDeleteVertexArrays(1, &g->vao);
    if (g->vbo) glDeleteBuffers(1, &g->vbo);
    if (g->ibo) glDeleteBuffers(1, &g->ibo);
  }
  delete g;
}

void GlesRenderer::RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f t, Rml::TextureHandle th) {
  const Geometry* g = reinterpret_cast<const Geometry*>(h);
  if (!in_frame_ || !g || !g->count) return;
  const Texture* tex = reinterpret_cast<const Texture*>(th);
  glBindTexture(GL_TEXTURE_2D, tex && tex->id ? tex->id : white_);
  glUniform2f(u_translate_, t.x, t.y);
  glBindVertexArray(g->vao);
  glDrawElements(GL_TRIANGLES, g->count, GL_UNSIGNED_INT, nullptr);
  glBindVertexArray(0);
}

void GlesRenderer::EnableScissorRegion(bool enable) {
  scissor_ = enable;
  if (!in_frame_) return;
  if (enable) glEnable(GL_SCISSOR_TEST);
  else glDisable(GL_SCISSOR_TEST);
}

void GlesRenderer::SetScissorRegion(Rml::Rectanglei r) {
  scissor_rect_ = r;
  if (!in_frame_) return;
  // GL counts rows from the bottom.
  const int x = std::max(0, r.Left()), y = std::max(0, r.Top());
  const int x1 = std::min(w_, r.Right()), y1 = std::min(h_, r.Bottom());
  glScissor(x, h_ - std::max(y, y1), std::max(0, x1 - x), std::max(0, y1 - y));
}

Rml::TextureHandle GlesRenderer::LoadTexture(Rml::Vector2i& dim, const Rml::String& source) {
  if (!prog_) return 0;
  Pixels px;
  bool opaque = false;
  if (!load_texture_pixels(provider, source, px, opaque)) return 0;
  if (opaque) {
    const size_t n = size_t(px.w) * size_t(px.h);
    for (size_t k = 0; k < n; k++) px.px[k] |= 0xFF000000u;
  }
  Texture* tx = new (std::nothrow) Texture;
  if (!tx) return 0;
  tx->id = upload(px.px, px.w, px.h);
  if (!tx->id) {
    delete tx;
    return 0;
  }
  dim = {px.w, px.h};
  return reinterpret_cast<Rml::TextureHandle>(tx);
}

Rml::TextureHandle GlesRenderer::GenerateTexture(Rml::Span<const Rml::byte> src, Rml::Vector2i dim) {
  if (!prog_ || dim.x <= 0 || dim.y <= 0 || src.size() < size_t(dim.x) * size_t(dim.y) * 4) return 0;
  Texture* tx = new (std::nothrow) Texture;
  if (!tx) return 0;
  tx->id = upload(reinterpret_cast<const uint32_t*>(src.data()), dim.x, dim.y);   // already premultiplied
  if (!tx->id) {
    delete tx;
    return 0;
  }
  return reinterpret_cast<Rml::TextureHandle>(tx);
}

void GlesRenderer::ReleaseTexture(Rml::TextureHandle th) {
  Texture* tx = reinterpret_cast<Texture*>(th);
  if (!tx) return;
  if (prog_ && tx->id) glDeleteTextures(1, &tx->id);
  delete tx;
}
#endif
