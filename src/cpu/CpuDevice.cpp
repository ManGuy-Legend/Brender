#include "CpuDevice.h"

#include <embree4/rtcore.h>
#include <malloc.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <thread>
#include <tuple>

#define SLANG_PRELUDE_NAMESPACE CppPrelude
#pragma warning(push, 0)
#include <slang-cpp-types.h>
#pragma warning(pop)

namespace brw {

// The start of GTri in src/render/Geometry.h.
struct Primitive {
  float p0[3]; uint32_t mat;
  float e1[3]; uint32_t obj;
  float e2[3]; uint32_t light;
  uint32_t rest[12];
};
static_assert(sizeof(Primitive) == 96);
static constexpr uint32_t PRIM_SPHERE = 0x40000;

struct Vec {
  float x, y, z;
};
static Vec load(const float *p) { return {p[0], p[1], p[2]}; }
static Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// hitSphere() and hitCurve() of trace.slang. The shader repeats them for the normal.
static bool hitSphere(const Primitive &s, Vec o, Vec d, float tmin, float tmax, float &t)
{
  const Vec c = load(s.p0) - o;
  const float r = s.e1[0], k = 1 / dot(d, d), m = dot(c, d) * k;
  const Vec perp = c - d * m;
  const float l2 = dot(perp, perp);
  if (!(l2 <= r * r)) return false;
  const float x = std::sqrt((r * r - l2) * k);
  const bool front = m - x >= tmin && m - x <= tmax, back = m + x >= tmin && m + x <= tmax;
  t = front ? m - x : m + x;
  return front || back;
}
static bool hitCurve(const Primitive &s, Vec o, Vec d, float tmin, float tmax, float &t)
{
  const float dl = std::sqrt(dot(d, d));
  const Vec n = d * (1 / dl), p0 = load(s.p0), ba = load(s.e1);
  const float shift = dot(p0 + ba * 0.5f - o, n);
  const Vec oa = o + n * shift - p0, ob = oa - ba;
  const float ra = s.e2[0], rb = s.e2[1], rr = ra - rb;
  const float m0 = dot(ba, ba), m1 = dot(ba, oa), m2 = dot(ba, n), m3 = dot(n, oa), m5 = dot(oa, oa), m6 = dot(ob, n), m7 = dot(ob, ob);
  const float d2 = m0 - rr * rr;
  float x = 1e30f;
  const float k2 = d2 - m2 * m2, k1 = d2 * m3 - m1 * m2 + m2 * rr * ra, k0 = d2 * m5 - m1 * m1 + m1 * rr * ra * 2 - m0 * ra * ra;
  const float h = k1 * k1 - k0 * k2;
  if (h < 0 || d2 <= 0) {
    if (d2 > 0) return false;
  }
  else if (std::abs(k2) > 1e-20f) {
    const float y = (-std::sqrt(h) - k1) / k2, z = m1 - ra * rr + y * m2;
    if (z > 0 && z < d2) x = y;
  }
  if (x > 1e29f) {
    const float h1 = m3 * m3 - m5 + ra * ra, h2 = m6 * m6 - m7 + rb * rb;
    if (h1 > 0) x = -m3 - std::sqrt(h1);
    if (h2 > 0) x = std::min(x, -m6 - std::sqrt(h2));
  }
  if (x > 1e29f) return false;
  t = (x + shift) / dl;
  return t >= tmin && t <= tmax;
}

namespace {

struct GeometryInfo {
  const Primitive *primitives;
  bool opaque, boxes;
};

struct SceneInfo {
  RTCScene scene = nullptr;
  std::vector<std::unique_ptr<GeometryInfo>> geometry;
  std::vector<std::unique_ptr<float[]>> vertices;
  bool allOpaque = true;
  std::vector<SceneInfo *> parts;  // Of a top level.
};

// A ray keeps what the shader has seen of it so far.
struct Query : RTCRayQueryContext {
  float first;               // Where the ray started. A primitive is only reported at its first hit after that.
  const uint32_t *last;
  float lastT;
  bool onlyOpaque, resume, skipBoxes;
};

bool rejected(const Query &q, const GeometryInfo &g, uint32_t instance, uint32_t geometry, uint32_t primitive, float t)
{
  if (q.onlyOpaque) return !g.opaque;
  if (!q.resume) return false;
  if (t > q.lastT) return false;
  // Hits at the same distance follow each other by their numbers.
  if (t < q.lastT) return true;
  return std::tie(instance, geometry, primitive) <= std::tie(q.last[0], q.last[1], q.last[2]);
}

void filter(const RTCFilterFunctionNArguments *a)
{
  if (a->valid[0] != -1) return;
  const Query &q = *static_cast<const Query *>(a->context);
  const RTCHit *hit = reinterpret_cast<const RTCHit *>(a->hit);
  const RTCRay *ray = reinterpret_cast<const RTCRay *>(a->ray);
  if (rejected(q, *static_cast<const GeometryInfo *>(a->geometryUserPtr), hit->instID[0], hit->geomID, hit->primID, ray->tfar)) a->valid[0] = 0;
}

bool hitBox(const RTCRay &ray, const Query &q, const GeometryInfo &g, uint32_t instance, uint32_t geometry, uint32_t primitive, float &t)
{
  if (q.skipBoxes) return false;
  const Primitive &p = g.primitives[primitive];
  const Vec o{ray.org_x, ray.org_y, ray.org_z}, d{ray.dir_x, ray.dir_y, ray.dir_z};
  if (!((p.mat & PRIM_SPHERE) ? hitSphere(p, o, d, q.first, ray.tfar, t) : hitCurve(p, o, d, q.first, ray.tfar, t))) return false;
  return t >= ray.tnear && !rejected(q, g, instance, geometry, primitive, t);
}

void intersectBox(const RTCIntersectFunctionNArguments *a)
{
  if (a->valid[0] != -1) return;
  RTCRayHit &r = *reinterpret_cast<RTCRayHit *>(a->rayhit);
  float t;
  if (!hitBox(r.ray, *static_cast<const Query *>(a->context), *static_cast<const GeometryInfo *>(a->geometryUserPtr), a->context->instID[0], a->geomID, a->primID, t)) return;
  r.ray.tfar = t;
  r.hit.u = r.hit.v = 0;
  r.hit.geomID = a->geomID;
  r.hit.primID = a->primID;
  r.hit.instID[0] = a->context->instID[0];
}

void occludedBox(const RTCOccludedFunctionNArguments *a)
{
  if (a->valid[0] != -1) return;
  RTCRay &r = *reinterpret_cast<RTCRay *>(a->ray);
  float t;
  if (hitBox(r, *static_cast<const Query *>(a->context), *static_cast<const GeometryInfo *>(a->geometryUserPtr), a->context->instID[0], a->geomID, a->primID, t)) r.tfar = -FLT_MAX;
}

struct Sampler {
  bool linear;
  CpuWrap wrap;
};

float halfToFloat(uint16_t h)
{
  const uint32_t e = (h >> 10) & 31, m = h & 1023, s = uint32_t(h & 0x8000) << 16;
  uint32_t u;
  if (e == 0) {
    const float f = float(m) * 5.9604644775390625e-8f;
    return s ? -f : f;
  }
  u = s | (e == 31 ? 0x7f800000 | m << 13 : (e + 112) << 23 | m << 13);
  float f;
  memcpy(&f, &u, 4);
  return f;
}

int wrapped(int i, int n, CpuWrap w)
{
  switch (w) {
    case CpuWrap::Repeat: i %= n; return i < 0 ? i + n : i;
    case CpuWrap::Mirror: i %= 2 * n; i = i < 0 ? i + 2 * n : i; return i < n ? i : 2 * n - 1 - i;
    case CpuWrap::Clamp: return std::clamp(i, 0, n - 1);
    default: return i < 0 || i >= n ? -1 : i;
  }
}

// Four channels for images, one for volumes and tables.
template<int DIM, int CHANNELS> struct Texture : CppPrelude::ITexture {
  int size[3] = {1, 1, 1};
  bool bytes = false;
  std::vector<uint8_t> byteTexels;
  std::vector<float> floats;
  float table[256];   // Bytes to colors.
  float alpha[256];

  void fetch(int x, int y, int z, float w, float *out) const
  {
    if (x < 0 || y < 0 || z < 0) return;
    const size_t i = (size_t(z) * size_t(size[1]) + size_t(y)) * size_t(size[0]) + size_t(x);
    if (bytes) {
      const uint8_t *p = &byteTexels[i * 4];
      for (int c = 0; c < std::min(CHANNELS, 3); c++) out[c] += table[p[c]] * w;
      if constexpr (CHANNELS == 4) out[3] += alpha[p[3]] * w;
    }
    else {
      for (int c = 0; c < CHANNELS; c++) out[c] += floats[i * CHANNELS + size_t(c)] * w;
    }
  }
  CppPrelude::TextureDimensions GetDimensions(int) override
  {
    CppPrelude::TextureDimensions d;
    d.reset();
    d.shape = DIM == 2 ? CppPrelude::SLANG_TEXTURE_2D : CppPrelude::SLANG_TEXTURE_3D;
    d.width = uint32_t(size[0]);
    d.height = uint32_t(size[1]);
    d.depth = uint32_t(size[2]);
    d.numberOfLevels = 1;
    return d;
  }
  void Load(const int32_t *v, void *out, size_t n) override
  {
    float r[4] = {};
    if (v[0] >= 0 && v[1] >= 0 && v[0] < size[0] && v[1] < size[1] && (DIM == 2 || (v[2] >= 0 && v[2] < size[2]))) fetch(v[0], v[1], DIM == 3 ? v[2] : 0, 1, r);
    memcpy(out, r, std::min(n, sizeof(r)));
  }
  void Sample(CppPrelude::SamplerState s, const float *at, void *out, size_t n) override { SampleLevel(s, at, 0, out, n); }
  void SampleLevel(CppPrelude::SamplerState state, const float *at, float, void *out, size_t n) override
  {
    const Sampler &s = *reinterpret_cast<const Sampler *>(state.state);
    float r[4] = {};
    if (!s.linear) {
      int i[3] = {};
      for (int k = 0; k < DIM; k++) i[k] = wrapped(whole(at[k] * float(size[k])), size[k], s.wrap);
      fetch(i[0], i[1], i[2], 1, r);
    }
    else {
      int i[3][2] = {};
      float f[3] = {};
      for (int k = 0; k < DIM; k++) {
        const float x = at[k] * float(size[k]) - 0.5f;
        const int b = whole(x);
        f[k] = x - float(b);
        i[k][0] = wrapped(b, size[k], s.wrap);
        i[k][1] = wrapped(b + 1, size[k], s.wrap);
      }
      for (int k = 0; k < (DIM == 3 ? 8 : 4); k++) {
        const int a = k & 1, b = (k >> 1) & 1, c = k >> 2;
        const float w = (a ? f[0] : 1 - f[0]) * (b ? f[1] : 1 - f[1]) * (DIM == 3 ? (c ? f[2] : 1 - f[2]) : 1);
        if (w > 0) fetch(i[0][a], i[1][b], DIM == 3 ? i[2][c] : 0, w, r);
      }
    }
    memcpy(out, r, std::min(n, sizeof(r)));
  }
  static int whole(float x) { return std::isfinite(x) && std::abs(x) < 1e9f ? int(std::floor(x)) : 0; }
};

SceneInfo *current = nullptr;

// The hit after the last one. Kinds: 0 none, 1 opaque and 2 other triangle, 3 opaque and 4 other box.
void trace(const float *in, unsigned mask, unsigned flags, const unsigned *last, float *hit, unsigned *id)
{
  const bool anyOpaque = flags & 1, all = flags & 2;
  SceneInfo &scene = *current;
  Query q;
  rtcInitRayQueryContext(&q);
  q.first = in[8];
  q.last = last;
  q.lastT = in[6];
  q.onlyOpaque = false;
  q.skipBoxes = flags & 4;
  q.resume = last[3] != 0;
  RTCRayHit r;
  r.ray = {in[0], in[1], in[2], q.resume ? std::max(in[8], in[6] * (1 - 4e-7f)) : in[6], in[3], in[4], in[5], 0, in[7], mask, 0, 0};
  id[0] = id[1] = id[2] = 0xffffffffu;
  id[3] = 0;
  hit[0] = in[7];
  hit[1] = hit[2] = 0;
  if (anyOpaque && !all && !q.resume) {
    RTCOccludedArguments a;
    rtcInitOccludedArguments(&a);
    a.context = &q;
    a.feature_mask = RTC_FEATURE_FLAG_ALL;
    if (!scene.allOpaque) {
      q.onlyOpaque = true;
      a.flags = RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER;
      a.filter = filter;
    }
    rtcOccluded1(scene.scene, &r.ray, &a);
    if (r.ray.tfar < 0) {
      id[0] = id[1] = id[2] = 0;
      id[3] = 1;
      return;
    }
    if (scene.allOpaque) return;
    q.onlyOpaque = false;
    r.ray.tfar = in[7];
  }
  r.hit.geomID = r.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
  RTCIntersectArguments a;
  rtcInitIntersectArguments(&a);
  a.context = &q;
  a.feature_mask = RTC_FEATURE_FLAG_ALL;
  if (q.resume) {
    a.flags = RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER;
    a.filter = filter;
  }
  rtcIntersect1(scene.scene, &r, &a);
  if (r.hit.geomID == RTC_INVALID_GEOMETRY_ID) return;
  const GeometryInfo &g = *scene.parts[r.hit.instID[0]]->geometry[r.hit.geomID];
  id[0] = r.hit.instID[0];
  id[1] = r.hit.geomID;
  id[2] = r.hit.primID;
  id[3] = g.boxes ? (g.opaque && !all ? 3 : 4) : (g.opaque && !all ? 1 : 2);
  hit[0] = r.ray.tfar;
  hit[1] = r.hit.u;
  hit[2] = r.hit.v;
}

class Device : public CpuDevice {
 public:
  Device()
  {
    device_ = rtcNewDevice("verbose=0");
    if (!device_) {
      throw std::runtime_error("Embree could not start");
    }
  }
  ~Device() override
  {
    code_.reset();
    rtcReleaseDevice(device_);
  }

  void *bottomLevel(const std::vector<CpuGeometry> &g) override
  {
    auto s = std::make_unique<SceneInfo>();
    s->scene = rtcNewScene(device_);
    rtcSetSceneFlags(s->scene, RTC_SCENE_FLAG_ROBUST | RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS);
    rtcSetSceneBuildQuality(s->scene, RTC_BUILD_QUALITY_HIGH);
    for (size_t i = 0; i < g.size(); i++) {
      const CpuGeometry &x = g[i];
      s->geometry.push_back(std::make_unique<GeometryInfo>(GeometryInfo{static_cast<const Primitive *>(x.primitives), x.opaque, x.boxes}));
      if (!x.count) continue;
      s->allOpaque = s->allOpaque && x.opaque;
      RTCGeometry geo = rtcNewGeometry(device_, x.boxes ? RTC_GEOMETRY_TYPE_USER : RTC_GEOMETRY_TYPE_TRIANGLE);
      if (x.boxes) {
        rtcSetGeometryUserPrimitiveCount(geo, x.count);
        rtcSetGeometryBoundsFunction(geo, [](const RTCBoundsFunctionArguments *a) {
          const Primitive *p = static_cast<const GeometryInfo *>(a->geometryUserPtr)->primitives + a->primID;
          const float *q = p->p0, *e = p->e1;
          const bool sphere = p->mat & PRIM_SPHERE;
          float lo[3], hi[3];
          for (int k = 0; k < 3; k++) {
            const float r0 = sphere ? p->e1[0] : p->e2[0], r1 = p->e2[1], c1 = q[k] + e[k];
            lo[k] = sphere ? q[k] - r0 : std::min(q[k] - r0, c1 - r1);
            hi[k] = sphere ? q[k] + r0 : std::max(q[k] + r0, c1 + r1);
            const float pad = 1e-6f * std::max(std::abs(lo[k]), std::abs(hi[k]));
            lo[k] -= pad;
            hi[k] += pad;
          }
          *a->bounds_o = {lo[0], lo[1], lo[2], 0, hi[0], hi[1], hi[2], 0};
        }, nullptr);
        rtcSetGeometryIntersectFunction(geo, intersectBox);
        rtcSetGeometryOccludedFunction(geo, occludedBox);
      }
      else {
        // Embree reads 16 bytes for each vertex, so there is room after the last one.
        auto copy = std::make_unique<float[]>(size_t(x.count) * 9 + 4);
        memcpy(copy.get(), x.vertices, size_t(x.count) * 36);
        rtcSetSharedGeometryBuffer(geo, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3, copy.get(), 0, 12, size_t(x.count) * 3);
        uint32_t *index = static_cast<uint32_t *>(rtcSetNewGeometryBuffer(geo, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, 12, x.count));
        for (uint32_t k = 0; k < x.count * 3; k++) index[k] = k;
        s->vertices.push_back(std::move(copy));
      }
      rtcSetGeometryUserData(geo, s->geometry.back().get());
      rtcSetGeometryMask(geo, 0xffffffffu);
      rtcCommitGeometry(geo);
      rtcAttachGeometryByID(s->scene, geo, uint32_t(i));
      rtcReleaseGeometry(geo);
    }
    rtcCommitScene(s->scene);
    return s.release();
  }

  void *topLevel(const std::vector<CpuInstance> &g) override
  {
    auto s = std::make_unique<SceneInfo>();
    s->scene = rtcNewScene(device_);
    rtcSetSceneFlags(s->scene, RTC_SCENE_FLAG_ROBUST | RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS);
    for (size_t i = 0; i < g.size(); i++) {
      SceneInfo *part = static_cast<SceneInfo *>(g[i].geometry);
      s->parts.push_back(part);
      s->allOpaque = s->allOpaque && part->allOpaque;
      RTCGeometry geo = rtcNewGeometry(device_, RTC_GEOMETRY_TYPE_INSTANCE);
      rtcSetGeometryInstancedScene(geo, part->scene);
      rtcSetGeometryTransform(geo, 0, RTC_FORMAT_FLOAT3X4_ROW_MAJOR, g[i].transform);
      rtcSetGeometryMask(geo, g[i].mask);
      rtcCommitGeometry(geo);
      rtcAttachGeometryByID(s->scene, geo, uint32_t(i));
      rtcReleaseGeometry(geo);
    }
    rtcCommitScene(s->scene);
    return s.release();
  }

  void destroyLevel(void *scene) override
  {
    SceneInfo *s = static_cast<SceneInfo *>(scene);
    rtcReleaseScene(s->scene);
    delete s;
  }
  void useScene(void *scene) override { current = static_cast<SceneInfo *>(scene); }

  void *texture(CpuFormat format, uint32_t w, uint32_t h, uint32_t d, const void *texels) override
  {
    const size_t n = size_t(w) * h * d;
    const auto finish = [&](auto t) -> void * {
      t->size[0] = int(w);
      t->size[1] = int(h);
      t->size[2] = int(d);
      void *r = static_cast<CppPrelude::ITexture *>(t.get());
      textures_.push_back(std::move(t));
      return r;
    };
    if (format == CpuFormat::Half || format == CpuFormat::Float) {
      auto t = std::make_shared<Texture<3, 1>>();
      t->floats.resize(n);
      if (format == CpuFormat::Float) memcpy(t->floats.data(), texels, n * 4);
      else for (size_t i = 0; i < n; i++) t->floats[i] = halfToFloat(static_cast<const uint16_t *>(texels)[i]);
      return finish(t);
    }
    auto t = std::make_shared<Texture<2, 4>>();
    if (format == CpuFormat::RgbaFloat) {
      t->floats.resize(n * 4);
      memcpy(t->floats.data(), texels, n * 16);
    }
    else {
      t->bytes = true;
      t->byteTexels.resize(n * 4);
      memcpy(t->byteTexels.data(), texels, n * 4);
      for (int i = 0; i < 256; i++) {
        const float c = float(i) / 255;
        t->alpha[i] = c;
        t->table[i] = format == CpuFormat::Rgba8 ? c : c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
      }
    }
    return finish(t);
  }

  void *sampler(bool linear, CpuWrap wrap) override
  {
    samplers_.push_back(std::make_unique<Sampler>(Sampler{linear, wrap}));
    return samplers_.back().get();
  }

  void compile(const std::string &source, const std::vector<std::string> &entries, const std::string &cache) override
  {
#define F(name) {#name, reinterpret_cast<void *>(static_cast<float (*)(float)>(::name))}
    const std::map<std::string, void *> functions = {
        {"brenderTrace", reinterpret_cast<void *>(&trace)}, F(ceilf), F(floorf), F(roundf), F(sinf), F(cosf), F(tanf), F(asinf), F(acosf), F(atanf), F(sinhf), F(coshf), F(tanhf), F(log2f), F(logf),
        F(log10f), F(exp2f), F(expf), F(truncf), F(sqrtf), F(asinhf), F(acoshf), F(atanhf),
        {"powf", reinterpret_cast<void *>(static_cast<float (*)(float, float)>(::powf))}, {"fmodf", reinterpret_cast<void *>(static_cast<float (*)(float, float)>(::fmodf))},
        {"remainderf", reinterpret_cast<void *>(static_cast<float (*)(float, float)>(::remainderf))}, {"atan2f", reinterpret_cast<void *>(static_cast<float (*)(float, float)>(::atan2f))},
        {"modff", reinterpret_cast<void *>(static_cast<float (*)(float, float *)>(::modff))}, {"frexp", reinterpret_cast<void *>(static_cast<double (*)(double, int *)>(::frexp))},
        {"memcpy", reinterpret_cast<void *>(&::memcpy)}, {"memset", reinterpret_cast<void *>(&::memset)}, {"memmove", reinterpret_cast<void *>(&::memmove)}};
#undef F
    code_.reset(compileCpu(source, functions, cache));
    for (const std::string &e : entries) entries_[e] = reinterpret_cast<Entry>(code_->find(e + "_Group"));
  }

  void dispatch(const std::string &entry, uint32_t x, uint32_t y, uint32_t z, void *globals, const std::atomic<bool> *cancel) override
  {
    const Entry run = entries_.at(entry);
    const uint64_t n = uint64_t(x) * y * z;
    std::atomic<uint64_t> next = 0;
    const uint64_t step = std::max<uint64_t>(1, std::min<uint64_t>(n / 4096, 64));
    const auto work = [&] {
      _mm_setcsr(_mm_getcsr() | 0x8040);  // Tiny numbers count as zero, as on graphics cards.
      for (;;) {
        const uint64_t first = next.fetch_add(step);
        if (first >= n || (cancel && *cancel)) break;
        for (uint64_t i = first; i < std::min(first + step, n); i++) {
          CppPrelude::ComputeVaryingInput v{};
          v.startGroupID = {uint32_t(i % x), uint32_t(i / x % y), uint32_t(i / x / y)};
          run(&v, nullptr, globals);
        }
      }
    };
    // The desktop stays usable: these threads only take what others leave.
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); i++) {
      threads.emplace_back([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        work();
      });
    }
    for (std::thread &t : threads) t.join();
  }

 private:
  using Entry = void (*)(CppPrelude::ComputeVaryingInput *, void *, void *);
  RTCDevice device_;
  std::vector<std::shared_ptr<CppPrelude::ITexture>> textures_;
  std::vector<std::unique_ptr<Sampler>> samplers_;
  std::unique_ptr<CpuCode> code_;
  std::map<std::string, Entry> entries_;
};

}  // namespace

}  // namespace brw

extern "C" __declspec(dllexport) brw::CpuDevice *createCpuDevice()
{
  return new brw::Device();
}
