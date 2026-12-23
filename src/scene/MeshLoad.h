#pragma once
#include "Scene.h"
namespace brw {
bool loadMesh(const Ref &me, Mesh &out, Scene &scene);
bool loadPoints(const Ref &pt, PointCloud &out, Scene &scene);
}
