#include "Geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <execution>
#include <map>
#include <numeric>

#include <glm/gtc/quaternion.hpp>

namespace brw {

static constexpr uint32_t NONE = 0xffffffffu;
// More copies than this are drawn as instances of one mesh, fewer are merged, which traces faster.
static constexpr size_t MAX_COPIED = 200000;

uint32_t octEncode(vec3 v)
{
  const float l = std::abs(v.x) + std::abs(v.y) + std::abs(v.z);
  if (!(l > 0)) {
    return 0;
  }
  v /= l;
  vec2 e(v.x, v.y);
  if (v.z < 0) {
    e = vec2((1 - std::abs(v.y)) * (v.x >= 0 ? 1.0f : -1.0f), (1 - std::abs(v.x)) * (v.y >= 0 ? 1.0f : -1.0f));
  }
  const auto q = [](float f) { return uint32_t(int(std::lround(std::clamp(f, -1.0f, 1.0f) * 32767.0f))) & 0xffffu; };
  return q(e.x) | (q(e.y) << 16);
}

static void rows(const mat4 &m, vec4 *r)
{
  for (int i = 0; i < 3; i++) {
    r[i] = vec4(m[0][i], m[1][i], m[2][i], m[3][i]);
  }
}

template<typename F> static void parallel(size_t n, const F &f)
{
  constexpr size_t block = 4096;
  if (n <= block) {
    for (size_t i = 0; i < n; i++) f(i);
    return;
  }
  std::vector<size_t> blocks((n + block - 1) / block);
  std::iota(blocks.begin(), blocks.end(), size_t(0));
  std::for_each(std::execution::par, blocks.begin(), blocks.end(), [&](size_t b) {
    for (size_t i = b * block; i < std::min(n, (b + 1) * block); i++) f(i);
  });
}

// Rotation, scale and position are blended apart, like transform_motion_array_interpolate() in Cycles.
mat4 interpolateMatrix(const std::vector<mat4> &steps, float time)
{
  if (steps.size() == 1) {
    return steps[0];
  }
  const float x = std::clamp(time, 0.0f, 1.0f) * float(steps.size() - 1);
  const size_t i = std::min(size_t(x), steps.size() - 2);
  const float t = x - float(i);
  const mat4 &a = steps[i], &b = steps[i + 1];
  if (a == b) {
    return a;
  }
  const auto split = [](const mat4 &m, glm::quat &q, mat3 &s) {
    // Polar decomposition.
    mat3 r(m);
    if (std::abs(glm::determinant(r)) < 1e-20f) return false;
    for (int k = 0; k < 20; k++) {
      const mat3 next = 0.5f * (r + glm::transpose(glm::inverse(r)));
      const mat3 d = next - r;
      r = next;
      if (glm::dot(d[0], d[0]) + glm::dot(d[1], d[1]) + glm::dot(d[2], d[2]) < 1e-10f) break;
    }
    if (glm::determinant(r) < 0) r = -r;
    q = glm::normalize(glm::quat_cast(r));
    s = glm::transpose(r) * mat3(m);
    return true;
  };
  glm::quat qa, qb;
  mat3 sa, sb;
  mat4 r;
  if (split(a, qa, sa) && split(b, qb, sb)) {
    r = mat4(glm::mat3_cast(glm::slerp(qa, qb, t)) * (sa * (1 - t) + sb * t));
  }
  else {
    r = a * (1 - t) + b * t;
  }
  r[3] = vec4(glm::mix(vec3(a[3]), vec3(b[3]), t), 1);
  return r;
}

static const std::vector<vec3> &interpolate(const std::vector<std::vector<vec3>> &steps, float time, std::vector<vec3> &buffer)
{
  const float x = std::clamp(time, 0.0f, 1.0f) * float(steps.size() - 1);
  const size_t i = std::min(size_t(x), steps.size() - 2);
  const float t = x - float(i);
  buffer.resize(steps[i].size());
  parallel(buffer.size(), [&](size_t k) { buffer[k] = glm::mix(steps[i][k], steps[i + 1][k], t); });
  return buffer;
}

const std::vector<vec3> &SceneGeometry::positions(const Object &o, std::vector<vec3> &buffer) const
{
  const auto pick = [&](const auto &g) -> const std::vector<vec3> & { return g.motion.empty() ? g.positions : interpolate(g.motion, time_, buffer); };
  switch (o.shape) {
    case Shape::Points: return pick(scene_->points[size_t(o.mesh)]);
    case Shape::Curves: return pick(scene_->curves[size_t(o.mesh)]);
    default: return pick(scene_->meshes[size_t(o.mesh)]);
  }
}

void SceneGeometry::setTransform(size_t object, const mat4 &m)
{
  rows(m, objects[object].toWorld);
  rows(glm::inverse(m), objects[object].toObject);
}

// Cryptomatte names things by MurmurHash3, turned into a number that is neither infinite nor tiny.
float cryptomatteId(const std::string &name)
{
  const auto turn = [](uint32_t x, int r) { return (x << r) | (x >> (32 - r)); };
  const uint8_t *data = reinterpret_cast<const uint8_t *>(name.data());
  const size_t blocks = name.size() / 4;
  uint32_t h = 0;
  const auto mix = [&](uint32_t k) { return turn(k * 0xcc9e2d51u, 15) * 0x1b873593u; };
  for (size_t i = 0; i < blocks; i++) {
    uint32_t k;
    memcpy(&k, data + i * 4, 4);
    h = turn(h ^ mix(k), 13) * 5 + 0xe6546b64u;
  }
  uint32_t k = 0;
  for (size_t i = name.size() & 3; i > 0; i--) k = (k << 8) | data[blocks * 4 + i - 1];
  h ^= mix(k) ^ uint32_t(name.size());
  h = (h ^ (h >> 16)) * 0x85ebca6bu;
  h = (h ^ (h >> 13)) * 0xc2b2ae35u;
  h ^= h >> 16;
  const uint32_t bits = (h & 0x807fffffu) | (std::clamp((h >> 23) & 255u, 1u, 254u) << 23);
  float f;
  memcpy(&f, &bits, 4);
  return f;
}

// Bits of the ray mask that see an object. Shadow catchers have one more, for rays that see nothing else.
static uint32_t rayMask(const Object &o)
{
  return o.visibility && o.shadowCatcher ? o.visibility | 64 : o.visibility;
}

void SceneGeometry::build(Scene &scene, const Input &in)
{
  scene_ = &scene;
  in_ = in;
  const std::vector<int> &map = *in.materialMap;
  const auto materialOf = [&](const Object &o, uint32_t slot) { return size_t(map[size_t(o.slots[std::min(size_t(slot), o.slots.size() - 1)])]); };

  objects.reserve(scene.objects.size() + 1);
  extra.reserve(scene.objects.size() * scene.objectAttributes.size());
  for (const Object &o : scene.objects) {
    GObject g{};
    uint32_t h = 2166136261u;
    for (char ch : o.name) {
      h = (h ^ uint8_t(ch)) * 16777619u;
    }
    g.random = o.random >= 0 ? o.random : float(h >> 8) / 16777216.0f;
    g.passIndex = float(o.passIndex);
    g.color = o.color;
    g.generated = o.instanceGenerated;
    g.uv = o.instanceUv;
    g.flags = (o.holdout ? OBJ_HOLDOUT : 0) | (o.shadowCatcher ? OBJ_SHADOW_CATCHER : 0);
    hasHoldout |= o.holdout;
    hasShadowCatcher |= o.shadowCatcher;
    g.values = uint32_t(extra.size());
    extra.insert(extra.end(), o.values.begin(), o.values.end());
    g.particle = -1;
    if (o.particle >= 0) {
      const Particle &p = scene.particles[size_t(o.particle)];
      g.particle = int32_t(extra.size());
      extra.push_back(vec4(p.index, p.age, p.lifetime, p.size));
      extra.push_back(vec4(p.location, 0));
      extra.push_back(vec4(p.velocity, 0));
      extra.push_back(vec4(p.angularVelocity, 0));
    }
    g.receiverSet = uint32_t(o.lightSets[0]);
    g.blockerSet = uint32_t(o.lightSets[2]);
    memcpy(g.lightSets, &o.lightSets[1], 8);
    memcpy(g.shadowSets, &o.lightSets[3], 8);
    g.cryptoObject = cryptomatteId(o.name);
    g.cryptoAsset = cryptomatteId(o.asset.empty() ? o.name : o.asset);
    g.lightGroup = uint32_t(o.lightGroup);
    hasLightLinking |= o.lightSets[0] || o.lightSets[2] || ~o.lightSets[1] || ~o.lightSets[3];
    objects.push_back(g);
    setTransform(objects.size() - 1, o.matrix);
  }
  for (const Light &l : scene.lights) {
    hasLightLinking |= l.lightSets[0] || l.lightSets[2] || ~l.lightSets[1] || ~l.lightSets[3];
  }

  // Objects with the same geometry and materials.
  struct Key {
    int shape, mesh;
    std::vector<size_t> materials;
    bool operator<(const Key &k) const { return std::tie(shape, mesh, materials) < std::tie(k.shape, k.mesh, k.materials); }
  };
  std::map<Key, std::vector<uint32_t>> batches;
  for (size_t i = 0; i < scene.objects.size(); i++) {
    const Object &o = scene.objects[i];
    if (!o.visibility) {
      continue;
    }
    Key k{int(o.shape), o.mesh, {}};
    for (int s : o.slots) k.materials.push_back(size_t(map[size_t(s)]));
    batches[k].push_back(uint32_t(i));
  }

  size_t total = 0;
  const auto addPart = [&](uint32_t object, bool local, std::vector<uint32_t> index, std::vector<Segment> segments, size_t count) {
    Part p;
    p.object = object;
    p.first = uint32_t(total);
    p.index = std::move(index);
    p.local = local;
    parts_.push_back(std::move(p));
    segments_.push_back(std::move(segments));
    total += count;
  };
  const auto triangleLists = [&](const Object &o) {
    const Mesh &m = scene.meshes[size_t(o.mesh)];
    std::array<std::vector<uint32_t>, 2> r;
    for (size_t t = 0; t < m.tris.size(); t++) {
      r[in.transparent[materialOf(o, m.triSlot[t])] ? 1 : 0].push_back(uint32_t(t));
    }
    return r;
  };
  const auto uniform = [](const mat4 &m) {
    const float a = glm::length(vec3(m[0])), b = glm::length(vec3(m[1])), c = glm::length(vec3(m[2]));
    const float e = 1e-3f * std::max({a, b, c});
    return std::abs(a - b) < e && std::abs(a - c) < e && std::abs(glm::dot(vec3(m[0]), vec3(m[1]))) < e * a && std::abs(glm::dot(vec3(m[0]), vec3(m[2]))) < e * a && std::abs(glm::dot(vec3(m[1]), vec3(m[2]))) < e * a;
  };

  std::map<uint32_t, std::vector<uint32_t>> merged;  // Meshes in world space by visibility.
  const auto addInstance = [&](uint32_t b, int object, uint32_t mask, uint32_t source) {
    tlas.push_back({b, object, mask});
    instances.push_back({blas[b].first[0], blas[b].first[1], source, 0});
  };
  for (auto &[key, users] : batches) {
    const Object &o = scene.objects[users[0]];
    bool moving = false, emissive = false, even = true;
    for (uint32_t u : users) {
      moving |= !scene.objects[u].motion.empty();
      even = even && uniform(scene.objects[u].matrix);
    }
    for (size_t m : key.materials) emissive |= in.emissive[m] != 0;
    if (o.shape == Shape::Mesh) {
      const Mesh &m = scene.meshes[size_t(o.mesh)];
      moving |= !m.motion.empty();
      // Lights inside merged meshes can be sampled, so those are copied more often.
      if (!moving && (users.size() - 1) * m.tris.size() <= MAX_COPIED * (emissive ? 8 : 1)) {
        for (uint32_t u : users) merged[rayMask(scene.objects[u])].push_back(u);
        continue;
      }
      hasLocal = true;
      const auto lists = triangleLists(o);
      BlasInput b;
      b.deforms = !m.motion.empty();
      for (int k = 0; k < 2; k++) {
        b.first[k] = uint32_t(total);
        b.count[k] = uint32_t(lists[size_t(k)].size());
        if (b.count[k]) addPart(users[0], true, lists[size_t(k)], {}, lists[size_t(k)].size());
      }
      blas.push_back(b);
      for (uint32_t u : users) addInstance(uint32_t(blas.size() - 1), int(u), rayMask(scene.objects[u]), u);
      moves |= moving;
      continue;
    }

    std::vector<Segment> segments;
    size_t count = 0;
    bool deforms = false;
    if (o.shape == Shape::Points) {
      const PointCloud &p = scene.points[size_t(o.mesh)];
      count = p.positions.size();
      deforms = !p.motion.empty();
      hasSpheres = true;
    }
    else {
      const Curves &c = scene.curves[size_t(o.mesh)];
      deforms = !c.motion.empty();
      hasCurves = true;
      // Straight parts need fewer pieces.
      const int most = 1 << scene.curveSubdivisions;
      for (size_t i = 0; i + 1 < c.offsets.size(); i++) {
        for (int p = c.offsets[i]; p + 1 < c.offsets[i + 1]; p++) {
          const vec3 a = c.positions[size_t(p)], b = c.positions[size_t(p + 1)];
          const vec3 before = p > c.offsets[i] ? a - c.positions[size_t(p - 1)] : b - a, after = p + 2 < c.offsets[i + 1] ? c.positions[size_t(p + 2)] - b : b - a;
          const vec3 d = b - a;
          const auto angle = [](vec3 x, vec3 y) { const float l = glm::length(x) * glm::length(y); return l > 0 ? std::acos(std::clamp(glm::dot(x, y) / l, -1.0f, 1.0f)) : 0.0f; };
          const float bend = std::max(angle(before, d), angle(d, after));
          const int n = std::clamp(int(std::ceil(bend / 0.08f)), 1, most);
          for (int k = 0; k < n; k++) segments.push_back({uint32_t(i), uint32_t(p), float(k) / float(n), float(k + 1) / float(n)});
        }
      }
      count = segments.size();
    }
    if (!count) {
      continue;
    }
    // Cycles gives curves and points one material per object, except for particle hair.
    size_t transparent = 0;
    for (size_t m : key.materials) transparent |= in.transparent[m];
    moving |= deforms;
    const bool local = moving || !even || (users.size() - 1) * count > MAX_COPIED;
    hasLocal |= local;
    moves |= moving;
    for (size_t u = 0; u < (local ? 1 : users.size()); u++) {
      total += total & 1;  // Boxes have to start at a multiple of eight bytes.
      BlasInput b;
      b.boxes = true;
      b.deforms = deforms;
      b.first[0] = b.first[1] = uint32_t(total);
      b.count[transparent ? 1 : 0] = uint32_t(count);
      addPart(users[u], local, {}, segments, count);
      blas.push_back(b);
      if (!local) addInstance(uint32_t(blas.size() - 1), -1, rayMask(scene.objects[users[u]]), NONE);
    }
    if (local) {
      for (uint32_t u : users) addInstance(uint32_t(blas.size() - 1), int(u), rayMask(scene.objects[u]), u);
    }
  }
  for (auto &[mask, users] : merged) {
    std::vector<std::array<std::vector<uint32_t>, 2>> lists;
    for (uint32_t u : users) lists.push_back(triangleLists(scene.objects[u]));
    BlasInput b;
    for (int k = 0; k < 2; k++) {
      b.first[k] = uint32_t(total);
      for (size_t u = 0; u < users.size(); u++) {
        const size_t n = lists[u][size_t(k)].size();
        if (n) addPart(users[u], false, std::move(lists[u][size_t(k)]), {}, n);
      }
      b.count[k] = uint32_t(total) - b.first[k];
    }
    blas.push_back(b);
    addInstance(uint32_t(blas.size() - 1), -1, mask, NONE);
  }
  if (!total) {
    scene.warn("the scene has no visible geometry");
    total = 1;
    BlasInput b;
    b.count[0] = 1;
    blas.push_back(b);
    addInstance(uint32_t(blas.size() - 1), -1, 0, NONE);
    if (objects.empty()) objects.push_back({});
  }

  tris.assign(total, GTri{});
  for (GTri &t : tris) t.light = NONE;
  vertices.assign(total * 9, 0.0f);
  attributes.assign(in.attributes->size() * total * 3, vec4(0));
  for (size_t i = 0; i < parts_.size(); i++) {
    const Shape shape = scene.objects[parts_[i].object].shape;
    if (shape == Shape::Mesh) fillTriangles(parts_[i]);
    else if (shape == Shape::Points) fillSpheres(parts_[i]);
    else fillCurves(parts_[i], segments_[i]);
  }
  moves |= !scene.camera.motion.empty();
}

static std::vector<vec3> vertexNormals(const Mesh &m)
{
  std::vector<vec3> r(m.positions.size(), vec3(0));
  for (const uvec3 &t : m.tris) {
    const vec3 p[3] = {m.positions[t.x], m.positions[t.y], m.positions[t.z]};
    const vec3 c = glm::cross(p[1] - p[0], p[2] - p[0]);
    if (glm::dot(c, c) == 0) continue;
    for (int k = 0; k < 3; k++) {
      const vec3 a = glm::normalize(p[(k + 1) % 3] - p[k]), b = glm::normalize(p[(k + 2) % 3] - p[k]);
      r[t[k]] += glm::normalize(c) * std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f));
    }
  }
  for (vec3 &n : r) n = glm::dot(n, n) > 0 ? glm::normalize(n) : vec3(0, 0, 1);
  return r;
}

void SceneGeometry::displace(const std::vector<vec4> &offsets)
{
  std::map<int, uint32_t> owner;  // The first object with a mesh decides, like in Cycles.
  std::map<int, std::vector<vec4>> sums;
  for (const Part &p : parts_) {
    const Object &o = scene_->objects[p.object];
    if (o.shape != Shape::Mesh || owner.emplace(o.mesh, p.object).first->second != p.object) continue;
    const Mesh &m = scene_->meshes[size_t(o.mesh)];
    std::vector<vec4> &sum = sums[o.mesh];
    sum.resize(m.positions.size(), vec4(0));
    const bool flip = !p.local && glm::determinant(mat3(o.matrix)) < 0;
    for (size_t i = 0; i < p.index.size(); i++) {
      const int corner[3] = {0, flip ? 2 : 1, flip ? 1 : 2};
      for (int k = 0; k < 3; k++) {
        const vec4 &d = offsets[(p.first + i) * 3 + size_t(k)];
        if (std::isfinite(d.x + d.y + d.z)) sum[m.tris[p.index[i]][corner[k]]] += d;
      }
    }
  }
  for (const auto &[index, sum] : sums) {
    Mesh &m = scene_->meshes[size_t(index)];
    if (std::none_of(sum.begin(), sum.end(), [](const vec4 &v) { return v.w > 0; })) continue;
    const std::vector<vec3> before = vertexNormals(m);
    for (size_t v = 0; v < sum.size(); v++) {
      const vec3 d = sum[v].w > 0 ? vec3(sum[v]) / sum[v].w : vec3(0);
      m.positions[v] += d;
      for (auto &step : m.motion) step[v] += d;
    }
    const std::vector<vec3> after = vertexNormals(m);
    for (size_t t = 0; t < m.tris.size(); t++) {
      const uvec3 &c = m.tris[t];
      for (int k = 0; k < 3; k++) {
        vec3 &n = m.cornerNormals[t * 3 + size_t(k)];
        const vec3 x = n + after[c[k]] - before[c[k]];
        n = glm::dot(x, x) > 0 ? glm::normalize(x) : after[c[k]];
      }
    }
    m.tangents.clear();
  }
}

void SceneGeometry::fillTriangles(const Part &part)
{
  const Object &o = scene_->objects[part.object];
  Mesh &m = scene_->meshes[size_t(o.mesh)];
  const std::vector<int> &map = *in_.materialMap;
  std::vector<vec3> buffer;
  const std::vector<vec3> &P = positions(o, buffer);
  computeTangents(m, m.renderUv);
  const std::vector<vec4> *uv = m.attribute(m.renderUv);
  const auto tg = m.tangents.find(m.renderUv);
  const std::vector<vec4> *tangents = tg == m.tangents.end() ? nullptr : &tg->second;
  const mat4 toWorld = part.local ? mat4(1) : o.matrix;
  const mat3 nm = glm::transpose(glm::inverse(mat3(toWorld)));
  // Mirrored objects keep the side their normals point to.
  const bool flip = glm::determinant(mat3(toWorld)) < 0;
  const int corner[3] = {0, flip ? 2 : 1, flip ? 1 : 2};
  // Smooth normals of moving points follow from the triangles.
  std::vector<vec3> normals;
  if (!m.motion.empty()) {
    normals.assign(P.size(), vec3(0));
    for (const uvec3 &t : m.tris) {
      const vec3 n = glm::cross(P[t.y] - P[t.x], P[t.z] - P[t.x]);
      for (int k = 0; k < 3; k++) normals[t[k]] += n;
    }
  }
  parallel(part.index.size(), [&](size_t i) {
    const uint32_t t = part.index[i];
    const uvec3 v = m.tris[t];
    GTri &g = tris[part.first + i];
    vec3 p[3];
    for (int k = 0; k < 3; k++) {
      p[k] = vec3(toWorld * vec4(P[v[corner[k]]], 1));
      const size_t c = size_t(t) * 3 + size_t(corner[k]);
      memcpy(&vertices[(part.first + i) * 9 + size_t(k) * 3], &p[k], 12);
      vec3 n = m.cornerNormals[c];
      if (!normals.empty() && std::abs(time_ - 0.5f) > 1e-4f) {
        const vec3 s = normals[v[corner[k]]];
        if (glm::dot(s, s) > 0) n = glm::normalize(s);
      }
      g.n[k] = octEncode(nm * n);
      if (uv) {
        g.uv[k] = vec2((*uv)[c]);
      }
      if (tangents) {
        const vec4 q = (*tangents)[c];
        g.t[k] = (octEncode(nm * vec3(q)) & ~1u) | (q.w * (flip ? -1.0f : 1.0f) < 0 ? 1u : 0u);
      }
    }
    g.p0 = p[0];
    g.e1 = p[1] - p[0];
    g.e2 = p[2] - p[0];
    const int mat = map[size_t(o.slots[std::min(size_t(m.triSlot[t]), o.slots.size() - 1)])];
    g.mat = uint32_t(mat) | (m.triSmooth[t] ? PRIM_SMOOTH : 0) | (part.local ? PRIM_LOCAL : 0);
    g.obj = part.object;
  });

  if (time_ != 0.5f) {
    return;  // Attributes stay the same.
  }
  const size_t total = tris.size();
  for (size_t a = 0; a < in_.attributes->size(); a++) {
    const std::string &name = (*in_.attributes)[a];
    vec4 *to = &attributes[(a * total + part.first) * 3];
    if (name == ".generated") {
      vec3 lo(1e30f), hi(-1e30f);
      const bool own = m.generated.size() == m.positions.size();
      if (!own) {
        for (const vec3 &p : m.positions) {
          lo = glm::min(lo, p);
          hi = glm::max(hi, p);
        }
      }
      parallel(part.index.size(), [&](size_t i) {
        for (int k = 0; k < 3; k++) {
          const uint32_t v = m.tris[part.index[i]][corner[k]];
          vec3 g = own ? m.generated[v] : m.positions[v] - lo;
          if (!own) {
            for (int x = 0; x < 3; x++) g[x] = hi[x] - lo[x] > 1e-12f ? g[x] / (hi[x] - lo[x]) : 0.5f;
          }
          to[i * 3 + size_t(k)] = vec4(g, 1);
        }
      });
      continue;
    }
    const std::vector<vec4> *src = nullptr;
    if (name.rfind(".tangent:", 0) == 0) {
      computeTangents(m, name.substr(9));
      if (const auto f = m.tangents.find(name.substr(9)); f != m.tangents.end()) src = &f->second;
    }
    else {
      src = m.attribute(name == ".rendercolor" ? m.renderColor : name);
    }
    if (src) {
      parallel(part.index.size(), [&](size_t i) {
        for (int k = 0; k < 3; k++) to[i * 3 + size_t(k)] = (*src)[size_t(part.index[i]) * 3 + size_t(corner[k])];
      });
    }
  }
}

void SceneGeometry::fillSpheres(const Part &part)
{
  const Object &o = scene_->objects[part.object];
  const PointCloud &p = scene_->points[size_t(o.mesh)];
  std::vector<vec3> buffer;
  const std::vector<vec3> &P = positions(o, buffer);
  const mat4 m = part.local ? mat4(1) : o.matrix;
  const float scale = std::cbrt(std::abs(glm::determinant(mat3(m))));
  const uint32_t mat = uint32_t((*in_.materialMap)[size_t(o.slots[0])]) | PRIM_SPHERE | (part.local ? PRIM_LOCAL : 0);
  parallel(P.size(), [&](size_t i) {
    GTri &t = tris[part.first + i];
    t.p0 = vec3(m * vec4(P[i], 1));
    t.e1.x = std::max(p.radii[i] * scale, 0.0f);
    t.mat = mat;
    t.obj = part.object;
    const vec3 box[2] = {t.p0 - t.e1.x, t.p0 + t.e1.x};
    memcpy(&vertices[size_t(part.first) * 9 + i * 6], box, 24);
  });
  if (time_ != 0.5f) {
    return;
  }
  vec3 lo(1e30f), hi(-1e30f);
  for (const vec3 &x : p.positions) {
    lo = glm::min(lo, x);
    hi = glm::max(hi, x);
  }
  for (size_t a = 0; a < in_.attributes->size(); a++) {
    const std::string &name = (*in_.attributes)[a];
    const auto f = p.attributes.find(name);
    const bool generated = name == ".generated";
    if (f == p.attributes.end() && !generated) {
      continue;
    }
    vec4 *to = &attributes[(a * tris.size() + part.first) * 3];
    parallel(P.size(), [&](size_t i) {
      const vec4 v = generated ? vec4((p.positions[i] - lo) / glm::max(hi - lo, vec3(1e-12f)), 1) : f->second[i];
      for (size_t k = 0; k < 3; k++) to[i * 3 + k] = v;
    });
  }
}

// hash_uint2() of Cycles as a number from 0 to 1.
static float hash2(uint32_t kx, uint32_t ky)
{
  const auto rot = [](uint32_t x, int k) { return (x << k) | (x >> (32 - k)); };
  uint32_t a, b, c;
  a = b = c = 0xdeadbeef + (2 << 2) + 13;
  b += ky;
  a += kx;
  c ^= b; c -= rot(b, 14);
  a ^= c; a -= rot(c, 11);
  b ^= a; b -= rot(a, 25);
  c ^= b; c -= rot(b, 16);
  a ^= c; a -= rot(c, 4);
  b ^= a; b -= rot(a, 14);
  c ^= b; c -= rot(b, 24);
  return float(c) / 4294967295.0f;
}

void SceneGeometry::fillCurves(const Part &part, const std::vector<Segment> &segments)
{
  const Object &o = scene_->objects[part.object];
  Curves &c = scene_->curves[size_t(o.mesh)];
  std::vector<vec3> buffer;
  const std::vector<vec3> &P = positions(o, buffer);
  const mat4 m = part.local ? mat4(1) : o.matrix;
  const float scale = std::cbrt(std::abs(glm::determinant(mat3(m))));
  const auto point = [&](const Segment &s, float t) {
    const int first = c.offsets[s.curve], last = c.offsets[s.curve + 1] - 1, i = int(s.point);
    const vec3 p0 = P[size_t(std::max(i - 1, first))], p1 = P[size_t(i)], p2 = P[size_t(i + 1)], p3 = P[size_t(std::min(i + 2, last))];
    return 0.5f * (2.0f * p1 + t * ((p2 - p0) + t * ((2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) + t * (3.0f * p1 - p0 - 3.0f * p2 + p3))));
  };
  // Length along the curve, for the Hair Info node.
  std::vector<float> along(P.size(), 0.0f);
  std::vector<float> lengths(c.offsets.size() - 1, 0.0f);
  parallel(lengths.size(), [&](size_t i) {
    for (int p = c.offsets[i] + 1; p < c.offsets[i + 1]; p++) {
      lengths[i] += glm::distance(P[size_t(p)], P[size_t(p - 1)]);
      along[size_t(p)] = lengths[i];
    }
  });
  const auto uvs = c.raw.find(c.renderUv.empty() ? "surface_uv_coordinate" : c.renderUv);
  parallel(segments.size(), [&](size_t i) {
    const Segment &s = segments[i];
    const auto lerp = [&](const std::vector<float> &v, float t) { return glm::mix(v[s.point], v[s.point + 1], t); };
    const vec3 a = vec3(m * vec4(point(s, s.t0), 1)), b = vec3(m * vec4(point(s, s.t1), 1));
    const float ra = std::max(lerp(c.radii, s.t0) * scale, 0.0f), rb = std::max(lerp(c.radii, s.t1) * scale, 0.0f);
    GTri &t = tris[part.first + i];
    t.p0 = a;
    t.e1 = b - a;
    t.e2 = vec3(ra, rb, 0);
    const size_t slot = c.slots.empty() ? 0 : size_t(c.slots[s.curve]);
    t.mat = uint32_t((*in_.materialMap)[size_t(o.slots[std::min(slot, o.slots.size() - 1)])]) | PRIM_CURVE | (part.local ? PRIM_LOCAL : 0);
    t.obj = part.object;
    if (uvs != c.raw.end()) t.uv[0] = vec2(readAttribute(uvs->second, uvs->second.domain == 4 ? s.curve : s.point));
    const float l = std::max(lengths[s.curve], 1e-20f);
    t.uv[1] = vec2(lerp(along, s.t0), lerp(along, s.t1)) / l;
    t.uv[2] = vec2(lengths[s.curve], hash2(s.curve, 0));
    const vec3 box[2] = {glm::min(a - ra, b - rb), glm::max(a + ra, b + rb)};
    memcpy(&vertices[size_t(part.first) * 9 + i * 6], box, 24);
  });
  if (time_ != 0.5f) {
    return;
  }
  for (size_t a = 0; a < in_.attributes->size(); a++) {
    const std::string &name = (*in_.attributes)[a];
    vec4 *to = &attributes[(a * tris.size() + part.first) * 3];
    const auto f = c.raw.find(name);
    const bool generated = name == ".generated";
    if (f == c.raw.end() && !generated) {
      continue;
    }
    parallel(segments.size(), [&](size_t i) {
      const Segment &s = segments[i];
      if (generated || f->second.domain == 4) {
        const vec4 v = generated ? vec4(c.generated[s.curve], 1) : readAttribute(f->second, s.curve);
        for (size_t k = 0; k < 3; k++) to[i * 3 + k] = v;
        return;
      }
      const vec4 x = readAttribute(f->second, s.point), y = readAttribute(f->second, s.point + 1);
      to[i * 3] = to[i * 3 + 2] = glm::mix(x, y, s.t0);
      to[i * 3 + 1] = glm::mix(x, y, s.t1);
    });
  }
}

SceneGeometry::Place SceneGeometry::locate(uint32_t primitive, vec2 bary) const
{
  auto it = std::upper_bound(parts_.begin(), parts_.end(), primitive, [](uint32_t p, const Part &x) { return p < x.first; });
  const Part &part = *--it;
  const uint32_t i = primitive - part.first;
  const Object &o = scene_->objects[part.object];
  if (o.shape == Shape::Points) {
    return {{i, i, i}, {1, 0, 0}};
  }
  if (o.shape == Shape::Curves) {
    const Segment &s = segments_[size_t(&part - parts_.data())][i];
    const float t = glm::mix(s.t0, s.t1, std::clamp(bary.x, 0.0f, 1.0f));
    return {{s.point, s.point + 1, s.point}, {1 - t, t, 0}};
  }
  // As in fillTriangles().
  const uvec3 v = scene_->meshes[size_t(o.mesh)].tris[part.index[i]];
  const bool flip = !part.local && glm::determinant(mat3(o.matrix)) < 0;
  return {{v.x, flip ? v.z : v.y, flip ? v.y : v.z}, {1 - bary.x - bary.y, bary.x, bary.y}};
}

bool SceneGeometry::moveTo(float time)
{
  if (!moves) {
    return false;
  }
  time_ = time;
  for (size_t i = 0; i < scene_->objects.size(); i++) {
    if (!scene_->objects[i].motion.empty()) setTransform(i, interpolateMatrix(scene_->objects[i].motion, time));
  }
  for (size_t i = 0; i < parts_.size(); i++) {
    const Object &o = scene_->objects[parts_[i].object];
    if (o.shape == Shape::Mesh ? !scene_->meshes[size_t(o.mesh)].motion.empty() : o.shape == Shape::Points ? !scene_->points[size_t(o.mesh)].motion.empty() : !scene_->curves[size_t(o.mesh)].motion.empty()) {
      if (o.shape == Shape::Mesh) fillTriangles(parts_[i]);
      else if (o.shape == Shape::Points) fillSpheres(parts_[i]);
      else fillCurves(parts_[i], segments_[i]);
    }
  }
  return true;
}

}  // namespace brw
