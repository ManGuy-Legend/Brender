// Renders a frame of a file from start to end: evaluation, path tracing of every view layer, compositor.
#pragma once
#include <memory>
#include <mutex>
#include <unordered_map>

#include "History.h"
#include "Renderer.h"
#include "scene/Evaluator.h"

namespace brw {

struct FrameRequest {
  std::string file, camera;
  int frame = INT_MIN;       // INT_MIN: the one stored in the file.
  bool compositor = true;
  bool animation = false;    // More frames follow.
  std::function<void(Settings &)> edit;                         // Changes the settings of every layer.
  std::function<void(Scene &)> loaded;                          // Before a layer is path traced.
  std::function<void(const Scene &, const RenderResult &)> done;  // After it.
};

struct Frame {
  int number = 0, width = 0, height = 0;
  std::vector<vec4> pixels;  // Scene linear, bottom row first.
  Settings settings;         // With the edits.
  double renderSeconds = 0, setupSeconds = 0, denoiseSeconds = 0, averageSamples = 0;  // Sums over the layers, except for the samples.
  std::vector<std::string> warnings;
};

// BKE_image_path_from_imformat: the last run of # is the frame number, or it goes to the end.
std::string framePath(const std::string &output, const std::string &format, int frame);
// Whether an image is complete and not older than `since`, in seconds since 1970.
bool isFinished(const std::string &path, int64_t since);

class FrameRenderer {
 public:
  void resetHistory() { history_.clear(); }
  Frame render(const FrameRequest &request, const RenderOptions &options);

 private:
  std::unique_ptr<Evaluator> evaluator_;
  std::unordered_map<std::string, FrameHistory> history_;  // Of every layer that is rendered, for animations.
};

}  // namespace brw
