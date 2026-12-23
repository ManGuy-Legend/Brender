// Compiles Blender shader node trees to Slang functions.
#pragma once
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "scene/Scene.h"

namespace brw {

enum MatFlags : uint32_t { MAT_TRANSPARENT = 1, MAT_EMISSIVE = 2, MAT_BUMP_CORRECTION = 4, MAT_SHADE_ALPHA = 8, MAT_VOLUME_VARIES = 16, MAT_DISPLACES = 32 };

struct ImageRequest {
  Ref image, iuser;
  bool closest = false;
  bool alphaUsed = false;  // The alpha output is used, so color is kept unassociated.
  std::vector<vec4> pixels;  // Made by a node instead of `image`.
  int width = 0, height = 0;
};

struct ImageResult {
  int texture = -1;
  uint32_t mode = 0;       // See texImage() in nodes.slang.
  bool opaque = false;     // Alpha is one everywhere.
  bool sampledClosest = false;
  std::vector<ivec2> tiles;  // UDIM: number and texture of each tile.
};

// Which optional lobes the generated materials use.
struct Features {
  bool aniso = false, glass = false, coat = false, sheen = false, sss = false, translucent = false,
       orenNayar = false, alpha = false, alphaShading = false, extra = false, thinFilm = false, conductor = false,
       dispersion = false, holdout = false, portal = false, burley = false, phases = false, tiles = false;
};

struct CompiledMaterial {
  int shader = 0;
  int volumeShader = -1;
  uint32_t paramBase = 0;
  uint32_t flags = 0;
  bool displaces = false;               // Moves vertices, see csDisplace in pathtrace.slang.
  bool volumeVaries = false;            // The volume shader depends on the position.
  std::vector<std::string> attributes;  // Surface attributes read by the material.
  vec3 emissionEstimate{0};             // Emission as guessed by Cycles for its light tree.
};

class NodeCompiler {
 public:
  NodeCompiler(Scene &scene, std::function<ImageResult(const ImageRequest &)> loadImage)
      : scene_(scene), loadImage_(std::move(loadImage))
  {
  }

  CompiledMaterial compileMaterial(const Material &material);
  // Returns whether the light depends on the direction.
  bool compileWorld(const Ref &tree, vec3 color);
  CompiledMaterial compileWorldVolume(const Ref &tree);
  CompiledMaterial compileLight(const Ref &tree, const std::string &name);
  // Groups identical programs and returns all generated code. Call once, after compiling.
  std::string finish(std::vector<CompiledMaterial> &materials);

  Features features;
  std::vector<float> params;
  std::vector<vec4> ramps;
  std::vector<std::string> surfaceAttributes, volumeAttributes;
  bool radialTiling = false;
  std::set<std::string> renderUvs;  // Active UV maps of the meshes using the current material.
  bool isRenderUv(const std::string &uv) const { return uv.empty() || renderUvs.empty() || (renderUvs.size() == 1 && renderUvs.count(uv)); }

 private:
  struct Program {
    std::string code;
    std::vector<float> params;
    std::set<size_t> animated;  // Parameters that change between frames.
    int group = -1;
  };
  friend struct TreeCompiler;
  CompiledMaterial volumeOf(const Ref &tree, const Ref &outNode, const std::string &name, int passIndex, bool world);
  Scene &scene_;
  std::function<ImageResult(const ImageRequest &)> loadImage_;
  std::vector<Program> surface_, volume_;
  Program world_;
};

}  // namespace brw
