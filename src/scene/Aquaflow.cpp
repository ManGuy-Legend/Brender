#include "Aquaflow.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <glm/gtc/packing.hpp>

namespace fs = std::filesystem;

namespace brw {

namespace {

// bpy.path.clean_name(): everything except A-Z, a-z, 0-9, '-' and characters above U+00FF becomes '_'.
std::string cleanName(const std::string &s)
{
  std::string r;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = uint8_t(s[i]);
    const size_t n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    const bool keep = c < 0x80 ? (isalnum(c) || c == '-') : c > 0xc3;
    r += keep ? s.substr(i, n) : "_";
    i += n;
  }
  return r;
}

std::string idpropStr(const Ref &group, const char *name)
{
  const Ref p = idpropFind(group, name);
  int64_t len = 0;
  const uint8_t *d = p ? p.sub("data").bytes("pointer", &len) : nullptr;
  if (!d) {
    return "";
  }
  const char *c = reinterpret_cast<const char *>(d);
  return std::string(c, strnlen(c, size_t(len)));
}

uint64_t idpropId(const Ref &group, const char *name)
{
  const Ref p = idpropFind(group, name);
  return p ? p.sub("data").rawPtr("pointer") : 0;
}

struct Array {
  std::string type;  // NumPy type such as "<f4".
  std::vector<size_t> shape;
  std::vector<uint8_t> data;
  size_t count() const { size_t n = 1; for (size_t s : shape) n *= s; return n; }
};

// Reads single arrays of a NumPy .npz file, which is a zip archive.
class Npz {
 public:
  explicit Npz(const std::string &path) : path_(path), in_(path, std::ios::binary)
  {
    if (!in_) {
      fail("cannot be opened");
    }
    in_.seekg(0, std::ios::end);
    const uint64_t size = uint64_t(in_.tellg());
    const uint64_t tail = std::min<uint64_t>(size, 65557);
    const std::vector<uint8_t> t = read(size - tail, tail);
    int64_t e = int64_t(tail) - 22;
    while (e >= 0 && u32(&t[size_t(e)]) != 0x06054b50) e--;
    if (e < 0) {
      fail("is not a zip archive");
    }
    const uint32_t n = u16(&t[size_t(e) + 10]), len = u32(&t[size_t(e) + 12]), at = u32(&t[size_t(e) + 16]);
    if (at == 0xffffffffu) {
      fail("is larger than 4 GB");
    }
    const std::vector<uint8_t> d = read(at, len);
    size_t p = 0;
    for (uint32_t i = 0; i < n && p + 46 <= d.size() && u32(&d[p]) == 0x02014b50; i++) {
      const size_t name = u16(&d[p + 28]), skip = name + u16(&d[p + 30]) + u16(&d[p + 32]);
      if (p + 46 + skip > d.size()) {
        break;
      }
      entries_[std::string(reinterpret_cast<const char *>(&d[p + 46]), name)] = {u16(&d[p + 10]), u32(&d[p + 20]), u32(&d[p + 24]), u32(&d[p + 42])};
      p += 46 + skip;
    }
  }

  bool has(const std::string &name) const { return entries_.count(name + ".npy") != 0; }

  Array get(const std::string &name)
  {
    const auto it = entries_.find(name + ".npy");
    if (it == entries_.end()) {
      fail("has no array " + name);
    }
    const Entry &e = it->second;
    const std::vector<uint8_t> h = read(e.offset, 30);
    if (u32(h.data()) != 0x04034b50) {
      fail("is damaged");
    }
    std::vector<uint8_t> b = read(e.offset + 30 + u16(&h[26]) + u16(&h[28]), e.packed);
    if (e.method == 8) {
      std::vector<uint8_t> r(e.size);
      z_stream z{};
      z.next_in = b.data();
      z.avail_in = e.packed;
      z.next_out = r.data();
      z.avail_out = e.size;
      const bool ok = inflateInit2(&z, -15) == Z_OK && inflate(&z, Z_FINISH) == Z_STREAM_END;
      inflateEnd(&z);
      if (!ok) {
        fail("is damaged");
      }
      b = std::move(r);
    }
    else if (e.method != 0) {
      fail("uses an unknown compression");
    }
    // Header: magic, version, length, then a Python dictionary such as
    // {'descr': '<f4', 'fortran_order': False, 'shape': (10, 3), }
    if (b.size() < 12 || memcmp(b.data(), "\x93NUMPY", 6)) {
      fail("is damaged");
    }
    const size_t start = b[6] >= 2 ? 12 : 10, len = b[6] >= 2 ? u32(&b[8]) : u16(&b[8]);
    if (start + len > b.size()) {
      fail("is damaged");
    }
    const std::string head(reinterpret_cast<const char *>(b.data()) + start, len);
    Array a;
    const auto after = [&](const char *key, char c) {
      const size_t k = head.find(key), v = k == std::string::npos ? k : head.find(c, k + strlen(key));
      if (v == std::string::npos) fail("is damaged");
      return v + 1;
    };
    const size_t t0 = after("'descr':", '\'');
    a.type = head.substr(t0, head.find('\'', t0) - t0);
    const size_t s0 = after("'shape':", '('), s1 = head.find(')', s0);
    for (size_t i = s0; i < s1;) {
      if (!isdigit(uint8_t(head[i]))) { i++; continue; }
      size_t v = 0;
      while (i < s1 && isdigit(uint8_t(head[i]))) v = v * 10 + size_t(head[i++] - '0');
      a.shape.push_back(v);
    }
    b.erase(b.begin(), b.begin() + ptrdiff_t(start + len));
    a.data = std::move(b);
    const size_t item = a.type.size() == 3 ? size_t(a.type[2] - '0') : 0;
    if (!item || item > 8 || a.data.size() / item < a.count()) {
      fail("is damaged");
    }
    // NumPy may store the columns one after another.
    if (a.shape.size() == 2 && head.find("'fortran_order': True") != std::string::npos) {
      const size_t rows = a.shape[0], columns = a.shape[1];
      std::vector<uint8_t> r(rows * columns * item);
      for (size_t c = 0; c < columns; c++) {
        for (size_t i = 0; i < rows; i++) memcpy(&r[(i * columns + c) * item], &a.data[(c * rows + i) * item], item);
      }
      a.data = std::move(r);
    }
    return a;
  }

  std::vector<float> floats(const std::string &name, size_t width)
  {
    const Array a = get(name);
    const size_t n = a.count();
    if (n % width) {
      fail("has an array with an unexpected shape: " + name);
    }
    std::vector<float> r(n);
    for (size_t i = 0; i < n; i++) {
      if (a.type == "<f4") memcpy(&r[i], &a.data[i * 4], 4);
      else if (a.type == "<f2") { uint16_t h; memcpy(&h, &a.data[i * 2], 2); r[i] = glm::unpackHalf1x16(h); }
      else if (a.type == "<f8") { double d; memcpy(&d, &a.data[i * 8], 8); r[i] = float(d); }
      else if (a.type == "|u1") r[i] = float(a.data[i]);
      else if (a.type == "<i4") { int v; memcpy(&v, &a.data[i * 4], 4); r[i] = float(v); }
      else fail("has an array of an unexpected type: " + name);
    }
    return r;
  }

  [[noreturn]] void fail(const std::string &what) const { throw std::runtime_error("Aquaflow cache file " + what + ": " + path_); }

 private:
  struct Entry { uint32_t method, packed, size, offset; };
  static uint32_t u16(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }
  static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }
  std::vector<uint8_t> read(uint64_t at, uint64_t n)
  {
    std::vector<uint8_t> r(static_cast<size_t>(n));
    in_.seekg(std::streamoff(at));
    if (n && !in_.read(reinterpret_cast<char *>(r.data()), std::streamsize(n))) {
      fail("is cut off");
    }
    return r;
  }

  std::string path_;
  std::ifstream in_;
  std::map<std::string, Entry> entries_;
};

std::vector<vec3> toVec3(const std::vector<float> &f)
{
  std::vector<vec3> r(f.size() / 3);
  if (!r.empty()) memcpy(r.data(), f.data(), r.size() * 12);
  return r;
}

}  // namespace

std::map<uint64_t, AquaflowOutput> findAquaflow(const Scene &scene)
{
  std::map<uint64_t, AquaflowOutput> r;
  for (const Ref &ob : scene.file->ids("OB")) {
    const Ref s = idpropGroup(ob, "aquaflow");
    if (!s || idpropNum(s, "role", 0) != 1 || idpropNum(s, "sim_type", 0) != 0) {
      continue;  // Only liquid domains, Blender plays the volumes of fire domains by itself.
    }
    AquaflowOutput o;
    o.settings = s;
    o.domain = ob.idName();
    std::string base = idpropStr(s, "cache_dir");
    base = scene.file->absPath(base.empty() ? "//cache_aquaflow" : base);
    const fs::path dir = fs::path(base) / cleanName(o.domain);
    const int frame = scene.frame - int(idpropNum(s, "playback_offset", 0));
    int best = INT_MIN;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      // frame_<number>.npz. The newest frame that is not after the current one is shown.
      const std::string n = it->path().filename().string();
      if (n.size() < 11 || n.rfind("frame_", 0) || n.substr(n.size() - 4) != ".npz") continue;
      const std::string digits = n.substr(6, n.size() - 10);
      if (digits.size() > 9 || digits.find_first_not_of("0123456789") != std::string::npos) continue;
      const int f = std::stoi(digits);
      o.baked = true;
      if (f <= frame && f > best) {
        best = f;
        o.file = it->path().string();
      }
    }
    for (const char *key : {"output", "output_whitewater"}) {
      if (const uint64_t id = idpropId(s, key)) {
        r[id] = o;
      }
    }
  }
  return r;
}

void loadAquaflowMesh(const AquaflowOutput &o, Mesh &out)
{
  Npz z(o.file);
  out.name = o.domain;
  out.positions = toVec3(z.floats("verts", 3));
  const Array q = z.get("quads");
  if (q.type != "<i4" || q.count() % 4) {
    z.fail("has faces of an unexpected type");
  }
  const size_t nv = out.positions.size(), nq = q.count() / 4;
  const int *idx = reinterpret_cast<const int *>(q.data.data());
  for (size_t i = 0; i < nq * 4; i++) {
    if (idx[i] < 0 || size_t(idx[i]) >= nv) {
      z.fail("has faces with missing points");
    }
  }
  // Point normals as in Blender: face normals weighted by the corner angles.
  std::vector<vec3> normal(nv, vec3(0));
  const auto unit = [](vec3 v) { const float l = glm::length(v); return l > 1e-35f ? v / l : vec3(0); };
  for (size_t f = 0; f < nq; f++) {
    vec3 p[4], e[4];
    for (int k = 0; k < 4; k++) p[k] = out.positions[size_t(idx[f * 4 + size_t(k)])];
    for (int k = 0; k < 4; k++) e[k] = unit(p[(k + 1) & 3] - p[k]);
    const vec3 n = unit(glm::cross(p[2] - p[0], p[3] - p[1]));
    for (int k = 0; k < 4; k++) {
      normal[size_t(idx[f * 4 + size_t(k)])] += n * std::acos(std::clamp(-glm::dot(e[(k + 3) & 3], e[k]), -1.0f, 1.0f));
    }
  }
  for (vec3 &n : normal) {
    n = n == vec3(0) ? vec3(0, 0, 1) : unit(n);
  }
  out.tris.reserve(nq * 2);
  for (size_t f = 0; f < nq; f++) {
    const glm::uvec4 v(idx[f * 4], idx[f * 4 + 1], idx[f * 4 + 2], idx[f * 4 + 3]);
    const vec3 a = out.positions[v[0]], d = out.positions[v[2]] - a;
    const vec3 c1 = glm::cross(d, out.positions[v[1]] - a), c2 = glm::cross(d, out.positions[v[3]] - a);
    if (glm::dot(c1, c2) > 0) {  // Concave: use the other diagonal.
      out.tris.push_back({v[0], v[1], v[3]});
      out.tris.push_back({v[1], v[2], v[3]});
    }
    else {
      out.tris.push_back({v[0], v[1], v[2]});
      out.tris.push_back({v[0], v[2], v[3]});
    }
  }
  out.triSlot.assign(out.tris.size(), 0);
  out.triSmooth.assign(out.tris.size(), 1);
  out.cornerNormals.reserve(out.tris.size() * 3);
  for (const uvec3 &t : out.tris) {
    for (int k = 0; k < 3; k++) out.cornerNormals.push_back(normal[t[k]]);
  }
}

// fill_points() of the add-on, with its display settings.
void loadAquaflowPoints(const AquaflowOutput &o, PointCloud &out)
{
  Npz z(o.file);
  if (!z.has("ww_pos")) {
    return;
  }
  const std::vector<vec3> pos = toVec3(z.floats("ww_pos", 3)), vel = toVec3(z.floats("ww_vel", 3));
  const std::vector<float> life = z.floats("ww_life", 1), kind = z.floats("ww_kind", 1), seed = z.floats("ww_seed", 1), cell = z.floats("cell", 1);
  const size_t n = pos.size();
  if (vel.size() != n || life.size() != n || kind.size() != n || seed.size() != n || cell.empty()) {
    z.fail("has whitewater arrays of different lengths");
  }
  const auto S = [&](const char *name, double def) { return float(idpropNum(o.settings, name, def)); };
  const bool shown[3] = {S("ww_show_spray", 1) != 0, S("ww_show_foam", 1) != 0, S("ww_show_bubbles", 1) != 0};
  const float scale[3] = {S("ww_spray_scale", 0.8), S("ww_foam_scale", 1), S("ww_bubble_scale", 1.3)};
  const float size = S("ww_size", 0.12), vary = S("ww_size_random", 0.6), display = S("ww_display", 100);
  for (size_t i = 0; i < n; i++) {
    const int k = int(kind[i]);
    if (k < 0 || k > 2 || !shown[k] || (display < 100 && !(seed[i] < display / 100))) {
      continue;
    }
    out.positions.push_back(pos[i]);
    out.radii.push_back(cell[0] * size * scale[k] * (1 - vary * std::fmod(seed[i] * 61.0f, 1.0f)));
    out.attributes["velocity"].push_back(vec4(vel[i], 1));
    out.attributes["life"].push_back(vec4(vec3(life[i]), 1));
    out.attributes["kind"].push_back(vec4(vec3(kind[i]), 1));
  }
}

}  // namespace brw
