// Prints the evaluated scene, for checking the loader against Blender.
#include <climits>
#include <cstdio>
#include "Scene.h"
using namespace brw;
int main(int argc, char **argv)
{
  try {
    const Scene s = loadScene(argv[1], argc > 2 ? atoi(argv[2]) : INT_MIN);
    const Settings &o = s.settings;
    printf("frame %d  %dx%d  spp %d  bounces %d/%d/%d/%d/%d t%d  clamp %g  filter %d %g  view %s look %s\n", s.frame, o.width, o.height, o.samples, o.maxBounces, o.diffuseBounces, o.glossyBounces, o.transmissionBounces, o.volumeBounces, o.transparentBounces, o.clampIndirect, o.filterType, o.filterWidth, o.viewTransform.c_str(), o.look.c_str());
    printf("camera"); for (int r = 0; r < 3; r++) printf(" [%.4f %.4f %.4f %.4f]", s.camera.matrix[0][r], s.camera.matrix[1][r], s.camera.matrix[2][r], s.camera.matrix[3][r]); printf(" lens %g fit %d\n", s.camera.lens, s.camera.sensorFit);
    size_t tris = 0;
    for (const Object &ob : s.objects) {
      if (ob.shape != Shape::Mesh) {
        const bool points = ob.shape == Shape::Points;
        const std::vector<vec3> &p = points ? s.points[size_t(ob.mesh)].positions : s.curves[size_t(ob.mesh)].positions;
        printf("%-24s %s %zu points, at %.3f %.3f %.3f mat %s\n", ob.name.c_str(), points ? "points" : "curves", p.size(), ob.matrix[3].x, ob.matrix[3].y, ob.matrix[3].z, s.materials[size_t(ob.slots[0])].name.c_str());
        continue;
      }
      const Mesh &m = s.meshes[size_t(ob.mesh)];
      tris += m.tris.size();
      double dev = 0; vec3 c(0);
      for (size_t t = 0; t < m.tris.size(); t++) {
        const vec3 a = m.positions[m.tris[t].x], n = glm::cross(m.positions[m.tris[t].y] - a, m.positions[m.tris[t].z] - a);
        c += vec3(ob.matrix * vec4(a, 1));
        if (glm::length(n) > 0) for (int k = 0; k < 3; k++) dev = std::max(dev, 1.0 - glm::dot(glm::normalize(n), m.cornerNormals[t * 3 + size_t(k)]));
      }
      c /= float(m.tris.size());
      printf("%-24s v%zu t%zu slots%zu vis%u uv=%s normaldev=%.2g center %.2f %.2f %.2f mat %s\n", ob.name.c_str(), m.positions.size(), m.tris.size(), ob.slots.size(), ob.visibility, m.renderUv.c_str(), dev, c.x, c.y, c.z, s.materials[size_t(ob.slots[0])].name.c_str());
    }
    printf("%zu objects %zu triangles %zu materials\n", s.objects.size(), tris, s.materials.size());
    for (const Light &l : s.lights) printf("light %-10s type %d pos %.3f %.3f %.3f strength %.2f %.2f %.2f radius %g soft %d vis %u\n", l.name.c_str(), l.type, l.matrix[3].x, l.matrix[3].y, l.matrix[3].z, l.strength.x, l.strength.y, l.strength.z, l.radius, l.softFalloff, l.visibility);
    for (const Volume &v : s.volumes) {
      printf("volume %s density scale %g bounds %.3f %.3f %.3f .. %.3f %.3f %.3f mat %s\n", v.name.c_str(), v.densityScale, v.boundsMin.x, v.boundsMin.y, v.boundsMin.z, v.boundsMax.x, v.boundsMax.y, v.boundsMax.z, s.materials[size_t(v.material)].name.c_str());
      for (const VolumeGrid &g : v.grids) { float mx = 0; for (float x : *g.data) mx = std::max(mx, x); printf("   %s %dx%dx%d voxel %.4f max %g\n", g.name.c_str(), g.size.x, g.size.y, g.size.z, glm::length(vec3(g.indexToWorld[0])), mx); }
    }
    for (const auto &w : s.warnings) printf("warning: %s\n", w.c_str());
  }
  catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
}
