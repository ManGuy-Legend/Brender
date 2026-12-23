// Turns .blend data-blocks into an evaluated Scene for one frame.
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>

#include "Aquaflow.h"
#include "SceneBuild.h"
#include "MeshLoad.h"

namespace brw {

void Scene::warn(const std::string &w)
{
  if (std::find(warnings.begin(), warnings.end(), w) == warnings.end()) {
    warnings.push_back(w);
  }
}

int imageUserFrame(const Ref &iu, int cfra)
{
  const int len = iu.i("frames"), sfra = iu.i("sfra"), offset = iu.i("offset");
  if (len == 0) {
    return -1;
  }
  int f = cfra - sfra + 1;
  if (iu.i("cycl")) {
    f = ((f % len) + len) % len;
    if (f == 0) {
      f = len;
    }
  }
  return std::clamp(f, 0, len) + offset;
}

// Replace the last group of digits in the file name, keeping its padding.
static std::string pathWithFrame(const std::string &p, int frame)
{
  const size_t slash = p.find_last_of("/\\");
  const size_t dot = p.find_last_of('.');
  size_t end = (dot != std::string::npos && (slash == std::string::npos || dot > slash)) ? dot : p.size();
  while (end > 0 && !isdigit(uint8_t(p[end - 1])) && (slash == std::string::npos || end - 1 > slash)) {
    end--;
  }
  size_t begin = end;
  while (begin > 0 && isdigit(uint8_t(p[begin - 1]))) {
    begin--;
  }
  if (begin == end) {
    return p;
  }
  char num[32];
  snprintf(num, sizeof(num), "%0*d", int(end - begin), frame);
  return p.substr(0, begin) + num + p.substr(end);
}

std::string imageFilePath(const Ref &image, const Ref &iuser, int frame, int tile)
{
  std::string p = image.file()->absPath(image.str(image.has("filepath") ? "filepath" : "name"));
  if (const size_t at = p.find("<UDIM>"); at != std::string::npos) {
    return p.replace(at, 6, std::to_string(tile));
  }
  if (const size_t at = p.find("<UVTILE>"); at != std::string::npos) {
    return p.replace(at, 8, "u" + std::to_string((tile - 1001) % 10 + 1) + "_v" + std::to_string((tile - 1001) / 10 + 1));
  }
  if (image.i("source") == 2 && iuser) {
    p = pathWithFrame(p, imageUserFrame(iuser, frame));
  }
  return p;
}

// Linear Rec.709 color of a black body, the polynomial fit Cycles uses.
vec3 blackbody(float t)
{
  static const float r[7][3] = {{1.61919106e+03f, -2.05010916e-03f, 5.02995757e+00f}, {2.48845471e+03f, -1.11330907e-03f, 3.22621544e+00f}, {3.34143193e+03f, -4.86551192e-04f, 1.76486769e+00f}, {4.09461742e+03f, -1.27446582e-04f, 7.25731635e-01f}, {4.67028036e+03f, 2.91258199e-05f, 1.26703442e-01f}, {4.59509185e+03f, 2.87495649e-05f, 1.50345020e-01f}, {3.78717450e+03f, 9.35907826e-06f, 3.99075871e-01f}};
  static const float g[7][3] = {{-4.88999748e+02f, 6.04330754e-04f, -7.55807526e-02f}, {-7.55994277e+02f, 3.16730098e-04f, 4.78306139e-01f}, {-1.02363977e+03f, 1.20223470e-04f, 9.36662319e-01f}, {-1.26571316e+03f, 4.87340896e-06f, 1.27054498e+00f}, {-1.42529332e+03f, -4.01150431e-05f, 1.43972784e+00f}, {-1.17554822e+03f, -2.16378048e-05f, 1.30408023e+00f}, {-5.00799571e+02f, -4.59832026e-06f, 1.09098763e+00f}};
  static const float b[7][4] = {{5.96945309e-11f, -4.85742887e-08f, -9.70622247e-05f, -4.07936148e-03f}, {2.40430366e-11f, 5.55021075e-08f, -1.98503712e-04f, 2.89312858e-02f}, {-1.40949732e-11f, 1.89878968e-07f, -3.56632824e-04f, 9.10767778e-02f}, {-3.61460868e-11f, 2.84822009e-07f, -4.93211319e-04f, 1.56723440e-01f}, {-1.97075738e-11f, 1.75359352e-07f, -2.50542825e-04f, -2.22783266e-02f}, {-1.61997957e-13f, -1.64216008e-08f, 3.86216271e-04f, -7.38077418e-01f}, {6.72650283e-13f, -2.73078809e-08f, 4.24098264e-04f, -7.52335691e-01f}};
  if (t >= 12000.0f) {
    return vec3(0.8262954810464208f, 0.9945080501520986f, 1.566307710274283f);
  }
  if (t < 800.0f) {
    return vec3(5.413294490189271f, 0, 0);
  }
  const int i = t >= 6365 ? 6 : t >= 3315 ? 5 : t >= 1902 ? 4 : t >= 1449 ? 3 : t >= 1167 ? 2 : t >= 965 ? 1 : 0;
  return glm::max(vec3(0), vec3(r[i][0] / t + r[i][1] * t + r[i][2], g[i][0] / t + g[i][1] * t + g[i][2],
                                ((b[i][0] * t + b[i][1]) * t + b[i][2]) * t + b[i][3]));
}

static mat4 readMat4(const Ref &r, const char *name)
{
  mat4 m;
  for (int i = 0; i < 16; i++) {
    m[i / 4][i % 4] = r.f(name, i % 5 == 0 ? 1.0f : 0.0f, i);
  }
  return m;
}

static mat3 eulerToMat(vec3 e, int order)
{
  auto R = [&](int axis) {
    const float a = e[axis];
    vec3 v(0);
    v[axis] = 1;
    return glm::mat3_cast(glm::angleAxis(a, v));
  };
  static const int orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
  const int *o = orders[std::clamp(order - 1, 0, 5)];
  return R(o[2]) * R(o[1]) * R(o[0]);
}

namespace {

struct Loader {
  Scene &s;
  BlendFile &f;
  std::map<uint64_t, int> meshes, materials;
  std::map<uint64_t, mat4> matrices;
  std::map<uint64_t, AnimValues> anims;
  std::map<uint64_t, AquaflowOutput> flows = {};

  // The baked liquid an object shows, or null for ordinary objects and when there is no cache.
  const AquaflowOutput *aquaflow(const Ref &ob)
  {
    const auto it = flows.find(ob.address());
    if (it == flows.end()) {
      return nullptr;
    }
    if (!it->second.baked) {
      s.warn("no Aquaflow cache found for " + it->second.domain + ", the stored mesh is used");
      return nullptr;
    }
    return &it->second;
  }
  bool loadCached(const std::function<void()> &load)
  {
    try {
      load();
      return true;
    }
    catch (const std::runtime_error &e) {
      s.warn(e.what());
      return false;
    }
  }

  const AnimValues &anim(const Ref &id)
  {
    auto it = anims.find(id.address());
    if (it == anims.end()) {
      it = anims.emplace(id.address(), AnimValues(id, float(s.frame), &s)).first;
    }
    return it->second;
  }

  mat4 localMatrix(const Ref &ob)
  {
    const AnimValues &a = anim(ob);
    vec3 loc, scale, eul, dloc, dscale, drot;
    const char *size = ob.has("scale") ? "scale" : "size";
    for (int i = 0; i < 3; i++) {
      loc[i] = float(a.get("location", i, ob.f("loc", 0, i)));
      scale[i] = float(a.get("scale", i, ob.f(size, 1, i)));
      eul[i] = float(a.get("rotation_euler", i, ob.f("rot", 0, i)));
      dloc[i] = float(a.get("delta_location", i, ob.f("dloc", 0, i)));
      dscale[i] = float(a.get("delta_scale", i, ob.f("dscale", 1, i)));
      drot[i] = float(a.get("delta_rotation_euler", i, ob.f("drot", 0, i)));
    }
    const int mode = int(a.get("rotation_mode", 0, ob.i("rotmode")));
    mat3 R;
    if (mode > 0) {
      R = eulerToMat(drot, mode) * eulerToMat(eul, mode);
    }
    else if (mode == -1) {
      vec3 ax, dax;
      for (int i = 0; i < 3; i++) {
        ax[i] = float(a.get("rotation_axis_angle", i + 1, ob.f("rotAxis", 0, i)));
        dax[i] = ob.f("drotAxis", 0, i);
      }
      const float an = float(a.get("rotation_axis_angle", 0, ob.f("rotAngle"))), dan = ob.f("drotAngle");
      auto M = [](vec3 v, float t) { return glm::length(v) > 0 ? glm::mat3_cast(glm::angleAxis(t, glm::normalize(v))) : mat3(1); };
      R = M(dax, dan) * M(ax, an);
    }
    else {
      vec4 q, dq;
      for (int i = 0; i < 4; i++) {
        q[i] = float(a.get("rotation_quaternion", i, ob.f("quat", 0, i)));
        dq[i] = ob.f("dquat", i == 0, i);
      }
      auto M = [](vec4 v) {
        const float l = glm::length(v);
        return l > 0 ? glm::mat3_cast(glm::quat(v.x / l, v.y / l, v.z / l, v.w / l)) : mat3(1);
      };
      R = M(dq) * M(q);
    }
    mat4 m(R);
    for (int i = 0; i < 3; i++) {
      m[i] *= scale[i] * dscale[i];
    }
    m[3] = vec4(loc + dloc, 1);
    return m;
  }

  mat4 worldMatrix(const Ref &ob, int depth = 0)
  {
    if (const auto it = matrices.find(ob.address()); it != matrices.end()) {
      return it->second;
    }
    mat4 m = localMatrix(ob);
    if (const Ref parent = ob.ptr("parent"); parent && depth < 64) {
      if ((ob.i("partype") & 15) != 0) {
        s.warn("only object parenting is supported: " + ob.idName());
      }
      m = worldMatrix(parent, depth + 1) * readMat4(ob, "parentinv") * m;
    }
    for (const Ref &c : ob.list("constraints")) {
      if (!(c.i("flag") & (1 << 4 | 1 << 9)) && c.f("enforce", 1) != 0) {
        s.warn("constraints are ignored: " + ob.idName());
      }
    }
    matrices[ob.address()] = m;
    return m;
  }

  int material(const Ref &ma)
  {
    if (!ma) {
      return 0;
    }
    if (const auto it = materials.find(ma.address()); it != materials.end()) {
      return it->second;
    }
    Material m;
    m.name = ma.idName();
    m.tree = ma.ptr("nodetree");
    m.useNodes = bool(m.tree);
    m.passIndex = ma.i("index");
    m.baseColor = vec3(ma.f("r", 0.8f), ma.f("g", 0.8f), ma.f("b", 0.8f));
    const Ref cy = idpropGroup(ma, "cycles");
    m.bumpMapCorrection = idpropNum(cy, "use_bump_map_correction", 1) != 0;
    m.displacementMethod = ma.i("displacement_method", int(idpropNum(cy, "displacement_method", 0)));
    m.emissionSampling = int(idpropNum(cy, "emission_sampling", 1));
    const int idx = int(s.materials.size());
    s.materials.push_back(m);
    materials[ma.address()] = idx;
    return idx;
  }

  std::vector<int> slots(const Ref &ob, const Ref &data)
  {
    std::vector<int> r;
    int64_t bitsLen = 0;
    const uint8_t *bits = ob.bytes("matbits", &bitsLen);
    const int n = std::max(ob.i("totcol"), data.i("totcol"));
    for (int i = 0; i < n; i++) {
      const bool onObject = bits && i < bitsLen && bits[i];
      Ref m = (onObject ? ob : data).ptrArray("mat", i);
      r.push_back(material(m));
    }
    if (r.empty()) {
      r.push_back(0);
    }
    return r;
  }

  uint32_t visibility(const Ref &ob)
  {
    const int fl = ob.i(ob.has("visibility_flag") ? "visibility_flag" : "restrictflag");
    uint32_t v = 0;
    for (int b = 0; b < 6; b++) {
      if (!(fl & (1 << (3 + b)))) {
        v |= 1u << b;
      }
    }
    return v;
  }

  // Emission of the light when it is constant, else its tree goes to `complex`.
  vec3 lightShader(const Ref &la, Ref *complex)
  {
    const Ref tree = la.ptr("nodetree");
    if (!tree || (la.has("use_nodes") && !la.i("use_nodes"))) {
      return vec3(1);
    }
    const auto links = tree.list("links");
    for (const Ref &n : tree.list("nodes")) {
      if (n.str("idname") != "ShaderNodeOutputLight") {
        continue;
      }
      for (const Ref &l : links) {
        if (l.ptr("tonode").address() != n.address()) {
          continue;
        }
        const Ref src = l.ptr("fromnode");
        bool constant = src.str("idname") == "ShaderNodeEmission";
        for (const Ref &k : links) {
          constant &= k.ptr("tonode").address() != src.address();
        }
        if (constant) {
          vec3 c(1);
          float st = 1;
          for (const Ref &in : src.list("inputs")) {
            const Ref v = in.ptr("default_value");
            if (in.str("identifier") == "Color") {
              c = vec3(v.f("value", 1, 0), v.f("value", 1, 1), v.f("value", 1, 2));
            }
            else if (in.str("identifier") == "Strength") {
              st = v.f("value", 1);
            }
          }
          return c * st;
        }
        if (complex) *complex = tree;
        return vec3(1);
      }
    }
    return vec3(0);
  }

  Light *addLight(const Ref &ob, const Ref &la, const mat4 &m)
  {
    const AnimValues &a = anim(la);
    Light l;
    l.name = ob.idName();
    l.type = la.i("type");
    l.matrix = m;
    vec3 c(float(a.get("color", 0, la.f("r"))), float(a.get("color", 1, la.f("g"))), float(a.get("color", 2, la.f("b"))));
    const int mode = la.i("mode");
    if (mode & (1 << 24)) {
      c *= blackbody(float(a.get("temperature", 0, la.f("temperature", 6500))));
    }
    const float energy = float(a.get("energy", 0, la.f(la.has("energy_new") ? "energy_new" : "energy")));
    l.strength = c * energy * std::exp2(float(a.get("exposure", 0, la.f("exposure")))) * lightShader(la, &l.tree);
    l.radius = float(a.get("shadow_soft_size", 0, la.f(la.has("radius") ? "radius" : "area_size")));
    l.sizeX = float(a.get("size", 0, la.f("area_size")));
    const int shape = la.i("area_shape");
    l.sizeY = (shape == 0 || shape == 4) ? l.sizeX : float(a.get("size_y", 0, la.f("area_sizey")));
    l.ellipse = shape == 4 || shape == 5;
    l.spread = la.f("area_spread", 3.14159265f);
    l.spotAngle = float(a.get("spot_size", 0, la.f("spotsize")));
    l.spotBlend = float(a.get("spot_blend", 0, la.f("spotblend")));
    l.sunAngle = la.f("sun_angle");
    l.softFalloff = (mode & (1 << 21)) != 0;
    l.normalize = (mode & (1 << 25)) == 0;
    l.castShadow = (mode & 1) != 0;
    l.visibility = visibility(ob);
    const Ref cy = idpropGroup(la, "cycles");
    l.useMis = idpropNum(cy, "use_multiple_importance_sampling", 1) != 0;
    l.maxBounces = int(idpropNum(cy, "max_bounces", 1024));
    if (l.strength == vec3(0)) {
      return nullptr;
    }
    s.lights.push_back(l);
    return &s.lights.back();
  }

  void addVolume(const Ref &ob, const Ref &vo, const mat4 &m)
  {
    Volume v;
    v.name = ob.idName();
    v.matrix = m;
    v.material = slots(ob, vo)[0];
    v.visibility = visibility(ob);
    std::string path = f.absPath(vo.str(vo.has("filepath") ? "filepath" : "name"));
    if (vo.i("is_sequence")) {
      const int dur = vo.i("frame_duration");
      int fr = s.frame - vo.i("frame_start") + 1;
      switch (vo.i("sequence_mode")) {
        case 0:
          if (fr < 1 || fr > dur) return;
          break;
        case 1: fr = std::clamp(fr, 1, dur); break;
        case 2: fr = ((fr % dur) + dur) % dur; if (!fr) fr = dur; break;
        default: {
          const int pp = std::max(1, dur * 2 - 2);
          fr = ((fr % pp) + pp) % pp;
          if (!fr) fr = pp;
          if (fr > dur) fr = dur * 2 - fr;
        }
      }
      path = pathWithFrame(path, fr + vo.i("frame_offset"));
    }
    const Ref render = vo.sub("render");
    if (render.i("space") == 0) {
      v.densityScale = 1.0f / glm::length(mat3(m) * glm::normalize(vec3(1)));
    }
    std::string err;
    v.grids = loadVdb(path, err);
    if (!v.grids.empty() && !placeVolume(v, render.f("clipping", 0.001f))) {
      v.grids.clear();
      err = "empty";
    }
    if (v.grids.empty()) {
      if (err != "empty") s.warn("volume skipped: " + v.name + ": " + err);
      return;
    }
    s.volumes.push_back(std::move(v));
  }

  void addObject(const Ref &ob, const mat4 &prefix, int depth)
  {
    const int fl = ob.i(ob.has("visibility_flag") ? "visibility_flag" : "restrictflag");
    if (anim(ob).get("hide_render", 0, (fl & (1 << 2)) ? 1 : 0) != 0) {
      return;
    }
    const mat4 m = prefix * worldMatrix(ob);
    const Ref data = ob.ptr("data");
    if (ob.i("transflag") & (1 << 8)) {
      if (const Ref col = ob.ptr(ob.has("instance_collection") ? "instance_collection" : "dup_group"); col && depth < 16) {
        const char *ofs = col.has("instance_offset") ? "instance_offset" : "dupli_ofs";
        mat4 t(1);
        t[3] = vec4(-col.f(ofs, 0, 0), -col.f(ofs, 0, 1), -col.f(ofs, 0, 2), 1);
        forCollection(col, [&](const Ref &child) { addObject(child, m * t, depth + 1); });
      }
    }
    for (const Ref &md : ob.list("modifiers")) {
      Ref base = md.has("mode") ? md : md.sub("modifier");
      if (base && (base.i("mode") & 2)) {
        s.warn("modifiers are not evaluated, the stored mesh is used: " + ob.idName());
      }
    }
    if (!ob.list("particlesystem").empty()) {
      s.warn("particle systems are ignored: " + ob.idName());
    }
    switch (ob.i("type")) {
      case 0: case 11: break;
      case 1: {
        auto it = meshes.find(data.address());
        if (it == meshes.end()) {
          Mesh me;
          int idx = -1;
          const AquaflowOutput *flow = aquaflow(ob);
          if (flow ? loadCached([&] { if (!flow->file.empty()) loadAquaflowMesh(*flow, me); }) && !me.tris.empty() : loadMesh(data, me, s)) {
            idx = int(s.meshes.size());
            s.meshes.push_back(std::move(me));
          }
          it = meshes.emplace(data.address(), idx).first;
        }
        if (it->second >= 0) {
          Object o;
          o.name = ob.idName();
          o.mesh = it->second;
          o.matrix = m;
          o.slots = slots(ob, data);
          o.visibility = visibility(ob);
          o.passIndex = ob.i("index");
          o.color = vec4(ob.f("col", 1, 0), ob.f("col", 1, 1), ob.f("col", 1, 2), ob.f("col", 1, 3));
          s.objects.push_back(std::move(o));
        }
        break;
      }
      case 10: addLight(ob, data, m); break;
      case 29: addVolume(ob, data, m); break;
      case 28: {
        PointCloud p;
        const AquaflowOutput *flow = aquaflow(ob);
        if (flow ? loadCached([&] { if (!flow->file.empty()) loadAquaflowPoints(*flow, p); }) && !p.positions.empty() : loadPoints(data, p, s)) {
          p.name = ob.idName();
          Object o;
          o.name = ob.idName();
          o.shape = Shape::Points;
          o.mesh = int(s.points.size());
          o.matrix = m;
          o.slots = slots(ob, data);
          o.visibility = visibility(ob);
          o.passIndex = ob.i("index");
          o.color = vec4(ob.f("col", 1, 0), ob.f("col", 1, 1), ob.f("col", 1, 2), ob.f("col", 1, 3));
          s.objects.push_back(std::move(o));
          s.points.push_back(std::move(p));
        }
        break;
      }
      default:
        s.warn("object type " + std::to_string(ob.i("type")) + " is not rendered yet: " + ob.idName());
    }
  }

  void forCollection(const Ref &col, const std::function<void(const Ref &)> &fn)
  {
    if (col.i("flag") & (1 << 3)) {
      return;
    }
    for (const Ref &co : col.list("gobject")) {
      if (const Ref ob = co.ptr("ob")) {
        fn(ob);
      }
    }
    for (const Ref &ch : col.list("children")) {
      forCollection(ch.ptr("collection"), fn);
    }
  }

  void forLayer(const Ref &lc, std::set<uint64_t> &seen, std::vector<Ref> &out)
  {
    const Ref col = lc.ptr("collection");
    const int flag = lc.i("flag");
    if (!col || (col.i("flag") & (1 << 3))) {
      return;
    }
    if (!(flag & (1 << 4))) {
      if (flag & (1 << 5 | 1 << 6)) {
        s.warn("holdout / indirect only collections are rendered normally: " + col.idName());
      }
      for (const Ref &co : col.list("gobject")) {
        const Ref ob = co.ptr("ob");
        if (ob && seen.insert(ob.address()).second) {
          out.push_back(ob);
        }
      }
    }
    for (const Ref &ch : lc.list("layer_collections")) {
      forLayer(ch, seen, out);
    }
  }
};

}  // namespace

static void readSettings(Loader &ld, const Ref &sc)
{
  const Ref r = sc.sub("r");
  Scene &s = ld.s;
  s.fps = r.f("frs_sec", 24) / std::max(r.f("frs_sec_base", 1), 1e-6f);

  s.frameStart = r.i("sfra", 1);
  s.frameEnd = r.i("efra", 250);
  s.frameStep = std::max(r.i("frame_step", 1), 1);
  s.outputPath = r.str("pic");
  if (s.outputPath.rfind("//", 0) == 0) {
    s.outputPath = (std::filesystem::absolute(ld.f.path()).parent_path() / s.outputPath.substr(2)).string();
  }
  switch (r.sub("im_format").i("imtype", 17)) {  // R_IMF_IMTYPE_*
    case 4: s.outputFormat = "jpg"; break;
    case 22: s.outputFormat = "tif"; break;
    case 23: case 28: s.outputFormat = "exr"; break;
  }

  Settings &o = s.settings;
  o.width = r.i("xsch");
  o.height = r.i("ysch");
  o.percentage = r.i("size", 100);
  o.pixelAspectX = r.f("xasp", 1);
  o.pixelAspectY = r.f("yasp", 1);
  o.filmTransparent = r.i("alphamode") == 1;
  if (r.str("engine") != "CYCLES" && !s.evaluated) {
    s.warn("scene engine is " + r.str("engine") + ", rendering with Cycles settings");
  }

  const AnimValues &sa = ld.anim(sc);
  const Ref cy = idpropGroup(sc, "cycles");
  auto C = [&](const char *n, double d) { return sa.get(std::string("cycles.") + n, 0, idpropNum(cy, n, d)); };
  o.samples = int(C("samples", 4096));
  o.adaptive = C("use_adaptive_sampling", 1) != 0;
  o.adaptiveThreshold = float(C("adaptive_threshold", 0.01));
  o.adaptiveMinSamples = int(C("adaptive_min_samples", 0));
  o.maxBounces = int(C("max_bounces", 12));
  o.diffuseBounces = int(C("diffuse_bounces", 4));
  o.glossyBounces = int(C("glossy_bounces", 4));
  o.transmissionBounces = int(C("transmission_bounces", 12));
  o.volumeBounces = int(C("volume_bounces", 0));
  o.transparentBounces = int(C("transparent_max_bounces", 8));
  o.minBounces = int(C("min_light_bounces", 0));
  o.minTransparentBounces = int(C("min_transparent_bounces", 0));
  o.blurGlossy = float(C("blur_glossy", 1));
  o.clampDirect = float(C("sample_clamp_direct", 0));
  o.clampIndirect = float(C("sample_clamp_indirect", 10));
  o.causticsReflective = C("caustics_reflective", 1) != 0;
  o.causticsRefractive = C("caustics_refractive", 1) != 0;
  o.filmExposure = float(C("film_exposure", 1));
  o.transparentGlass = C("film_transparent_glass", 0) != 0 ? float(C("film_transparent_roughness", 0.1)) : -1;
  o.filterWidth = float(C("filter_width", 1.5));
  o.filterType = int(C("pixel_filter_type", 2));
  o.seed = int(C("seed", 0));
  o.denoise = C("use_denoising", 1) != 0;
#ifdef _WIN32
  o.denoiser = C("denoiser", 4) == 2 ? 1 : 0;
#endif
  o.denoisePasses = std::clamp(int(C("denoising_input_passes", 3)) - 1, 0, 2);
  o.denoisePrefilter = std::clamp(int(C("denoising_prefilter", 3)) - 1, 0, 2);
  o.denoiseQuality = std::clamp(int(C("denoising_quality", 1)) - 1, 0, 2);
  if (C("use_animated_seed", 0) != 0) {
    o.seed += s.frame;
  }
  o.fastGi = C("use_fast_gi", 0) != 0 ? int(C("fast_gi_method", 0)) + 1 : 0;
  o.fastGiBounces = int(C("ao_bounces_render", 1));
  const Ref vs = sc.sub("view_settings"), ds = sc.sub("display_settings");
  o.viewTransform = vs.str("view_transform");
  o.look = vs.str("look");
  o.viewExposure = vs.f("exposure");
  o.viewGamma = vs.f("gamma", 1);
  o.display = ds.str("display_device");
}

static void readCamera(Loader &ld, const Ref &ca, const mat4 &matrix)
{
  Scene &s = ld.s;
  const AnimValues &aa = ld.anim(ca);
  Camera &c = s.camera;
  c.matrix = matrix;
  for (int i = 0; i < 3; i++) {
    c.matrix[i] = glm::normalize(c.matrix[i]);
  }
  c.type = ca.i("type");
  if (c.type > 2) {
    s.warn("custom cameras are rendered as perspective");
    c.type = 0;
  }
  c.panorama = ca.i("panorama_type");
  c.fisheyeFov = float(aa.get("fisheye_fov", 0, ca.f("fisheye_fov", 3.14159265f)));
  c.fisheyeLens = float(aa.get("fisheye_lens", 0, ca.f("fisheye_lens", 10.5f)));
  const char *ranges[] = {"latitude_min", "latitude_max", "longitude_min", "longitude_max"};
  for (int i = 0; i < 4; i++) {
    (i < 2 ? c.latitude[i] : c.longitude[i - 2]) = float(aa.get(ranges[i], 0, ca.f(ranges[i])));
  }
  for (int i = 0; i < 5; i++) {
    c.polynomial[i] = ca.f("fisheye_polynomial_k" + std::to_string(i));
  }
  const char *sides[] = {"u_min", "u_max", "v_min", "v_max"};
  for (int i = 0; i < 4; i++) {
    c.cylinder[i] = ca.f(std::string("central_cylindrical_range_") + sides[i]);
  }
  c.cylinderRadius = ca.f("central_cylindrical_radius", 1);
  c.lens = float(aa.get("lens", 0, ca.f("lens", 50)));
  c.sensorX = float(aa.get("sensor_width", 0, ca.f("sensor_x", 36)));
  c.sensorY = float(aa.get("sensor_height", 0, ca.f("sensor_y", 24)));
  c.shiftX = float(aa.get("shift_x", 0, ca.f("shiftx")));
  c.shiftY = float(aa.get("shift_y", 0, ca.f("shifty")));
  c.sensorFit = ca.i("sensor_fit");
  c.clipStart = float(aa.get("clip_start", 0, ca.f(ca.has("clip_start") ? "clip_start" : "clipsta", 0.1f)));
  c.clipEnd = float(aa.get("clip_end", 0, ca.f(ca.has("clip_end") ? "clip_end" : "clipend", 1000)));
  c.orthoScale = float(aa.get("ortho_scale", 0, ca.f("ortho_scale", 6)));
  if (const Ref dof = ca.sub("dof")) {
    c.dof = dof.i("flag") & 1;
    c.fstop = float(aa.get("dof.aperture_fstop", 0, dof.f("aperture_fstop", 2.8f)));
    c.focusDistance = float(aa.get("dof.focus_distance", 0, dof.f("focus_distance", 10)));
    c.blades = dof.i("aperture_blades");
    c.bladeRotation = dof.f("aperture_rotation");
    c.apertureRatio = dof.f("aperture_ratio", 1);
    if (const Ref fo = dof.ptr("focus_object")) {
      const vec3 d = vec3(ld.worldMatrix(fo)[3]) - vec3(c.matrix[3]);
      c.focusDistance = std::abs(glm::dot(d, vec3(c.matrix[2])));
    }
  }
}

Scene loadScene(const std::string &path, int frame, bool settingsOnly, const std::string &cameraOverride, const std::string &sceneName)
{
  Scene s;
  s.file = std::make_shared<BlendFile>();
  s.file->open(path);
  BlendFile &f = *s.file;
  Ref sc = sceneName.empty() ? f.global().ptr("curscene") : f.idByName("SC", sceneName);
  if (!sc && !f.ids("SC").empty()) {
    sc = f.ids("SC")[0];
  }
  if (!sc) {
    throw std::runtime_error("no scene in file");
  }
  s.frame = frame == INT_MIN ? sc.sub("r").i("cfra") : frame;
  Loader ld{s, f, {}, {}, {}, {}};
  readSettings(ld, sc);
  Ref cam = sc.ptr("camera");
  if (cam) s.activeCamera = cam.idName();
  if ((settingsOnly && sceneName.empty()) || !cameraOverride.empty()) {
    // Traverse the scene's collections, including cameras excluded from a view layer.
    std::set<uint64_t> visited;
    std::vector<Ref> pending{sc.ptr("master_collection")};
    std::map<std::string, Ref> cameras;
    while (!pending.empty()) {
      const Ref col = pending.back();
      pending.pop_back();
      if (!col || !visited.insert(col.address()).second) continue;
      for (const Ref &item : col.list("gobject")) {
        const Ref ob = item.ptr("ob");
        if (ob && ob.i("type") == 11 /* OB_CAMERA */) cameras.emplace(ob.idName(), ob);
      }
      for (const Ref &child : col.list("children")) pending.push_back(child.ptr("collection"));
    }
    for (const auto &entry : cameras) s.cameraNames.push_back(entry.first);
    if (!cameraOverride.empty()) {
      const auto it = cameras.find(cameraOverride);
      if (it == cameras.end()) throw std::runtime_error("Camera not found: " + cameraOverride);
      cam = it->second;
      s.activeCamera = cameraOverride;
    }
  }
  Settings &o = s.settings;

  // Material 0 is Blender's default surface.
  Material def;
  def.name = "(default)";
  def.useNodes = false;
  s.materials.push_back(def);

  if (settingsOnly) {
    for (const Ref &vl : sc.list("view_layers")) {
      if (vl.i("flag") & 1) {
        o.samples = vl.i("samples") > 0 ? vl.i("samples") : o.samples;
        o.denoise = o.denoise && idpropNum(idpropGroup(vl, "cycles"), "use_denoising", 1) != 0;
        break;
      }
    }
    return s;
  }

  // Objects of the first enabled view layer.
  std::vector<Ref> obs;
  std::set<uint64_t> seen;
  for (const Ref &vl : sc.list("view_layers")) {
    if (!(vl.i("flag") & 1)) {
      continue;
    }
    if (!obs.empty()) {
      s.warn("only the first view layer is rendered");
      break;
    }
    if (vl.i("samples") > 0) {
      o.samples = vl.i("samples");
    }
    o.denoise = o.denoise && idpropNum(idpropGroup(vl, "cycles"), "use_denoising", 1) != 0;
    for (const Ref &lc : vl.list("layer_collections")) {
      ld.forLayer(lc, seen, obs);
    }
  }
  ld.flows = findAquaflow(s);
  for (const Ref &ob : obs) {
    ld.addObject(ob, mat4(1), 0);
  }

  if (!cam) {
    throw std::runtime_error("scene has no camera");
  }
  readCamera(ld, cam.ptr("data"), ld.worldMatrix(cam));

  if (const Ref w = sc.ptr("world")) {
    s.worldTree = w.ptr("nodetree");
    s.worldColor = vec3(w.f("horr"), w.f("horg"), w.f("horb"));
  }
  if (!(sc.sub("r").i("scemode") & (1 << 0)) && !sc.has("compositing_node_group")) {
    // Compositing disabled in older files.
  }
  else {
    s.compositor = sc.ptr(sc.has("compositing_node_group") ? "compositing_node_group" : "nodetree");
  }
  return s;
}


// Follows write_layer() in eval/brender_eval.cc.
Scene buildScene(std::shared_ptr<BlendFile> file, stream::Reader &r)
{
  Scene s;
  s.file = file;
  s.evaluated = true;
  BlendFile &f = *file;
  std::map<std::string, Ref> ids;
  for (const char *code : {"SC", "OB", "MA", "NT", "WO", "LA", "CA"}) {
    for (const Ref &id : f.ids(code)) {
      ids[code + id.idName()] = id;
    }
  }
  const auto find = [&](const std::string &name) {
    const auto it = ids.find(name);
    return it == ids.end() ? Ref() : it->second;
  };

  const Ref sc = find(r.str());
  if (!sc) {
    throw std::runtime_error("the evaluated scene is not in the file");
  }
  s.layer = r.str();
  s.frame = r.get<int32_t>();
  const int width = r.get<int32_t>(), height = r.get<int32_t>();
  s.passes = r.get<int32_t>();
  const Ref world = find(r.str());
  const Ref over = find(r.str());
  const int layerSamples = r.get<int32_t>();
  for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
    std::string name = r.str();
    const bool tree = name.size() > 5 && name.compare(name.size() - 5, 5, "/tree") == 0;
    Ref id = find(tree ? name.substr(0, name.size() - 5) : name);
    if (tree) {
      id = id.ptr("nodetree");
    }
    AnimValues &v = s.values[id.address()];
    for (uint32_t k = r.get<uint32_t>(); k > 0; k--) {
      const std::string path = r.str();
      const int index = r.get<int32_t>();
      v.set(path, index, r.get<double>());
    }
  }

  Loader ld{s, f, {}, {}, {}, {}};
  readSettings(ld, sc);
  s.settings.width = width;
  s.settings.height = height;
  s.settings.percentage = 100;
  if (layerSamples > 0) {
    s.settings.samples = layerSamples;
  }
  for (const Ref &vl : sc.list("view_layers")) {
    if (vl.str("name") == s.layer) {
      s.settings.denoise = s.settings.denoise && idpropNum(idpropGroup(vl, "cycles"), "use_denoising", 1) != 0;
    }
  }
  const Ref curves = idpropGroup(sc, "cycles_curves");
  s.curveRibbons = idpropNum(curves, "shape", 0) == 0;
  s.curveSubdivisions = std::clamp(int(idpropNum(curves, "subdivisions", 2)), 0, 5);

  Material def;
  def.name = "(default)";
  def.useNodes = false;
  s.materials.push_back(def);
  if (over) {
    s.materialOverride = ld.material(over);
  }
  s.world = world;
  if (world) {
    s.worldTree = world.ptr("nodetree");
    s.mistStart = world.f("miststa");
    s.mistDepth = world.f("mistdist");
    s.mistType = world.i("mistype");
    const AnimValues &wa = ld.anim(world);
    s.worldColor = vec3(float(wa.get("color", 0, world.f("horr"))), float(wa.get("color", 1, world.f("horg"))), float(wa.get("color", 2, world.f("horb"))));
  }

  const Ref cam = find(r.str()), camData = find(r.str());
  const mat4 camMatrix = r.get<mat4>();
  const float shift = r.get<float>(), focus = r.get<float>();
  if (!cam || !camData || camData.idCode() != "CA") {
    throw std::runtime_error("scene has no camera");
  }
  readCamera(ld, camData, camMatrix);
  s.camera.shiftX = shift;
  s.camera.focusDistance = focus;

  for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
    const std::string name = r.str();
    s.layerAttributes[name] = r.get<vec4>();
  }
  s.objectAttributes.resize(r.get<uint32_t>());
  for (std::string &n : s.objectAttributes) {
    n = r.str();
  }
  s.times = r.get<int32_t>();
  std::vector<mat4> steps(static_cast<size_t>(s.times));
  std::vector<vec2> lens(static_cast<size_t>(s.times));
  for (mat4 &m : steps) m = r.get<mat4>();
  for (vec2 &l : lens) l = r.get<vec2>();
  if (std::any_of(steps.begin(), steps.end(), [&](const mat4 &m) { return m != steps[0]; }) || std::any_of(lens.begin(), lens.end(), [&](const vec2 &l) { return l != lens[0]; })) {
    s.camera.motion = steps;
    s.camera.motionLens = lens;
  }

  // Objects refer to geometry that follows later in the message.
  struct Entry { Object o; int geometry; std::string data; Ref ob; };
  std::vector<Entry> entries;
  const uint32_t count = r.get<uint32_t>();
  entries.reserve(count);
  std::map<std::string, Ref> noRef;
  for (uint32_t i = 0; i < count; i++) {
    Entry e;
    const std::string name = r.str();
    r.str();  // Parent.
    e.data = r.str();
    const bool light = r.get<uint8_t>() == 255;
    e.geometry = r.get<int32_t>();
    e.ob = find(name);
    Object &o = e.o;
    o.name = name.size() > 2 ? name.substr(2) : name;
    const int hide = r.get<int32_t>();
    o.visibility = 0;
    for (int b = 0; b < 6; b++) {
      if (!(hide & (1 << (3 + b)))) o.visibility |= 1u << b;
    }
    o.passIndex = r.get<int32_t>();
    o.color = r.get<vec4>();
    o.instanceGenerated = r.get<vec3>();
    o.instanceUv = r.get<vec2>();
    const uint32_t random = r.get<uint32_t>();
    const uint32_t flags = r.get<uint32_t>();
    if (flags & stream::INSTANCE) o.random = float(random) / 4294967296.0f;
    o.holdout = flags & stream::HOLDOUT;
    o.shadowCatcher = flags & stream::SHADOW_CATCHER;
    if (flags & stream::INDIRECT_ONLY) o.visibility &= ~uint32_t(VIS_CAMERA);
    if (flags & stream::PARTICLE) {
      Particle p;
      p.index = r.get<float>();
      p.age = r.get<float>();
      p.lifetime = r.get<float>();
      p.size = r.get<float>();
      p.location = r.get<vec3>();
      p.velocity = r.get<vec3>();
      p.angularVelocity = r.get<vec3>();
      o.particle = int(s.particles.size());
      s.particles.push_back(p);
    }
    for (uint64_t &x : o.lightSets) x = r.get<uint64_t>();
    for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
      const Ref ma = find(r.str());
      o.slots.push_back(s.materialOverride >= 0 ? s.materialOverride : ld.material(ma));
    }
    if (o.slots.empty()) o.slots.push_back(std::max(s.materialOverride, 0));
    for (size_t a = 0; a < s.objectAttributes.size(); a++) o.values.push_back(r.get<vec4>());
    std::vector<mat4> motion(static_cast<size_t>(s.times));
    for (mat4 &m : motion) m = r.get<mat4>();
    o.matrix = motion[motion.size() / 2];
    if ((flags & stream::MOTION) && std::any_of(motion.begin(), motion.end(), [&](const mat4 &m) { return m != motion[0]; })) {
      o.motion = std::move(motion);
    }
    if (light) {
      if (const Ref la = find(e.data); la && e.ob) {
        if (Light *l = ld.addLight(e.ob, la, o.matrix)) {
          l->visibility = o.visibility;
          std::copy(o.lightSets, o.lightSets + 4, l->lightSets);
        }
      }
      continue;
    }
    entries.push_back(std::move(e));
  }

  // Geometry. Every index refers to one of the lists of the scene.
  struct Place { Shape shape = Shape::Mesh; int index = -1; bool volume = false; std::vector<VolumeGrid> grids; };
  std::vector<Place> places(r.get<uint32_t>());
  const auto readAttributes = [&](std::map<std::string, RawAttribute> &to) {
    for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
      const std::string name = r.str();
      RawAttribute a;
      a.domain = r.get<uint8_t>();
      a.type = r.get<uint8_t>();
      a.single = r.get<uint8_t>() != 0;
      a.data = r.array<uint8_t>();
      to[name] = std::move(a);
    }
  };
  struct VolumeSource { std::string path; float clipping; std::vector<VolumeGrid> grids; };
  std::map<size_t, VolumeSource> volumes;
  for (size_t g = 0; g < places.size(); g++) {
    Place &p = places[g];
    const std::string name = r.str();
    switch (r.get<uint8_t>()) {
      case stream::MESH: {
        Mesh m;
        m.name = name.substr(std::min<size_t>(2, name.size()));
        m.positions = r.array<vec3>();
        const std::vector<uint32_t> cornerVerts = r.array<uint32_t>();
        m.triCorners = r.array<uvec3>();
        m.triFace = r.array<uint32_t>();
        const int domain = r.get<uint8_t>();
        const std::vector<vec3> normals = r.array<vec3>();
        m.generated = r.array<vec3>();
        m.edges = r.array<ivec2>();
        const std::string active = r.str();
        m.renderUv = r.str();
        if (m.renderUv.empty()) m.renderUv = active;
        m.renderColor = r.str();
        readAttributes(m.raw);
        const size_t nt = m.triCorners.size();
        m.tris.resize(nt);
        m.triSlot.assign(nt, 0);
        m.triSmooth.assign(nt, domain != stream::N_FACE);
        m.cornerNormals.resize(nt * 3);
        const auto slot = m.raw.find("material_index"), sharp = m.raw.find("sharp_face");
        for (size_t t = 0; t < nt; t++) {
          const uint32_t face = m.triFace[t];
          for (int k = 0; k < 3; k++) {
            const uint32_t c = m.triCorners[t][k], v = cornerVerts[c];
            m.tris[t][k] = v;
            m.cornerNormals[t * 3 + size_t(k)] = normals[domain == stream::N_POINT ? v : domain == stream::N_FACE ? face : c];
          }
          if (slot != m.raw.end()) m.triSlot[t] = uint32_t(std::max(readAttribute(slot->second, face).x, 0.0f));
          if (domain == stream::N_CORNER && sharp != m.raw.end()) m.triSmooth[t] = readAttribute(sharp->second, face).x == 0;
        }
        p.index = nt ? int(s.meshes.size()) : -1;
        if (nt) s.meshes.push_back(std::move(m));
        break;
      }
      case stream::CURVES: {
        Curves c;
        c.name = name.substr(std::min<size_t>(2, name.size()));
        c.positions = r.array<vec3>();
        c.radii = r.array<float>();
        c.offsets = r.array<int>();
        c.slots = r.array<int>();
        c.generated = r.array<vec3>();
        c.renderUv = r.str();
        readAttributes(c.raw);
        p.shape = Shape::Curves;
        p.index = c.positions.empty() ? -1 : int(s.curves.size());
        if (!c.positions.empty()) s.curves.push_back(std::move(c));
        break;
      }
      case stream::POINTS: {
        PointCloud c;
        c.name = name.substr(std::min<size_t>(2, name.size()));
        c.positions = r.array<vec3>();
        c.radii = r.array<float>();
        std::map<std::string, RawAttribute> raw;
        readAttributes(raw);
        for (const auto &[an, a] : raw) {
          std::vector<vec4> &v = c.attributes[an];
          v.resize(c.positions.size());
          for (size_t i = 0; i < v.size(); i++) v[i] = readAttribute(a, i);
        }
        p.shape = Shape::Points;
        p.index = c.positions.empty() ? -1 : int(s.points.size());
        if (!c.positions.empty()) s.points.push_back(std::move(c));
        break;
      }
      default: {
        p.volume = true;
        VolumeSource v;
        v.path = r.str();
        v.clipping = r.get<float>();
        for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
          VolumeGrid grid;
          grid.name = r.str();
          grid.channels = r.get<int32_t>();
          grid.size = r.get<ivec3>();
          grid.indexToWorld = r.get<mat4>();
          grid.data = std::make_shared<const std::vector<float>>(r.array<float>());
          v.grids.push_back(std::move(grid));
        }
        if (!v.path.empty()) {
          std::string error;
          v.grids = loadVdb(v.path, error);
          if (v.grids.empty() && error != "empty") s.warn("volume skipped: " + name.substr(2) + ": " + error);
          std::error_code ec;
          std::filesystem::remove(v.path, ec);
        }
        volumes[g] = std::move(v);
      }
    }
  }
  for (Place &p : places) {
    if (!r.get<uint8_t>()) continue;
    std::vector<std::vector<vec3>> motion(static_cast<size_t>(s.times));
    for (auto &m : motion) m = r.array<vec3>();
    if (p.index < 0) continue;
    (p.shape == Shape::Mesh ? s.meshes[size_t(p.index)].motion : p.shape == Shape::Curves ? s.curves[size_t(p.index)].motion : s.points[size_t(p.index)].motion) = std::move(motion);
  }
  std::map<std::string, std::pair<std::string, std::string>> members;  // Light group and asset by object.
  for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
    s.warn(r.str());
  }
  for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
    const std::string name = r.str();
    s.objectMatrices[name] = r.get<mat4>();
    const std::string group = r.str(), asset = r.str();
    members[name.substr(std::min<size_t>(2, name.size()))] = {group, asset};
  }
  s.extraPasses = r.get<uint32_t>();
  s.cryptomatte = r.get<int32_t>();
  s.cryptomatteDepth = r.get<int32_t>();
  const std::string worldGroup = r.str();
  s.aoDistance = r.get<float>();
  s.aoFactor = r.get<float>();
  s.aovs.resize(r.get<uint32_t>());
  for (auto &[name, color] : s.aovs) {
    name = r.str();
    color = r.get<uint8_t>() != 0;
  }
  s.lightGroups.resize(r.get<uint32_t>());
  for (std::string &g : s.lightGroups) g = r.str();
  for (uint32_t n = r.get<uint32_t>(); n > 0; n--) {
    const std::string name = r.str();
    MovieFrame &m = s.movies[{name, r.get<int32_t>()}];
    m.width = r.get<int32_t>();
    m.height = r.get<int32_t>();
    m.pixels = r.array<uint8_t>();
  }
  const auto groupIndex = [&](const std::string &g) {
    const auto it = std::find(s.lightGroups.begin(), s.lightGroups.end(), g);
    return g.empty() || it == s.lightGroups.end() ? -1 : int(it - s.lightGroups.begin());
  };
  s.worldLightGroup = groupIndex(worldGroup);
  for (Entry &e : entries) {
    e.o.lightGroup = groupIndex(members[e.o.name].first);
    e.o.asset = members[e.o.name].second;
  }
  for (Light &l : s.lights) l.lightGroup = groupIndex(members[l.name].first);
  s.vectors = (s.passes & (1 << 9)) && s.times > 1 && !(sc.sub("r").i("mode") & (1 << 14));

  ld.flows = findAquaflow(s);
  std::map<uint64_t, std::pair<Shape, int>> flowGeometry;
  for (Entry &e : entries) {
    Object &o = e.o;
    if (const AquaflowOutput *flow = e.ob ? ld.aquaflow(e.ob) : nullptr) {
      // Filled by an add-on, which does not run here.
      auto it = flowGeometry.find(e.ob.address());
      if (it == flowGeometry.end()) {
        const Shape shape = e.ob.i("type") == 28 ? Shape::Points : Shape::Mesh;
        int index = -1;
        if (!flow->file.empty() && shape == Shape::Points) {
          PointCloud p;
          if (ld.loadCached([&] { loadAquaflowPoints(*flow, p); }) && !p.positions.empty()) {
            index = int(s.points.size());
            s.points.push_back(std::move(p));
          }
        }
        else if (!flow->file.empty()) {
          Mesh m;
          if (ld.loadCached([&] { loadAquaflowMesh(*flow, m); }) && !m.tris.empty()) {
            index = int(s.meshes.size());
            s.meshes.push_back(std::move(m));
          }
        }
        it = flowGeometry.emplace(e.ob.address(), std::make_pair(shape, index)).first;
      }
      o.shape = it->second.first;
      o.mesh = it->second.second;
      if (o.mesh >= 0) s.objects.push_back(std::move(o));
      continue;
    }
    const Place &p = places[size_t(e.geometry)];
    if (p.volume) {
      const VolumeSource &source = volumes[size_t(e.geometry)];
      if (source.grids.empty()) continue;
      Volume v;
      v.name = o.name;
      v.matrix = o.matrix;
      v.material = o.slots[0];
      v.visibility = o.visibility;
      v.lightGroup = o.lightGroup;
      v.grids = source.grids;
      if (e.data.rfind("VO", 0) == 0 && e.ob && e.ob.ptr("data").sub("render").i("space") == 0) {
        v.densityScale = 1.0f / glm::length(mat3(o.matrix) * glm::normalize(vec3(1)));
      }
      if (placeVolume(v, source.clipping)) s.volumes.push_back(std::move(v));  // Otherwise it is empty, like a fire that is out.
      continue;
    }
    o.shape = p.shape;
    o.mesh = p.index;
    if (o.mesh >= 0) s.objects.push_back(std::move(o));
  }
  return s;
}

}  // namespace brw
