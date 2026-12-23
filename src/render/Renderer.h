// Turns a scene into GPU data and path traces it.
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "scene/Scene.h"

namespace brw {

class FrameHistory;

// State of a running render. The pointers are valid during the call only.
struct RenderProgress {
  const char *stage = "";      // What is being prepared, or null while path tracing.
  uint32_t sample = 0, samples = 0;
  double seconds = 0;          // Path tracing so far.
  double activeFraction = 1;   // Pixels still being sampled.
  int width = 0, height = 0;
  const vec4 *sums = nullptr;  // Preview calls only: sum of the samples of each pixel, their number in w; bottom row first.
  float exposure = 1;
};

struct RenderOptions {
  std::string shaderDir;
  std::string colorConfig;  // OpenColorIO configuration, for images in other color spaces than sRGB.
  bool validation = false;
  std::vector<int> gpuIndices;  // Optional subset, in Vulkan adapter order.
  bool multiGpu = false;     // Split each view layer over all compatible GPUs.
  bool cpu = false;         // Render on the processor.
  int trainingSamples = 28;
  bool verbose = false;
  int reorder = 2;          // Shader execution reordering: 0 off, 1 on, 2 if it is faster for the scene.
  FrameHistory *history = nullptr;  // For temporal denoising: the frames before, to which this one is added.
  bool matchLoss = true;    // Leave out the light that Cycles loses to clamping and Russian roulette.
  uint32_t components = 0;  // Debugging: mask of light transport classes to keep, needs COMPONENTS.
  const std::atomic<bool> *cancel = nullptr;
  std::function<void(const RenderProgress &)> progress;  // Called often on the rendering thread, must be quick.
  std::function<void(const RenderProgress &)> preview;   // Called with pixels on a thread of its own, one call at a time.
  double previewInterval = 0.5;                          // Seconds between previews. Early ones come sooner.
  double maxBatchSeconds = 0.7;                          // Longest GPU submission, which keeps the desktop responsive when short.
  std::string define;  // Extra shader source placed after the generated constants, for experiments.
};

struct RenderResult {
  int width = 0, height = 0;
  std::vector<vec4> pixels;  // Scene linear, bottom row first.
  double renderSeconds = 0;  // Path tracing only.
  double setupSeconds = 0;
  std::vector<vec4> albedo, normal;  // Only with denoising.
  std::vector<vec4> noise;           // Only with temporal denoising: see FrameHistory::stabilize().
  std::vector<vec4> motion;          // The same: movement in pixels since the frame before, then how many frames were used.
  double denoiseSeconds = 0;
  std::vector<Pass> passes;   // Those asked for in Scene::passes, without the combined one.
  double averageSamples = 0;  // Per pixel, fewer than asked for with adaptive sampling.
};

RenderResult renderScene(Scene &scene, const RenderOptions &options);

}  // namespace brw
