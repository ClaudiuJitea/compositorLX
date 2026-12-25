#pragma once

#include "core/Document.h"

#include <QImage>
#include <QRectF>
#include <QString>
#include <array>
#include <optional>

// The Crop tool's Perspective choice (mac 2.0 PerspectiveCrop): four corners placed freely, and Apply takes what lies inside
// them to an upright rectangle, so a document, sign or painting photographed at an angle comes out square.
namespace compositor::PerspectiveCrop {
// Top-left, top-right, bottom-right, bottom-left, in document pixels.
using Corners = std::array<QPointF, 4>;

[[nodiscard]] Corners corners(const QRectF &rect);
[[nodiscard]] QRectF bounds(const Corners &corners);
// Corners a perspective can take upright: convex, and wound the way they're listed, so the result isn't mirrored.
[[nodiscard]] bool isUpright(const Corners &corners);
// The upright size: the mean of each pair of opposite sides, in whole pixels. Nothing for a shape that can't be cropped to.
[[nodiscard]] std::optional<QSize> size(const Corners &corners);
// `document` as cropped, every layer resampled through the same perspective: live text and shapes become plain pixels, and
// layers without pixels cover the new canvas. Nothing, and why in `error`, when it can't be done.
[[nodiscard]] std::optional<Document> crop(const Document &document, const Corners &corners, QString *error = nullptr);
} // namespace compositor::PerspectiveCrop
