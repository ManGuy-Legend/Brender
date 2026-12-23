// Liquid baked by the Aquaflow Fluids add-on. A .blend file holds empty output objects, the add-on
// fills them from its cache on every frame change. This does the same without the add-on.
#pragma once
#include <map>

#include "Scene.h"

namespace brw {

struct AquaflowOutput {
  Ref settings;        // Settings of the domain.
  std::string domain;  // Name of the domain object.
  std::string file;    // Baked frame to show, empty when nothing is baked yet at this frame.
  bool baked = false;  // The cache has frames.
};

// Output objects of all liquid domains by address.
std::map<uint64_t, AquaflowOutput> findAquaflow(const Scene &scene);

// Both throw std::runtime_error when the file is damaged.
void loadAquaflowMesh(const AquaflowOutput &o, Mesh &out);
void loadAquaflowPoints(const AquaflowOutput &o, PointCloud &out);

}  // namespace brw
