#include "Frame.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <filesystem>

#include "Images.h"

namespace brw {

std::string framePath(const std::string &output, const std::string &format, int frame)
{
  std::string p = output;
  const std::string ext = "." + format;
  if (p.size() > ext.size() && p.compare(p.size() - ext.size(), ext.size(), ext) == 0) {
    p.resize(p.size() - ext.size());
  }
  const size_t slash = p.find_last_of("/\\"), end = p.find_last_of('#');
  char number[32];
  if (end != std::string::npos && (slash == std::string::npos || end > slash)) {
    size_t begin = end;
    while (begin > 0 && p[begin - 1] == '#') {
      begin--;
    }
    snprintf(number, sizeof(number), "%0*d", int(end - begin + 1), frame);
    p.replace(begin, end - begin + 1, number);
  }
  else {
    snprintf(number, sizeof(number), "%04d", frame);
    p += number;
  }
  return p + ext;
}

bool isFinished(const std::string &path, int64_t since)
{
  std::error_code ec;
  const auto written = std::filesystem::last_write_time(path, ec);
  if (ec) {
    return false;
  }
  const auto size = std::filesystem::file_size(path, ec);
#ifdef _WIN32
  const auto timestamp = std::chrono::clock_cast<std::chrono::system_clock>(written);
#else
  const auto timestamp = std::chrono::file_clock::to_sys(written);
#endif
  // Some file systems only keep every other second.
  return !ec && size > 0 && std::chrono::duration_cast<std::chrono::seconds>(timestamp.time_since_epoch()).count() + 2 >= since;
}

Frame FrameRenderer::render(const FrameRequest &rq, const RenderOptions &options)
{
  Frame f;
  int layers = 0;
  const auto warn = [&](const std::vector<std::string> &list) {
    for (const std::string &w : list) {
      if (std::find(f.warnings.begin(), f.warnings.end(), w) == f.warnings.end()) f.warnings.push_back(w);
    }
  };
  const auto trace = [&](Scene &s) {
    if (rq.loaded) rq.loaded(s);
    RenderOptions o = options;
    if (rq.animation && s.settings.denoise && s.settings.denoiseTemporal) {
      o.history = &history_[s.layer + "\n" + std::to_string(layers++)];
    }
    RenderResult r = renderScene(s, o);
    f.width = r.width;
    f.height = r.height;
    f.renderSeconds += r.renderSeconds;
    f.setupSeconds += r.setupSeconds;
    f.denoiseSeconds += r.denoiseSeconds;
    f.averageSamples = r.averageSamples;
    warn(s.warnings);
    if (rq.done) rq.done(s, r);
    return r;
  };

  // Without the evaluation, only what this program understands by itself is rendered.
  if (!Evaluator::available() || getenv("BRENDER_NO_EVALUATION")) {
    Scene s = loadScene(rq.file, rq.frame, false, rq.camera);
    if (rq.edit) rq.edit(s.settings);
    f.settings = s.settings;
    f.number = s.frame;
    RenderResult r = trace(s);
    f.pixels = rq.compositor ? composite(s, r.width, r.height, std::move(r.pixels)) : std::move(r.pixels);
    warn(s.warnings);
    return f;
  }

  if (!evaluator_) {
    evaluator_ = std::make_unique<Evaluator>();
  }
  Evaluator &ev = *evaluator_;
  ev.cancel = options.cancel;
  if (options.progress) {
    RenderProgress p;
    p.stage = "Evaluating the scene";
    options.progress(p);
  }
  ev.open(rq.file);
  warn(ev.warnings());
  f.number = rq.frame == INT_MIN ? ev.currentFrame() : rq.frame;
  f.settings = loadScene(ev.copyPath(), f.number, true, {}, ev.sceneName()).settings;
  if (rq.edit) rq.edit(f.settings);
  f.settings.cameraOverride = rq.camera;
  Evaluator::Image image = ev.render(f.number, f.settings, rq.compositor, rq.animation, [&](Scene &s) {
    const int w = s.settings.width, h = s.settings.height;
    if (rq.edit) rq.edit(s.settings);
    s.settings.width = w;
    s.settings.height = h;
    s.settings.percentage = 100;
    RenderResult r = trace(s);
    std::vector<Pass> passes = std::move(r.passes);
    Pass combined;
    combined.name = "Combined";
    combined.values.resize(r.pixels.size() * 4);
    memcpy(combined.values.data(), r.pixels.data(), r.pixels.size() * sizeof(vec4));
    passes.push_back(std::move(combined));
    if (options.progress) {
      RenderProgress p;
      p.stage = "Compositing";
      p.sample = p.samples = uint32_t(s.settings.samples);
      p.width = r.width;
      p.height = r.height;
      options.progress(p);
    }
    return passes;
  });
  f.width = image.width;
  f.height = image.height;
  f.pixels = std::move(image.pixels);
  warn(image.warnings);
  return f;
}

}  // namespace brw
