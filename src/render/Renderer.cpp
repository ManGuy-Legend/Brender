#include "Renderer.h"

#include <algorithm>
#include <bit>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <numeric>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>

#include <glm/gtc/packing.hpp>

#include "Denoise.h"
#include "Geometry.h"
#include "History.h"
#include "Images.h"
#include "LightTree.h"
#include "cpu/CpuDevice.h"
#include "gpu/Vk.h"
#include "../../eval/Stream.h"
#include "nodes/NodeCompiler.h"
#include "nodes/Sky.h"

namespace tables {
#define CCL_NAMESPACE_BEGIN
#define CCL_NAMESPACE_END
#include "cycles_tables.inl"
}  // namespace tables

namespace brw {

using Clock = std::chrono::steady_clock;
static double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// GPU structures, matching shaders/common.slang.
struct GMaterial { uint32_t shader, params, flags, volumeShader; };
struct GLight {
  vec3 pos; uint32_t type;
  vec3 axisX; float radius;
  vec3 axisY; float sizeX;
  vec3 axisZ; float sizeY;
  vec3 strength; uint32_t flags;
  uint32_t visibility; float spotAngle, spotSmooth, spread;
  uint32_t lightSets[2], shadowSets[2];                        // Light linking.
  uint32_t material, lightGroup, pad[2];                       // Compiled material of its node tree, or NONE.
};
struct GEmitter { uint32_t index; float cdf, pdf; uint32_t group; };
struct GGroup { uint32_t first, count; float power; uint32_t pad; };
struct GVolume {
  vec3 bmin; uint32_t mat;
  vec3 bmax; uint32_t gridBase;
  ivec3 cells; uint32_t cellBase;
  float densityScale; uint32_t visibility; float voxel, step;
  ivec3 coarse; uint32_t coarseBase;  // Averages for cheaper volumes.
};
struct GGrid { vec4 toTex[3]; uint32_t tex, channels, pad[2]; };
struct GParams {
  mat4 camToWorld;
  uint32_t width, height, firstSample, sampleCount;
  float tanX, tanY, shiftX, shiftY;
  float clipStart, clipEnd, orthoX; uint32_t cameraType;
  float focus, lensRadius; uint32_t blades; float bladeRotation;
  float bladeRatio, orthoY; uint32_t seed, training;
  float noiseThreshold, exposure; uint32_t listed, medium;
  uint32_t numTris, reorder, rowBegin, rowEnd;
  vec4 cameraEnd[4];   // Camera matrix when the current time slice ends.
  float lensEnd, focusEnd, mistStart, mistDepth;
};
static_assert(sizeof(GLight) == 128 && sizeof(GVolume) == 80 && sizeof(GParams) == 256);

static constexpr uint32_t NONE = 0xffffffffu;
static constexpr uint32_t NUM_CELLS = 65536;
static constexpr int FILTER_SIZE = 1024;
static constexpr int THIN_FILM_SIZE = 512;
static constexpr uint32_t NUM_BINDINGS = 29;
static constexpr uint32_t WORLD_W = 1024, WORLD_H = 512;

static void rows(const mat4 &m, vec4 *r)
{
  for (int i = 0; i < 3; i++) {
    r[i] = vec4(m[0][i], m[1][i], m[2][i], m[3][i]);
  }
}

namespace {
// The resources of the shaders in the order of their declaration, as C++ made by Slang expects them.
struct CpuGlobals {
  struct Resource {
    const void *data = nullptr;
    size_t count = 0;
  };
  void *scene = nullptr;       // Not used, see CpuDevice::useScene.
  Resource first[16];          // Bindings 1 to 16.
  VkSampler samplers[10] = {};
  void *params = nullptr;
  Resource second[8];          // Bindings 21 to 28.
  Resource textures[2];
};

class Builder {
 public:
  Builder(Scene &s, const RenderOptions &o, int device, int begin, int end)
      : scene(s), options(o), gpu(o.validation, o.cpu, device), firstRow(begin), lastRow(end) {}
  ~Builder();
  RenderResult render();

 private:
  void stage(const char *name);
  void materials();
  void media();
  void geometry();
  void topLevel();
  Accel bottomLevel(const BlasInput &b);
  void bindScene();
  void moveTo(float begin, float end);
  void lights();
  void volumes();
  void tablesAndFilter();
  void parameters();
  void pipelines(bool bakeOnly);
  void emitters();
  ImageResult loadImage(const ImageRequest &rq);
  ImageResult uploadImage(Pixels p, const ImageRequest &rq, const std::string &path);
  void displace();
  void worldLight();
  void lookBack();
  Pass motionVectors(const std::vector<vec4> &sums);
  std::vector<Pass> readPasses(std::vector<vec4> &pixels);
  int addTexture3D(const float *data, int x, int y, int z, bool half);
  void bind(VkDescriptorSet set, uint32_t binding, const Buffer &b, VkDescriptorType type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
  void dispatch(VkCommandBuffer cmd, VkPipeline p, uint32_t x, uint32_t y, uint32_t z);
  void updateParams(VkCommandBuffer cmd);

  Scene &scene;
  const RenderOptions &options;
  Gpu gpu;
  int firstRow, lastRow;
  CpuGlobals cpuGlobals;
  std::vector<VkImageView> cpuTextures[2];
  std::string code, defines;
  bool radialTiling = false;
  uint32_t spectralTable = 0, materialIndexTable = 0;
  int worldVolume = -1;       // Compiled material whose volume fills the world.
  bool worldSampled = false;  // The world is bright in some directions only, so it is sampled like a light.
  std::vector<int> lightMaterials;  // Compiled node tree of each scene light, or -1.
  uint32_t numLamps = 0;      // Of gLights, without the world.
  bool openMedia = false, varyingMedia = false;
  bool passData = false;
  bool catcherBackground = false;
  uint32_t passStride = 0, passLight = 0, passCatcher = 0, passSums = 0, passHit = 0, passAo = 0, passAov = 0, passGroup = 0;
  Features features;
  std::vector<CompiledMaterial> compiled;
  std::vector<int> materialMap;  // Scene material to compiled material.
  std::vector<std::string> surfaceAttributes, volumeAttributes;
  std::vector<float> shaderParams;
  std::vector<vec4> ramps;
  std::map<std::tuple<uint64_t, std::string, bool, bool>, ImageResult> imageCache;
  std::vector<Image> tex2D, tex3D;
  SceneGeometry geo;
  std::vector<GTri> &tris = geo.tris;
  std::vector<Accel> blas;
  std::vector<GLight> gLights;
  std::vector<int> lampIndex;  // Scene light to gLights.
  std::vector<GEmitter> gEmitters;
  std::vector<GGroup> gGroups;
  std::vector<GVolume> gVolumes;
  std::vector<GGrid> gGrids;
  uint32_t volumeCells = 0;
  std::map<const void *, uint32_t> gridTextures;
  bool hasMedia = false;  // Meshes filled with a volume.
  Accel tlas;
  GParams params{};
  Buffer vertexBuffer, extraBuffer;
  Buffer accum, triBuffer, objects, materialBuffer, paramBuffer, lightBuffer, emitterBuffer, groupBuffer, volumeBuffer, gridBuffer, cellBuffer,
      attributes, rampBuffer, filterBuffer, lightCells, bake, uniform, instanceBuffer, cellSums, treeBuffer, activeList, aux, dummy, previewBuffer, passBuffer, worldCdf;
  std::future<void> previewing;
  VkDescriptorSetLayout setLayouts[3]{};
  VkDescriptorPool descriptorPool{};
  VkDescriptorSet sets[3]{};
  VkPipelineLayout layout{};
  VkPipeline raysPipe{};      // mainPipe with shader execution reordering.
  Buffer raysTable;
  uint32_t learnSamples = 0;  // First samples, which learn where light comes from.
  int minSamples = 0;         // Before the first noise check of adaptive sampling.
  VkPipeline convergePipe{}, listPipe{}, reopenPipe{}, averagePipe{}, hitsPipe{};
  VkPipeline worldPipe{}, displacePipe{}, mainPipe{}, learnPipe{}, cellsPipe{}, emissionPipe{}, majorantPipe{};
};
}  // namespace

ImageResult Builder::loadImage(const ImageRequest &rq)
{
  if (!rq.pixels.empty()) {  // Made by a node.
    Pixels p;
    p.width = rq.width;
    p.height = rq.height;
    p.isFloat = p.isData = true;
    p.floats.resize(rq.pixels.size() * 4);
    memcpy(p.floats.data(), rq.pixels.data(), p.floats.size() * 4);
    return uploadImage(std::move(p), rq, "");
  }
  std::string path = imageFilePath(rq.image, rq.iuser, scene.frame);
  const MovieFrame *movie = nullptr;
  if (rq.image.i("source") == 3) {
    const int number = imageUserFrame(rq.iuser, scene.frame);
    const auto it = scene.movies.find({rq.image.idCode() + rq.image.idName(), number});
    movie = it == scene.movies.end() ? nullptr : &it->second;
    path += "#" + std::to_string(number);
  }
  const auto key = std::make_tuple(rq.image.address(), path, rq.closest, rq.alphaUsed);
  if (const auto it = imageCache.find(key); it != imageCache.end()) {
    return it->second;
  }
  std::string error;
  if (rq.image.i("source") == 6) {  // UDIM tiles.
    ImageResult r;
    r.opaque = true;
    for (const Ref &t : rq.image.list("tiles")) {
      const int number = t.i("tile_number");
      Pixels p = loadImagePixels(rq.image, rq.iuser, scene.frame, error, number);
      if (!p) {
        scene.warn(error);
        continue;
      }
      const ImageResult one = uploadImage(std::move(p), rq, path);
      r.tiles.push_back(ivec2(number, one.texture));
      r.mode = one.mode;
      r.opaque &= one.opaque;
    }
    return imageCache[key] = r;
  }
  Pixels p = loadImagePixels(rq.image, rq.iuser, scene.frame, error, 1001, movie);
  if (!p) {
    scene.warn(error);
    return imageCache[key] = {};
  }
  return imageCache[key] = uploadImage(std::move(p), rq, path);
}

ImageResult Builder::uploadImage(Pixels p, const ImageRequest &rq, const std::string &path)
{
  ImageResult r;
  if (!p.isData && !p.isSrgb) {
    if (const std::string error = convertToSceneLinear(p, options.colorConfig); !error.empty()) {
      scene.warn("color space is treated as linear: " + p.colorspace + ", " + error);
    }
  }
  const size_t n = size_t(p.width) * size_t(p.height);
  const bool associate = !p.isData && p.alphaMode < 2;
  r.opaque = true;
  for (size_t i = 0; i < n && r.opaque; i++) {
    r.opaque = p.isFloat ? p.floats[i * 4 + 3] >= 1 : p.bytes[i * 4 + 3] == 255;
  }
  const VkExtent3D ext{uint32_t(p.width), uint32_t(p.height), 1};
  if (p.isFloat) {
    for (size_t i = 0; i < n; i++) {
      float *c = &p.floats[i * 4];
      const float a = c[3];
      for (int k = 0; k < 3; k++) {
        if (associate && p.alphaMode == 1 && a > 0) c[k] /= a;
        if (p.isSrgb && !p.isData) c[k] = c[k] < 0.04045f ? c[k] / 12.92f : std::pow((c[k] + 0.055f) / 1.055f, 2.4f);
        if (associate) c[k] *= a;
      }
    }
    if (associate && rq.alphaUsed && !r.opaque) {
      r.mode |= 4;
    }
    tex2D.push_back(gpu.createImage(VK_FORMAT_R32G32B32A32_SFLOAT, ext, p.floats.data(), 16));
  }
  else {
    // Blender premultiplies encoded bytes. With point sampling the division can be done right here.
    const bool straight = rq.alphaUsed && rq.closest;
    if (associate && !r.opaque) {
      for (size_t i = 0; i < n; i++) {
        uint8_t *c = &p.bytes[i * 4];
        for (int k = 0; k < 3; k++) {
          c[k] = uint8_t(straight ? (c[3] ? c[k] : 0) : (c[k] * c[3]) / 255);
        }
      }
      if (rq.alphaUsed && !straight) {
        r.mode |= 4;
      }
    }
    const bool srgb = p.isSrgb && !p.isData;
    if (srgb && !rq.closest) {
      r.mode |= 1;
    }
    tex2D.push_back(gpu.createImage(srgb && rq.closest ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, ext, p.bytes.data(), 4));
  }
  r.texture = int(tex2D.size() - 1);
  if (options.verbose) {
    double sum = 0;
    for (uint8_t b : p.bytes) sum += b;
    for (float x : p.floats) sum += double(x);
    printf("image %s mode %u opaque %d closest %d sum %.3f\n", path.c_str(), r.mode, r.opaque, rq.closest, sum);
  }
  return r;
}

void Builder::materials()
{
  std::vector<bool> used(scene.materials.size(), false);
  std::map<int, std::set<std::string>> uvs;
  for (const Object &o : scene.objects) {
    for (int s : o.slots) {
      used[size_t(s)] = true;
      if (o.shape == Shape::Mesh) uvs[s].insert(scene.meshes[size_t(o.mesh)].renderUv);
    }
  }
  for (const Volume &v : scene.volumes) {
    used[size_t(v.material)] = true;
  }
  NodeCompiler c(scene, [this](const ImageRequest &rq) { return loadImage(rq); });
  materialMap.assign(scene.materials.size(), 0);
  for (size_t i = 0; i < scene.materials.size(); i++) {
    if (used[i]) {
      c.renderUvs = uvs[int(i)];
      materialMap[i] = int(compiled.size());
      const size_t first = tex2D.size();
      compiled.push_back(c.compileMaterial(scene.materials[i]));
      if (options.verbose) {
        const CompiledMaterial &m = compiled.back();
        printf("material %s flags %u volume %d emission %g, %zu new textures\n", scene.materials[i].name.c_str(), m.flags, m.volumeShader >= 0, double(m.emissionEstimate.x), tex2D.size() - first);
      }
    }
  }
  if (compiled.empty()) {
    compiled.push_back(c.compileMaterial(scene.materials[0]));
  }
  worldSampled = c.compileWorld(scene.worldTree, scene.worldColor);
  if (CompiledMaterial m = c.compileWorldVolume(scene.worldTree); m.volumeShader >= 0) {
    worldVolume = int(compiled.size());
    compiled.push_back(m);
  }
  for (const Light &l : scene.lights) {
    lightMaterials.push_back(-1);
    if (l.tree) {
      lightMaterials.back() = int(compiled.size());
      compiled.push_back(c.compileLight(l.tree, l.name));
    }
  }
  code = c.finish(compiled);
  radialTiling = c.radialTiling;
  features = c.features;
  shaderParams = c.params;
  ramps = c.ramps;
  if (c.features.dispersion) {
    spectralTable = uint32_t(ramps.size());
    const std::vector<vec4> t = spectralColors();
    ramps.insert(ramps.end(), t.begin(), t.end());
  }
  materialIndexTable = uint32_t(ramps.size());
  ramps.resize(ramps.size() + compiled.size(), vec4(0));
  for (size_t i = 0; i < scene.materials.size(); i++) {
    if (used[i]) ramps[materialIndexTable + size_t(materialMap[i])] = vec4(float(scene.materials[i].passIndex), cryptomatteId(scene.materials[i].name), 0, 0);
  }
  surfaceAttributes = c.surfaceAttributes;
  volumeAttributes = c.volumeAttributes;
  std::vector<GMaterial> gm;
  for (const CompiledMaterial &m : compiled) {
    gm.push_back({uint32_t(m.shader), m.paramBase, m.flags, m.volumeShader < 0 ? 0xffffu : uint32_t(m.volumeShader)});
  }
  materialBuffer = gpu.upload(gm);
  paramBuffer = gpu.upload(shaderParams);
  rampBuffer = gpu.upload(ramps);
}

// Finds the meshes filled with a volume, and the one around the camera.
void Builder::media()
{
  float nearest = 1e30f;
  if (worldVolume >= 0) {
    hasMedia = true;
    varyingMedia |= compiled[size_t(worldVolume)].volumeVaries;
  }
  for (size_t oi = 0; oi < scene.objects.size(); oi++) {
    const Object &o = scene.objects[oi];
    if (o.shape != Shape::Mesh || std::none_of(o.slots.begin(), o.slots.end(), [&](int k) { return compiled[size_t(materialMap[size_t(k)])].volumeShader >= 0; })) {
      continue;
    }
    const Mesh &m = scene.meshes[size_t(o.mesh)];
    const auto material = [&](size_t t) { return size_t(materialMap[size_t(o.slots[std::min(size_t(m.triSlot[t]), o.slots.size() - 1)])]); };
    std::set<size_t> filled;
    for (size_t t = 0; t < m.tris.size(); t++) {
      if (compiled[material(t)].volumeShader >= 0) filled.insert(material(t));
    }
    if (filled.empty() || !o.visibility) {
      continue;
    }
    if (oi > 0xffff) {
      scene.warn("too many objects, the volume inside is not rendered: " + o.name);
      continue;
    }
    hasMedia = true;
    for (size_t k : filled) {
      openMedia |= (compiled[k].flags & MAT_TRANSPARENT) != 0;
      varyingMedia |= compiled[k].volumeVaries;
    }
    // Like Cycles, look straight up. The camera is inside when the first side seen faces away.
    const mat4 inv = glm::inverse(o.matrix);
    const vec3 from = vec3(inv * scene.camera.matrix[3]), dir = mat3(inv) * vec3(0, 0, 1);
    float best = 1e30f;
    uint32_t entry = NONE;
    for (size_t t = 0; t < m.tris.size(); t++) {
      const vec3 a = m.positions[m.tris[t].x], e1 = m.positions[m.tris[t].y] - a, e2 = m.positions[m.tris[t].z] - a;
      const vec3 q = glm::cross(dir, e2);
      const float det = glm::dot(e1, q);
      if (std::abs(det) < 1e-20f) continue;
      const vec3 s = from - a, r = glm::cross(s, e1);
      const float u = glm::dot(s, q) / det, v = glm::dot(dir, r) / det, d = glm::dot(e2, r) / det;
      if (u < 0 || v < 0 || u + v > 1 || d <= 0 || d >= best) continue;
      best = d;
      // A negative determinant means that the ray leaves the mesh here.
      entry = det * (glm::determinant(mat3(o.matrix)) < 0 ? -1.0f : 1.0f) < 0 && compiled[material(t)].volumeShader >= 0 ? uint32_t(oi) << 16 | uint32_t(material(t)) : NONE;
    }
    if (entry != NONE && best < nearest) {
      nearest = best;
      params.medium = entry;
    }
  }
}

void Builder::geometry()
{
  SceneGeometry::Input in;
  in.materialMap = &materialMap;
  in.attributes = &surfaceAttributes;
  for (const CompiledMaterial &m : compiled) {
    in.transparent.push_back((m.flags & MAT_TRANSPARENT) != 0);
    in.emissive.push_back((m.flags & MAT_EMISSIVE) != 0);
  }
  geo.build(scene, in);
  attributes = gpu.upload(geo.attributes);
  objects = gpu.upload(geo.objects);
  extraBuffer = gpu.upload(geo.extra);
  instanceBuffer = gpu.upload(geo.instances);
  vertexBuffer = gpu.upload(geo.vertices);
  for (const BlasInput &b : geo.blas) {
    blas.push_back(bottomLevel(b));
  }
  if (!geo.moves) {
    gpu.destroy(vertexBuffer);
    geo.vertices = {};
  }
  geo.attributes = {};
  topLevel();
}

Accel Builder::bottomLevel(const BlasInput &b)
{
  std::vector<AccelGeometry> g;
  for (int k = 0; k < 2; k++) {
    // The first geometry of triangles always holds the opaque ones, boxes are all in one.
    if (b.count[k] || (!b.boxes && k == 0)) {
      g.push_back({vertexBuffer.address + VkDeviceAddress(b.first[k]) * 36, b.count[k], k == 0, b.boxes, tris.data() + b.first[k]});
    }
  }
  return gpu.buildBlas(g);
}

void Builder::topLevel()
{
  std::vector<VkAccelerationStructureInstanceKHR> ti(geo.tlas.size());
  for (size_t i = 0; i < ti.size(); i++) {
    const TlasInstance &t = geo.tlas[i];
    VkAccelerationStructureInstanceKHR x{};
    if (t.object < 0) {
      x.transform.matrix[0][0] = x.transform.matrix[1][1] = x.transform.matrix[2][2] = 1;
    }
    else {
      memcpy(&x.transform, geo.objects[size_t(t.object)].toWorld, sizeof(x.transform));
    }
    x.instanceCustomIndex = uint32_t(i);
    x.mask = t.mask & 0xff;
    x.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    x.accelerationStructureReference = blas[t.blas].address;
    ti[i] = x;
  }
  if (tlas.handle) {
    gpu.destroy(tlas);
  }
  tlas = gpu.buildTlas(ti);
}

// Shows the scene while the shutter is open from time `begin` to `end`. The camera moves on in between.
void Builder::moveTo(float begin, float end)
{
  const Camera &c = scene.camera;
  if (!c.motion.empty()) {
    const auto lens = [&](float t) {
      const float x = t * float(c.motionLens.size() - 1);
      const size_t i = std::min(size_t(x), c.motionLens.size() - 2);
      return glm::mix(c.motionLens[i], c.motionLens[i + 1], x - float(i));
    };
    params.camToWorld = interpolateMatrix(c.motion, begin);
    const mat4 e = interpolateMatrix(c.motion, end);
    for (int i = 0; i < 4; i++) {
      params.camToWorld[i] = i < 3 ? vec4(glm::normalize(vec3(params.camToWorld[i])), 0) : params.camToWorld[i];
      params.cameraEnd[i] = i < 3 ? vec4(glm::normalize(vec3(e[i])), 0) : e[i];
    }
    params.focus = lens(begin).y;
    params.focusEnd = lens(end).y;
    params.lensEnd = c.lens / lens((begin + end) * 0.5f).x;
  }
  if (scene.times < 2 || !geo.moveTo((begin + end) * 0.5f)) {
    return;
  }
  gpu.write(objects, geo.objects.data(), geo.objects.size() * sizeof(GObject));
  bool deforms = false;
  for (const BlasInput &b : geo.blas) deforms |= b.deforms;
  if (deforms) {
    for (size_t i = 0; i < blas.size(); i++) {
      const BlasInput &b = geo.blas[i];
      if (!b.deforms) continue;
      const uint32_t first = b.count[0] ? b.first[0] : b.first[1], n = b.count[0] + b.count[1];
      gpu.write(vertexBuffer, &geo.vertices[size_t(first) * 9], size_t(n) * 36, VkDeviceSize(first) * 36);
      gpu.write(triBuffer, &tris[first], size_t(n) * sizeof(GTri), VkDeviceSize(first) * sizeof(GTri));
      gpu.destroy(blas[i]);
      blas[i] = bottomLevel(b);
    }
  }
  topLevel();
  bindScene();
}

void Builder::lights()
{
  const float pi = 3.14159265358979f;
  for (const Light &l : scene.lights) {
    lampIndex.push_back(-1);
    GLight g{};
    const vec3 X = vec3(l.matrix[0]), Y = vec3(l.matrix[1]), Z = vec3(l.matrix[2]);
    g.pos = vec3(l.matrix[3]);
    g.axisX = glm::normalize(X);
    g.axisY = glm::normalize(Y);
    g.axisZ = glm::normalize(Z);
    g.visibility = l.visibility & ~uint32_t(VIS_CAMERA);
    g.flags = (l.castShadow ? 2u : 0u) | (l.useMis ? 4u : 0u);
    g.strength = l.strength;
    g.spread = pi;
    g.material = NONE;
    g.lightGroup = uint32_t(l.lightGroup);
    memcpy(g.lightSets, &l.lightSets[1], 8);
    memcpy(g.shadowSets, &l.lightSets[3], 8);
    if (l.type == 0 || l.type == 2) {
      g.type = l.type == 2 ? 2 : 0;
      const float r = l.radius;
      float intensity = l.normalize ? (r > 0 ? 1 / (4 * pi * r * r) : 0.25f) / pi : 1 / pi;
      g.radius = r;
      if (r < 1e-3f) {  // Point sources become tiny disks with the same intensity.
        g.radius = 1e-3f;
        intensity *= (r > 0 ? r * r : 1 / pi) / (g.radius * g.radius);
        g.flags &= ~4u;
      }
      else if (!l.softFalloff) {
        g.flags |= 1;
      }
      g.strength *= intensity;
      if (l.type == 2) {
        const float c = std::cos(l.spotAngle * 0.5f);
        g.spotAngle = c;
        g.spotSmooth = (1 - c) * l.spotBlend;
        // Directions are divided by these before the cone test.
        g.sizeX = glm::length(X) / glm::length(Z);
        g.sizeY = glm::length(Y) / glm::length(Z);
      }
    }
    else if (l.type == 1) {
      g.type = 1;
      const float h = l.sunAngle * 0.5f;
      g.radius = h;
      g.spotAngle = std::cos(h);
      if (l.normalize && h > 0) {
        g.strength /= pi * std::sin(h) * std::sin(h);
      }
      if (h <= 0) {
        g.flags &= ~4u;
      }
    }
    else {
      g.type = 3;
      g.sizeX = l.sizeX * glm::length(X);
      g.sizeY = l.sizeY * glm::length(Y);
      const float a = g.sizeX * g.sizeY * (l.ellipse ? pi / 4 : 1);
      if (!(a > 0)) {
        continue;
      }
      // Emitted radiance, so a spread of 180 degrees gives a Lambertian source.
      g.strength /= (l.normalize ? a : 1.0f) * (l.spread >= pi - 1e-3f ? pi : pi);
      g.spread = l.spread;
      g.flags |= l.ellipse ? 8u : 0u;
    }
    if (const int m = lightMaterials[size_t(&l - scene.lights.data())]; m >= 0) {
      g.material = uint32_t(m);
    }
    lampIndex.back() = int(gLights.size());
    gLights.push_back(g);
  }
  numLamps = uint32_t(gLights.size());
  if (worldSampled) {
    GLight g{};
    g.type = 4;
    g.visibility = VIS_ALL & ~uint32_t(VIS_CAMERA);
    g.flags = 2;
    g.material = NONE;
    g.lightGroup = uint32_t(scene.worldLightGroup);
    g.lightSets[0] = g.lightSets[1] = g.shadowSets[0] = g.shadowSets[1] = NONE;
    gLights.push_back(g);
  }
  lightBuffer = gpu.upload(gLights);

  std::vector<TreeMaterial> tm;
  for (size_t i = 0; i < scene.materials.size(); i++) {
    const vec3 e = glm::abs(compiled[size_t(materialMap[i])].emissionEstimate);
    const float m = std::max({e.x, e.y, e.z});
    const int method = scene.materials[i].emissionSampling;
    tm.push_back({(e.x + e.y + e.z) / 3, m <= 0 ? 0 : method == 1 ? (m > 0.5f ? 4 : 0) : method});
  }
  treeBuffer = gpu.upload(buildLightTree(scene, tm, lampIndex, numLamps));
}

int Builder::addTexture3D(const float *data, int x, int y, int z, bool half)
{
  const size_t n = size_t(x) * size_t(y) * size_t(z);
  const VkExtent3D ext{uint32_t(x), uint32_t(y), uint32_t(z)};
  if (half) {
    std::vector<uint16_t> h(n);
    for (size_t i = 0; i < n; i++) {
      h[i] = uint16_t(glm::packHalf1x16(std::min(data[i], 65504.0f)));
    }
    tex3D.push_back(gpu.createImage(VK_FORMAT_R16_SFLOAT, ext, h.data(), 2));
  }
  else {
    tex3D.push_back(gpu.createImage(VK_FORMAT_R32_SFLOAT, ext, data, 4));
  }
  return int(tex3D.size() - 1);
}

void Builder::tablesAndFilter()
{
  using namespace tables;
  addTexture3D(table_ggx_E, 32, 32, 1, false);
  addTexture3D(table_ggx_Eavg, 32, 1, 1, false);
  addTexture3D(table_ggx_glass_E, 32, 32, 32, false);
  addTexture3D(table_ggx_glass_Eavg, 32, 32, 1, false);
  addTexture3D(table_ggx_glass_inv_E, 32, 32, 32, false);
  addTexture3D(table_ggx_glass_inv_Eavg, 32, 32, 1, false);
  addTexture3D(table_sheen_ltc, 32, 32, 1, false);
  addTexture3D(table_sheen_ltc + 1024, 32, 32, 1, false);
  addTexture3D(table_sheen_ltc + 2048, 32, 32, 1, false);
  addTexture3D(table_ggx_gen_schlick_ior_s, 32, 32, 32, false);
  addTexture3D(table_ggx_gen_schlick_s, 32, 32, 32, false);
  // Spectral sensitivities for thin films in Rec.709, real then imaginary parts. See compute_thin_film_table() in Cycles.
  std::vector<float> film(size_t(THIN_FILM_SIZE) * 6);
  const mat3 toRgb(3.2404542f, -0.9692660f, 0.0556434f, -1.5371385f, 1.8760108f, -0.2040259f, -0.4985314f, 0.0415560f, 1.0572252f);
  vec3 scale(1);
  for (size_t i = 0; i < size_t(THIN_FILM_SIZE); i++) {
    const float *t = table_thin_film_cmf[i];
    const vec3 re = toRgb * vec3(t[0], t[1], t[2]), im = toRgb * vec3(t[3], t[4], t[5]);
    if (i == 0) scale = 1.0f / re;
    for (int k = 0; k < 3; k++) {
      film[i + size_t(k * THIN_FILM_SIZE)] = re[k] * scale[k];
      film[i + size_t((k + 3) * THIN_FILM_SIZE)] = im[k] * scale[k];
    }
  }
  addTexture3D(film.data(), THIN_FILM_SIZE, 6, 1, false);

  // Inverse cumulative distribution of the pixel filter, in pixels.
  const Settings &s = scene.settings;
  const float width = s.filterType == 0 ? 1.0f : s.filterWidth;
  const auto f = [&](double x) {  // x in [-1, 1] across the whole support.
    if (s.filterType == 0) return 1.0;
    if (s.filterType == 1) {
      const double v = 2.0 * x * 3.0 / 2.0 * 2.0 / 2.0;
      return std::exp(-2.0 * v * v / 2.0);
    }
    const double v = 2 * M_PI * (x * 0.5 + 0.5);
    return 0.35875 - 0.48829 * std::cos(v) + 0.14128 * std::cos(2 * v) - 0.01168 * std::cos(3 * v);
  };
  const int n = 1 << 16;
  std::vector<double> cdf(size_t(n) + 1, 0);
  for (int i = 0; i < n; i++) {
    cdf[size_t(i) + 1] = cdf[size_t(i)] + std::max(f((i + 0.5) / n * 2 - 1), 0.0);
  }
  std::vector<float> table(FILTER_SIZE);
  size_t k = 0;
  const double extent = s.filterType == 0 ? 0.5 : width;
  for (int i = 0; i < FILTER_SIZE; i++) {
    const double target = double(i) / (FILTER_SIZE - 1) * cdf.back();
    while (k + 1 < size_t(n) && cdf[k + 1] < target) k++;
    const double t = (target - cdf[k]) / std::max(cdf[k + 1] - cdf[k], 1e-300);
    table[size_t(i)] = float(((double(k) + std::clamp(t, 0.0, 1.0)) / n * 2 - 1) * extent);
  }
  filterBuffer = gpu.upload(table);
}

void Builder::volumes()
{
  for (const Volume &v : scene.volumes) {
    const CompiledMaterial &m = compiled[size_t(materialMap[size_t(v.material)])];
    if (m.volumeShader < 0) {
      continue;
    }
    GVolume g{};
    g.bmin = v.boundsMin;
    g.bmax = v.boundsMax;
    g.mat = uint32_t(materialMap[size_t(v.material)]);
    g.gridBase = uint32_t(gGrids.size());
    g.densityScale = v.densityScale;
    g.visibility = v.visibility;
    g.voxel = 1e30f;
    for (const std::string &name : volumeAttributes) {
      GGrid gg{};
      gg.tex = NONE;
      for (const VolumeGrid &grid : v.grids) {
        g.voxel = std::min(g.voxel, glm::length(vec3(grid.indexToWorld[0])));
        if (grid.name == name) {
          // One texture per channel, one after another. Copies of a volume share them.
          const auto [it, fresh] = gridTextures.try_emplace(grid.data.get(), uint32_t(tex3D.size()));
          gg.tex = it->second;
          gg.channels = uint32_t(grid.channels);
          for (int c = 0; fresh && c < grid.channels; c++) {
            std::vector<float> one;
            const float *data = grid.data->data();
            if (grid.channels > 1) {
              one.resize(grid.data->size() / size_t(grid.channels));
              for (size_t i = 0; i < one.size(); i++) one[i] = data[i * size_t(grid.channels) + size_t(c)];
              data = one.data();
            }
            addTexture3D(data, grid.size.x, grid.size.y, grid.size.z, true);
          }
          mat4 t = glm::inverse(grid.indexToWorld);
          mat4 scale(1.0f);
          for (int k = 0; k < 3; k++) {
            scale[k][k] = 1.0f / float(grid.size[k]);
            scale[3][k] = 0.5f / float(grid.size[k]);
          }
          rows(scale * t, gg.toTex);
        }
      }
      gGrids.push_back(gg);
    }
    if (!(g.voxel < 1e29f)) {
      continue;
    }
    const vec3 size = g.bmax - g.bmin;
    for (int k = 0; k < 3; k++) {
      g.cells[k] = std::clamp(int(std::ceil(size[k] / (g.voxel * 8))), 1, 128);
    }
    g.cellBase = volumeCells;
    volumeCells += uint32_t(g.cells.x * g.cells.y * g.cells.z);
    gVolumes.push_back(g);
  }
  if (scene.settings.cheapVolumes) {
    for (GVolume &g : gVolumes) {
      const vec3 size = g.bmax - g.bmin;
      const float longest = std::max({size.x, size.y, size.z});
      g.step = std::max(g.voxel * 3, longest / 96);
      for (int k = 0; k < 3; k++) {
        g.coarse[k] = std::clamp(int(std::ceil(size[k] / g.step)), 1, 96);
      }
      g.coarseBase = volumeCells;
      volumeCells += uint32_t(g.coarse.x * g.coarse.y * g.coarse.z) * 2;
    }
  }
  volumeBuffer = gpu.upload(gVolumes);
  gridBuffer = gpu.upload(gGrids);
  cellBuffer = gpu.createBuffer(VkDeviceSize(volumeCells) * 8);
}

void Builder::parameters()
{
  const Settings &s = scene.settings;
  const Camera &c = scene.camera;
  params.camToWorld = c.matrix;
  for (int i = 0; i < 3; i++) {
    params.camToWorld[i] = vec4(glm::normalize(vec3(c.matrix[i])), 0);
  }
  params.width = uint32_t(std::max(s.width * s.percentage / 100, 1));
  params.height = uint32_t(std::max(s.height * s.percentage / 100, 1));
  // Include a halo for the adaptive sampler's 3x3 neighbourhood. All pixel
  // coordinates, random sequences and camera rays stay in full-frame space.
  params.rowBegin = std::max(0, firstRow - int(s.adaptive));
  params.rowEnd = std::min(int(params.height), lastRow + int(s.adaptive));
  const float ycor = s.pixelAspectY / s.pixelAspectX;
  const float w = float(params.width), h = float(params.height) * ycor;
  const bool horizontal = c.sensorFit == 1 || (c.sensorFit == 0 && w >= h);
  const float sensor = c.sensorFit == 2 ? c.sensorY : c.sensorX;
  const float viewfac = horizontal ? w : h;
  const float size = c.type == 1 ? c.orthoScale : sensor / c.lens;
  params.tanX = params.orthoX = size * w / viewfac * 0.5f;
  params.tanY = params.orthoY = size * h / viewfac * 0.5f;
  params.shiftX = c.shiftX * size;
  params.shiftY = c.shiftY * size;
  params.clipStart = c.clipStart;
  params.clipEnd = c.clipEnd;
  params.cameraType = uint32_t(c.type);
  params.focus = c.focusDistance;
  params.lensRadius = c.dof ? c.lens * 1e-3f / (2 * c.fstop) : 0;
  params.blades = uint32_t(c.blades);
  params.bladeRotation = c.bladeRotation;
  params.bladeRatio = c.apertureRatio > 0 ? c.apertureRatio : 1;
  params.seed = uint32_t(s.seed);
  if (options.history) {
    params.seed ^= uint32_t(scene.frame) * 0x9e3779b9u;  // The same noise in every frame would look like detail to the denoiser.
  }
  params.numTris = uint32_t(tris.size());
  params.lensEnd = 1;
  params.focusEnd = params.focus;
  for (int i = 0; i < 4; i++) params.cameraEnd[i] = params.camToWorld[i];
}

void Builder::pipelines(bool bakeOnly)
{
  const Settings &s = scene.settings;
  auto def = [&](const char *n, const std::string &v) { defines += std::string("#define ") + n + " " + v + "\n"; };
  auto flag = [&](const char *n, bool v) { def(n, v ? "1" : "0"); };
  auto num = [&](const char *n, float v) {
    char b[64];
    snprintf(b, sizeof(b), "%.9g", v);
    std::string t = b;
    if (t.find_first_of(".en") == std::string::npos) t += ".0";
    def(n, t);
  };
  flag("HAS_OREN_NAYAR", features.orenNayar);
  flag("HAS_TRANSLUCENT", features.translucent);
  flag("HAS_ANISO", features.aniso);
  flag("HAS_GLASS", features.glass);
  flag("HAS_COAT", features.coat);
  flag("HAS_SHEEN", features.sheen);
  flag("HAS_SSS", features.sss);
  flag("HAS_EXTRA", features.extra);
  flag("HAS_THIN_FILM", features.thinFilm);
  flag("HAS_CONDUCTOR", features.conductor);
  flag("HAS_DISPERSION", features.dispersion);
  flag("HAS_HOLDOUT", features.holdout || geo.hasHoldout);
  flag("HAS_PORTAL", features.portal);
  flag("HAS_BURLEY", features.burley);
  flag("HAS_PHASES", features.phases);
  flag("HAS_TILES", features.tiles);
  def("SPECTRAL_TABLE", std::to_string(spectralTable));
  flag("HAS_ALPHA", features.alpha);
  flag("HAS_ALPHA_SHADING", features.alphaShading);
  flag("HAS_INSTANCES", geo.instances.size() > 1 || geo.hasLocal);
  flag("HAS_POINTS", geo.hasSpheres);
  flag("HAS_CURVES", geo.hasCurves);
  flag("HAS_CAMERA_MOTION", !scene.camera.motion.empty() && !scene.vectors);
  flag("HAS_MEDIA", hasMedia);
  flag("HAS_DOF", params.lensRadius > 0);
  flag("FILM_TRANSPARENT", s.filmTransparent);
  def("NUM_VOLUMES", std::to_string(gVolumes.size()));
  def("NUM_GROUPS", std::to_string(gGroups.size()));
  flag("CHEAP_VOLUMES", s.cheapVolumes && !gVolumes.empty());
  def("NUM_FORWARD_LIGHTS", std::to_string(numLamps));
  flag("HAS_WORLD_LIGHT", worldSampled && !bakeOnly);
  def("WORLD_W", std::to_string(WORLD_W));
  def("WORLD_H", std::to_string(WORLD_H));
  flag("HAS_WORLD_VOLUME", worldVolume >= 0);
  def("WORLD_VOLUME", std::to_string(std::max(worldVolume, 0)));
  flag("HAS_VARYING_MEDIA", varyingMedia);
  flag("HAS_OPEN_MEDIA", openMedia);
  flag("HAS_LIGHT_TREES", std::any_of(lightMaterials.begin(), lightMaterials.end(), [](int m) { return m >= 0; }));
  flag("HAS_LIGHT_LINKING", geo.hasLightLinking);
  flag("HAS_SHADOW_CATCHER", passCatcher > 0);
  flag("CATCHER_BACKGROUND", catcherBackground);
  flag("PASS_DATA", passData);
  flag("PASS_LIGHT", passLight > 0);
  def("PASS_STRIDE", std::to_string(passStride));
  def("PASS_SUMS", std::to_string(passSums));
  flag("PASS_HIT", passHit > 0);
  def("PASS_HIT_AT", std::to_string(passHit));
  flag("PASS_AO", passAo > 0);
  def("PASS_AO_AT", std::to_string(passAo));
  num("AO_DISTANCE", scene.aoDistance);
  num("AO_FACTOR", scene.aoFactor);
  def("AO_BOUNCES", std::to_string(s.fastGi == 1 && scene.aoFactor != 0 ? s.fastGiBounces : 0));
  flag("AO_ADD", s.fastGi == 2 && scene.aoFactor != 0);
  def("NUM_AOVS", std::to_string(scene.aovs.size()));
  def("PASS_AOV_AT", std::to_string(passAov));
  def("NUM_LIGHT_GROUPS", std::to_string(scene.lightGroups.size()));
  def("PASS_GROUP_AT", std::to_string(passGroup));
  def("WORLD_LIGHT_GROUP", std::to_string(uint32_t(scene.worldLightGroup)) + "u");
  int volumeGroup = scene.volumes.empty() ? -1 : scene.volumes[0].lightGroup;
  for (const Volume &v : scene.volumes) {
    if (v.lightGroup != volumeGroup && !bakeOnly) scene.warn("volumes in different light groups are all put into the first one");
  }
  def("VOLUME_LIGHT_GROUP", std::to_string(uint32_t(volumeGroup)) + "u");
  def("PASS_CRYPTO", std::to_string(scene.cryptomatte));
  def("CRYPTO_DEPTH", std::to_string(scene.cryptomatteDepth));
  def("MATERIAL_CRYPTO(m)", "gRamps[" + std::to_string(materialIndexTable) + " + (m)].y");
  flag("TRANSPARENT_GLASS", s.filmTransparent && s.transparentGlass >= 0);
  num("TRANSPARENT_GLASS_ALPHA", s.transparentGlass * s.transparentGlass + 1e-6f);
  def("PASS_LIGHT_AT", std::to_string(passLight));
  def("PASS_CATCHER", std::to_string(passCatcher));
  num("MIST_FALLOFF", scene.mistType == 0 ? 2.0f : scene.mistType == 1 ? 1.0f : 0.5f);
  def("MATERIAL_INDEX(m)", "gRamps[" + std::to_string(materialIndexTable) + " + (m)].x");
  const Camera &cam = scene.camera;
  def("PANORAMA", std::to_string(cam.type == 2 ? cam.panorama : -1));
  if (cam.type == 2) {
    const auto vec = [&](const char *n, std::initializer_list<float> v) {
      std::string t = "float" + std::to_string(v.size()) + "(";
      for (float x : v) {
        char b[64];
        snprintf(b, sizeof(b), "%s%.9g", t.back() == '(' ? "" : ", ", x);
        t += b;
      }
      def(n, t + ")");
    };
    const float hw = float(params.width), hh = float(params.height) * s.pixelAspectY / s.pixelAspectX;
    const bool horizontal = cam.sensorFit == 1 || (cam.sensorFit == 0 && hw > hh);
    const float size = cam.sensorFit == 2 ? cam.sensorY : cam.sensorX;
    num("PANO_FOV", cam.fisheyeFov);
    num("PANO_LENS", cam.fisheyeLens);
    num("PANO_BIAS", cam.polynomial[0]);
    vec("PANO_POLYNOMIAL", {cam.polynomial[1], cam.polynomial[2], cam.polynomial[3], cam.polynomial[4]});
    vec("PANO_SENSOR", {horizontal ? size : size * hw / hh, horizontal ? size * hh / hw : size});
    if (cam.panorama == 0) {
      vec("PANO_RANGE", {cam.longitude[0] - cam.longitude[1], -cam.longitude[0], cam.latitude[0] - cam.latitude[1], -cam.latitude[0] + 1.57079633f});
    }
    else {
      vec("PANO_RANGE", {-cam.cylinder[0], -cam.cylinder[1], cam.cylinder[2] / cam.cylinderRadius, cam.cylinder[3] / cam.cylinderRadius});
    }
  }
  def("NUM_CELLS", std::to_string(NUM_CELLS));
  num("CELL_SCALE", 0.05f);
  def("FILTER_SIZE", std::to_string(FILTER_SIZE));
  def("MAX_ITERATIONS", std::to_string(s.maxBounces * 2 + s.transparentBounces + (openMedia ? 80 : 16)));
  def("MAX_TRANSPARENT", std::to_string(s.transparentBounces));
  def("MAX_BOUNCES", std::to_string(s.maxBounces));
  def("MAX_DIFFUSE", std::to_string(s.diffuseBounces));
  def("MAX_GLOSSY", std::to_string(s.glossyBounces));
  def("MAX_TRANSMISSION", std::to_string(s.transmissionBounces));
  def("MAX_VOLUME", std::to_string(s.volumeBounces));
  def("MIN_BOUNCES", std::to_string(s.minBounces + 1));
  num("CLAMP_DIRECT", s.clampDirect);
  num("CLAMP_INDIRECT", s.clampIndirect);
  num("FILTER_GLOSSY", s.blurGlossy > 0 ? 1 / s.blurGlossy : 0);
  def("CAUSTICS_REFLECTIVE", s.causticsReflective ? "true" : "false");
  def("CAUSTICS_REFRACTIVE", s.causticsRefractive ? "true" : "false");
  num("LIGHT_THRESHOLD_VALUE", 0.01f);
  flag("LIGHT_THRESHOLD", true);
  flag("CYCLES_LOSS", options.matchLoss);
  flag("ADAPTIVE", s.adaptive);
  flag("DENOISE", aux.buffer != VK_NULL_HANDLE);
  flag("TEMPORAL", options.history != nullptr);
  learnSamples = uint32_t(std::max(options.trainingSamples, options.matchLoss && !gLights.empty() ? 16 : 0));

  const std::string gen = defines + options.define + (gpu.cpu ? "#define CPU 1\n" : "#define CPU 0\n") + "#include \"common.slang\"\n" + (gpu.cpu ? "#include \"cpu.slang\"\n" : "") + "#include \"bsdf.slang\"\n#include \"closures.slang\"\n#include \"nodes.slang\"\n#include \"textures.slang\"\n" + (radialTiling ? "#include \"radial_tiling.slang\"\n" : "") + code + "#include \"trace.slang\"\n";
  // Shader execution reordering needs a ray generation shader, which has the code of csMain.
  std::vector<ShaderBlob> rays;
  const auto t0 = Clock::now();
  if (!bakeOnly && gpu.hasReorder && options.reorder) {
    uint32_t shaders = 1;
    for (const CompiledMaterial &m : compiled) shaders = std::max(shaders, uint32_t(m.shader) + 2);
    rays = compileSlang(options.shaderDir, "pathtrace.slang", "#define SER 1\n#define SER_BITS " + std::to_string(std::bit_width(shaders - 1)) + "\n" + gen, {"rgMain"});
  }
  const auto blobs = compileSlang(options.shaderDir, "pathtrace.slang", gen, bakeOnly ? std::vector<std::string>{"csEmission", "csDisplace", "csWorld"} : std::vector<std::string>{"csMain", "csCells", "csMajorant", "csMainLearn", "csConverge", "csList", "csReopen", "csVolumeAverage", "csHits"}, gpu.cpu != nullptr);
  if (options.verbose) {
    printf("  Slang %.1f s\n", since(t0));
  }

  if (gpu.cpu) {
    const auto t = Clock::now();
    static const char *const names[] = {"csEmission", "csDisplace", "csWorld", "csMain", "csCells", "csMajorant", "csMainLearn", "csConverge", "csList", "csReopen", "csVolumeAverage", "csHits"};
    const std::vector<std::string> entries(names + (bakeOnly ? 0 : 3), names + (bakeOnly ? 3 : 12));
    gpu.cpu->compile(blobs[0].cpp, entries, blobs[0].cache);
    // A pipeline is the name of its function.
    VkPipeline *const pipes[] = {&emissionPipe, &displacePipe, &worldPipe, &mainPipe, &cellsPipe, &majorantPipe, &learnPipe, &convergePipe, &listPipe, &reopenPipe, &averagePipe, &hitsPipe};
    for (int i = bakeOnly ? 0 : 3; i < (bakeOnly ? 3 : 12); i++) {
      *pipes[i] = reinterpret_cast<VkPipeline>(const_cast<char *>(names[i]));
    }
    if (bakeOnly && std::none_of(compiled.begin(), compiled.end(), [](const CompiledMaterial &m) { return m.displaces; })) displacePipe = VK_NULL_HANDLE;
    if (bakeOnly && !worldSampled) worldPipe = VK_NULL_HANDLE;
    if (!cpuGlobals.samplers[0]) {
      const VkSamplerAddressMode modes[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT};
      for (int i = 0; i < 8; i++) cpuGlobals.samplers[i] = gpu.createSampler(i & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST, modes[i / 2]);
      cpuGlobals.samplers[8] = gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
      cpuGlobals.samplers[9] = gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
      for (int k = 0; k < 2; k++) {
        for (const Image &i : k ? tex3D : tex2D) cpuTextures[k].push_back(i.view);
        cpuGlobals.textures[k] = {cpuTextures[k].data(), cpuTextures[k].size()};
      }
    }
    if (options.verbose) {
      printf("  Clang %.1f s\n", since(t));
    }
    return;
  }

  if (!layout) {
    std::vector<VkDescriptorSetLayoutBinding> b;
    const VkSampler wrapSamplers[8] = {
        gpu.createSampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_REPEAT), gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT),
        gpu.createSampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT), gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT),
        gpu.createSampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE), gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE),
        gpu.createSampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_REPEAT), gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT)};
    const VkSampler lutSampler = gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    const VkSampler volSampler = gpu.createSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    for (uint32_t i = 0; i < NUM_BINDINGS; i++) {
      VkDescriptorSetLayoutBinding x{i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr};
      if (i == 0) x.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
      if (i == 17) { x.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; x.descriptorCount = 8; x.pImmutableSamplers = wrapSamplers; }
      if (i == 18) { x.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; x.pImmutableSamplers = &lutSampler; }
      if (i == 19) { x.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; x.pImmutableSamplers = &volSampler; }
      if (i == 20) x.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      b.push_back(x);
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = uint32_t(b.size());
    li.pBindings = b.data();
    vkCheck(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &setLayouts[0]), "descriptor layout");
    for (int k = 0; k < 2; k++) {
      const VkDescriptorSetLayoutBinding x{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, uint32_t(std::max<size_t>((k ? tex3D : tex2D).size(), 1)), VK_SHADER_STAGE_ALL, nullptr};
      const VkDescriptorBindingFlags f = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
      VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
      fi.bindingCount = 1;
      fi.pBindingFlags = &f;
      li.pNext = &fi;
      li.bindingCount = 1;
      li.pBindings = &x;
      vkCheck(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &setLayouts[1 + k]), "descriptor layout");
    }
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 3;
    pl.pSetLayouts = setLayouts;
    vkCheck(vkCreatePipelineLayout(gpu.device, &pl, nullptr, &layout), "pipeline layout");
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_SAMPLER, 16},
                                          {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, uint32_t(tex2D.size() + tex3D.size() + 2)}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 3;
    dp.poolSizeCount = 5;
    dp.pPoolSizes = sizes;
    vkCheck(vkCreateDescriptorPool(gpu.device, &dp, nullptr, &descriptorPool), "descriptor pool");
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = descriptorPool;
    da.descriptorSetCount = 3;
    da.pSetLayouts = setLayouts;
    vkCheck(vkAllocateDescriptorSets(gpu.device, &da, sets), "descriptor sets");
    for (int k = 0; k < 2; k++) {
      std::vector<VkDescriptorImageInfo> im;
      for (const Image &i : k ? tex3D : tex2D) {
        im.push_back({VK_NULL_HANDLE, i.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
      }
      if (!im.empty()) {
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = sets[1 + k];
        wr.descriptorCount = uint32_t(im.size());
        wr.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        wr.pImageInfo = im.data();
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
      }
    }
  }

  auto make = [&](const ShaderBlob &blob) {
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm.codeSize = blob.spirv.size() * 4;
    sm.pCode = blob.spirv.data();
    VkShaderModule mod;
    vkCheck(vkCreateShaderModule(gpu.device, &sm, nullptr, &mod), "shader module");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.layout = layout;
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = mod;
    ci.stage.pName = blob.entry.c_str();
    VkPipeline p;
    const auto t = Clock::now();
    vkCheck(vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p), "compute pipeline");
    if (options.verbose) {
      printf("  pipeline %s %.1f s, %zu KB\n", blob.entry.c_str(), since(t), blob.spirv.size() / 256);
    }
    vkDestroyShaderModule(gpu.device, mod, nullptr);
    return p;
  };
  if (bakeOnly) {
    emissionPipe = make(blobs[0]);
    if (std::any_of(compiled.begin(), compiled.end(), [](const CompiledMaterial &m) { return m.displaces; })) {
      displacePipe = make(blobs[1]);
    }
    if (worldSampled) {
      worldPipe = make(blobs[2]);
    }
    return;
  }
  if (!rays.empty()) {
    const auto t = Clock::now();
    raysPipe = gpu.rayPipeline(rays[0], layout, raysTable);
    if (options.verbose) printf("  pipeline %s %.1f s, %zu KB\n", rays[0].entry.c_str(), since(t), rays[0].spirv.size() / 256);
  }
  mainPipe = make(blobs[0]);
  cellsPipe = make(blobs[1]);
  majorantPipe = make(blobs[2]);
  learnPipe = make(blobs[3]);
  convergePipe = make(blobs[4]);
  listPipe = make(blobs[5]);
  reopenPipe = make(blobs[6]);
  averagePipe = make(blobs[7]);
  hitsPipe = make(blobs[8]);
}

void Builder::bind(VkDescriptorSet set, uint32_t binding, const Buffer &b, VkDescriptorType type)
{
  if (gpu.cpu) {
    // The shaders only ask for the number of elements of the baked colors.
    const CpuGlobals::Resource r{b.mapped, binding == 16 ? size_t(b.size) / 16 : size_t(b.size)};
    if (binding < 17) cpuGlobals.first[binding - 1] = r;
    else if (binding == 20) cpuGlobals.params = b.mapped;
    else cpuGlobals.second[binding - 21] = r;
    return;
  }
  const VkDescriptorBufferInfo bi{b.buffer, 0, VK_WHOLE_SIZE};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = set;
  w.dstBinding = binding;
  w.descriptorCount = 1;
  w.descriptorType = type;
  w.pBufferInfo = &bi;
  vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
}

void Builder::bindScene()
{
  if (gpu.cpu) {
    gpu.cpu->useScene(tlas.handle);
    return;
  }
  VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
  as.accelerationStructureCount = 1;
  as.pAccelerationStructures = &tlas.handle;
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &as};
  w.dstSet = sets[0];
  w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
  vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
}

void Builder::updateParams(VkCommandBuffer cmd)
{
  if (gpu.cpu) {
    memcpy(uniform.mapped, &params, sizeof(params));
    return;
  }
  Gpu::barrier(cmd);
  vkCmdUpdateBuffer(cmd, uniform.buffer, 0, sizeof(params), &params);
  VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  mb.dstAccessMask = VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
  VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  d.memoryBarrierCount = 1;
  d.pMemoryBarriers = &mb;
  vkCmdPipelineBarrier2(cmd, &d);
}

void Builder::dispatch(VkCommandBuffer cmd, VkPipeline p, uint32_t x, uint32_t y, uint32_t z)
{
  if (gpu.cpu) {
    gpu.cpu->dispatch(reinterpret_cast<const char *>(p), x, y, z, &cpuGlobals, options.cancel);
    return;
  }
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 3, sets, 0, nullptr);
  vkCmdDispatch(cmd, x, y, z);
}

// Measures the world and builds the table that directions are sampled from.
void Builder::worldLight()
{
  Buffer map = gpu.createBuffer(VkDeviceSize(WORLD_W) * WORLD_H * 16);
  bind(sets[0], 16, map);
  gpu.run([&](VkCommandBuffer cmd) { dispatch(cmd, worldPipe, WORLD_W / 8, WORLD_H / 8, 1); });
  std::vector<vec4> e(size_t(WORLD_W) * WORLD_H);
  gpu.read(map, e.data(), e.size() * 16);
  gpu.destroy(map);
  bind(sets[0], 16, bake);
  std::vector<float> cdf(WORLD_H + e.size());
  std::vector<double> rows(WORLD_H);
  double total = 0;
  vec3 mean(0);
  const auto weight = [&](size_t i) { return double(e[i].x + e[i].y + e[i].z); };
  double average = 0;
  for (size_t i = 0; i < e.size(); i++) average += weight(i) / double(e.size());
  for (size_t y = 0; y < WORLD_H; y++) {
    const double s = std::sin(3.14159265358979 * (double(y) + 0.5) / WORLD_H);
    double sum = 0;
    // A small share for every direction covers what the map missed.
    for (size_t x = 0; x < WORLD_W; x++) sum += weight(y * WORLD_W + x) + average * 0.02;
    double acc = 0;
    for (size_t x = 0; x < WORLD_W; x++) {
      acc += weight(y * WORLD_W + x) + average * 0.02;
      cdf[WORLD_H + y * WORLD_W + x] = sum > 0 ? float(acc / sum) : float(x + 1) / WORLD_W;
      mean += vec3(e[y * WORLD_W + x]) * float(s * 1.5707963 / double(e.size()));
    }
    cdf[WORLD_H + y * WORLD_W + WORLD_W - 1] = 1;
    rows[y] = sum * s;
    total += rows[y];
  }
  double acc = 0;
  for (size_t y = 0; y < WORLD_H; y++) {
    acc += rows[y];
    cdf[y] = total > 0 ? float(acc / total) : float(y + 1) / WORLD_H;
  }
  cdf[WORLD_H - 1] = 1;
  worldCdf = gpu.upload(cdf);
  gLights.back().strength = mean;
}

// Moves the vertices of materials with real displacement and builds everything made of geometry again.
void Builder::displace()
{
  Buffer offsets = gpu.createBuffer(tris.size() * 48);
  bind(sets[0], 16, offsets);
  const uint32_t groups = uint32_t((tris.size() + 63) / 64);
  gpu.run([&](VkCommandBuffer cmd) {
    updateParams(cmd);
    dispatch(cmd, displacePipe, std::min(groups, 65535u), groups / 65535 + 1, 1);
  });
  std::vector<vec4> d(tris.size() * 3);
  gpu.read(offsets, d.data(), d.size() * 16);
  gpu.destroy(offsets);
  geo.displace(d);
  geo = SceneGeometry();
  for (Accel &a : blas) gpu.destroy(a);
  blas.clear();
  for (Buffer *b : {&attributes, &objects, &extraBuffer, &instanceBuffer, &vertexBuffer, &triBuffer}) gpu.destroy(*b);
  media();
  geometry();
  triBuffer = gpu.upload(tris);
}

// Finds the triangles that emit light and sorts them into groups, one per object.
void Builder::emitters()
{
  for (uint32_t i = 0; i < gLights.size(); i++) {
    const GLight &l = gLights[i];
    const float s = glm::dot(l.strength, vec3(0.2126f, 0.7152f, 0.0722f));
    const float area = l.type == 1 || l.type == 4 ? 10.0f : l.type == 3 ? l.sizeX * l.sizeY : 3.14159f * l.radius * l.radius;
    gGroups.push_back({uint32_t(gEmitters.size()), 1, std::max(s * area, 1e-9f), 0});
    gEmitters.push_back({i | 0x80000000u, 1, 1, uint32_t(gGroups.size() - 1)});
  }
  bool any = false;
  for (const CompiledMaterial &m : compiled) {
    any |= (m.flags & MAT_EMISSIVE) != 0;
  }
  if (!any) {
    return;
  }
  bind(sets[0], 16, bake);
  const uint32_t groups = uint32_t((tris.size() + 63) / 64);
  gpu.run([&](VkCommandBuffer cmd) { dispatch(cmd, emissionPipe, std::min(groups, 65535u), groups / 65535 + 1, 1); });
  std::vector<vec4> e(tris.size());
  gpu.read(bake, e.data(), e.size() * 16);

  std::map<uint32_t, std::vector<uint32_t>> byObject;
  std::vector<double> power(tris.size(), 0);
  for (uint32_t i = 0; i < tris.size(); i++) {
    power[i] = double(e[i].x * 0.2126f + e[i].y * 0.7152f + e[i].z * 0.0722f) * e[i].w;
    if (power[i] > 0) {
      byObject[tris[i].obj].push_back(i);
    }
  }
  // Keep the strongest objects apart, the rest share a group.
  std::vector<std::pair<double, std::vector<uint32_t>>> list;
  for (auto &[obj, v] : byObject) {
    double p = 0;
    for (uint32_t i : v) p += power[i];
    list.push_back({p, std::move(v)});
  }
  std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
  const size_t room = gLights.size() < 200 ? 256 - gLights.size() : 56;
  while (list.size() > room) {
    auto &d = list[room - 1];
    d.first += list.back().first;
    d.second.insert(d.second.end(), list.back().second.begin(), list.back().second.end());
    list.pop_back();
  }
  for (auto &[p, v] : list) {
    const uint32_t g = uint32_t(gGroups.size());
    gGroups.push_back({uint32_t(gEmitters.size()), uint32_t(v.size()), float(p), 0});
    double acc = 0;
    for (uint32_t i : v) {
      acc += power[i];
      tris[i].light = uint32_t(gEmitters.size());
      gEmitters.push_back({i, float(acc / p), float(power[i] / p), g});
    }
    gEmitters.back().cdf = 1;
  }
  gpu.write(triBuffer, tris.data(), tris.size() * sizeof(GTri));
}

Builder::~Builder()
{
  if (previewing.valid()) {
    previewing.wait();
  }
  if (!gpu.cpu) {
  for (VkPipeline p : {worldPipe, displacePipe, mainPipe, learnPipe, cellsPipe, emissionPipe, majorantPipe, convergePipe, listPipe, reopenPipe, averagePipe, hitsPipe, raysPipe}) {
    vkDestroyPipeline(gpu.device, p, nullptr);
  }
  vkDestroyPipelineLayout(gpu.device, layout, nullptr);
  vkDestroyDescriptorPool(gpu.device, descriptorPool, nullptr);
  for (VkDescriptorSetLayout l : setLayouts) {
    vkDestroyDescriptorSetLayout(gpu.device, l, nullptr);
  }
  }
  for (Buffer *b : {&vertexBuffer, &extraBuffer, &accum, &triBuffer, &objects, &materialBuffer, &paramBuffer, &lightBuffer, &emitterBuffer, &groupBuffer, &volumeBuffer, &gridBuffer, &cellBuffer, &attributes,
                    &rampBuffer, &filterBuffer, &lightCells, &bake, &uniform, &instanceBuffer, &cellSums, &treeBuffer, &activeList, &aux, &dummy, &previewBuffer, &passBuffer, &worldCdf, &raysTable}) {
    gpu.destroy(*b);
  }
}

// Reports what is being prepared and stops here when the render was cancelled.
void Builder::stage(const char *name)
{
  if (options.cancel && *options.cancel) {
    throw RenderCancelled{};
  }
  if (options.progress) {
    RenderProgress p;
    p.stage = name;
    p.samples = uint32_t(std::max(scene.settings.samples, 1));
    p.width = int(params.width);
    p.height = int(params.height);
    options.progress(p);
  }
}

RenderResult Builder::render()
{
  const auto start = Clock::now();
  auto step = [&](const char *n) { if (options.verbose) printf("  %.1f s %s\n", since(start), n); };
  stage("Reading textures");
  tablesAndFilter();
  step("tables");
  materials();
  step("materials");
  stage("Building BVH");
  params.medium = NONE;
  media();
  geometry();
  step("geometry");
  stage("Loading volumes");
  lights();
  volumes();
  step("volumes");
  parameters();
  triBuffer = gpu.upload(tris);
  bake = gpu.createBuffer(tris.size() * 16);
  const size_t pixels = size_t(params.width) * params.height;
  accum = gpu.createBuffer(pixels * (scene.settings.adaptive || options.history ? 32 : 16));
  activeList = gpu.createBuffer(scene.settings.adaptive ? (pixels + 1) * 4 : 256);
  if (scene.settings.denoise || (scene.passes & (1 << 5))) {  // The bit stands for the denoising data.
    aux = gpu.createBuffer(pixels * 32);
  }
  // Sums for the render passes: transparency, then data, light and shadow catchers when they are needed.
  constexpr int dataPasses = (1 << 1) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 11) | (1 << 12) | (1 << 14) | (1 << 18), lightPasses = 0x0fff0000 & ~(1 << 18);
  const bool vectors = (scene.passes & (1 << 9)) && scene.vectors, ao = scene.passes & (1 << 6);
  if (scene.settings.filmTransparent) passStride = 1;
  if ((scene.passes & dataPasses) || vectors || ao || scene.cryptomatte || !scene.aovs.empty() || !scene.lightGroups.empty()) passStride = 4;
  if ((scene.passes & lightPasses) || (scene.extraPasses & (stream::VOLUME_DIRECT | stream::VOLUME_INDIRECT))) {
    passLight = std::max(passStride, 1u);
    passStride = passLight + 13;
  }
  if (geo.hasShadowCatcher) {
    // Behind the catcher is transparency, or the background with the shadows on it. A pass of their own replaces them.
    catcherBackground = !scene.settings.filmTransparent && !(scene.extraPasses & stream::CATCHER_PASS);
    passCatcher = std::max(passStride, 1u);
    passStride = passCatcher + (catcherBackground ? 3 : 2);
  }
  passData = passStride >= 4;
  const auto place = [&](uint32_t &at, size_t n) {
    if (n) {
      at = passStride;
      passStride += uint32_t(n);
    }
  };
  place(passHit, vectors ? 2 : 0);
  place(passAo, ao ? 1 : 0);
  place(passAov, scene.aovs.size());
  place(passGroup, scene.lightGroups.size());
  // Everything so far adds up over the samples, Cryptomatte sorts by itself.
  passSums = passStride;
  passStride += uint32_t(std::popcount(uint32_t(scene.cryptomatte)) * scene.cryptomatteDepth);
  if (passStride) {
    passBuffer = gpu.createBuffer(pixels * passStride * 16);
  }
  params.mistStart = scene.mistStart;
  params.mistDepth = scene.mistDepth;
  params.exposure = scene.settings.filmExposure;
  if (scene.settings.adaptive) {      // The same choices as Integrator::get_adaptive_sampling() in Cycles.
    const Settings &st = scene.settings;
    const float t = st.adaptiveThreshold > 0 ? st.adaptiveThreshold : std::max(0.001f, 1.0f / float(std::max(st.samples, 1)));
    minSamples = std::max(4, st.adaptiveMinSamples > 0 ? st.adaptiveMinSamples : int(std::ceil(16 / std::pow(t, 0.3f))));
    params.noiseThreshold = t * 5;
  }
  uniform = gpu.createBuffer(sizeof(GParams));
  dummy = gpu.createBuffer(256);

  // A first compile without light groups provides the emission bake; the second one renders.
  const auto t0 = Clock::now();
  const std::string baseDefines = defines;
  auto bindAll = [&] {
    bindScene();
    const Buffer *b[NUM_BINDINGS] = {nullptr, &accum, &triBuffer, &objects, &materialBuffer, &paramBuffer, &lightBuffer, &emitterBuffer, &groupBuffer, &volumeBuffer, &gridBuffer, &cellBuffer,
                           &attributes, &rampBuffer, &filterBuffer, &lightCells, &bake, nullptr, nullptr, nullptr, nullptr, &treeBuffer, &instanceBuffer, &cellSums, &activeList, &aux, &extraBuffer, &passBuffer, &worldCdf};
    for (uint32_t i = 0; i < NUM_BINDINGS; i++) {
      if (b[i]) {
        bind(sets[0], i, b[i]->buffer ? *b[i] : dummy);
      }
    }
    bind(sets[0], 20, uniform, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
  };
  stage("Compiling shaders");
  pipelines(true);
  bindAll();
  if (displacePipe) {
    displace();
    bindAll();
  }
  if (worldPipe) {
    worldLight();
  }
  emitters();
  emitterBuffer = gpu.upload(gEmitters);
  groupBuffer = gpu.upload(gGroups);
  const VkDeviceSize ng = std::max<size_t>(gGroups.size(), 1);
  lightCells = gpu.createBuffer(NUM_CELLS * (1 + ng) * 4);
  cellSums = gpu.createBuffer(NUM_CELLS * (ng * 4 + gLights.size() * 8));
  stage("Compiling shaders");
  defines = baseDefines;
  pipelines(false);
  bindAll();
  printf("  shaders %.1f s, %zu light groups, %zu emitters, %zu triangles, %zu volumes\n", since(t0), gGroups.size(), gEmitters.size(), tris.size(), gVolumes.size());

  stage("Starting");
  if (options.preview) {
    previewBuffer = gpu.createBuffer(pixels * 16, true);
  }

  gpu.run([&](VkCommandBuffer cmd) {
    gpu.fill(cmd, accum);
    if (aux.buffer) {
      gpu.fill(cmd, aux);
    }
    if (passBuffer.buffer) {
      gpu.fill(cmd, passBuffer);
    }
    gpu.fill(cmd, lightCells);
    gpu.fill(cmd, cellSums);
    for (uint32_t i = 0; i < gVolumes.size(); i++) {
      params.firstSample = i;
      updateParams(cmd);
      const ivec3 c = gVolumes[i].cells;
      dispatch(cmd, majorantPipe, uint32_t(c.x + 3) / 4, uint32_t(c.y + 3) / 4, uint32_t(c.z + 3) / 4);
      if (scene.settings.cheapVolumes) {
        const ivec3 a = gVolumes[i].coarse;
        dispatch(cmd, averagePipe, uint32_t(a.x + 3) / 4, uint32_t(a.y + 3) / 4, uint32_t(a.z + 3) / 4);
      }
    }
    Gpu::barrier(cmd);
    dispatch(cmd, cellsPipe, (NUM_CELLS + 63) / 64, 1, 1);
    Gpu::barrier(cmd);
  });

  RenderResult r;
  r.setupSeconds = since(start);
  const auto t1 = Clock::now();
  const uint32_t total = uint32_t(std::max(scene.settings.samples, 1));
  uint32_t done = 0, batch = 1;
  const uint32_t training = gGroups.size() > 1 ? std::min<uint32_t>(uint32_t(options.trainingSamples), total / 4) : 0;
  uint32_t nextTrain = 4;
  double last = 0, nextPreview = 0;
  constexpr uint32_t checkStep = 16;
  constexpr uint32_t numModes = 3;  // Compute shader, ray generation shader, the same with reordering.
  double modeSeconds[numModes] = {1e30, 1e30, 1e30};
  double perSample = 1;
  uint32_t trials = 0, fastest = 0;
  const uint32_t work = params.width * (params.rowEnd - params.rowBegin);
  uint32_t active = work;
  // Motion blur: every few samples see the scene at another time.
  const uint32_t slices = geo.moves && !scene.vectors ? std::min(total, 128u) : 1;
  uint32_t slice = NONE;
  while (done < total && active > 0) {
    uint32_t n = std::min(batch, total - done);
    if (slices > 1) {
      const uint32_t now = uint32_t(uint64_t(done) * slices / total);
      n = std::min(n, uint32_t((uint64_t(now + 1) * total + slices - 1) / slices) - done);
      if (now != slice) {
        slice = now;
        // Well spread in any order, so that pixels may stop early.
        uint32_t stride = slices * 5 / 8 + 1;
        while (std::gcd(stride, slices) != 1) stride++;
        const uint32_t k = uint32_t(uint64_t(now) * stride % slices);
        moveTo(float(k) / float(slices), float(k + 1) / float(slices));
      }
    }
    const bool train = done < training;
    if (train) {
      n = std::min(n, std::min(training - done, nextTrain - done));
    }
    const bool learn = done < learnSamples;
    if (learn) {
      n = std::min(n, learnSamples - done);
    }
    // Noise is checked after every 16th sample once the minimum is reached.
    const uint32_t check = std::max(uint32_t(minSamples + 1) | (checkStep - 1), done | (checkStep - 1)) + 1;
    if (scene.settings.adaptive) {
      n = std::min(n, check - done);
    }
    params.firstSample = done;
    params.sampleCount = n;
    params.training = (train ? 1u : 0u) | (options.components << 8);
    // Which way is the fastest depends on the scene, so all of them are tried in turn until each has had a few batches.
    // Their samples are the same ones.
    const uint32_t few = uint32_t(std::clamp(std::min(0.08, options.maxBatchSeconds * 0.35) / std::max(perSample, 1e-9), 1.0, 256.0));
    const bool trial = raysPipe && options.reorder == 2 && !learn && trials < numModes * 3 && total - done >= few * (numModes * 3 - trials);
    if (trial) {
      n = std::min(n, few);
      params.sampleCount = n;
    }
    const uint32_t mode = !raysPipe ? 0 : options.reorder == 1 ? 2 : trial ? trials % numModes : fastest;
    params.reorder = mode == 2;
    const auto tb = Clock::now();
    const uint32_t traced = active;
    gpu.run([&](VkCommandBuffer cmd) {
      updateParams(cmd);
      const uint32_t gx = (params.width + 7) / 8;
      const uint32_t gy = params.listed ? ((active + 31) / 32 + gx - 1) / gx : (params.rowEnd - params.rowBegin + 3) / 4;
      if (mode && !learn) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, raysPipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, layout, 0, 3, sets, 0, nullptr);
        gpu.traceRays(cmd, raysTable, gx * 8, gy * 4);
      }
      else {
        dispatch(cmd, learn ? learnPipe : mainPipe, gx, gy, 1);
      }
      done += n;
      if (train && (done == nextTrain || done >= training)) {
        Gpu::barrier(cmd);
        dispatch(cmd, cellsPipe, (NUM_CELLS + 63) / 64, 1, 1);
        nextTrain *= 2;
      }
      Gpu::barrier(cmd);
    });
    if (scene.settings.adaptive && done == check && done < total) {
      gpu.run([&](VkCommandBuffer cmd) {
        gpu.fill(cmd, activeList, 4);
        Gpu::barrier(cmd);
        dispatch(cmd, convergePipe, (params.width + 7) / 8, (params.height + 3) / 4, 1);
        Gpu::barrier(cmd);
        dispatch(cmd, listPipe, (params.width + 7) / 8, (params.height + 3) / 4, 1);
        Gpu::barrier(cmd);
        const uint32_t groups = uint32_t((pixels + 63) / 64);
        dispatch(cmd, reopenPipe, std::min(groups, 65535u), (groups + 65534) / 65535, 1);
        Gpu::barrier(cmd);
      });
      gpu.read(activeList, &active, 4);
      params.listed = 1;
      if (options.verbose) {
        printf("  %u samples: %.1f %% of the pixels left\n", done, 100.0 * active / double(work));
      }
    }
    const double dt = since(tb), each = dt / n * double(work) / double(std::max(traced, 1u));
    if (!trials) {
      perSample = each;
    }
    if (trial) {
      modeSeconds[mode] = std::min(modeSeconds[mode], each);
      const double best = *std::min_element(modeSeconds, modeSeconds + numModes);
      do {  // One try is enough for those that are far behind.
        trials++;
      } while (trials >= numModes && trials < numModes * 3 && modeSeconds[trials % numModes] > best * 1.6);
      if (trials == numModes * 3) {
        fastest = uint32_t(std::min_element(modeSeconds, modeSeconds + numModes) - modeSeconds);
        if (options.verbose) {
          printf("  time per sample: compute %.3f ms, ray generation %.3f ms, with reordering %.3f ms\n", modeSeconds[0] * 1e3, modeSeconds[1] * 1e3, modeSeconds[2] * 1e3);
        }
      }
    }
    else if (trials == numModes * 3 && !params.listed && each > modeSeconds[mode] * 1.5) {
      // Something else keeps the graphics card busy now, which slows the three down by very different amounts.
      trials = fastest = 0;
      std::fill(modeSeconds, modeSeconds + numModes, 1e30);
      batch = std::max(batch / 2, 1u);
    }
    else if (dt < options.maxBatchSeconds * 0.35) {
      batch = std::min(batch * 2, 256u);
    }
    else if (dt > options.maxBatchSeconds && batch > 1) {
      batch /= 2;
    }
    if (options.cancel && *options.cancel) {
      throw RenderCancelled{};
    }
    RenderProgress state;
    state.sample = done;
    state.samples = total;
    state.stage = nullptr;
    state.seconds = since(t1);
    state.activeFraction = double(active) / double(work);
    state.width = int(params.width);
    state.height = int(params.height);
    state.exposure = scene.settings.filmExposure;
    if (options.progress) {
      options.progress(state);
    }
    // The copy is fast, the conversion for display runs while the GPU goes on.
    if (options.preview && state.seconds >= nextPreview && (!previewing.valid() || previewing.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
      if (gpu.cpu) {
        memcpy(previewBuffer.mapped, accum.mapped, pixels * 16);
      }
      else {
        gpu.run([&](VkCommandBuffer cmd) {
          Gpu::barrier(cmd);
          const VkBufferCopy c{0, 0, pixels * 16};
          vkCmdCopyBuffer(cmd, accum.buffer, previewBuffer.buffer, 1, &c);
          Gpu::barrier(cmd);
        });
        vmaInvalidateAllocation(gpu.allocator, previewBuffer.alloc, 0, VK_WHOLE_SIZE);
      }
      state.sums = static_cast<const vec4 *>(previewBuffer.mapped);
      previewing = std::async(std::launch::async, [this, state] { options.preview(state); });
      nextPreview = state.seconds + std::min(options.previewInterval, 0.1 + state.seconds * 0.25);
    }
    if (since(t1) - last > 5) {
      last = since(t1);
      printf("  %u/%u samples, %.1f s\n", done, total, last);
      fflush(stdout);
    }
  }
  r.renderSeconds = since(t1);
  r.width = int(params.width);
  r.height = int(params.height);
  r.pixels.resize(pixels);
  gpu.read(accum, r.pixels.data(), pixels * 16);
  const size_t first = size_t(firstRow) * params.width, end = size_t(lastRow) * params.width;
  for (size_t i = first; i < end; ++i) r.averageSamples += r.pixels[i].w / double(pixels);
  // Unowned rows are discarded after readback. Keep normalization finite.
  for (auto &pixel : r.pixels) if (pixel.w == 0) pixel.w = 1;
  std::vector<float> plain;
  if (aux.buffer) {
    std::vector<vec4> a(pixels * 2);
    gpu.read(aux, a.data(), pixels * 32);
    plain.resize(pixels);
    r.albedo.resize(pixels);
    r.normal.resize(pixels);
    for (size_t i = 0; i < pixels; i++) {
      r.albedo[i] = vec4(vec3(a[i * 2]) / r.pixels[i].w, 1);
      plain[i] = a[i * 2].w / r.pixels[i].w;
      r.normal[i] = vec4(vec3(a[i * 2 + 1]) / r.pixels[i].w, 1);
    }
  }
  if (options.history) {
    // Half the difference between two halves of the samples.
    std::vector<vec4> both(pixels * 2);
    gpu.read(accum, both.data(), both.size() * 16);
    r.noise.resize(pixels);
    for (size_t i = 0; i < pixels; i++) r.noise[i] = vec4(vec3(both[i] - 2.0f * both[pixels + i]) / r.pixels[i].w * scene.settings.filmExposure, plain[i]);
  }
  r.passes = readPasses(r.pixels);
  if (options.history && firstRow == 0) {
    lookBack();
  }
  if (scene.passes & (1 << 5)) {
    for (const auto &[name, values] : {std::pair("Denoising Albedo", &r.albedo), std::pair("Denoising Normal", &r.normal)}) {
      Pass p;
      p.name = name;
      p.channels = 3;
      for (const vec4 &v : *values) p.values.insert(p.values.end(), {v.x, v.y, v.z});
      r.passes.push_back(std::move(p));
    }
  }
  return r;
}

// Finds out where everything in the image was in the frame before.
void Builder::lookBack()
{
  const Camera &c = scene.camera;
  if (c.type == 2) {
    scene.warn("temporal denoising does not work with panoramic cameras");
    return;
  }
  Projection p;
  for (int i = 0; i < 3; i++) p.camera[i] = vec4(glm::normalize(vec3(c.matrix[i])), 0);
  p.camera[3] = c.matrix[3];
  p.type = c.type;
  p.size = c.type == 1 ? vec2(params.orthoX, params.orthoY) : vec2(params.tanX, params.tanY);
  p.shift = vec2(params.shiftX, params.shiftY);
  p.pixels = vec2(float(params.width), float(params.height));
  if (!scene.vectors) {
    moveTo(0.5f, 0.5f);
  }
  Buffer hits = gpu.createBuffer(VkDeviceSize(params.width) * params.height * 32);
  bind(sets[0], 16, hits);
  gpu.run([&](VkCommandBuffer cmd) {
    updateParams(cmd);
    dispatch(cmd, hitsPipe, (params.width + 7) / 8, (params.height + 7) / 8, 1);
  });
  std::vector<vec4> values(size_t(params.width) * params.height * 2);
  gpu.read(hits, values.data(), values.size() * 16);
  bind(sets[0], 16, bake);
  gpu.destroy(hits);
  options.history->look(scene, geo, p, values);
}

// How far everything has moved in the image since the frame before, and until the one after. The geometry stays where the
// last of them puts it, so nothing can be rendered after this.
Pass Builder::motionVectors(const std::vector<vec4> &sums)
{
  const size_t n = size_t(params.width) * params.height;
  Pass r;
  r.name = "Vector";
  r.values.resize(n * 4);
  const Camera &c = scene.camera;
  if (c.type == 2) {
    scene.warn("the Vector pass of panoramic cameras is empty");
    return r;
  }
  const auto place = [&](size_t i, const mat4 &camera, float zoom) {
    const vec4 &a = sums[i * passStride + passHit], &b = sums[i * passStride + passHit + 1];
    const GTri &t = tris[size_t(a.x) | size_t(a.y) << 16];
    vec3 p = t.p0;
    if (t.mat & PRIM_CURVE) p += t.e1 * a.z;
    else if (!(t.mat & PRIM_SPHERE)) p += t.e1 * a.z + t.e2 * a.w;
    if (t.mat & PRIM_LOCAL) {
      const vec4 *m = geo.objects[size_t(b.x) | size_t(b.y) << 16].toWorld, q(p, 1);
      p = vec3(glm::dot(m[0], q), glm::dot(m[1], q), glm::dot(m[2], q));
    }
    p -= vec3(camera[3]);
    vec2 v(glm::dot(p, glm::normalize(vec3(camera[0]))), glm::dot(p, glm::normalize(vec3(camera[1]))));
    if (c.type == 1) v = vec2((v.x - params.shiftX) / params.orthoX, (v.y - params.shiftY) / params.orthoY);
    else {
      v /= std::max(-glm::dot(p, glm::normalize(vec3(camera[2]))), 1e-6f) * zoom;
      v = vec2((v.x - params.shiftX) / params.tanX, (v.y - params.shiftY) / params.tanY);
    }
    return v * 0.5f * vec2(float(params.width), float(params.height));
  };
  std::vector<vec2> center(n);
  for (size_t i = 0; i < n; i++) {
    if (sums[i * passStride + passHit + 1].z > 0) center[i] = place(i, params.camToWorld, 1);
  }
  for (size_t k = 0; k < 2; k++) {
    geo.moveTo(float(k));
    const mat4 camera = c.motion.empty() ? params.camToWorld : k ? c.motion.back() : c.motion.front();
    const float zoom = c.motion.empty() ? 1.0f : c.lens / (k ? c.motionLens.back() : c.motionLens.front()).x;
    for (size_t i = 0; i < n; i++) {
      if (sums[i * passStride + passHit + 1].z <= 0) continue;
      const vec2 d = place(i, camera, zoom) - center[i];
      r.values[i * 4 + k * 2] = k ? -d.x : d.x;
      r.values[i * 4 + k * 2 + 1] = k ? -d.y : d.y;
    }
  }
  return r;
}

// Turns sums into averages, sets the alpha of the image and returns the passes the scene asks for.
std::vector<Pass> Builder::readPasses(std::vector<vec4> &pixels)
{
  const size_t n = pixels.size();
  const float exposure = scene.settings.filmExposure;
  std::vector<Pass> r;
  std::vector<vec4> sums;
  if (passStride) {
    sums.resize(n * passStride);
    gpu.read(passBuffer, sums.data(), sums.size() * 16);
  }
  const auto at = [&](size_t i, uint32_t k) -> const vec4 & { return sums[i * passStride + k]; };
  const auto add = [&](const char *name, int channels, auto value) {
    Pass p;
    p.name = name;
    p.channels = channels;
    p.values.resize(n * size_t(channels));
    for (size_t i = 0; i < n; i++) {
      const vec4 v = value(i, 1 / pixels[i].w);
      for (int c = 0; c < channels; c++) p.values[i * size_t(channels) + size_t(c)] = v[c];
    }
    r.push_back(std::move(p));
  };
  const auto want = [&](int bit) { return (scene.passes & (1 << bit)) != 0; };
  if (want(1)) add("Depth", 1, [&](size_t i, float) { return vec4(at(i, 0).z); });
  if (want(14)) add("Mist", 1, [&](size_t i, float s) { return vec4(1 - at(i, 0).y * s); });
  if (want(7)) add("Position", 3, [&](size_t i, float) { return at(i, 3); });
  if (want(8)) add("Normal", 3, [&](size_t i, float s) { return at(i, 1) * s; });
  if (want(9)) {
    if (passHit) r.push_back(motionVectors(sums));
    else add("Vector", 4, [](size_t, float) { return vec4(0); });  // Not with motion blur, as in Cycles.
  }
  if (want(6)) add("Ambient Occlusion", 3, [&](size_t i, float s) { return vec4(at(i, passAo).x * s); });
  for (size_t k = 0; k < scene.aovs.size(); k++) {
    add(scene.aovs[k].first.c_str(), scene.aovs[k].second ? 4 : 1, [&](size_t i, float s) { return at(i, passAov + uint32_t(k)) * s; });
  }
  for (size_t k = 0; k < scene.lightGroups.size(); k++) {
    add(("Combined_" + scene.lightGroups[k]).c_str(), 3, [&](size_t i, float s) { return at(i, passGroup + uint32_t(k)) * (s * exposure); });
  }
  if (scene.extraPasses & stream::VOLUME_DIRECT) add("Volume Direct", 3, [&](size_t i, float s) { return at(i, passLight + 11) * (s * exposure); });
  if (scene.extraPasses & stream::VOLUME_INDIRECT) add("Volume Indirect", 3, [&](size_t i, float s) { return at(i, passLight + 12) * (s * exposure); });
  if (scene.extraPasses & stream::SAMPLE_COUNT) add("Debug Sample Count", 1, [&](size_t i, float) { return vec4(pixels[i].w); });
  if (scene.extraPasses & stream::CATCHER_PASS) {
    add("Shadow Catcher", 3, [&](size_t i, float) {
      vec4 v(1);
      if (passCatcher && at(i, passCatcher).w > 0) {
        for (int k = 0; k < 3; k++) v[k] = at(i, passCatcher + 1)[k] > 0 ? std::min(at(i, passCatcher)[k] / at(i, passCatcher + 1)[k], 1.0f) : 1.0f;
      }
      return v;
    });
  }
  for (uint32_t t = 0, first = passSums; t < 3; t++) {
    if (!(scene.cryptomatte & (1 << t))) continue;
    // The largest shares first.
    std::vector<std::vector<vec2>> sorted(n);
    for (size_t i = 0; i < n; i++) {
      for (int k = 0; k < scene.cryptomatteDepth; k++) {
        const vec4 &v = at(i, first + uint32_t(k));
        sorted[i].push_back(vec2(v.x, v.y / pixels[i].w));
        sorted[i].push_back(vec2(v.z, v.w / pixels[i].w));
      }
      std::stable_sort(sorted[i].begin(), sorted[i].end(), [](const vec2 &a, const vec2 &b) { return a.y > b.y; });
    }
    static const char *types[] = {"Object", "Material", "Asset"};
    for (int k = 0; k < scene.cryptomatteDepth; k++) {
      char name[64];
      snprintf(name, sizeof(name), "Crypto%s%02d", types[t], k);
      add(name, 4, [&](size_t i, float) { return vec4(sorted[i][size_t(k) * 2], sorted[i][size_t(k) * 2 + 1]); });
    }
    first += uint32_t(scene.cryptomatteDepth);
  }
  if (want(12)) add("UV", 3, [&](size_t i, float s) { return at(i, 2) * s; });
  if (want(11)) add("Object Index", 1, [&](size_t i, float) { return vec4(at(i, 0).w); });
  if (want(18)) add("Material Index", 1, [&](size_t i, float) { return vec4(at(i, 1).w); });
  if (want(16)) add("Emission", 3, [&](size_t i, float s) { return at(i, passLight) * (s * exposure); });
  if (want(17)) add("Environment", 3, [&](size_t i, float s) { return at(i, passLight + 1) * (s * exposure); });
  // Direct and indirect light come divided by the color.
  static const char *names[3][3] = {{"Diffuse Direct", "Diffuse Indirect", "Diffuse Color"}, {"Glossy Direct", "Glossy Indirect", "Glossy Color"}, {"Transmission Direct", "Transmission Indirect", "Transmission Color"}};
  for (uint32_t k = 0; k < 3; k++) {
    const uint32_t color = passLight + 2 + k * 3 + 2;
    for (uint32_t j = 0; j < 2; j++) {
      if (!want(int(19 + k * 3 + j))) continue;
      add(names[k][j], 3, [&](size_t i, float) {
        vec4 v = at(i, color - 2 + j) * exposure;
        const vec4 &c = at(i, color);
        for (int x = 0; x < 3; x++) v[x] = c[x] != 0 ? v[x] / c[x] : 0;
        return v;
      });
    }
    if (want(int(19 + k * 3 + 2))) add(names[k][2], 3, [&](size_t i, float s) { return at(i, color) * s; });
  }
  for (size_t i = 0; i < n; i++) {
    vec4 &p = pixels[i];
    float clear = scene.settings.filmTransparent ? std::clamp(at(i, 0).x / p.w, 0.0f, 1.0f) : 0;
    if (passCatcher) {
      const vec4 &full = at(i, passCatcher), &alone = at(i, passCatcher + 1);
      if (full.w > 0) {
        vec3 shadow(1);
        for (int k = 0; k < 3; k++) shadow[k] = alone[k] > 0 ? std::clamp(full[k] / alone[k], 0.0f, 1.0f) : 1.0f;
        const float light = scene.extraPasses & stream::CATCHER_PASS ? 1 : (shadow.x + shadow.y + shadow.z) / 3;
        if (catcherBackground) {
          p += vec4(vec3(at(i, passCatcher + 2)) * light, 0);
        }
        else {
          clear += full.w / p.w * light;
        }
      }
    }
    p = vec4(vec3(p) / p.w * exposure, 1 - std::min(clear, 1.0f));
  }
  if (want(5)) {
    add("Denoising Depth", 1, [&](size_t i, float) { return vec4(at(i, 0).z); });
  }
  if (want(5) || (scene.extraPasses & stream::NOISY)) add("Noisy Image", 4, [&](size_t i, float) { return pixels[i]; });
  return r;
}

// Split inside one evaluated layer. Each worker owns its scene mutations, Vulkan
// device and buffers. Only the first worker records temporal history (full image).
static RenderResult traceLayer(Scene &scene, const RenderOptions &options)
{
  const int height = std::max(1, scene.settings.height * scene.settings.percentage / 100);
  const int width = std::max(1, scene.settings.width * scene.settings.percentage / 100);
  std::vector<int> devices = options.gpuIndices;
  if (!options.cpu && options.multiGpu && devices.empty()) {
    const auto names = Gpu::devices(options.validation);
    for (int i = 0; i < int(names.size()); i++) {
      devices.push_back(i);
      if (options.verbose) printf("  GPU %d: %s\n", i, names[i].c_str());
    }
    if (devices.size() == 1) scene.warn("Only one compatible GPU found. Rendering on " + names.front());
  }
  const int count = std::min(height, int(devices.size()));
  if (options.cpu || count < 2) {
    return Builder(scene, options, count ? devices.front() : 0, 0, height).render();
  }

  const auto row = [&](int i) { return int(int64_t(height) * i / count); };
  std::mutex progressMutex, previewMutex;
  std::vector<uint32_t> samples(count);
  double elapsed = 0;
  std::vector<vec4> preview(options.preview ? size_t(width) * height : 0, vec4(0));
  std::vector<Scene> copies(size_t(count - 1), scene);
  std::atomic<bool> stop = false;
  std::exception_ptr failure;
  std::vector<std::future<RenderResult>> workers;
  for (int i = 0; i < count; ++i) {
    workers.push_back(std::async(std::launch::async, [&, i] {
      RenderOptions opt = options;
      opt.cancel = &stop;
      opt.progress = [&](RenderProgress p) {
        if (options.cancel && *options.cancel) stop = true;
        if (!options.progress) return;
        const std::lock_guard lock(progressMutex);
        if (!p.stage) {
          samples[i] = p.sample;
          elapsed = std::max(elapsed, p.seconds);
        }
        p.seconds = elapsed;
        p.sample = uint32_t(std::accumulate(samples.begin(), samples.end(), uint64_t(0)) / count);
        if (p.sample) p.stage = nullptr;
        options.progress(p);
      };
      if (options.preview) {
        opt.preview = [&](RenderProgress p) {
          const std::lock_guard lock(previewMutex);
          const size_t a = size_t(row(i)) * width, b = size_t(row(i + 1)) * width;
          std::copy(p.sums + a, p.sums + b, preview.begin() + a);
          p.sums = preview.data();
          options.preview(p);
        };
      }
      try {
        return Builder(i ? copies[i - 1] : scene, opt, devices[i], row(i), row(i + 1)).render();
      }
      catch (...) {
        const std::lock_guard lock(progressMutex);
        if (!failure) failure = std::current_exception();
        stop = true;
        return RenderResult{};
      }
    }));
  }
  for (auto &worker : workers) worker.wait();
  if (failure) std::rethrow_exception(failure);
  RenderResult result = workers.front().get();
  for (int i = 1; i < count; ++i) {
    RenderResult r = workers[i].get();
    for (const auto &warning : copies[i - 1].warnings) scene.warn(warning);
    auto merge = [&](auto &dest, const auto &source, int channels = 1) {
      if (source.size() != dest.size()) throw std::runtime_error("incompatible GPU buffers");
      if (source.empty()) return;
      const size_t a = size_t(row(i)) * width * channels, b = size_t(row(i + 1)) * width * channels;
      if (b > source.size()) throw std::runtime_error("incomplete GPU buffer");
      std::copy(source.begin() + a, source.begin() + b, dest.begin() + a);
    };
    merge(result.pixels, r.pixels);
    merge(result.albedo, r.albedo);
    merge(result.normal, r.normal);
    merge(result.noise, r.noise);
    if (result.passes.size() != r.passes.size()) throw std::runtime_error("incompatible GPU passes");
    for (size_t k = 0; k < r.passes.size(); k++) {
      const Pass &p = r.passes[k];
      if (p.name != result.passes[k].name || p.channels != result.passes[k].channels)
        throw std::runtime_error("incompatible GPU pass " + p.name);
      merge(result.passes[k].values, p.values, p.channels);
    }
    result.averageSamples += r.averageSamples;
    result.setupSeconds = std::max(result.setupSeconds, r.setupSeconds);
    result.renderSeconds = std::max(result.renderSeconds, r.renderSeconds);
  }
  return result;
}

RenderResult renderScene(Scene &scene, const RenderOptions &options)
{
  RenderResult r = traceLayer(scene, options);  // Its memory on the GPU is free again for the denoiser.
  if (scene.settings.denoise) {
    if (options.cancel && *options.cancel) {
      throw RenderCancelled{};
    }
    if (options.progress) {
      RenderProgress p;
      p.stage = "Denoising";
      p.sample = p.samples = uint32_t(scene.settings.samples);
      p.width = r.width;
      p.height = r.height;
      options.progress(p);
    }
    const auto start = Clock::now();
    std::string error;
    const std::vector<vec4> noisy = options.history ? r.pixels : std::vector<vec4>();
    if (scene.settings.denoiser == 1) {
      error = denoiseOptix(scene.settings, r);
      if (!error.empty()) {
        scene.warn("OpenImageDenoise was used instead of OptiX: " + error);
      }
    }
    if (scene.settings.denoiser != 1 || !error.empty()) {
      error = denoise(scene.settings, r);
    }
    if (!error.empty()) {
      scene.warn("denoising failed: " + error);
    }
    else if (options.history) {
      options.history->stabilize(noisy, r.noise, r);
    }
    r.denoiseSeconds = since(start);
  }
  return r;
}

}  // namespace brw
