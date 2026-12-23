#include "Denoise.h"

#include <mutex>

#include <OpenImageDenoise/oidn.hpp>

namespace brw {

static std::string run(oidn::DeviceRef &device, const Settings &s, RenderResult &r)
{
  const char *message = nullptr;
  if (!device) {
    return "no device";
  }
  const size_t w = size_t(r.width), h = size_t(r.height), bytes = w * h * sizeof(vec4);
  const oidn::Quality quality = s.denoiseQuality == 2 ? oidn::Quality::Fast : s.denoiseQuality == 1 ? oidn::Quality::Balanced : oidn::Quality::High;
  const bool albedo = s.denoisePasses >= 1 && !r.albedo.empty(), normal = s.denoisePasses >= 2 && !r.normal.empty();
  // Images are vec4 with an unused last component.
  auto image = [&](oidn::FilterRef &f, const char *name, const oidn::BufferRef &b) { f.setImage(name, b, oidn::Format::Float3, w, h, 0, sizeof(vec4), w * sizeof(vec4)); };
  auto upload = [&](const std::vector<vec4> &v) {
    oidn::BufferRef b = device.newBuffer(bytes);
    if (b) {
      b.write(0, bytes, v.data());
    }
    return b;
  };
  oidn::BufferRef color = upload(r.pixels), a, n;
  auto guide = [&](const char *name, const std::vector<vec4> &v) {
    oidn::BufferRef b = upload(v);
    if (b && s.denoisePrefilter == 2) {
      oidn::FilterRef f = device.newFilter("RT");
      image(f, name, b);
      image(f, "output", b);
      f.set("quality", quality);
      f.commit();
      f.execute();
    }
    return b;
  };
  if (albedo) {
    a = guide("albedo", r.albedo);
  }
  if (normal) {
    n = guide("normal", r.normal);
  }
  if (device.getError(message) != oidn::Error::None) {
    return message;
  }
  oidn::FilterRef f = device.newFilter("RT");
  image(f, "color", color);
  if (albedo) {
    image(f, "albedo", a);
  }
  if (normal) {
    image(f, "normal", n);
  }
  image(f, "output", color);
  f.set("hdr", true);
  f.set("cleanAux", albedo && s.denoisePrefilter != 1);
  f.set("quality", quality);
  f.commit();
  f.execute();
  if (device.getError(message) != oidn::Error::None) {
    return message;
  }
  color.read(0, bytes, r.pixels.data());
  return device.getError(message) != oidn::Error::None ? message : "";
}

std::string denoise(const Settings &s, RenderResult &r)
{
  // Devices are kept, as making one takes longer than denoising. Their images and networks are not.
  static std::mutex mutex;
  static oidn::DeviceRef gpu, cpu;
  const std::lock_guard lock(mutex);
  auto open = [](oidn::DeviceRef &d, oidn::DeviceType type) {
    if (!d) {
      d = oidn::newDevice(type);
      if (d) {
        d.commit();
      }
    }
  };
  if (s.denoiseGpu) {
    open(gpu, oidn::DeviceType::Default);  // The fastest one, which is a GPU if there is any.
    if (run(gpu, s, r).empty()) {
      return "";
    }
    gpu = nullptr;  // Out of memory, for example.
  }
  open(cpu, oidn::DeviceType::CPU);
  return run(cpu, s, r);
}

}  // namespace brw
