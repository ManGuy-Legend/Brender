// brender-cli: path traces one frame of a .blend file.
#ifdef _WIN32
#include <windows.h>
#endif

#include <charconv>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "gpu/Vk.h"
#include "render/Images.h"
#include "render/Frame.h"

using namespace brw;

static int usage()
{
  printf("usage: brender-cli <file.blend> [options]\n"
         "  -f <frame>            frame to render (default: the file's current frame), or first-last[:step] for an animation\n"
         "  -o <image>            output image (default: render.png), for animations with #### where the frame number goes\n"
         "  --resume              leave out frames of the animation that are saved already\n"
         "  --samples <n>         samples per pixel (default: 1024)\n"
         "  --noise-threshold <x> adaptive sampling: stop sampling pixels below this noise level (default: off)\n"
         "  --min-samples <n>     samples before a pixel may stop, 0 is automatic (default: 0)\n"
         "  --file-samples        use the sample count and noise threshold stored in the file\n"
         "  --percentage <n>      resolution percentage\n"
         "  --denoise, --no-denoise  denoise with Open Image Denoise (default: from the file)\n"
         "  --denoise-options \"passes prefilter quality gpu\"  as numbers: 0 none, 1 albedo, 2 albedo and normal;\n"
         "                        0 none, 1 fast, 2 accurate; 0 high, 1 balanced, 2 fast; 0 CPU, 1 GPU (default: \"2 2 0 1\" or from the file)\n"
#ifdef _WIN32
         "  --denoiser oidn|optix  the default comes from the file\n"
#endif
         "  --temporal            denoise animations with the help of the frames before\n"
         "  --cheaper-volumes     approximate volumes in shadows and indirect light\n"
         "  --passes <prefix>     save what the denoiser gets: <prefix>_albedo.exr, _normal.exr and with --temporal _motion.exr\n"
         "  --linear <file.exr>   also save the scene linear render\n"
         "  --look \"px py pz tx ty tz\"  look from one point at another instead of using the scene camera\n"
         "  --no-compositor       skip the compositor\n"
         "  --keep-light          keep the light that Cycles loses to clamping and Russian roulette\n"
#ifdef _WIN32
         "  --device gpu|cpu|all  default GPU, CPU, or all compatible GPUs\n"
#else
         "  --device gpu|all      default GPU or all compatible GPUs\n"
#endif
         "  --list-cameras        list camera objects in the current scene\n"
         "  --camera NAME         render through a scene camera object\n"
         "  --list-gpus           list compatible GPUs\n"
         "  --gpus 0,1            use specific GPUs for one frame together\n"
         "  --ser on|off|auto     shader execution reordering, by default used when it is faster for the scene\n"
         "  --validation          enable Vulkan validation\n"
         "  -v                    verbose\n");
  return 2;
}

int main(int argc, char **argv)
{
  setvbuf(stdout, nullptr, _IONBF, 0);
  std::string file, camera, out = "render.png", linear, look;
  int frame = INT_MIN, last = INT_MIN, step = 1, samples = 0, percentage = 0, minSamples = -1;
  float threshold = -1;
  bool listCameras = false, comp = true, fileSamples = false, resume = false, temporal = false, cheapVolumes = false;
  int denoiser = -1, denoise = -1;
  std::string denoiseOptions, passes;
  RenderOptions opt;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "-f") {
      const int n = sscanf(next().c_str(), "%d-%d:%d", &frame, &last, &step);
      if (n < 1 || step < 1 || (n > 1 && last < frame)) return usage();
    }
    else if (a == "--list-cameras") listCameras = true;
    else if (a == "--camera") {
      camera = next();
      if (camera.empty()) return usage();
    }
    else if (a == "--ser") opt.reorder = [](const std::string &v) { return v == "off" ? 0 : v == "on" ? 1 : 2; }(next());
    else if (a == "--resume") resume = true;
    else if (a == "--temporal") temporal = true;
    else if (a == "--cheaper-volumes") cheapVolumes = true;
    else if (a == "-o") out = next();
    else if (a == "--samples") samples = atoi(next().c_str());
    else if (a == "--noise-threshold") threshold = float(atof(next().c_str()));
    else if (a == "--min-samples") minSamples = atoi(next().c_str());
    else if (a == "--file-samples") fileSamples = true;
    else if (a == "--denoise") denoise = 1;
    else if (a == "--no-denoise") denoise = 0;
    else if (a == "--denoise-options") denoiseOptions = next();
    else if (a == "--passes") passes = next();
    else if (a == "--percentage") percentage = atoi(next().c_str());
    else if (a == "--linear") linear = next();
    else if (a == "--training") opt.trainingSamples = atoi(next().c_str());
    else if (a == "--define") opt.define += "#undef " + std::string(argv[i + 1]).substr(0, std::string(argv[i + 1]).find(' ')) + "\n#define " + std::string(argv[i + 1]) + "\n", i++;
    else if (a == "--components") opt.components = uint32_t(atoi(next().c_str())), opt.define += "#define COMPONENTS 1\n";
    else if (a == "--look") look = next();
    else if (a == "--no-compositor") comp = false;
    else if (a == "--keep-light") opt.matchLoss = false;
    else if (a == "--validation") opt.validation = true;
    else if (a == "--denoiser") denoiser = next() == "optix" ? 1 : 0;
    else if (a == "--list-gpus") {
      try {
        int i = 0;
        for (const auto &name : Gpu::devices()) printf("%d  %s\n", i++, name.c_str());
        return i ? 0 : 1;
      }
      catch (const std::exception &e) {
        fprintf(stderr, "%s\n", e.what());
        return 1;
      }
    }
    else if (a == "--device") {
      const auto d = next();
      if (d != "cpu" && d != "gpu" && d != "all") return usage();
      opt.gpuIndices.clear();
      opt.cpu = d == "cpu";
      opt.multiGpu = d == "all";
    }
    else if (a == "--gpus") {
      const std::string ids = next();
      const char *p = ids.data(), *end = p + ids.size();
      opt.gpuIndices.clear();
      opt.cpu = false;
      opt.multiGpu = true;
      for (;;) {
        int id;
        auto [after, ec] = std::from_chars(p, end, id);
        if (ec != std::errc{} || id < 0) return usage();
        opt.gpuIndices.push_back(id);
        if (after == end) break;
        if (*after != ',') return usage();
        p = after + 1;
      }
    }
    else if (a == "-v") opt.verbose = true;
    else if (a[0] == '-') return usage();
    else file = a;
  }
  if (file.empty()) {
    return usage();
  }
#ifdef _WIN32
  char exe[MAX_PATH];
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
#else
  const auto exe = std::filesystem::read_symlink("/proc/self/exe");
#endif
  const std::filesystem::path dir = std::filesystem::path(exe).parent_path();
  opt.colorConfig = (dir / "colormanagement" / "config.ocio").string();
  opt.shaderDir = std::filesystem::exists(dir / "shaders") ? (dir / "shaders").string() : SHADER_DIR;
  try {
    if (listCameras) {
      const Scene scene = loadScene(file, INT_MIN, true);
      for (const auto &name : scene.cameraNames) puts(name.c_str());
      return 0;
    }
    const auto t0 = std::chrono::steady_clock::now();
    std::string error;
    FrameRequest rq;
    rq.file = file;
    rq.camera = camera;
    rq.frame = frame;
    rq.compositor = comp;
    rq.edit = [&](Settings &s) {
      if (!fileSamples) {
        s.samples = Settings::defaultSamples;
        s.adaptive = false;
        s.adaptiveMinSamples = 0;
      }
      if (denoise >= 0) s.denoise = denoise != 0;
      if (denoiser >= 0) s.denoiser = denoiser;
      s.denoiseTemporal = temporal;
      s.cheapVolumes = cheapVolumes;
      if (int gpu = 1; !denoiseOptions.empty()) {
        sscanf(denoiseOptions.c_str(), "%d %d %d %d", &s.denoisePasses, &s.denoisePrefilter, &s.denoiseQuality, &gpu);
        s.denoiseGpu = gpu != 0;
      }
      if (samples) s.samples = samples;
      if (threshold >= 0) {
        s.adaptive = threshold > 0;
        s.adaptiveThreshold = threshold;
      }
      if (minSamples >= 0) s.adaptiveMinSamples = minSamples;
      if (percentage) s.percentage = percentage;
    };
    rq.loaded = [&](Scene &scene) {
      if (opt.verbose) {
        const auto print = [](const char *n, const mat4 &m) {
          printf("%s", n);
          for (int k = 0; k < 3; k++) printf(" [%.5f %.5f %.5f %.5f]", m[0][k], m[1][k], m[2][k], m[3][k]);
        };
        print("camera", scene.camera.matrix);
        printf(" lens %.4f shift %.4f %.4f sensor %.3f %.3f focus %.4f fstop %.3f\n", scene.camera.lens, scene.camera.shiftX, scene.camera.shiftY, scene.camera.sensorX, scene.camera.sensorY, scene.camera.focusDistance, scene.camera.fstop);
        const Settings &o = scene.settings;
        printf("setting width %g\n", double(o.width));
        printf("setting height %g\n", double(o.height));
        printf("setting percentage %g\n", double(o.percentage));
        printf("setting pixelAspectX %g\n", double(o.pixelAspectX));
        printf("setting pixelAspectY %g\n", double(o.pixelAspectY));
        printf("setting samples %g\n", double(o.samples));
        printf("setting adaptive %g\n", double(o.adaptive));
        printf("setting adaptiveThreshold %g\n", double(o.adaptiveThreshold));
        printf("setting adaptiveMinSamples %g\n", double(o.adaptiveMinSamples));
        printf("setting maxBounces %g\n", double(o.maxBounces));
        printf("setting diffuseBounces %g\n", double(o.diffuseBounces));
        printf("setting glossyBounces %g\n", double(o.glossyBounces));
        printf("setting transmissionBounces %g\n", double(o.transmissionBounces));
        printf("setting volumeBounces %g\n", double(o.volumeBounces));
        printf("setting transparentBounces %g\n", double(o.transparentBounces));
        printf("setting minBounces %g\n", double(o.minBounces));
        printf("setting minTransparentBounces %g\n", double(o.minTransparentBounces));
        printf("setting blurGlossy %g\n", double(o.blurGlossy));
        printf("setting clampDirect %g\n", double(o.clampDirect));
        printf("setting clampIndirect %g\n", double(o.clampIndirect));
        printf("setting causticsReflective %g\n", double(o.causticsReflective));
        printf("setting causticsRefractive %g\n", double(o.causticsRefractive));
        printf("setting filmExposure %g\n", double(o.filmExposure));
        printf("setting filterWidth %g\n", double(o.filterWidth));
        printf("setting filterType %g\n", double(o.filterType));
        printf("setting filmTransparent %g\n", double(o.filmTransparent));
        printf("setting seed %g\n", double(o.seed));
        printf("setting denoise %g\n", double(o.denoise));
        printf("setting denoisePasses %g\n", double(o.denoisePasses));
        printf("setting denoisePrefilter %g\n", double(o.denoisePrefilter));
        printf("setting denoiseQuality %g\n", double(o.denoiseQuality));
        printf("setting denoiseGpu %g\n", double(o.denoiseGpu));
        printf("setting viewExposure %g\n", double(o.viewExposure));
        printf("setting viewGamma %g\n", double(o.viewGamma));
        for (const Light &l : scene.lights) {
          print(("light " + l.name).c_str(), l.matrix);
          printf(" strength %.4f %.4f %.4f radius %.4f vis %u\n", l.strength.x, l.strength.y, l.strength.z, l.radius, l.visibility);
        }
        for (const Object &o : scene.objects) {
          Mesh *m = o.shape == Shape::Mesh ? &scene.meshes[size_t(o.mesh)] : nullptr;
          if (m) {
            double p = 0, n = 0, u = 0, s = 0, g = 0;
            const std::vector<vec4> *uv = m->attribute(m->renderUv);
            for (const uvec3 &t : m->tris) for (int k = 0; k < 3; k++) p += glm::dot(m->positions[t[k]], vec3(1, 2, 3));
            for (const vec3 &v : m->cornerNormals) n += glm::dot(v, vec3(1, 2, 3));
            if (uv) for (const vec4 &v : *uv) u += v.x + 2 * v.y;
            for (size_t i = 0; i < m->tris.size(); i++) s += m->triSmooth[i], g += m->triSlot[i];
            printf("mesh %s uv '%s' %.4f positions %.4f normals %.4f smooth %g slots %g\n", o.name.c_str(), m->renderUv.c_str(), u, p, n, s, g);
          }
          print(("object " + o.name).c_str(), o.matrix);
          printf(" %zu primitives, visibility %u, material %s\n", m ? m->tris.size() : o.shape == Shape::Points ? scene.points[size_t(o.mesh)].positions.size() : scene.curves[size_t(o.mesh)].positions.size(), o.visibility, scene.materials[size_t(o.slots[0])].name.c_str());
        }
        for (const Volume &v : scene.volumes) print(("volume " + v.name).c_str(), v.matrix), printf(" density scale %.4f, %zu grids\n", v.densityScale, v.grids.size());
      }
      if (vec3 p, t; sscanf(look.c_str(), "%f %f %f %f %f %f", &p.x, &p.y, &p.z, &t.x, &t.y, &t.z) == 6) {
        const vec3 z = glm::normalize(p - t), x = glm::normalize(glm::cross(std::abs(z.z) > 0.999f ? vec3(0, 1, 0) : vec3(0, 0, 1), z));
        scene.camera.matrix = mat4(vec4(x, 0), vec4(glm::cross(z, x), 0), vec4(z, 0), vec4(p, 1));
      }
      printf("loaded frame %d%s%s in %.1f s\n", scene.frame, scene.layer.empty() ? "" : ", ", scene.layer.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    };
    const bool animation = last != INT_MIN;
    rq.animation = animation;
    // The name of a file for the frame that is rendered now.
    const auto numbered = [&](const std::string &path) {
      const std::string ext = std::filesystem::path(path).extension().string();
      return animation && !path.empty() && !ext.empty() ? framePath(path, ext.substr(1), rq.frame) : path;
    };
    rq.done = [&](const Scene &, const RenderResult &r) {
      if (!linear.empty() && !writeImage(numbered(linear), r.width, r.height, r.pixels, false, error)) {
        fprintf(stderr, "%s\n", error.c_str());
      }
      if (!passes.empty() && !r.albedo.empty()) {
        writeImage(numbered(passes + "_albedo.exr"), r.width, r.height, r.albedo, false, error);
        writeImage(numbered(passes + "_normal.exr"), r.width, r.height, r.normal, false, error);
      }
      if (!passes.empty() && !r.motion.empty()) {
        writeImage(numbered(passes + "_motion.exr"), r.width, r.height, r.motion, false, error);
      }
    };
    FrameRenderer renderer;
    const bool bytes = out.size() < 4 || out.substr(out.size() - 4) != ".exr";
    do {
      const std::string to = numbered(out);
      if (resume && isFinished(to, 0)) {
        printf("%s is there already\n", to.c_str());
        continue;
      }
      Frame r = renderer.render(rq, opt);
      std::vector<vec4> &px = r.pixels;
      if (bytes) {
        applyView(r.settings, r.width, r.height, px, opt.colorConfig);
      }
      if (!writeImage(to, r.width, r.height, px, bytes, error)) {
        fprintf(stderr, "%s\n", error.c_str());
        return 1;
      }
      for (const std::string &w : r.warnings) {
        printf("warning: %s\n", w.c_str());
      }
      printf("rendered %d samples at %dx%d in %.2f s (%.1f Msamples/s), setup %.1f s\n", r.settings.samples, r.width, r.height, r.renderSeconds,
             double(r.width) * r.height * r.averageSamples / std::max(r.renderSeconds, 1e-6) * 1e-6, r.setupSeconds);
      if (r.settings.denoise) {
        printf("denoised in %.2f s\n", r.denoiseSeconds);
      }
      if (r.settings.adaptive) {
        printf("adaptive sampling with noise threshold %g took %.0f samples per pixel on average\n", r.settings.adaptiveThreshold, r.averageSamples);
      }
    } while (animation && (rq.frame += step) <= last);
  }
  catch (const std::exception &e) {
    fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
  return 0;
}
