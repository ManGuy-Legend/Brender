// Port of curvemap_make_table() and BKE_curvemap_evaluateF() (blenkernel/intern/colortools.cc) and
// of curvemapping_color_to_array() (intern/cycles/blender/util.h).
#include "CurveTable.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace brw {

namespace {

enum { AUTO = 1, VECT = 2, AUTO_ANIM = 4 };
constexpr int RESOL = 32, TABLE = 256;

struct Bezier {
  vec2 left{0}, point{0}, right{0};
  int handle = AUTO;
};

// calchandle_curvemap(). Both handles of a curve widget always have the same type.
void handles(Bezier &b, const Bezier *prev, const Bezier *next)
{
  const vec2 p1 = prev ? prev->point : 2.0f * b.point - next->point;
  const vec2 p3 = next ? next->point : 2.0f * b.point - prev->point;
  const vec2 da = b.point - p1, db = p3 - b.point;
  float la = glm::length(da), lb = glm::length(db);
  la = la == 0 ? 1 : la;
  lb = lb == 0 ? 1 : lb;
  if (b.handle == VECT) {
    b.left = b.point - da / 3.0f;
    b.right = b.point + db / 3.0f;
    return;
  }
  const vec2 t = db / lb + da / la;
  const float len = glm::length(t) * 2.5614f;
  if (len == 0) {
    return;
  }
  b.left = b.point - t * (la / len);
  b.right = b.point + t * (lb / len);
  if (b.handle == AUTO_ANIM && prev && next) {
    const float y = b.point.y, y1 = prev->point.y, y2 = next->point.y;
    if ((y1 <= y && y2 <= y) || (y1 >= y && y2 >= y)) {
      b.left.y = b.right.y = y;
    }
    else if (y1 <= y) {
      b.left.y = std::max(y1, b.left.y);
      b.right.y = std::min(y2, b.right.y);
    }
    else {
      b.left.y = std::min(y1, b.left.y);
      b.right.y = std::max(y2, b.right.y);
    }
  }
}

// BKE_curve_correct_bezpart() and BKE_curve_forward_diff_bezier().
void segment(const Bezier &a, const Bezier &b, std::vector<vec2> &out)
{
  vec2 v1 = a.point, v2 = a.right, v3 = b.left, v4 = b.point;
  const vec2 h1 = v1 - v2, h2 = v4 - v3;
  const float len = v4.x - v1.x, used = std::abs(h1.x) + std::abs(h2.x);
  if (used != 0 && used > len) {
    v2 = v1 - h1 * (len / used);
    v3 = v4 - h2 * (len / used);
  }
  for (int i = 0; i < RESOL; i++) {
    const float t = float(i) / float(RESOL - 1), s = 1 - t;
    out.push_back(v1 * (s * s * s) + v2 * (3 * s * s * t) + v3 * (3 * s * t * t) + v4 * (t * t * t));
  }
}

struct Curve {
  std::vector<float> table;
  float minX = 0, maxX = 0;    // Range of the table.
  float first = 0, last = 0;   // Positions of the outer points.
  vec2 extIn{-1, 0}, extOut{-1, 0};
  bool extrapolate = false;

  float extend(float x, vec2 a, vec2 b) const
  {
    if (x <= a.x) {
      return !extrapolate ? a.y : extIn.x == 0 ? a.y + extIn.y * 10000.0f : a.y + extIn.y * (x - a.x) / extIn.x;
    }
    if (x >= b.x) {
      return !extrapolate ? b.y : extOut.x == 0 ? b.y - extOut.y * 10000.0f : b.y + extOut.y * (x - b.x) / extOut.x;
    }
    return 0;
  }

  float operator()(float x) const
  {
    const float range = (maxX - minX) / TABLE;
    const float f = range != 0 ? (x - minX) / range : 0;
    if (f < 0 || f > TABLE) {
      return extend(x, vec2(minX, table[0]), vec2(maxX, table[TABLE]));
    }
    const int i = int(f);
    return i >= TABLE ? table[TABLE] : table[size_t(i)] + (table[size_t(i) + 1] - table[size_t(i)]) * (f - float(i));
  }
};

Curve makeCurve(const Ref &mapping, int index)
{
  const Ref cm = mapping.sub("cm", index);
  const int flag = mapping.i("flag");
  const bool wrap = flag & (1 << 5);
  Curve c;
  c.extrapolate = flag & (1 << 4);
  std::vector<Bezier> b;
  for (int i = 0; i < cm.i("totpoint"); i++) {
    const Ref p = cm.ptr("curve", i);
    if (!p) {
      break;
    }
    const int f = p.i("flag");
    Bezier x;
    x.point = vec2(p.f("x"), p.f("y"));
    x.handle = f & 2 ? VECT : f & 4 ? AUTO_ANIM : AUTO;
    b.push_back(x);
  }
  if (b.size() < 2) {
    c.table.assign(TABLE + 1, 0.0f);
    return c;
  }
  c.first = b.front().point.x;
  c.last = b.back().point.x;
  const Ref clip = mapping.sub("clipr");
  c.minX = clip.f("xmin");
  c.maxX = clip.f("xmax", 1);
  for (const Bezier &x : b) {
    c.minX = std::min(c.minX, x.point.x);
    c.maxX = std::max(c.maxX, x.point.x);
  }

  const vec2 shift(c.maxX - c.minX, 0);
  const size_t n = b.size();
  Bezier pre = b.back(), post = b.front();
  pre.point -= shift;
  post.point += shift;
  for (size_t i = 0; i < n; i++) {
    handles(b[i], i ? &b[i - 1] : wrap ? &pre : nullptr, i + 1 < n ? &b[i + 1] : wrap ? &post : nullptr);
  }
  pre.left = b.back().left - shift;
  pre.right = b.back().right - shift;
  post.left = b.front().left + shift;
  post.right = b.front().right + shift;

  // The outer handles point to the closest handle instead of the next point.
  if (n > 2 && !wrap) {
    if (Bezier &a = b.front(); a.handle == AUTO) {
      vec2 v = b[1].left;
      v.x = std::max(v.x, a.point.x);
      v -= a.point;
      if (const float l = glm::length(v); l > FLT_EPSILON) {
        v *= glm::length(a.right - a.point) / l;
        a.right = a.point + v;
        a.left = a.point - v;
      }
    }
    if (Bezier &a = b.back(); a.handle == AUTO) {
      vec2 v = b[n - 2].right;
      v.x = std::min(v.x, a.point.x);
      v -= a.point;
      if (const float l = glm::length(v); l > FLT_EPSILON) {
        v *= glm::length(a.left - a.point) / l;
        a.left = a.point + v;
        a.right = a.point - v;
      }
    }
  }

  std::vector<vec2> pts;
  if (wrap) segment(pre, b[0], pts);
  for (size_t i = 0; i + 1 < n; i++) segment(b[i], b[i + 1], pts);
  if (wrap) segment(b.back(), post, pts);

  const auto direction = [](vec2 v) { return v == vec2(0) ? vec2(-1, 0) : glm::normalize(v); };
  c.extIn = direction(b.front().left - b.front().point);
  c.extOut = direction(b.back().point - b.back().right);

  size_t k = 0;
  const size_t end = pts.size() - 1;
  for (int i = 0; i <= TABLE; i++) {
    const float x = c.minX + shift.x / TABLE * float(i);
    while (k != end && x >= pts[k].x) k++;
    float y;
    if ((k == 0 || (k == end && x >= pts[k].x)) && !wrap) {
      y = std::abs(x - pts[k].x) <= 1e-6f ? pts[k].y : c.extend(x, pts[0], pts[end]);
    }
    else {
      const vec2 p = pts[k], q = pts[k ? k - 1 : 0];
      const float d = p.x - q.x, f = d > FLT_EPSILON ? (p.x - x) / d : 0;
      y = f * q.y + (1 - f) * p.y;
    }
    c.table.push_back(y);
  }
  return c;
}

}  // namespace

CurveTable bakeCurves(const Ref &mapping, int curves, bool combined)
{
  std::vector<Curve> c;
  for (int i = 0; i < (combined ? 4 : curves); i++) {
    c.push_back(makeCurve(mapping, i));
  }
  CurveTable r;
  r.extrapolate = c[0].extrapolate;
  r.minX = FLT_MAX;
  r.maxX = -FLT_MAX;
  for (const Curve &x : c) {
    r.minX = std::min(r.minX, x.first);
    r.maxX = std::max(r.maxX, x.last);
  }
  if (!(r.maxX > r.minX)) {
    r.minX = 0;
    r.maxX = 1;
  }
  for (int i = 0; i < CurveTable::SIZE; i++) {
    float x = r.minX + (r.maxX - r.minX) * float(i) / float(CurveTable::SIZE - 1);
    if (combined) x = c[3](x);
    vec4 v(0);
    for (int k = 0; k < curves; k++) v[k] = c[size_t(k)](x);
    r.values.push_back(v);
  }
  return r;
}

}  // namespace brw
