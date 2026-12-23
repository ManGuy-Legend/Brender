#pragma warning(push, 0)
#include <openvdb/openvdb.h>
#include <openvdb/tools/Dense.h>
#include <openvdb/tools/GridTransformer.h>
#pragma warning(pop)
#include <algorithm>
#include <climits>
#include <cmath>

#include "Scene.h"

namespace brw {

// Copies a grid of floats or vectors, `n` values per voxel.
template<typename GridT, int n> static void copyGrid(const openvdb::GridBase::Ptr &base, std::vector<float> &to, const openvdb::CoordBBox &box)
{
  const auto grid = openvdb::gridPtrCast<GridT>(base);
  using Value = std::conditional_t<n == 1, float, openvdb::Vec3f>;
  static_assert(sizeof(Value) == sizeof(float) * n);
  openvdb::tools::Dense<Value, openvdb::tools::LayoutXYZ> dense(box, reinterpret_cast<Value *>(to.data()));
  openvdb::tools::copyToDense(*grid, dense);
}

std::vector<VolumeGrid> loadVdb(const std::string &path, std::string &error)
{
  std::vector<VolumeGrid> out;
  try {
    openvdb::initialize();
    openvdb::io::File file(path);
    file.open();
    const openvdb::GridPtrVecPtr grids = file.getGrids();
    file.close();
    for (const openvdb::GridBase::Ptr &b : *grids) {
      const bool isFloat = b->isType<openvdb::FloatGrid>(), isDouble = b->isType<openvdb::DoubleGrid>(), isVector = b->isType<openvdb::Vec3SGrid>();
      if (!isFloat && !isDouble && !isVector) {
        continue;
      }
      openvdb::CoordBBox box = b->evalActiveVoxelBoundingBox();
      if (box.empty()) {
        continue;
      }
      // One voxel of padding so trilinear filtering fades to the background value.
      box.expand(1);
      VolumeGrid g;
      g.name = b->getName();
      g.channels = isVector ? 3 : 1;
      const openvdb::Coord d = box.dim();
      g.size = ivec3(d.x(), d.y(), d.z());
      if (double(d.x()) * d.y() * d.z() * g.channels > 1.5e9) {
        error = "grid too large";
        continue;
      }
      std::vector<float> data(size_t(d.x()) * size_t(d.y()) * size_t(d.z()) * size_t(g.channels), 0.0f);
      if (isFloat) copyGrid<openvdb::FloatGrid, 1>(b, data, box);
      else if (isDouble) copyGrid<openvdb::DoubleGrid, 1>(b, data, box);
      else copyGrid<openvdb::Vec3SGrid, 3>(b, data, box);
      g.data = std::make_shared<const std::vector<float>>(std::move(data));
      const openvdb::math::Mat4d m = b->transform().baseMap()->getAffineMap()->getMat4();
      mat4 im;
      for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
          im[r][c] = float(m(r, c));  // OpenVDB uses row vectors.
        }
      }
      mat4 shift(1);
      shift[3] = vec4(float(box.min().x()), float(box.min().y()), float(box.min().z()), 1);
      g.indexToWorld = im * shift;
      out.push_back(std::move(g));
    }
    if (out.empty() && error.empty()) {
      error = "empty";
    }
  }
  catch (const std::exception &e) {
    error = e.what();
    out.clear();
  }
  return out;
}

bool placeVolume(Volume &v, float clipping)
{
  v.boundsMin = vec3(1e30f);
  v.boundsMax = vec3(-1e30f);
  for (VolumeGrid &g : v.grids) {
    g.indexToWorld = v.matrix * g.indexToWorld;
    // World bounds of voxels above the clipping value, grown by the filter radius.
    ivec3 lo(INT_MAX), hi(INT_MIN);
    const float *p = g.data->data();
    for (int z = 0; z < g.size.z; z++) {
      for (int y = 0; y < g.size.y; y++) {
        for (int x = 0; x < g.size.x; x++, p += g.channels) {
          bool filled = false;
          for (int c = 0; c < std::min(g.channels, 3); c++) filled |= g.channels == 1 ? p[c] > clipping : std::abs(p[c]) > clipping;
          if (filled) {
            lo = glm::min(lo, ivec3(x, y, z));
            hi = glm::max(hi, ivec3(x, y, z));
          }
        }
      }
    }
    if (lo.x > hi.x) {
      continue;
    }
    for (int c = 0; c < 8; c++) {
      const vec3 q((c & 1) ? hi.x + 1.0f : lo.x - 1.0f, (c & 2) ? hi.y + 1.0f : lo.y - 1.0f, (c & 4) ? hi.z + 1.0f : lo.z - 1.0f);
      const vec3 w = vec3(g.indexToWorld * vec4(q, 1));
      v.boundsMin = glm::min(v.boundsMin, w);
      v.boundsMax = glm::max(v.boundsMax, w);
    }
  }
  return v.boundsMin.x <= v.boundsMax.x;
}

}  // namespace brw
