// The top level of Cycles' light tree. This renderer picks lights in its own way; the tree is only
// needed to know how often Cycles would have picked a lamp, see lampShare() in shaders/trace.slang.
#pragma once
#include <vector>

#include "scene/Scene.h"

namespace brw {

// Matches TreeNode in shaders/common.slang.
struct GTreeNode {
  vec3 bmin; float energy;
  vec3 bmax; float cosO;   // Spread of the axes.
  vec3 axis; float cosOE;  // Spread of all emission, -2 when it goes everywhere.
  uint32_t kind;           // 0 inner node, 1 leaf, 2 mesh, 3 lamp, 4 leaf of suns.
  uint32_t a, b;           // Children, first emitter and count, or lamp index.
  float cosEO;             // Emission minus axes, 2 when the axes spread further.
};

// Emission of a material as guessed by Cycles.
struct TreeMaterial {
  float energy = 0;  // Per area, averaged over the channels.
  int sampling = 0;  // 0 none, 2 front, 3 back, 4 both sides.
};

// Starts with one entry per lamp: node index in a, path from the root in b (lowest bit first, set for
// the right child), kind 1 when the lamp is part of the tree, energy: its own, cosO: importance of all
// other lights around the lamp, for a quick guess of its probability. The root follows.
// lampIndex maps scene lights to lamps of the renderer, -1 for skipped ones.
std::vector<GTreeNode> buildLightTree(const Scene &scene, const std::vector<TreeMaterial> &materials, const std::vector<int> &lampIndex, uint32_t lamps);

}  // namespace brw
