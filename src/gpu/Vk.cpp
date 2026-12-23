#define VOLK_IMPLEMENTATION
#define VMA_IMPLEMENTATION
#pragma warning(push, 0)
#include "Vk.h"
#pragma warning(pop)

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <stdexcept>

#include "cpu/CpuDevice.h"

namespace brw {

void vkCheck(VkResult r, const char *what)
{
  if (r != VK_SUCCESS) {
    throw std::runtime_error(std::string(what) + " failed, VkResult " + std::to_string(int(r)));
  }
}

static VKAPI_ATTR VkBool32 VKAPI_CALL debugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                                   const VkDebugUtilsMessengerCallbackDataEXT *d, void *)
{
  if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
    fprintf(stderr, "[vulkan] %s\n", d->pMessage);
  }
  return VK_FALSE;
}

static CpuDevice *loadCpuDevice()
{
#ifdef _WIN32
  const HMODULE dll = LoadLibraryW(L"brender_cpu.dll");
  const auto create = dll ? reinterpret_cast<CreateCpuDevice>(GetProcAddress(dll, "createCpuDevice")) : nullptr;
  if (!create) {
    throw std::runtime_error("rendering on the processor needs brender_cpu.dll and embree4.dll next to the program");
  }
  return create();
#else
  throw std::runtime_error("This Linux build requires a Vulkan GPU");
#endif
}

namespace {

const std::vector<const char *> required = {
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
    VK_KHR_RAY_QUERY_EXTENSION_NAME, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME, VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME};

// Keep adapter filtering and device creation in sync. Request only the
// features used by Brender, even when a driver exposes additional ones.
struct DeviceFeatures {
  VkPhysicalDeviceRayTracingInvocationReorderFeaturesEXT ser{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_EXT};
  VkPhysicalDeviceShaderAtomicFloatFeaturesEXT af{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT};
  VkPhysicalDeviceRayTracingPipelineFeaturesKHR rt{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, &af};
  VkPhysicalDeviceRayQueryFeaturesKHR rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, &rt};
  VkPhysicalDeviceAccelerationStructureFeaturesKHR as{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rq};
  VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &as};
  VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
  VkPhysicalDeviceVulkan11Features v11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &v12};
  VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v11};

  explicit DeviceFeatures(bool reorder)
  {
    if (reorder) {
      af.pNext = &ser;
      ser.rayTracingInvocationReorder = VK_TRUE;
    }
  }

  // Check support when querying a physical device, enable the same set otherwise.
  bool requiredFeatures(VkPhysicalDevice query = VK_NULL_HANDLE)
  {
    if (query) vkGetPhysicalDeviceFeatures2(query, &f2);
    for (VkBool32 *feature : {&af.shaderBufferFloat32AtomicAdd, &rt.rayTracingPipeline, &rq.rayQuery, &as.accelerationStructure,
                               &v13.synchronization2, &v13.maintenance4, &v12.bufferDeviceAddress, &v12.descriptorIndexing,
                               &v12.runtimeDescriptorArray, &v12.shaderSampledImageArrayNonUniformIndexing,
                               &v12.descriptorBindingPartiallyBound, &v12.descriptorBindingVariableDescriptorCount,
                               &v12.scalarBlockLayout, &v12.hostQueryReset, &v12.vulkanMemoryModel, &v12.vulkanMemoryModelDeviceScope,
                               &v11.variablePointers, &v11.variablePointersStorageBuffer, &f2.features.shaderInt64, &f2.features.shaderInt16}) {
      if (query && !*feature) return false;
      *feature = VK_TRUE;
    }
    return true;
  }
};

// All logical devices share an instance. Volk's instance dispatch routes each
// command to its own device, even when the cards use different drivers.
struct Adapter {
  VkPhysicalDevice handle;
  std::string name;
  float timestampPeriod;
  bool discrete, reorder;
  uint32_t family;
};

struct Vulkan {
  VkInstance instance_ = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
  std::vector<Adapter> adapters;

  explicit Vulkan(bool validation);
  ~Vulkan()
  {
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
  }
};

Vulkan::Vulkan(bool validation)
{
  vkCheck(volkInitialize(), "loading Vulkan");
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  const char *layer = "VK_LAYER_KHRONOS_validation", *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
  if (validation) {
    ici.enabledLayerCount = 1;
    ici.ppEnabledLayerNames = &layer;
    ici.enabledExtensionCount = 1;
    ici.ppEnabledExtensionNames = &ext;
  }
  vkCheck(vkCreateInstance(&ici, nullptr, &instance_), "vkCreateInstance");
  volkLoadInstance(instance_);
  if (validation) {
    VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    m.pfnUserCallback = debugMessage;
    vkCreateDebugUtilsMessengerEXT(instance_, &m, nullptr, &messenger_);
  }

  uint32_t n = 0;
  vkEnumeratePhysicalDevices(instance_, &n, nullptr);
  std::vector<VkPhysicalDevice> devs(n);
  vkEnumeratePhysicalDevices(instance_, &n, devs.data());
  for (VkPhysicalDevice d : devs) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(d, &p);
    if (p.apiVersion < VK_API_VERSION_1_3) continue;
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(d, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> props(count);
    vkEnumerateDeviceExtensionProperties(d, nullptr, &count, props.data());
    std::set<std::string> extensions;
    for (const auto &x : props) extensions.insert(x.extensionName);
    if (!std::all_of(required.begin(), required.end(), [&](auto e) { return extensions.count(e); })) continue;
    DeviceFeatures features(extensions.count(VK_EXT_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME) != 0);
    if (!features.requiredFeatures(d)) continue;
    vkGetPhysicalDeviceQueueFamilyProperties(d, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(d, &count, families.data());
    constexpr uint32_t flags = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT;
    for (uint32_t i = 0; i < count; ++i) {
      if ((families[i].queueFlags & flags) != flags) continue;
      adapters.push_back({d, p.deviceName, p.limits.timestampPeriod, p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
                          features.ser.rayTracingInvocationReorder != 0, i});
      break;
    }
  }
  std::stable_partition(adapters.begin(), adapters.end(), [](const Adapter &a) { return a.discrete; });
}

static const Vulkan &vulkan(bool validation)
{
  static const Vulkan context(validation);
  return context;
}

}  // namespace

std::vector<std::string> Gpu::devices(bool validation)
{
  std::vector<std::string> names;
  for (const auto &adapter : vulkan(validation).adapters) names.push_back(adapter.name);
  return names;
}

Gpu::Gpu(bool validation, bool useCpu, int index)
{
  if (useCpu) {
    cpu = loadCpuDevice();
    name = "CPU";
    return;
  }
  const Vulkan &vk = vulkan(validation);
  if (vk.adapters.empty()) throw std::runtime_error("no compatible Vulkan ray tracing GPU");
  if (size_t(index) >= vk.adapters.size()) throw std::runtime_error("GPU index out of range");
  const Adapter &adapter = vk.adapters[index];
  physical = adapter.handle;
  name = adapter.name;
  timestampPeriod = adapter.timestampPeriod;
  family = adapter.family;
  auto want = required;
  hasReorder = adapter.reorder;
  if (hasReorder) {
    want.push_back(VK_EXT_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME);
  }

  DeviceFeatures features(hasReorder);
  features.requiredFeatures();
  const float prio = 0.5f;
  VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  q.queueFamilyIndex = family;
  q.queueCount = 1;
  q.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features.f2};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &q;
  dci.enabledExtensionCount = uint32_t(want.size());
  dci.ppEnabledExtensionNames = want.data();
  vkCheck(vkCreateDevice(physical, &dci, nullptr, &device), "vkCreateDevice");
  vkGetDeviceQueue(device, family, 0, &queue);

  rtProps = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
  VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &rtProps};
  vkGetPhysicalDeviceProperties2(physical, &p2);

  VmaVulkanFunctions vf{};
  vf.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
  vf.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
  VmaAllocatorCreateInfo ai{};
  ai.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
  ai.physicalDevice = physical;
  ai.device = device;
  ai.instance = vk.instance_;
  ai.vulkanApiVersion = VK_API_VERSION_1_3;
  ai.pVulkanFunctions = &vf;
  vkCheck(vmaCreateAllocator(&ai, &allocator), "vmaCreateAllocator");

  VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  cp.queueFamilyIndex = family;
  vkCheck(vkCreateCommandPool(device, &cp, nullptr, &pool), "vkCreateCommandPool");
}

Gpu::~Gpu()
{
  if (cpu) {
    for (Accel &a : accels_) {
      cpu->destroyLevel(a.handle);
    }
    delete cpu;
    return;
  }
  if (device) {
    vkDeviceWaitIdle(device);
    for (Accel &a : accels_) {
      vkDestroyAccelerationStructureKHR(device, a.handle, nullptr);
      destroy(a.buffer);
    }
    for (Image &i : images_) {
      vkDestroyImageView(device, i.view, nullptr);
      vmaDestroyImage(allocator, i.image, i.alloc);
    }
    for (VkSampler s : samplers_) {
      vkDestroySampler(device, s, nullptr);
    }
    vkDestroyCommandPool(device, pool, nullptr);
    vmaDestroyAllocator(allocator);
    vkDestroyDevice(device, nullptr);
  }
}

Buffer Gpu::createBuffer(VkDeviceSize size, bool host)
{
  Buffer b;
  b.size = std::max<VkDeviceSize>(size, 16);
  if (cpu) {
#ifdef _WIN32
    b.mapped = _aligned_malloc(size_t(b.size), 64);
#else
    if (posix_memalign(&b.mapped, 64, size_t(b.size))) throw std::bad_alloc();
#endif
    if (!b.mapped) {
      throw std::runtime_error("out of memory");
    }
    b.buffer = reinterpret_cast<VkBuffer>(b.mapped);
    b.address = reinterpret_cast<VkDeviceAddress>(b.mapped);
    return b;
  }
  VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  ci.size = b.size;
  ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
             VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
             VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR;
  VmaAllocationCreateInfo ai{};
  ai.usage = VMA_MEMORY_USAGE_AUTO;
  if (host) {
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
  }
  VmaAllocationInfo info;
  vkCheck(vmaCreateBufferWithAlignment(allocator, &ci, &ai, 256, &b.buffer, &b.alloc, &info), "creating a buffer");
  b.mapped = info.pMappedData;
  VkBufferDeviceAddressInfo a{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
  a.buffer = b.buffer;
  b.address = vkGetBufferDeviceAddress(device, &a);
  return b;
}

void Gpu::destroy(Buffer &b)
{
  if (b.buffer && cpu) {
#ifdef _WIN32
    _aligned_free(b.mapped);
#else
    free(b.mapped);
#endif
  }
  else if (b.buffer) {
    vmaDestroyBuffer(allocator, b.buffer, b.alloc);
  }
  b = {};
}

void Gpu::fill(VkCommandBuffer cmd, const Buffer &b, VkDeviceSize size)
{
  if (cpu) {
    memset(b.mapped, 0, size_t(size == VK_WHOLE_SIZE ? b.size : size));
  }
  else {
    vkCmdFillBuffer(cmd, b.buffer, 0, size, 0);
  }
}

void Gpu::run(const std::function<void(VkCommandBuffer)> &record)
{
  if (cpu) {
    record(VK_NULL_HANDLE);
    return;
  }
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cmd;
  vkCheck(vkAllocateCommandBuffers(device, &ai, &cmd), "vkAllocateCommandBuffers");
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &bi);
  record(cmd);
  vkCheck(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  vkCreateFence(device, &fi, nullptr, &fence);
  const VkResult s = vkQueueSubmit(queue, 1, &si, fence);
  const VkResult w = s == VK_SUCCESS ? vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) : s;
  vkDestroyFence(device, fence, nullptr);
  vkFreeCommandBuffers(device, pool, 1, &cmd);
  vkCheck(w, "GPU work");
}

VkPipeline Gpu::rayPipeline(const ShaderBlob &blob, VkPipelineLayout layout, Buffer &table)
{
  VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  sm.codeSize = blob.spirv.size() * 4;
  sm.pCode = blob.spirv.data();
  VkShaderModule mod;
  vkCheck(vkCreateShaderModule(device, &sm, nullptr, &mod), "shader module");
  VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
  stage.stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
  stage.module = mod;
  stage.pName = blob.entry.c_str();
  VkRayTracingShaderGroupCreateInfoKHR group{VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR};
  group.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
  group.generalShader = 0;
  group.closestHitShader = group.anyHitShader = group.intersectionShader = VK_SHADER_UNUSED_KHR;
  VkRayTracingPipelineCreateInfoKHR ci{VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
  ci.stageCount = ci.groupCount = 1;
  ci.pStages = &stage;
  ci.pGroups = &group;
  ci.maxPipelineRayRecursionDepth = 0;  // Rays are traced by ray queries.
  ci.layout = layout;
  VkPipeline p;
  const VkResult r = vkCreateRayTracingPipelinesKHR(device, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
  vkDestroyShaderModule(device, mod, nullptr);
  vkCheck(r, "ray tracing pipeline");
  std::vector<uint8_t> handle(std::max(rtProps.shaderGroupHandleSize, rtProps.shaderGroupBaseAlignment));
  vkCheck(vkGetRayTracingShaderGroupHandlesKHR(device, p, 0, 1, rtProps.shaderGroupHandleSize, handle.data()), "shader group handle");
  table = upload(handle);
  return p;
}

void Gpu::traceRays(VkCommandBuffer cmd, const Buffer &table, uint32_t x, uint32_t y) const
{
  const VkDeviceSize size = (rtProps.shaderGroupHandleSize + rtProps.shaderGroupBaseAlignment - 1) / rtProps.shaderGroupBaseAlignment * rtProps.shaderGroupBaseAlignment;
  const VkStridedDeviceAddressRegionKHR gen{table.address, size, size}, none{};
  vkCmdTraceRaysKHR(cmd, &gen, &none, &none, &none, x, y, 1);
}

void Gpu::barrier(VkCommandBuffer cmd)
{
  if (!cmd) {
    return;
  }
  VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  mb.srcStageMask = mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
  mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  d.memoryBarrierCount = 1;
  d.pMemoryBarriers = &mb;
  vkCmdPipelineBarrier2(cmd, &d);
}

void Gpu::destroy(Accel &a)
{
  std::erase_if(accels_, [&](const Accel &x) { return x.handle == a.handle; });
  if (cpu) {
    cpu->destroyLevel(a.handle);
  }
  else {
    vkDestroyAccelerationStructureKHR(device, a.handle, nullptr);
  }
  destroy(a.buffer);
  a = {};
}

void Gpu::write(const Buffer &dst, const void *data, VkDeviceSize size, VkDeviceSize offset)
{
  if (cpu) {
    memcpy(static_cast<char *>(dst.mapped) + offset, data, size_t(size));
    return;
  }
  if (!size) {
    return;
  }
  Buffer st = createBuffer(size, true);
  memcpy(st.mapped, data, size);
  vmaFlushAllocation(allocator, st.alloc, 0, VK_WHOLE_SIZE);
  run([&](VkCommandBuffer cmd) {
    const VkBufferCopy c{0, offset, size};
    vkCmdCopyBuffer(cmd, st.buffer, dst.buffer, 1, &c);
    barrier(cmd);
  });
  destroy(st);
}

void Gpu::read(const Buffer &src, void *data, VkDeviceSize size)
{
  if (cpu) {
    memcpy(data, src.mapped, size_t(size));
    return;
  }
  Buffer st = createBuffer(size, true);
  run([&](VkCommandBuffer cmd) {
    barrier(cmd);
    const VkBufferCopy c{0, 0, size};
    vkCmdCopyBuffer(cmd, src.buffer, st.buffer, 1, &c);
    barrier(cmd);
  });
  vmaInvalidateAllocation(allocator, st.alloc, 0, VK_WHOLE_SIZE);
  memcpy(data, st.mapped, size);
  destroy(st);
}

Buffer Gpu::upload(const void *data, VkDeviceSize size)
{
  Buffer b = createBuffer(size);
  write(b, data, size);
  return b;
}

Image Gpu::createImage(VkFormat format, VkExtent3D ext, const void *texels, size_t texelSize)
{
  Image im;
  if (cpu) {
    const CpuFormat f = format == VK_FORMAT_R8G8B8A8_SRGB ? CpuFormat::Rgba8Srgb : format == VK_FORMAT_R8G8B8A8_UNORM ? CpuFormat::Rgba8 :
                        format == VK_FORMAT_R32G32B32A32_SFLOAT ? CpuFormat::RgbaFloat : format == VK_FORMAT_R16_SFLOAT ? CpuFormat::Half : CpuFormat::Float;
    im.view = static_cast<VkImageView>(cpu->texture(f, ext.width, ext.height, ext.depth, texels));
    return im;
  }
  const bool is3D = ext.depth > 1 || texelSize != 0 && (format == VK_FORMAT_R32_SFLOAT || format == VK_FORMAT_R16_SFLOAT);
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = is3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  ci.format = format;
  ci.extent = ext;
  ci.mipLevels = ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo ai{};
  ai.usage = VMA_MEMORY_USAGE_AUTO;
  vkCheck(vmaCreateImage(allocator, &ci, &ai, &im.image, &im.alloc, nullptr), "creating an image");
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = im.image;
  vi.viewType = is3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCheck(vkCreateImageView(device, &vi, nullptr, &im.view), "vkCreateImageView");
  const VkDeviceSize size = VkDeviceSize(ext.width) * ext.height * ext.depth * texelSize;
  Buffer st = createBuffer(size, true);
  memcpy(st.mapped, texels, size);
  vmaFlushAllocation(allocator, st.alloc, 0, VK_WHOLE_SIZE);
  run([&](VkCommandBuffer cmd) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.image = im.image;
    b.subresourceRange = vi.subresourceRange;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = ext;
    vkCmdCopyBufferToImage(cmd, st.buffer, im.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  });
  destroy(st);
  images_.push_back(im);
  return im;
}

VkSampler Gpu::createSampler(VkFilter filter, VkSamplerAddressMode mode)
{
  if (cpu) {
    const CpuWrap w = mode == VK_SAMPLER_ADDRESS_MODE_REPEAT ? CpuWrap::Repeat : mode == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT ? CpuWrap::Mirror :
                      mode == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE ? CpuWrap::Clamp : CpuWrap::Border;
    return static_cast<VkSampler>(cpu->sampler(filter == VK_FILTER_LINEAR, w));
  }
  VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  ci.magFilter = ci.minFilter = filter;
  ci.addressModeU = ci.addressModeV = ci.addressModeW = mode;
  ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  VkSampler s;
  vkCheck(vkCreateSampler(device, &ci, nullptr, &s), "vkCreateSampler");
  samplers_.push_back(s);
  return s;
}

Accel Gpu::build(VkAccelerationStructureTypeKHR type, std::vector<VkAccelerationStructureGeometryKHR> &g, const std::vector<uint32_t> &counts)
{
  VkAccelerationStructureBuildGeometryInfoKHR bi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
  bi.type = type;
  bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
  bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
  bi.geometryCount = uint32_t(g.size());
  bi.pGeometries = g.data();
  VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
  vkGetAccelerationStructureBuildSizesKHR(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, counts.data(), &sz);
  Accel a;
  a.buffer = createBuffer(sz.accelerationStructureSize);
  VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
  ci.buffer = a.buffer.buffer;
  ci.size = sz.accelerationStructureSize;
  ci.type = type;
  vkCheck(vkCreateAccelerationStructureKHR(device, &ci, nullptr, &a.handle), "vkCreateAccelerationStructure");
  Buffer scratch = createBuffer(sz.buildScratchSize);
  bi.dstAccelerationStructure = a.handle;
  bi.scratchData.deviceAddress = scratch.address;
  std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(counts.size());
  for (size_t i = 0; i < counts.size(); i++) {
    ranges[i].primitiveCount = counts[i];
  }
  const VkAccelerationStructureBuildRangeInfoKHR *pr = ranges.data();
  run([&](VkCommandBuffer cmd) {
    barrier(cmd);
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bi, &pr);
    barrier(cmd);
  });
  destroy(scratch);
  VkAccelerationStructureDeviceAddressInfoKHR ad{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
  ad.accelerationStructure = a.handle;
  a.address = vkGetAccelerationStructureDeviceAddressKHR(device, &ad);
  accels_.push_back(a);
  return a;
}

// The address and the handle are the same pointer here.
static Accel cpuAccel(void *level)
{
  Accel a;
  a.handle = static_cast<VkAccelerationStructureKHR>(level);
  a.address = reinterpret_cast<VkDeviceAddress>(level);
  return a;
}

Accel Gpu::buildBlas(const std::vector<AccelGeometry> &geo)
{
  if (cpu) {
    std::vector<CpuGeometry> c;
    for (const AccelGeometry &x : geo) {
      c.push_back({reinterpret_cast<const float *>(x.vertices), x.primitives, x.triangles, x.opaque, x.boxes});
    }
    accels_.push_back(cpuAccel(cpu->bottomLevel(c)));
    return accels_.back();
  }
  std::vector<VkAccelerationStructureGeometryKHR> g;
  std::vector<uint32_t> counts;
  for (const AccelGeometry &x : geo) {
    VkAccelerationStructureGeometryKHR k{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    k.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    k.flags = x.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
    if (x.boxes) {
      k.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
      k.geometry.aabbs = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR};
      k.geometry.aabbs.data.deviceAddress = x.vertices;
      k.geometry.aabbs.stride = 24;
      g.push_back(k);
      counts.push_back(x.triangles);
      continue;
    }
    auto &t = k.geometry.triangles;
    t = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
    t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    t.vertexData.deviceAddress = x.vertices;
    t.vertexStride = 12;
    t.maxVertex = std::max(x.triangles * 3, 1u) - 1;
    t.indexType = VK_INDEX_TYPE_NONE_KHR;
    g.push_back(k);
    counts.push_back(x.triangles);
  }
  return build(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, g, counts);
}

Accel Gpu::buildTlas(const std::vector<VkAccelerationStructureInstanceKHR> &instances)
{
  if (cpu) {
    std::vector<CpuInstance> c;
    for (const VkAccelerationStructureInstanceKHR &x : instances) {
      CpuInstance &k = c.emplace_back();
      memcpy(k.transform, &x.transform, sizeof(k.transform));
      k.mask = x.mask;
      k.geometry = reinterpret_cast<void *>(x.accelerationStructureReference);
    }
    accels_.push_back(cpuAccel(cpu->topLevel(c)));
    return accels_.back();
  }
  Buffer b = upload(instances);
  VkAccelerationStructureGeometryKHR k{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
  k.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
  k.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
  k.geometry.instances.data.deviceAddress = b.address;
  std::vector<VkAccelerationStructureGeometryKHR> g{k};
  const Accel a = build(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, g, {uint32_t(instances.size())});
  destroy(b);
  return a;
}

}  // namespace brw
