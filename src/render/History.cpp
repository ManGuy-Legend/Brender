#include "History.h"

#include <algorithm>
#include <execution>
#include <numeric>

namespace brw {

template<typename F> static void parallelRows(int height, const F &f)
{
  std::vector<int> rows(static_cast<size_t>(height));
  std::iota(rows.begin(), rows.end(), 0);
  std::for_each(std::execution::par, rows.begin(), rows.end(), f);
}

vec3 Projection::operator()(const vec3 &point, bool direction) const
{
  const vec3 p = direction ? point : point - vec3(camera[3]);
  const float depth = -glm::dot(p, vec3(camera[2]));
  vec2 v(glm::dot(p, vec3(camera[0])), glm::dot(p, vec3(camera[1])));
  if (type != 1) {
    v /= std::max(depth, 1e-6f);
  }
  else if (direction) {
    v = vec2(0);
  }
  return vec3(((v - shift) / size * 0.5f + 0.5f) * pixels, depth);
}

// Changes whenever points can no longer be matched by their number.
static uint64_t mix(uint64_t h, uint64_t x)
{
  h = (h ^ x) * 0x9fb21c651e98df25ull;
  return h ^ (h >> 32);
}
static uint64_t topology(const Mesh &m)
{
  uint64_t h = mix(m.positions.size(), m.tris.size());
  for (const uvec3 &t : m.tris) h = mix(h, (uint64_t(t.x) << 40) ^ (uint64_t(t.y) << 20) ^ t.z);
  return h;
}
static uint64_t topology(const PointCloud &p) { return p.positions.size(); }
static uint64_t topology(const Curves &c)
{
  uint64_t h = c.positions.size();
  for (const int i : c.offsets) h = mix(h, uint64_t(i));
  return h;
}

void FrameHistory::keep(const Scene &scene, const Projection &projection)
{
  projection_ = projection;
  frame_ = scene.frame;
  const auto fill = [](std::vector<Shape> &to, const auto &from) {
    to.resize(from.size());
    std::transform(std::execution::par, from.begin(), from.end(), to.begin(), [](const auto &s) { return Shape{topology(s), s.positions}; });
  };
  fill(shapes_[int(brw::Shape::Mesh)], scene.meshes);
  fill(shapes_[int(brw::Shape::Points)], scene.points);
  fill(shapes_[int(brw::Shape::Curves)], scene.curves);
  objects_.clear();
  for (const Object &o : scene.objects) objects_[o.name].push_back({o.matrix, o.mesh});
}

void FrameHistory::look(const Scene &scene, const SceneGeometry &geometry, const Projection &projection, const std::vector<vec4> &hits)
{
  now_.assign(hits.size() / 2, {});

  // The counterpart of every object.
  struct Match {
    const Item *item = nullptr;
    const Shape *shape = nullptr;
    uint32_t key = 0;
  };
  std::vector<uint64_t> kinds[3];
  for (const Mesh &m : scene.meshes) kinds[int(brw::Shape::Mesh)].push_back(topology(m));
  for (const PointCloud &p : scene.points) kinds[int(brw::Shape::Points)].push_back(topology(p));
  for (const Curves &c : scene.curves) kinds[int(brw::Shape::Curves)].push_back(topology(c));
  std::unordered_map<std::string, size_t> count, used;
  for (const Object &o : scene.objects) count[o.name]++;
  std::vector<Match> matches(scene.objects.size());
  for (size_t i = 0; i < matches.size(); i++) {
    const Object &o = scene.objects[i];
    const size_t k = used[o.name]++;
    matches[i].key = uint32_t(mix(std::hash<std::string>()(o.name), k)) | 1u;
    const auto it = objects_.find(o.name);
    if (it == objects_.end() || it->second.size() != count[o.name] || o.mesh < 0) continue;
    const Item &item = it->second[k];
    const std::vector<Shape> &shapes = shapes_[int(o.shape)];
    matches[i].item = &item;
    if (item.shape >= 0 && size_t(item.shape) < shapes.size() && shapes[size_t(item.shape)].topology == kinds[int(o.shape)][size_t(o.mesh)]) {
      matches[i].shape = &shapes[size_t(item.shape)];
    }
  }

  // Particles that know their speed. Units per second.
  const float seconds = float(scene.frame - frame_) / std::max(scene.fps, 1e-3f);
  parallelRows(int(projection.pixels.y), [&](int y) {
    const size_t w = size_t(projection.pixels.x);
    for (size_t i = size_t(y) * w; i < (size_t(y) + 1) * w; i++) {
      const vec4 &a = hits[i * 2], &b = hits[i * 2 + 1];
      const vec2 center(float(i % w) + 0.5f, float(y) + 0.5f);
      Pixel &p = now_[i];
      if (b.z <= 0) {  // The background, infinitely far away.
        p.before = center + vec2(projection_(vec3(a), true) - projection(vec3(a), true));
        p.known = true;
        continue;
      }
      const uint32_t tri = uint32_t(a.x) | uint32_t(a.y) << 16, object = uint32_t(b.x) | uint32_t(b.y) << 16;
      const SceneGeometry::Place place = geometry.locate(tri, vec2(a.z, a.w));
      const Object &o = scene.objects[object];
      const auto at = [&](const std::vector<vec3> &x) { return x[place.point[0]] * place.weight[0] + x[place.point[1]] * place.weight[1] + x[place.point[2]] * place.weight[2]; };
      const std::vector<vec3> &x = o.shape == brw::Shape::Mesh ? scene.meshes[size_t(o.mesh)].positions : o.shape == brw::Shape::Points ? scene.points[size_t(o.mesh)].positions : scene.curves[size_t(o.mesh)].positions;
      const vec3 here = vec3(o.matrix * vec4(at(x), 1));
      vec3 there = here;
      const Match &m = matches[object];
      p.object = m.key;
      if (o.shape == brw::Shape::Points) {
        const auto &attributes = scene.points[size_t(o.mesh)].attributes;
        if (const auto v = attributes.find("velocity"); v != attributes.end()) {
          there -= mat3(o.matrix) * vec3(v->second[place.point[0]]) * seconds;
          p.known = true;
        }
      }
      if (m.shape && !p.known) {
        there = vec3(m.item->matrix * vec4(at(m.shape->positions), 1));
        p.known = true;
      }
      const vec3 now = projection(here), before = projection_(there);
      // The ray through the center may end elsewhere on spheres and curves, so only the difference counts.
      p.before = center + vec2(before - now);
      p.depth = now.z;
      p.depthBefore = before.z;
      p.known &= std::isfinite(p.before.x + p.before.y) && before.z > 0;
    }
  });
  keep(scene, projection);
}

// Sums over squares of 2 * radius + 1 pixels.
static std::vector<vec4> blockSums(const std::vector<vec4> &v, int w, int h, int radius)
{
  std::vector<vec4> across(v.size()), r(v.size());
  parallelRows(h, [&](int y) {
    const vec4 *from = &v[size_t(y) * size_t(w)];
    vec4 *to = &across[size_t(y) * size_t(w)];
    glm::dvec4 sum(0);
    for (int x = -radius; x < w; x++) {
      if (x + radius < w) sum += glm::dvec4(from[x + radius]);
      if (x - radius - 1 >= 0) sum -= glm::dvec4(from[x - radius - 1]);
      if (x >= 0) to[x] = vec4(sum);
    }
  });
  constexpr int strip = 64;
  parallelRows((w + strip - 1) / strip, [&](int s) {
    const int first = s * strip, n = std::min(strip, w - first);
    glm::dvec4 sum[strip] = {};
    for (int y = -radius; y < h; y++) {
      for (int x = 0; x < n; x++) {
        if (y + radius < h) sum[x] += glm::dvec4(across[size_t(y + radius) * size_t(w) + size_t(first + x)]);
        if (y - radius - 1 >= 0) sum[x] -= glm::dvec4(across[size_t(y - radius - 1) * size_t(w) + size_t(first + x)]);
        if (y >= 0) r[size_t(y) * size_t(w) + size_t(first + x)] = vec4(sum[x]);
      }
    }
  });
  return r;
}

void FrameHistory::stabilize(const std::vector<vec4> &noisy, const std::vector<vec4> &noise, RenderResult &r)
{
  constexpr float MOST = 5;       // Frames that count as much as the new one.
  constexpr float DARKEST = 0.01f;
  constexpr int RADIUS = 3;
  const int w = r.width, h = r.height;
  const size_t n = r.pixels.size();
  if (now_.size() != n) {
    return;  // A camera that is not supported.
  }
  const auto index = [w](int x, int y) { return size_t(y) * size_t(w) + size_t(x); };
  const auto each = [&](const auto &f) {
    parallelRows(h, [&](int y) {
      for (int x = 0; x < w; x++) f(x, y, index(x, y));
    });
  };

  // Light on the surfaces, without their color and averaged over a small area: of the denoised image, and of the noisy
  // one with the error that has to be expected. Textures and other details do not matter for it.
  std::vector<vec4> light(n);
  std::vector<vec3> measured(n);
  std::vector<float> error(n);
  each([&](int x, int y, size_t i) {
    const auto normalAt = [&](size_t j) { return r.normal.empty() ? vec3(0, 0, 1) : vec3(r.normal[j]); };
    const vec3 normal = normalAt(i);
    vec3 denoised(0), raw(0), color(0), squared(0);
    for (int v = std::max(y - RADIUS, 0); v <= std::min(y + RADIUS, h - 1); v++) {
      for (int u = std::max(x - RADIUS, 0); u <= std::min(x + RADIUS, w - 1); u++) {
        const size_t j = index(u, v);
        if (now_[j].object != now_[i].object) continue;
        const vec3 d = normalAt(j) - normal;
        const float weight = std::exp(-float((u - x) * (u - x) + (v - y) * (v - y)) / 4.0f) * std::max(1 - glm::dot(d, d) * 4, 0.0f);
        denoised += vec3(r.pixels[j]) * weight;
        raw += vec3(noisy[j]) * weight;
        color += (glm::max(vec3(r.albedo[j]), vec3(0)) + DARKEST) * weight;
        squared += vec3(noise[j]) * vec3(noise[j]) * (weight * weight);
      }
    }
    const vec3 e = squared / (color * color);
    light[i] = vec4(denoised / color, 1);
    measured[i] = raw / color;
    error[i] = e.x + e.y + e.z;
  });

  std::vector<vec4> before(n, vec4(0));  // Light in the frames before at the new place, and how many they are.
  if (width_ == w && height_ == h) {
    each([&](int x, int y, size_t i) {
      const Pixel &p = now_[i];
      const float plain = std::clamp(noise[i].w * 2 - 1, 0.0f, 1.0f);
      if (!p.known || plain <= 0) return;
      // The depth of neighbours tells how much it may differ.
      float slopes[2] = {1e30f, 1e30f};
      for (int k = 0; k < 4; k++) {
        const int u = x + (k == 0) - (k == 1), v = y + (k == 2) - (k == 3);
        if (u < 0 || v < 0 || u >= w || v >= h || now_[index(u, v)].object != p.object) continue;
        slopes[k / 2] = std::min(slopes[k / 2], std::abs(now_[index(u, v)].depthBefore - p.depthBefore));
      }
      const float allowed = p.object ? 0.01f * p.depthBefore + 2 * (std::min(slopes[0], p.depthBefore) + std::min(slopes[1], p.depthBefore)) : 0;
      const vec2 at = p.before - 0.5f, cell = glm::floor(at), f = at - cell;
      vec4 sum(0);
      float total = 0;
      for (int k = 0; k < 4; k++) {
        const int u = int(cell.x) + (k & 1), v = int(cell.y) + (k >> 1);
        if (u < 0 || v < 0 || u >= w || v >= h) continue;
        const Pixel &q = pixels_[index(u, v)];
        if (q.object != p.object || std::abs(q.depth - p.depthBefore) > allowed) continue;
        const float weight = (k & 1 ? f.x : 1 - f.x) * (k >> 1 ? f.y : 1 - f.y);
        sum += light_[index(u, v)] * weight;
        total += weight;
      }
      if (total > 0.01f) {
        before[i] = vec4(vec3(sum) / total, sum.w * plain);  // Counts less when a part of it was hidden.
      }
    });

    // Light may have changed. Differences that noise does not explain are followed at once: slowly varying ones by
    // changing the brightness of the old light, others by using less of it.
    std::vector<vec4> difference(n, vec4(0)), expected(n, vec4(0)), old(n, vec4(0));
    each([&](int, int, size_t i) {
      if (before[i].w <= 0) return;
      const vec3 predicted = vec3(before[i]) * (glm::max(vec3(r.albedo[i]), vec3(0)) + DARKEST);
      difference[i] = vec4(vec3(noisy[i]) - predicted, 0);
      expected[i] = vec4(vec3(noise[i]) * vec3(noise[i]), 0);
      old[i] = vec4(predicted, 0);
    });
    difference = blockSums(difference, w, h, 15);
    expected = blockSums(expected, w, h, 15);
    old = blockSums(old, w, h, 15);
    each([&](int, int, size_t i) {
      vec4 &b = before[i];
      if (b.w <= 0) return;
      // Squared differences over what noise makes of them.
      const vec3 d(difference[i]), e(expected[i]);
      const float sure = std::max(1 - 3 * std::max(e.x + e.y + e.z, 1e-20f) / std::max(d.x * d.x + d.y * d.y + d.z * d.z, 1e-20f), 0.0f);
      for (int k = 0; k < 3; k++) b[k] *= std::clamp(1 + sure * d[k] / std::max(old[i][k], 1e-20f), 0.0f, 10.0f);
      const vec3 m = measured[i] - vec3(b);
      const float ratio = (m.x * m.x + m.y * m.y + m.z * m.z) / std::max(error[i], 1e-20f);
      if (ratio > 4) b.w *= (4 / ratio) * (4 / ratio);
    });
  }

  r.motion.resize(n);
  each([&](int x, int y, size_t i) {
    const float frames = std::min(before[i].w, MOST);
    vec3 gain(1);
    for (int k = 0; k < 3 && frames > 0; k++) {
      if (light[i][k] > 1e-8f) gain[k] = std::clamp((light[i][k] + before[i][k] * frames) / (light[i][k] * (1 + frames)), 0.1f, 10.0f);
    }
    light[i] = vec4(vec3(light[i]) * gain, frames + 1);
    r.pixels[i] = vec4(vec3(r.pixels[i]) * gain, r.pixels[i].w);
    r.motion[i] = vec4(vec2(float(x) + 0.5f, float(y) + 0.5f) - now_[i].before, frames, 1);
  });
  light_ = std::move(light);
  pixels_ = std::move(now_);
  now_.clear();
  width_ = w;
  height_ = h;
}

}  // namespace brw
