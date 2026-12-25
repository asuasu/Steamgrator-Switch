#pragma once
#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/SystemInterface.h>
#include <cstdint>
#include <string>
#include "image.h"
#include "render.h"

class CpuRenderer : public UiRenderer, public Rml::RenderInterface {
 public:
  // Without memory for the scenes it draws straight to the target, with no transitions.
  void init(int w, int h);
  // Call before each begin_frame.
  void set_target(uint32_t* fb, int stride_words) {
    target_ = fb;
    target_stride_ = stride_words;
  }

  Rml::RenderInterface& rml() override { return *this; }
  const char* name() const override { return "CPU"; }
  bool begin_frame(bool keep) override;
  void end_frame(const Transition& tr) override;

  Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) override;
  void ReleaseGeometry(Rml::CompiledGeometryHandle h) override;
  void RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f t, Rml::TextureHandle th) override;
  void EnableScissorRegion(bool enable) override { scissor_ = enable; }
  void SetScissorRegion(Rml::Rectanglei r) override { scissor_rect_ = r; }
  Rml::TextureHandle LoadTexture(Rml::Vector2i& dim, const Rml::String& source) override;
  Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> src, Rml::Vector2i dim) override;
  void ReleaseTexture(Rml::TextureHandle th) override;

 private:
  struct Texture;
  void triangle(const Rml::Vertex& va, const Rml::Vertex& vb, const Rml::Vertex& vc, Rml::Vector2f t, const Texture* tex,
                int cx0, int cy0, int cx1, int cy1);
  uint32_t* fb_ = nullptr;
  int fb_w_ = 0, fb_h_ = 0, stride_ = 0;
  bool scissor_ = false;
  Rml::Rectanglei scissor_rect_;

  int w_ = 0, h_ = 0;
  Pixels scene_[2];
  int cur_ = 0;
  bool have_old_ = false;
  bool drawn_ = false;
  uint32_t* target_ = nullptr;
  int target_stride_ = 0;
};

// Log lines are capped, a warning per frame once made every frame take 1.5 s on the SD.
class CpuSystemInterface : public Rml::SystemInterface {
 public:
  void (*log)(const char* line) = nullptr;
  double GetElapsedTime() override;
  bool LogMessage(Rml::Log::Type type, const Rml::String& message) override;

 private:
  int logged_ = 0;
};
