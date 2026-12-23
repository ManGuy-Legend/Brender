// Thin Vulkan layer: one device, one queue, buffers, images, acceleration structures, pipelines.
// It can stand for the processor as well. Handles are pointers to memory then, and work runs while it is recorded.
#pragma once
#include <Volk/volk.h>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vma/vk_mem_alloc.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace brw {

class CpuDevice;
struct ShaderBlob;

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VmaAllocation alloc = nullptr;
  VkDeviceSize size = 0;
  VkDeviceAddress address = 0;
  void *mapped = nullptr;
};

struct Image {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VmaAllocation alloc = nullptr;
};

struct AccelGeometry {
  VkDeviceAddress vertices = 0;  // Tightly packed float3, three per triangle.
  uint32_t triangles = 0;
  bool opaque = true;
  bool boxes = false;            // Bounding boxes instead: two float3 each, `triangles` is their number.
  const void *primitives = nullptr;  // What is in the boxes, for the processor.
};

struct Accel {
  VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
  Buffer buffer;
  VkDeviceAddress address = 0;
};

class Gpu {
 public:
  Gpu(bool validation, bool cpu);
  ~Gpu();
  Gpu(const Gpu &) = delete;

  Buffer createBuffer(VkDeviceSize size, bool host = false);
  Buffer upload(const void *data, VkDeviceSize size);
  template<typename T> Buffer upload(const std::vector<T> &v)
  {
    return upload(v.data(), v.size() * sizeof(T));
  }
  void write(const Buffer &dst, const void *data, VkDeviceSize size, VkDeviceSize offset = 0);
  void read(const Buffer &src, void *data, VkDeviceSize size);
  void destroy(Buffer &b);
  void destroy(Accel &a);

  Image createImage(VkFormat format, VkExtent3D extent, const void *texels, size_t texelSize);
  VkSampler createSampler(VkFilter filter, VkSamplerAddressMode mode);

  Accel buildBlas(const std::vector<AccelGeometry> &geometries);
  Accel buildTlas(const std::vector<VkAccelerationStructureInstanceKHR> &instances);

  // A ray generation shader without any others. The buffer holds its shader binding table.
  VkPipeline rayPipeline(const ShaderBlob &blob, VkPipelineLayout layout, Buffer &table);
  void traceRays(VkCommandBuffer cmd, const Buffer &table, uint32_t x, uint32_t y) const;

  void run(const std::function<void(VkCommandBuffer)> &record);  // Submits and waits.
  void fill(VkCommandBuffer cmd, const Buffer &b, VkDeviceSize size = VK_WHOLE_SIZE);  // With zeros.
  static void barrier(VkCommandBuffer cmd);

  CpuDevice *cpu = nullptr;  // Set when the processor does the work.
  VkDevice device = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  VmaAllocator allocator = nullptr;
  VkCommandPool pool = VK_NULL_HANDLE;
  std::string name;
  float timestampPeriod = 1;
  bool hasReorder = false;
  VkPhysicalDeviceRayTracingPipelinePropertiesKHR rtProps{};

 private:
  Accel build(VkAccelerationStructureTypeKHR type, std::vector<VkAccelerationStructureGeometryKHR> &g, const std::vector<uint32_t> &counts);
  VkInstance instance_ = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
  std::vector<Image> images_;
  std::vector<VkSampler> samplers_;
  std::vector<Accel> accels_;
};

void vkCheck(VkResult r, const char *what);

// Compiles Slang source to SPIR-V, or to C++ in a single blob with all entry points; throws with the compiler's messages.
struct ShaderBlob {
  std::string entry;
  std::vector<uint32_t> spirv;
  std::string cpp, cache;  // For the processor. The second is a file name for the compiled code.
};
std::vector<ShaderBlob> compileSlang(const std::string &dir, const std::string &file, const std::string &generated,
                                     const std::vector<std::string> &entries, bool cpu = false);

}  // namespace brw
