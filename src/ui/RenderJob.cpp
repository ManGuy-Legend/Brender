#include "RenderJob.h"

#include <algorithm>
#include <chrono>
#include <bit>
#include <cmath>
#include "../../eval/Stream.h"
#include <cstdio>
#include <execution>
#include <filesystem>
#include <numeric>

#include "BUI_kit.h"
#include "render/Images.h"

namespace brw {

Picture::~Picture()
{
  BUI_image_forget(key);
}

static void copyView(Settings &to, const Settings &from)
{
  to.viewTransform = from.viewTransform;
  to.look = from.look;
  to.viewExposure = from.viewExposure;
  to.viewGamma = from.viewGamma;
}

static bool sameView(const Settings &a, const Settings &b)
{
  return a.viewTransform == b.viewTransform && a.look == b.look && a.viewExposure == b.viewExposure && a.viewGamma == b.viewGamma;
}

// Values may be animated, so the frame keeps its own ones unless they were edited.
static void applyEdits(Settings &to, const Settings &from, const Settings &edited)
{
#define EDIT(x) \
  if (from.x != edited.x) to.x = edited.x
  EDIT(width);
  EDIT(height);
  EDIT(percentage);
  EDIT(maxBounces);
  EDIT(diffuseBounces);
  EDIT(glossyBounces);
  EDIT(transmissionBounces);
  EDIT(volumeBounces);
  EDIT(transparentBounces);
  EDIT(clampDirect);
  EDIT(clampIndirect);
  EDIT(blurGlossy);
  EDIT(causticsReflective);
  EDIT(causticsRefractive);
  EDIT(filmExposure);
  EDIT(filterWidth);
  EDIT(seed);
#undef EDIT
  to.samples = edited.samples;
  to.adaptive = edited.adaptive;
  to.adaptiveThreshold = edited.adaptiveThreshold;
  to.adaptiveMinSamples = edited.adaptiveMinSamples;
  to.denoise = edited.denoise;
  to.denoiser = edited.denoiser;
  to.denoisePasses = edited.denoisePasses;
  to.denoisePrefilter = edited.denoisePrefilter;
  to.denoiseQuality = edited.denoiseQuality;
  to.denoiseGpu = edited.denoiseGpu;
  to.denoiseTemporal = edited.denoiseTemporal;
  to.cheapVolumes = edited.cheapVolumes;
}

static std::shared_ptr<const Picture> makePicture(const std::vector<vec4> &display, int w, int h)
{
  static std::atomic<uint64_t> next = 1;
  auto p = std::make_shared<Picture>();
  p->width = w;
  p->height = h;
  p->key = (uint64_t(0xB7) << 56) | next++;
  p->pixels.resize(size_t(w) * size_t(h));
  std::vector<int> rows(static_cast<size_t>(h));
  std::iota(rows.begin(), rows.end(), 0);
  std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int y) {
    const vec4 *src = &display[size_t(h - 1 - y) * size_t(w)];
    uint32_t *dst = &p->pixels[size_t(y) * size_t(w)];
    for (int x = 0; x < w; x++) {
      const ivec3 c = ivec3(glm::clamp(vec3(src[x]), 0.0f, 1.0f) * 255.0f + 0.5f);
      dst[x] = 0xFF000000u | uint32_t(c.x) << 16 | uint32_t(c.y) << 8 | uint32_t(c.z);
    }
  });
  return p;
}

static bool isFloatFormat(const std::string &path)
{
  auto ext = std::filesystem::path(path).extension().string();
  for (char &c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return ext == ".exr" || ext == ".hdr";
}

static bool writePicture(const std::string &path, const Settings &view, int w, int h, std::vector<vec4> linear, const std::string &colorConfig, std::string &error,
                         bool dataPass = false)
{
  std::error_code ec;
  if (const auto dir = std::filesystem::path(path).parent_path(); !dir.empty()) {
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      error = "cannot create folder " + dir.string() + ": " + ec.message();
      return false;
    }
  }
  const bool bytes = !isFloatFormat(path);
  if (bytes && !dataPass) {
    applyView(view, w, h, linear, colorConfig);
  }
  // Under another name until it is complete, so that a file is never half an image.
  std::filesystem::path part(path);
  part.replace_filename(part.stem().string() + ".part" + part.extension().string());
  if (!writeImage(part.string(), w, h, linear, bytes, error, dataPass && !bytes)) {
    std::filesystem::remove(part, ec);
    return false;
  }
  std::filesystem::rename(part, path, ec);
  if (ec) {
    error = "cannot write " + path + ": " + ec.message();
    std::filesystem::remove(part, ec);
    return false;
  }
  return true;
}

RenderJob::RenderJob(std::string shaderDir, std::string colorConfig, std::function<void()> changed)
    : shaderDir_(std::move(shaderDir)), colorConfig_(std::move(colorConfig)), changed_(std::move(changed))
{
}

RenderJob::~RenderJob()
{
  cancel_ = true;
  if (thread_.joinable()) {
    thread_.join();
  }
}

void RenderJob::start(const RenderRequest &request)
{
  if (state().running) {
    return;
  }
  if (thread_.joinable()) {
    thread_.join();
  }
  cancel_ = false;
  {
    const std::lock_guard lock(mutex_);
    const auto picture = state_.picture;
    result_.reset();
    passes_.clear();
    state_ = {};
    state_.picture = picture;
    state_.running = true;
    state_.stage = "Reading file";
    state_.frame = request.first;
    state_.samples = uint32_t(request.settings.samples);
    copyView(view_, request.settings);
    view_.display = request.settings.display;
  }
  thread_ = std::thread([this, request] { run(request); });
}

void RenderJob::cancel()
{
  cancel_ = true;
  update([](RenderState &s) { s.cancelling = s.running; });
}

bool RenderJob::wait(double seconds)
{
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (state().running) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return true;
}

RenderState RenderJob::state()
{
  const std::lock_guard lock(mutex_);
  return state_;
}

bool RenderJob::hasResult()
{
  const std::lock_guard lock(mutex_);
  return result_ != nullptr;
}

void RenderJob::clearResult()
{
  const std::lock_guard lock(mutex_);
  if (state_.running) return;
  state_ = {};
  result_.reset();
  passes_.clear();
}

// Byte exports and the viewer share the same visualization. Float files retain
// the original channels, including negative normals and unscaled distances.
static std::vector<vec4> passPixels(const Pass &p, int w, int h, bool raw, bool &data)
{
  std::vector<vec4> image(size_t(w) * h);
  const bool depth = p.name == "Depth" || p.name == "Denoising Depth";
  const bool normal = p.name == "Normal" || p.name == "Denoising Normal";
  const bool id = p.name == "Object Index" || p.name == "Material Index";
  const bool crypto = p.channels == 4 && (p.name.starts_with("CryptoObject") || p.name.starts_with("CryptoMaterial") || p.name.starts_with("CryptoAsset"));
  const bool coordinates = p.name == "Vector" || p.name == "Position";
  const bool scalar = p.channels == 1;
  data = depth || normal || id || crypto || coordinates || scalar || p.name == "UV";
  float low = 1e30f, high = 0;
  if (!raw && (scalar || coordinates)) {
    for (float v : p.values) {
      if (!std::isfinite(v) || (depth && (v <= 0 || v >= 1e9f))) continue;
      low = std::min(low, v);
      high = std::max(high, std::abs(v));
    }
  }
  for (size_t i = 0; i < image.size(); ++i) {
    const float *v = &p.values[i * p.channels];
    vec3 c(v[0], p.channels > 1 ? v[1] : v[0], p.channels > 2 ? v[2] : v[0]);
    if (raw) {
      image[i] = vec4(c, p.channels == 4 ? v[3] : 1.0f);
      continue;
    }
    if (depth) c = vec3(v[0] > 0 && v[0] < 1e9f ? 1 - (v[0] - low) / std::max(high - low, 1e-6f) : 0);
    else if (id || crypto) {
      uint32_t hash = std::bit_cast<uint32_t>(v[0]);
      hash ^= hash >> 16;
      hash *= 0x9e3779b9u;
      c = vec3(hash & 255, (hash >> 8) & 255, (hash >> 16) & 255) / 255.0f;
      if (crypto) c *= v[1];
    }
    else if (scalar) c /= std::max(high, 1.0f);
    else if (normal || coordinates) c = c * (0.5f / (normal ? 1.0f : std::max(high, 1e-6f))) + 0.5f;
    image[i] = vec4(c, 1);
  }
  return image;
}

void RenderJob::selectPass(int index)
{
  {
    const std::lock_guard lock(mutex_);
    if (state_.running || !result_ || index < 0 || size_t(index) > passes_.size()) return;
    state_.selectedPass = index;
  }
  if (!index) {
    show(*result_, resultWidth_, resultHeight_);
    return;
  }
  const auto &entry = passes_[index - 1];
  const auto &p = entry.data;
  const int w = entry.width, h = entry.height;
  bool data;
  auto image = passPixels(p, w, h, false, data);
  if (!data) show(std::move(image), w, h);
  else {
    auto picture = makePicture(image, w, h);
    update([&](RenderState &s) { s.picture = picture; });
  }
}

void RenderJob::show(std::vector<vec4> linear, int w, int h)
{
  Settings view;
  {
    const std::lock_guard lock(mutex_);
    view = view_;
  }
  applyView(view, w, h, linear, colorConfig_);
  const auto picture = makePicture(linear, w, h);
  update([&](RenderState &s) { s.picture = picture; });
}

void RenderJob::setView(const Settings &s)
{
  int selected = -1;
  {
    const std::lock_guard lock(mutex_);
    if (sameView(view_, s)) {
      return;
    }
    copyView(view_, s);
    if (!state_.running && result_) selected = state_.selectedPass;
  }
  if (selected >= 0) selectPass(selected);
}

bool RenderJob::save(const std::string &path, std::string &error)
{
  std::shared_ptr<const std::vector<vec4>> result;
  Settings view;
  int w, h;
  bool data = false;
  std::vector<vec4> pixels;
  {
    const std::lock_guard lock(mutex_);
    result = result_;
    view = view_;
    w = resultWidth_;
    h = resultHeight_;
    if (result && state_.selectedPass > 0) {
      const auto &entry = passes_.at(state_.selectedPass - 1);
      w = entry.width;
      h = entry.height;
      pixels = passPixels(entry.data, w, h, isFloatFormat(path), data);
    }
  }
  if (!result) {
    error = "there is no finished render to save";
    return false;
  }
  if (pixels.empty()) pixels = *result;
  return writePicture(path, view, w, h, std::move(pixels), colorConfig_, error, data);
}

void RenderJob::run(RenderRequest rq)
{
  const int count = rq.last < rq.first ? 0 : (rq.last - rq.first) / rq.step + 1;
  std::string error;
  bool cancelled = false;
  try {
    if (!count) {
      throw std::runtime_error("the end frame is before the start frame");
    }
    frames_.resetHistory();
    // The ones to render, so that the last of them knows that nothing follows.
    std::vector<int> open;
    for (int i = 0; i < count; i++) {
      if (!rq.resume || !isFinished(framePath(rq.output, rq.format, rq.first + i * rq.step), rq.started)) {
        open.push_back(i);
      }
    }
    update([&](RenderState &s) { s.skipped = count - int(open.size()); });
    for (const int i : open) {
      const int frame = rq.first + i * rq.step;
      const bool last = i == open.back();
      update([&](RenderState &s) {
        s.frame = frame;
        s.frameIndex = i;
        s.frameCount = count;
        s.sample = 0;
        s.seconds = 0;
        s.averageSamples = s.denoiseSeconds = 0;
        s.stage = "Reading file";
      });
      RenderOptions opt;
      opt.shaderDir = shaderDir_;
      opt.colorConfig = colorConfig_;
      opt.matchLoss = rq.matchLoss;
      opt.cpu = rq.cpu;
      opt.multiGpu = rq.multiGpu;
      opt.cancel = &cancel_;
      opt.maxBatchSeconds = 0.25;
      opt.progress = [&](const RenderProgress &p) {
        update([&](RenderState &s) {
          s.stage = p.stage ? p.stage : "";
          s.sample = p.sample;
          s.samples = p.samples;
          s.seconds = p.stage && p.sample ? s.seconds : p.seconds;  // Denoising comes after the time was taken.
          s.width = p.width;
          s.height = p.height;
        });
      };
      opt.preview = [&](const RenderProgress &p) {
        std::vector<vec4> px(size_t(p.width) * size_t(p.height));
        std::transform(std::execution::par, p.sums, p.sums + px.size(), px.begin(), [&](const vec4 &v) { return vec4(vec3(v) / std::max(v.w, 1.0f) * p.exposure, 1); });
        show(std::move(px), p.width, p.height);
      };
      FrameRequest fr;
      fr.file = rq.file;
      fr.camera = rq.settings.cameraOverride;
      fr.frame = frame;
      fr.compositor = rq.compositor;
      fr.animation = count > 1;
      fr.edit = [&](Settings &s) { applyEdits(s, rq.original, rq.settings); };
      std::vector<LayerPass> passes;
      if (last) {
        fr.loaded = [](Scene &scene) {
          scene.passes |= (1 << 1) | (1 << 8);  // Always include Depth and Normal in the viewer.
          scene.extraPasses |= stream::SAMPLE_COUNT;
          if (scene.settings.denoise) scene.extraPasses |= stream::NOISY;
        };
        fr.done = [&, layerIndex = 0](const Scene &scene, const RenderResult &result) mutable {
          const std::string layer = std::to_string(++layerIndex) + " " + scene.layer + " / ";
          Pass combined;
          combined.name = "Combined";
          combined.values.resize(result.pixels.size() * 4);
          memcpy(combined.values.data(), result.pixels.data(), combined.values.size() * sizeof(float));
          passes.push_back({layer, result.width, result.height, std::move(combined)});
          for (const auto &p : result.passes) {
            if (p.channels >= 1 && p.channels <= 4 && p.values.size() == result.pixels.size() * p.channels)
              passes.push_back({layer, result.width, result.height, p});
          }
        };
      }
      Frame r = frames_.render(fr, opt);

      auto linear = std::make_shared<const std::vector<vec4>>(std::move(r.pixels));
      Settings view;
      {
        const std::lock_guard lock(mutex_);
        passes_ = std::move(passes);
        state_.passNames = {"Final Image"};
        for (const auto &p : passes_) state_.passNames.push_back(p.layer + p.data.name);
        result_ = linear;
        resultWidth_ = r.width;
        resultHeight_ = r.height;
        view = view_;
      }
      show(*linear, r.width, r.height);
      std::string path;
      if (rq.save) {
        path = framePath(rq.output, rq.format, frame);
        if (!writePicture(path, view, r.width, r.height, *linear, colorConfig_, error)) {
          throw std::runtime_error(error);
        }
      }
      update([&](RenderState &s) {
        s.sample = s.samples;
        s.seconds = r.renderSeconds;
        s.setupSeconds = r.setupSeconds;
        s.averageSamples = r.averageSamples;
        s.denoiseSeconds = r.denoiseSeconds;
        s.saved = path;
        if (rq.save) ++s.savedFrames;
        for (const std::string &w : r.warnings) {
          if (std::find(s.warnings.begin(), s.warnings.end(), w) == s.warnings.end()) {
            s.warnings.push_back(w);
          }
        }
      });
      if (cancel_) {
        cancelled = !last;
        break;
      }
    }
  }
  catch (const RenderCancelled &) {
    cancelled = true;
  }
  catch (const std::exception &e) {
    error = e.what();
  }
  update([&](RenderState &s) {
    s.running = s.cancelling = false;
    s.cancelled = cancelled;
    s.stage.clear();
    s.error = error;
  });
}

}  // namespace brw
