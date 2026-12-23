// Temporal denoising: what a denoiser gets wrong differs from frame to frame, so earlier frames help to even it out.
#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "Geometry.h"
#include "Renderer.h"

namespace brw {

// Turns points in the world into pixels and their depth.
struct Projection {
  mat4 camera{1.0f};       // Without scale.
  vec2 size{1}, shift{0};  // Half of the image plane at distance 1, or of the view when orthographic.
  int type = 0;
  vec2 pixels{1};
  vec3 operator()(const vec3 &p, bool direction = false) const;
};

class FrameHistory {
 public:
  // Finds out what each pixel sees and where that was in the frame before. `hits` holds two values for each, see csHits.
  void look(const Scene &scene, const SceneGeometry &geometry, const Projection &projection, const std::vector<vec4> &hits);
  // Evens out the denoised image of that frame with the ones before, where they show the same thing in the same light.
  // `noisy` is the image before it was denoised, `noise` the expected error of each of its pixels and the share of its
  // light that comes from rough surfaces seen directly. The result is kept for the next frame.
  void stabilize(const std::vector<vec4> &noisy, const std::vector<vec4> &noise, RenderResult &r);

 private:
  struct Shape {
    uint64_t topology = 0;
    std::vector<vec3> positions;
  };
  struct Item {
    mat4 matrix;
    int shape;
  };
  // What a pixel sees, and where that was in the frame before.
  struct Pixel {
    uint32_t object = 0;     // A number made from the name, 0 for the background.
    float depth = 0;
    vec2 before{0};
    float depthBefore = 0;
    bool known = false;
  };
  void keep(const Scene &scene, const Projection &projection);

  std::vector<Pixel> now_;      // The frame that is worked on.
  std::vector<Pixel> pixels_;   // The one before.
  std::vector<vec4> light_;     // Its light without the color of surfaces, and how many frames went into that.
  int width_ = 0, height_ = 0;  // Of these, 0 before the first frame.

  Projection projection_;
  int frame_ = 0, nowFrame_ = 0;
  std::vector<Shape> shapes_[3];  // Meshes, points and curves of the scene.
  std::unordered_map<std::string, std::vector<Item>> objects_;  // By name. Instances share one and keep their order.
};

}  // namespace brw
