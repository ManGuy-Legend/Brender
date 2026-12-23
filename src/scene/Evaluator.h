// Evaluates scenes with Blender's own code, which runs in a program of its own (eval/brender_eval.cc).
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Scene.h"

namespace brw {

class Evaluator {
 public:
  struct Image {
    int width = 0, height = 0;
    std::vector<vec4> pixels;  // Scene linear, bottom row first, after compositor and sequencer.
    std::vector<std::string> warnings;
  };
  // Path traces an evaluated scene.
  using RenderLayer = std::function<std::vector<Pass>(Scene &)>;

  Evaluator();
  ~Evaluator();
  static bool available();
  // Set to stop waiting for an evaluation, which then throws RenderCancelled.
  const std::atomic<bool> *cancel = nullptr;
  // Does nothing when the file is open already and has not changed.
  void open(const std::string &path);
  // Runs Blender's render pipeline for a frame. `layer` is called for every scene and view layer it needs.
  Image render(int frame, const Settings &size, bool postprocess, bool animation, const RenderLayer &layer);
  const std::vector<std::string> &warnings() const { return warnings_; }
  std::string sceneName() const { return scene_.substr(2); }
  int currentFrame() const { return frame_; }
  std::string copyPath() const { return folder_ + "scene.blend"; }  // What the evaluation wrote for buildScene().

 private:
  struct Process;
  std::unique_ptr<Process> process_;
  std::shared_ptr<BlendFile> file_;
  std::string path_, folder_, scene_;
  int64_t time_ = 0;
  int frame_ = 1;
  std::vector<std::string> warnings_;
};

}  // namespace brw
