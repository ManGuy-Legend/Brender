// Curve widgets of the RGB, Vector and Float Curve nodes, sampled the way Blender and Cycles do it.
#pragma once
#include <vector>

#include "scene/Scene.h"

namespace brw {

struct CurveTable {
  static constexpr int SIZE = 257;
  std::vector<vec4> values;  // SIZE entries at equal distances from minX to maxX.
  float minX = 0, maxX = 1;
  bool extrapolate = false;
};

// `mapping` is a CurveMapping. The first `curves` channels are used (1 or 3), with `combined` the
// fourth curve is applied before them.
CurveTable bakeCurves(const Ref &mapping, int curves, bool combined);

}  // namespace brw
