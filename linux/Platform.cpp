#include "scene/Evaluator.h"
#include "render/Denoise.h"
#include <stdexcept>

namespace brw {
// Use FrameRenderer's built-in scene loader on systems without brender-eval.
struct Evaluator::Process {};
Evaluator::Evaluator() = default;
Evaluator::~Evaluator() = default;
bool Evaluator::available() { return false; }
void Evaluator::open(const std::string &) { throw std::runtime_error("Blender evaluation is unavailable"); }
Evaluator::Image Evaluator::render(int, const Settings &, bool, bool, const RenderLayer &)
{
  throw std::runtime_error("Blender evaluation is unavailable");
}

std::string denoiseOptix(const Settings &, RenderResult &)
{
  return "OptiX is unavailable in this Linux build";
}
}  // namespace brw
