#include "NodeCompiler.h"

#include "CurveTable.h"
#include "Ies.h"
#include "Sky.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <fstream>
#include <iterator>

namespace brw {

static std::string fmt(const char *f, ...)
{
  va_list a, b;
  va_start(a, f);
  va_copy(b, a);
  std::string s(size_t(vsnprintf(nullptr, 0, f, a)), 0);
  vsnprintf(s.data(), s.size() + 1, f, b);
  va_end(a);
  va_end(b);
  return s;
}

// Constants stay symbolic until finish(): \1<index>\2 is a float, \3<index>\2 an unsigned integer.
static vec3 rgbToHsv(vec3 c)
{
  const float mx = std::max({c.x, c.y, c.z}), mn = std::min({c.x, c.y, c.z}), d = mx - mn;
  float h = 0;
  if (d > 0) h = mx == c.x ? (c.y - c.z) / d : mx == c.y ? 2 + (c.z - c.x) / d : 4 + (c.x - c.y) / d;
  h /= 6;
  return vec3(h < 0 ? h + 1 : h, mx != 0 ? d / mx : 0, mx);
}
static vec3 hsvToRgb(vec3 c)
{
  const vec3 n = glm::clamp(vec3(std::abs(c.x * 6 - 3) - 1, 2 - std::abs(c.x * 6 - 2), 2 - std::abs(c.x * 6 - 4)), vec3(0), vec3(1));
  return ((n - 1.0f) * c.y + 1.0f) * c.z;
}
static vec3 rgbToHsl(vec3 c)
{
  const float mx = std::max({c.x, c.y, c.z}), mn = std::min({c.x, c.y, c.z}), l = std::min(1.0f, (mx + mn) / 2), d = mx - mn;
  return vec3(rgbToHsv(c).x, d == 0 ? 0 : l > 0.5f ? d / (2 - mx - mn) : d / (mx + mn), l);
}
static vec3 hslToRgb(vec3 c)
{
  const vec3 n = glm::clamp(vec3(std::abs(c.x * 6 - 3) - 1, 2 - std::abs(c.x * 6 - 2), 2 - std::abs(c.x * 6 - 4)), vec3(0), vec3(1));
  return (n - 0.5f) * ((1 - std::abs(2 * c.z - 1)) * c.y) + c.z;
}

struct TreeCompiler {
  enum Type { F, V, C };
  struct Value {
    std::string code;
    Type type = F;
    bool constant = false;
    vec3 k{0};
  };
  struct Tree {
    std::map<std::pair<uint64_t, std::string>, std::pair<Ref, Ref>> links;  // Input to source.
    std::map<uint64_t, Ref> nodes;
  };
  struct Scope {  // Node group instance.
    Ref tree, groupNode;
    const Scope *parent = nullptr;
    int id = 0;
    std::shared_ptr<Tree> info;
    std::shared_ptr<AnimValues> anim;
  };
  struct Source {
    const Scope *scope = nullptr;
    Ref node, socket;
    explicit operator bool() const { return bool(node); }
  };

  NodeCompiler &c;
  std::string name;
  std::vector<float> params;
  std::set<size_t> animated;
  std::string out;
  std::vector<std::map<std::string, Value>> cache{1};
  std::vector<std::unique_ptr<Scope>> scopes;
  std::map<uint64_t, std::shared_ptr<Tree>> trees;
  std::map<std::string, const Scope *> groupScopes;
  std::vector<std::string> attributes;
  int next = 0;
  bool isVolume = false, isWorld = false, isLight = false;
  int materialPass = 0;
  bool isDisplacement = false;
  std::string ctx = "c";

  void warn(const std::string &w) { c.scene_.warn(w + " (" + name + ")"); }

  // Animated values stay out of the code, so that it only has to be compiled for the first frame.
  std::string num(float v, bool changes = false)
  {
    if (changes) animated.insert(params.size());
    params.push_back(v);
    return fmt("\1%zu\2", params.size() - 1);
  }
  std::string unum(uint32_t v)
  {
    float f;
    memcpy(&f, &v, 4);
    params.push_back(f);
    return fmt("\3%zu\2", params.size() - 1);
  }
  static std::string lit(double v) { std::string s = fmt("%.9g", v); return s.find_first_of(".en") == std::string::npos ? s + ".0" : s; }
  Value constF(float v, bool changes = false) { Value r; r.code = num(v, changes); r.constant = true; r.k = vec3(v); return r; }
  Value constV(vec3 v, Type t, bool changes = false)
  {
    Value r;
    r.type = t;
    r.constant = true;
    r.k = v;
    r.code = "float3(" + num(v.x, changes) + ", " + num(v.y, changes) + ", " + num(v.z, changes) + ")";
    return r;
  }
  Value make(Type t, const std::string &expr)
  {
    Value r;
    r.type = t;
    r.code = fmt("v%d", next++);
    out += std::string(t == F ? "    float " : "    float3 ") + r.code + " = " + expr + ";\n";
    return r;
  }
  static std::string toF(const Value &v) { return v.type == F ? v.code : v.type == C ? "lum(" + v.code + ")" : "avg(" + v.code + ")"; }
  static std::string toV(const Value &v) { return v.type == F ? "float3(" + v.code + ")" : v.code; }

  void push() { cache.emplace_back(); }
  void pop() { cache.pop_back(); }

  // Graph ---------------------------------------------------------------------------------------

  const Scope *scopeFor(const Ref &tree, const Ref &groupNode, const Scope *parent)
  {
    const std::string key = fmt("%d/%llx/%llx", parent ? parent->id : -1, (unsigned long long)groupNode.address(), (unsigned long long)tree.address());
    if (const auto it = groupScopes.find(key); it != groupScopes.end()) {
      return it->second;
    }
    auto s = std::make_unique<Scope>();
    s->tree = tree;
    s->groupNode = groupNode;
    s->parent = parent;
    s->id = int(scopes.size());
    auto &info = trees[tree.address()];
    if (!info) {
      info = std::make_shared<Tree>();
      for (const Ref &l : tree.list("links")) {
        if ((l.i("flag") & (1 << 4)) || !l.ptr("tonode") || !l.ptr("fromnode")) {
          continue;
        }
        info->links[{l.ptr("tonode").address(), l.ptr("tosock").str("identifier")}] = {l.ptr("fromnode"), l.ptr("fromsock")};
      }
    }
    s->info = info;
    s->anim = std::make_shared<AnimValues>(tree, float(c.scene_.frame), &c.scene_);
    const Scope *p = s.get();
    scopes.push_back(std::move(s));
    return groupScopes[key] = p;
  }

  static Ref socket(const Ref &node, const char *list, const std::string &id)
  {
    for (const Ref &s : node.list(list)) {
      if (s.str("identifier") == id) {
        return s;
      }
    }
    return Ref();
  }

  // Follows a link through reroutes, muted nodes and groups.
  Source source(const Scope *s, const Ref &node, const std::string &sock, const Scope **constScope = nullptr, Ref *constSocket = nullptr)
  {
    Ref n = node;
    std::string in = sock;
    for (int guard = 0; guard < 256; guard++) {
      const auto it = s->info->links.find({n.address(), in});
      if (it == s->info->links.end()) {
        if (constScope) {
          *constScope = s;
          *constSocket = socket(n, "inputs", in);
        }
        return {};
      }
      const Ref from = it->second.first, fs = it->second.second;
      const std::string id = from.str("idname");
      if (id == "NodeReroute") {
        n = from;
        in = from.list("inputs").empty() ? "" : from.list("inputs")[0].str("identifier");
        continue;
      }
      if (from.i("flag") & (1 << 9)) {  // Muted: pass the first input of the same type.
        std::string pick;
        for (const Ref &i : from.list("inputs")) {
          if (!(i.i("flag") & (1 << 3)) && i.i("type") == fs.i("type") && (pick.empty() || (s->info->links.count({from.address(), i.str("identifier")}) && !s->info->links.count({from.address(), pick})))) {
            pick = i.str("identifier");
          }
        }
        if (pick.empty()) {
          return {};
        }
        n = from;
        in = pick;
        continue;
      }
      if (id == "NodeGroupInput") {
        if (!s->parent) {
          return {};
        }
        n = s->groupNode;
        in = fs.str("identifier");
        s = s->parent;
        continue;
      }
      if (id == "ShaderNodeGroup") {
        const Ref tree = from.ptr("id");
        if (!tree) {
          return {};
        }
        s = scopeFor(tree, from, s);
        Ref outNode;
        for (const Ref &k : tree.list("nodes")) {
          if (k.str("idname") == "NodeGroupOutput" && (!outNode || (k.i("flag") & (1 << 6)))) {
            outNode = k;
          }
        }
        if (!outNode) {
          return {};
        }
        n = outNode;
        in = fs.str("identifier");
        continue;
      }
      return {s, from, fs};
    }
    return {};
  }

  Value constant(const Scope *s, const Ref &sock)
  {
    if (!sock) {
      return constF(0);
    }
    const Ref d = sock.ptr("default_value");
    const int type = sock.i("type");
    std::string path;
    if (s && !s->anim->empty()) {  // nodes["Name"].inputs[i].default_value
      for (const Ref &n : s->tree.list("nodes")) {
        int i = 0;
        for (const Ref &k : n.list("inputs")) {
          if (k.address() == sock.address()) {
            path = "nodes[\"" + n.str("name") + "\"].inputs[" + std::to_string(i) + "].default_value";
          }
          i++;
        }
      }
    }
    auto v = [&](int i, float def) {
      const float x = d.f("value", def, i);
      return path.empty() ? x : float(s->anim->get(path, i, x));
    };
    const bool changes = !path.empty() && (s->anim->has(path, 0) || s->anim->has(path, 1) || s->anim->has(path, 2));
    switch (type) {
      case 1: return constV(vec3(v(0, 0), v(1, 0), v(2, 0)), V, changes);
      case 2: return constV(vec3(v(0, 0), v(1, 0), v(2, 0)), C, changes);
      default: return constF(v(0, 0), changes);
    }
  }

  bool linked(const Scope *s, const Ref &n, const std::string &in) { return bool(source(s, n, in)); }

  Value input(const Scope *s, const Ref &n, const std::string &in)
  {
    const Scope *cs = s;
    Ref csock;
    if (const Source src = source(s, n, in, &cs, &csock)) {
      return output(src);
    }
    return constant(cs, csock);
  }
  std::string inF(const Scope *s, const Ref &n, const char *in) { return toF(input(s, n, in)); }
  std::string inV(const Scope *s, const Ref &n, const char *in) { return toV(input(s, n, in)); }
  std::string normal(const Scope *s, const Ref &n, const char *in = "Normal")
  {
    return linked(s, n, in) ? inV(s, n, in) : ctx + ".N";
  }

  int attribute(const std::string &n)
  {
    auto &list = isVolume ? c.volumeAttributes : c.surfaceAttributes;
    if (!isVolume && std::find(attributes.begin(), attributes.end(), n) == attributes.end()) {
      attributes.push_back(n);
    }
    const auto it = std::find(list.begin(), list.end(), n);
    if (it != list.end()) {
      return int(it - list.begin());
    }
    list.push_back(n);
    return int(list.size() - 1);
  }
  std::string attrExpr(const std::string &n)
  {
    if (isVolume) {
      return fmt("volumeAttribute(%s, %d)", ctx.c_str(), attribute(n));
    }
    return isWorld ? "float4(0)" : fmt("attribute(%s, %d)", ctx.c_str(), attribute(n));
  }
  std::string uv(const std::string &map)
  {
    if (isVolume || isWorld) {
      return "float3(0)";
    }
    if (c.isRenderUv(map)) {
      return "float3(" + ctx + ".uv, 0)";
    }
    return "float3(" + attrExpr(map) + ".xy, 0)";
  }
  std::string generated()
  {
    return isWorld ? ctx + ".P" : isVolume ? ctx + ".P" : attrExpr(".generated") + ".xyz";
  }
  std::string texCoord(const Scope *s, const Ref &n) { return linked(s, n, "Vector") ? inV(s, n, "Vector") : generated(); }

  int rampTable(const std::vector<vec4> &t)
  {
    for (size_t i = 0; i + 256 <= c.ramps.size(); i += 256) {
      if (!memcmp(&c.ramps[i], t.data(), 256 * sizeof(vec4))) {
        return int(i);
      }
    }
    c.ramps.insert(c.ramps.end(), t.begin(), t.end());
    return int(c.ramps.size() - 256);
  }

  // Appends constants to the table read by shaders and returns their place.
  std::string table(const std::vector<vec4> &t)
  {
    const size_t n = t.size();
    for (size_t i = 0; i + n <= c.ramps.size(); i++) {
      if (!memcmp(&c.ramps[i], t.data(), n * sizeof(vec4))) {
        return unum(uint32_t(i));
      }
    }
    c.ramps.insert(c.ramps.end(), t.begin(), t.end());
    return unum(uint32_t(c.ramps.size() - n));
  }
  std::string matrixTable(const mat4 &m)
  {
    std::vector<vec4> r;
    for (int i = 0; i < 3; i++) r.push_back(vec4(m[0][i], m[1][i], m[2][i], m[3][i]));
    return table(r);
  }
  // Attribute of the object, or of what made an instance of it.
  std::string objectAttribute(const std::string &n)
  {
    const auto &list = c.scene_.objectAttributes;
    const auto it = std::find(list.begin(), list.end(), n);
    if (it == list.end() || isWorld || isLight) return "float4(0)";
    return fmt("gExtra[gObjects[%s.obj].values + %d]", ctx.c_str(), int(it - list.begin()));
  }
  float animated1(const Scope *s, const Ref &n, const char *prop, float def)
  {
    return float(s->anim->get("nodes[\"" + n.str("name") + "\"]." + prop, 0, def));
  }

  std::vector<vec4> bakeColorBand(const Ref &cb)
  {
    struct Stop { float p; vec4 c; };
    std::vector<Stop> st;
    for (int i = 0; i < cb.i("tot"); i++) {
      const Ref d = cb.sub("data", i);
      st.push_back({d.f("pos"), vec4(d.f("r"), d.f("g"), d.f("b"), d.f("a"))});
    }
    std::stable_sort(st.begin(), st.end(), [](const Stop &a, const Stop &b) { return a.p < b.p; });
    // Follows BKE_colorband_evaluate() of Blender.
    const int mode = cb.i("color_mode"), ip = mode == 0 ? cb.i("ipotype") : 0, hue = cb.i("ipotype_hue"), tot = int(st.size());
    const auto toHs = [&](const vec4 &v) { return mode == 1 ? rgbToHsv(vec3(v)) : rgbToHsl(vec3(v)); };
    const auto mixHue = [&](float f, float a, float b) {
      a -= std::floor(a);
      b -= std::floor(b);
      int k = 0;
      if (hue == 0) k = a < b && b - a > 0.5f ? 1 : a > b && b - a < -0.5f ? 2 : 0;
      else if (hue == 1) k = a == b || (a < b && b - a < 0.5f) ? 1 : a > b && b - a > -0.5f ? 2 : 0;
      else if (hue == 2) k = a < b ? 1 : 0;
      else k = a > b ? 2 : 0;
      const float r = (1 - f) * (a + (k == 1 ? 1 : 0)) + f * (b + (k == 2 ? 1 : 0));
      return r - std::floor(r);
    };
    std::vector<vec4> r(256, vec4(0, 0, 0, 1));
    for (int i = 0; i < 256 && tot; i++) {
      const float x = float(i) / 255.0f;
      vec4 &o = r[size_t(i)];
      const bool spline = ip == 2 || ip == 3;
      if (tot == 1 || (!spline && x <= st[0].p)) {
        o = st[0].c;
        continue;
      }
      int a = 0;
      while (a < tot && st[size_t(a)].p <= x) a++;
      if (a == tot && !spline) {
        o = st.back().c;
        continue;
      }
      Stop s1 = a == tot ? Stop{1, st.back().c} : st[size_t(a)], s2 = a == 0 ? Stop{0, st[0].c} : st[size_t(a - 1)];
      if (ip == 4) {
        o = s2.c;
        continue;
      }
      float f = s2.p != s1.p ? (x - s1.p) / (s2.p - s1.p) : a != tot ? 0.0f : 1.0f;  // From right to left.
      if (spline) {
        const vec4 c0 = a >= tot - 1 ? s1.c : st[size_t(a + 1)].c, c3 = a < 2 ? s2.c : st[size_t(a - 2)].c;
        f = std::clamp(f, 0.0f, 1.0f);
        const float f2 = f * f, f3 = f2 * f;
        const vec4 w = ip == 3 ? vec4(-0.71f * f3 + 1.42f * f2 - 0.71f * f, 1.29f * f3 - 2.29f * f2 + 1, -1.29f * f3 + 1.58f * f2 + 0.71f * f, 0.71f * f3 - 0.71f * f2)
                               : vec4(-f3 / 6 + 0.5f * f2 - 0.5f * f + 1 / 6.0f, 0.5f * f3 - f2 + 2 / 3.0f, -0.5f * f3 + 0.5f * f2 + 0.5f * f + 1 / 6.0f, f3 / 6);
        o = glm::clamp(w.w * c3 + w.z * s2.c + w.y * s1.c + w.x * c0, vec4(0), vec4(1));
        continue;
      }
      if (ip == 1) f = f * f * (3 - 2 * f);
      if (mode) {
        const vec3 p = toHs(s1.c), q = toHs(s2.c);
        const vec3 h(mixHue(f, p.x, q.x), glm::mix(p.y, q.y, f), glm::mix(p.z, q.z, f));
        o = vec4(mode == 1 ? hsvToRgb(h) : hslToRgb(h), glm::mix(s1.c.w, s2.c.w, f));
      }
      else o = glm::mix(s1.c, s2.c, f);
    }
    return r;
  }

  // Value nodes ----------------------------------------------------------------------------------

  Value output(const Source &src)
  {
    const std::string key = fmt("%s|%d|%llx|", ctx.c_str(), src.scope->id, (unsigned long long)src.node.address()) + src.socket.str("identifier");
    for (auto it = cache.rbegin(); it != cache.rend(); ++it) {
      if (const auto f = it->find(key); f != it->end()) {
        return f->second;
      }
    }
    const Value v = evaluate(src.scope, src.node, src.socket.str("identifier"), src.socket);
    cache.back()[key] = v;
    return v;
  }

  Value image(const Scope *s, const Ref &n, bool alpha, bool env)
  {
    const Ref st = n.ptr("storage");
    ImageRequest rq;
    rq.image = n.ptr("id");
    rq.iuser = st.sub("iuser");
    const int interp = st.i("interpolation");
    rq.closest = interp == 1;
    for (const auto &[to, from] : s->info->links) {
      rq.alphaUsed |= from.first.address() == n.address() && from.second.str("identifier") == "Alpha";
    }
    if (!rq.image) {
      return alpha ? constF(1) : constV(vec3(1, 0, 1), C);
    }
    const ImageResult im = c.loadImage_(rq);
    if (im.texture < 0 && im.tiles.empty()) {
      return alpha ? constF(1) : constV(vec3(1, 0, 1), C);
    }
    if (alpha && im.opaque && st.i("extension") != 2) {
      return constF(1);
    }
    // Color and alpha share one lookup.
    const std::string key = fmt("%s|img|%d|%llx", ctx.c_str(), s->id, (unsigned long long)n.address());
    Value tex;
    bool found = false;
    for (auto it = cache.rbegin(); it != cache.rend() && !found; ++it) {
      if (const auto f = it->find(key); f != it->end()) {
        tex = f->second;
        found = true;
      }
    }
    if (!found) {
      const int ext = env ? 0 : st.i("extension");
      const uint32_t sampler = uint32_t((ext == 0 ? 0 : ext == 3 ? 1 : 2) * 2 + (rq.closest ? 0 : 1));
      const uint32_t mode = im.mode | (ext == 2 ? 2u : 0u) | (interp >= 2 ? 8u : 0u) | (im.tiles.empty() ? 0u : 16u);
      std::string texture = unum(uint32_t(im.texture));
      if (!im.tiles.empty()) {
        c.features.tiles = true;
        std::vector<vec4> list{vec4(float(im.tiles.size()), 0, 0, 0)};
        for (const ivec2 &t : im.tiles) list.push_back(vec4(float(t.x), float(t.y), 0, 0));
        texture = table(list);
      }
      const std::string head = "(" + texture + ", " + unum(sampler) + ", " + unum(mode) + ", ";
      std::string e;
      const std::string co = env ? (linked(s, n, "Vector") ? inV(s, n, "Vector") : ctx + ".P") : linked(s, n, "Vector") ? inV(s, n, "Vector") : uv("");
      const int proj = st.i("projection");
      if (env) {
        e = "texImage" + head + (proj != 0 ? "dirToMirrorBall(" : "dirToEquirect(") + co + "))";
      }
      else if (proj == 1) {
        e = "texBox" + head + co + ", " + ctx + ".N, " + num(st.f("projection_blend")) + ")";
      }
      else {
        e = "texImage" + head + (proj == 2 ? "toSphere(" + co + " * 2 - 1)" : proj == 3 ? "toTube(" + co + " * 2 - 1)" : "(" + co + ").xy") + ")";
      }
      tex.code = fmt("t%d", next++);
      out += "    float4 " + tex.code + " = " + e + ";\n";
      cache.back()[key] = tex;
    }
    Value r;
    r.type = alpha ? F : C;
    r.code = tex.code + (alpha ? ".w" : ".xyz");
    return r;
  }

  // Generic node with several outputs held in a struct-like set of variables.
  std::string temp(const char *type, const std::string &init)
  {
    const std::string v = fmt("w%d", next++);
    out += std::string("    ") + type + " " + v + (init.empty() ? "" : " = " + init) + ";\n";
    return v;
  }
  std::string shared(const Scope *s, const Ref &n, const char *tag, const std::function<std::string()> &build)
  {
    const std::string key = fmt("%s|%s|%d|%llx", ctx.c_str(), tag, s->id, (unsigned long long)n.address());
    for (auto it = cache.rbegin(); it != cache.rend(); ++it) {
      if (const auto f = it->find(key); f != it->end()) {
        return f->second.code;
      }
    }
    Value v;
    v.code = build();
    cache.back()[key] = v;
    return v.code;
  }

  Value evaluate(const Scope *s, const Ref &n, const std::string &o, const Ref &sock)
  {
    const std::string id = n.str("idname");
    const Ref st = n.ptr("storage");
    const int c1 = n.i("custom1"), c2 = n.i("custom2");

    if (id == "ShaderNodeValue" || id == "ShaderNodeRGB") {
      const Ref d = sock.ptr("default_value");
      const std::string path = "nodes[\"" + n.str("name") + "\"].outputs[0].default_value";
      auto v = [&](int i) { return float(s->anim->get(path, i, d.f("value", 0, i))); };
      const bool changes = s->anim->has(path, 0) || s->anim->has(path, 1) || s->anim->has(path, 2);
      return id == "ShaderNodeValue" ? constF(v(0), changes) : constV(vec3(v(0), v(1), v(2)), C, changes);
    }
    if (id == "ShaderNodeTexImage") return image(s, n, o == "Alpha", false);
    if (id == "ShaderNodeTexEnvironment") return image(s, n, false, true);
    if (id == "ShaderNodeUVMap") return make(V, uv(st.str("uv_map")));
    if (id == "ShaderNodeAttribute" || id == "ShaderNodeVertexColor") {
      const bool vc = id == "ShaderNodeVertexColor";
      std::string a = st.str(vc ? "layer_name" : "name");
      if (const int type = vc ? 0 : st.i("type"); type >= 1 && type <= 3) {
        const std::string v = shared(s, n, "attr", [&] {
          if (type != 3) return temp("float4", objectAttribute((type == 1 ? "O" : "I") + a));
          const auto it = c.scene_.layerAttributes.find(a);
          return temp("float4", it == c.scene_.layerAttributes.end() ? "float4(0)" : "gRamps[" + table({it->second}) + "]");
        });
        return o == "Alpha" ? make(F, v + ".w") : o == "Fac" || o == "Factor" ? make(F, "avg(" + v + ".xyz)") : make(o == "Vector" ? V : C, v + ".xyz");
      }
      if (vc && a.empty()) a = ".rendercolor";
      const std::string v = shared(s, n, "attr", [&] { return temp("float4", attrExpr(a)); });
      if (o == "Alpha") return make(F, v + ".w");
      if (o == "Fac" || o == "Factor") return make(F, isVolume ? v + ".x" : "avg(" + v + ".xyz)");
      return make(o == "Vector" ? V : C, v + ".xyz");
    }
    if (id == "ShaderNodeSeparateColor" || id == "ShaderNodeSeparateRGB" || id == "ShaderNodeSeparateXYZ" || id == "ShaderNodeSeparateHSV") {
      const char *in = id == "ShaderNodeSeparateColor" ? "Color" : id == "ShaderNodeSeparateXYZ" ? "Vector" : id == "ShaderNodeSeparateRGB" ? "Image" : "Color";
      std::string v = inV(s, n, in);
      const int mode = id == "ShaderNodeSeparateColor" ? st.i("mode") : id == "ShaderNodeSeparateHSV" ? 1 : 0;
      if (mode) v = shared(s, n, "sep", [&] { return temp("float3", std::string(mode == 1 ? "rgbToHsv(" : "rgbToHsl(") + v + ")"); });
      const char *k = (o == "Red" || o == "X" || o == "R" || o == "H") ? ".x" : (o == "Green" || o == "Y" || o == "G" || o == "S") ? ".y" : ".z";
      return make(F, v + k);
    }
    if (id == "ShaderNodeCombineColor" || id == "ShaderNodeCombineRGB" || id == "ShaderNodeCombineXYZ" || id == "ShaderNodeCombineHSV") {
      const auto in = n.list("inputs");
      std::string v = "float3(" + toF(input(s, n, in[0].str("identifier"))) + ", " + toF(input(s, n, in[1].str("identifier"))) + ", " + toF(input(s, n, in[2].str("identifier"))) + ")";
      const int mode = id == "ShaderNodeCombineColor" ? st.i("mode") : id == "ShaderNodeCombineHSV" ? 1 : 0;
      if (mode) v = (mode == 1 ? "hsvToRgb(" : "hslToRgb(") + v + ")";
      return make(id == "ShaderNodeCombineXYZ" ? V : C, v);
    }
    if (id == "ShaderNodeMath") {
      const std::string e = fmt("math(%d, ", c1) + inF(s, n, "Value") + ", " + inF(s, n, "Value_001") + ", " + inF(s, n, "Value_002") + ")";
      return make(F, (c2 & 1) ? "saturate(" + e + ")" : e);
    }
    if (id == "ShaderNodeVectorMath") {
      const std::string v = shared(s, n, "vm", [&] {
        const std::string a = inV(s, n, "Vector"), b = inV(s, n, "Vector_001"), d = inV(s, n, "Vector_002"), sc = inF(s, n, "Scale");
        const std::string r = temp("float3", ""), f = r + "f";
        out += "    float " + f + ";\n" + fmt("    vectorMath(%d, ", c1) + a + ", " + b + ", " + d + ", " + sc + ", " + r + ", " + f + ");\n";
        return r;
      });
      return o == "Value" ? make(F, v + "f") : make(V, v);
    }
    if (id == "ShaderNodeMix") {
      const int type = st.i("data_type");  // 0 float, 1 vector, 2 color.
      const bool uniform = st.i("factor_mode") == 0 || type != 1;
      std::string f = uniform ? inF(s, n, "Factor_Float") : inV(s, n, "Factor_Vector");
      if (st.i("clamp_factor")) f = "saturate(" + f + ")";
      if (type == 0) return make(F, "lerp(" + inF(s, n, "A_Float") + ", " + inF(s, n, "B_Float") + ", " + f + ")");
      if (type == 1) return make(V, "lerp(" + inV(s, n, "A_Vector") + ", " + inV(s, n, "B_Vector") + ", " + f + ")");
      if (type == 2) {
        const std::string e = fmt("mixColor(%d, ", st.i("blend_type")) + f + ", " + inV(s, n, "A_Color") + ", " + inV(s, n, "B_Color") + ")";
        return make(C, st.i("clamp_result") ? "saturate(" + e + ")" : e);
      }
      warn("rotation mix is not supported");
      return constF(0);
    }
    if (id == "ShaderNodeMixRGB") {
      const std::string e = fmt("mixColor(%d, saturate(", c1) + inF(s, n, "Fac") + "), " + inV(s, n, "Color1") + ", " + inV(s, n, "Color2") + ")";
      return make(C, (c2 & 2) ? "saturate(" + e + ")" : e);
    }
    if (id == "ShaderNodeMapRange") {
      const int type = st.i("interpolation_type");
      const char *cl = st.i("clamp") ? "true" : "false";
      if (st.i("data_type") == 1 || o == "Vector") {
        const std::string v = inV(s, n, "Vector"), a = inV(s, n, "From_Min_FLOAT3"), b = inV(s, n, "From_Max_FLOAT3"), d = inV(s, n, "To_Min_FLOAT3"), e = inV(s, n, "To_Max_FLOAT3"), k = inV(s, n, "Steps_FLOAT3");
        std::string r = "float3(";
        for (const char *x : {".x", ".y", ".z"}) {
          r += std::string(x[1] == 'x' ? "" : ", ") + "mapRange((" + v + ")" + x + ", (" + a + ")" + x + ", (" + b + ")" + x + ", (" + d + ")" + x + ", (" + e + ")" + x + ", (" + k + ")" + x + fmt(", %d, %s)", type, cl);
        }
        return make(V, r + ")");
      }
      return make(F, "mapRange(" + inF(s, n, "Value") + ", " + inF(s, n, "From Min") + ", " + inF(s, n, "From Max") + ", " + inF(s, n, "To Min") + ", " + inF(s, n, "To Max") + ", " + inF(s, n, "Steps") + fmt(", %d, %s)", type, cl));
    }
    if (id == "ShaderNodeClamp") {
      const std::string a = inF(s, n, "Min"), b = inF(s, n, "Max"), v = inF(s, n, "Value");
      return make(F, c1 == 1 ? "clamp(" + v + ", min(" + a + ", " + b + "), max(" + a + ", " + b + "))" : "min(max(" + v + ", " + a + "), " + b + ")");
    }
    if (id == "ShaderNodeValToRGB") {
      const int base = rampTable(bakeColorBand(st));
      const std::string f = inF(s, n, linkedName(n, {"Fac", "Factor"}));
      const std::string v = shared(s, n, "ramp", [&] { return temp("float4", "rampLookup(" + unum(uint32_t(base)) + ", " + f + (st.i("ipotype") == 4 ? ", false)" : ", true)")); });
      return o == "Alpha" ? make(F, v + ".w") : make(C, v + ".xyz");
    }
    if (id == "ShaderNodeRGBCurve" || id == "ShaderNodeVectorCurve" || id == "ShaderNodeFloatCurve") {
      const bool rgb = id == "ShaderNodeRGBCurve", single = id == "ShaderNodeFloatCurve";
      const CurveTable t = bakeCurves(st, single ? 1 : 3, rgb);
      const int base = int(c.ramps.size());
      c.ramps.insert(c.ramps.end(), t.values.begin(), t.values.end());
      const std::string v = single ? "float3(" + inF(s, n, "Value") + ")" : inV(s, n, rgb ? "Color" : "Vector");
      const std::string r = "curveLookup(" + unum(uint32_t(base)) + ", " + v + ", " + lit(t.minX) + ", " + lit(t.maxX) + (t.extrapolate ? ", true, " : ", false, ") + inF(s, n, linkedName(n, {"Fac", "Factor"})) + ")";
      return single ? make(F, r + ".x") : make(rgb ? C : V, r);
    }
    if (id == "ShaderNodeHueSaturation")
      return make(C, "hueSat(" + inV(s, n, "Color") + ", " + inF(s, n, "Hue") + ", " + inF(s, n, "Saturation") + ", " + inF(s, n, "Value") + ", " + inF(s, n, linkedName(n, {"Fac", "Factor"})) + ")");
    if (id == "ShaderNodeBrightContrast")
      return make(C, "brightContrast(" + inV(s, n, "Color") + ", " + inF(s, n, linkedName(n, {"Bright", "Brightness"})) + ", " + inF(s, n, "Contrast") + ")");
    if (id == "ShaderNodeGamma") return make(C, "gammaColor(" + inV(s, n, "Color") + ", " + inF(s, n, "Gamma") + ")");
    if (id == "ShaderNodeInvert") {
      const std::string v = inV(s, n, "Color");
      return make(C, "lerp(" + v + ", 1 - " + v + ", " + inF(s, n, linkedName(n, {"Fac", "Factor"})) + ")");
    }
    if (id == "ShaderNodeRGBToBW") return make(F, "lum(" + inV(s, n, "Color") + ")");
    if (id == "ShaderNodeBlackbody") return make(C, "blackbodyColor(" + inF(s, n, "Temperature") + ")");
    if (id == "ShaderNodeMapping") {
      const std::string v = inV(s, n, "Vector"), a = inV(s, n, "Location"), r = inV(s, n, "Rotation"), k = inV(s, n, "Scale");
      return make(V, fmt("mapping(%d, ", c1) + v + ", " + a + ", " + r + ", " + k + ")");
    }
    if (id == "ShaderNodeTexCoord") {
      const bool instancer = c1 != 0 && !isWorld && !isLight;  // Of the object that made the instance.
      if (instancer && o == "UV") return make(V, "float3(gObjects[" + ctx + ".obj].uv, 0)");
      if (instancer && o == "Generated") return make(V, "gObjects[" + ctx + ".obj].generated");
      if (o == "Object" && n.ptr("id")) {
        if (const auto m = c.scene_.objectMatrices.find("OB" + n.ptr("id").idName()); m != c.scene_.objectMatrices.end()) {
          return make(V, "transformPoint(" + matrixTable(glm::inverse(m->second)) + ", " + ctx + ".P)");
        }
        warn("texture coordinates from another object use the shaded object");
      }
      if (isLight) {
        if (o == "UV") return make(V, "float3(" + ctx + ".uv, 0)");
        if (o == "Object") return make(V, ctx + ".lampP");
        if (o == "Normal") return make(V, ctx + ".lampN");
        if (o == "Generated") return make(V, ctx + ".P");
      }
      if (o == "UV") return make(V, uv(""));
      if (o == "Generated") return make(V, generated());
      if (o == "Normal") return make(V, isWorld ? "c.P" : ctx + ".N");
      if (o == "Object") return make(V, isWorld ? ctx + ".P" : "objectCoord(" + ctx + ")");
      if (o == "Camera") return make(V, "cameraCoord(" + ctx + ")");
      if (o == "Reflection") return make(V, isWorld ? "c.P" : "reflect(-" + ctx + ".I, " + ctx + ".N)");
      return make(V, "windowCoord(" + ctx + ")");
    }
    if (id == "ShaderNodeNewGeometry") {
      if (o == "Position") return make(V, ctx + ".P");
      if (o == "Normal") return make(V, ctx + ".N");
      if (o == "True Normal") return make(V, ctx + ".Ng");
      if (o == "Incoming") return make(V, ctx + ".I");
      if (o == "Backfacing") return make(F, ctx + ".backfacing ? 1.0 : 0.0");
      if (o == "Parametric") return make(V, "float3(1 - " + ctx + ".bary.x - " + ctx + ".bary.y, " + ctx + ".bary.x, 0)");
      if (o == "Tangent") return make(V, "radialTangent(" + ctx + ")");
      if (isWorld || isVolume || isLight) return constF(0);
      return make(F, attrExpr(o == "Pointiness" ? ".pointiness" : ".island") + ".x");
    }
    if (id == "ShaderNodeObjectInfo") {
      if (o == "Material Index") return constF(float(materialPass));
      if (isWorld || isLight) return constF(0);
      const std::string b = "gObjects[" + ctx + ".obj]";
      if (o == "Location") return make(V, "float3(" + b + ".toWorld[0].w, " + b + ".toWorld[1].w, " + b + ".toWorld[2].w)");
      if (o == "Color") return make(C, b + ".color.xyz");
      if (o == "Alpha") return make(F, b + ".color.w");
      if (o == "Object Index") return make(F, b + ".passIndex");
      if (o == "Random") return make(F, b + ".random");
      return constF(0);
    }
    if (id == "ShaderNodeLightPath") {
      const std::string r = ctx + ".ray";
      if (o == "Is Camera Ray") return make(F, "(" + r + " & RAY_CAMERA) != 0 ? 1.0 : 0.0");
      if (o == "Is Shadow Ray") return make(F, "(" + r + " & RAY_SHADOW) != 0 ? 1.0 : 0.0");
      if (o == "Is Diffuse Ray") return make(F, "(" + r + " & RAY_DIFFUSE) != 0 ? 1.0 : 0.0");
      if (o == "Is Singular Ray") return make(F, "(" + r + " & RAY_SINGULAR) != 0 ? 1.0 : 0.0");
      if (o == "Portal Depth") return make(F, "float(" + ctx + ".portalDepth)");
      if (o == "Is Glossy Ray") return make(F, "(" + r + " & RAY_GLOSSY) != 0 ? 1.0 : 0.0");
      if (o == "Is Reflection Ray") return make(F, "(" + r + " & (RAY_GLOSSY | RAY_DIFFUSE)) != 0 ? 1.0 : 0.0");
      if (o == "Is Transmission Ray") return make(F, "(" + r + " & RAY_TRANSMISSION) != 0 ? 1.0 : 0.0");
      if (o == "Is Volume Scatter Ray") return make(F, "(" + r + " & RAY_VOLUME) != 0 ? 1.0 : 0.0");
      if (o == "Ray Length") return make(F, ctx + ".rayLength");
      if (o == "Ray Depth") return make(F, "float(" + ctx + ".depth)");
      if (o == "Diffuse Depth") return make(F, "float(" + ctx + ".diffuseDepth)");
      if (o == "Glossy Depth") return make(F, "float(" + ctx + ".glossyDepth)");
      if (o == "Transmission Depth") return make(F, "float(" + ctx + ".transmissionDepth)");
      if (o == "Transparent Depth") return make(F, "float(" + ctx + ".transparentDepth)");
      return constF(0);
    }
    if (id == "ShaderNodeCameraData") {
      if (o == "View Vector") return make(V, "normalize(cameraCoord(" + ctx + "))");
      if (o == "View Z Depth") return make(F, "abs(cameraCoord(" + ctx + ").z)");
      return make(F, "length(cameraCoord(" + ctx + "))");
    }
    if (id == "ShaderNodeFresnel") return make(F, "fresnelNode(" + ctx + ", " + inF(s, n, "IOR") + ", " + normal(s, n) + ")");
    if (id == "ShaderNodeLayerWeight")
      return make(F, std::string(o == "Facing" ? "layerFacing(" : "layerFresnel(") + ctx + ", " + inF(s, n, "Blend") + ", " + normal(s, n) + ")");
    if (id == "ShaderNodeNormalMap") {
      std::string col = inV(s, n, "Color");
      if (st.i("convention") != 0) col = "flipGreen(" + col + ")";  // DirectX.
      const std::string str = inF(s, n, "Strength");
      if (isVolume || isWorld) return make(V, ctx + ".N");
      const int space = st.i("space");
      if (space) return make(V, "normalMapOther(" + ctx + ", " + col + ", " + str + fmt(", %d)", space));
      std::string map = st.str("uv_map");
      if (c.isRenderUv(map)) return make(V, "normalMap(" + ctx + ", " + col + ", " + str + ")");
      const std::string t = temp("float4", attrExpr(".tangent:" + map));
      return make(V, "normalMapTangent(" + ctx + ", " + t + ".xyz, " + t + ".w, " + col + ", " + str + ")");
    }
    if (id == "ShaderNodeBump") {
      const std::string N = normal(s, n);
      if (isVolume || isWorld || !linked(s, n, "Height")) return make(V, N);
      const std::string strength = inF(s, n, "Strength"), dist = inF(s, n, "Distance"), h0 = inF(s, n, "Height");
      const std::string dx = temp("float3", ""), dy = temp("float3", "");
      const std::string width = inF(s, n, "Filter Width");
      out += "    basis(" + ctx + ".Ng, " + dx + ", " + dy + "); " + dx + " *= footprint(" + ctx + ") * max(" + width + ", 0.01); " + dy + " *= footprint(" + ctx + ") * max(" + width + ", 0.01);\n";
      const std::string old = ctx;
      const std::string cx = temp("Ctx", "shifted(" + old + ", " + dx + ")"), cy = temp("Ctx", "shifted(" + old + ", " + dy + ")");
      ctx = cx;
      const std::string hx = inF(s, n, "Height");
      ctx = cy;
      const std::string hy = inF(s, n, "Height");
      ctx = old;
      return make(V, "bump(" + N + ", " + dx + ", " + dy + ", " + h0 + ", " + hx + ", " + hy + ", " + strength + ", " + (c1 ? "-" : "") + "(" + dist + "))");
    }
    if (id == "ShaderNodeTangent") {
      if (isVolume || isWorld || isLight) return constV(vec3(0), V);
      if (st.i("direction_type") == 0) return make(V, "axisTangent(" + ctx + ", " + generated() + fmt(", %d)", st.i("axis")));
      const std::string map = st.str("uv_map");
      if (c.isRenderUv(map)) return make(V, "uvTangent(" + ctx + ", renderTangent(" + ctx + "))");
      return make(V, "uvTangent(" + ctx + ", " + attrExpr(".tangent:" + map) + ".xyz)");
    }
    if (id == "ShaderNodeTexNoise") {
      const std::string v = shared(s, n, "noise", [&] {
        const std::string co = texCoord(s, n);
        const std::string a = inF(s, n, "W") + ", " + fmt("%d, ", st.i("dimensions", 3)) + inF(s, n, "Scale") + ", " + inF(s, n, "Detail") + ", " + inF(s, n, "Roughness") + ", " + inF(s, n, "Lacunarity") + ", " + inF(s, n, "Distortion");
        const std::string r = temp("float3", ""), f = r + "f";
        if (st.i("type", 1) != 1) {
          out += "    float " + f + fmt(";\n    noiseTextureOther(%d, ", st.i("type")) + co + ", " + inF(s, n, "W") + ", " + fmt("%d, ", st.i("dimensions", 3)) + inF(s, n, "Scale") + ", " + inF(s, n, "Detail") + ", " + inF(s, n, "Roughness") + ", " + inF(s, n, "Lacunarity") + ", " + inF(s, n, "Offset") + ", " + inF(s, n, "Gain") + ", " + inF(s, n, "Distortion") + ", " + f + ", " + r + ");\n";
          return r;
        }
        out += "    float " + f + ";\n    noiseTexture(" + co + ", " + a + (st.i("normalize") ? ", true" : ", false") + ", true, " + f + ", " + r + ");\n";
        return r;
      });
      return o == "Color" ? make(C, v) : make(F, v + "f");
    }
    if (id == "ShaderNodeTexWhiteNoise") {
      const std::string a = c1 == 1 ? "float4(" + inF(s, n, "W") + ", 0, 0, 0)" : "float4(" + inV(s, n, "Vector") + ", " + (c1 == 4 ? inF(s, n, "W") : std::string("0")) + ")";
      if (o == "Value") return make(F, "hashF(" + a + fmt(", %d)", c1));
      return make(C, "float3(hashF(" + a + fmt(", %d), hashF((", c1) + a + ").yxzw + 1, " + std::to_string(c1) + "), hashF((" + a + ").zyxw + 2, " + std::to_string(c1) + "))");
    }
    if (id == "ShaderNodeTexChecker") {
      const std::string f = shared(s, n, "chk", [&] { return temp("float", "checker(" + texCoord(s, n) + " * " + inF(s, n, "Scale") + ")"); });
      return o == "Color" ? make(C, f + " == 1 ? " + inV(s, n, "Color1") + " : " + inV(s, n, "Color2")) : make(F, f);
    }
    if (id == "ShaderNodeTexGradient") return make(F, "gradientTex(" + texCoord(s, n) + fmt(", %d)", st.i("gradient_type")));
    if (id == "ShaderNodeTexWave")
      return make(F, fmt("waveTex(%d, %d, %d, %d, ", st.i("wave_type"), st.i("bands_direction"), st.i("rings_direction"), st.i("wave_profile")) + texCoord(s, n) + " * " + inF(s, n, "Scale") + ", " + inF(s, n, "Distortion") + ", " + inF(s, n, "Detail") + ", " + inF(s, n, "Detail Scale") + ", " + inF(s, n, "Detail Roughness") + ", " + inF(s, n, "Phase Offset") + ")");
    if (id == "ShaderNodeTexMagic") {
      const Value v = make(C, "magicTex(" + texCoord(s, n) + ", " + inF(s, n, "Scale") + fmt(", %d, ", st.i("depth")) + inF(s, n, "Distortion") + ")");
      return o == "Color" ? v : make(F, "avg(" + v.code + ")");
    }
    if (id == "ShaderNodeTexBrick") {
      const std::string f = shared(s, n, "brick", [&] {
        return temp("float2", "brickTex(" + texCoord(s, n) + " * " + inF(s, n, "Scale") + ", " + inF(s, n, "Mortar Size") + ", " + inF(s, n, "Mortar Smooth") + ", " + inF(s, n, "Bias") + ", " + inF(s, n, "Brick Width") + ", " + inF(s, n, "Row Height") + ", " + lit(n.f("custom3")) + fmt(", %d, ", c1) + lit(n.f("custom4")) + fmt(", %d)", c2));
      });
      if (o != "Color") return make(F, f + ".y");
      return make(C, "lerp(lerp(" + inV(s, n, "Color1") + ", " + inV(s, n, "Color2") + ", " + f + ".x), " + inV(s, n, "Mortar") + ", " + f + ".y)");
    }
    if (const Value v = evaluateMore(s, n, o, sock, id, st, c1, c2); !v.code.empty()) return v;
    warn("unsupported node: " + id);
    return sock.i("type") == 0 ? constF(0.5f) : constV(vec3(0.5f), sock.i("type") == 2 ? C : V);
  }

  Value evaluateMore(const Scope *s, const Ref &n, const std::string &o, const Ref &sock, const std::string &id, const Ref &st, int c1, int c2)
  {
    if (id == "ShaderNodeTexVoronoi") {
      const int dim = st.i("dimensions", 3), feature = st.i("feature");
      const std::string v = shared(s, n, "vor", [&] {
        return temp("VorOut", fmt("voronoi(%d, %d, %d, %s, ", feature, dim, st.i("distance"), st.i("normalize") ? "true" : "false") + texCoord(s, n) + ", " + inF(s, n, "W") + ", " + inF(s, n, "Scale") + ", " + inF(s, n, "Detail") + ", " + inF(s, n, "Roughness") + ", " + inF(s, n, "Lacunarity") + ", " + inF(s, n, "Smoothness") + ", " + inF(s, n, "Exponent") + ", " + inF(s, n, "Randomness") + ")");
      });
      if (o == "Color") return make(C, v + ".color");
      if (o == "Position") return make(V, "vorPosition(" + v + fmt(", %d)", dim));
      if (o == "W") return make(F, "vorW(" + v + fmt(", %d)", dim));
      return make(F, v + ".distance");
    }
    if (id == "ShaderNodeTexGabor") {
      const std::string v = shared(s, n, "gabor", [&] {
        return temp("float3", fmt("gaborTex(%d, ", st.i("type")) + texCoord(s, n) + ", " + inF(s, n, "Scale") + ", " + inF(s, n, "Frequency") + ", " + inF(s, n, "Anisotropy") + ", " + inF(s, n, "Orientation 2D") + ", " + inV(s, n, "Orientation 3D") + ")");
      });
      return make(F, v + (o == "Phase" ? ".y" : o == "Intensity" ? ".z" : ".x"));
    }
    if (id == "ShaderNodeTexSky") {
      SkyInput k;
      k.model = st.i("sky_model");
      k.direction = vec3(st.f("sun_direction", 0, 0), st.f("sun_direction", 0, 1), st.f("sun_direction", 1, 2));
      const auto value = [&](const char *name, const char *old = nullptr) { return animated1(s, n, name, st.f(st.has(name) || !old ? name : old)); };
      k.turbidity = value("turbidity");
      k.groundAlbedo = value("ground_albedo");
      k.sunDisc = st.i("sun_disc") != 0;
      k.sunSize = value("sun_size");
      k.sunIntensity = value("sun_intensity");
      k.sunElevation = value("sun_elevation");
      k.sunRotation = value("sun_rotation");
      k.altitude = value("altitude");
      k.air = value("air_density");
      k.aerosol = value("aerosol_density", "dust_density");
      k.ozone = value("ozone_density");
      const Sky sky = makeSky(k);
      uint32_t tex = 0;
      if (!sky.pixels.empty()) {
        ImageRequest rq;
        rq.pixels = sky.pixels;
        rq.width = sky.width;
        rq.height = sky.height;
        tex = uint32_t(std::max(c.loadImage_(rq).texture, 0));
      }
      const std::string dir = linked(s, n, "Vector") ? inV(s, n, "Vector") : generated();
      return make(C, fmt("skyTex(%d, ", k.model) + table(sky.constants) + ", " + unum(tex) + ", " + dir + ")");
    }
    if (id == "ShaderNodeTexIES") {
      std::string text = n.ptr("id") ? textLines(n.ptr("id")) : readFile(st.str("filepath"));
      const std::vector<vec4> t = parseIes(text);
      if (t.empty()) {
        warn("cannot read the IES file");
        return constF(100);
      }
      const std::string dir = linked(s, n, "Vector") ? inV(s, n, "Vector") : isLight ? ctx + ".lampN" : generated();
      return make(F, "iesTex(" + table(t) + ", " + dir + ", " + inF(s, n, "Strength") + ")");
    }
    if (id == "ShaderNodeLightFalloff") {
      return make(F, "lightFalloff(" + ctx + ", " + inF(s, n, "Strength") + ", " + inF(s, n, "Smooth") + (o == "Quadratic" ? ", 0)" : o == "Linear" ? ", 1)" : ", 2)"));
    }
    if (id == "ShaderNodeWavelength") {
      return make(C, "wavelengthColor(" + table(wavelengthTable()) + ", " + inF(s, n, "Wavelength") + ")");
    }
    if (id == "ShaderNodeVectorRotate") {
      return make(V, fmt("vectorRotate(%d, %s, ", c1, c2 ? "true" : "false") + inV(s, n, "Vector") + ", " + inV(s, n, "Center") + ", " + inV(s, n, "Axis") + ", " + inF(s, n, "Angle") + ", " + inV(s, n, "Rotation") + ")");
    }
    if (id == "ShaderNodeVectorTransform") {
      return make(V, "vectorTransform(" + ctx + ", " + inV(s, n, "Vector") + fmt(", %d, %d, %d, %s)", st.i("type"), st.i("convert_from"), st.i("convert_to"), isWorld || isLight ? "false" : "true"));
    }
    if (id == "ShaderNodeNormal") {
      const Ref d = socket(n, "outputs", "Normal").ptr("default_value");
      const vec3 k = glm::normalize(vec3(d.f("value", 0, 0), d.f("value", 0, 1), d.f("value", 1, 2)));
      const Value dir = constV(k, V);
      return o == "Dot" ? make(F, "dot(" + dir.code + ", safeNormalize(" + inV(s, n, "Normal") + "))") : dir;
    }
    if (id == "ShaderNodeWireframe") {
      if (isVolume || isWorld || isLight) return constF(0);
      return make(F, "wireframe(" + ctx + ", " + inF(s, n, "Size") + (c1 ? ", true)" : ", false)"));
    }
    if (id == "ShaderNodeBevel") {
      if (isVolume || isWorld || isLight || isDisplacement) return make(V, ctx + ".N");
      const std::string v = make(V, "bevelNormal(" + ctx + ", " + inF(s, n, "Radius") + fmt(", %d, h)", std::clamp(c1, 1, 128))).code;
      return linked(s, n, "Normal") ? make(V, "safeNormalize(" + inV(s, n, "Normal") + " + " + v + " - " + ctx + ".N)") : make(V, v);
    }
    if (id == "ShaderNodeAmbientOcclusion") {
      const std::string v = shared(s, n, "ao", [&] {
        if (isVolume || isWorld || isLight || isDisplacement) return temp("float", "1.0");
        return temp("float", "occlusion(" + ctx + ", " + normal(s, n) + ", " + inF(s, n, "Distance") + fmt(", %d, %s, %s, h)", std::clamp(c1, 1, 128), c2 & 1 ? "true" : "false", c2 & 2 ? "true" : "false"));
      });
      return o == "AO" ? make(F, v) : make(C, inV(s, n, "Color") + " * " + v);
    }
    if (id == "ShaderNodeRaycast") {
      if (isVolume || isWorld || isLight || isDisplacement) return o == "Hit Distance" ? input(s, n, "Length") : sock.i("type") == 0 ? constF(0) : constV(vec3(0), V);
      const std::string v = shared(s, n, "ray", [&] {
        const std::string pos = linked(s, n, "Position") ? inV(s, n, "Position") : ctx + ".P", dir = linked(s, n, "Direction") ? inV(s, n, "Direction") : ctx + ".N";
        return temp("RayHit", "raycast(" + ctx + ", " + pos + ", " + dir + ", " + inF(s, n, "Length") + (c1 ? ", true)" : ", false)"));
      });
      if (o == "Is Hit") return make(F, v + ".hit");
      if (o == "Self Hit") return make(F, v + ".self");
      if (o == "Hit Distance") return make(F, v + ".t");
      if (o == "Hit Position") return make(V, v + ".P");
      if (o == "Hit Normal") return make(V, v + ".N");
      warn("attributes at the hit point of a Raycast node are not supported");
      return constF(0);
    }
    if (id == "ShaderNodeRadialTiling") {
      c.radialTiling = true;
      const std::string v = shared(s, n, "tiling", [&] { return temp("float2", "(" + inV(s, n, "Vector") + ").xy"); }), sides = "max(" + inF(s, n, "Sides") + ", 2.0)";
      if (o == "Segment ID") return make(F, "calculate_out_segment_id(" + sides + ", " + v + ")");
      const std::string r = shared(s, n, "tiles", [&] { return temp("float4", std::string("calculate_out_variables(true, true, ") + (st.i("normalize") ? "true, " : "false, ") + sides + ", saturate(" + inF(s, n, "Roundness") + "), " + v + ")"); });
      return o == "Segment Coordinates" ? make(V, "float3(" + r + ".y, " + r + ".x, 0)") : make(F, r + (o == "Segment Width" ? ".z" : ".w"));
    }
    if (id == "ShaderNodeHairInfo") {
      if (isVolume || isWorld || isLight) return sock.i("type") == 1 ? constV(vec3(0), V) : constF(0);
      const std::string t = "gTris[" + ctx + ".tri]", is = "(" + t + ".mat & PRIM_CURVE) != 0 ? ";
      if (o == "Is Strand") return make(F, is + "1.0 : 0.0");
      if (o == "Intercept") return make(F, is + "lerp(" + t + ".uv1.x, " + t + ".uv1.y, " + ctx + ".bary.x) : 0.0");
      if (o == "Length") return make(F, is + t + ".uv2.x : 0.0");
      if (o == "Random") return make(F, is + t + ".uv2.y : 0.0");
      if (o == "Thickness") return make(F, is + "2 * " + ctx + ".radius : 0.0");
      return make(V, is + "strandNormal(" + ctx + ") : float3(0)");
    }
    if (id == "ShaderNodePointInfo") {
      if (isVolume || isWorld || isLight) return sock.i("type") == 1 ? constV(vec3(0), V) : constF(0);
      const std::string is = "(gTris[" + ctx + ".tri].mat & PRIM_SPHERE) != 0 ? ";
      if (o == "Position") return make(V, is + "sphereCenter(" + ctx + ") : float3(0)");
      return make(F, is + (o == "Radius" ? ctx + ".radius : 0.0" : "pointRandom(" + ctx + ") : 0.0"));
    }
    if (id == "ShaderNodeParticleInfo") {
      if (isWorld || isLight) return sock.i("type") == 1 ? constV(vec3(0), V) : constF(0);
      const auto value = [&](int i) { return fmt("particleValue(%s, %d)", ctx.c_str(), i); };
      if (o == "Index") return make(F, value(0) + ".x");
      if (o == "Random") return make(F, "particleRandom(" + ctx + ")");
      if (o == "Age") return make(F, value(0) + ".y");
      if (o == "Lifetime") return make(F, value(0) + ".z");
      if (o == "Size") return make(F, value(0) + ".w");
      if (o == "Location") return make(V, value(1) + ".xyz");
      if (o == "Velocity") return make(V, value(2) + ".xyz");
      if (o == "Angular Velocity") return make(V, value(3) + ".xyz");
      return constF(0);
    }
    if (id == "ShaderNodeVolumeInfo") {
      if (!isVolume) return sock.i("type") == 2 ? constV(vec3(0), C) : constF(0);
      const std::string name = o == "Color" ? "color" : o == "Density" ? "density" : o == "Flame" ? "flame" : "temperature";
      return make(o == "Color" ? C : F, attrExpr(name) + (o == "Color" ? ".xyz" : ".x"));
    }
    if (id == "ShaderNodeSqueeze") return make(F, "1 / (1 + pow(2.71828183, -((" + inF(s, n, "Value") + " - " + inF(s, n, "Center") + ") * " + inF(s, n, "Width") + ")))");
    if (id == "ShaderNodeDisplacement") {
      const std::string N = normal(s, n), k = "(" + inF(s, n, "Height") + " - " + inF(s, n, "Midlevel") + ") * " + inF(s, n, "Scale");
      return make(V, c1 == 1 && !isWorld ? "toWorldDir(" + ctx + ".obj, toObjectNormal(" + ctx + ".obj, " + N + ") * (" + k + "))" : N + " * (" + k + ")");
    }
    if (id == "ShaderNodeVectorDisplacement") {
      const std::string v = "(" + inV(s, n, "Vector") + " - " + inF(s, n, "Midlevel") + ") * " + inF(s, n, "Scale");
      if (c1 == 2 || isWorld || isVolume) return make(V, v);
      if (c1 == 1) return make(V, "toWorldDir(" + ctx + ".obj, " + v + ")");
      const std::string map = "", t = temp("float4", c.isRenderUv(map) ? "float4(renderTangent(" + ctx + "), renderTangentSign(" + ctx + "))" : attrExpr(".tangent:" + map));
      return make(V, "tangentDisplacement(" + ctx + ", " + v + ", " + t + ")");
    }
    return {};
  }

  static std::string readFile(const std::string &path)
  {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
  }
  static std::string textLines(const Ref &text)
  {
    std::string r;
    for (const Ref &l : text.list("lines")) r += l.str("line") + "\n";
    return r;
  }

  // Socket identifiers were renamed over time ("Fac" to "Factor").
  static const char *linkedName(const Ref &n, std::initializer_list<const char *> names)
  {
    for (const char *k : names) {
      if (socket(n, "inputs", k)) {
        return k;
      }
    }
    return *names.begin();
  }

  // Surface closures -------------------------------------------------------------------------------

  static bool isOne(const Value &v) { return v.constant && v.k == vec3(1); }
  static bool isZero(const Value &v) { return v.constant && v.k == vec3(0); }

  struct Opacity {
    std::string T, o;  // Empty T: fully opaque.
    bool shade = false;
  };

  // Amount of light passing straight through, and the weight of the remaining closures.
  Opacity opacity(const Source &src)
  {
    if (!src) return {"", "1.0"};
    const std::string id = src.node.str("idname");
    if (id == "ShaderNodeBsdfPrincipled") {
      const Scope *s = src.scope;
      const Ref n = src.node;
      const Value a = input(s, n, "Alpha"), tw = input(s, n, "Thin Wall"), tr = input(s, n, "Transmission Weight");
      if (!isZero(tw) && !isZero(tr)) {
        // Rays other than those of the camera go straight through smooth thin glass.
        const std::string v = temp("float", "saturate(" + toF(a) + ")");
        const std::string T = temp("float3", "(" + toF(tw) + ") > 0 ? thinPass(" + ctx + ", " + inV(s, n, "Base Color") + ", " + inF(s, n, "Metallic") + ", " + toF(tr) + ", " + inF(s, n, "Roughness") + ", " + inF(s, n, "IOR") + ", " + normal(s, n) + ", " + inV(s, n, "Specular Tint") + ", " + inF(s, n, "Thin Film Thickness") + ", " + inF(s, n, "Thin Film IOR") + ") : float3(0)");
        return {"(1 - " + v + " + " + v + " * " + T + ")", v, true};
      }
      if (a.constant && a.k.x >= 1) return {"", "1.0"};
      const std::string v = temp("float", "saturate(" + toF(a) + ")");
      return {"float3(1 - " + v + ")", v};
    }
    if (id == "ShaderNodeBsdfTransparent") {
      const Value col = input(src.scope, src.node, "Color");
      const std::string v = temp("float3", "max(" + toV(col) + ", 0)");
      return {v, "max(1 - maxc(" + v + "), 0)", !(col.constant && col.k.x == col.k.y && col.k.y == col.k.z && col.k.x <= 1)};
    }
    if (id == "ShaderNodeMixShader" || id == "ShaderNodeAddShader") {
      const bool mix = id == "ShaderNodeMixShader";
      const Source a = source(src.scope, src.node, "Shader"), b = source(src.scope, src.node, "Shader_001");
      if (!mix && !a) return opacity(b);
      if (!mix && !b) return opacity(a);
      const Opacity x = opacity(a), y = opacity(b);
      if (mix && x.T.empty() && y.T.empty()) return {"", "1.0"};
      const std::string f = mix ? temp("float", "saturate(" + inF(src.scope, src.node, linkedName(src.node, {"Fac", "Factor"})) + ")") : "";
      const std::string wa = mix ? "(1 - " + f + ")" : "1.0", wb = mix ? f : "1.0";
      const std::string T = temp("float3", wa + " * " + (x.T.empty() ? "float3(0)" : x.T) + " + " + wb + " * " + (y.T.empty() ? "float3(0)" : y.T));
      const std::string o = temp("float", wa + " * " + x.o + " + " + wb + " * " + y.o);
      return {T, o, x.shade || y.shade || !mix};
    }
    return {"", "1.0"};
  }

  void nullSurface() { out += "    b = nullBsdf(c);\n"; }

  bool emissive = false;

  // Writes code assigning the closure bundle, normalized by the weight opacity() returns.
  void surface(const Source &src)
  {
    if (!src) return nullSurface();
    const Scope *s = src.scope;
    const Ref n = src.node;
    const std::string id = n.str("idname");
    const bool multi = n.i("custom1") == 4;
    if (id == "ShaderNodeBsdfPrincipled") return principled(s, n);
    if (id == "ShaderNodeEmission" || id == "ShaderNodeBackground") {
      const Value col = input(s, n, "Color"), st = input(s, n, "Strength");
      if (!isZero(col) && !isZero(st)) emissive = true;
      out += "    b = emissionBsdf(c, " + toV(col) + ", " + toF(st) + ");\n";
      return;
    }
    if (id == "ShaderNodeBsdfDiffuse") {
      const Value r = input(s, n, "Roughness");
      if (!isZero(r)) c.features.orenNayar = true;
      out += "    b = diffuseBsdf(c, mf, " + inV(s, n, "Color") + ", " + toF(r) + ", " + normal(s, n) + ");\n";
      return;
    }
    if (id == "ShaderNodeBsdfTranslucent") {
      c.features.translucent = true;
      out += "    b = translucentBsdf(c, mf, " + inV(s, n, "Color") + ", " + normal(s, n) + ");\n";
      return;
    }
    if (id == "ShaderNodeBsdfGlossy" || id == "ShaderNodeBsdfAnisotropic") {
      const Value an = input(s, n, "Anisotropy");
      if (!isZero(an)) c.features.aniso = true;
      out += "    b = glossyBsdf(c, mf, " + inV(s, n, "Color") + ", " + inF(s, n, "Roughness") + ", " + toF(an) + ", " + inF(s, n, "Rotation") + ", " + normal(s, n) + ", " + tangent(s, n) + (multi ? ", true);\n" : ", false);\n");
      return;
    }
    if (id == "ShaderNodeBsdfGlass" || id == "ShaderNodeBsdfRefraction") {
      c.features.glass = true;
      const Value an = input(s, n, "Anisotropy"), film = input(s, n, "Thin Film Thickness");
      std::string extra;
      if (!isZero(an) || !isZero(film)) {
        if (!isZero(an)) c.features.aniso = true;
        if (!isZero(film)) c.features.thinFilm = true;
        extra = ", " + toF(an) + ", " + inF(s, n, "Rotation") + ", " + tangent(s, n) + ", " + toF(film) + ", " + inF(s, n, "Thin Film IOR");
      }
      out += "    b = glassBsdf(c, mf, " + inV(s, n, "Color") + ", " + inF(s, n, "Roughness") + ", " + inF(s, n, "IOR") + ", " + normal(s, n) + (id == "ShaderNodeBsdfRefraction" ? ", true" : ", false") + (multi ? ", true" : ", false") + extra + ");\n";
      return;
    }
    if (id == "ShaderNodeBsdfMetallic") {
      const Value an = input(s, n, "Anisotropy");
      if (!isZero(an)) c.features.aniso = true;
      const Value film = input(s, n, "Thin Film Thickness");
      if (!isZero(film)) c.features.thinFilm = true;
      if (n.i("custom2") == 0) {
        c.features.conductor = true;
        out += "    b = conductorBsdf(c, mf, " + inV(s, n, "IOR") + ", " + inV(s, n, "Extinction") + ", " + inF(s, n, "Roughness") + ", " + toF(an) + ", " + inF(s, n, "Rotation") + ", " + normal(s, n) + ", " + tangent(s, n) + (multi ? ", true, " : ", false, ") + toF(film) + ", " + inF(s, n, "Thin Film IOR") + ");\n";
        return;
      }
      out += "    { Principled p = {}; p.baseColor = " + inV(s, n, "Base Color") + "; p.specularTint = " + inV(s, n, "Edge Tint") + "; p.metallic = 1; p.roughness = " + inF(s, n, "Roughness") + "; p.ior = 1; p.normal = " + normal(s, n) + "; p.anisotropic = " + toF(an) + "; p.anisoRotation = " + inF(s, n, "Rotation") + "; p.tangent = " + tangent(s, n) + "; p.multiGgx = " + (multi ? "true" : "false") + "; p.filmThickness = " + toF(film) + "; p.filmIor = " + inF(s, n, "Thin Film IOR") + "; p.coatNormal = c.N; b = principled(c, p, mf); }\n";
      return;
    }
    if (id == "ShaderNodeSubsurfaceScattering") {
      if (n.i("custom1") == 3) c.features.burley = true;
      c.features.sss = true;
      out += "    { Principled p = {}; p.baseColor = " + inV(s, n, "Color") + "; p.sssWeight = 1; p.sssRadius = " + inV(s, n, "Radius") + "; p.sssScale = " + inF(s, n, "Scale") + "; p.sssIor = " + inF(s, n, "IOR") + "; p.roughness = " + inF(s, n, "Roughness") + "; p.sssAniso = " + inF(s, n, "Anisotropy") + fmt("; p.sssMode = %d", n.i("custom1")) + "; p.ior = 1; p.specularLevel = 0.5; p.normal = " + normal(s, n) + "; p.coatNormal = c.N; b = principled(c, p, mf); b.sssIor = 1.4; }\n";
      return;
    }
    if (id == "ShaderNodeBsdfTransparent") return nullSurface();
    if (id == "ShaderNodeHoldout") {
      c.features.holdout = true;
      out += "    b = nullBsdf(c); b.holdout = true;\n";
      return;
    }
    if (id == "ShaderNodeBsdfToon") {
      c.features.extra = true;
      out += "    b = toonBsdf(c, mf, " + inV(s, n, "Color") + ", " + inF(s, n, "Size") + ", " + inF(s, n, "Smooth") + ", " + normal(s, n) + (n.i("custom1") == 1 ? ", true);\n" : ", false);\n");
      return;
    }
    if (id == "ShaderNodeBsdfSheen" || id == "ShaderNodeBsdfVelvet") {
      const bool micro = id == "ShaderNodeBsdfSheen" && n.i("custom1") == 1;
      (micro ? c.features.sheen : c.features.extra) = true;
      const std::string args = inV(s, n, "Color") + ", " + inF(s, n, id == "ShaderNodeBsdfSheen" ? "Roughness" : "Sigma") + ", " + normal(s, n) + ");\n";
      out += (micro ? "    b = sheenBsdf(c, mf, " : "    b = velvetBsdf(c, ") + args;
      return;
    }
    if (id == "ShaderNodeBsdfHair") {
      c.features.extra = true;
      const bool t = linked(s, n, "Tangent");
      out += "    b = hairBsdf(c, mf, " + inV(s, n, "Color") + ", " + inF(s, n, "Offset") + ", " + inF(s, n, "RoughnessU") + ", " + inF(s, n, "RoughnessV") + ", " + (t ? inV(s, n, "Tangent") + ", true" : "c.N, false") + (n.i("custom1") == 1 ? ", true);\n" : ", false);\n");
      return;
    }
    if (id == "ShaderNodeBsdfHairPrincipled") {
      c.features.extra = true;
      const Ref st = n.ptr("storage");
      const bool huang = st.i("model") == 1;
      std::string p = "    { HairParams p = {};\n";
      auto set = [&](const char *f, const std::string &v) { p += std::string("      p.") + f + " = " + v + ";\n"; };
      const int coloring = st.i("parametrization");
      p += fmt("      p.coloring = %d;\n", coloring);
      if (coloring == 0) set("color", inV(s, n, "Color"));
      if (coloring == 1) {
        set("melanin", inF(s, n, "Melanin"));
        set("redness", inF(s, n, "Melanin Redness"));
        set("tint", inV(s, n, "Tint"));
        set("randomColor", inF(s, n, "Random Color"));
      }
      if (coloring == 2) set("absorption", inV(s, n, "Absorption Coefficient"));
      set("roughness", inF(s, n, "Roughness"));
      set("ior", inF(s, n, "IOR"));
      set("offset", inF(s, n, "Offset"));
      set("randomRoughness", inF(s, n, "Random Roughness"));
      const std::string t = "gTris[" + ctx + ".tri]";
      set("random", linked(s, n, "Random") ? inF(s, n, "Random") : "(" + t + ".mat & PRIM_CURVE) != 0 ? " + t + ".uv2.y : " + inF(s, n, "Random"));
      if (huang) {
        set("aspect", inF(s, n, "Aspect Ratio"));
        set("R", inF(s, n, "R lobe"));
        set("TT", inF(s, n, "TT lobe"));
        set("TRT", inF(s, n, "TRT lobe"));
      }
      else {
        set("radial", inF(s, n, "Radial Roughness"));
        set("coat", inF(s, n, "Coat"));
      }
      out += p + "      b = principledHair(c, mf, p, " + (huang ? "true); }\n" : "false); }\n");
      return;
    }
    if (id == "ShaderNodeBsdfRayPortal") {
      c.features.portal = true;
      out += "    b = nullBsdf(c); b.pq = avg(abs(" + inV(s, n, "Color") + ")); b.wq = " + inV(s, n, "Color") + "; b.portalP = " + (linked(s, n, "Position") ? inV(s, n, "Position") : ctx + ".P") + "; b.portalD = safeNormalize(" + inV(s, n, "Direction") + ", -c.I);\n";
      return;
    }
    if (id == "ShaderNodeEeveeSpecular") {
      const Value ec = input(s, n, "Emissive Color");
      if (!isZero(ec)) emissive = true;
      out += "    { Principled p = {}; p.baseColor = " + inV(s, n, "Base Color") + "; p.specularLevel = 0.5; p.specularTint = " + inV(s, n, "Specular") + " / 0.04; p.ior = 1.5; p.roughness = " + inF(s, n, "Roughness") + "; p.normal = " + normal(s, n) + "; p.coatNormal = c.N; p.emissionColor = " + toV(ec) + "; p.emissionStrength = 1; b = principled(c, p, mf); }\n";
      return;
    }
    if (id == "ShaderNodeMixShader" || id == "ShaderNodeAddShader") {
      const bool mix = id == "ShaderNodeMixShader";
      const Source a = source(s, n, "Shader"), b = source(s, n, "Shader_001");
      if (!mix && !a) return surface(b);
      if (!mix && !b) return surface(a);
      const Value fac = mix ? input(s, n, linkedName(n, {"Fac", "Factor"})) : constF(0.5f);
      if (mix && fac.constant && fac.k.x <= 0) return surface(a);
      if (mix && fac.constant && fac.k.x >= 1) return surface(b);
      const Opacity x = opacity(a), y = opacity(b);
      const std::string f = temp("float", "saturate(" + toF(fac) + ")");
      const std::string wa = "(1 - " + f + ") * " + x.o, wb = f + " * " + y.o;
      out += "    if (randHash(h) * (" + wa + " + " + wb + ") < " + wa + ") {\n";
      push();
      surface(a);
      pop();
      out += "    } else {\n";
      push();
      surface(b);
      pop();
      out += "    }\n";
      return;
    }
    warn("unsupported shader node: " + id);
    out += "    b = diffuseBsdf(c, mf, float3(0.5), 0, c.N);\n";
  }

  std::string tangent(const Scope *s, const Ref &n) { return linked(s, n, "Tangent") ? inV(s, n, "Tangent") : "radialTangent(c)"; }

  void principled(const Scope *s, const Ref &n)
  {
    const Value sheen = input(s, n, "Sheen Weight"), coat = input(s, n, "Coat Weight"), trans = input(s, n, "Transmission Weight"), sss = input(s, n, "Subsurface Weight"), an = input(s, n, "Anisotropic"), dr = input(s, n, "Diffuse Roughness"), es = input(s, n, "Emission Strength"), ec = input(s, n, "Emission Color");
    std::string p = "    { Principled p = {};\n";
    auto set = [&](const char *f, const std::string &v) { p += std::string("      p.") + f + " = " + v + ";\n"; };
    set("baseColor", inV(s, n, "Base Color"));
    set("metallic", inF(s, n, "Metallic"));
    set("roughness", inF(s, n, "Roughness"));
    set("ior", inF(s, n, "IOR"));
    set("normal", normal(s, n));
    set("specularLevel", inF(s, n, "Specular IOR Level"));
    set("specularTint", inV(s, n, "Specular Tint"));
    set("multiGgx", n.i("custom1") == 4 ? "true" : "false");
    set("coatNormal", isZero(sheen) && isZero(coat) ? "c.N" : normal(s, n, linked(s, n, "Coat Normal") ? "Coat Normal" : "Normal"));
    if (!isZero(dr)) {
      c.features.orenNayar = true;
      set("diffuseRoughness", toF(dr));
    }
    if (!isZero(es) && !isZero(ec)) {
      emissive = true;
      set("emissionColor", toV(ec));
      set("emissionStrength", toF(es));
    }
    if (!isZero(sss)) {
      c.features.sss = true;
      set("sssWeight", toF(sss));
      set("sssRadius", inV(s, n, "Subsurface Radius"));
      set("sssScale", inF(s, n, "Subsurface Scale"));
      set("sssAniso", inF(s, n, "Subsurface Anisotropy"));
      set("sssIor", inF(s, n, "Subsurface IOR"));
      set("sssMode", std::to_string(n.i("custom2")));
      if (n.i("custom2") == 3) c.features.burley = true;
    }
    if (!isZero(an)) {
      c.features.aniso = true;
      set("anisotropic", toF(an));
      set("anisoRotation", inF(s, n, "Anisotropic Rotation"));
      set("tangent", tangent(s, n));
    }
    if (!isZero(trans)) {
      c.features.glass = true;
      set("transmission", toF(trans));
    }
    if (!isZero(coat)) {
      c.features.coat = true;
      set("coatWeight", toF(coat));
      set("coatRoughness", inF(s, n, "Coat Roughness"));
      set("coatIor", inF(s, n, "Coat IOR"));
      set("coatTint", inV(s, n, "Coat Tint"));
    }
    if (!isZero(sheen)) {
      c.features.sheen = true;
      set("sheenWeight", toF(sheen));
      set("sheenRoughness", inF(s, n, "Sheen Roughness"));
      set("sheenTint", inV(s, n, "Sheen Tint"));
    }
    if (const Value t = input(s, n, "Thin Film Thickness"); !isZero(t)) {
      c.features.thinFilm = true;
      set("filmThickness", toF(t));
      set("filmIor", inF(s, n, "Thin Film IOR"));
    }
    if (const Value t = input(s, n, "Thin Wall"); !isZero(t)) {
      c.features.extra = c.features.translucent = true;
      set("thinWall", toF(t) + " > 0");
    }
    if (const Value t = input(s, n, "Transmission Dispersion Scale"); !isZero(trans) && !isZero(t)) {
      c.features.dispersion = true;
      set("dispersion", "saturate(" + toF(t) + ") / max(" + inF(s, n, "Transmission Dispersion Abbe Number") + ", 1e-5)");
    }
    out += p + "      b = principled(c, p, mf); }\n";
  }

  // Emission the way Cycles guesses it: everything that is not constant counts as one.
  vec3 emissionEstimate(const Source &src)
  {
    if (!src) return vec3(0);
    const Scope *s = src.scope;
    const Ref n = src.node;
    const std::string id = n.str("idname");
    const bool pr = id == "ShaderNodeBsdfPrincipled";
    if (pr || id == "ShaderNodeEmission" || id == "ShaderNodeBackground") {
      const char *cs = pr ? "Emission Color" : "Color", *ss = pr ? "Emission Strength" : "Strength";
      const Value col = input(s, n, cs);
      Value st = input(s, n, ss);
      for (Source f = source(s, n, ss); f && !st.constant; f = source(f.scope, f.node, "Strength")) {
        const std::string t = f.node.str("idname");
        if (t != "ShaderNodeLightFalloff" && t != "ShaderNodeTexIES") break;
        st = input(f.scope, f.node, "Strength");
      }
      return (col.constant ? col.k : vec3(1)) * (st.constant ? st.k.x : 1.0f);
    }
    if (id == "ShaderNodeAddShader" || id == "ShaderNodeMixShader") {
      const vec3 a = emissionEstimate(source(s, n, "Shader")), b = emissionEstimate(source(s, n, "Shader_001"));
      if (id == "ShaderNodeAddShader") return a + b;
      const Value f = input(s, n, linkedName(n, {"Fac", "Factor"}));
      return f.constant ? a * (1 - f.k.x) + b * f.k.x : a + b;
    }
    return vec3(0);
  }

  // Attributes of the Principled Volume node are ignored inside meshes, which have no grids.
  std::string volumeFactor(const std::string &name) { return "(" + ctx + ".vol == NONE ? float4(1) : " + attrExpr(name) + ")"; }

  int scatters = 0;  // Phase functions in the volume tree.

  void scatter(const Scope *s, const Ref &n, const std::string &amount)
  {
    // SHD_PHASE: 0 Henyey-Greenstein, 1 Fournier-Forand, 2 Draine, 3 Rayleigh, 4 Mie.
    const int type = n.i("custom1");
    if (scatters++ || type) c.features.phases = true;
    if (type == 0) out += "    addScatter(k, " + amount + ", 0, " + inF(s, n, "Anisotropy") + ", 0);\n";
    else if (type == 1) out += "    addScatter(k, " + amount + ", 1, " + inF(s, n, "IOR") + ", " + inF(s, n, "Backscatter") + ");\n";
    else if (type == 2) out += "    addScatter(k, " + amount + ", 2, " + inF(s, n, "Anisotropy") + ", " + inF(s, n, "Alpha") + ");\n";
    else if (type == 3) out += "    addScatter(k, " + amount + ", 2, 0, 1);\n";
    else out += "    addMie(k, " + amount + ", " + inF(s, n, "Diameter") + ");\n";
  }

  // Volume closures ----------------------------------------------------------------------------------

  void volume(const Source &src, const std::string &w)
  {
    if (!src) return;
    const Scope *s = src.scope;
    const Ref n = src.node;
    const std::string id = n.str("idname");
    if (id == "ShaderNodeVolumePrincipled") {
      scatters++;
      std::string d = "max(" + inF(s, n, "Density") + ", 0)";
      const std::string da = attrName(s, n, "Density Attribute"), ca = attrName(s, n, "Color Attribute"), ta = attrName(s, n, "Temperature Attribute");
      if (!da.empty()) d += " * max(" + volumeFactor(da) + ".x, 0)";
      d = temp("float", d + " * " + w);
      std::string col = "max(" + inV(s, n, "Color") + ", 0)";
      if (!ca.empty()) col += " * " + volumeFactor(ca) + ".xyz";
      col = temp("float3", col);
      out += "    addScatter(k, " + col + " * " + d + ", 0, " + inF(s, n, "Anisotropy") + ", 0); k.a += max(1 - " + col + ", 0) * max(1 - sqrt(max(" + inV(s, n, "Absorption Color") + ", 0)), 0) * " + d + ";\n";
      const Value es = input(s, n, "Emission Strength");
      if (!isZero(es)) out += "    k.e += max(" + toF(es) + ", 0) * " + inV(s, n, "Emission Color") + " * " + w + ";\n";
      const Value bb = input(s, n, "Blackbody Intensity");
      if (!isZero(bb)) {
        std::string T = "max(" + inF(s, n, "Temperature") + ", 0)";
        if (!ta.empty()) T += " * max(" + volumeFactor(ta) + ".x, 0)";
        T = temp("float", T);
        out += "    k.e += 5.670373e-14 * INV_PI * lerp(1.0, " + T + " * " + T + " * " + T + " * " + T + ", " + toF(bb) + ") * " + inV(s, n, "Blackbody Tint") + " * blackbodyColor(" + T + ") * " + w + ";\n";
      }
      return;
    }
    if (id == "ShaderNodeVolumeScatter") {
      scatter(s, n, "max(" + inV(s, n, "Color") + ", 0) * max(" + inF(s, n, "Density") + ", 0) * " + w);
      return;
    }
    if (id == "ShaderNodeVolumeCoefficients") {
      out += "    k.a += max(" + inV(s, n, "Absorption Coefficients") + ", 0) * " + w + ";\n";
      if (!isZero(input(s, n, "Emission Coefficients"))) out += "    k.e += " + inV(s, n, "Emission Coefficients") + " * " + w + ";\n";
      scatter(s, n, "max(" + inV(s, n, "Scatter Coefficients") + ", 0) * " + w);
      return;
    }
    if (id == "ShaderNodeVolumeAbsorption") {
      out += "    k.a += max(1 - " + inV(s, n, "Color") + ", 0) * max(" + inF(s, n, "Density") + ", 0) * " + w + ";\n";
      return;
    }
    if (id == "ShaderNodeEmission") {
      out += "    k.e += " + inV(s, n, "Color") + " * " + inF(s, n, "Strength") + " * " + w + ";\n";
      return;
    }
    if (id == "ShaderNodeMixShader") {
      const std::string f = temp("float", "saturate(" + inF(s, n, linkedName(n, {"Fac", "Factor"})) + ")");
      volume(source(s, n, "Shader"), temp("float", w + " * (1 - " + f + ")"));
      volume(source(s, n, "Shader_001"), temp("float", w + " * " + f));
      return;
    }
    if (id == "ShaderNodeAddShader") {
      volume(source(s, n, "Shader"), w);
      volume(source(s, n, "Shader_001"), w);
      return;
    }
    warn("unsupported volume node: " + id);
  }
  static std::string attrName(const Scope *, const Ref &n, const char *sock)
  {
    const Ref s = socket(n, "inputs", sock);
    return s ? s.ptr("default_value").str("value") : "";
  }

  Ref outputNode(const Ref &tree, const char *idname)
  {
    Ref best;
    for (const Ref &n : tree.list("nodes")) {
      if (n.str("idname") == idname && n.i("custom1") != 1 && (!best || (n.i("flag") & (1 << 6)))) {
        best = n;
      }
    }
    return best;
  }
};

static const char *noSurface = "float4 opac_@(Ctx c, uint pb, inout uint h) { return float4(1, 1, 1, 0); }\nvoid surf_@(Ctx c, uint pb, uint mf, out Bsdf b, inout uint h) { b = nullBsdf(c); }\n";

CompiledMaterial NodeCompiler::compileMaterial(const Material &m)
{
  CompiledMaterial r;
  r.flags = m.bumpMapCorrection ? MAT_BUMP_CORRECTION : 0;
  Program p;
  TreeCompiler t{*this, m.name};
  t.materialPass = m.passIndex;
  Ref outNode;
  if (m.tree) {
    const TreeCompiler::Scope *root = t.scopeFor(m.tree, Ref(), nullptr);
    outNode = t.outputNode(m.tree, "ShaderNodeOutputMaterial");
    const TreeCompiler::Source surf = outNode ? t.source(root, outNode, "Surface") : TreeCompiler::Source();
    TreeCompiler::Opacity op = t.opacity(surf);
    if (!surf && outNode && t.source(root, outNode, "Volume")) {
      op = {"float3(1)", "0.0"};
    }
    std::string code;
    if (!op.T.empty()) {
      r.flags |= MAT_TRANSPARENT | (op.shade ? MAT_SHADE_ALPHA : 0);
      features.alpha = true;
      features.alphaShading |= op.shade;
    }
    code += "float4 opac_@(Ctx c, uint pb, inout uint h)\n{\n" + t.out + "    return float4(" + (op.T.empty() ? "float3(0)" : op.T) + ", " + op.o + ");\n}\n";
    t.out.clear();
    t.cache.assign(1, {});
    if (const TreeCompiler::Source d = outNode ? t.source(root, outNode, "Displacement") : TreeCompiler::Source()) {
      t.isDisplacement = true;
      const auto value = [&](const std::string &ctx) {
        t.ctx = ctx;
        return t.temp("float3", t.toV(t.output(d)));
      };
      if (m.displacementMethod != 0) {
        r.displaces = true;
        r.flags |= MAT_DISPLACES;
        const std::string v = value("c");
        code += "#define DISPLACE_@ 1\nfloat3 disp_@(Ctx c, uint pb, inout uint h)\n{\n" + t.out + "    return " + v + ";\n}\n";
        t.out.clear();
        t.cache.assign(1, {});
      }
      if (m.displacementMethod != 1) {
        t.out += "    float3 dx, dy; basis(c.Ng, dx, dy); { float w = footprint(c) * 0.1; dx *= w; dy *= w; }\n    Ctx cx = shifted(c, dx), cy = shifted(c, dy);\n";
        const std::string v = value("c"), x = value("cx"), y = value("cy");
        t.ctx = "c";
        t.out += "    c.N = bump(c.N, dx, dy, dot(" + v + ", c.N), dot(" + x + ", c.N), dot(" + y + ", c.N), 1, 1);\n";
        t.cache.assign(1, {});
      }
      t.ctx = "c";
      t.isDisplacement = false;
    }
    t.surface(surf);
    code += "void surf_@(Ctx c, uint pb, uint mf, out Bsdf b, inout uint h)\n{\n" + t.out + "}\n";
    if (!scene_.aovs.empty()) {
      t.out.clear();
      t.cache.assign(1, {});
      std::string set;
      const std::function<void(const TreeCompiler::Scope *)> find = [&](const TreeCompiler::Scope *s) {
        for (const Ref &n : s->tree.list("nodes")) {
          if (n.i("flag") & (1 << 9)) continue;  // Muted.
          if (const Ref group = n.str("idname") == "ShaderNodeGroup" ? n.ptr("id") : Ref()) {
            find(t.scopeFor(group, n, s));
          }
          else if (n.str("idname") == "ShaderNodeOutputAOV") {
            const std::string aov = n.ptr("storage").str("name");
            for (size_t i = 0; i < scene_.aovs.size(); i++) {
              if (scene_.aovs[i].first != aov) continue;
              set += fmt("    a[%d] = ", int(i)) + (scene_.aovs[i].second ? "float4(" + t.inV(s, n, "Color") + ", 1)" : "float4(" + t.inF(s, n, "Value") + ")") + ";\n";
            }
          }
        }
      };
      find(root);
      if (!set.empty()) code += "#define AOV_@ 1\nvoid aov_@(Ctx c, uint pb, inout float4 a[NUM_AOVS], inout uint h)\n{\n" + t.out + set + "}\n";
    }
    if (t.emissive) {
      r.flags |= MAT_EMISSIVE;
      TreeCompiler e{*this, m.name};
      r.emissionEstimate = e.emissionEstimate(e.source(e.scopeFor(m.tree, Ref(), nullptr), outNode, "Surface"));
    }
    p.code = code;
    r.attributes = t.attributes;

    if (const CompiledMaterial v = volumeOf(m.tree, outNode, m.name, m.passIndex, false); v.volumeShader >= 0) {
      r.volumeShader = v.volumeShader;
      r.volumeVaries = v.volumeVaries;
      r.flags |= v.volumeVaries ? MAT_VOLUME_VARIES : 0;
      if (r.flags & MAT_TRANSPARENT) {  // Paths have to notice the border of the volume.
        r.flags |= MAT_SHADE_ALPHA;
        features.alphaShading = true;
      }
    }
  }
  else {
    const std::string col = "float3(" + t.num(m.baseColor.x) + ", " + t.num(m.baseColor.y) + ", " + t.num(m.baseColor.z) + ")";
    p.code = "float4 opac_@(Ctx c, uint pb, inout uint h) { return float4(0, 0, 0, 1); }\nvoid surf_@(Ctx c, uint pb, uint mf, out Bsdf b, inout uint h) { b = diffuseBsdf(c, mf, " + col + ", 0, c.N); }\n";
  }
  p.params = t.params;
  p.animated = t.animated;
  r.shader = int(surface_.size());
  surface_.push_back(p);
  return r;
}

bool NodeCompiler::compileWorld(const Ref &tree, vec3 color)
{
  TreeCompiler t{*this, "World"};
  t.isWorld = true;
  if (tree) {
    const TreeCompiler::Scope *root = t.scopeFor(tree, Ref(), nullptr);
    if (const Ref o = t.outputNode(tree, "ShaderNodeOutputWorld")) {
      t.surface(t.source(root, o, "Surface"));
    }
    else {
      t.nullSurface();
    }
  }
  else {
    t.out = "    b = emissionBsdf(c, float3(" + t.num(color.x) + ", " + t.num(color.y) + ", " + t.num(color.z) + "), 1);\n";
  }
  world_.code = t.out;
  world_.params = t.params;
  world_.animated = t.animated;
  return t.out.find("c.P") != std::string::npos || t.out.find("c.I") != std::string::npos || t.out.find("c.N") != std::string::npos;
}

// A volume without a surface.
CompiledMaterial NodeCompiler::volumeOf(const Ref &tree, const Ref &outNode, const std::string &name, int passIndex, bool world)
{
  CompiledMaterial r;
  TreeCompiler v{*this, name};
  v.materialPass = passIndex;
  v.isVolume = true;
  v.isWorld = world;
  const TreeCompiler::Scope *root = v.scopeFor(tree, Ref(), nullptr);
  const TreeCompiler::Source s = outNode ? v.source(root, outNode, "Volume") : TreeCompiler::Source();
  if (!s) {
    return r;
  }
  v.volume(s, "1.0");
  r.volumeVaries = v.out.find("c.P") != std::string::npos;
  Program p;
  p.code = "VolCoef vol_@(Ctx c, uint pb)\n{\n    VolCoef k = {};\n" + v.out + "    return k;\n}\n";
  p.params = v.params;
  p.animated = v.animated;
  r.volumeShader = int(volume_.size());
  volume_.push_back(p);
  return r;
}

CompiledMaterial NodeCompiler::compileWorldVolume(const Ref &tree)
{
  CompiledMaterial r;
  if (!tree) {
    return r;
  }
  TreeCompiler t{*this, "World"};
  r = volumeOf(tree, t.outputNode(tree, "ShaderNodeOutputWorld"), "World", 0, true);
  if (r.volumeShader >= 0) {
    r.flags = r.volumeVaries ? MAT_VOLUME_VARIES : 0;
    r.shader = int(surface_.size());
    Program p;
    p.code = noSurface;
    surface_.push_back(p);
  }
  return r;
}

CompiledMaterial NodeCompiler::compileLight(const Ref &tree, const std::string &name)
{
  CompiledMaterial r;
  TreeCompiler t{*this, name};
  t.isLight = true;
  const TreeCompiler::Scope *root = t.scopeFor(tree, Ref(), nullptr);
  const Ref out = t.outputNode(tree, "ShaderNodeOutputLight");
  t.surface(out ? t.source(root, out, "Surface") : TreeCompiler::Source());
  Program p;
  p.code = "float4 opac_@(Ctx c, uint pb, inout uint h) { return float4(0, 0, 0, 1); }\nvoid surf_@(Ctx c, uint pb, uint mf, out Bsdf b, inout uint h)\n{\n" + t.out + "}\n";
  p.params = t.params;
  p.animated = t.animated;
  r.shader = int(surface_.size());
  surface_.push_back(p);
  return r;
}

std::string NodeCompiler::finish(std::vector<CompiledMaterial> &materials)
{
  // Programs with the same code form a group. Parameters equal in the whole group become literals.
  auto generate = [&](std::vector<Program> &progs, std::vector<uint32_t> &bases, std::string &code) {
    std::map<std::string, std::vector<size_t>> groups;
    std::vector<std::string> order;
    for (size_t i = 0; i < progs.size(); i++) {
      auto &g = groups[progs[i].code];
      if (g.empty()) {
        order.push_back(progs[i].code);
      }
      g.push_back(i);
    }
    bases.assign(progs.size(), 0);
    int index = 0;
    for (const std::string &key : order) {
      const std::vector<size_t> &g = groups[key];
      const size_t n = progs[g[0]].params.size();
      std::vector<int> slot(n, -1);
      std::vector<size_t> dynamic;
      for (size_t k = 0; k < n; k++) {
        for (size_t i : g) {
          if (progs[i].animated.count(k) || memcmp(&progs[i].params[k], &progs[g[0]].params[k], 4)) {
            slot[k] = int(dynamic.size());
            dynamic.push_back(k);
            break;
          }
        }
      }
      for (size_t i : g) {
        bases[i] = uint32_t(params.size());
        progs[i].group = index;
        for (size_t k : dynamic) {
          params.push_back(progs[i].params[k]);
        }
      }
      for (size_t i = 0; i < key.size(); i++) {
        const char ch = key[i];
        if (ch == '@') {
          code += std::to_string(index);
        }
        else if (ch == 1 || ch == 3) {
          const size_t e = key.find('\2', i);
          const size_t k = std::stoul(key.substr(i + 1, e - i - 1));
          if (slot[k] >= 0) {
            code += ch == 1 ? "P_(pb, " + std::to_string(slot[k]) + ")" : "asuint(P_(pb, " + std::to_string(slot[k]) + "))";
          }
          else if (ch == 1) {
            const std::string v = TreeCompiler::lit(progs[g[0]].params[k]);
            code += v[0] == '-' ? "(" + v + ")" : v;
          }
          else {
            uint32_t u;
            memcpy(&u, &progs[g[0]].params[k], 4);
            code += std::to_string(u) + "u";
          }
          i = e;
        }
        else {
          code += ch;
        }
      }
      index++;
    }
    return index;
  };

  std::string code;
  std::vector<uint32_t> sb, vb, wb;
  const int ns = generate(surface_, sb, code);
  const int nv = generate(volume_, vb, code);
  code += "float4 evalOpacity(uint mat, Ctx c, inout uint h)\n{\n    Material m = gMaterials[mat];\n    switch (m.shader) {\n";
  for (int i = 0; i < ns; i++) code += fmt("        case %d: return opac_%d(c, m.params, h);\n", i, i);
  code += "    }\n    return float4(0, 0, 0, 1);\n}\nvoid evalSurface(uint mat, Ctx c, out Bsdf b, inout uint h)\n{\n    Material m = gMaterials[mat];\n    switch (m.shader) {\n";
  for (int i = 0; i < ns; i++) code += fmt("        case %d: surf_%d(c, m.params, m.flags, b, h); return;\n", i, i);
  code += "    }\n    b = nullBsdf(c);\n}\n";
  code += "float3 evalDisplacement(uint mat, Ctx c, inout uint h)\n{\n    Material m = gMaterials[mat];\n    switch (m.shader) {\n";
  for (int i = 0; i < ns; i++) code += fmt("#ifdef DISPLACE_%d\n        case %d: return disp_%d(c, m.params, h);\n#endif\n", i, i, i);
  code += "    }\n    return 0;\n}\n#if NUM_AOVS > 0\nvoid evalAov(uint mat, Ctx c, inout float4 a[NUM_AOVS], inout uint h)\n{\n    Material m = gMaterials[mat];\n    switch (m.shader) {\n";
  for (int i = 0; i < ns; i++) code += fmt("#ifdef AOV_%d\n        case %d: aov_%d(c, m.params, a, h); return;\n#endif\n", i, i, i);
  code += "    }\n}\n#endif\nVolCoef evalVolume(uint mat, Ctx c)\n{\n    Material m = gMaterials[mat];\n    switch (m.volumeShader & 0xffff) {\n";
  for (int i = 0; i < nv; i++) code += fmt("        case %d: return vol_%d(c, asuint(gParams[(m.volumeShader >> 16) + VOLUME_PARAMS]));\n", i, i);
  code += "    }\n    return {};\n}\n";
  std::vector<Program> w{world_};
  std::string wc = "void world_@(Ctx c, uint pb, uint mf, out Bsdf b, inout uint h)\n{\n" + world_.code + "}\n";
  w[0].code = wc;
  generate(w, wb, code);
  code += "float3 evalBackground(float3 d, uint ray, inout uint h)\n{\n    Ctx c = {};\n    c.P = d; c.I = -d; c.N = c.Ng = -d; c.ray = ray; c.rayLength = 1e10;\n    Bsdf b = {};\n    world_0(c, " + std::to_string(wb[0]) + "u, 0, b, h);\n    return b.emission;\n}\n";

  // Volume parameter bases go through a small table since the material only has 16 bits for them.
  const uint32_t table = uint32_t(params.size());
  for (uint32_t b : vb) {
    float f;
    memcpy(&f, &b, 4);
    params.push_back(f);
  }
  for (CompiledMaterial &m : materials) {
    m.paramBase = sb[size_t(m.shader)];
    m.shader = surface_[size_t(m.shader)].group;
    if (m.volumeShader >= 0) {
      const int k = m.volumeShader;
      m.volumeShader = volume_[size_t(k)].group | (k << 16);
    }
  }
  return fmt("static const uint VOLUME_PARAMS = %u;\n", table) + code;
}

}  // namespace brw
