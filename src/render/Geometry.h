// Turns the objects of a scene into primitives and acceleration structure inputs, independent of the device.
#pragma once
#include <functional>
#include <vector>

#include "scene/Scene.h"

namespace brw {

// Primitive flags in GTri::mat, above the material index.
enum PrimFlags : uint32_t {
  PRIM_SMOOTH = 0x10000,
  PRIM_LOCAL = 0x20000,   // Stored in object space.
  PRIM_SPHERE = 0x40000,  // Center p0 and radius e1.x.
  PRIM_CURVE = 0x80000,   // Piece of a curve: start p0, axis e1, radii at both ends e2.xy.
};
enum ObjectFlags : uint32_t { OBJ_HOLDOUT = 1, OBJ_SHADOW_CATCHER = 2 };

// Matching shaders/common.slang.
struct GTri {
  vec3 p0; uint32_t mat;
  vec3 e1; uint32_t obj;
  vec3 e2; uint32_t light;
  vec2 uv[3];
  uint32_t n[3], t[3];
};
struct GObject {
  vec4 toWorld[3], toObject[3];
  float random, passIndex; uint32_t flags; int32_t particle;  // Index into the extra values, -1 for none.
  vec4 color;
  vec3 generated; uint32_t values;                            // First extra value of object attributes.
  vec2 uv; uint32_t receiverSet, blockerSet;
  uint32_t lightSets[2], shadowSets[2];
  float cryptoObject, cryptoAsset; uint32_t lightGroup, pad;
};
struct GInstance { uint32_t base0, base1, obj, pad; };
static_assert(sizeof(GTri) == 96 && sizeof(GObject) == 192);

// Input of a bottom level acceleration structure: opaque primitives, then the ones with transparency.
struct BlasInput {
  uint32_t first[2] = {}, count[2] = {};
  bool boxes = false;
  bool deforms = false;
};
struct TlasInstance {
  uint32_t blas = 0;
  int object = -1;  // Its transform is used, or none for geometry in world space.
  uint32_t mask = 0;
};

float cryptomatteId(const std::string &name);

class SceneGeometry {
 public:
  // `material` maps materials of the scene to compiled ones, `transparent` and `emissive` tell what those do.
  struct Input {
    const std::vector<int> *materialMap;
    std::vector<uint8_t> transparent, emissive;
    const std::vector<std::string> *attributes;  // Read by materials.
  };
  void build(Scene &scene, const Input &in);
  // Moves everything to a time from 0 to 1 while the shutter is open. Returns false if nothing moves.
  bool moveTo(float time);

  // The points of the mesh, curve or point cloud that a place on a primitive lies between.
  struct Place { uint32_t point[3]; float weight[3]; };
  Place locate(uint32_t primitive, vec2 bary) const;

  // Moves the vertices of the meshes by three offsets in object space per primitive, whose w is 1 where there are any.
  // The scene must be built again afterwards.
  void displace(const std::vector<vec4> &offsets);

  std::vector<GTri> tris;
  std::vector<float> vertices;      // Nine per primitive: the corners of triangles. Boxes only use six and follow each other closely.
  std::vector<vec4> attributes;     // Three per primitive for every name.
  std::vector<GObject> objects;
  std::vector<vec4> extra;          // Object attributes and particles.
  std::vector<BlasInput> blas;
  std::vector<TlasInstance> tlas;
  std::vector<GInstance> instances; // Same order as `tlas`.
  bool hasSpheres = false, hasCurves = false, hasLocal = false, hasHoldout = false, hasShadowCatcher = false, hasLightLinking = false;
  bool moves = false;

 private:
  struct Part {
    uint32_t object = 0, first = 0;
    std::vector<uint32_t> index;  // Triangles of the mesh.
    bool local = false;
  };
  struct Segment { uint32_t curve, point; float t0, t1; };
  void fillTriangles(const Part &p);
  void fillSpheres(const Part &p);
  void fillCurves(const Part &p, const std::vector<Segment> &segments);
  void setTransform(size_t object, const mat4 &m);
  const std::vector<vec3> &positions(const Object &o, std::vector<vec3> &buffer) const;

  Scene *scene_ = nullptr;
  Input in_;
  std::vector<Part> parts_;
  std::vector<std::vector<Segment>> segments_;  // For parts made of curves.
  float time_ = 0.5f;
};

uint32_t octEncode(vec3 v);
mat4 interpolateMatrix(const std::vector<mat4> &steps, float time);

}  // namespace brw
