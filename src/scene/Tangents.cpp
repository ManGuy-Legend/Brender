#include <array>
#include <cstdint>
using uint = unsigned int;
#define LIKELY(x) (x)
#define UNLIKELY(x) (x)
#include "mikktspace.hh"

#include "Scene.h"

namespace brw {

namespace {
struct Wrapper {
  Mesh &m;
  const std::vector<vec4> &uv;
  std::vector<vec4> &out;

  int GetNumFaces() { return int(m.tris.size()); }
  int GetNumVerticesOfFace(int) { return 3; }
  bool has_uv() const { return true; }
  mikk::float3 GetPosition(int f, int v)
  {
    const vec3 p = m.positions[m.tris[size_t(f)][v]];
    return mikk::float3(p.x, p.y, p.z);
  }
  mikk::float3 GetTexCoord(int f, int v)
  {
    const vec4 t = uv[size_t(f) * 3 + size_t(v)];
    return mikk::float3(t.x, t.y, 1.0f);
  }
  mikk::float3 GetNormal(int f, int v)
  {
    vec3 n = m.cornerNormals[size_t(f) * 3 + size_t(v)];
    if (!m.triSmooth[size_t(f)]) {
      const uvec3 t = m.tris[size_t(f)];
      n = glm::cross(m.positions[t.y] - m.positions[t.x], m.positions[t.z] - m.positions[t.x]);
      const float l = glm::length(n);
      n = l > 0 ? n / l : vec3(1, 0, 0);
    }
    return mikk::float3(n.x, n.y, n.z);
  }
  void SetTangentSpace(int f, int v, mikk::float3 T, bool orientation)
  {
    out[size_t(f) * 3 + size_t(v)] = vec4(T.x, T.y, T.z, orientation ? 1.0f : -1.0f);
  }
};
}  // namespace

void computeTangents(Mesh &mesh, const std::string &uv)
{
  const std::vector<vec4> *map = mesh.attribute(uv);
  if (!map || mesh.tangents.count(uv)) {
    return;
  }
  std::vector<vec4> out(mesh.tris.size() * 3, vec4(1, 0, 0, 1));
  Wrapper w{mesh, *map, out};
  mikk::Mikktspace<Wrapper>(w).genTangSpace();
  mesh.tangents[uv] = std::move(out);
}

}  // namespace brw
