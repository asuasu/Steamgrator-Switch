#pragma once
#include <RmlUi/Core/RenderInterface.h>
#include <cstdint>
#include <string>
#include "image.h"

class TextureProvider {
 public:
  virtual ~TextureProvider() = default;
  // An empty out means the picture isn't available.
  virtual bool provide(const std::string& source, Pixels& out, bool& opaque) = 0;
};

inline bool load_texture_pixels(TextureProvider* provider, const std::string& source, Pixels& out, bool& opaque) {
  opaque = false;
  if (!(provider && provider->provide(source, out, opaque))) image_load_file(source, out);
  return out.ok();
}

struct Transition {
  float mix = 1.0f;
  int shift = 0;
  int band_y0 = 0, band_y1 = 0;
  bool active() const { return mix < 1.0f; }
};

class UiRenderer {
 public:
  virtual ~UiRenderer() = default;
  TextureProvider* provider = nullptr;

  virtual Rml::RenderInterface& rml() = 0;
  virtual const char* name() const = 0;
  // keep saves the previous scene for a transition. False skips the frame.
  virtual bool begin_frame(bool keep) = 0;
  virtual void end_frame(const Transition& tr) = 0;
};
