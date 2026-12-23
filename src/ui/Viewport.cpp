#include "Viewport.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace brw {

Viewport::Viewport() : node_(BK_node_new("custom"))
{
  BKCustomClass c{};
  c.event = [](void *data, BKNode *, const BKCustomEvent *e) { return static_cast<Viewport *>(data)->event(*e); };
  c.draw = [](void *data, BKNode *, BuiRaster *r, const int *rect) { static_cast<Viewport *>(data)->draw(r, rect); };
  BK_custom_set(node_, &c, this);
}

void Viewport::size(float &w, float &h) const
{
  int r[4];
  BK_node_rect(node_, r);
  w = float(r[2]);
  h = float(r[3]);
}

float Viewport::zoom() const
{
  if (!fit_ || !picture_) {
    return zoom_;
  }
  float w, h;
  size(w, h);
  const float margin = 16 * BK_scale(), top = 26 * BK_scale();
  return std::clamp(std::min((w - margin) / float(picture_->width), (h - margin - 2 * top) / float(picture_->height)), 0.02f, preview_ ? 8.0f : BK_scale());
}

void Viewport::setPicture(std::shared_ptr<const Picture> p, bool preview)
{
  if (p == picture_ && preview_ == preview) {
    return;
  }
  const bool resized = !p || !picture_ || p->width != picture_->width || p->height != picture_->height;
  preview_ = preview;
  picture_ = std::move(p);
  if (resized) {
    fit();
  }
  BK_node_invalidate(node_);
}

void Viewport::setInfo(const std::string &text, bool error)
{
  if (text != info_ || error != infoError_) {
    info_ = text;
    infoError_ = error;
    BK_node_invalidate(node_);
  }
}

void Viewport::fit()
{
  fit_ = true;
  panX_ = panY_ = 0;
  BK_node_invalidate(node_);
  if (zoomChanged) {
    zoomChanged();
  }
}

void Viewport::setZoom(float z)
{
  float w, h;
  size(w, h);
  zoomAt(z, w / 2, h / 2);
}

void Viewport::zoomAt(float z, float x, float y)
{
  if (!picture_) {
    return;
  }
  float w, h;
  size(w, h);
  const float old = zoom();
  z = std::clamp(z, 0.02f, 64.0f);
  const float dx = x - w / 2 - panX_, dy = y - h / 2 - panY_;
  panX_ += dx - dx * z / old;
  panY_ += dy - dy * z / old;
  zoom_ = z;
  fit_ = false;
  BK_node_invalidate(node_);
  if (zoomChanged) {
    zoomChanged();
  }
}

int Viewport::event(const BKCustomEvent &e)
{
  switch (e.type) {
    case BK_CUSTOM_WHEEL:
      zoomAt(zoom() * std::pow(1.2f, e.wheel_y), e.x, e.y);
      return 1;
    case BK_CUSTOM_MAGNIFY:
      zoomAt(zoom() * (1 + e.magnify), e.x, e.y);
      return 1;
    case BK_CUSTOM_PRESS:
      if (e.button != 3 && picture_) {
        dragging_ = e.button;
        dragX_ = e.x;
        dragY_ = e.y;
      }
      return 1;
    case BK_CUSTOM_RELEASE:
      if (e.button == dragging_) {
        dragging_ = 0;
      }
      return 1;
    case BK_CUSTOM_MOTION:
      if (dragging_ && (e.x != dragX_ || e.y != dragY_)) {
        zoom_ = zoom();
        fit_ = false;
        panX_ += e.x - dragX_;
        panY_ += e.y - dragY_;
        dragX_ = e.x;
        dragY_ = e.y;
        BK_node_invalidate(node_);
      }
      return 1;
    case BK_CUSTOM_KEY:
      if (!strcmp(e.keysym, "Home")) {
        fit();
        return 1;
      }
      if (!strcmp(e.text, "1")) {
        setZoom(1);
        return 1;
      }
      return 0;
  }
  return 0;
}

void Viewport::draw(BuiRaster *r, const int rect[4])
{
  const float x = float(rect[0]), y = float(rect[1]), w = float(rect[2]), h = float(rect[3]);
  const float back[4] = {0.188f, 0.188f, 0.188f, 1};  // space_image.space.back of Blender's dark theme.
  BUI_raster_fill_rect(r, x, y, w, h, back);
  if (picture_) {
    const float z = zoom();
    const float iw = float(picture_->width) * z, ih = float(picture_->height) * z;
    BuiPixmap img{};
    img.px = picture_->pixels.data();
    img.w = picture_->width;
    img.h = picture_->height;
    img.key = picture_->key;
    BUI_raster_image(r, std::round(x + w / 2 + panX_ - iw / 2), std::round(y + h / 2 + panY_ - ih / 2), std::round(iw), std::round(ih), &img, nullptr, 1, z >= 2 ? BUI_IMAGE_NEAREST : 0);
  }
  if (!info_.empty()) {
    const float s = BK_scale();
    const float strip[4] = {0, 0, 0, 0.5f};
    BUI_raster_fill_rect(r, x, y, w, 22 * s, strip);
    BKWidgetDraw d{};
    d.kind = BK_WIDGET_LABEL;
    d.corners = BK_CORNERS_ALL;
    d.rect[0] = d.text_rect[0] = x + 8 * s;
    d.rect[1] = d.text_rect[1] = y + 1 * s;
    d.rect[2] = d.text_rect[2] = w - 16 * s;
    d.rect[3] = d.text_rect[3] = 20 * s;
    const float white[4] = {1, 1, 1, 1}, red[4] = {1, 0.45f, 0.4f, 1};
    memcpy(d.color, infoError_ ? red : white, sizeof(d.color));
    d.text = info_.c_str();
    BK_draw_widget(r, &d);
  }
}

}  // namespace brw
