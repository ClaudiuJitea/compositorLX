#include "core/PerspectiveCrop.h"

#include "BrushPixels.h"
#include "core/DocumentLimits.h"
#include "rendering/DeepImage.h"
#include "rendering/LayerRenderer.h"

#include <QColorSpace>
#include <QCoreApplication>
#include <QPainter>
#include <QTransform>
#include <algorithm>
#include <cmath>

namespace compositor::PerspectiveCrop {
namespace {
QString message(const char *text) { return QCoreApplication::translate("PerspectiveCrop", text); }

// The transparent pixels around `image` left off.
QRect visibleBounds(const QImage &image)
{
    const QImage flat = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    size_t edges[4] = {};
    brush_alpha_bounds(flat.constBits(), size_t(flat.width()), size_t(flat.height()), size_t(flat.bytesPerLine()), edges);
    return edges[2] <= edges[0] || edges[3] <= edges[1] ? image.rect() : QRect(int(edges[0]), int(edges[1]), int(edges[2] - edges[0]), int(edges[3] - edges[1]));
}

// `picture`, placed at `transform`, drawn over `bounds` of the document.
QImage drawnOver(const QImage &picture, const LayerTransform &transform, const QRectF &bounds, QImage::Format format, int background)
{
    QImage raster(int(bounds.width()), int(bounds.height()), format);
    if (raster.isNull()) return raster;
    raster.fill(background);
    QPainter painter(&raster);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, transform.sampling != Sampling::Nearest);
    painter.translate(-bounds.topLeft());
    painter.setTransform(LayerRenderer::pixelToDocument(transform, picture.size()), true);
    painter.drawImage(QPointF(), picture);
    return raster;
}

// What lies inside the corners of `raster`, sampled back from each pixel of the upright image: it holds even when the
// shape's vanishing point falls inside the picture, where drawing the picture forward would not.
template <typename Channel>
void sample(const QImage &raster, QImage &upright, const QTransform &map, int channels)
{
    const uchar *from = raster.constBits();
    const qsizetype stride = raster.bytesPerLine(), outStride = upright.bytesPerLine();
    uchar *into = upright.bits();
    const int lastX = raster.width() - 1, lastY = raster.height() - 1, width = upright.width(), height = upright.height();
    #pragma omp parallel for schedule(static)
    for (int y = 0; y < height; ++y) {
        auto *out = reinterpret_cast<Channel *>(into + y * outStride);
        for (int x = 0; x < width; ++x) {
            const QPointF p = map.map(QPointF((x + 0.5) / width, (y + 0.5) / height));
            const double px = std::clamp(p.x() - 0.5, 0.0, double(lastX)), py = std::clamp(p.y() - 0.5, 0.0, double(lastY));
            const int left = int(px), top = int(py), right = std::min(left + 1, lastX), bottom = std::min(top + 1, lastY);
            const float s = float(px - left), t = float(py - top);
            const auto *above = reinterpret_cast<const Channel *>(from + top * stride), *below = reinterpret_cast<const Channel *>(from + bottom * stride);
            for (int c = 0; c < channels; ++c) {
                const float a = float(above[left * channels + c]) * (1 - s) + float(above[right * channels + c]) * s;
                const float b = float(below[left * channels + c]) * (1 - s) + float(below[right * channels + c]) * s;
                const float value = a * (1 - t) + b * t;
                if constexpr (std::is_integral_v<Channel>) *out++ = Channel(value + 0.5f); else *out++ = Channel(value);
            }
        }
    }
}

QImage upright(const QImage &raster, const QRectF &bounds, const Corners &corners, const QSize &size)
{
    QPolygonF shape;
    for (const QPointF &corner : corners) shape << corner - bounds.topLeft();
    QTransform map;
    QImage result(size, raster.format());
    if (raster.isNull() || result.isNull() || !QTransform::squareToQuad(shape, map)) return {};
    if (raster.format() == QImage::Format_Grayscale8) sample<uchar>(raster, result, map, 1);
    else if (raster.format() == QImage::Format_RGBA16FPx4_Premultiplied) sample<qfloat16>(raster, result, map, 4);
    else if (raster.format() == QImage::Format_RGBA64_Premultiplied) sample<quint16>(raster, result, map, 4);
    else sample<uchar>(raster, result, map, 4);
    result.setColorSpace(raster.colorSpace());
    return result;
}

// What a mask placed apart from its layer shows past its own pixels: the tone most of its edge has.
int maskBackground(const QImage &mask)
{
    qint64 total = 0, count = 0;
    for (int y = 0; y < mask.height(); ++y) {
        const uchar *row = mask.constScanLine(y);
        const int step = y == 0 || y + 1 == mask.height() ? 1 : std::max(1, mask.width() - 1);
        for (int x = 0; x < mask.width(); x += step) { total += row[x]; ++count; }
    }
    return count && total * 2 >= count * 255 ? 255 : 0;
}
} // namespace

Corners corners(const QRectF &rect) { return {rect.topLeft(), rect.topRight(), rect.bottomRight(), rect.bottomLeft()}; }

QRectF bounds(const Corners &corners)
{
    const auto [left, right] = std::minmax({corners[0].x(), corners[1].x(), corners[2].x(), corners[3].x()});
    const auto [top, bottom] = std::minmax({corners[0].y(), corners[1].y(), corners[2].y(), corners[3].y()});
    return {QPointF(left, top), QPointF(right, bottom)};
}

bool isUpright(const Corners &corners)
{
    for (size_t i = 0; i < 4; ++i) {
        const QPointF a = corners[i], b = corners[(i + 1) % 4], c = corners[(i + 2) % 4];
        const double cross = (b.x() - a.x()) * (c.y() - b.y()) - (b.y() - a.y()) * (c.x() - b.x());
        if (!std::isfinite(cross) || cross <= 0.01) return false;
    }
    return true;
}

std::optional<QSize> size(const Corners &corners)
{
    if (!isUpright(corners)) return std::nullopt;
    const auto length = [](const QPointF &a, const QPointF &b) { return std::hypot(b.x() - a.x(), b.y() - a.y()); };
    const double width = std::round((length(corners[0], corners[1]) + length(corners[3], corners[2])) / 2);
    const double height = std::round((length(corners[0], corners[3]) + length(corners[1], corners[2])) / 2);
    if (width < 1 || height < 1 || width > DocumentLimits::maxSide || height > DocumentLimits::maxSide
        || width * height > double(DocumentLimits::maxSurfacePixels)) return std::nullopt;
    return QSize(int(width), int(height));
}

std::optional<Document> crop(const Document &document, const Corners &corners, QString *error)
{
    const auto refuse = [error](const QString &why) { if (error) *error = why; return std::nullopt; };
    const std::optional<QSize> size = PerspectiveCrop::size(corners);
    if (!size) return refuse(message("This shape can’t be cropped to."));
    if (std::any_of(document.layers.cbegin(), document.layers.cend(), [](const Layer &layer) { return layer.gif.has_value(); }))
        return refuse(message("Perspective Crop can’t resample an animated GIF layer. Crop it with the frame instead."));
    const QString tooLarge = message("This project would exceed the supported canvas size or pixel budget.");
    // Only what lies inside the corners survives, so each layer is drawn over their bounds and no further.
    const QRectF exact = PerspectiveCrop::bounds(corners);
    const QRectF bounds(QPointF(std::floor(exact.left()), std::floor(exact.top())), QPointF(std::ceil(exact.right()), std::ceil(exact.bottom())));
    if (bounds.width() > DocumentLimits::maxSide || bounds.height() > DocumentLimits::maxSide
        || bounds.width() * bounds.height() > double(DocumentLimits::maxSurfacePixels)) return refuse(tooLarge);
    LayerTransform canvas;
    canvas.size = *size;
    Document result = document;
    result.canvasSize = *size;
    result.guides.clear();
    result.selection.reset();
    qint64 used = 0, usedByMasks = 0;
    for (Layer &layer : result.layers) {
        const LayerTransform old = layer.transform;
        layer.transform = canvas;
        layer.transform.sampling = old.sampling;
        QRect visible(QPoint(), *size);
        if (!layer.image.isNull()) {
            const QImage source = DeepImage::canonical(layer.image);
            QImage image = upright(drawnOver(source, old, bounds, source.format(), 0), bounds, corners, *size);
            if (image.isNull()) return refuse(tooLarge);
            visible = visibleBounds(image);
            used += qint64(visible.width()) * visible.height();
            if (used > DocumentLimits::documentPixelBudget()) return refuse(tooLarge);
            image.setColorSpace(layer.image.colorSpace());
            layer.image = visible == image.rect() ? image : image.copy(visible);
            layer.transform.origin = visible.topLeft();
            layer.transform.size = visible.size();
        }
        // A uniform mask looks the same wherever it sits.
        if (layer.mask.size() == QSize(1, 1)) layer.maskPlacement.reset();
        else if (!layer.mask.isNull()) {
            usedByMasks += qint64(size->width()) * size->height();
            if (usedByMasks > DocumentLimits::documentPixelBudget()) return refuse(tooLarge);
            const QImage source = layer.mask.convertToFormat(QImage::Format_Grayscale8);
            const QImage mask = upright(drawnOver(source, layer.maskPlacement.value_or(old), bounds, QImage::Format_Grayscale8,
                                                  layer.maskPlacement ? maskBackground(source) : 0), bounds, corners, *size);
            if (mask.isNull()) return refuse(tooLarge);
            // A linked mask covering its layer is cropped with it; any other covers the new canvas.
            if (!layer.maskPlacement && layer.maskLinked) layer.mask = visible == mask.rect() ? mask : mask.copy(visible);
            else { layer.mask = mask; layer.maskPlacement = canvas; }
        }
        layer.text.reset();
        layer.shape = {};
        layer.shapeStyle.reset();
        layer.movie.reset();
    }
    return result;
}

} // namespace compositor::PerspectiveCrop
