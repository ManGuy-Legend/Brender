// Runs the path tracer on the processor: the shaders arrive as C++ made by Slang, are compiled in memory by Clang,
// and find their hits with Embree. This lives in a library of its own, brender_cpu.dll, that is only loaded when it
// is asked for.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace brw {

struct CpuGeometry {
  const float *vertices = nullptr;  // Nine per triangle, or six for the box of a sphere or curve.
  const void *primitives = nullptr; // GTri, for boxes.
  uint32_t count = 0;
  bool opaque = true, boxes = false;
};

struct CpuInstance {
  float transform[12];  // Three rows.
  uint32_t mask = 0;
  void *geometry = nullptr;
};

enum class CpuFormat { Rgba8, Rgba8Srgb, RgbaFloat, Half, Float };
enum class CpuWrap { Repeat, Mirror, Clamp, Border };

class CpuDevice {
 public:
  virtual ~CpuDevice() = default;

  virtual void *bottomLevel(const std::vector<CpuGeometry> &g) = 0;
  virtual void *topLevel(const std::vector<CpuInstance> &g) = 0;
  virtual void destroyLevel(void *scene) = 0;
  virtual void useScene(void *scene) = 0;  // The one that rays are traced through.

  // The texels are copied. Both results live as long as the device.
  virtual void *texture(CpuFormat format, uint32_t w, uint32_t h, uint32_t d, const void *texels) = 0;
  virtual void *sampler(bool linear, CpuWrap wrap) = 0;

  // Compiles the source, or takes the code from the file `cache`. Throws with the messages of the compiler.
  virtual void compile(const std::string &source, const std::vector<std::string> &entries, const std::string &cache) = 0;
  // Runs an entry point for x * y * z thread groups on all cores. `globals` holds the resources.
  virtual void dispatch(const std::string &entry, uint32_t x, uint32_t y, uint32_t z, void *globals, const std::atomic<bool> *cancel) = 0;
};

using CreateCpuDevice = CpuDevice *(*)();  // Exported as "createCpuDevice".

// Compiled code. See Jit.cpp.
class CpuCode {
 public:
  virtual ~CpuCode() = default;
  virtual void *find(const std::string &name) = 0;
};
CpuCode *compileCpu(const std::string &source, const std::map<std::string, void *> &functions, const std::string &cache);

}  // namespace brw
