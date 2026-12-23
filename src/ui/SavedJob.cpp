#include "SavedJob.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <map>

namespace brw {

namespace fs = std::filesystem;

static bool samePath(const fs::path &a, const fs::path &b)
{
#ifdef _WIN32
  return _wcsicmp(a.c_str(), b.c_str()) == 0;
#else
  return a == b;
#endif
}

static bool isBlend(const fs::path &p)
{
  auto ext = p.extension().string();
  for (char &c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return ext == ".blend";
}

// Calls f(name, value) for everything that is stored.
template<typename F> static void fields(Settings &s, const std::string &prefix, const F &f)
{
#define FIELD(x) f(prefix + #x, s.x)
  FIELD(cameraOverride);
  FIELD(width);
  FIELD(height);
  FIELD(percentage);
  FIELD(samples);
  FIELD(adaptive);
  FIELD(adaptiveThreshold);
  FIELD(adaptiveMinSamples);
  FIELD(maxBounces);
  FIELD(diffuseBounces);
  FIELD(glossyBounces);
  FIELD(transmissionBounces);
  FIELD(volumeBounces);
  FIELD(transparentBounces);
  FIELD(clampDirect);
  FIELD(clampIndirect);
  FIELD(blurGlossy);
  FIELD(causticsReflective);
  FIELD(causticsRefractive);
  FIELD(filmExposure);
  FIELD(filterWidth);
  FIELD(seed);
  FIELD(denoise);
  FIELD(denoiser);
  FIELD(denoisePasses);
  FIELD(denoisePrefilter);
  FIELD(denoiseQuality);
  FIELD(denoiseGpu);
  FIELD(denoiseTemporal);
  FIELD(cheapVolumes);
  FIELD(viewTransform);
  FIELD(look);
  FIELD(display);
  FIELD(viewExposure);
  FIELD(viewGamma);
#undef FIELD
}

template<typename F> static void fields(RenderRequest &r, const F &f)
{
  f("file", r.file);
  f("first", r.first);
  f("last", r.last);
  f("step", r.step);
  f("output", r.output);
  f("format", r.format);
  f("compositor", r.compositor);
  f("matchLoss", r.matchLoss);
  f("cpu", r.cpu);
  f("multiGpu", r.multiGpu);
  f("started", r.started);
  fields(r.original, "original.", f);
  fields(r.settings, "settings.", f);
}

static void write(std::ostream &out, const std::string &v) { out << v; }
static void write(std::ostream &out, bool v) { out << (v ? 1 : 0); }
static void write(std::ostream &out, int v) { out << v; }
static void write(std::ostream &out, int64_t v) { out << v; }
static void write(std::ostream &out, float v)
{
  char b[32];
  snprintf(b, sizeof(b), "%.9g", double(v));
  out << b;
}
static void read(const std::string &t, std::string &v) { v = t; }
static void read(const std::string &t, bool &v) { v = atoi(t.c_str()) != 0; }
static void read(const std::string &t, int &v) { v = atoi(t.c_str()); }
static void read(const std::string &t, int64_t &v) { v = atoll(t.c_str()); }
static void read(const std::string &t, float &v) { v = float(atof(t.c_str())); }

static fs::path recordPath(const std::string &folder, const std::string &file)
{
  uint64_t h = 14695981039346656037ull;
  for (const char c : file) {
    h = (h ^ uint8_t(tolower(uint8_t(c)))) * 1099511628211ull;
  }
  char name[32];
  snprintf(name, sizeof(name), "%016llx.txt", static_cast<unsigned long long>(h));
  return fs::path(folder) / name;
}

static void writeRequest(std::ostream &out, const RenderRequest &request)
{
  RenderRequest r = request;
  fields(r, [&](const std::string &name, const auto &value) {
    out << name << "=";
    write(out, value);
    out << "\n";
  });
}

static std::optional<RenderRequest> readRequest(std::istream &in)
{
  std::map<std::string, std::string> values;
  for (std::string line; std::getline(in, line);) {
    if (line.empty()) break;
    if (const size_t at = line.find('='); at != std::string::npos) {
      values[line.substr(0, at)] = line.substr(at + 1);
    }
  }
  if (values.count("file") == 0 || values.count("started") == 0) {
    return std::nullopt;
  }
  RenderRequest r;
  fields(r, [&](const std::string &name, auto &value) {
    if (const auto it = values.find(name); it != values.end()) {
      read(it->second, value);
    }
  });
  r.save = true;
  r.step = std::max(r.step, 1);
  return r;
}

void saveJob(const std::string &folder, const RenderRequest &request)
{
  std::error_code ec;
  fs::create_directories(folder, ec);
  std::ofstream out(recordPath(folder, request.file));
  writeRequest(out, request);
}

std::optional<RenderRequest> loadJob(const std::string &folder, const std::string &file)
{
  std::ifstream in(recordPath(folder, file));
  return readRequest(in);
}

void queueBlendFile(RenderQueue &queue, const std::string &path)
{
  const fs::path file = fs::absolute(path).lexically_normal();
  if (!isBlend(file)) throw std::runtime_error("Choose a .blend file");
  for (const auto &job : queue) {
    if (samePath(file, job.file)) throw std::runtime_error("Already queued");
  }

  RenderRequest r;
  r.file = file.string();
  const Scene scene = loadScene(r.file, INT_MIN, true);
  r.original = r.settings = scene.settings;
  r.first = scene.frameStart;
  r.last = scene.frameEnd;
  r.step = scene.frameStep;
  if (r.last < r.first) throw std::runtime_error("Invalid frame range");
  r.save = true;
  r.format = scene.outputFormat;
  fs::path output = scene.outputPath.empty() ? file.parent_path() / file.stem() / "####" : fs::path(scene.outputPath);
  if (output.is_relative()) output = file.parent_path() / output;
  output = output.lexically_normal();
  if (!output.has_filename()) output /= "####";

  // Two Blender files often share the default output directory. Keep the
  // first path, and give further jobs with the same pattern their own folder.
  auto clashes = [&](const fs::path &candidate) {
    const fs::path sample = framePath(candidate.string(), r.format, 1048574);
    return std::any_of(queue.begin(), queue.end(), [&](const RenderRequest &other) {
      const fs::path existing = framePath(other.output, other.format, 1048574);
      return samePath(sample, existing);
    });
  };
  fs::path target = output;
  for (int i = 1; clashes(target); ++i) {
    const auto folder = file.stem().string() + (i == 1 ? "" : "-" + std::to_string(i));
    target = output.parent_path() / folder / output.filename();
  }
  r.output = target.string();
  queue.push_back(std::move(r));
}

bool saveQueue(const std::string &path, const RenderQueue &queue)
{
  if (path.empty()) return false;
  std::error_code ec;
  fs::create_directories(fs::path(path).parent_path(), ec);
  if (ec) return false;
  const auto temp = path + ".part";
  std::ofstream out(temp);
  for (const auto &request : queue) {
    writeRequest(out, request);
    out << "\n";
  }
  out.close();
  if (!out) return false;
  fs::rename(temp, path, ec);
  return !ec;
}

RenderQueue loadQueue(const std::string &path)
{
  std::ifstream in(path);
  RenderQueue queue;
  while (auto r = readRequest(in)) {
    if (isBlend(r->file) && !r->output.empty() && r->first >= -1048574 && r->first <= r->last &&
        r->last <= 1048574 && r->step <= 10000) queue.push_back(std::move(*r));
  }
  return queue;
}

void removeJob(const std::string &folder, const std::string &file)
{
  std::error_code ec;
  fs::remove(recordPath(folder, file), ec);
}

FrameCount countFrames(const RenderRequest &r)
{
  FrameCount c;
  for (int frame = r.first; frame <= r.last; frame += r.step) {
    c.total++;
    c.finished += isFinished(framePath(r.output, r.format, frame), r.started);
  }
  return c;
}

}  // namespace brw
