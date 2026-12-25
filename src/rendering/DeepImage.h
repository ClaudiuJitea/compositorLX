#pragma once
#include <QImage>
#include <functional>

namespace compositor::DeepImage
{
bool isDeep(const QImage &image);
bool isHDR(const QImage &image);
QImage canonical(const QImage &image);
QImage floating(const QImage &image);
QImage dithered(const QImage &image);
// `op` on an HDR image's 16-bit pixels, its light past white scaled in and put back after (mac DeepLayer.normalizing).
QImage normalizing(const QImage &image, const std::function<QImage(const QImage &)> &operation);
QImage through(const QImage &image, const std::function<QImage(const QImage &)> &operation,
               bool mixes = false);
QImage lookup(const QImage &image, const std::function<QImage(const QImage &)> &operation);
QImage takePainted(const QImage &deep, const QImage &painted, const QImage &base);
QImage gaussianBlur(const QImage &image, double radius);
// `carryEdges`: past the picture its edge pixels carry on, instead of nothing.
// `origin`: the document position of the image's first pixel, which the streak's steps are counted from.
QImage motionBlur(const QImage &image, double angle, double distance, bool carryEdges = false, QPoint origin = {});
} // namespace compositor::DeepImage
