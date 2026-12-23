// Constants and textures behind the Sky Texture and Wavelength nodes.
#pragma once
#include <vector>

#include "scene/Scene.h"

namespace brw {

struct SkyInput {
  int model = 3;  // 0 Preetham, 1 Hosek/Wilkie, 2 single and 3 multiple scattering.
  vec3 direction{0, 0, 1};
  float turbidity = 2.2f, groundAlbedo = 0.3f;
  bool sunDisc = true;
  float sunSize = 0.01f, sunIntensity = 1, sunElevation = 0, sunRotation = 0;
  float altitude = 0, air = 1, aerosol = 1, ozone = 1;
};

struct Sky {
  std::vector<vec4> constants;  // Read by skyTex() in textures.slang.
  std::vector<vec4> pixels;     // Of the scattering models.
  int width = 0, height = 0;
};

Sky makeSky(const SkyInput &in);
std::vector<vec4> spectralColors();   // The same with the spectrum of D65 in w, for dispersion.
std::vector<vec4> wavelengthTable();  // CIE color matching functions from 380 nm in steps of 5 nm.

}  // namespace brw
