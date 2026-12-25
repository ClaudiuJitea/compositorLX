// The Move bar's Warp on the canvas: the mesh drawn over the layer, its grips, and the layer shown bent while it's shaped
// (mac TransformOverlay.drawMesh and meshHit, EditorCanvas.beginTransformDrag, EditorSession.meshPreview).
#include "ui/CanvasWidget.h"

#include "core/EditorSession.h"

#include <QMouseEvent>
#include <QPainter>
#include <algorithm>

namespace compositor {
namespace {
constexpr double hitRadius = 9;      // view pixels
constexpr int previewLimit = 1280;   // the preview's long side
} // namespace

bool CanvasWidget::canBeginWarp() const
{
    return session_ && document_ && !warp_ && !pendingDistortion_ && !floatingTransform_ && !transformMask_ && session_->canWarpLayer();
}

void CanvasWidget::beginWarp()
{
    if (!canBeginWarp()) return;
    warp_ = WarpMesh{};
    emit warpChanged(true);
    emit pendingDistortionChanged(true);
    refreshCursor();
    update();
}

void CanvasWidget::resetWarp()
{
    if (!warp_) return;
    warp_ = WarpMesh{};
    warpDrag_.reset();
    invalidateDocument();
}

void CanvasWidget::setWarp(const WarpMesh &mesh)
{
    if (!warp_) return;
    warp_ = mesh;
    invalidateDocument();
}

void CanvasWidget::endWarp(bool apply)
{
    if (!warp_) return;
    const WarpMesh mesh = *warp_;
    warp_.reset();
    warpDrag_.reset();
    warpPreview_ = {};
    if (apply && mesh.changed()) emit layerWarpRequested(mesh);
    emit pendingDistortionChanged(false);
    emit warpChanged(false);
    refreshCursor();
    invalidateDocument();
}

const Layer *CanvasWidget::warpedLayer() const
{
    if (!warp_ || !document_ || !document_->activeLayerId) return nullptr;
    const auto it = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [this](const Layer &layer) { return layer.id == *document_->activeLayerId; });
    return it == document_->layers.cend() ? nullptr : &*it;
}

std::optional<WarpMesh::Target> CanvasWidget::warpTargetAt(const QPointF &documentPoint) const
{
    const Layer *layer = warpedLayer();
    if (!layer) return std::nullopt;
    const std::vector<QPointF> controls = warp_->controls(layer->transform);
    const auto distance = [&](const QPointF &p) { return std::hypot(p.x() - documentPoint.x(), p.y() - documentPoint.y()) * zoom_; };
    const auto nearest = std::min_element(controls.begin(), controls.end(), [&](const QPointF &a, const QPointF &b) { return distance(a) < distance(b); });
    if (nearest != controls.end() && distance(*nearest) <= hitRadius) return WarpMesh::Target{int(nearest - controls.begin()), {}};
    if (const auto unit = warp_->surfacePoint(documentPoint, layer->transform)) return WarpMesh::Target{-1, *unit};
    return std::nullopt;
}

QCursor CanvasWidget::warpCursor(const QPointF &documentPoint, Qt::KeyboardModifiers modifiers) const
{
    const auto target = warpTargetAt(documentPoint);
    if (!target) return Qt::ArrowCursor;
    if (target->control >= 0 && warp_->pins.contains(target->control) && !modifiers.testFlag(Qt::AltModifier)) return Qt::ForbiddenCursor;
    return Qt::CrossCursor;
}

void CanvasWidget::pressWarp(QMouseEvent *event)
{
    const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
    event->accept();
    const auto target = warpTargetAt(point);
    if (!target) return;
    if (target->control >= 0) {
        // Alt-click pins an intersection, or lets it go.
        if (event->modifiers().testFlag(Qt::AltModifier) && target->control < 16) {
            if (!warp_->pins.remove(target->control)) warp_->pins.insert(target->control);
            update();
            return;
        }
        if (warp_->pins.contains(target->control)) return;
    }
    warpDrag_ = WarpDrag{*warp_, *target, point};
    setCursor(Qt::CrossCursor);
}

void CanvasWidget::dragWarp(QMouseEvent *event)
{
    QPointF delta = (event->position() - canvasRect().topLeft()) / zoom_ - warpDrag_->start;
    if (event->modifiers().testFlag(Qt::ShiftModifier)) { if (std::abs(delta.x()) > std::abs(delta.y())) delta.setY(0); else delta.setX(0); }
    warp_ = warpDrag_->mesh.moved(warpDrag_->target, delta);
    invalidateDocument();
    event->accept();
}

void CanvasWidget::previewWarp(Document &snapshot) const
{
    if (!warp_ || !warp_->changed() || !session_) return;
    for (Layer &layer : snapshot.layers) {
        if (!document_->activeLayerId || layer.id != *document_->activeLayerId) continue;
        const WarpPreview wanted{*warp_, layer.transform, layer.image.cacheKey(), layer.mask.cacheKey(), layer.maskPlacement, layer.maskLinked, layer.effects, {}};
        if (!warpPreview_ || !warpPreview_->sameSource(wanted)) {
            warpPreview_ = wanted;
            warpPreview_->result = layer;
            if (!session_->warpLayerInto(*warpPreview_->result, *warp_, previewLimit)) warpPreview_->result.reset();
        }
        if (!warpPreview_->result) return;
        const Layer &warped = *warpPreview_->result;
        layer.image = warped.image; layer.transform = warped.transform; layer.effects = warped.effects;
        layer.mask = warped.mask; layer.maskPlacement = warped.maskPlacement;
        return;
    }
}

void CanvasWidget::paintWarp(QPainter &painter, const QRectF &canvas) const
{
    const Layer *layer = warpedLayer();
    if (!layer) return;
    const auto view = [&](const QPointF &p) { return canvas.topLeft() + p * zoom_; };
    constexpr int divisions = 48;
    std::vector<QPointF> controls = warp_->controls(layer->transform), points = warp_->grid(layer->transform, divisions);
    for (QPointF &p : controls) p = view(p);
    for (QPointF &p : points) p = view(p);
    QPainterPath lines;
    for (int i = 0; i <= divisions; i += divisions / 3) {
        lines.moveTo(points[size_t(i * (divisions + 1))]);
        for (int j = 1; j <= divisions; ++j) lines.lineTo(points[size_t(i * (divisions + 1) + j)]);
        lines.moveTo(points[size_t(i)]);
        for (int j = 1; j <= divisions; ++j) lines.lineTo(points[size_t(j * (divisions + 1) + i)]);
    }
    for (size_t i = 0; i < WarpMesh::anchors.size(); ++i) { lines.moveTo(controls[size_t(WarpMesh::anchors[i])]); lines.lineTo(controls[16 + i]); }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 191), 2.5)); painter.drawPath(lines);
    painter.setPen(QPen(QColor(0, 0, 0, 204), 1)); painter.drawPath(lines);
    for (int i = 0; i < int(controls.size()); ++i) {
        const bool grip = i >= 16, pinned = warp_->pins.contains(i);
        const double radius = grip ? 3 : std::find(WarpMesh::corners.begin(), WarpMesh::corners.end(), i) != WarpMesh::corners.end() ? 5 : 4;
        const QRectF box(controls[size_t(i)].x() - radius, controls[size_t(i)].y() - radius, radius * 2, radius * 2);
        painter.setBrush(pinned ? QColor(255, 149, 0) : grip ? QColor(Qt::black) : QColor(Qt::white));
        painter.setPen(QPen(grip ? Qt::white : Qt::black, 1));
        if (grip) painter.drawEllipse(box); else painter.drawRect(box);
        if (pinned) painter.drawLine(box.topLeft(), box.bottomRight());
    }
    painter.restore();
}

} // namespace compositor
