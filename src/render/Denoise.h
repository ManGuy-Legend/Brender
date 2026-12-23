// Intel Open Image Denoise and the denoiser of OptiX.
#pragma once
#include <string>

#include "Renderer.h"

namespace brw {

// Replaces the pixels of the result by denoised ones. Returns an error message, or nothing when it worked.
std::string denoise(const Settings &settings, RenderResult &r);
std::string denoiseOptix(const Settings &settings, RenderResult &r);  // Needs an NVIDIA graphics card.

}  // namespace brw
