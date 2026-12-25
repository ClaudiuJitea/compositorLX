#pragma once
#include <QImage>
#include <QPointF>

namespace compositor {
// Filter › Pixelate (mac c3b8e51 Pixelate.swift): the picture in square blocks, each the average of the pixels it covers, as
// for hiding a face or a number plate. The blocks sit on the canvas's grid, so the same size lines up across layers.
namespace Pixelate {
// A block's side, in canvas pixels.
inline constexpr double minimumSize = 2, maximumSize = 500, defaultSize = 16;
// `image` in blocks `cell` of its pixels across, the grid starting at `origin` in its pixels. A pixel joins the block its
// center falls in; blocks cut by the image's edge average what is inside.
[[nodiscard]] QImage apply(const QImage &image, double cell, const QPointF &origin);
}
} // namespace compositor
