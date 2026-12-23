// Follows intern/cycles/scene/light_tree.cpp, so that nodes split at the same places.
#include "LightTree.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>

namespace brw {

static const float PI = 3.14159265358979f;

static vec3 safeNormalize(vec3 v)
{
  const float l = glm::length(v);
  return l > 0 ? v / l : v;
}

namespace {

// Directions of a cluster of lights: axis, spread of the axes and spread of the emission.
struct Cone {
  vec3 axis{0};
  float o = FLT_MIN, e = FLT_MIN;

  bool empty() const { return axis == vec3(0); }

  float measure() const
  {
    if (empty()) {
      return 0;
    }
    const float w = std::min(PI, o + e);
    return 2 * PI * (1 - std::cos(o)) + PI / 2 * (2 * w * std::sin(o) - std::cos(o - 2 * w) - 2 * o * std::sin(o) + std::cos(o));
  }
};

Cone merge(const Cone &ca, const Cone &cb)
{
  if (ca.empty()) return cb;
  if (cb.empty()) return ca;
  const Cone &a = cb.o > ca.o ? cb : ca, &b = cb.o > ca.o ? ca : cb;
  const float c = glm::dot(a.axis, b.axis), d = std::acos(std::clamp(c, -1.0f, 1.0f)), e = std::max(a.e, b.e);
  if (a.o + 5e-4f >= std::min(PI, d + b.o)) {
    return {a.axis, a.o, e};
  }
  const float o = (d + a.o + b.o) * 0.5f;
  if (o >= PI) {
    return {a.axis, PI, e};
  }
  vec3 axis;
  if (c < -0.9995f) {  // Opposite directions, any orthogonal axis is fine.
    const vec3 &n = a.axis;
    axis = safeNormalize(n.x != n.y || n.x != n.z ? vec3(n.z - n.y, n.x - n.z, n.y - n.x) : vec3(n.z - n.y, n.x + n.z, -n.y - n.x));
  }
  else {
    const float r = o - a.o;
    axis = a.axis * std::cos(r) + safeNormalize(b.axis - a.axis * c) * std::sin(r);
  }
  return {axis, o, e};
}

struct Measure {
  vec3 lo{FLT_MAX}, hi{-FLT_MAX};
  Cone cone;
  float energy = 0;

  void grow(vec3 p)
  {
    lo = glm::min(lo, p);
    hi = glm::max(hi, p);
  }
  void add(const Measure &m)
  {
    if (m.energy == 0) {
      return;
    }
    grow(m.lo);
    grow(m.hi);
    cone = merge(cone, m.cone);
    energy += m.energy;
  }
  float cost() const
  {
    if (energy == 0) {
      return 0;
    }
    const vec3 d = hi - lo;
    const float area = (d.x * d.z + d.y * d.z + d.x * d.y) * 2;
    return energy * (area == 0 ? glm::length(d) : area) * cone.measure();
  }
};

struct Emitter {
  Measure m;
  vec3 centroid{0};
  uint32_t kind = 0, index = 0;
};

struct Bucket {
  Measure m;
  int count = 0;
};
Bucket operator+(const Bucket &a, const Bucket &b)
{
  Bucket r = a;
  r.m.add(b.m);
  r.count += b.count;
  return r;
}

// Finds the best place to split a list of emitters and measures all of them.
bool shouldSplit(const Emitter *e, int start, int &middle, int end, Measure &measure, int &splitDim)
{
  const int n = end - start;
  if (n < 2) {
    if (n) {
      measure = e[start].m;
    }
    return false;
  }
  middle = (start + end) / 2;
  vec3 lo(FLT_MAX), hi(-FLT_MAX);
  for (int i = start; i < end; i++) {
    lo = glm::min(lo, e[i].centroid);
    hi = glm::max(hi, e[i].centroid);
  }
  const vec3 size = hi - lo;
  const float extent = std::max({size.x, size.y, size.z, 0.0f});
  constexpr int N = 12;
  float total = 0, best = FLT_MAX;
  for (int dim = 0; dim < 3; dim++) {
    std::array<Bucket, N> b;
    float inv;
    if (size[dim] == 0) {
      if (dim != 0) {
        continue;
      }
      inv = FLT_MAX;
      for (int i = start; i < end; i++) {
        b[0].m.add(e[i].m);
        b[0].count++;
      }
    }
    else {
      inv = 1 / size[dim];
      for (int i = start; i < end; i++) {
        Bucket &x = b[size_t(std::clamp(int(N * (e[i].centroid[dim] - lo[dim]) * inv), 0, N - 1))];
        x.m.add(e[i].m);
        x.count++;
      }
    }
    std::array<Bucket, N - 1> left, right;
    left[0] = b[0];
    for (size_t i = 1; i < N - 1; i++) {
      left[i] = left[i - 1] + b[i];
    }
    if (dim == 0) {
      measure = (left.back() + b.back()).m;
      if (size == vec3(0)) {
        break;
      }
      if (size[dim] == 0) {
        continue;
      }
      total = measure.cost();
      if (total == 0) {
        break;
      }
    }
    right.back() = b.back();
    for (size_t i = N - 2; i-- > 0;) {
      right[i] = right[i + 1] + b[i + 1];
    }
    for (size_t s = 0; s < N - 1; s++) {
      const float cost = extent * inv * (left[s].m.cost() + right[s].m.cost());
      if (cost < total && cost < best) {
        best = cost;
        splitDim = dim;
        middle = start + left[s].count;
      }
    }
  }
  return best < total || n > 8;
}

struct TreeBuilder {
  std::vector<GTreeNode> nodes;
  std::vector<Emitter> emitters;

  static GTreeNode convert(const Measure &m, uint32_t kind, uint32_t a, uint32_t b)
  {
    const float o = m.cone.o, e = m.cone.e;
    return {m.lo, m.energy, m.hi, std::cos(o), m.cone.axis, o + e > PI ? -2.0f : std::cos(o + e), kind, a, b, e < o ? 2.0f : std::cos(e - o)};
  }

  uint32_t build(int start, int end, uint32_t trail, uint32_t depth)
  {
    const uint32_t index = uint32_t(nodes.size());
    nodes.push_back({});
    Measure m;
    int dim = -1, middle = start;
    if (shouldSplit(emitters.data(), start, middle, end, m, dim)) {
      if (dim != -1) {
        std::nth_element(emitters.begin() + start, emitters.begin() + middle, emitters.begin() + end,
                         [dim](const Emitter &l, const Emitter &r) { return l.centroid[dim] < r.centroid[dim]; });
      }
      const uint32_t l = build(start, middle, trail, depth + 1);
      const uint32_t r = build(middle, end, trail | (1u << std::min(depth, 31u)), depth + 1);
      nodes[index] = convert(m, 0, l, r);
      return index;
    }
    nodes[index] = convert(m, 1, uint32_t(nodes.size()), uint32_t(end - start));
    for (int i = start; i < end; i++) {
      const Emitter &e = emitters[size_t(i)];
      if (e.kind == 3) {
        nodes[e.index].kind = 1;
        nodes[e.index].a = uint32_t(nodes.size());
        nodes[e.index].b = trail;
      }
      nodes.push_back(convert(e.m, e.kind, e.index, 0));
    }
    return index;
  }
};

bool uniformScale(const mat4 &m, float &scale)
{
  const auto l = [](vec3 v) { return glm::dot(v, v); };
  const float s = l(vec3(m[0][0], m[1][0], m[2][0]));
  for (float x : {l(vec3(m[0][1], m[1][1], m[2][1])), l(vec3(m[0][2], m[1][2], m[2][2])), l(vec3(m[0])), l(vec3(m[1])), l(vec3(m[2]))}) {
    if (std::abs(x - s) >= 1e-6f) {
      return false;
    }
  }
  scale = s;
  return true;
}

}  // namespace

std::vector<GTreeNode> buildLightTree(const Scene &scene, const std::vector<TreeMaterial> &materials, const std::vector<int> &lampIndex, uint32_t lamps)
{
  TreeBuilder t;
  t.nodes.resize(lamps);
  std::vector<Emitter> distant;
  for (size_t i = 0; i < scene.lights.size(); i++) {
    const Light &l = scene.lights[i];
    if (lampIndex[i] < 0 || l.strength == vec3(0)) {
      continue;
    }
    Emitter e;
    e.kind = 3;
    e.index = uint32_t(lampIndex[i]);
    e.centroid = vec3(l.matrix[3]);
    vec3 s = l.strength;
    Cone &c = e.m.cone;
    const vec3 X = vec3(l.matrix[0]), Y = vec3(l.matrix[1]), Z = vec3(l.matrix[2]);
    c.axis = -safeNormalize(Z);
    if (l.type == 4) {
      const float sx = l.sizeX * glm::length(X), sy = l.sizeY * glm::length(Y);
      if (!l.normalize) s *= sx * sy * (l.ellipse ? PI / 4 : 1);
      c.o = 0;
      c.e = l.spread * 0.5f;
      const vec3 u = X * (l.sizeX * 0.5f), v = Y * (l.sizeY * 0.5f);
      for (vec3 p : {u + v, u - v, -u + v, -u - v}) {
        e.m.grow(e.centroid + p);
      }
      s *= 1 / PI;
    }
    else if (l.type == 1) {
      if (!l.normalize) s *= PI * std::sin(l.sunAngle * 0.5f) * std::sin(l.sunAngle * 0.5f);
      c.o = 0;
      c.e = l.sunAngle * 0.5f;
    }
    else {
      if (!l.normalize) s *= l.radius > 0 ? 4 * PI * l.radius * l.radius : 4;
      c.o = PI;
      c.e = PI / 2;
      if (l.type == 2) {
        c.o = 0;
        c.e = std::min(l.spotAngle * 0.5f, PI / 2);
        if (std::abs(PI / 2 - c.e) >= 1e-6f) {
          c.e = std::atan(std::tan(c.e) * std::max(glm::length(X), glm::length(Y)) / glm::length(Z));
        }
      }
      e.m.grow(e.centroid - l.radius);
      e.m.grow(e.centroid + l.radius);
      s *= 0.25f / PI;
    }
    e.m.energy = (std::abs(s.x) + std::abs(s.y) + std::abs(s.z)) / 3;
    (l.type == 1 ? distant : t.emitters).push_back(e);
  }

  // Meshes with materials that might emit. Cycles moves meshes with a single user to world space.
  std::vector<int> users(scene.meshes.size(), 0);
  for (const Object &o : scene.objects) {
    if (o.shape == Shape::Mesh) users[size_t(o.mesh)]++;
  }
  for (const Object &o : scene.objects) {
    if (!(o.visibility & (VIS_DIFFUSE | VIS_GLOSSY | VIS_TRANSMISSION | VIS_VOLUME)) || o.slots.empty() || o.shape != Shape::Mesh ||
        std::none_of(o.slots.begin(), o.slots.end(), [&](int k) { return materials[size_t(k)].sampling != 0; })) {
      continue;
    }
    const Mesh &mesh = scene.meshes[size_t(o.mesh)];
    float scale = 1;
    const bool local = users[size_t(o.mesh)] > 1 && uniformScale(o.matrix, scale);
    const mat4 toWorld = local ? mat4(1.0f) : o.matrix;
    const bool flip = glm::determinant(mat3(o.matrix)) < 0;
    std::vector<Emitter> list;
    for (size_t i = 0; i < mesh.tris.size(); i++) {
      const TreeMaterial &m = materials[size_t(o.slots[std::min(size_t(mesh.triSlot[i]), o.slots.size() - 1)])];
      if (!m.sampling) {
        continue;
      }
      vec3 v[3];
      Emitter e;
      for (int k = 0; k < 3; k++) {
        v[k] = vec3(toWorld * vec4(mesh.positions[mesh.tris[i][k]], 1));
        e.m.grow(v[k]);
      }
      const vec3 n = glm::cross(v[1] - v[0], v[2] - v[0]);
      e.m.energy = 0.5f * glm::length(n) * m.energy;
      e.centroid = (v[0] + v[1] + v[2]) / 3.0f;
      if (m.sampling == 4) {
        e.m.cone = {safeNormalize(v[0] - v[1]), PI / 2, PI / 2};
      }
      else {
        e.m.cone = {safeNormalize(n) * ((m.sampling == 3) != flip ? -1.0f : 1.0f), 0, PI / 2};
      }
      list.push_back(e);
    }
    if (list.empty()) {
      continue;
    }
    Emitter e;
    e.kind = 2;
    int dim = -1, middle = 0;
    shouldSplit(list.data(), 0, middle, int(list.size()), e.m, dim);
    const auto transformed = [&](vec3 a, vec3 b, const mat4 &m, vec3 &lo, vec3 &hi) {
      lo = vec3(FLT_MAX);
      hi = vec3(-FLT_MAX);
      for (int k = 0; k < 8; k++) {
        const vec3 p = vec3(m * vec4(k & 1 ? b.x : a.x, k & 2 ? b.y : a.y, k & 4 ? b.z : a.z, 1));
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
      }
    };
    vec3 a(FLT_MAX), b(-FLT_MAX);
    for (const vec3 &p : mesh.positions) {
      const vec3 q = vec3(toWorld * vec4(p, 1));
      a = glm::min(a, q);
      b = glm::max(b, q);
    }
    if (local) {
      transformed(vec3(a), vec3(b), o.matrix, a, b);
      transformed(vec3(e.m.lo), vec3(e.m.hi), o.matrix, e.m.lo, e.m.hi);
      e.m.cone.axis = mat3(o.matrix) * e.m.cone.axis / std::sqrt(scale);
      e.m.energy *= scale;
    }
    e.centroid = (a + b) * 0.5f;
    t.emitters.push_back(e);
  }

  for (const Emitter &l : t.emitters) {
    if (l.kind != 3) {
      continue;
    }
    float other = 0;
    for (const Emitter &e : t.emitters) {
      if (&e != &l) {
        const vec3 d = (e.m.lo + e.m.hi) * 0.5f - l.centroid, r = (e.m.hi - e.m.lo) * 0.5f;
        other += 0.5f * e.m.energy / std::max({glm::dot(d, d), 0.25f * glm::dot(r, r), 1e-4f});
      }
    }
    t.nodes[l.index].energy = l.m.energy;
    t.nodes[l.index].cosO = other;
  }

  // Suns get a leaf of their own to the right of everything else.
  const uint32_t root = uint32_t(t.nodes.size());
  t.nodes.push_back({});
  const uint32_t left = t.build(0, int(t.emitters.size()), 0, 1);
  const uint32_t right = uint32_t(t.nodes.size());
  t.nodes.push_back({});
  Measure all;
  for (const Emitter &e : distant) {
    all.add(e.m);
    t.nodes[e.index].kind = 1;
    t.nodes[e.index].energy = e.m.energy;
    t.nodes[e.index].a = uint32_t(t.nodes.size());
    t.nodes[e.index].b = 1;
    t.nodes.push_back(TreeBuilder::convert(e.m, 3, e.index, 0));
  }
  t.nodes[right] = TreeBuilder::convert(all, 4, right + 1, uint32_t(distant.size()));
  t.nodes[root] = TreeBuilder::convert({}, 0, left, right);
  return t.nodes;
}

}  // namespace brw
