// The Render Result: shows a picture with panning and zooming like Blender's Image Editor.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "BUI_kit.h"
#include "RenderJob.h"

namespace brw {

class Viewport {
 public:
  Viewport();
  BKNode *node() const { return node_; }
  void setPicture(std::shared_ptr<const Picture> p, bool preview);
  void setInfo(const std::string &text, bool error);
  void fit();
  void setZoom(float zoom);  // Screen pixels per image pixel, about the center.
  float zoom() const;
  std::function<void()> zoomChanged;

 private:
  int event(const BKCustomEvent &e);
  void draw(BuiRaster *r, const int rect[4]);
  void size(float &w, float &h) const;
  void zoomAt(float zoom, float x, float y);

  BKNode *node_;
  std::shared_ptr<const Picture> picture_;
  std::string info_;
  bool infoError_ = false;
  bool fit_ = true, preview_ = false;
  float zoom_ = 1, panX_ = 0, panY_ = 0;  // Pan: from the center of the view to the center of the image.
  int dragging_ = 0;
  float dragX_ = 0, dragY_ = 0;
};

}  // namespace brw
