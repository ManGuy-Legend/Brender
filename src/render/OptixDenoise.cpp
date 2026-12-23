// The AI denoiser in NVIDIA's driver. CUDA and OptiX are found at run time, so that nothing is needed on other cards.
#include "Denoise.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

// The few types of CUDA that the headers need.
#define OPTIX_DONT_INCLUDE_CUDA
using CUdeviceptr = unsigned long long;
using CUcontext = struct CUctx_st *;
using CUstream = struct CUstream_st *;
#pragma warning(push, 0)
#include <optix.h>
#include <optix_function_table_definition.h>
#include <optix_stubs.h>
#include <optix_denoiser_tiling.h>
#pragma warning(pop)

namespace brw {

namespace {

struct Cuda {
  int (*init)(unsigned) = nullptr;
  int (*getDevice)(int *, int) = nullptr;
  int (*createContext)(CUcontext *, unsigned, int) = nullptr;
  int (*push)(CUcontext) = nullptr;
  int (*pop)(CUcontext *) = nullptr;
  int (*alloc)(CUdeviceptr *, size_t) = nullptr;
  int (*free)(CUdeviceptr) = nullptr;
  int (*upload)(CUdeviceptr, const void *, size_t) = nullptr;
  int (*download)(void *, CUdeviceptr, size_t) = nullptr;
  int (*synchronize)() = nullptr;

  CUcontext context = nullptr;
  OptixDeviceContext optix = nullptr;
  std::string error;

  Cuda()
  {
    const HMODULE dll = LoadLibraryW(L"nvcuda.dll");
    if (!dll) {
      error = "it needs an NVIDIA graphics card";
      return;
    }
    const auto get = [&](auto &f, const char *name) {
      f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(GetProcAddress(dll, name));
      return f != nullptr;
    };
    int device = 0;
    if (!get(init, "cuInit") || !get(getDevice, "cuDeviceGet") || !get(createContext, "cuCtxCreate_v2") || !get(push, "cuCtxPushCurrent_v2") || !get(pop, "cuCtxPopCurrent_v2") ||
        !get(alloc, "cuMemAlloc_v2") || !get(free, "cuMemFree_v2") || !get(upload, "cuMemcpyHtoD_v2") || !get(download, "cuMemcpyDtoH_v2") || !get(synchronize, "cuCtxSynchronize") || init(0) ||
        getDevice(&device, 0) || createContext(&context, 0, device)) {
      error = "CUDA could not start";
      return;
    }
    if (optixInit() != OPTIX_SUCCESS || optixDeviceContextCreate(context, nullptr, &optix) != OPTIX_SUCCESS) {
      error = "OptiX could not start, the graphics driver may be too old";
    }
    CUcontext c;
    pop(&c);
  }
};

struct Memory {
  const Cuda &cuda;
  CUdeviceptr at = 0;
  size_t size = 0;
  Memory(const Cuda &c, size_t n) : cuda(c), size(n)
  {
    if (n && cuda.alloc(&at, n)) at = 0;
  }
  ~Memory()
  {
    if (at) cuda.free(at);
  }
  Memory(const Memory &) = delete;
};

}  // namespace

std::string denoiseOptix(const Settings &s, RenderResult &r)
{
  static std::mutex mutex;
  static Cuda cuda;
  const std::lock_guard lock(mutex);
  if (!cuda.error.empty()) {
    return cuda.error;
  }
  cuda.push(cuda.context);
  OptixDenoiser denoiser = nullptr;
  std::string error;
  const auto run = [&]() -> const char * {
    const unsigned w = unsigned(r.width), h = unsigned(r.height);
    const size_t bytes = size_t(w) * h * sizeof(vec4);
    const bool albedo = s.denoisePasses >= 1 && !r.albedo.empty(), normal = albedo && s.denoisePasses >= 2 && !r.normal.empty();
    OptixDenoiserOptions options{};
    options.guideAlbedo = albedo;
    options.guideNormal = normal;
    options.denoiseAlpha = OPTIX_DENOISER_ALPHA_MODE_COPY;
    if (optixDenoiserCreate(cuda.optix, OPTIX_DENOISER_MODEL_KIND_HDR, &options, &denoiser) != OPTIX_SUCCESS) return "the OptiX denoiser could not be made";
    // Large images are done in pieces.
    const unsigned tw = std::min(w, 2048u), th = std::min(h, 2048u);
    OptixDenoiserSizes sizes{};
    if (optixDenoiserComputeMemoryResources(denoiser, tw, th, &sizes) != OPTIX_SUCCESS) return "the OptiX denoiser does not take this size";
    const bool tiled = tw < w || th < h;
    const size_t scratchSize = std::max(tiled ? sizes.withOverlapScratchSizeInBytes : sizes.withoutOverlapScratchSizeInBytes, sizes.computeIntensitySizeInBytes);
    Memory state(cuda, sizes.stateSizeInBytes), scratch(cuda, scratchSize), intensity(cuda, sizeof(float));
    Memory color(cuda, bytes), result(cuda, bytes), a(cuda, albedo ? bytes : 0), n(cuda, normal ? bytes : 0);
    if (!state.at || !scratch.at || !intensity.at || !color.at || !result.at || (albedo && !a.at) || (normal && !n.at)) return "out of graphics memory";
    if (cuda.upload(color.at, r.pixels.data(), bytes) || (albedo && cuda.upload(a.at, r.albedo.data(), bytes)) || (normal && cuda.upload(n.at, r.normal.data(), bytes))) return "CUDA failed";
    const unsigned overlap = tiled ? sizes.overlapWindowSizeInPixels : 0;
    if (optixDenoiserSetup(denoiser, nullptr, tw + 2 * overlap, th + 2 * overlap, state.at, state.size, scratch.at, scratch.size) != OPTIX_SUCCESS) return "the OptiX denoiser could not be set up";
    const auto image = [&](const Memory &m) { return OptixImage2D{m.at, w, h, unsigned(w * sizeof(vec4)), unsigned(sizeof(vec4)), OPTIX_PIXEL_FORMAT_FLOAT4}; };
    OptixDenoiserLayer layer{};
    layer.input = image(color);
    layer.output = image(result);
    OptixDenoiserGuideLayer guide{};
    if (albedo) guide.albedo = image(a);
    if (normal) guide.normal = image(n);
    OptixDenoiserParams params{};
    if (optixDenoiserComputeIntensity(denoiser, nullptr, &layer.input, intensity.at, scratch.at, scratch.size) != OPTIX_SUCCESS) return "the OptiX denoiser failed";
    params.hdrIntensity = intensity.at;
    if (optixUtilDenoiserInvokeTiled(denoiser, nullptr, &params, state.at, state.size, &guide, &layer, 1, scratch.at, scratch.size, overlap, tw, th) != OPTIX_SUCCESS) return "the OptiX denoiser failed";
    std::vector<vec4> out(r.pixels.size());
    if (cuda.synchronize() || cuda.download(out.data(), result.at, bytes)) return "CUDA failed";
    for (size_t i = 0; i < out.size(); i++) r.pixels[i] = vec4(vec3(out[i]), r.pixels[i].w);
    return "";
  };
  error = run();
  if (denoiser) {
    optixDenoiserDestroy(denoiser);
  }
  CUcontext c;
  cuda.pop(&c);
  return error;
}

}  // namespace brw
