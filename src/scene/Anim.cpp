// F-curve evaluation for layered and legacy actions.
#include <algorithm>
#include <bit>
#include <cmath>

#include "Scene.h"

namespace brw {

static double evalBezier(const vec2 p[4], double x)
{
  // Handles are clamped the way Blender does it so the curve stays a function of time.
  double x0 = p[0].x, x1 = p[1].x, x2 = p[2].x, x3 = p[3].x;
  double y0 = p[0].y, y1 = p[1].y, y2 = p[2].y, y3 = p[3].y;
  const double l1 = x1 - x0, l2 = x3 - x2, len = x3 - x0;
  if (std::abs(l1) + std::abs(l2) > len) {
    const double f = len / (std::abs(l1) + std::abs(l2));
    x1 = x0 + f * (x1 - x0);
    y1 = y0 + f * (y1 - y0);
    x2 = x3 + f * (x2 - x3);
    y2 = y3 + f * (y2 - y3);
  }
  double lo = 0, hi = 1, t = 0.5;
  for (int i = 0; i < 64; i++) {
    t = 0.5 * (lo + hi);
    const double s = 1 - t;
    const double bx = s * s * s * x0 + 3 * s * s * t * x1 + 3 * s * t * t * x2 + t * t * t * x3;
    (bx < x ? lo : hi) = t;
  }
  const double s = 1 - t;
  return s * s * s * y0 + 3 * s * s * t * y1 + 3 * s * t * t * y2 + t * t * t * y3;
}

// Perlin noise, matching noise::perlin_fbm<float2> in blenlib.
static uint32_t hash2(uint32_t kx, uint32_t ky)
{
  uint32_t a, b, c;
  a = b = c = 0xdeadbeef + (2 << 2) + 13;
  b += ky;
  a += kx;
  c ^= b; c -= std::rotl(b, 14);
  a ^= c; a -= std::rotl(c, 11);
  b ^= a; b -= std::rotl(a, 25);
  c ^= b; c -= std::rotl(b, 16);
  a ^= c; a -= std::rotl(c, 4);
  b ^= a; b -= std::rotl(a, 14);
  c ^= b; c -= std::rotl(b, 24);
  return c;
}

static float perlinSigned(vec2 p)
{
  p.x = std::fmod(p.x, 100000.0f);
  p.y = std::fmod(p.y, 100000.0f);
  const float X = std::floor(p.x), Y = std::floor(p.y);
  const float fx = p.x - X, fy = p.y - Y;
  auto fade = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
  auto grad = [](uint32_t hash, float x, float y) {
    const uint32_t h = hash & 7u;
    const float u = h < 4 ? x : y, v = 2.0f * (h < 4 ? y : x);
    return ((h & 1) ? -u : u) + ((h & 2) ? -v : v);
  };
  const uint32_t ix = uint32_t(int(X)), iy = uint32_t(int(Y));
  const float u = fade(fx), v = fade(fy);
  const float a = glm::mix(grad(hash2(ix, iy), fx, fy), grad(hash2(ix + 1, iy), fx - 1, fy), u);
  const float b = glm::mix(grad(hash2(ix, iy + 1), fx, fy - 1), grad(hash2(ix + 1, iy + 1), fx - 1, fy - 1), u);
  return glm::mix(a, b, v) * 0.6616f;
}

static float perlinFbm(vec2 p, int detail, float roughness, float lacunarity)
{
  float fscale = 1, amp = 1, maxamp = 0, sum = 0;
  for (int i = 0; i <= detail; i++) {
    sum += perlinSigned(fscale * p) * amp;
    maxamp += amp;
    amp *= roughness;
    fscale *= lacunarity;
  }
  return 0.5f * sum / maxamp + 0.5f;
}

static double applyModifiers(const Ref &fc, double value, double frame, Scene *scene, const std::string &path)
{
  for (const Ref &m : fc.list("modifiers")) {
    const int flag = m.i("flag");
    if (flag & (1 << 0 | 1 << 3)) {
      continue;
    }
    float influence = (flag & (1 << 5)) ? m.f("influence", 1) : 1.0f;
    if (flag & (1 << 4)) {
      const float s = m.f("sfra"), e = m.f("efra"), in = m.f("blendin"), out = m.f("blendout");
      if (frame < s || frame > e) {
        continue;
      }
      if (in != 0 && frame <= s + in) {
        influence *= float(frame - s) / in;
      }
      else if (out != 0 && frame >= e - out) {
        influence *= float(e - frame) / out;
      }
    }
    const Ref d = m.ptr("data");
    if (m.i("type") != 5 || !d || d.i("legacy_noise")) {
      scene->warn("only noise F-curve modifiers are evaluated: " + path);
      continue;
    }
    const float size = d.f("size");
    const float n = perlinFbm(vec2(float((frame - d.f("offset")) * (size == 0 ? 0 : 1.0 / size)) + 0.61803398874f, d.f("phase")),
                              d.i("depth"), d.f("roughness"), d.f("lacunarity", 2));
    const double st = d.f("strength");
    double r = value;
    switch (d.i("modification")) {
      case 1: r = value + n * st; break;
      case 2: r = value - n * st; break;
      case 3: r = value * n * st; break;
      default: r = value + (n - 0.5) * st;
    }
    value += (r - value) * influence;
  }
  return value;
}

static double evalKeys(const Ref &fc, double frame, Scene *scene, const std::string &path)
{
  const int n = fc.i("totvert");
  int64_t len = 0;
  const uint8_t *base = fc.bytes("bezt", &len);
  const BlendFile &file = *fc.file();
  const int si = file.structIndex("BezTriple");
  if (!base || n <= 0 || si < 0) {
    return 0;
  }
  const int stride = file.structs()[size_t(si)].size;
  auto key = [&](int i) { return file.cast(base + int64_t(i) * stride, "BezTriple", fc.scope()); };
  auto vec = [&](const Ref &k, int h) { return vec2(k.f("vec", 0, h * 3), k.f("vec", 0, h * 3 + 1)); };

  const Ref first = key(0), last = key(n - 1);
  if (frame <= vec(first, 1).x || n == 1) {
    const vec2 p = vec(first, 1);
    if (fc.i("extend") == 1 && n > 1 && frame < p.x) {
      const vec2 h = first.i("ipo") == 1 ? vec(key(1), 1) : vec(first, 0);
      return h.x == p.x ? p.y : p.y + (p.y - h.y) / (p.x - h.x) * (frame - p.x);
    }
    return p.y;
  }
  if (frame >= vec(last, 1).x) {
    const vec2 p = vec(last, 1);
    if (fc.i("extend") == 1 && frame > p.x) {
      const vec2 h = key(n - 2).i("ipo") == 1 ? vec(key(n - 2), 1) : vec(last, 2);
      return h.x == p.x ? p.y : p.y + (p.y - h.y) / (p.x - h.x) * (frame - p.x);
    }
    return p.y;
  }
  int lo = 0, hi = n - 1;
  while (hi - lo > 1) {
    const int m = (lo + hi) / 2;
    (vec(key(m), 1).x <= frame ? lo : hi) = m;
  }
  const Ref a = key(lo), b = key(hi);
  const vec2 pa = vec(a, 1), pb = vec(b, 1);
  const int ipo = a.i("ipo");
  if (ipo == 0) {
    return pa.y;
  }
  const double t = (frame - pa.x) / (pb.x - pa.x);
  if (ipo == 1) {
    return pa.y + t * (pb.y - pa.y);
  }
  if (ipo != 2) {
    scene->warn("easing keyframes are treated as Bezier: " + path);
  }
  const vec2 p[4] = {pa, vec(a, 2), vec(b, 0), pb};
  return evalBezier(p, frame);
}

static double evalFCurve(const Ref &fc, double frame, Scene *scene, const std::string &path)
{
  return applyModifiers(fc, evalKeys(fc, frame, scene, path), frame, scene, path);
}

// F-curves of an action that belong to the given slot.
static std::vector<Ref> actionCurves(const Ref &act, int slot)
{
  std::vector<Ref> curves;
  for (int s = 0; s < act.i("strip_keyframe_data_array_num"); s++) {
    const Ref strip = act.ptrArray("strip_keyframe_data_array", s);
    for (int c = 0; strip && c < strip.i("channelbag_array_num"); c++) {
      const Ref bag = strip.ptrArray("channelbag_array", c);
      if (bag && bag.i("slot_handle") == slot) {
        for (int f = 0; f < bag.i("fcurve_array_num"); f++) {
          if (const Ref fc = bag.ptrArray("fcurve_array", f)) {
            curves.push_back(fc);
          }
        }
      }
    }
  }
  return act.i("layer_array_num") == 0 ? act.list("curves") : curves;
}

AnimValues::AnimValues(const Ref &id, float frame, Scene *scene)
{
  if (scene->evaluated) {
    if (const auto it = scene->values.find(id.address()); it != scene->values.end()) {
      values_ = it->second.values_;
    }
    return;
  }
  const Ref adt = id.ptr("adt");
  if (!adt) {
    return;
  }
  const std::string owner = id.idName();
  if (!adt.list("drivers").empty()) {
    scene->warn("drivers are not evaluated, the stored value is used: " + owner);
  }
  auto apply = [&](const std::vector<Ref> &curves, double time) {
    for (const Ref &fc : curves) {
      if (!(fc.i("flag") & (1 << 4))) {  // FCURVE_MUTED
        const std::string path = fc.str("rna_path");
        values_[{path, fc.i("array_index")}] = evalFCurve(fc, time, scene, owner + "." + path);
      }
    }
  };
  // NLA: later tracks override earlier ones. Only full replace strips are evaluated.
  const auto tracks = adt.list("nla_tracks");
  bool solo = false;
  for (const Ref &t : tracks) {
    solo |= (t.i("flag") & (1 << 3)) != 0;
  }
  for (const Ref &t : tracks) {
    const int tf = t.i("flag");
    if ((adt.i("flag") & (1 << 1)) || (tf & (1 << 2 | 1 << 10)) || (solo && !(tf & (1 << 3)))) {
      continue;
    }
    Ref best;
    for (const Ref &s : t.list("strips")) {
      if (s.i("flag") & (1 << 12)) {
        continue;
      }
      if (frame >= s.f("start") || (!best && s.i("extendmode") == 0)) {
        if (frame <= s.f("end") || s.i("extendmode") != 2) {
          best = s;
        }
      }
    }
    if (!best) {
      continue;
    }
    if (best.i("blendmode") != 0 || best.i("type") != 0 || best.f("repeat", 1) != 1 || (best.i("flag") & (1 << 9 << 0) && best.f("blendin") != 0)) {
      scene->warn("NLA blending is simplified to a plain replace strip: " + owner);
    }
    const float sc = best.f("scale", 1) == 0 ? 1 : best.f("scale", 1);
    const float time = std::clamp((frame - best.f("start")) / sc + best.f("actstart"), best.f("actstart"), best.f("actend"));
    if (const Ref act = best.ptr("act")) {
      apply(actionCurves(act, best.i("action_slot_handle")), time);
    }
  }
  if (const Ref act = adt.ptr("action")) {
    apply(actionCurves(act, adt.i("slot_handle")), frame);
  }
}

double AnimValues::get(const std::string &path, int index, double def) const
{
  const auto it = values_.find({path, index});
  return it == values_.end() ? def : it->second;
}

}  // namespace brw
