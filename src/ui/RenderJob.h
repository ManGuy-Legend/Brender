// Renders frames on a thread of its own and hands pictures and progress to the interface.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "render/Frame.h"

namespace brw {

// An image as it is shown: premultiplied 0xAARRGGBB, top row first.
struct Picture {
  int width = 0, height = 0;
  std::vector<uint32_t> pixels;
  uint64_t key = 0;
  ~Picture();
};

struct RenderRequest {
  std::string file;
  int first = 1, last = 1, step = 1;
  bool save = false;            // Write every frame to `output`.
  std::string output, format;   // Path as in Blender: #### is the frame number, which is appended when there is none.
  Settings original, settings;  // From the file, and as edited. Only edited values replace those of the rendered frame.
  bool compositor = true;
  bool matchLoss = true;
  bool multiGpu = false;
  bool preview = false;
  bool extraPasses = false;
  bool cpu = false;             // Render on the processor.
  bool resume = false;          // Leave out frames that are saved already.
  int64_t started = 0;          // Seconds since 1970. Older files do not count as saved.
};

struct RenderState {
  bool running = false, cancelling = false, cancelled = false;
  std::string stage;  // What is being prepared, empty while path tracing.
  int frame = 0, frameIndex = 0, frameCount = 1;
  int savedFrames = 0;
  std::vector<std::string> passNames;
  int selectedPass = 0;  // 0 is the final composited frame.
  int skipped = 0;            // Frames that were saved before.
  uint32_t sample = 0, samples = 0;
  double seconds = 0, setupSeconds = 0;
  double denoiseSeconds = 0;
  double averageSamples = 0;  // Known at the end.
  int width = 0, height = 0;
  std::string error, saved;
  std::vector<std::string> warnings;
  std::shared_ptr<const Picture> picture;
};

class RenderJob {
 public:
  // `changed` is called on the rendering threads after the state changed.
  RenderJob(std::string shaderDir, std::string colorConfig, std::function<void()> changed);
  ~RenderJob();
  void start(const RenderRequest &request);
  void cancel();
  bool wait(double seconds);  // False when the job is still running after that time.
  RenderState state();
  void setView(const Settings &s);  // New color management, also for the picture on screen.
  bool hasResult();
  void clearResult();
  void selectPass(int index);
  bool save(const std::string &path, std::string &error);

 private:
  void run(RenderRequest request);
  void show(std::vector<vec4> linear, int w, int h);
  template<typename F> void update(F f)
  {
    {
      const std::lock_guard lock(mutex_);
      f(state_);
    }
    changed_();
  }

  std::string shaderDir_, colorConfig_;
  std::function<void()> changed_;
  std::mutex mutex_;
  RenderState state_;
  Settings view_;                                    // Only its color management is used.
  std::shared_ptr<const std::vector<vec4>> result_;  // Last finished frame, scene linear, after the compositor.
  int resultWidth_ = 0, resultHeight_ = 0;
  struct LayerPass {
    std::string layer;
    int width, height;
    Pass data;
  };
  std::vector<LayerPass> passes_;  // Last frame only. Read by the UI when idle.
  std::atomic<bool> cancel_ = false;
  FrameRenderer frames_;  // Used by the rendering thread only.
  std::thread thread_;
};

bool writePicture(const std::string &path, const Settings &view, int w, int h, std::vector<vec4> linear, const std::string &colorConfig, std::string &error);

}  // namespace brw
