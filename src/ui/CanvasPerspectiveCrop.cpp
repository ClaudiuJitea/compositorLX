// The Crop tool's Perspective choice on the canvas: four corners that move on their own, and a grid drawn in the same
// perspective to line up with what's square (mac TransformOverlay.drawPerspectiveCrop, EditorCanvas.beginCropDrag).
#include "ui/CanvasWidget.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTransform>

namespace compositor {

void CanvasWidget::setCropPerspective(bool on)
{
    if (cropPerspective_ == on) return;
    cropPerspective_ = on;
    if (!on && cropCorners_) {
        // Leaving Perspective starts the new crop from the four corners' bounds, each edge at a whole pixel.
        cropCorners_.reset();
        if (cropRect_) {
            const QPointF from(std::round(cropRect_->left()), std::round(cropRect_->top())), to(std::round(cropRect_->right()), std::round(cropRect_->bottom()));
            cropRect_ = QRectF(from, QSizeF(std::max(1.0, to.x() - from.x()), std::max(1.0, to.y() - from.y())));
        }
        emit pendingCropChanged(cropRect_.has_value());
    }
    update();
}

std::optional<PerspectiveCrop::Corners> CanvasWidget::visibleCropCorners() const
{
    if (!cropPerspective_ || !document_ || tool_ != Tool::Crop) return std::nullopt;
    if (cropCorners_) return cropCorners_;
    return PerspectiveCrop::corners(cropRect_.value_or(QRectF(QPointF(), QSizeF(document_->canvasSize))).normalized());
}

// A shape no perspective can take upright (folded, mirrored, or too large) is ignored. The frame follows the corners'
// bounds, so everything that waits on a crop in progress still sees one.
void CanvasWidget::setCropCorners(const PerspectiveCrop::Corners &corners)
{
    if (!PerspectiveCrop::size(corners)) return;
    cropCorners_ = corners;
    cropRect_ = PerspectiveCrop::bounds(corners);
    emit pendingCropChanged(true);
    update();
}

int CanvasWidget::cropCornerAt(const QPointF &documentPoint) const
{
    const auto corners = visibleCropCorners();
    if (!corners) return -1;
    const double reach = 10.0 / zoom_;
    for (int i = 0; i < 4; ++i) {
        const QPointF offset = documentPoint - (*corners)[size_t(i)];
        if (std::abs(offset.x()) <= reach && std::abs(offset.y()) <= reach) return i;
    }
    return -1;
}

static bool containsPoint(const PerspectiveCrop::Corners &corners, const QPointF &point)
{
    QPolygonF shape;
    for (const QPointF &corner : corners) shape << corner;
    return shape.containsPoint(point, Qt::WindingFill);
}

// True when the press took hold of the corners; false starts a new frame.
bool CanvasWidget::pressCropCorners(const QPointF &point)
{
    const auto corners = visibleCropCorners();
    if (!corners) return false;
    cropCornerDragged_ = cropCornerAt(point);
    if (cropCornerDragged_ < 0 && !containsPoint(*corners, point)) { cropCorners_.reset(); return false; }
    cropCornersStart_ = *corners;
    cropStart_ = point;
    cropDrag_ = CropDrag::Corners;
    return true;
}

void CanvasWidget::dragCropCorners(const QPointF &point)
{
    PerspectiveCrop::Corners corners = cropCornersStart_;
    for (int i = 0; i < 4; ++i) if (cropCornerDragged_ < 0 || cropCornerDragged_ == i) corners[size_t(i)] += point - cropStart_;
    setCropCorners(corners);
}

QCursor CanvasWidget::cropCornersCursor(const QPointF &documentPoint) const
{
    const auto corners = visibleCropCorners();
    return cropCornerAt(documentPoint) < 0 && corners && containsPoint(*corners, documentPoint) ? Qt::SizeAllCursor : Qt::CrossCursor;
}

void CanvasWidget::paintCropCorners(QPainter &painter, const QRectF &canvas) const
{
    const auto corners = visibleCropCorners();
    if (!corners) return;
    QPolygonF shape;
    for (const QPointF &corner : *corners) shape << canvas.topLeft() + corner * zoom_;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath shade;
    shade.addRect(rect());
    shade.addPolygon(shape);
    shade.closeSubpath();
    painter.fillPath(shade, QColor(0, 0, 0, 153));
    QTransform map;
    if (QTransform::squareToQuad(shape, map)) {
        painter.setPen(QPen(QColor(255, 255, 255, 102), 1));
        for (int i = 1; i <= 3; ++i) {
            const double at = i / 4.0;
            painter.drawLine(map.map(QPointF(at, 0)), map.map(QPointF(at, 1)));
            painter.drawLine(map.map(QPointF(0, at)), map.map(QPointF(1, at)));
        }
    }
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(Qt::white, 1));
    painter.drawPolygon(shape);
    painter.setBrush(Qt::white);
    painter.setPen(QPen(Qt::black, 1));
    for (const QPointF &corner : shape) painter.drawRect(QRectF(corner - QPointF(4, 4), QSizeF(8, 8)));
    painter.restore();
}

} // namespace compositor
