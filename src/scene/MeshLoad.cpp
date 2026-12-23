// Mesh data-block to triangles, with the same corner normals Blender computes.
#include "MeshLoad.h"

#include <tuple>
#include <set>
#include <numeric>
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace brw {

namespace {

enum Domain { POINT = 0, EDGE = 1, FACE = 2, CORNER = 3 };
enum AttrType { T_BOOL = 0, T_INT8, T_INT16_2, T_INT32, T_INT32_2, T_FLOAT, T_FLOAT2, T_FLOAT3,
                T_FLOAT4X4, T_COLOR_BYTE, T_COLOR_FLOAT };

struct Attr {
  int type = 0, domain = 0;
  bool single = false;
  const uint8_t *data = nullptr;
  int64_t len = 0;
};

int typeSize(int t)
{
  switch (t) {
    case T_BOOL: case T_INT8: return 1;
    case T_INT16_2: case T_INT32: case T_FLOAT: case T_COLOR_BYTE: return 4;
    case T_INT32_2: case T_FLOAT2: return 8;
    case T_FLOAT3: return 12;
    case T_COLOR_FLOAT: case 11: case 13: return 16;  // Also quaternions and vectors of four.
    default: return 0;
  }
}

float srgbToLinear(float c)
{
  return c < 0.04045f ? std::max(c, 0.0f) / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

vec4 readAttr(const Attr &a, int64_t i)
{
  if (a.single) {
    i = 0;
  }
  const int size = typeSize(a.type);
  if (!size || (i + 1) * size > a.len) {
    return vec4(0);
  }
  const uint8_t *p = a.data + i * size;
  vec4 r(0, 0, 0, 1);
  switch (a.type) {
    case T_BOOL: r = vec4(vec3(p[0] ? 1.0f : 0.0f), 1); break;
    case T_INT8: r = vec4(vec3(float(int8_t(p[0]))), 1); break;
    case T_INT32: { int v; memcpy(&v, p, 4); r = vec4(vec3(float(v)), 1); break; }
    case T_FLOAT: { float v; memcpy(&v, p, 4); r = vec4(vec3(v), 1); break; }
    case T_FLOAT2: memcpy(&r, p, 8); break;
    case T_FLOAT3: memcpy(&r, p, 12); break;
    case T_COLOR_FLOAT: case 11: case 13: memcpy(&r, p, 16); break;
    case T_COLOR_BYTE:
      r = vec4(srgbToLinear(p[0] / 255.f), srgbToLinear(p[1] / 255.f), srgbToLinear(p[2] / 255.f),
               p[3] / 255.f);
      break;
  }
  return r;
}

// Mirrors blender::math::safe_acos_approx closely enough; the exact arc cosine is used.
float safeAcos(float x) { return std::acos(std::clamp(x, -1.0f, 1.0f)); }

struct CornerSpace {
  vec3 lnor{0}, ref{0}, ortho{0};
  float alpha = 0, beta = 0;
};

CornerSpace defineSpace(vec3 n, vec3 ref, vec3 other, const std::vector<vec3> &edges)
{
  CornerSpace s;
  const float threshold = 1.0f - 1e-4f, pi2 = 6.28318530718f;
  const float dr = glm::dot(ref, n), dother = glm::dot(other, n);
  s.lnor = n;
  if (std::abs(dr) >= threshold || std::abs(dother) >= threshold) {
    return s;
  }
  if (!edges.empty()) {
    for (const vec3 &e : edges) {
      s.alpha += safeAcos(glm::dot(e, n));
    }
    s.alpha /= float(edges.size());
  }
  else {
    s.alpha = 0.5f * (safeAcos(dr) + safeAcos(dother));
  }
  s.ref = glm::normalize(ref - n * dr);
  s.ortho = glm::normalize(glm::cross(n, s.ref));
  const vec3 op = glm::normalize(other - n * dother);
  const float d = glm::dot(s.ref, op);
  if (d < threshold) {
    const float b = safeAcos(d);
    s.beta = glm::dot(s.ortho, op) < 0 ? pi2 - b : b;
  }
  else {
    s.beta = pi2;
  }
  return s;
}

vec3 customNormal(const CornerSpace &s, int c0, int c1)
{
  if (c0 == 0 || s.alpha == 0 || s.beta == 0) {
    return s.lnor;
  }
  const float pi2 = 6.28318530718f;
  const float af = c0 / 32767.0f, bf = c1 / 32767.0f;
  const float alpha = (af > 0 ? s.alpha : pi2 - s.alpha) * af;
  vec3 r = s.lnor * std::cos(alpha);
  if (bf == 0) {
    return r + s.ref * std::sin(alpha);
  }
  const float beta = (bf > 0 ? s.beta : pi2 - s.beta) * bf;
  return r + s.ref * (std::sin(alpha) * std::cos(beta)) +
         s.ortho * (std::sin(alpha) * std::sin(beta));
}

vec3 safeNormalize(vec3 v, vec3 fallback = vec3(0, 0, 1))
{
  const float l = glm::length(v);
  return l > 1e-35f ? v / l : fallback;
}

std::map<std::string, Attr> storedAttributes(const Ref &id)
{
  std::map<std::string, Attr> attrs;
  if (const Ref st = id.sub("attribute_storage")) {
    for (int i = 0; i < st.i("dna_attributes_num"); i++) {
      const Ref a = st.ptr("dna_attributes", i);
      if (!a) {
        continue;
      }
      Attr r;
      r.type = a.i("data_type");
      r.domain = a.i("domain");
      const Ref d = a.ptr("data");
      r.single = a.i("storage_type") == 1 || d.i("is_single") != 0;
      r.data = d.bytes("data", &r.len);
      if (r.data) {
        attrs[a.str("name")] = r;
      }
    }
  }
  return attrs;
}

}  // namespace

vec4 readAttribute(const RawAttribute &a, size_t i)
{
  Attr r;
  r.type = a.type;
  r.single = a.single;
  r.data = a.data.data();
  r.len = int64_t(a.data.size());
  return readAttr(r, int64_t(i));
}

static std::vector<ivec2> edgesOf(const Mesh &m)
{
  if (!m.edges.empty()) {
    return m.edges;
  }
  std::set<std::pair<uint32_t, uint32_t>> e;
  for (const uvec3 &t : m.tris) {
    for (int k = 0; k < 3; k++) e.insert(std::minmax(t[k], t[(k + 1) % 3]));
  }
  std::vector<ivec2> r;
  for (const auto &[a, b] : e) r.push_back(ivec2(a, b));
  return r;
}

// A random number for each connected part, per vertex.
static std::vector<float> islands(const Mesh &m)
{
  std::vector<uint32_t> parent(m.positions.size());
  std::iota(parent.begin(), parent.end(), 0u);
  const auto find = [&](uint32_t x) {
    while (parent[x] != x) x = parent[x] = parent[parent[x]];
    return x;
  };
  for (const ivec2 &e : edgesOf(m)) {
    const uint32_t a = find(uint32_t(e.x)), b = find(uint32_t(e.y));
    parent[std::max(a, b)] = std::min(a, b);
  }
  std::vector<float> r(parent.size());
  for (uint32_t i = 0; i < r.size(); i++) {
    uint32_t h = find(i) * 0x9e3779b9u + 0x7f4a7c15u;
    h = (h ^ (h >> 16)) * 0x7feb352du;
    h = (h ^ (h >> 15)) * 0x846ca68bu;
    r[i] = float((h ^ (h >> 16)) >> 8) / 16777216.0f;
  }
  return r;
}

// Curvature the way Cycles measures it, see attr_create_pointiness() there.
static std::vector<float> pointiness(const Mesh &m)
{
  const size_t n = m.positions.size();
  // Vertices at the same place count as one.
  std::vector<uint32_t> order(n), same(n);
  std::iota(order.begin(), order.end(), 0u);
  const auto less = [&](uint32_t a, uint32_t b) { const vec3 &x = m.positions[a], &y = m.positions[b]; return std::tie(x.x, x.y, x.z) < std::tie(y.x, y.y, y.z); };
  std::sort(order.begin(), order.end(), less);
  for (size_t i = 0; i < n; i++) {
    same[order[i]] = i && m.positions[order[i]] == m.positions[order[i - 1]] ? same[order[i - 1]] : order[i];
  }
  std::vector<vec3> normal(n, vec3(0)), sum(n, vec3(0));
  std::vector<int> count(n, 0);
  for (size_t t = 0; t < m.tris.size(); t++) {
    const vec3 p[3] = {m.positions[m.tris[t].x], m.positions[m.tris[t].y], m.positions[m.tris[t].z]};
    const vec3 c = glm::cross(p[1] - p[0], p[2] - p[0]);
    if (glm::dot(c, c) == 0) continue;
    for (int k = 0; k < 3; k++) {
      const vec3 a = glm::normalize(p[(k + 1) % 3] - p[k]), b = glm::normalize(p[(k + 2) % 3] - p[k]);
      normal[same[m.tris[t][k]]] += glm::normalize(c) * std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f));
    }
  }
  std::set<std::pair<uint32_t, uint32_t>> edges;
  for (const ivec2 &e : edgesOf(m)) {
    if (same[size_t(e.x)] != same[size_t(e.y)]) edges.insert(std::minmax(same[size_t(e.x)], same[size_t(e.y)]));
  }
  for (const auto &[a, b] : edges) {
    const vec3 d = glm::normalize(m.positions[b] - m.positions[a]);
    sum[a] += d;
    sum[b] -= d;
    count[a]++;
    count[b]++;
  }
  std::vector<float> raw(n, 0.0f);
  for (size_t i = 0; i < n; i++) {
    if (count[i] && glm::dot(normal[i], normal[i]) > 0) raw[i] = std::acos(std::clamp(glm::dot(glm::normalize(normal[i]), sum[i] / float(count[i])), -1.0f, 1.0f)) / 3.14159265f;
  }
  std::vector<float> r = raw;
  for (const auto &[a, b] : edges) {
    r[a] += raw[b];
    r[b] += raw[a];
  }
  for (size_t i = 0; i < n; i++) r[i] /= float(count[i] + 1);
  for (size_t i = 0; i < n; i++) r[i] = r[same[i]];
  return r;
}

const std::vector<vec4> *Mesh::attribute(const std::string &n)
{
  if (const auto it = attributes.find(n); it != attributes.end()) {
    return &it->second;
  }
  if (n == ".pointiness" || n == ".island") {
    std::vector<vec4> &v = attributes[n];
    const std::vector<float> values = n == ".island" ? islands(*this) : pointiness(*this);
    v.resize(tris.size() * 3);
    for (size_t t = 0; t < tris.size(); t++) {
      for (int k = 0; k < 3; k++) v[t * 3 + size_t(k)] = vec4(values[tris[t][k]]);
    }
    return &v;
  }
  const auto it = raw.find(n);
  if (it == raw.end() || it->second.domain == EDGE || it->second.data.empty()) {
    return nullptr;
  }
  const RawAttribute &a = it->second;
  std::vector<vec4> &v = attributes[n];
  v.resize(tris.size() * 3);
  for (size_t t = 0; t < tris.size(); t++) {
    for (int k = 0; k < 3; k++) {
      v[t * 3 + size_t(k)] = readAttribute(a, a.domain == CORNER ? triCorners[t][k] : a.domain == POINT ? tris[t][k] : triFace[t]);
    }
  }
  return &v;
}

bool loadMesh(const Ref &me, Mesh &out, Scene &scene)
{
  out.name = me.idName();
  const int nVert = me.i("totvert"), nPoly = me.i("totpoly"), nCorner = me.i("totloop");
  if (nVert == 0 || nPoly == 0) {
    return false;
  }

  std::map<std::string, Attr> attrs = storedAttributes(me);
  // Files from before Blender 5 keep attributes in CustomData layers.
  const std::map<int, int> cdTypes = {{10, T_FLOAT}, {11, T_INT32}, {45, T_INT8}, {47, T_COLOR_FLOAT},
                                      {17, T_COLOR_BYTE}, {48, T_FLOAT3}, {49, T_FLOAT2},
                                      {50, T_BOOL}, {46, T_INT32_2}, {52, T_INT32_2}, {8, T_FLOAT}};
  const std::pair<const char *, int> domains[] = {{"vdata", POINT}, {"edata", EDGE}, {"pdata", FACE}, {"ldata", CORNER}};
  for (const auto &[field, domain] : domains) {
    const Ref cd = me.sub(field);
    for (int i = 0; cd && i < cd.i("totlayer"); i++) {
      const Ref l = cd.ptr("layers", i);
      const int type = l ? l.i("type") : -1;
      Attr r;
      r.domain = domain;
      r.data = l ? l.bytes("data", &r.len) : nullptr;
      if (!r.data) {
        continue;
      }
      if (type == 41 && domain == CORNER) {  // CD_CUSTOMLOOPNORMAL
        r.type = T_INT16_2;
        attrs.emplace("custom_normal", r);
      }
      else if (const auto it = cdTypes.find(type); it != cdTypes.end()) {
        r.type = it->second;
        attrs.emplace(l.str("name"), r);
        if (type == 49 && out.renderUv.empty() && i >= 0 && l.i("active_rnd") >= 0) {
          out.renderUv = l.str("name");
        }
      }
    }
  }

  auto find = [&](const char *n) -> const Attr * {
    const auto it = attrs.find(n);
    return it == attrs.end() ? nullptr : &it->second;
  };
  const Attr *pos = find("position"), *cv = find(".corner_vert"), *ce = find(".corner_edge");
  if (!pos || !cv || cv->len < int64_t(nCorner) * 4 || pos->len < int64_t(nVert) * 12) {
    scene.warn("mesh uses an unsupported storage layout: " + out.name);
    return false;
  }
  out.positions.resize(size_t(nVert));
  memcpy(out.positions.data(), pos->data, size_t(nVert) * 12);
  const int *cornerVert = reinterpret_cast<const int *>(cv->data);
  const int *cornerEdge = ce ? reinterpret_cast<const int *>(ce->data) : nullptr;

  int64_t offLen = 0;
  const int *offsets = reinterpret_cast<const int *>(me.bytes("poly_offset_indices", &offLen));
  if (!offsets || offLen < int64_t(nPoly + 1) * 4) {
    scene.warn("mesh has no face offsets: " + out.name);
    return false;
  }

  const Attr *matIdx = find("material_index"), *sharpFace = find("sharp_face"),
             *sharpEdge = find("sharp_edge"), *custom = find("custom_normal");
  auto flag = [&](const Attr *a, int i) {
    return a && a->type == T_BOOL && a->data[a->single ? 0 : i] != 0;
  };

  // Face normals.
  std::vector<vec3> faceN(static_cast<size_t>(nPoly));
  for (int f = 0; f < nPoly; f++) {
    const int s = offsets[f], n = offsets[f + 1] - s;
    vec3 N(0);
    if (n == 4) {
      const vec3 a = out.positions[size_t(cornerVert[s])], b = out.positions[size_t(cornerVert[s + 1])],
                 c = out.positions[size_t(cornerVert[s + 2])], d = out.positions[size_t(cornerVert[s + 3])];
      N = glm::cross(a - c, b - d);
    }
    else {
      for (int i = 0; i < n; i++) {
        const vec3 p = out.positions[size_t(cornerVert[s + i])], q = out.positions[size_t(cornerVert[s + (i + 1) % n])];
        N += vec3((p.y - q.y) * (p.z + q.z), (p.z - q.z) * (p.x + q.x), (p.x - q.x) * (p.y + q.y));
      }
    }
    faceN[size_t(f)] = safeNormalize(N);
  }

  // Corner normals.
  bool anySmooth = false, anySharp = false;
  for (int f = 0; f < nPoly; f++) {
    (flag(sharpFace, f) ? anySharp : anySmooth) = true;
  }
  if (sharpEdge && sharpEdge->type == T_BOOL) {
    for (int64_t i = 0; i < sharpEdge->len; i++) {
      anySharp |= sharpEdge->data[i] != 0;
    }
  }
  const bool useCustom = custom && custom->type == T_INT16_2 && custom->domain == CORNER;
  const bool freeNormals = custom && custom->type == T_FLOAT3;
  const bool cornerDomain = useCustom || freeNormals || (anySmooth && anySharp);

  std::vector<vec3> cornerN(static_cast<size_t>(nCorner));
  if (freeNormals) {
    for (int f = 0; f < nPoly; f++) {
      for (int c = offsets[f]; c < offsets[f + 1]; c++) {
        const int64_t i = custom->domain == CORNER ? c : custom->domain == POINT ? cornerVert[c] : f;
        cornerN[size_t(c)] = safeNormalize(vec3(readAttr(*custom, i)), faceN[size_t(f)]);
      }
    }
  }
  else if (!anySmooth && !useCustom) {
    for (int f = 0; f < nPoly; f++) {
      for (int c = offsets[f]; c < offsets[f + 1]; c++) {
        cornerN[size_t(c)] = faceN[size_t(f)];
      }
    }
  }
  else {
    std::vector<int> cornerFace(static_cast<size_t>(nCorner)), start(size_t(nVert) + 1), list(static_cast<size_t>(nCorner));
    for (int f = 0; f < nPoly; f++) {
      for (int c = offsets[f]; c < offsets[f + 1]; c++) {
        cornerFace[size_t(c)] = f;
        start[size_t(cornerVert[c]) + 1]++;
      }
    }
    for (size_t i = 1; i < start.size(); i++) {
      start[i] += start[i - 1];
    }
    {
      std::vector<int> at(start.begin(), start.end() - 1);
      for (int c = 0; c < nCorner; c++) {
        list[size_t(at[size_t(cornerVert[c])]++)] = c;
      }
    }
    struct Edge { int a = -1, b = -1; bool sharp = false, used = false, toward = false; vec3 dir{0}; };
    struct Info { int corner, face, ep, en; };
    std::vector<Info> infos;
    std::vector<Edge> edges;
    std::vector<int> others, fan;
    std::vector<vec3> dirs;
    std::vector<uint8_t> done;
    for (int v = 0; v < nVert; v++) {
      const int b = start[size_t(v)], e = start[size_t(v) + 1];
      if (b == e) {
        continue;
      }
      infos.clear();
      edges.clear();
      others.clear();
      auto edgeOf = [&](int ov) {
        for (size_t i = 0; i < others.size(); i++) {
          if (others[i] == ov) {
            return int(i);
          }
        }
        others.push_back(ov);
        Edge ed;
        ed.dir = safeNormalize(out.positions[size_t(ov)] - out.positions[size_t(v)], vec3(0));
        edges.push_back(ed);
        return int(others.size() - 1);
      };
      for (int i = b; i < e; i++) {
        const int c = list[size_t(i)], f = cornerFace[size_t(c)], s = offsets[f], n = offsets[f + 1] - s;
        const int cp = s + (c - s + n - 1) % n, cn = s + (c - s + 1) % n;
        Info in{c, f, edgeOf(cornerVert[cp]), 0};
        in.en = edgeOf(cornerVert[cn]);
        infos.push_back(in);
      }
      for (size_t i = 0; i < infos.size(); i++) {
        const Info &in = infos[i];
        const int f = in.face, s = offsets[f], n = offsets[f + 1] - s;
        for (int side = 0; side < 2; side++) {
          Edge &ed = edges[size_t(side ? in.en : in.ep)];
          const bool toward = side == 0;
          if (cornerDomain && flag(sharpFace, f)) {
            ed.sharp = true;
            continue;
          }
          const int ec = toward ? s + (in.corner - s + n - 1) % n : in.corner;
          if (!ed.used && !ed.sharp) {
            ed.used = true;
            ed.sharp = cornerEdge && flag(sharpEdge, cornerEdge[ec]);
            ed.a = int(i);
            ed.toward = toward;
          }
          else if (ed.b < 0 && !ed.sharp && ed.toward != toward) {
            ed.b = int(i);
          }
          else {
            ed.sharp = true;
          }
        }
      }
      auto cross = [&](int cur, int ei) {
        const Edge &ed = edges[size_t(ei)];
        return (ed.sharp || ed.a < 0 || ed.b < 0) ? -1 : (ed.a == cur ? ed.b : ed.a);
      };
      done.assign(infos.size(), 0);
      for (size_t i0 = 0; i0 < infos.size(); i0++) {
        if (done[i0]) {
          continue;
        }
        fan.assign(1, int(i0));
        bool cyclic = false;
        for (int cur = int(i0);;) {
          cur = cross(cur, infos[size_t(cur)].en);
          if (cur < 0) {
            break;
          }
          if (cur == int(i0) || fan.size() > infos.size()) {
            cyclic = true;
            break;
          }
          fan.push_back(cur);
        }
        std::reverse(fan.begin(), fan.end());
        if (cyclic) {
          std::rotate(fan.begin(), std::min_element(fan.begin(), fan.end(), [&](int x, int y) {
                        return infos[size_t(x)].corner < infos[size_t(y)].corner; }), fan.end());
        }
        else {
          for (int cur = int(i0); fan.size() <= infos.size();) {
            cur = cross(cur, infos[size_t(cur)].ep);
            if (cur < 0) {
              break;
            }
            fan.push_back(cur);
          }
        }
        vec3 N(0);
        if (fan.size() == 1) {
          N = faceN[size_t(infos[size_t(fan[0])].face)];
        }
        else {
          for (int k : fan) {
            const Info &in = infos[size_t(k)];
            N += faceN[size_t(in.face)] * safeAcos(glm::dot(edges[size_t(in.ep)].dir, edges[size_t(in.en)].dir));
          }
          N = safeNormalize(N, faceN[size_t(infos[size_t(fan[0])].face)]);
        }
        if (useCustom) {
          const int e0 = infos[size_t(fan.front())].en, e1 = infos[size_t(fan.back())].ep;
          dirs.clear();
          int s0 = 0, s1 = 0;
          for (int k : fan) {
            const Info &in = infos[size_t(k)];
            if (fan.size() > 1) {
              dirs.push_back(edges[size_t(in.en)].dir);
            }
            const int16_t *cd = reinterpret_cast<const int16_t *>(custom->data) + (custom->single ? 0 : in.corner * 2);
            s0 += cd[0];
            s1 += cd[1];
          }
          if (fan.size() > 1 && e0 != e1) {
            dirs.push_back(edges[size_t(e1)].dir);
          }
          N = customNormal(defineSpace(N, edges[size_t(e0)].dir, edges[size_t(e1)].dir, dirs),
                           s0 / int(fan.size()), s1 / int(fan.size()));
        }
        for (int k : fan) {
          cornerN[size_t(infos[size_t(k)].corner)] = N;
          done[size_t(k)] = 1;
        }
      }
    }
  }

  // Triangulate.
  std::vector<uvec3> triCorner;
  std::vector<int> triFace;
  auto emit = [&](int a, int b, int c, int f) {
    triCorner.push_back(uvec3(a, b, c));
    triFace.push_back(f);
  };
  auto P = [&](int c) { return out.positions[size_t(cornerVert[c])]; };
  for (int f = 0; f < nPoly; f++) {
    const int s = offsets[f], n = offsets[f + 1] - s;
    if (n == 3) {
      emit(s, s + 1, s + 2, f);
    }
    else if (n == 4) {
      const vec3 d02 = P(s + 2) - P(s);
      const vec3 c1 = glm::cross(d02, P(s + 1) - P(s)), c2 = glm::cross(d02, P(s + 3) - P(s));
      if (glm::dot(c1, c2) > 0) {  // Concave: use the other diagonal.
        emit(s, s + 1, s + 3, f);
        emit(s + 1, s + 2, s + 3, f);
      }
      else {
        emit(s, s + 1, s + 2, f);
        emit(s, s + 2, s + 3, f);
      }
    }
    else {
      // Ear clipping in the plane of the face.
      const vec3 N = faceN[size_t(f)];
      const vec3 X = glm::normalize(std::abs(N.x) > 0.9f ? glm::cross(N, vec3(0, 1, 0)) : glm::cross(N, vec3(1, 0, 0)));
      const vec3 Y = glm::cross(N, X);
      std::vector<int> poly(static_cast<size_t>(n));
      std::vector<vec2> q(static_cast<size_t>(n));
      for (int i = 0; i < n; i++) {
        poly[size_t(i)] = i;
        q[size_t(i)] = vec2(glm::dot(P(s + i), X), glm::dot(P(s + i), Y));
      }
      auto area = [&](int a, int b, int c) {
        const vec2 u = q[size_t(b)] - q[size_t(a)], w = q[size_t(c)] - q[size_t(a)];
        return u.x * w.y - u.y * w.x;
      };
      while (poly.size() > 3) {
        size_t best = 0;
        bool found = false;
        for (size_t i = 0; i < poly.size() && !found; i++) {
          const int a = poly[(i + poly.size() - 1) % poly.size()], b = poly[i], c = poly[(i + 1) % poly.size()];
          if (area(a, b, c) <= 0) {
            continue;
          }
          bool inside = false;
          for (int k : poly) {
            inside |= k != a && k != b && k != c && area(a, b, k) >= 0 && area(b, c, k) >= 0 && area(c, a, k) >= 0;
          }
          if (!inside) {
            best = i;
            found = true;
          }
        }
        emit(s + poly[(best + poly.size() - 1) % poly.size()], s + poly[best], s + poly[(best + 1) % poly.size()], f);
        poly.erase(poly.begin() + ptrdiff_t(best));
      }
      emit(s + poly[0], s + poly[1], s + poly[2], f);
    }
  }

  const size_t nt = triCorner.size();
  out.tris.resize(nt);
  out.triSlot.resize(nt);
  out.triSmooth.resize(nt);
  out.cornerNormals.resize(nt * 3);
  for (size_t t = 0; t < nt; t++) {
    const int f = triFace[t];
    for (int k = 0; k < 3; k++) {
      out.tris[t][k] = uint32_t(cornerVert[triCorner[t][k]]);
      out.cornerNormals[t * 3 + size_t(k)] = cornerN[triCorner[t][k]];
    }
    out.triSlot[t] = matIdx ? uint32_t(std::max(0.0f, readAttr(*matIdx, f).x)) : 0;
    out.triSmooth[t] = cornerDomain || !flag(sharpFace, f);
  }

  for (const auto &[name, a] : attrs) {
    if (name == "position" || name == "custom_normal" || name[0] == '.' || a.domain == EDGE || !typeSize(a.type)) {
      continue;
    }
    std::vector<vec4> v(nt * 3);
    for (size_t t = 0; t < nt; t++) {
      for (int k = 0; k < 3; k++) {
        const int c = int(triCorner[t][k]);
        v[t * 3 + size_t(k)] = readAttr(a, a.domain == CORNER ? c : a.domain == POINT ? cornerVert[c] : triFace[t]);
      }
    }
    out.attributes[name] = std::move(v);
    if (a.type == T_FLOAT2 && a.domain == CORNER && out.renderUv.empty()) {
      out.renderUv = name;
    }
  }
  if (const std::string uv = me.str("default_uv_map_attribute"); out.attributes.count(uv)) {
    out.renderUv = uv;
  }
  out.renderColor = me.str("default_color_attribute");
  return true;
}

bool loadPoints(const Ref &pt, PointCloud &out, Scene &scene)
{
  const size_t n = size_t(std::max(pt.i("totpoint"), 0));
  if (!n) {
    return false;
  }
  const std::map<std::string, Attr> attrs = storedAttributes(pt);
  const auto pos = attrs.find("position");
  if (pos == attrs.end() || pos->second.type != T_FLOAT3) {
    scene.warn("point cloud uses an unsupported storage layout: " + pt.idName());
    return false;
  }
  const auto rad = attrs.find("radius");
  for (size_t i = 0; i < n; i++) {
    out.positions.push_back(vec3(readAttr(pos->second, int64_t(i))));
    out.radii.push_back(rad == attrs.end() ? 0.01f : readAttr(rad->second, int64_t(i)).x);
  }
  for (const auto &[name, a] : attrs) {
    if (name == "position" || name == "radius" || name[0] == '.' || !typeSize(a.type)) {
      continue;
    }
    std::vector<vec4> &v = out.attributes[name];
    for (size_t i = 0; i < n; i++) {
      v.push_back(readAttr(a, int64_t(i)));
    }
  }
  return true;
}

}  // namespace brw
