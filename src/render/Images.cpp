#include "Images.h"

#include <execution>
#include <map>
#include <mutex>
#include <numeric>
#include <OpenColorIO/OpenColorIO.h>
#include <OpenImageIO/filesystem.h>
#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace brw {

static float srgbToLinear(float c)
{
  return c < 0.04045f ? std::max(c, 0.0f) / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

static Pixels generated(const Ref &image)
{
  Pixels p;
  p.width = std::max(image.i("gen_x", 1024), 1);
  p.height = std::max(image.i("gen_y", 1024), 1);
  p.bytes.resize(size_t(p.width) * size_t(p.height) * 4);
  const int type = image.i("gen_type");
  for (int y = 0; y < p.height; y++) {
    for (int x = 0; x < p.width; x++) {
      uint8_t *o = &p.bytes[(size_t(y) * size_t(p.width) + size_t(x)) * 4];
      if (type == 0) {
        for (int k = 0; k < 4; k++) {
          const float c = image.f("gen_color", 0, k);
          const float e = k == 3 ? c : c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f;
          o[k] = uint8_t(std::clamp(e, 0.0f, 1.0f) * 255 + 0.5f);
        }
      }
      else {
        const uint8_t v = ((x / 32 + y / 32) & 1) ? 100 : 160;
        o[0] = o[1] = o[2] = v;
        o[3] = 255;
      }
    }
  }
  return p;
}

Pixels loadImagePixels(const Ref &image, const Ref &iuser, int frame, std::string &error, int tile, const MovieFrame *movie)
{
  Pixels p;
  const Ref cs = image.sub("colorspace_settings");
  p.colorspace = cs.str("name");
  p.alphaMode = image.i("alpha_mode");
  const std::string &n = p.colorspace;
  p.isData = n == "Non-Color" || n == "Raw" || n == "Generic Data";
  p.isSrgb = n.empty() || n == "sRGB" || n == "sRGB OETF";

  if (movie) {
    p.width = movie->width;
    p.height = movie->height;
    p.bytes = movie->pixels;
    return p;
  }
  if (image.i("source") == 4) {
    Pixels g = generated(image);
    g.colorspace = p.colorspace;
    g.alphaMode = p.alphaMode;
    g.isData = p.isData;
    g.isSrgb = p.isSrgb;
    return g;
  }

  using namespace OIIO;
  std::unique_ptr<ImageInput> in;
  std::unique_ptr<Filesystem::IOMemReader> memory;
  const std::string path = imageFilePath(image, iuser, frame, tile);
  ImageSpec config;
  config.attribute("oiio:UnassociatedAlpha", 1);
  auto packed = image.list("packedfiles");
  if (packed.size() > 1) {
    std::erase_if(packed, [&](const Ref &f) { return f.i("tile_number") != tile; });
  }
  if (!packed.empty()) {
    int64_t len = 0;
    const Ref file = packed[0].ptr("packedfile");
    const uint8_t *data = file.bytes("data", &len);
    if (data && len) {
      memory = std::make_unique<Filesystem::IOMemReader>(data, size_t(std::min<int64_t>(len, file.i("size", int(len)))));
      in = ImageInput::open(path, &config, memory.get());
    }
  }
  if (!in) {
    in = ImageInput::open(path, &config);
  }
  if (!in) {
    error = "cannot read image " + path + ": " + OIIO::geterror();
    return p;
  }
  const ImageSpec &spec = in->spec();
  p.isFloat = spec.format != TypeDesc::UINT8;
  // 16 bit integer files hold display encoded values, like bytes, but need more precision.
  const int c = std::min(spec.nchannels, 4);
  const size_t w = size_t(spec.width), h = size_t(spec.height);
  auto fill = [&](auto &out, auto one, TypeDesc type) {
    using T = std::decay_t<decltype(one)>;
    std::vector<T> tmp(w * h * size_t(c));
    if (!in->read_image(0, 0, 0, c, type, tmp.data())) {
      error = "cannot read image " + path + ": " + in->geterror();
      return;
    }
    out.resize(w * h * 4);
    for (size_t y = 0; y < h; y++) {
      for (size_t x = 0; x < w; x++) {
        const T *s = &tmp[((h - 1 - y) * w + x) * size_t(c)];
        T *d = &out[(y * w + x) * 4];
        d[0] = s[0];
        d[1] = c >= 3 ? s[1] : s[0];
        d[2] = c >= 3 ? s[2] : s[0];
        d[3] = c == 4 ? s[3] : c == 2 ? s[1] : one;
        if (p.alphaMode == 3) {
          d[3] = one;
        }
      }
    }
    p.width = int(w);
    p.height = int(h);
  };
  if (p.isFloat) {
    fill(p.floats, 1.0f, TypeDesc::FLOAT);
  }
  else {
    fill(p.bytes, uint8_t(255), TypeDesc::UINT8);
  }
  return p;
}

std::vector<vec4> toSceneLinear(const Pixels &p)
{
  std::vector<vec4> r(size_t(p.width) * size_t(p.height));
  for (size_t i = 0; i < r.size(); i++) {
    vec4 v = p.isFloat ? vec4(p.floats[i * 4], p.floats[i * 4 + 1], p.floats[i * 4 + 2], p.floats[i * 4 + 3]) :
                         vec4(p.bytes[i * 4], p.bytes[i * 4 + 1], p.bytes[i * 4 + 2], p.bytes[i * 4 + 3]) / 255.0f;
    if (!p.isData) {
      if (p.alphaMode == 1 && v.w > 0) {
        v = vec4(vec3(v) / v.w, v.w);
      }
      if (p.isSrgb) {
        v = vec4(srgbToLinear(v.x), srgbToLinear(v.y), srgbToLinear(v.z), v.w);
      }
      if (p.alphaMode < 2) {
        v = vec4(vec3(v) * v.w, v.w);
      }
    }
    r[i] = v;
  }
  return r;
}

bool writeImage(const std::string &path, int w, int h, const std::vector<vec4> &rgba, bool bytes, std::string &error, bool fullPrecision)
{
  using namespace OIIO;
  auto out = ImageOutput::create(path);
  if (!out) {
    error = OIIO::geterror();
    return false;
  }
  // Files with bytes hold straight alpha, and only when something is transparent.
  const bool png = path.size() > 4 && (path.ends_with(".png") || path.ends_with(".PNG"));
  const bool alpha = !bytes || (png && std::any_of(rgba.begin(), rgba.end(), [](const vec4 &v) { return v.w < 1; }));
  ImageSpec spec(w, h, alpha ? 4 : 3, bytes ? TypeDesc::UINT8 : fullPrecision ? TypeDesc::FLOAT : TypeDesc::HALF);
  if (bytes) {
    spec.attribute("oiio:UnassociatedAlpha", 1);
  }
  if (!out->open(path, spec)) {
    error = out->geterror();
    return false;
  }
  const size_t n = size_t(spec.nchannels);
  std::vector<float> flip(size_t(w) * size_t(h) * n);
  for (size_t y = 0; y < size_t(h); y++) {
    for (size_t x = 0; x < size_t(w); x++) {
      vec4 v = rgba[(size_t(h) - 1 - y) * size_t(w) + x];
      if (bytes && alpha && v.w > 0) {
        v = vec4(vec3(v) / v.w, v.w);
      }
      memcpy(&flip[(y * size_t(w) + x) * n], &v, n * 4);
    }
  }
  const bool ok = out->write_image(TypeDesc::FLOAT, flip.data()) && out->close();
  error = ok ? "" : out->geterror();
  return ok;
}

namespace OCIO = OCIO_NAMESPACE;

static OCIO::ConstConfigRcPtr colorConfig(const std::string &path)
{
  static std::mutex mutex;
  static std::map<std::string, OCIO::ConstConfigRcPtr> configs;
  const std::lock_guard lock(mutex);
  OCIO::ConstConfigRcPtr &c = configs[path];
  if (!c) {
    c = OCIO::Config::CreateFromFile(path.c_str());
  }
  return c;
}

std::string convertToSceneLinear(Pixels &p, const std::string &configPath)
{
  try {
    const OCIO::ConstConfigRcPtr config = colorConfig(configPath);
    const OCIO::ConstCPUProcessorRcPtr cpu = config->getProcessor(p.colorspace.c_str(), OCIO::ROLE_SCENE_LINEAR)->getDefaultCPUProcessor();
    if (cpu->isNoOp()) {
      return "";
    }
    const size_t n = size_t(p.width) * size_t(p.height);
    if (!p.isFloat) {
      p.floats.resize(n * 4);
      for (size_t i = 0; i < n * 4; i++) p.floats[i] = float(p.bytes[i]) / 255.0f;
      p.bytes.clear();
      p.isFloat = true;
      if (p.alphaMode == 1) p.alphaMode = 0;
    }
    // Colors are converted without alpha multiplied in.
    const auto scale = [&](bool divide) {
      if (p.alphaMode != 1) return;
      for (size_t i = 0; i < n; i++) {
        const float a = p.floats[i * 4 + 3];
        for (size_t k = 0; k < 3 && a > 0; k++) p.floats[i * 4 + k] = divide ? p.floats[i * 4 + k] / a : p.floats[i * 4 + k] * a;
      }
    };
    scale(true);
    std::vector<int> rows(static_cast<size_t>(p.height));
    std::iota(rows.begin(), rows.end(), 0);
    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int y) {
      OCIO::PackedImageDesc desc(&p.floats[size_t(y) * size_t(p.width) * 4], p.width, 1, 4);
      cpu->apply(desc);
    });
    scale(false);
    return "";
  }
  catch (const std::exception &e) {
    return e.what();
  }
}

std::vector<std::string> viewNames(const std::string &configPath, const std::string &display)
{
  const OCIO::ConstConfigRcPtr config = colorConfig(configPath);
  std::vector<std::string> names;
  for (int i = 0; i < config->getNumViews(display.c_str()); i++) {
    names.push_back(config->getView(display.c_str(), i));
  }
  return names;
}

// Looks named "<view> - <look>" belong to one view, as in Blender.
std::vector<std::string> lookNames(const std::string &configPath, const std::string &view)
{
  const OCIO::ConstConfigRcPtr config = colorConfig(configPath);
  std::vector<std::string> general, own;
  for (int i = 0; i < config->getNumLooks(); i++) {
    const std::string name = config->getLookNameByIndex(i);
    const size_t dash = name.find(" - ");
    if (dash == std::string::npos) {
      general.push_back(name);
    }
    else if (name.substr(0, dash) == view) {
      own.push_back(name);
    }
  }
  std::vector<std::string> &names = own.empty() ? general : own;
  names.insert(names.begin(), "None");
  return names;
}

void applyView(const Settings &s, int w, int h, std::vector<vec4> &px, const std::string &configPath)
{
  const float gain = std::exp2(s.viewExposure);
  if (gain != 1) {
    for (vec4 &v : px) {
      v = vec4(vec3(v) * gain, v.w);
    }
  }
  const OCIO::ConstConfigRcPtr config = colorConfig(configPath);
  auto group = OCIO::GroupTransform::Create();
  std::string from = OCIO::ROLE_SCENE_LINEAR;
  const bool look = !s.look.empty() && s.look != "None";
  if (look) {
    const std::string to = OCIO::LookTransform::GetLooksResultColorSpace(config, config->getCurrentContext(), s.look.c_str());
    auto lt = OCIO::LookTransform::Create();
    lt->setSrc(from.c_str());
    lt->setDst(to.c_str());
    lt->setLooks(s.look.c_str());
    group->appendTransform(lt);
    from = to;
  }
  auto dvt = OCIO::DisplayViewTransform::Create();
  dvt->setSrc(from.c_str());
  dvt->setLooksBypass(look);
  dvt->setView(s.viewTransform.c_str());
  dvt->setDisplay(s.display.c_str());
  group->appendTransform(dvt);
  auto cpu = config->getProcessor(group)->getDefaultCPUProcessor();
  // The view is made for colors that are not multiplied by alpha.
  const auto clear = [](const vec4 &v) { return v.w > 0 && v.w < 1; };
  for (vec4 &v : px) {
    if (clear(v)) v = vec4(vec3(v) / v.w, v.w);
  }
  std::vector<int> rows(size_t(h + 15) / 16);
  std::iota(rows.begin(), rows.end(), 0);
  std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int i) {
    OCIO::PackedImageDesc desc(&px[size_t(i) * 16 * size_t(w)], w, std::min(16, h - i * 16), 4);
    cpu->apply(desc);
  });
  if (s.viewGamma != 1) {
    for (vec4 &v : px) {
      for (int k = 0; k < 3; k++) {
        v[k] = std::pow(std::max(v[k], 0.0f), 1 / s.viewGamma);
      }
    }
  }
  for (vec4 &v : px) {
    if (clear(v) || v.w <= 0) v = vec4(vec3(v) * v.w, v.w);
  }
}

// Compositor -----------------------------------------------------------------------------------

namespace {
struct Compositor {
  Scene &scene;
  int w, h;
  const std::vector<vec4> &render;
  using Img = std::vector<vec4>;

  Ref input(const Ref &node, const std::string &id)
  {
    for (const Ref &s : node.list("inputs")) {
      if (s.str("identifier") == id) {
        return s;
      }
    }
    return Ref();
  }
  Img constant(const Ref &sock)
  {
    const Ref d = sock ? sock.ptr("default_value") : Ref();
    vec4 v(0, 0, 0, 1);
    if (d) {
      v = sock.i("type") == 2 ? vec4(d.f("value", 0, 0), d.f("value", 0, 1), d.f("value", 0, 2), d.f("value", 1, 3)) : vec4(d.f("value"));
    }
    return Img(1, v);
  }
  Img eval(const Ref &node, const std::string &in, int depth = 0)
  {
    for (const Ref &l : scene.compositor.list("links")) {
      if (!(l.i("flag") & (1 << 4)) && l.ptr("tonode").address() == node.address() && l.ptr("tosock").str("identifier") == in && depth < 200) {
        return output(l.ptr("fromnode"), l.ptr("fromsock").str("identifier"), depth + 1);
      }
    }
    return constant(input(node, in));
  }
  static vec4 at(const Img &i, size_t k) { return i.size() == 1 ? i[0] : i[k]; }

  Img output(const Ref &n, const std::string &o, int depth)
  {
    const std::string id = n.str("idname");
    const auto inputs = n.list("inputs");
    if (n.i("flag") & (1 << 9)) {
      return inputs.empty() ? Img(1, vec4(0)) : eval(n, inputs[0].str("identifier"), depth);
    }
    if (id == "NodeReroute") {
      return eval(n, inputs[0].str("identifier"), depth);
    }
    if (id == "CompositorNodeRLayers") {
      if (o == "Image" || o == "Noisy Image") {
        return render;
      }
      if (o == "Alpha") {
        Img r(render.size());
        for (size_t i = 0; i < r.size(); i++) r[i] = vec4(render[i].w);
        return r;
      }
      scene.warn("compositor: render pass is not available: " + o);
      return Img(1, vec4(0));
    }
    if (id == "CompositorNodeImage") {
      std::string error;
      const Pixels p = n.ptr("id") ? loadImagePixels(n.ptr("id"), n.ptr("storage"), scene.frame, error) : Pixels();
      if (!p) {
        scene.warn("compositor: " + (error.empty() ? "image node without image" : error));
        return Img(1, vec4(0));
      }
      const Img src = toSceneLinear(p);
      if (p.width == w && p.height == h && o != "Alpha") {
        return src;
      }
      Img r(size_t(w) * size_t(h), vec4(0));  // Centered, not scaled.
      const int ox = (w - p.width) / 2, oy = (h - p.height) / 2;
      for (int y = 0; y < p.height; y++) {
        for (int x = 0; x < p.width; x++) {
          if (x + ox >= 0 && x + ox < w && y + oy >= 0 && y + oy < h) {
            const vec4 v = src[size_t(y) * size_t(p.width) + size_t(x)];
            r[size_t(y + oy) * size_t(w) + size_t(x + ox)] = o == "Alpha" ? vec4(v.w) : v;
          }
        }
      }
      return r;
    }
    if (id == "CompositorNodeAlphaOver") {
      const Img bg = eval(n, "Background", depth), fg = eval(n, "Foreground", depth), fac = eval(n, "Fac", depth);
      const bool straight = eval(n, "Straight Alpha", depth)[0].x != 0;
      const Ref ts = input(n, "Type");
      const int type = ts ? ts.ptr("default_value").i("value") : 0;
      Img r(size_t(w) * size_t(h));
      for (size_t i = 0; i < r.size(); i++) {
        const vec4 b = at(bg, i), f = at(fg, i);
        const float a = std::clamp(f.w, 0.0f, 1.0f), ba = std::clamp(b.w, 0.0f, 1.0f);
        const vec4 c = straight ? vec4(vec3(f) * a, a) : f;
        vec4 m = c + b * (1 - a);
        if (type == 1) m = a + ba < 1 ? c + b : c + b / ba * (1 - a);
        if (type == 2) m = a > ba ? c : c + b * (1 - (ba > 0 ? a / ba : 0));
        r[i] = glm::mix(b, m, at(fac, i).x);
      }
      return r;
    }
    if (id == "CompositorNodeExposure") {
      Img r = eval(n, "Image", depth);
      const Img e = eval(n, "Exposure", depth);
      for (size_t i = 0; i < r.size(); i++) r[i] = vec4(vec3(r[i]) * std::exp2(at(e, i).x), r[i].w);
      return r;
    }
    scene.warn("compositor node is not supported, passing the image through: " + id);
    for (const Ref &s : inputs) {
      if (s.i("type") == 2) {
        return eval(n, s.str("identifier"), depth);
      }
    }
    return Img(1, vec4(0));
  }
};
}  // namespace

std::vector<vec4> composite(Scene &scene, int w, int h, std::vector<vec4> render)
{
  if (!scene.compositor) {
    return render;
  }
  Compositor c{scene, w, h, render};
  Ref out;
  for (const Ref &n : scene.compositor.list("nodes")) {
    const std::string id = n.str("idname");
    if ((id == "NodeGroupOutput" || id == "CompositorNodeComposite") && (!out || (n.i("flag") & (1 << 6)))) {
      out = n;
    }
  }
  if (!out || out.list("inputs").empty()) {
    return render;
  }
  std::vector<vec4> r = c.eval(out, out.list("inputs")[0].str("identifier"));
  if (r.size() == 1) {
    r.assign(size_t(w) * size_t(h), r[0]);
  }
  return r;
}

}  // namespace brw
