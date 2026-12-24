// Image files and pixels as Blender's image datablocks describe them.
#pragma once
#include <string>
#include <vector>

#include "scene/Scene.h"

namespace brw {

struct Pixels {
  int width = 0, height = 0;
  bool isFloat = false;
  std::vector<uint8_t> bytes;   // RGBA, bottom row first.
  std::vector<float> floats;
  std::string colorspace;
  int alphaMode = 0;            // DNA: 0 straight, 1 premultiplied, 2 channel packed, 3 ignore.
  bool isData = false, isSrgb = true;
  explicit operator bool() const { return width > 0; }
};

// Reads the image as stored, applying the "ignore alpha" mode only.
// `tile` is the number of a UDIM tile.
Pixels loadImagePixels(const Ref &image, const Ref &iuser, int frame, std::string &error, int tile = 1001, const MovieFrame *movie = nullptr);

// From any color space of the configuration to scene linear floats. Returns an error message, or nothing when it worked.
std::string convertToSceneLinear(Pixels &p, const std::string &configPath);

// Scene linear, premultiplied RGBA floats, the way the compositor sees images.
std::vector<vec4> toSceneLinear(const Pixels &p);

bool writeImage(const std::string &path, int w, int h, const std::vector<vec4> &rgba, bool bytes, std::string &error, bool fullPrecision = false);

// Applies the scene's display and view transform to scene linear pixels.
void applyView(const Settings &s, int w, int h, std::vector<vec4> &pixels, const std::string &configPath);

// View transforms of a display and the looks that can be used with one of them.
std::vector<std::string> viewNames(const std::string &configPath, const std::string &display);
std::vector<std::string> lookNames(const std::string &configPath, const std::string &view);

// Runs the scene's compositor on the rendered image (top row last).
std::vector<vec4> composite(Scene &scene, int w, int h, std::vector<vec4> render);

}  // namespace brw
