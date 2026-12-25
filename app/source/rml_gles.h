// Both renderers must draw the same picture, so only use what the CPU one supports.
// Faults can't be caught here, check every EGL/GL step.
#pragma once
#ifdef __SWITCH__
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <RmlUi/Core/RenderInterface.h>
#include "render.h"

class GlesRenderer : public UiRenderer, public Rml::RenderInterface {
 public:
  // On failure everything is released, so the framebuffer can take the window.
  bool init(int w, int h, void (*log)(const char* line));
  // Call after Rml::Shutdown, RmlUi releases its textures through this.
  void shutdown();
  // The window stopped presenting, main.cpp switches to the CPU.
  bool broken() const { return swap_fail_run_ >= kBrokenAfter; }
  void take_stats(char* out, size_t size);

  Rml::RenderInterface& rml() override { return *this; }
  const char* name() const override { return "GPU (OpenGL ES 3, EGL/Zink)"; }
  bool begin_frame(bool keep) override;
  void end_frame(const Transition& tr) override;

  Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) override;
  void ReleaseGeometry(Rml::CompiledGeometryHandle h) override;
  void RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f t, Rml::TextureHandle th) override;
  void EnableScissorRegion(bool enable) override;
  void SetScissorRegion(Rml::Rectanglei r) override;
  Rml::TextureHandle LoadTexture(Rml::Vector2i& dim, const Rml::String& source) override;
  Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> src, Rml::Vector2i dim) override;
  void ReleaseTexture(Rml::TextureHandle th) override;

 private:
  void logf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  bool gl_ok(const char* what);
  GLuint upload(const uint32_t* px, int w, int h);
  bool make_scenes();
  void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float alpha);

  void (*log_)(const char*) = nullptr;
  int w_ = 0, h_ = 0;
  EGLDisplay dpy_ = EGL_NO_DISPLAY;
  EGLSurface surf_ = EGL_NO_SURFACE;
  EGLContext ctx_ = EGL_NO_CONTEXT;
  bool egl_init_ = false;
  GLuint prog_ = 0;
  GLint u_scale_ = -1, u_translate_ = -1, u_tex_ = -1;
  GLuint white_ = 0;
  GLuint quad_vao_ = 0, quad_vbo_ = 0;
  GLuint scene_tex_[2] = {0, 0}, scene_fbo_[2] = {0, 0};
  bool scenes_ = false;
  int cur_ = 0;
  bool have_old_ = false, drawn_ = false, in_frame_ = false;
  bool scissor_ = false;
  Rml::Rectanglei scissor_rect_;
  static constexpr int kBrokenAfter = 10;
  int swap_failures_ = 0, swap_fail_run_ = 0;
  uint64_t t_begin_ = 0;
  struct Phase { uint64_t sum = 0, max = 0; void add(uint64_t t) { sum += t; max = t > max ? t : max; } };
  Phase st_draw_, st_compose_, st_swap_;
  uint32_t st_frames_ = 0;
};
#endif
