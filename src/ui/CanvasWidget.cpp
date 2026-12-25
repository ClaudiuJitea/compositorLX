#include "ui/GpuViewport.h"
#include "rendering/GpuRenderer.h"
#include "ui/CanvasWidget.h"
#include "ui/EditorIcons.h"
#include "rendering/ShapeLine.h"
#include <QTabletEvent>
#include "rendering/ShapePath.h"
#include "core/LayerDistances.h"
#include "rendering/DeepImage.h"
#include "rendering/NavigatorGeometry.h"
#include "ui/EditorStyle.h"
#include "core/SelectionOps.h"

#include "core/EditorSession.h"
#include <cstring>
#include "rendering/LayerRenderer.h"
#include "rendering/DownsampleCache.h"
#include "ui/ShortcutManager.h"

#include <QPainter>
#include <QPainterPath>
#include <QLineF>
#include <QBitmap>
#include <QCursor>
#include <QPixmap>
#include <QPaintEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QResizeEvent>
#include <QRegion>
#include <QWheelEvent>
#include <QNativeGestureEvent>
#include <QFocusEvent>
#include <QTimer>
#include <QDateTime>
#include <QtConcurrent>

#include <algorithm>
#include <utility>
#include <cmath>
#include <iostream>

namespace compositor {

void CanvasWidget::paintProgressiveLine(QPainter &painter, const QPointF &start, const QPointF &end, bool radial)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    if (radial) {
        const double radius = QLineF(start, end).length();
        QPen rim(QColor(0, 0, 0, 128), 2); rim.setDashPattern({2, 2});   // 4 px dashes at width 2
        painter.setPen(rim); painter.drawEllipse(start, radius, radius);
        QPen light(QColor(255, 255, 255, 204), 1); light.setDashPattern({4, 4});
        painter.setPen(light); painter.drawEllipse(start, radius, radius);
    }
    painter.setPen(QPen(QColor(0, 0, 0, 179), 3)); painter.drawLine(start, end);
    painter.setPen(QPen(Qt::white, 1)); painter.drawLine(start, end);
    // Sharp: a solid handle.
    painter.setPen(QPen(Qt::black, 1)); painter.setBrush(Qt::white);
    painter.drawEllipse(start, 6.0, 6.0);
    // Blurred: a ring, soft gray inside.
    painter.setBrush(QColor(153, 153, 153, 230)); painter.setPen(Qt::NoPen);
    painter.drawEllipse(end, 6.0, 6.0);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(Qt::white, 2)); painter.drawEllipse(end, 5.0, 5.0);
    painter.setPen(QPen(Qt::black, 1)); painter.drawEllipse(end, 6.0, 6.0);
    painter.restore();
}

namespace {
// The topmost visible text layer whose (rotated, flipped) rectangle holds `point`; folders that are hidden hide what is
// inside them (macOS beginTextGesture: effectiveVisibleIDs and transform.contains).
std::optional<QUuid> textLayerAt(const Document &document, const QPointF &point)
{
    const auto visible = [&document](const Layer &layer) {
        for (const Layer *current = &layer;;) {
            if (!current->visible) return false;
            if (!current->parentId) return true;
            const auto parent = std::find_if(document.layers.cbegin(), document.layers.cend(), [&](const Layer &l) { return l.id == *current->parentId; });
            if (parent == document.layers.cend()) return true;
            current = &*parent;
        }
    };
    for (auto it = document.layers.crbegin(); it != document.layers.crend(); ++it) {
        if (it->group || !it->text.has_value() || !visible(*it)) continue;
        QTransform inverse;
        inverse.translate(it->transform.center().x(), it->transform.center().y());
        inverse.rotate(it->transform.rotation);
        bool ok = false;
        const QTransform back = inverse.inverted(&ok);
        if (!ok) continue;
        const QPointF local = back.map(point);
        if (std::abs(local.x()) <= it->transform.size.width() / 2.0 && std::abs(local.y()) <= it->transform.size.height() / 2.0) return it->id;
    }
    return std::nullopt;
}
}


static QCursor zoomCursor(bool out)
{
    QPixmap pixmap(28, 28); pixmap.fill(Qt::transparent); QPainter painter(&pixmap); painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(Qt::black, 4)); painter.drawEllipse(QRectF(3, 3, 14, 14)); painter.drawLine(QPointF(15, 15), QPointF(25, 25));
    painter.setPen(QPen(Qt::white, 2)); painter.drawEllipse(QRectF(3, 3, 14, 14)); painter.drawLine(QPointF(15, 15), QPointF(25, 25));
    painter.drawLine(QPointF(7, 10), QPointF(13, 10)); if (!out) painter.drawLine(QPointF(10, 7), QPointF(10, 13)); painter.end();
    return QCursor(pixmap, 10, 10);
}

static QCursor eyedropperCursor()
{
    // The toolbar's pipette, white with a dark outline so it reads on any picture; the hot spot is its tip.
    constexpr int side = 28; constexpr double scale = side / 24.0;
    QPixmap pixmap(side, side); pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap); painter.setRenderHint(QPainter::Antialiasing); painter.scale(scale, scale);
    const PipetteParts pipette = pipetteParts();
    painter.setPen(QPen(QColor(10, 10, 10), 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin)); painter.setBrush(Qt::NoBrush);
    painter.drawPath(pipette.tube.united(pipette.collar).united(pipette.bulb));
    painter.setPen(Qt::NoPen); painter.setBrush(QColor(250, 250, 250));
    painter.drawPath(pipette.tube); painter.drawPath(pipette.collar); painter.drawPath(pipette.bulb);
    painter.setPen(QPen(QColor(10, 10, 10), .8)); painter.setBrush(Qt::NoBrush); painter.drawPath(pipette.collar);
    painter.end();
    return QCursor(pixmap, qRound(pipetteTip.x() * scale), qRound(pipetteTip.y() * scale));
}

static QRectF dragBox(const QPointF &anchor, const QPointF &point, bool square, bool fromCenter)
{
    double dx = std::round(point.x()) - std::round(anchor.x());
    double dy = std::round(point.y()) - std::round(anchor.y());
    if (square) {
        const double side = std::max(std::abs(dx), std::abs(dy));
        dx = dx < 0 ? -side : side;
        dy = dy < 0 ? -side : side;
    }
    if (fromCenter) return QRectF(anchor.x() - std::abs(dx), anchor.y() - std::abs(dy), std::abs(dx) * 2, std::abs(dy) * 2);
    return QRectF(QPointF(std::min(anchor.x(), anchor.x() + dx), std::min(anchor.y(), anchor.y() + dy)), QSizeF(std::abs(dx), std::abs(dy)));
}

static QRectF transformedBounds(const LayerTransform &placement)
{
    QTransform transform;
    transform.translate(placement.center().x(), placement.center().y());
    transform.rotate(placement.rotation);
    return transform.mapRect(QRectF(-placement.size.width() / 2.0, -placement.size.height() / 2.0,
                                    placement.size.width(), placement.size.height()));
}

static bool transformContains(const LayerTransform &placement, const QPointF &point)
{
    QTransform transform; transform.translate(placement.center().x(), placement.center().y()); transform.rotate(placement.rotation);
    bool invertible = false; const QPointF local = transform.inverted(&invertible).map(point);
    return invertible && QRectF(-placement.size.width() / 2.0, -placement.size.height() / 2.0,
                                placement.size.width(), placement.size.height()).contains(local);
}

static int effectiveSelectionMode(Qt::KeyboardModifiers modifiers, int chosen)
{
    return SelectionOps::modeForModifiers(modifiers.testFlag(Qt::ShiftModifier), modifiers.testFlag(Qt::AltModifier), chosen);
}

static QCursor selectionCursor(int mode)
{
    static QCursor cursors[3];
    static bool made = false;
    if (!made) {
        for (int m = 0; m < 3; ++m) {
            QPixmap pixmap(32, 32); pixmap.fill(Qt::transparent);
            QPainter p(&pixmap);
            for (const QColor &color : {QColor(Qt::white), QColor(Qt::black)}) {
                p.setPen(QPen(color, color == Qt::white ? 3 : 1));
                p.drawLine(4, 12, 20, 12); p.drawLine(12, 4, 12, 20);
                if (m > 0) { p.drawLine(22, 24, 30, 24); if (m == 1) p.drawLine(26, 20, 26, 28); }
            }
            p.end();
            cursors[m] = QCursor(pixmap, 12, 12);
        }
        made = true;
    }
    return cursors[std::clamp(mode, 0, 2)];
}

void CanvasWidget::refreshSelectionCursor()
{
    if (tool_ != Tool::Marquee && tool_ != Tool::Lasso && tool_ != Tool::Wand) return;
    // Space shows the hand steadily; the selection tools don't take the cursor back as the pointer moves (mac 720f210).
    if (spaceHeld_ && !(selectionDragging_ && tool_ == Tool::Marquee)) return;
    const Qt::KeyboardModifiers held = QGuiApplication::queryKeyboardModifiers();
    if (cursorDocument_ && document_ && document_->selection && held.testFlag(Qt::ControlModifier)) return;
    const int mode = selectionDragging_ || !lassoPoints_.isEmpty() ? (tool_ == Tool::Lasso ? lassoMode_ : selectionDragMode_)
                                                                    : effectiveSelectionMode(held, selectionMode_);
    setCursor(selectionCursor(mode));
}

// The Marquee's box: whole pixels, exclusive of the far edge; Shift (pressed afresh) squares it.
QRect CanvasWidget::marqueeRect(Qt::KeyboardModifiers modifiers) const
{
    const QRectF box = SelectionOps::dragBox(QPointF(selectionAnchor_), QPointF(selectionCurrent_),
                                             marqueeConstrainArmed_ && modifiers.testFlag(Qt::ShiftModifier), false);
    return QRect(QPoint(qRound(box.left()), qRound(box.top())), QSize(qRound(box.width()), qRound(box.height())));
}

struct SnapResult { QPointF offset; std::optional<double> x; std::optional<double> y; };

static SnapResult snappedOffset(const Document &document, const QSet<QUuid> &moving, const QRectF &box, double tolerance, const EditorSession *session = nullptr)
{
    QVector<double> xs;
    QVector<double> ys;
    if (session) {
        const auto targets = session->alignmentSnapTargets(moving, true);
        xs = targets.xs;
        ys = targets.ys;
    } else {
        xs = {0.0, document.canvasSize.width() / 2.0, double(document.canvasSize.width())};
        ys = {0.0, document.canvasSize.height() / 2.0, double(document.canvasSize.height())};
        for (const Layer &layer : document.layers) {
            if (!layer.visible || layer.group || layer.image.isNull() || moving.contains(layer.id)) continue;
            const QRectF bounds = transformedBounds(layer.transform);
            xs << std::round(bounds.left()) << std::round(bounds.center().x()) << std::round(bounds.right());
            ys << std::round(bounds.top()) << std::round(bounds.center().y()) << std::round(bounds.bottom());
        }
    }
    const auto best = [tolerance](const std::array<double, 3> &guides, const QVector<double> &targets) {
        double move = 0, distance = tolerance + 1; std::optional<double> target;
        for (double guide : guides) for (double candidate : targets) {
            const double delta = candidate - guide;
            if (std::abs(delta) <= tolerance && std::abs(delta) < distance) { move = delta; distance = std::abs(delta); target = candidate; }
        }
        return std::pair<double, std::optional<double>>(move, target);
    };
    const auto horizontal = best({box.left(), box.center().x(), box.right()}, xs);
    const auto vertical = best({box.top(), box.center().y(), box.bottom()}, ys);
    return {QPointF(horizontal.first, vertical.first), horizontal.second, vertical.second};
}

CanvasWidget::CanvasWidget(QWidget *parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(320, 240);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAutoFillBackground(false);
    connect(&renderWatcher_, &QFutureWatcher<QImage>::finished, this, [this] {
        renderActive_ = false;
        const quint64 completed = renderWatcher_.property("generation").toULongLong();
        const QRect region = renderWatcher_.property("region").toRect();
        // Taken out of the future, so the frame is not shared and a later rectangle is drawn into it in place.
        QFuture<QImage> future = renderWatcher_.future();
        QImage image = future.isValid() && future.resultCount() > 0 ? future.takeResult() : QImage();
        // A frame of the document on show is shown even when the document has changed since it began: while a tool
        // is dragged it changes on every pointer move, and waiting for a render nothing overtook would show nothing
        // new until the pointer stops. The next render follows at once.
        const bool current = document_ && renderWatcher_.property("document").value<quintptr>() == quintptr(document_.get());
        bool shown = false;
        if (current && !image.isNull()) {
            if (region.isEmpty() && image.size() == document_->canvasSize) {
                renderedDocument_ = std::move(image);
                shown = true;
            } else if (!region.isEmpty() && image.size() == region.size() && renderedDocument_.size() == document_->canvasSize
                       && renderedDocument_.depth() == 32 && QRect(QPoint(), renderedDocument_.size()).contains(region)) {
                displayImageCache_ = {}; displayImageKey_ = 0; // may share the frame; it is made again from it
                const bool reductionsCurrent = reducedKey_ == renderedDocument_.cacheKey();
                const QImage piece = image.convertToFormat(renderedDocument_.format());
                uchar *bits = renderedDocument_.bits(); const qsizetype stride = renderedDocument_.bytesPerLine();
                for (int y = 0; y < region.height(); ++y)
                    std::memcpy(bits + (region.top() + y) * stride + qsizetype(region.left()) * 4, piece.constScanLine(y), size_t(region.width()) * 4);
                if (reductionsCurrent) { patchReductions(region); reducedKey_ = renderedDocument_.cacheKey(); }
                shown = true;
            }
        }
        if (shown) {
            if (completed == renderGeneration_) renderDirty_ = false;
            update();
        } else lastRendered_.reset(); // the frame does not show what was sent: the next render is of everything
        if (renderAgain_ || completed != renderGeneration_) {
            renderAgain_ = false;
            startBackgroundRender();
        }
    });
    autoscrollTimer_ = new QTimer(this); autoscrollTimer_->setInterval(16);
    connect(autoscrollTimer_, &QTimer::timeout, this, [this] {
        const bool marquee = selectionDragging_ && tool_ == Tool::Marquee;
        const QPointF delta = autoscrollDelta(autoscrollPosition_);
        if ((!marquee && !movingSelection_) || delta.isNull() || !document_) { autoscrollTimer_->stop(); return; }
        panOffset_ += delta.toPoint(); fitPending_ = false; emit viewportChanged();
        // The pointer hasn't moved but the document has under it: the box's corner, or the moved selection, follows.
        QMouseEvent move(QEvent::MouseMove, autoscrollPosition_, mapToGlobal(autoscrollPosition_), Qt::NoButton, Qt::LeftButton, autoscrollModifiers_);
        mouseMoveEvent(&move);
    });
    auto *ants = new QTimer(this); ants->setInterval(120);
    connect(ants, &QTimer::timeout, this, [this] { if (document_ && document_->selection) update(); });
    ants->start();
    configurePresentation();
}

void CanvasWidget::configurePresentation()
{
    // The presentation preference is separate from the renderer: Automatic follows it (raster in CPU mode).
    const CanvasPresentation mode=canvasPresentation();
    const bool wanted=mode==CanvasPresentation::OpenGL||(mode==CanvasPresentation::Auto&&GpuRenderer::backend()!=RenderBackend::Cpu);
    if(!wanted){if(gpuViewport_)gpuViewport_->hide();return;}
    if(gpuViewport_&&gpuViewportMode_!=int(mode)){delete gpuViewport_;gpuViewport_=nullptr;gpuViewportAttempted_=false;}
    if(!gpuViewport_&&(!gpuViewportAttempted_||gpuViewportMode_!=int(mode))){gpuViewportAttempted_=true;gpuViewportMode_=int(mode);gpuViewport_=createGpuViewport(this,[this](QPainter &painter){paintCanvas(painter);},mode);}
    if(gpuViewport_&&!gpuViewport_->property("failed").toBool())gpuViewport_->show();
}

void CanvasWidget::invalidateDocument()
{
    configurePresentation();
    renderDirty_ = true;
    ++renderGeneration_;
    if (!renderedDocument_.isNull()) {
        if (renderActive_) renderAgain_ = true;
        else startBackgroundRender();
    }
    update();
}

void CanvasWidget::setBlendModePreview(const std::optional<QUuid> &layerId, const std::optional<BlendMode> &mode)
{
    const std::optional<QPair<QUuid, BlendMode>> value = layerId && mode
        ? std::optional<QPair<QUuid, BlendMode>>(qMakePair(*layerId, *mode)) : std::nullopt;
    if (blendModePreview_ == value) return;
    blendModePreview_ = value;
    invalidateDocument();
}

void CanvasWidget::setMoviePreview(const QUuid &layerId, const QImage &frame)
{
    if (frame.isNull()) {
        if (!moviePreview_) return;
        moviePreview_.reset();
    } else {
        moviePreview_ = qMakePair(layerId, frame);
    }
    invalidateDocument();
}

void CanvasWidget::applyPreviewState(Document &snapshot) const
{
    // A distortion being shaped shows the layers already warped into it, not only its outline.
    if ((pendingDistortion_ || (movingLayer_ && transformDrag_ == TransformDrag::Distort)) && session_ && session_->document() == document_)
        session_->distortLayersInto(snapshot, distortionCorners_, transformMask_);
    previewWarp(snapshot);
    // The frame playing in place of the movie layer's own; it may be decoded smaller, and is shown at the layer's size.
    if (moviePreview_) for (Layer &layer : snapshot.layers) if (layer.id == moviePreview_->first && layer.movie) {
        layer.image = moviePreview_->second; break;
    }
    if (textEditingLayer_) for (Layer &layer : snapshot.layers) if (layer.id == *textEditingLayer_) layer.visible = false;
    if (blendModePreview_) for (Layer &layer : snapshot.layers) if (layer.id == blendModePreview_->first) {
        layer.blendMode = blendModePreview_->second; break;
    }
    const auto alone = session_ ? session_->maskAloneLayerId() : std::nullopt;
    if (!alone) return;
    for (const Layer &source : snapshot.layers) {
        if (source.id != *alone || source.mask.isNull()) continue;
        // Just the mask, opaque and gray, where the mask sits; everything else out of the way.
        Layer view;
        view.id = source.id; view.name = source.name;
        QImage gray = source.mask.convertToFormat(QImage::Format_Grayscale8).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        view.image = gray;
        view.transform = source.maskPlacement.value_or(source.transform);
        if (source.mask.size() == QSize(1, 1)) view.transform.sampling = Sampling::Nearest;
        snapshot.layers = {view};
        return;
    }
}

QRectF CanvasWidget::maskAloneBadgeRect() const
{
    const QSizeF size(220, 26);
    return QRectF((width() - size.width()) / 2.0, height() - size.height() - 14.0, size.width(), size.height());
}

void CanvasWidget::startBackgroundRender()
{
    if (!document_ || renderedDocument_.isNull()) return;
    if (renderActive_) return;
    Document snapshot = *document_;
    const std::optional<QRect> stroked = mirrorStroke(snapshot);
    applyPreviewState(snapshot);
    QVector<RenderedLayer> rendered;
    rendered.reserve(snapshot.layers.size());
    for (const Layer &layer : snapshot.layers) {
        RenderedLayer kept{layer, layer.image.cacheKey(), layer.mask.cacheKey()};
        kept.layer.image = QImage(); kept.layer.mask = QImage();
        rendered.push_back(std::move(kept));
    }
    // While a stroke paints and nothing else changes, only its dirty rectangle is rendered (on the CPU, from the layers
    // cropped to it) and drawn into the frame on show: a few milliseconds instead of the whole document.
    QRect region;
    if (stroked && lastRendered_ && strokeMirror_ && renderedDocument_.size() == snapshot.canvasSize
        && renderedDocument_.format() == QImage::Format_RGBA8888_Premultiplied && lastRendered_->size() == rendered.size()
        && LayerRenderer::regionRenderable(snapshot)) {
        bool onlyStroke = true;
        for (qsizetype i = 0; i < rendered.size() && onlyStroke; ++i) {
            const RenderedLayer &before = lastRendered_->at(i), &now = rendered.at(i);
            if (before == now) continue;
            onlyStroke = now.layer.id == strokeMirror_->layerId && before.layer == now.layer
                && (strokeMirror_->mask ? before.image == now.image : before.mask == now.mask);
        }
        if (onlyStroke && stroked->isEmpty()) { lastRendered_ = std::move(rendered); renderDirty_ = false; return; } // nothing new
        if (onlyStroke && qint64(stroked->width()) * stroked->height() * 3 < qint64(snapshot.canvasSize.width()) * snapshot.canvasSize.height())
            region = *stroked;
    }
    lastRendered_ = std::move(rendered);
    renderWatcher_.setProperty("generation", QVariant::fromValue(renderGeneration_));
    renderWatcher_.setProperty("region", region);
    renderWatcher_.setProperty("document", QVariant::fromValue(quintptr(document_.get())));
    renderActive_ = true;
    renderWatcher_.setFuture(QtConcurrent::run([snapshot, region] {
        if (!region.isEmpty()) return LayerRenderer::flattenedRegion(snapshot, region);
        GpuRenderer::PriorityScope canvas(GpuPriority::Canvas);
        QImage frame = LayerRenderer::flattened(snapshot, RenderPurpose::Display);
        // The display draws 8-bit frames as RGBA8888; converted here, off the GUI thread.
        if (!DeepImage::isDeep(frame) && frame.format() != QImage::Format_RGBA8888_Premultiplied)
            frame = frame.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        return frame;
    }));
}

std::optional<QRect> CanvasWidget::mirrorStroke(Document &snapshot)
{
    const auto writes = session_ && session_->document() == document_ ? session_->takeStrokeWrites() : std::nullopt;
    const auto layer = writes ? std::find_if(snapshot.layers.begin(), snapshot.layers.end(), [&](const Layer &l) { return l.id == writes->layerId; })
                              : snapshot.layers.end();
    if (layer == snapshot.layers.end()) { strokeMirror_.reset(); return std::nullopt; }
    QImage &painted = writes->mask ? layer->mask : layer->image;
    // A QImage's serial (the top half of its cache key) changes only when it is given other pixels, not when it is
    // written in place; any other change (a new stroke, the layer grown, a cancel) starts the copy over.
    const qint64 serial = painted.cacheKey() >> 32;
    std::optional<QRect> changed;
    if (!strokeMirror_ || strokeMirror_->layerId != writes->layerId || strokeMirror_->mask != writes->mask || strokeMirror_->serial != serial
        || strokeMirror_->image.size() != painted.size() || strokeMirror_->image.format() != painted.format() || painted.depth() % 8) {
        strokeMirror_ = StrokeMirror{writes->layerId, writes->mask, serial, painted.copy()};
    } else {
        const QRect rect = writes->pixels.intersected(painted.rect());
        if (!rect.isEmpty()) {
            const int bytes = painted.depth() / 8;
            QImage &mirror = strokeMirror_->image;
            for (int y = rect.top(); y <= rect.bottom(); ++y)
                std::memcpy(mirror.scanLine(y) + qsizetype(rect.left()) * bytes, painted.constScanLine(y) + qsizetype(rect.left()) * bytes,
                            size_t(rect.width()) * bytes);
            // Where those pixels show on the canvas, with a pixel to spare for the layer's sampling.
            const LayerTransform placement = writes->mask ? layer->maskPlacement.value_or(layer->transform) : layer->transform;
            changed = LayerRenderer::pixelToDocument(placement, painted.size()).mapRect(QRectF(rect)).toAlignedRect()
                          .adjusted(-2, -2, 2, 2).intersected(QRect(QPoint(), snapshot.canvasSize));
        } else changed = QRect();
    }
    painted = strokeMirror_->image;
    return changed;
}

// One power-of-two reduction step over `area` of the destination: each pixel the mean of the 2 x 2 below it (the edge
// row or column repeated where the source is odd-sized). 8-bit premultiplied RGBA.
static void reduceHalf(const QImage &source, QImage &destination, const QRect &area)
{
    const int lastX = source.width() - 1, lastY = source.height() - 1;
    uchar *bits = destination.bits(); const qsizetype stride = destination.bytesPerLine(); // writable here, on one thread
    const auto rows = [&](int top, int bottom) {
        for (int y = top; y <= bottom; ++y) {
            const uchar *a = source.constScanLine(std::min(2 * y, lastY)), *b = source.constScanLine(std::min(2 * y + 1, lastY));
            uchar *out = bits + y * stride;
            for (int x = area.left(); x <= area.right(); ++x) {
                const int x0 = std::min(2 * x, lastX) * 4, x1 = std::min(2 * x + 1, lastX) * 4;
                for (int c = 0; c < 4; ++c) out[x * 4 + c] = uchar((a[x0 + c] + a[x1 + c] + b[x0 + c] + b[x1 + c] + 2) / 4);
            }
        }
    };
    if (qint64(area.width()) * area.height() <= 65536) { rows(area.top(), area.bottom()); return; }
    // A whole frame's reduction runs in bands of rows on all cores.
    QVector<QPair<int, int>> bands;
    for (int top = area.top(); top <= area.bottom(); top += 64) bands.push_back({top, std::min(area.bottom(), top + 63)});
    QtConcurrent::blockingMap(bands, [&](const QPair<int, int> &band) { rows(band.first, band.second); });
}

QImage CanvasWidget::reducedDisplay(int level)
{
    if (level < 1) return renderedDocument_;
    if (reducedKey_ != renderedDocument_.cacheKey()) { reducedLevels_.clear(); reducedKey_ = renderedDocument_.cacheKey(); }
    while (reducedLevels_.size() < level) {
        const QImage &previous = reducedLevels_.isEmpty() ? renderedDocument_ : reducedLevels_.constLast();
        if (previous.width() <= 1 && previous.height() <= 1) break;
        QImage next(std::max(1, (previous.width() + 1) / 2), std::max(1, (previous.height() + 1) / 2), previous.format());
        reduceHalf(previous, next, next.rect());
        reducedLevels_.push_back(std::move(next));
    }
    return reducedLevels_.isEmpty() ? renderedDocument_ : reducedLevels_.at(std::min<qsizetype>(level, reducedLevels_.size()) - 1);
}

void CanvasWidget::patchReductions(const QRect &region)
{
    QRect area = region;
    for (qsizetype i = 0; i < reducedLevels_.size(); ++i) {
        QImage &level = reducedLevels_[i];
        area = QRect(QPoint(area.left() / 2, area.top() / 2), QPoint(area.right() / 2, area.bottom() / 2)).intersected(level.rect());
        if (area.isEmpty()) break;
        reduceHalf(i == 0 ? renderedDocument_ : reducedLevels_.at(i - 1), level, area);
    }
}

void CanvasWidget::setTool(Tool tool)
{
    if (floatingTransform_ && tool != Tool::Move) emit floatingTransformCommitRequested();
    if (pendingGradient_ && tool != Tool::Gradient) resolvePendingGradient(true);
    if ((pendingDistortion_ || warp_) && tool != Tool::Move) resolvePendingDistortion(true);
    if (tool_ == Tool::Crop && tool != Tool::Crop) resolvePendingCrop(false);
    if (tool != tool_) { lassoPoints_.clear(); selectionDragging_ = false; }
    tool_ = tool;
    if (tool_ == Tool::Crop && !cropRect_ && document_) {
        std::optional<QRect> selBounds;
        if (session_) {
            selBounds = session_->selectionBounds();
        } else if (document_->selection) {
            const QImage mask = document_->selection->convertToFormat(QImage::Format_Grayscale8);
            int left = mask.width(), top = mask.height(), right = -1, bottom = -1;
            for (int y = 0; y < mask.height(); ++y) {
                const uchar *row = mask.constScanLine(y);
                for (int x = 0; x < mask.width(); ++x) {
                    if (row[x] > 0) {
                        left = std::min(left, x); right = std::max(right, x);
                        top = std::min(top, y); bottom = std::max(bottom, y);
                    }
                }
            }
            if (right >= left) selBounds = QRect(left, top, right - left + 1, bottom - top + 1);
        }
        if (selBounds) {
            const QRect canvasBox(0, 0, document_->canvasSize.width(), document_->canvasSize.height());
            const QRect intersected = selBounds->intersected(canvasBox);
            if (!intersected.isEmpty()) {
                cropRect_ = intersected;
                emit pendingCropChanged(true);
            }
        }
    }
    if (editorInteractionBlocked_ && tool_ != Tool::Hand && tool_ != Tool::Zoom && tool_ != Tool::Eyedropper && !hueTargeting_) setCursor(Qt::ArrowCursor);
    else if (tool_ == Tool::Brush || tool_ == Tool::Eraser || tool_ == Tool::Healing || tool_ == Tool::Blur) setCursor(Qt::BlankCursor);
    else if (tool_ == Tool::Hand) setCursor(Qt::OpenHandCursor);
    else if (tool_ == Tool::Zoom) setCursor(zoomCursor(zoomOutMode_));
    else if (tool_ == Tool::Text) setCursor(Qt::IBeamCursor);
    else if (tool_ == Tool::Eyedropper) setCursor(eyedropperCursor());
    else if (tool_ == Tool::Marquee || tool_ == Tool::Lasso || tool_ == Tool::Wand || tool_ == Tool::Gradient || tool_ == Tool::Shape || tool_ == Tool::Clone || tool_ == Tool::Crop) setCursor(Qt::CrossCursor);
    else unsetCursor();
    emit toolChanged(tool_);
    update();
}

QRectF CanvasWidget::widgetRectForDocumentRect(const QRectF &rect) const
{
    return QRectF(canvasRect().topLeft() + rect.topLeft() * zoom_, rect.size() * zoom_);
}

QRectF CanvasWidget::documentRectForWidgetRect(const QRectF &rect) const
{
    return QRectF((rect.topLeft() - canvasRect().topLeft()) / zoom_, rect.size() / zoom_);
}

void CanvasWidget::setEditorInteractionBlocked(bool blocked)
{
    editorInteractionBlocked_ = blocked;
    if (blocked) { brushDrawing_ = false; creationDragging_ = false; }
    refreshCursor();
    update();
}

void CanvasWidget::refreshCursor()
{
    const bool blocked = editorInteractionBlocked_;
    // Drawing a Marquee, Space moves the box rather than panning: the cursor stays as it is (mac fc3c81a).
    if (spaceHeld_ && selectionDragging_ && tool_ == Tool::Marquee) return;
    if (spaceHeld_) setCursor(panning_ ? Qt::ClosedHandCursor : Qt::OpenHandCursor);
    else if (hueTargeting_) setCursor(Qt::SizeHorCursor);
    else if (filterPoint_ && document_) setCursor(Qt::CrossCursor);
    else if (pickerSampling_ && document_) setCursor(eyedropperCursor());
    else if (tool_ == Tool::Hand) setCursor(panning_ ? Qt::ClosedHandCursor : Qt::OpenHandCursor); // closed for the whole pan, as on macOS
    else if (tool_ == Tool::Zoom) setCursor(zoomCursor(zoomOutMode_));
    else if (tool_ == Tool::Text) setCursor(Qt::IBeamCursor);
    else if (tool_ == Tool::Eyedropper) setCursor(eyedropperCursor());
    else if (blocked) setCursor(Qt::ArrowCursor);
    else if (tool_ == Tool::Brush || tool_ == Tool::Eraser || tool_ == Tool::Healing || tool_ == Tool::Blur) setCursor(Qt::BlankCursor);
    else if (tool_ == Tool::Marquee || tool_ == Tool::Lasso || tool_ == Tool::Wand || tool_ == Tool::Gradient || tool_ == Tool::Shape || tool_ == Tool::Clone || tool_ == Tool::Crop) setCursor(Qt::CrossCursor);
    else unsetCursor();
}

void CanvasWidget::setCropRatio(double ratio)
{
    cropRatio_ = std::isfinite(ratio) && ratio > 0 ? ratio : 0;
    if (!cropRatio_ || !document_) return;
    QRectF rect = cropRect_.value_or(QRectF(QPointF(), QSizeF(document_->canvasSize)));
    // As wide as it was, at the new ratio, within the side limits (mac 36ced5d changeCropRatio).
    const double height = std::clamp(rect.width() / cropRatio_, 1.0, double(DocumentLimits::maxSide)), width = height * cropRatio_;
    rect = QRectF(rect.left(), rect.center().y() - height / 2, width, height);
    rect = QRectF(std::round(rect.x()), std::round(rect.y()), std::max(1.0, std::round(rect.width())), std::max(1.0, std::round(rect.height())));
    cropRect_ = rect; emit pendingCropChanged(true); update();
}

void CanvasWidget::refreshPendingGradient()
{
    if (pendingGradient_) emit gradientRequested(pendingGradient_->first, pendingGradient_->second);
}

void CanvasWidget::resolvePendingGradient(bool commit)
{
    if (!pendingGradient_) return;
    commit ? emit gradientCommitRequested() : emit gradientCancelRequested();
    pendingGradient_.reset();
    update();
}

void CanvasWidget::resolvePendingDistortion(bool apply)
{
    endWarp(apply);
    if (!pendingDistortion_) return;
    if (apply) { QPolygonF polygon; for (const QPointF &point : distortionCorners_) polygon << point; emit layerDistortionRequested(polygon, transformMask_); }
    pendingDistortion_ = false;
    emit pendingDistortionChanged(false);
    invalidateDocument();
}

void CanvasWidget::resolvePendingCrop(bool apply)
{
    if (!cropRect_) { cropCorners_.reset(); return; }
    if (const auto corners = std::exchange(cropCorners_, std::nullopt); apply && corners) emit perspectiveCropRequested(*corners);
    else if (apply) {
        const QRectF value = cropRect_->normalized();
        emit cropRequested(QRect(qRound(value.x()), qRound(value.y()), std::max(1, qRound(value.width())), std::max(1, qRound(value.height()))));
    }
    cropRect_.reset(); cropDrag_ = CropDrag::None; emit pendingCropChanged(false); update();
}

void CanvasWidget::setDocument(std::shared_ptr<Document> document, bool invalidate)
{
    if (document_ == document) { if (invalidate) invalidateDocument(); else update(); return; }
    document_ = std::move(document);
    lastBrushPoint_.reset(); lastBrushLayerId_.reset();
    renderedDocument_ = {};
    lastRendered_.reset();
    renderDirty_ = true;
    renderAgain_ = false;
    ++renderGeneration_;
    fitOpened();
}

// A document just opened is fitted, or centered at 100% when it's smaller than the view. Before the canvas is on screen its
// size isn't the one it will have, so the fit waits for that: the first frame is drawn in place (mac ececdf6).
void CanvasWidget::fitOpened()
{
    panOffset_ = {};
    fitCanvas();
    if (zoom_ > 1) zoomTo(1, rect().center());
    fitPending_ = !isVisible();
}

void CanvasWidget::fitCanvas()
{
    if (!document_ || document_->canvasSize.isEmpty() || width() < 1 || height() < 1) return;
    // The canvas fits with 48 px to spare on every side, as the mac viewport does (view size minus 96).
    constexpr double margin = 96.0;
    zoom_ = std::clamp(std::min(std::max(1.0, width() - margin) / document_->canvasSize.width(),
                                std::max(1.0, height() - margin) / document_->canvasSize.height()),
                       0.001, 32.0);
    fitPending_ = false;
    panOffset_ = {};
    emit zoomChanged(zoom_);
    emit viewportChanged();
    update();
}

void CanvasWidget::restoreViewState(const EditorSession::ViewState &state)
{
    if (!state.valid || !document_) return;
    if (state.fit) { fitCanvas(); return; }
    zoom_ = std::clamp(state.zoom, 0.001, 32.0);
    panOffset_ = state.pan;
    fitPending_ = false;
    emit zoomChanged(zoom_);
    emit viewportChanged();
    update();
}

void CanvasWidget::actualPixels()
{
    zoomTo(1.0, rect().center());
}

// Keyboard and menu zoom steps through fixed levels rather than a fixed ratio (mac CanvasViewport.keyboardZoomLevels).
double CanvasWidget::keyboardZoomTarget(double zoom, int step)
{
    static constexpr double levels[] = {0.125, 1.0 / 6.0, 0.25, 1.0 / 3.0, 0.5, 2.0 / 3.0, 1, 1.25, 1.5, 2, 3, 4, 5, 6, 8, 12, 16};
    if (step == 0) return zoom;
    const double tolerance = std::max(1e-9, std::abs(zoom) * 1e-9);
    if (step > 0) {
        for (double level : levels) if (level > zoom + tolerance) return level;
        return zoom;
    }
    for (int i = int(std::size(levels)) - 1; i >= 0; --i) if (levels[i] < zoom - tolerance) return levels[i];
    return zoom;
}

void CanvasWidget::zoomIn()
{
    zoomTo(keyboardZoomTarget(zoom_, 1), rect().center());
}

void CanvasWidget::zoomOut()
{
    zoomTo(keyboardZoomTarget(zoom_, -1), rect().center());
}

void CanvasWidget::zoomTo(double value, const QPointF &anchor)
{
    if (!document_ || !std::isfinite(value)) return;
    const QRectF before = canvasRect();
    const QPointF documentPoint = (anchor - before.topLeft()) / zoom_;
    zoom_ = std::clamp(value, .001, 32.0);
    fitPending_ = false;
    const QSizeF shown(document_->canvasSize.width() * zoom_, document_->canvasSize.height() * zoom_);
    const QPointF centered((width() - shown.width()) / 2.0, (height() - shown.height()) / 2.0);
    panOffset_ = anchor - documentPoint * zoom_ - centered;
    emit zoomChanged(zoom_);
    emit viewportChanged();
    update();
}

QRectF CanvasWidget::canvasRect() const
{
    if (!document_) return {};
    const QSizeF size(document_->canvasSize.width() * zoom_, document_->canvasSize.height() * zoom_);
    return QRectF(QPointF(std::floor((width() - size.width()) / 2.0), std::floor((height() - size.height()) / 2.0)) + panOffset_, size);
}

std::optional<QPointF> CanvasWidget::documentPointAt(const QPointF &widgetPoint) const
{
    if (!document_) return std::nullopt;
    const QRectF shown = canvasRect();
    if (!shown.contains(widgetPoint)) return std::nullopt;
    return (widgetPoint - shown.topLeft()) / zoom_;
}

QRectF CanvasWidget::selectedLayersBounds() const
{
    QRectF result;
    bool first = true;
    if (!document_) return result;
    const QSet<QUuid> targets = transformLayerIds();
    for (const Layer &layer : document_->layers) {
        if (!targets.contains(layer.id)) continue;
        const LayerTransform &placement = layer.transform;
        QTransform transform;
        transform.translate(placement.center().x(), placement.center().y());
        transform.rotate(placement.rotation);
        const QRectF local(-placement.size.width() / 2.0, -placement.size.height() / 2.0,
                           placement.size.width(), placement.size.height());
        const QRectF bounds = transform.mapRect(local);
        result = first ? bounds : result.united(bounds);
        first = false;
    }
    return result;
}

QSet<QUuid> CanvasWidget::transformLayerIds() const
{
    QSet<QUuid> result;
    if (!document_) return result;
    for (const Layer &layer : document_->layers) {
        if (layer.group || layer.image.isNull() || !layer.transform.isValid()) continue;
        bool visible = layer.visible, selected = selectedLayerIds_.contains(layer.id);
        std::optional<QUuid> parent = layer.parentId;
        QSet<QUuid> visited;
        while (parent && !visited.contains(*parent)) {
            visited.insert(*parent);
            const auto it = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [&](const Layer &candidate) { return candidate.id == *parent; });
            if (it == document_->layers.cend()) { visible = false; break; }
            visible = visible && it->visible;
            selected = selected || selectedLayerIds_.contains(it->id);
            parent = it->parentId;
        }
        if (visible && selected) result.insert(layer.id);
    }
    return result;
}

bool CanvasWidget::transformsAsGroup() const
{
    if (!document_) return false;
    if (selectedLayerIds_.size() > 1) return true;
    if (!document_->activeLayerId) return false;
    const auto it = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [this](const Layer &layer) { return layer.id == *document_->activeLayerId; });
    return it != document_->layers.cend() && it->group;
}

void CanvasWidget::drawCheckerboard(QPainter &painter, const QRectF &area) const
{
    constexpr int tile = 12;
    painter.save();
    painter.setClipRect(area);
    painter.fillRect(area, QColor(211, 211, 211));
    painter.setBrush(QColor(238, 238, 238));
    painter.setPen(Qt::NoPen);
    const int left = int(std::floor(area.left() / tile)) * tile;
    const int top = int(std::floor(area.top() / tile)) * tile;
    for (int y = top; y < area.bottom(); y += tile) {
        for (int x = left; x < area.right(); x += tile) {
            if (((x / tile) + (y / tile)) % 2 == 0) painter.drawRect(x, y, tile, tile);
        }
    }
    painter.restore();
}

void CanvasWidget::setShowsDistances(bool shown)
{
    showsDistances_ = shown;
    if (!shown && !distanceLines_.isEmpty()) { distanceLines_.clear(); update(); }
}

QVector<QRectF> CanvasWidget::layerBoxes(const QSet<QUuid> &excluding) const
{
    QVector<QRectF> boxes;
    if (!document_) return boxes;
    for (const Layer &layer : document_->layers)
        if (!layer.group && !layer.image.isNull() && !excluding.contains(layer.id) && LayerRenderer::effectivelyVisible(*document_, layer))
            boxes.push_back(transformedBounds(layer.transform));
    return boxes;
}

void CanvasWidget::updateMovingDistances(const QRectF &box, const QSet<QUuid> &moving)
{
    // Only a move: a resize or turn shows its size or angle instead (mac 8fb163e).
    if (!showsDistances_ || !document_ || transformDrag_ != TransformDrag::Move) { distanceLines_.clear(); return; }
    distanceLines_ = LayerDistances::moving(box, layerBoxes(moving), QSizeF(document_->canvasSize));
}

void CanvasWidget::updateHoverDistances(Qt::KeyboardModifiers modifiers)
{
    // The Move tool with Ctrl held, between drags: the gaps from the selected layers to the layer under the pointer, or
    // to the canvas's edges (macOS's Command).
    QVector<DistanceLine> lines;
    if (showsDistances_ && document_ && tool_ == Tool::Move && transformDrag_ == TransformDrag::None && modifiers.testFlag(Qt::ControlModifier)
        && cursorDocument_ && document_->activeLayerId) {
        QSet<QUuid> selected = selectedLayerIds_;
        selected.insert(*document_->activeLayerId);
        QRectF box;
        if (transformsAsGroup()) box = selectedLayersBounds();
        else for (const Layer &layer : document_->layers) if (layer.id == *document_->activeLayerId && !layer.group && !layer.image.isNull()) box = transformedBounds(layer.transform);
        if (!box.isEmpty()) {
            std::optional<QRectF> under;
            for (const QRectF &other : layerBoxes(selected)) if (other.contains(*cursorDocument_)) under = other; // the top one there
            lines = LayerDistances::between(box, under.value_or(QRectF(QPointF(), QSizeF(document_->canvasSize))));
        }
    }
    if (lines != distanceLines_) { distanceLines_ = lines; update(); }
}

bool CanvasWidget::nearRotationCorner(const QRectF &box, const QPointF &point) const
{
    if (box.contains(point)) return false;
    const double reach = 26.0 / zoom_;
    for (const QPointF corner : {box.topLeft(), box.topRight(), box.bottomLeft(), box.bottomRight()})
        if (QLineF(point, corner).length() <= reach) return true;
    return false;
}

double CanvasWidget::cornerAngle(const QRectF &box, const QPointF &point)
{
    QPointF nearest = box.topLeft();
    for (const QPointF corner : {box.topLeft(), box.topRight(), box.bottomLeft(), box.bottomRight()})
        if (QLineF(point, corner).length() < QLineF(point, nearest).length()) nearest = corner;
    // Counterclockwise from the right, with y up, as the pointer is drawn.
    return std::atan2(-(nearest.y() - box.center().y()), nearest.x() - box.center().x());
}

QCursor CanvasWidget::rotationCursor(double angle)
{
    // A curved double arrow wrapped round the corner, turned to face out of it: white under black, three quarters of
    // its first size so it sits level with the corner resize arrows (mac 90e7948, 1315aae). One per sixteenth of a turn.
    constexpr int steps = 16;
    const int step = ((int(std::round(angle / (2 * M_PI) * steps)) % steps) + steps) % steps;
    static QHash<int, QCursor> cache;
    if (const auto it = cache.constFind(step); it != cache.cend()) return *it;
    const double turn = double(step) / steps * 2 * M_PI;
    constexpr int size = 28;
    QPixmap image(size, size);
    image.fill(Qt::transparent);
    {
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        p.translate(size / 2.0, size / 2.0);
        p.rotate(-turn * 180 / M_PI); // y down: counterclockwise is negative
        const double scale = .75, radius = 10.5 * scale, sweep = M_PI / 4.4;
        const QPointF center(-6.5 * scale, 0);
        QPainterPath arc;
        arc.moveTo(center + QPointF(std::cos(-sweep), std::sin(-sweep)) * radius);
        for (int i = 1; i <= 24; ++i) { const double a = -sweep + 2 * sweep * i / 24; arc.lineTo(center + QPointF(std::cos(a), std::sin(a)) * radius); }
        QPainterPath heads;
        for (const double end : {-sweep, sweep}) {
            const QPointF base = center + QPointF(std::cos(end), std::sin(end)) * radius;
            const double sign = end > 0 ? 1 : -1;
            const QPointF along(-std::sin(end) * sign, std::cos(end) * sign), side(-along.y(), along.x());
            heads.moveTo(base + along * 5.5 * scale);
            heads.lineTo(base + side * 3.6 * scale);
            heads.lineTo(base - side * 3.6 * scale);
            heads.closeSubpath();
        }
        QPen white(Qt::white, 4.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.strokePath(arc, white);
        white.setWidthF(2.6); p.setPen(white); p.setBrush(Qt::white); p.drawPath(heads);
        p.strokePath(arc, QPen(Qt::black, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.fillPath(heads, Qt::black);
    }
    const QCursor cursor(image, size / 2, size / 2);
    cache.insert(step, cursor);
    return cursor;
}

std::optional<CanvasWidget::DragOutSize> CanvasWidget::dragOutSize() const
{
    if (transformReadout_ && transformDrag_ != TransformDrag::None) return transformReadout_;
    const auto farthest = [](const QVector<QPointF> &points, QPointF anchor) {
        QPointF best = points.first();
        for (const QPointF &p : points) if (QLineF(p, anchor).length() > QLineF(best, anchor).length()) best = p;
        return best;
    };
    if (creationDragging_ && tool_ == Tool::Shape) {
        if (shapeKind_ == ShapeKind::Line) {
            QPointF end = creationCurrent_;
            if (creationSquare_) {
                const double dx = end.x() - creationAnchor_.x(), dy = end.y() - creationAnchor_.y();
                const double angle = std::round(std::atan2(dy, dx) / (M_PI / 4.0)) * (M_PI / 4.0), length = std::hypot(dx, dy);
                end = creationAnchor_ + QPointF(std::cos(angle) * length, std::sin(angle) * length);
            }
            return DragOutSize{QStringLiteral("%1 px").arg(qRound(QLineF(creationAnchor_, end).length())), end, true, true};
        }
        const QRectF rect = dragBox(creationAnchor_, creationCurrent_, creationSquare_, creationFromCenter_);
        return DragOutSize{QStringLiteral("%1 × %2 px").arg(qRound(rect.width())).arg(qRound(rect.height())),
                           farthest({rect.topLeft(), rect.topRight(), rect.bottomLeft(), rect.bottomRight()}, creationAnchor_), false, true};
    }
    if (const auto draft = marqueeDraft()) {
        const QRectF rect(*draft);
        return DragOutSize{QStringLiteral("%1 × %2 px").arg(draft->width()).arg(draft->height()),
                           farthest({rect.topLeft(), rect.topRight(), rect.bottomLeft(), rect.bottomRight()}, QPointF(selectionAnchor_))};
    }
    return std::nullopt;
}

void CanvasWidget::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    if (document_) fitPending_ = false;
    if(gpuViewport_&&!gpuViewport_->isHidden()){gpuViewport_->update();return;}
    QPainter painter(this);
    paintCanvas(painter);
}

void CanvasWidget::paintCanvas(QPainter &painter)
{
    // The surround follows the theme: a quiet near-black on a dark scheme, a neutral gray on a light one, so the picture
    // is judged against the same tones as the rest of the window.
    const QColor window = palette().color(QPalette::Window), text = palette().color(QPalette::WindowText);
    const bool darkScheme = window.lightnessF() < .5;
    // Light's surround is 86% white (mac a16222a), lighter than it was, so the canvas reads as the brightest thing.
    painter.fillRect(rect(), canvasOnly_ ? QColor(Qt::black) : darkScheme ? theme::mix(window, Qt::black, .05) : QColor(219, 219, 219));
    if (!document_) {
        painter.setPen(theme::mix(text, window, .3));
        painter.drawText(rect(), Qt::AlignCenter, tr("Open a Compositor .comp project"));
        return;
    }

    const QRectF target = canvasRect();
    painter.setRenderHint(QPainter::Antialiasing, true);
    drawCheckerboard(painter, target);
    if (renderDirty_ || renderedDocument_.size() != document_->canvasSize) {
        if (renderedDocument_.isNull() || renderedDocument_.size() != document_->canvasSize) {
            Document snapshot = *document_;
            applyPreviewState(snapshot);
            renderedDocument_ = LayerRenderer::flattened(snapshot, RenderPurpose::Display);
            if (!DeepImage::isDeep(renderedDocument_)) renderedDocument_ = renderedDocument_.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
            lastRendered_.reset();
            renderDirty_ = false;
        } else startBackgroundRender();
    }
    // Worked out in device pixels, so a scaled display (125%, 150%, 200%) is as sharp as an unscaled one: the reduction
    // matches what the screen shows, and a whole number of device pixels per image pixel is drawn without smoothing.
    const double deviceScale = zoom_ * devicePixelRatioF();
    QImage displaySource=renderedDocument_;
    if(proofProfile_){if(proofCache_.isNull()||proofSourceKey_!=renderedDocument_.cacheKey()){proofCache_=CMYK::proof(renderedDocument_,*proofProfile_,gamutWarning_,proofEnabled_);proofSourceKey_=renderedDocument_.cacheKey();}displaySource=proofCache_;}
    const QImage reduced = !proofProfile_ && renderedDocument_.format() == QImage::Format_RGBA8888_Premultiplied
        ? reducedDisplay(DownsampleCache::levelForFactor(deviceScale)) : DownsampleCache::shared().image(displaySource,deviceScale);
    if(displayImageKey_!=reduced.cacheKey()) {displayImageCache_=DeepImage::dithered(reduced);displayImageKey_=reduced.cacheKey();}
    const QImage &displayImage=displayImageCache_;
    painter.save();
    painter.setClipRect(target);
    painter.translate(target.topLeft());
    painter.scale(zoom_, zoom_);
    const bool wholeDevicePixels = std::abs(deviceScale - std::round(deviceScale)) < 1e-3;
    painter.setRenderHint(QPainter::SmoothPixmapTransform, deviceScale < 2.0 && !wholeDevicePixels);
    painter.drawImage(QRectF(QPointF(), QSizeF(document_->canvasSize)), displayImage);
    painter.restore();

    // Match the source editor's document-pixel grid: it is optional and only
    // becomes useful once an individual pixel spans at least eight view pixels.
    if (showPixelGrid_ && zoom_ >= 8.0) {
        painter.save();
        painter.setClipRect(target);
        painter.setPen(QPen(QColor(140, 140, 140, 115), 0));   // one device pixel, however the display is scaled
        const QRectF visible = target.intersected(rect());
        const int firstColumn = std::max(0, int(std::ceil((visible.left() - target.left()) / zoom_)));
        const int lastColumn = std::min(document_->canvasSize.width(),
                                        int(std::floor((visible.right() - target.left()) / zoom_)));
        const int firstRow = std::max(0, int(std::ceil((visible.top() - target.top()) / zoom_)));
        const int lastRow = std::min(document_->canvasSize.height(),
                                    int(std::floor((visible.bottom() - target.top()) / zoom_)));
        for (int column = firstColumn; column <= lastColumn; ++column) {
            const qreal x = target.left() + column * zoom_;
            painter.drawLine(QPointF(x, visible.top()), QPointF(x, visible.bottom()));
        }
        for (int row = firstRow; row <= lastRow; ++row) {
            const qreal y = target.top() + row * zoom_;
            painter.drawLine(QPointF(visible.left(), y), QPointF(visible.right(), y));
        }
        painter.restore();
    }

    if (session_ && session_->showsGrid()) {
        painter.save();
        painter.setClipRect(target);
        const LayoutGrid &grid = session_->layoutGrid();
        const GridAppearance &look = session_->gridAppearance();
        QColor base = look.color();
        const double subdivisionGap = grid.step() * zoom_;
        if (subdivisionGap >= 4.0) {
            QColor sub = base; sub.setAlphaF(look.subdivisionAlpha());
            QPen subPen(sub, 1.0);
            subPen.setDashPattern({1.0, 2.0});
            painter.setPen(subPen);
            for (double x : grid.lines(document_->canvasSize.width())) {
                if (!grid.isMajor(x)) {
                    const double vx = target.left() + x * zoom_;
                    painter.drawLine(QPointF(vx, target.top()), QPointF(vx, target.bottom()));
                }
            }
            for (double y : grid.lines(document_->canvasSize.height())) {
                if (!grid.isMajor(y)) {
                    const double vy = target.top() + y * zoom_;
                    painter.drawLine(QPointF(target.left(), vy), QPointF(target.right(), vy));
                }
            }
        }
        QColor major = base; major.setAlphaF(look.majorAlpha());
        QPen majorPen(major, 1.0);
        if (!look.dashes().isEmpty()) majorPen.setDashPattern(look.dashes());
        painter.setPen(majorPen);
        for (double x : grid.lines(document_->canvasSize.width())) {
            if (grid.isMajor(x)) {
                const double vx = target.left() + x * zoom_;
                painter.drawLine(QPointF(vx, target.top()), QPointF(vx, target.bottom()));
            }
        }
        for (double y : grid.lines(document_->canvasSize.height())) {
            if (grid.isMajor(y)) {
                const double vy = target.top() + y * zoom_;
                painter.drawLine(QPointF(target.left(), vy), QPointF(target.right(), vy));
            }
        }
        painter.restore();
    }

    if (document_->selection) {
        const QImage mask = document_->selection->convertToFormat(QImage::Format_Grayscale8);
        const QPointF selectionShift = QPointF(pixelDragOffset_) * zoom_;
        painter.save();
        painter.setClipRect(target);
        painter.setOpacity(0.14);
        painter.setCompositionMode(QPainter::CompositionMode_Screen);
        painter.drawImage(target.translated(selectionShift), mask);
        painter.restore();
        if (selectionOutlineKey_ != mask.cacheKey()) {
            selectionOutlineKey_ = mask.cacheKey(); selectionOutline_ = {};
            const auto selected = [&mask](int x, int y) { return x >= 0 && y >= 0 && x < mask.width() && y < mask.height() && mask.constScanLine(y)[x] >= 128; };
            for (int y = 0; y < mask.height(); ++y) for (int x = 0; x < mask.width(); ++x) if (selected(x, y)) {
                const QPointF base(x, y);
                if (!selected(x, y - 1)) { selectionOutline_.moveTo(base); selectionOutline_.lineTo(base + QPointF(1, 0)); }
                if (!selected(x + 1, y)) { selectionOutline_.moveTo(base + QPointF(1, 0)); selectionOutline_.lineTo(base + QPointF(1, 1)); }
                if (!selected(x, y + 1)) { selectionOutline_.moveTo(base + QPointF(1, 1)); selectionOutline_.lineTo(base + QPointF(0, 1)); }
                if (!selected(x - 1, y)) { selectionOutline_.moveTo(base + QPointF(0, 1)); selectionOutline_.lineTo(base); }
            }
        }
        QTransform selectionTransform; selectionTransform.translate(target.left() + selectionShift.x(), target.top() + selectionShift.y()); selectionTransform.scale(zoom_, zoom_);
        const QPainterPath outline = selectionTransform.map(selectionOutline_);
        // Show Extras off hides the ants; the selection still limits edits (mac bb5c8cc).
        if (!outline.isEmpty() && (!session_ || session_->showsSelectionEdges())) {
            painter.setBrush(Qt::NoBrush); painter.setPen(QPen(Qt::white, 1)); painter.drawPath(outline);
            QPen ants(Qt::black, 1); ants.setDashPattern({4, 4}); ants.setDashOffset((QDateTime::currentMSecsSinceEpoch() / 120) % 8);
            painter.setPen(ants); painter.drawPath(outline);
        }
    }
    if (filterPoint_) {
        // A crosshair in a ring, white over a dark outline, where the light is.
        const QPointF at = target.topLeft() + *filterPoint_ * zoom_;
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        for (const auto &[color, width] : {std::pair{QColor(0, 0, 0, 150), 3.0}, {QColor(Qt::white), 1.5}}) {
            painter.setPen(QPen(color, width)); painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(at, 9, 9);
            painter.drawLine(at - QPointF(14, 0), at - QPointF(4, 0)); painter.drawLine(at + QPointF(4, 0), at + QPointF(14, 0));
            painter.drawLine(at - QPointF(0, 14), at - QPointF(0, 4)); painter.drawLine(at + QPointF(0, 4), at + QPointF(0, 14));
        }
        painter.restore();
    }
    if (samplingColor_ && showSampleRing_ && cursorDocument_) {
        const QPointF center = target.topLeft() + *cursorDocument_ * zoom_ + QPointF(42, -42);
        const QRectF ring(center.x() - 34, center.y() - 34, 68, 68);
        painter.save(); painter.setRenderHint(QPainter::Antialiasing); painter.setPen(QPen(QColor(35,35,35), 5)); painter.setBrush(Qt::NoBrush); painter.drawEllipse(ring);
        painter.setClipRect(QRectF(ring.left(), ring.top(), ring.width(), ring.height()/2)); painter.setPen(QPen(sampleCurrent_, 12)); painter.drawEllipse(ring.adjusted(8,8,-8,-8));
        painter.setClipRect(QRectF(ring.left(), ring.center().y(), ring.width(), ring.height()/2)); painter.setPen(QPen(sampleOriginal_, 12)); painter.drawEllipse(ring.adjusted(8,8,-8,-8)); painter.restore();
    }
    painter.setPen(QColor(0, 0, 0, 180));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(target);

    painter.save(); painter.setPen(QPen(QColor(255, 45, 160, 210), 1));
    if (snapGuideX_) { const double x = target.left() + *snapGuideX_ * zoom_; painter.drawLine(QPointF(x, target.top()), QPointF(x, target.bottom())); }
    if (snapGuideY_) { const double y = target.top() + *snapGuideY_ * zoom_; painter.drawLine(QPointF(target.left(), y), QPointF(target.right(), y)); }
    painter.restore();

    if (session_ && (session_->showsGuides() || session_->guideDrag())) {
        painter.save();
        painter.setPen(QPen(QColor(0, 255, 255, 230), 1));
        for (const CanvasGuide &guide : session_->displayedGuides()) {
            if (guide.axis == CanvasGuide::Axis::Vertical) {
                const double x = target.left() + guide.position * zoom_;
                painter.drawLine(QPointF(x, 0), QPointF(x, height()));
            } else {
                const double y = target.top() + guide.position * zoom_;
                painter.drawLine(QPointF(0, y), QPointF(width(), y));
            }
        }
        painter.restore();
    }

    if (visibleCropCorners()) paintCropCorners(painter, target);
    else if (tool_ == Tool::Crop) {
        const QRectF crop = cropRect_.value_or(QRectF(QPointF(), QSizeF(document_->canvasSize))).normalized();
        const QRectF box(target.topLeft() + crop.topLeft() * zoom_, crop.size() * zoom_);
        painter.save();
        QPainterPath shade; shade.addRect(target); QPainterPath opening; opening.addRect(box); shade = shade.subtracted(opening);
        painter.fillPath(shade, QColor(0, 0, 0, 125));
        painter.setBrush(Qt::NoBrush); painter.setPen(QPen(QColor(238, 242, 247), 1)); painter.drawRect(box);
        painter.setPen(QPen(QColor(238, 242, 247, 100), 1));
        painter.drawLine(QPointF(box.left() + box.width() / 3, box.top()), QPointF(box.left() + box.width() / 3, box.bottom()));
        painter.drawLine(QPointF(box.left() + box.width() * 2 / 3, box.top()), QPointF(box.left() + box.width() * 2 / 3, box.bottom()));
        painter.drawLine(QPointF(box.left(), box.top() + box.height() / 3), QPointF(box.right(), box.top() + box.height() / 3));
        painter.drawLine(QPointF(box.left(), box.top() + box.height() * 2 / 3), QPointF(box.right(), box.top() + box.height() * 2 / 3));
        painter.setBrush(QColor(245, 249, 255)); painter.setPen(QPen(QColor(36, 145, 255), 1));
        constexpr qreal handle = 7;
        const QPointF points[] = {box.topLeft(), QPointF(box.center().x(), box.top()), box.topRight(), QPointF(box.right(), box.center().y()),
                                  box.bottomRight(), QPointF(box.center().x(), box.bottom()), box.bottomLeft(), QPointF(box.left(), box.center().y())};
        for (const QPointF &point : points) painter.drawRect(QRectF(point.x() - handle / 2, point.y() - handle / 2, handle, handle));
        painter.restore();
    }

    const bool distortionActive = pendingDistortion_ || (movingLayer_ && transformDrag_ == TransformDrag::Distort);
    if (distortionActive) {
        QPolygonF polygon;
        for (const QPointF &point : distortionCorners_) polygon << target.topLeft() + point * zoom_;
        painter.save(); painter.setBrush(Qt::NoBrush); painter.setPen(QPen(QColor(36, 145, 255), 1.15)); painter.drawPolygon(polygon);
        painter.setPen(QPen(QColor(232, 244, 255), 1)); painter.setBrush(QColor(245, 249, 255));
        for (const QPointF &point : polygon) painter.drawRect(QRectF(point.x() - 3, point.y() - 3, 6, 6));
        for (int i = 0; i < 4; ++i) { const QPointF midpoint = (polygon[i] + polygon[(i + 1) % 4]) / 2; painter.drawRect(QRectF(midpoint.x() - 3, midpoint.y() - 3, 6, 6)); }
        painter.restore();
    }
    if (warp_) paintWarp(painter, target);
    const QRectF groupBounds = !distortionActive && !warp_ && transformControlsVisible() && transformsAsGroup() && !transformMask_ ? selectedLayersBounds() : QRectF();
    if (!groupBounds.isEmpty()) {
        painter.save();
        const QRectF box(target.topLeft() + groupBounds.topLeft() * zoom_, groupBounds.size() * zoom_);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(36, 145, 255), 1.15));
        painter.drawRect(box);
        painter.setPen(QPen(QColor(232, 244, 255), 1.0));
        painter.setBrush(QColor(245, 249, 255));
        constexpr qreal handle = 6.0;
        const QPointF points[] = {box.topLeft(), box.topRight(), box.bottomLeft(), box.bottomRight(),
                                  QPointF(box.center().x(), box.top()), QPointF(box.center().x(), box.bottom()),
                                  QPointF(box.left(), box.center().y()), QPointF(box.right(), box.center().y())};
        for (const QPointF &point : points) painter.drawRect(QRectF(point.x() - handle / 2, point.y() - handle / 2, handle, handle));
        // No handle above the box: rotation is from just outside any corner (mac 90e7948).
        painter.restore();
    } else if (!distortionActive && !warp_ && transformControlsVisible() && document_->activeLayerId) {
        const auto it = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [this](const Layer &layer) {
            return layer.id == *document_->activeLayerId;
        });
        if (it != document_->layers.cend() && !it->group && !it->image.isNull()) {
            const LayerTransform displayed=transformMask_?it->maskPlacement.value_or(it->transform):it->transform;
            painter.save();
            const QPointF center = target.topLeft() + displayed.center() * zoom_;
            painter.translate(center);
            painter.rotate(displayed.rotation);
            const QSizeF size = displayed.size * zoom_;
            QRectF box(-size.width() / 2.0, -size.height() / 2.0, size.width(), size.height());
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor(36, 145, 255), 1.15));
            painter.drawRect(box);
            painter.setPen(QPen(QColor(232, 244, 255), 1.0));
            painter.setBrush(QColor(245, 249, 255));
            constexpr qreal handle = 6.0;
            const QPointF points[] = {box.topLeft(), box.topRight(), box.bottomLeft(), box.bottomRight(),
                                      QPointF(box.center().x(), box.top()), QPointF(box.center().x(), box.bottom()),
                                      QPointF(box.left(), box.center().y()), QPointF(box.right(), box.center().y())};
            for (const QPointF &point : points) painter.drawRect(QRectF(point.x() - handle / 2, point.y() - handle / 2, handle, handle));
            painter.restore();
        }
    }
    if (selectionDragging_) {
        const QRect selection = marqueeRect(QGuiApplication::keyboardModifiers());
        const QRectF shown(target.topLeft() + QPointF(selection.topLeft()) * zoom_, QSizeF(selection.size()) * zoom_);
        painter.setBrush(QColor(30, 130, 230, 35));
        painter.setPen(QPen(QColor(235, 242, 250), 1, Qt::DashLine));
        if (tool_ == Tool::Marquee && ellipticalMarquee_) painter.drawEllipse(shown); else painter.drawRect(shown);
    }
    if (!lassoPoints_.isEmpty()) {
        QPolygonF shown;
        for (const QPointF &point : lassoPoints_) shown << target.topLeft() + point * zoom_;
        painter.setBrush(QColor(30, 130, 230, 25));
        painter.setPen(QPen(QColor(235, 242, 250), 1, Qt::DashLine));
        painter.drawPolygon(shown);
    }
    if (creationDragging_ || (tool_ == Tool::Gradient && pendingGradient_)) {
        const QPointF gradientStart = creationDragging_ ? creationAnchor_ : pendingGradient_->first;
        const QPointF gradientEnd = creationDragging_ ? creationCurrent_ : pendingGradient_->second;
        const QRectF creationRect = dragBox(creationAnchor_, creationCurrent_, creationSquare_, creationFromCenter_);
        const QPointF first = target.topLeft() + (tool_ == Tool::Gradient ? gradientStart : creationRect.topLeft()) * zoom_;
        const QPointF last = target.topLeft() + (tool_ == Tool::Gradient ? gradientEnd : creationRect.bottomRight()) * zoom_;
        if (tool_ == Tool::Gradient) {
            painter.drawLine(first, last); painter.drawEllipse(first, 3, 3); painter.drawEllipse(last, 3, 3);
        } else if (tool_ == Tool::Shape && shapeKind_ == ShapeKind::Line) {
            QPointF lineStart = creationAnchor_;
            QPointF lineEnd = creationCurrent_;
            if (creationSquare_) {
                const double dx = lineEnd.x() - lineStart.x();
                const double dy = lineEnd.y() - lineStart.y();
                const double angle = std::round(std::atan2(dy, dx) / (M_PI / 4.0)) * (M_PI / 4.0);
                const double len = std::hypot(dx, dy);
                lineEnd = QPointF(lineStart.x() + std::cos(angle) * len, lineStart.y() + std::sin(angle) * len);
            }
            const QPointF p1 = target.topLeft() + lineStart * zoom_;
            const QPointF p2 = target.topLeft() + lineEnd * zoom_;
            const double thickness = std::max(1.0, shapeLineWidth_ * zoom_);
            drawShapeLine(painter, p1, p2, thickness, shapeDraftFill_, shapeLineStyle_, shapeLineCap_);
        } else if (tool_ == Tool::Shape) {
            // The shape as it will be: its fill and, for a rectangle or ellipse, its inside stroke, shown while the box
            // is still being dragged (mac 503bda6, e63b825).
            const QRectF box = QRectF(first, last).normalized();
            QPainterPath path;
            if (shapeKind_ == ShapeKind::Ellipse) path.addEllipse(box);
            else path = rectanglePath(box, shapeCornerRadius_ * zoom_, shapeSmoothing_);
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            fillShape(painter, path, shapeDraftFill_, shapeDraftStroke_,
                      std::min(shapeDraftStrokeWidth_ * zoom_, std::min(box.width(), box.height()) / 2));
            painter.restore();
        } else {
            const QRectF box(first, last);
            if (shapeKind_ == ShapeKind::Ellipse || (tool_ != Tool::Shape && ellipticalShape_)) {
                painter.drawEllipse(box.normalized());
            } else if (tool_ == Tool::Shape && shapeCornerRadius_ > 0) {
                const double radius = std::min({shapeCornerRadius_ * zoom_, box.width() / 2.0, box.height() / 2.0});
                painter.drawRoundedRect(box.normalized(), radius, radius);
            } else {
                painter.drawRect(box.normalized());
            }
        }
    }
    // The Move tool's pixel gaps: a line with an end bar at each side and its length in a label on it, the same size at
    // any zoom (mac 8fb163e drawDistances).
    if (!distanceLines_.isEmpty()) {
        const QColor pink(255, 45, 85);
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(QPen(pink, 1));
        const auto ends = [&](const DistanceLine &line) {
            const QPointF a = line.horizontal ? QPointF(line.from, line.across) : QPointF(line.across, line.from);
            const QPointF b = line.horizontal ? QPointF(line.to, line.across) : QPointF(line.across, line.to);
            return std::pair{target.topLeft() + a * zoom_, target.topLeft() + b * zoom_};
        };
        for (const DistanceLine &line : std::as_const(distanceLines_)) {
            const auto [start, end] = ends(line);
            painter.drawLine(start, end);
            for (const QPointF point : {start, end})
                painter.drawLine(line.horizontal ? QLineF(point.x(), point.y() - 4, point.x(), point.y() + 4) : QLineF(point.x() - 4, point.y(), point.x() + 4, point.y()));
        }
        QFont font = painter.font(); font.setPixelSize(11); font.setWeight(QFont::Medium);
        painter.setFont(font);
        painter.setRenderHint(QPainter::Antialiasing);
        for (const DistanceLine &line : std::as_const(distanceLines_)) {
            const auto [start, end] = ends(line);
            const QString text = QStringLiteral("%1 px").arg(qRound(line.length()));
            const QSizeF size = QFontMetricsF(font).size(Qt::TextSingleLine, text);
            const QRectF label((start.x() + end.x()) / 2 - size.width() / 2 - 5, (start.y() + end.y()) / 2 - size.height() / 2 - 2, size.width() + 10, size.height() + 4);
            painter.setPen(Qt::NoPen); painter.setBrush(pink); painter.drawRoundedRect(label, 4, 4);
            painter.setPen(Qt::white); painter.drawText(label, Qt::AlignCenter, text);
        }
        painter.restore();
    }
    // The size (or angle) of what's being dragged out, in a dark label just above and right of the point being dragged,
    // the other side of it near the view's edge (mac de6837b drawDragOutSize).
    if (const auto readout = dragOutSize()) {
        const QPointF corner = target.topLeft() + readout->corner * zoom_;
        QFont font = painter.font(); font.setPixelSize(11); font.setWeight(QFont::Medium); font.setStyleHint(QFont::Monospace);
        painter.save();
        painter.setFont(font);
        const QSizeF text = QFontMetricsF(font).size(Qt::TextSingleLine, readout->text);
        QRectF label(corner.x() + 14, corner.y() - 14 - (text.height() + 6), text.width() + 12, text.height() + 6);
        if (label.right() > width() - 4) label.moveLeft(corner.x() - 14 - label.width());
        if (label.top() < 4) label.moveTop(corner.y() + 14);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen); painter.setBrush(QColor::fromRgbF(.12f, .12f, .12f, .9f));
        painter.drawRoundedRect(label, 4, 4);
        painter.setPen(Qt::white);
        painter.drawText(label, Qt::AlignCenter, readout->text);
        painter.restore();
    }
    if (cloneSource_ && tool_ == Tool::Clone) {
        const QPointF point = target.topLeft() + *cloneIndicatorPosition() * zoom_;
        painter.setPen(QPen(QColor(245, 245, 245), 1)); painter.drawLine(point + QPointF(-7, 0), point + QPointF(7, 0)); painter.drawLine(point + QPointF(0, -7), point + QPointF(0, 7));
    }
    if (cursorDocument_ && !filterPoint_ && !pickerSampling_ && (tool_ == Tool::Brush || tool_ == Tool::Eraser || tool_ == Tool::Healing || tool_ == Tool::Clone || tool_ == Tool::Blur)) {
        const QPointF center = target.topLeft() + *cursorDocument_ * zoom_;
        const qreal diameter = brushDiameter_ * zoom_;
        if (tool_ == Tool::Clone && cloneSource_ && !renderedDocument_.isNull() && diameter >= 2 && diameter <= 1200) {
            // What one click would stamp: the pixels at the source, through the tip.
            const QPointF source = (cloneOffset_ && cloneAligned_) ? *cursorDocument_ + *cloneOffset_ : (brushDrawing_ && cloneOffset_ ? *cursorDocument_ + *cloneOffset_ : *cloneSource_);
            const int side = qMax(2, qRound(diameter));
            QImage preview(side, side, QImage::Format_ARGB32_Premultiplied); preview.fill(Qt::transparent);
            { QPainter p(&preview); p.setRenderHint(QPainter::SmoothPixmapTransform, true);
              const double span = side / zoom_;
              p.drawImage(QRectF(0, 0, side, side), renderedDocument_, QRectF(source.x() - span / 2, source.y() - span / 2, span, span));
              QRadialGradient tip(side / 2.0, side / 2.0, side / 2.0);
              const double h = std::clamp(brushHardness_, 0.0, 0.999);
              tip.setColorAt(0, Qt::white); tip.setColorAt(h, Qt::white); tip.setColorAt(1, QColor(255, 255, 255, 0));
              p.setCompositionMode(QPainter::CompositionMode_DestinationIn); p.fillRect(preview.rect(), tip); }
            painter.save(); painter.setOpacity(std::clamp(brushOpacity_, 0.0, 1.0));
            painter.drawImage(QPointF(center.x() - side / 2.0, center.y() - side / 2.0), preview); painter.restore();
        }
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(245, 245, 245, 210), 1));
        painter.drawEllipse(center, diameter / 2, diameter / 2);
        painter.setPen(QPen(QColor(20, 20, 20, 190), 1));
        painter.drawEllipse(center, diameter / 2 + 1, diameter / 2 + 1);
        if (hardnessRing_ && *hardnessRing_ > 0 && *hardnessRing_ < 1) {
            const qreal inner = diameter / 2 * *hardnessRing_;
            QPen dashed(QColor(245, 245, 245, 230), 1, Qt::DashLine); painter.setPen(dashed); painter.drawEllipse(center, inner, inner);
            dashed.setColor(QColor(20, 20, 20, 200)); dashed.setDashOffset(3); painter.setPen(dashed); painter.drawEllipse(center, inner, inner);
        }
    }
    if (session_ && session_->maskAloneLayerId()) {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF badge = maskAloneBadgeRect();
        painter.setPen(Qt::NoPen); painter.setBrush(QColor(30, 30, 32, 225));
        painter.drawRoundedRect(badge, 6, 6);
        painter.setPen(QColor(225, 226, 228));
        painter.drawText(badge.adjusted(10, 0, -64, 0), Qt::AlignVCenter | Qt::AlignLeft, tr("Mask — Show Image"));
        painter.setPen(QPen(QColor(120, 170, 235), 1.0)); painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(badge.right() - 58, badge.top() + 4, 50, badge.height() - 8), 4, 4);
        painter.drawText(QRectF(badge.right() - 58, badge.top() + 4, 50, badge.height() - 8), Qt::AlignCenter, tr("Back"));
        painter.restore();
    }
    const QRectF mini=navigatorRect();
    if(!mini.isEmpty()) {
        painter.save();painter.setClipRect(mini);drawCheckerboard(painter,mini);painter.drawImage(mini,DeepImage::dithered(renderedDocument_));
        const QRectF visible((QPointF()-target.topLeft())/zoom_,QSizeF(size())/zoom_);
        const QRectF viewport=NavigatorGeometry{document_->canvasSize,mini.size()}.thumbnailRect(visible).translated(mini.topLeft());
        painter.setPen(QPen(Qt::white,2));painter.setBrush(QColor(255,255,255,25));painter.drawRect(viewport);painter.restore();
        painter.setPen(QPen(QColor(20,20,20),2));painter.setBrush(Qt::NoBrush);painter.drawRect(mini);
    }
    if (probeOverlay) { painter.save(); probeOverlay(painter, target, zoom_); painter.restore(); }
}

void CanvasWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if(gpuViewport_)gpuViewport_->setGeometry(rect());
    if (fitPending_) fitOpened();
    else emit viewportChanged();
}

double CanvasWidget::wheelZoomFactor(double deltaY, bool inverted)
{
    // In as the wheel turns away from you, out as it turns toward you, whichever way natural scrolling is set: that
    // setting flips the deltas, so they're turned back to the way the wheel actually moved (mac 46af4f2, #336).
    return std::exp((inverted ? -deltaY : deltaY) * 0.015);
}

void CanvasWidget::wheelEvent(QWheelEvent *event)
{
    if (!document_ || movingLayer_ || cropDrag_ != CropDrag::None || guideDragging_) { event->accept(); return; }
    // Control (or Option, as on the Mac with Command or Option) turns the wheel into a smooth zoom about the pointer.
    if (event->modifiers().testFlag(Qt::ControlModifier) || event->modifiers().testFlag(Qt::AltModifier)) {
        const QPoint pixels = event->pixelDelta();
        const double delta = !pixels.isNull() ? pixels.y() : event->angleDelta().y() / 8.0;
        if (delta != 0.0) zoomTo(zoom_ * wheelZoomFactor(delta, event->inverted()), event->position());
        event->accept();
        return;
    }
    QPoint delta = event->pixelDelta();
    if (delta.isNull()) delta = event->angleDelta() / 4;
    panOffset_ += QPointF(delta.x(), delta.y()); fitPending_ = false; emit viewportChanged(); update(); event->accept();
}

bool CanvasWidget::event(QEvent *event)
{
    // Hold a tool's key to use it for a moment: the key press (seen here, before its shortcut switches the tool) notes
    // the tool in use; letting go after holding it puts that tool back, as Photoshop's spring-loaded tools do. A quick
    // tap just switches. One way to reach the eyedropper, zoom and so on where the desktop keeps Alt-clicks for itself.
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        const int physicalKey = ShortcutManager::sequenceFromKeyEvent(key)[0].key();
        if (!key->isAutoRepeat() && key->modifiers() == Qt::NoModifier && physicalKey >= Qt::Key_A && physicalKey <= Qt::Key_Z
            && !brushDrawing_ && !movingLayer_) {
            springKey_ = physicalKey; springFrom_ = tool_; springTimer_.start();
        }
    }
    if (event->type() == QEvent::KeyRelease) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (!key->isAutoRepeat() && springKey_ && ShortcutManager::sequenceFromKeyEvent(key)[0].key() == *springKey_) {
            const bool held = springTimer_.isValid() && springTimer_.elapsed() >= 350;
            const Tool from = springFrom_;
            springKey_.reset();
            if (held && tool_ != from && !brushDrawing_ && !movingLayer_ && !creationDragging_ && !selectionDragging_) {
                setTool(from);
                event->accept();
                return true;
            }
        }
    }
    // Trackpad pinch zooms about the pointer (mac EditorCanvas.magnify).
    if (event->type() == QEvent::NativeGesture) {
        auto *gesture = static_cast<QNativeGestureEvent *>(event);
        if (gesture->gestureType() == Qt::ZoomNativeGesture && document_ && !movingLayer_ && cropDrag_ == CropDrag::None && !guideDragging_) {
            zoomTo(zoom_ * (1.0 + gesture->value()), gesture->position());
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

bool CanvasWidget::escapeHasNothingToCancel() const
{
    return !guideDragging_ && !brushDrawing_ && !creationDragging_ && !persistentTransform_ && !cropRect_
        && !pendingDistortion_ && !warp_ && !pendingGradient_ && !floatingTransform_ && lassoPoints_.isEmpty()
        && !textEditingLayer_ && !movingLayer_ && !panning_;
}

QRectF CanvasWidget::navigatorRect() const
{
    if(!document_||zoom_<3||!navigatorVisible_||canvasOnly_||width()<240||height()<180)return {};
    const QSizeF size=document_->canvasSize;
    const double scale=std::min(160.0/size.width(),120.0/size.height());
    return QRectF(QPointF(width()-size.width()*scale-16,height()-size.height()*scale-16),size*scale);
}
void CanvasWidget::centerViewOn(const QPointF &point)
{
    if(!document_)return;
    setPanOffset(QPointF(document_->canvasSize.width()/2.0-point.x(),document_->canvasSize.height()/2.0-point.y())*zoom_);
}

void CanvasWidget::tabletEvent(QTabletEvent *event)
{
    if (tool_ != Tool::Brush && tool_ != Tool::Eraser) { event->ignore(); return; }
    emit penUsed();
    tabletDispatch_ = true;
    if (event->type() != QEvent::TabletRelease) penPressure_ = event->pressure();
    const auto type = event->type() == QEvent::TabletPress ? QEvent::MouseButtonPress : event->type() == QEvent::TabletRelease ? QEvent::MouseButtonRelease : QEvent::MouseMove;
    QMouseEvent mouse(type, event->position(), event->globalPosition(), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, event->modifiers());
    if (type == QEvent::MouseButtonPress) mousePressEvent(&mouse);
    else if (type == QEvent::MouseButtonRelease) mouseReleaseEvent(&mouse);
    else mouseMoveEvent(&mouse);
    tabletDispatch_ = false;
    event->accept();
}

void CanvasWidget::mousePressEvent(QMouseEvent *event)
{
    if (filterPoint_ && document_ && event->button() == Qt::LeftButton && !spaceHeld_) {
        filterPointDragging_ = true;
        emit filterPointMoved((event->position() - canvasRect().topLeft()) / zoom_);
        event->accept(); return;
    }
    const QRectF mini=navigatorRect();
    if(event->button()==Qt::LeftButton&&!mini.isEmpty()&&mini.contains(event->position())){navigatorDragging_=true;centerViewOn(NavigatorGeometry{document_->canvasSize,mini.size()}.documentPoint(event->position()-mini.topLeft()));event->accept();return;}
    // The badge under a mask shown alone has its own button back to the image.
    if (event->button() == Qt::LeftButton && session_ && session_->maskAloneLayerId() && maskAloneBadgeRect().contains(event->position())) {
        emit maskAloneExitRequested(); event->accept(); return;
    }
    if (event->button() == Qt::RightButton && document_ && isBrushTool() && !brushDrawing_ && !spaceHeld_) {
        brushTipDrag_ = BrushTipDrag{event->position(), (event->position() - canvasRect().topLeft()) / zoom_, brushDiameter_, brushHardness_};
        cursorDocument_ = brushTipDrag_->document; update(); event->accept(); return;
    }
    if (event->button() == Qt::MiddleButton && document_ && (event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier))) {
        middleZoom_ = true; zoomDragging_ = true; zoomDragMoved_ = false;
        zoomDragStart_ = event->position(); zoomDragPreviousX_ = event->position().x(); zoomDragOrigin_ = zoom_;
        event->accept(); return;
    }
    if (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton) {
        panning_ = true;
        lastMousePosition_ = event->position().toPoint();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && document_ && spaceHeld_) {
        panning_ = true; lastMousePosition_ = event->position().toPoint(); setCursor(Qt::ClosedHandCursor); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Hand) {
        panning_ = true; lastMousePosition_ = event->position().toPoint(); setCursor(Qt::ClosedHandCursor); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Zoom) {
        // A click doubles (Alt halves); a drag zooms continuously, doubling for every 100 px dragged to the right.
        zoomDragging_ = true; zoomDragMoved_ = false; zoomDragStart_ = event->position(); zoomDragPreviousX_ = event->position().x(); zoomDragOrigin_ = zoom_;
        event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && probeMode_) {
        probeDragging_ = true;
        emit probePressed((event->position() - canvasRect().topLeft()) / zoom_);
        event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && hueTargeting_) {
        const QPointF position = (event->position() - canvasRect().topLeft()) / zoom_;
        hueTargetStart_ = event->position(); hueTargetDragging_ = true;
        emit hueTargetStarted(QPoint(qFloor(position.x()), qFloor(position.y())));
        setCursor(Qt::SizeHorCursor); event->accept(); return;
    }
    // Option temporarily turns Brush, Eraser, Spot Healing and Gradient into the Eyedropper (mac palettePicking).
    const bool optionPick = event->modifiers().testFlag(Qt::AltModifier) && !brushDrawing_ && !creationDragging_
        && (tool_ == Tool::Brush || tool_ == Tool::Eraser || tool_ == Tool::Healing || tool_ == Tool::Gradient);
    if (event->button() == Qt::LeftButton && document_ && (tool_ == Tool::Eyedropper || optionPick || pickerSampling_)) {
        const QPointF position = (event->position() - canvasRect().topLeft()) / zoom_;
        samplingColor_ = true; sampleOriginal_ = paletteForeground_;
        const QPoint pixel(qFloor(position.x()), qFloor(position.y())); if (QRect(QPoint(), renderedDocument_.size()).contains(pixel)) sampleCurrent_ = renderedDocument_.pixelColor(pixel);
        emit colorSampleRequested(QPoint(qFloor(position.x()), qFloor(position.y()))); event->accept(); return;
    }
    if (editorInteractionBlocked_) { event->accept(); return; }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Crop) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        if (cropPerspective_) {
            if (!pressCropCorners(point)) { cropDrag_ = CropDrag::Create; cropStart_ = point; cropOriginal_ = {}; cropRect_.reset(); }
            setFocus(); event->accept(); return;
        }
        const QRectF visible = cropRect_.value_or(QRectF(QPointF(), QSizeF(document_->canvasSize))).normalized();
        const double tolerance = 8.0 / zoom_;
        const std::array<QPair<QPoint, QPointF>, 8> handles{{
            {QPoint(-1,-1),visible.topLeft()},{QPoint(0,-1),QPointF(visible.center().x(),visible.top())},{QPoint(1,-1),visible.topRight()},
            {QPoint(1,0),QPointF(visible.right(),visible.center().y())},{QPoint(1,1),visible.bottomRight()},{QPoint(0,1),QPointF(visible.center().x(),visible.bottom())},
            {QPoint(-1,1),visible.bottomLeft()},{QPoint(-1,0),QPointF(visible.left(),visible.center().y())}}};
        cropHandle_ = {};
        for (const auto &[sign, position] : handles) if (QLineF(point, position).length() <= tolerance) { cropHandle_ = sign; break; }
        cropStart_ = point; cropOriginal_ = visible;
        if (!cropHandle_.isNull()) cropDrag_ = CropDrag::Resize;
        else if (cropRect_ && visible.contains(point)) cropDrag_ = CropDrag::Move;
        else { cropDrag_ = CropDrag::Create; cropOriginal_ = {}; cropRect_.reset(); }
        setFocus(); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && (tool_ == Tool::Marquee || tool_ == Tool::Wand)) {
        const QPoint point = ((event->position() - canvasRect().topLeft()) / zoom_).toPoint();
        const bool insideSelection = document_->selection && QRect(QPoint(), document_->selection->size()).contains(point)
            && document_->selection->convertToFormat(QImage::Format_Grayscale8).constScanLine(point.y())[point.x()] > 0;
        if (insideSelection && event->modifiers().testFlag(Qt::ControlModifier)) {
            emit selectedPixelsDragStarted(event->modifiers().testFlag(Qt::AltModifier));
            if (floatingTransform_ && document_->activeLayerId) for (const Layer &layer : document_->layers) if (layer.id == *document_->activeLayerId) {
                pixelDragging_ = true; pixelDragStart_ = point; pixelDragOriginalOrigin_ = layer.transform.origin; pixelDragOffset_ = {}; setCursor(event->modifiers().testFlag(Qt::AltModifier) ? Qt::DragCopyCursor : Qt::SizeAllCursor); break;
            }
            event->accept(); return;
        }
        if (tool_ != Tool::Crop && selectionMode_ == 0 && document_->selection && !(event->modifiers() & (Qt::ShiftModifier | Qt::AltModifier))
            && insideSelection) {
            movingSelection_ = true; selectionAnchor_ = selectionCurrent_ = point; event->accept(); return;
        }
        if (tool_ == Tool::Wand) {
            const int mode = effectiveSelectionMode(event->modifiers(), selectionMode_);
            if (wandMode_ == WandMode::Object) {
                emit objectSelectionRequested(point, mode);
            } else {
                emit magicWandRequested(point, mode);
            }
        } else {
            selectionDragging_ = true;
            selectionDragMode_ = effectiveSelectionMode(event->modifiers(), selectionMode_);
            marqueeConstrainArmed_ = !event->modifiers().testFlag(Qt::ShiftModifier);
            if (tool_ == Tool::Marquee) { const QPointF snapped = snapDragPoint(QPointF(point), event->modifiers()); selectionAnchor_ = selectionCurrent_ = snapped.toPoint(); }
            else { selectionAnchor_ = point; selectionCurrent_ = point; }
            update();
        }
        event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Lasso) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        const QPoint integer = point.toPoint();
        const bool insideSelection = document_->selection && QRect(QPoint(), document_->selection->size()).contains(integer)
            && document_->selection->convertToFormat(QImage::Format_Grayscale8).constScanLine(integer.y())[integer.x()] > 0;
        if (lassoPoints_.isEmpty() && insideSelection && event->modifiers().testFlag(Qt::ControlModifier)) {
            emit selectedPixelsDragStarted(event->modifiers().testFlag(Qt::AltModifier));
            if (floatingTransform_ && document_->activeLayerId) for (const Layer &layer : document_->layers) if (layer.id == *document_->activeLayerId) {
                pixelDragging_ = true; pixelDragStart_ = point; pixelDragOriginalOrigin_ = layer.transform.origin; pixelDragOffset_ = {}; setCursor(event->modifiers().testFlag(Qt::AltModifier) ? Qt::DragCopyCursor : Qt::SizeAllCursor); break;
            }
            event->accept(); return;
        }
        if (lassoPoints_.isEmpty() && selectionMode_ == 0 && document_->selection && !(event->modifiers() & (Qt::ShiftModifier | Qt::AltModifier))
            && insideSelection) {
            movingSelection_ = true; selectionAnchor_ = selectionCurrent_ = integer; event->accept(); return;
        }
        if (polygonalLasso_) {
            if (lassoPoints_.isEmpty()) lassoMode_ = effectiveSelectionMode(event->modifiers(), selectionMode_);
            if (lassoPoints_.size() >= 3 && QLineF(lassoPoints_.constFirst(), point).length() <= 8.0 / zoom_) {
                const QPolygonF completed = lassoPoints_; lassoPoints_.clear(); emit polygonSelectionRequested(completed, lassoMode_, selectionAntialiased_);
            } else lassoPoints_ << point;
            update(); setFocus(); event->accept(); return;
        }
        lassoPoints_ = {point}; selectionDragging_ = true; lassoMode_ = effectiveSelectionMode(event->modifiers(), selectionMode_);
        update(); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Text) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        if (const auto hit = textLayerAt(*document_, point)) { emit textLayerEditRequested(*hit); event->accept(); return; }
    }
    if (event->button() == Qt::LeftButton && document_ && (tool_ == Tool::Gradient || tool_ == Tool::Shape || tool_ == Tool::Text)) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        gradientHandle_ = 0;
        if (tool_ == Tool::Gradient && pendingGradient_) {
            const double tolerance = 10.0 / zoom_;
            if (QLineF(point, pendingGradient_->first).length() <= tolerance) gradientHandle_ = 1;
            else if (QLineF(point, pendingGradient_->second).length() <= tolerance) gradientHandle_ = 2;
        }
        if (tool_ == Tool::Gradient && gradientHandle_ != 0) {
            creationAnchor_ = pendingGradient_->first;
            creationCurrent_ = pendingGradient_->second;
        } else creationAnchor_ = creationCurrent_ = (tool_ == Tool::Shape ? snapDragPoint(point, event->modifiers()) : point);
        creationSquare_ = event->modifiers().testFlag(Qt::ShiftModifier);
        creationFromCenter_ = fromCenter(event->modifiers());
        creationDragging_ = true; update(); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && (tool_ == Tool::Brush || tool_ == Tool::Eraser)) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        brushDrawing_ = true; startBrushAxis(point, event->modifiers()); cursorDocument_ = point;
        const bool continued = event->modifiers().testFlag(Qt::ShiftModifier) && lastBrushPoint_ && lastBrushLayerId_ == document_->activeLayerId && lastBrushMask_ == maskTarget_;
        emit brushStrokeStarted(continued ? *lastBrushPoint_ : point, tool_ == Tool::Eraser);
        if (continued) emit brushStrokeContinued(point);
        event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Clone) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        cursorDocument_ = point;
        if (event->modifiers().testFlag(Qt::AltModifier) || cloneSourcePickArmed_) { setCloneSourcePickArmed(false); emit cloneSourceRequested(point); }
        else { brushDrawing_ = true; startBrushAxis(point, event->modifiers()); const bool continued = event->modifiers().testFlag(Qt::ShiftModifier) && lastBrushPoint_ && lastBrushLayerId_ == document_->activeLayerId && lastBrushMask_ == maskTarget_; emit cloneStrokeStarted(continued ? *lastBrushPoint_ : point); if (continued) emit brushStrokeContinued(point); }
        event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Healing) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        brushDrawing_ = true; startBrushAxis(point, event->modifiers()); cursorDocument_ = point; const bool continued = event->modifiers().testFlag(Qt::ShiftModifier) && lastBrushPoint_ && lastBrushLayerId_ == document_->activeLayerId && lastBrushMask_ == maskTarget_; emit healingStrokeStarted(continued ? *lastBrushPoint_ : point); if (continued) emit brushStrokeContinued(point); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && document_ && tool_ == Tool::Blur) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        brushDrawing_ = true; startBrushAxis(point, event->modifiers()); cursorDocument_ = point; const bool continued = event->modifiers().testFlag(Qt::ShiftModifier) && lastBrushPoint_ && lastBrushLayerId_ == document_->activeLayerId && lastBrushMask_ == maskTarget_; emit blurStrokeStarted(continued ? *lastBrushPoint_ : point); if (continued) emit brushStrokeContinued(point); event->accept(); return;
    }
    if (event->button() == Qt::LeftButton && tool_ == Tool::Move && warp_) { pressWarp(event); return; }
    if (event->button() == Qt::LeftButton && tool_ == Tool::Move && session_ && session_->canEditGuides()) {
        const QPointF pressPoint = (event->position() - canvasRect().topLeft()) / zoom_;
        if (auto hit = session_->hitGuide(pressPoint, 5.0 / zoom_)) {
            session_->beginGuideMove(*hit);
            guideDragging_ = true;
            setCursor(hit->axis == CanvasGuide::Axis::Vertical ? Qt::SplitHCursor : Qt::SplitVCursor);
            update();
            event->accept();
            return;
        }
    }
    if (event->button() == Qt::LeftButton && tool_ == Tool::Move && document_ && document_->activeLayerId) {
        snapGuideX_.reset(); snapGuideY_.reset();
        const QPointF pressPoint = (event->position() - canvasRect().topLeft()) / zoom_;
        if (pendingDistortion_) {
            const double tolerance = 8.0 / zoom_;
            QPoint handle;
            const std::array<QPoint, 8> signs = {QPoint(-1,-1), QPoint(0,-1), QPoint(1,-1), QPoint(1,0),
                                                 QPoint(1,1), QPoint(0,1), QPoint(-1,1), QPoint(-1,0)};
            for (int i = 0; i < 8; ++i) {
                const QPointF position = i % 2 == 0 ? distortionCorners_[size_t(i / 2)]
                    : (distortionCorners_[size_t(i / 2)] + distortionCorners_[size_t((i / 2 + 1) % 4)]) / 2;
                if (QLineF(pressPoint, position).length() <= tolerance) { handle = signs[size_t(i)]; break; }
            }
            QPolygonF shape; for (const QPointF &point : distortionCorners_) shape << point;
            if (!handle.isNull() || shape.containsPoint(pressPoint, Qt::OddEvenFill)) {
                movingLayer_ = true; transformDrag_ = TransformDrag::Distort; moveStartDocument_ = pressPoint;
                distortionOriginal_ = distortionCorners_; resizeSign_ = handle; distortMoveAll_ = handle.isNull();
                setCursor(distortMoveAll_ ? Qt::SizeAllCursor : Qt::CrossCursor); event->accept(); return;
            }
            resolvePendingDistortion(true);
        }
        std::optional<QUuid> underPointer;
        for (auto layer = document_->layers.crbegin(); layer != document_->layers.crend(); ++layer) {
            if (layer->visible && !layer->group && !layer->image.isNull() && transformContains(layer->transform, pressPoint)) { underPointer = layer->id; break; }
        }
        const QRectF currentGroupBounds = transformsAsGroup() && !transformMask_ ? selectedLayersBounds() : QRectF();
        const Layer *currentActive = nullptr;
        for (const Layer &layer : document_->layers) if (layer.id == *document_->activeLayerId) { currentActive = &layer; break; }
        const bool activeContains = currentActive && !currentActive->group && transformContains(transformMask_ ? currentActive->maskPlacement.value_or(currentActive->transform) : currentActive->transform, pressPoint);
        const bool groupContains = !currentGroupBounds.isEmpty() && currentGroupBounds.contains(pressPoint);
        // A press on one of the shown transform handles is meant for what they belong to: Ctrl there distorts, so it must
        // not also pick whatever layer lies under the handle (a handle on a text layer's edge is often over the background).
        bool onShownHandle = false;
        if (transformControlsVisible()) {
            const double tolerance = 8.0 / zoom_;
            const std::array<QPoint, 8> signs = {QPoint(-1,-1), QPoint(0,-1), QPoint(1,-1), QPoint(-1,0),
                                                 QPoint(1,0), QPoint(-1,1), QPoint(0,1), QPoint(1,1)};
            if (!currentGroupBounds.isEmpty()) {
                for (const QPoint sign : signs)
                    if (QLineF(pressPoint, QPointF(currentGroupBounds.center().x() + sign.x() * currentGroupBounds.width() / 2.0,
                                                   currentGroupBounds.center().y() + sign.y() * currentGroupBounds.height() / 2.0)).length() <= tolerance) onShownHandle = true;
            } else if (currentActive && !currentActive->group && !currentActive->image.isNull()) {
                const LayerTransform shown = transformMask_ ? currentActive->maskPlacement.value_or(currentActive->transform) : currentActive->transform;
                QTransform toDocument; toDocument.translate(shown.center().x(), shown.center().y()); toDocument.rotate(shown.rotation);
                for (const QPoint sign : signs)
                    if (QLineF(pressPoint, toDocument.map(QPointF(sign.x() * shown.size.width() / 2.0, sign.y() * shown.size.height() / 2.0))).length() <= tolerance) onShownHandle = true;
            }
        }
        const bool forcePick = event->modifiers().testFlag(Qt::ControlModifier) && !onShownHandle;
        // Ctrl-Shift-click adds the layer under the pointer to the selection, or takes it out again, whichever way Auto
        // Select is set (mac extendSelection); the press then drags what is selected.
        if (forcePick && event->modifiers().testFlag(Qt::ShiftModifier) && underPointer) emit layerSelectionExtendRequested(*underPointer);
        else if (underPointer && !onShownHandle && *underPointer != *document_->activeLayerId
            // Control flips Auto Select for as long as it is held (mac bca8f13): with the box off it picks the layer under
            // the pointer; with it on, a press drags the active layer instead of picking.
            && (forcePick ? !transformAutoSelect_ : (transformAutoSelect_ && !activeContains && !groupContains))) {
            emit layerSelectionRequested(*underPointer);
        }
        const QRectF groupBounds = transformsAsGroup() && !transformMask_ ? selectedLayersBounds() : QRectF();
        if (!groupBounds.isEmpty()) {
            const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
            const double tolerance = 8.0 / zoom_;
            QPoint handle;
            const std::array<QPoint, 8> handles = {QPoint(-1,-1), QPoint(0,-1), QPoint(1,-1), QPoint(-1,0),
                                                   QPoint(1,0), QPoint(-1,1), QPoint(0,1), QPoint(1,1)};
            for (const QPoint candidate : handles) {
                const QPointF position(groupBounds.center().x() + candidate.x() * groupBounds.width() / 2.0,
                                       groupBounds.center().y() + candidate.y() * groupBounds.height() / 2.0);
                if (QLineF(point, position).length() <= tolerance) { handle = candidate; break; }
            }
            TransformDrag drag = TransformDrag::None;
            if (transformControlsVisible() && !handle.isNull()) drag = event->modifiers().testFlag(Qt::ControlModifier) ? TransformDrag::Distort : TransformDrag::Resize;
            else if (transformControlsVisible() && nearRotationCorner(groupBounds, point)) drag = TransformDrag::Rotate;
            else if (groupBounds.contains(point) || !transformAutoSelect_ || forcePick || !underPointer) drag = TransformDrag::Move;
            if (drag != TransformDrag::None) {
                transformOriginals_.clear();
                maskPlacementOriginals_.clear();
                const QSet<QUuid> targets = transformLayerIds();
                for (const Layer &layer : document_->layers) {
                    if (!targets.contains(layer.id)) continue;
                    transformOriginals_.insert(layer.id, layer.transform);
                    if (layer.maskPlacement) maskPlacementOriginals_.insert(layer.id, *layer.maskPlacement);
                }
                movingLayer_ = true;
                transformDrag_ = drag;
                transformStart_.origin = groupBounds.topLeft();
                transformStart_.size = groupBounds.size();
                transformStart_.rotation = 0.0;
                moveStartDocument_ = point;
                moveStartOrigin_ = groupBounds.topLeft();
                rotateStartAngle_ = std::atan2(point.y() - groupBounds.center().y(), point.x() - groupBounds.center().x());
                if (drag == TransformDrag::Distort) {
                    distortionOriginal_ = {groupBounds.topLeft(), groupBounds.topRight(), groupBounds.bottomRight(), groupBounds.bottomLeft()};
                    distortionCorners_ = distortionOriginal_; resizeSign_ = handle; distortMoveAll_ = false; setCursor(Qt::CrossCursor);
                } else if (drag == TransformDrag::Resize) {
                    resizeSign_ = handle;
                    resizeOpposite_ = QPointF(groupBounds.center().x() - handle.x() * groupBounds.width() / 2.0,
                                              groupBounds.center().y() - handle.y() * groupBounds.height() / 2.0);
                    setCursor(handle.x() == handle.y() ? Qt::SizeFDiagCursor : handle.x() == -handle.y() ? Qt::SizeBDiagCursor
                                                       : handle.x() == 0 ? Qt::SizeVerCursor : Qt::SizeHorCursor);
                } else setCursor(drag == TransformDrag::Rotate ? rotationCursor(cornerAngle(groupBounds, point)) : QCursor(Qt::SizeAllCursor));
                // Alt-dragging several layers (or a folder) duplicates all of them and drags the copies (mac
                // beginDuplicateTransform).
                duplicateOnMove_ = drag == TransformDrag::Move && event->modifiers().testFlag(Qt::AltModifier) && !forcePick;
                duplicateIssued_ = false;
                if (duplicateOnMove_) setCursor(Qt::DragCopyCursor);
                if (drag != TransformDrag::Distort) emit layerTransformStarted(duplicateOnMove_);
                event->accept();
                return;
            }
        }
        const auto it = std::find_if(document_->layers.begin(), document_->layers.end(), [this](const Layer &layer) { return layer.id == *document_->activeLayerId; });
        if (it != document_->layers.end() && !it->group && !it->image.isNull()) {
            const LayerTransform displayed=transformMask_?it->maskPlacement.value_or(it->transform):it->transform;
            const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
            QTransform transform;
            transform.translate(displayed.center().x(), displayed.center().y());
            transform.rotate(displayed.rotation);
            bool invertible = false;
            const QPointF local = transform.inverted(&invertible).map(point);
            const QRectF bounds(-displayed.size.width() / 2.0, -displayed.size.height() / 2.0,displayed.size.width(), displayed.size.height());
            const double tolerance = 8.0 / zoom_;
            // Rotate from just outside any corner, as in Photoshop (mac 90e7948); a corner's own handle resizes.
            bool onHandle = false;
            for (const QPointF corner : {bounds.topLeft(), bounds.topRight(), bounds.bottomLeft(), bounds.bottomRight(), QPointF(0, bounds.top()), QPointF(0, bounds.bottom()), QPointF(bounds.left(), 0), QPointF(bounds.right(), 0)})
                if (QLineF(local, corner).length() <= tolerance) onHandle = true;
            if (transformControlsVisible() && invertible && !onHandle && nearRotationCorner(bounds, local)) {
                movingLayer_ = true; transformDrag_ = TransformDrag::Rotate; transformStart_ = displayed; maskPlacementStart_=it->maskPlacement;
                rotateStartAngle_ = std::atan2(point.y() - displayed.center().y(), point.x() - displayed.center().x());
                duplicateOnMove_ = false; duplicateIssued_ = false; setCursor(rotationCursor(cornerAngle(bounds, local) - displayed.rotation * M_PI / 180)); emit layerTransformStarted(false); event->accept(); return;
            }
            QPoint handle;
            const std::array<QPoint, 8> handles = {QPoint(-1,-1), QPoint(0,-1), QPoint(1,-1), QPoint(-1,0),
                                                   QPoint(1,0), QPoint(-1,1), QPoint(0,1), QPoint(1,1)};
            for (const QPoint candidate : handles) {
                const QPointF position(candidate.x() * bounds.width() / 2.0, candidate.y() * bounds.height() / 2.0);
                if (QLineF(local, position).length() <= tolerance) { handle = candidate; break; }
            }
            if (transformControlsVisible() && !handle.isNull()) {
                const bool distort = event->modifiers().testFlag(Qt::ControlModifier);
                movingLayer_ = true; transformDrag_ = distort ? TransformDrag::Distort : TransformDrag::Resize; transformStart_ = displayed; maskPlacementStart_=it->maskPlacement; resizeSign_ = handle;
                moveStartDocument_ = point;
                const QPointF oppositeLocal(-handle.x() * bounds.width() / 2.0, -handle.y() * bounds.height() / 2.0);
                resizeOpposite_ = transform.map(oppositeLocal);
                if (distort) {
                    distortionOriginal_ = {transform.map(bounds.topLeft()), transform.map(bounds.topRight()),
                                           transform.map(bounds.bottomRight()), transform.map(bounds.bottomLeft())};
                    distortionCorners_ = distortionOriginal_; distortMoveAll_ = false; setCursor(Qt::CrossCursor);
                } else setCursor(handle.x() == handle.y() ? Qt::SizeFDiagCursor : handle.x() == -handle.y() ? Qt::SizeBDiagCursor
                                                          : handle.x() == 0 ? Qt::SizeVerCursor : Qt::SizeHorCursor);
                duplicateOnMove_ = false; duplicateIssued_ = false; if (!distort) emit layerTransformStarted(false); event->accept(); return;
            }
            if (invertible && (bounds.contains(local) || !transformAutoSelect_ || forcePick || !underPointer)) {
                movingLayer_ = true;
                transformDrag_ = TransformDrag::Move;
                moveStartDocument_ = point;
                moveStartOrigin_ = displayed.origin;
                transformStart_ = displayed;
                maskPlacementStart_=it->maskPlacement;
                duplicateOnMove_ = event->modifiers().testFlag(Qt::AltModifier) && selectedLayerIds_.size() <= 1 && !transformMask_;
                duplicateIssued_ = false;
                setCursor(Qt::SizeAllCursor);
                emit layerTransformStarted(duplicateOnMove_);
                event->accept();
                return;
            }
        }
    }
    QWidget::mousePressEvent(event);
}

// How far, in screen pixels per frame, the view pans toward a pointer at `position`: nothing well inside the view,
// speeding up from the last few pixels before the edge to however far past it the pointer has gone (mac
// marqueeAutoscrollDelta). Past the right edge the document slides left, to bring what's beyond into view.
QPointF CanvasWidget::autoscrollDelta(const QPointF &position) const
{
    constexpr double margin = 12;
    const auto speed = [](double past) { return past <= 0 ? 0.0 : std::min(40.0, 2 + past * 0.4); };
    const double left = speed(margin - position.x()), right = speed(position.x() - (width() - margin));
    const double top = speed(margin - position.y()), bottom = speed(position.y() - (height() - margin));
    return QPointF(std::round(left - right), std::round(top - bottom));
}

void CanvasWidget::updateAutoscroll(const QPointF &position, Qt::KeyboardModifiers modifiers)
{
    autoscrollPosition_ = position; autoscrollModifiers_ = modifiers;
    if (autoscrollDelta(position).isNull()) autoscrollTimer_->stop();
    else if (!autoscrollTimer_->isActive()) autoscrollTimer_->start();
}

QPointF CanvasWidget::snapDragPoint(const QPointF &point, Qt::KeyboardModifiers modifiers)
{
    snapGuideX_.reset(); snapGuideY_.reset();
    if (!session_ || modifiers.testFlag(Qt::ControlModifier)) return point;
    return session_->snappedPoint(point, 10.0 / zoom_, &snapGuideX_, &snapGuideY_);
}

QPoint CanvasWidget::snapSelectionMoveEnd(const QPoint &current, Qt::KeyboardModifiers modifiers)
{
    snapGuideX_.reset(); snapGuideY_.reset();
    const QPoint offset = current - selectionAnchor_;
    if (!session_ || modifiers.testFlag(Qt::ControlModifier)) return current;
    const auto bounds = session_->selectionBounds();
    if (!bounds) return current;
    const QPointF snapped = session_->snappedSelectionOffset(QRectF(*bounds), QPointF(offset), 10.0 / zoom_, true, true, &snapGuideX_, &snapGuideY_);
    return selectionAnchor_ + snapped.toPoint();
}

void CanvasWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (filterPointDragging_ && filterPoint_ && document_) {
        emit filterPointMoved((event->position() - canvasRect().topLeft()) / zoom_);
        event->accept(); return;
    }
    if(navigatorDragging_){const QRectF mini=navigatorRect();centerViewOn(NavigatorGeometry{document_->canvasSize,mini.size()}.documentPoint(event->position()-mini.topLeft()));event->accept();return;}
    if (brushTipDrag_) {
        // Left and right resize the tip, its edge following the pointer; with Shift they set its hardness, the full range
        // across 200 px (mac rightMouseDragged).
        const double dx = event->position().x() - brushTipDrag_->start.x();
        double diameter = brushTipDrag_->diameter, hardness = brushTipDrag_->hardness;
        if (event->modifiers().testFlag(Qt::ShiftModifier)) hardness = std::clamp(brushTipDrag_->hardness + dx / 200.0, 0.0, 1.0);
        else diameter = std::clamp(std::round(brushTipDrag_->diameter + 2 * dx / std::max(0.0001, zoom_)), 1.0, 2000.0);
        cursorDocument_ = brushTipDrag_->document;
        emit brushTipDragged(diameter, hardness);
        update(); event->accept(); return;
    }
    if (document_) cursorDocument_ = (event->position() - canvasRect().topLeft()) / zoom_;
    if (event->buttons() == Qt::NoButton) updateHoverDistances(event->modifiers());
    if (samplingColor_ && cursorDocument_) {
        const QPoint pixel(qFloor(cursorDocument_->x()), qFloor(cursorDocument_->y()));
        if (QRect(QPoint(), renderedDocument_.size()).contains(pixel)) { sampleCurrent_ = renderedDocument_.pixelColor(pixel); emit colorSampleRequested(pixel); }
        update(); event->accept(); return;
    }
    if (guideDragging_ && session_ && session_->guideDrag()) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        const double pos = (session_->guideDrag()->axis == CanvasGuide::Axis::Vertical) ? point.x() : point.y();
        session_->moveGuideDrag(pos);
        update();
        event->accept();
        return;
    }
    if ((probeMode_ || probeHover_) && document_) {
        emit probeMoved((event->position() - canvasRect().topLeft()) / zoom_, probeDragging_);
        if (probeDragging_) { event->accept(); return; }
    }
    if (hueTargetDragging_) {
        emit hueTargetDragged(event->position().x() - hueTargetStart_.x(), event->modifiers().testFlag(Qt::ControlModifier));
        setCursor(Qt::SizeHorCursor); event->accept(); return;
    }
    if (zoomDragging_) {
        const double dx = event->position().x() - zoomDragStart_.x();
        if (std::abs(dx) >= 3) zoomDragMoved_ = true;
        if (zoomDragMoved_) {
            const double delta = event->position().x() - zoomDragPreviousX_;
            if (delta != 0) setCursor(zoomCursor(delta < 0));
            zoomDragPreviousX_ = event->position().x();
            zoomTo(zoomDragOrigin_ * std::pow(2.0, dx / 100.0), zoomDragStart_);
        }
        event->accept(); return;
    }
    if (panning_) {
        const QPoint position = event->position().toPoint();
        panOffset_ += position - lastMousePosition_;
        lastMousePosition_ = position;
        fitPending_ = false;
        emit viewportChanged();
        update();
        event->accept();
        return;
    }
    if (pixelDragging_ && document_ && document_->activeLayerId) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        pixelDragOffset_ = QPoint(qRound(point.x() - pixelDragStart_.x()), qRound(point.y() - pixelDragStart_.y()));
        // Shift keeps moved pixels on a straight line, across or down, whichever the drag has gone further along (mac 60bde4f).
        if (event->modifiers().testFlag(Qt::ShiftModifier)) { if (std::abs(pixelDragOffset_.x()) >= std::abs(pixelDragOffset_.y())) pixelDragOffset_.setY(0); else pixelDragOffset_.setX(0); }
        for (Layer &layer : document_->layers) if (layer.id == *document_->activeLayerId) { layer.transform.origin = pixelDragOriginalOrigin_ + pixelDragOffset_; break; }
        renderDirty_ = true; update(); event->accept(); return;
    }
    if (cropDrag_ != CropDrag::None && document_ && tool_ == Tool::Crop) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        if (cropDrag_ == CropDrag::Corners) { dragCropCorners(point); event->accept(); return; }
        const QPointF delta = point - cropStart_;
        const bool symmetric = fromCenter(event->modifiers());
        QRectF next;
        if (cropDrag_ == CropDrag::Create) {
            double dx = delta.x(), dy = delta.y();
            if (cropRatio_ > 0) { if (std::abs(dx) > std::abs(dy) * cropRatio_) dy = (dy < 0 ? -1 : 1) * std::abs(dx) / cropRatio_; else dx = (dx < 0 ? -1 : 1) * std::abs(dy) * cropRatio_; }
            next = symmetric ? QRectF(cropStart_.x() - std::abs(dx), cropStart_.y() - std::abs(dy), std::abs(dx) * 2, std::abs(dy) * 2)
                             : QRectF(cropStart_, cropStart_ + QPointF(dx, dy)).normalized();
        } else if (cropDrag_ == CropDrag::Move) next = cropOriginal_.translated(delta);
        else {
            const QPointF initial = cropOriginal_.center() + QPointF(cropHandle_.x() * cropOriginal_.width() / 2, cropHandle_.y() * cropOriginal_.height() / 2);
            const QPointF anchor = symmetric ? cropOriginal_.center() : cropOriginal_.center() - QPointF(cropHandle_.x() * cropOriginal_.width() / 2, cropHandle_.y() * cropOriginal_.height() / 2);
            const QPointF span = (initial + delta - anchor) * (symmetric ? 2.0 : 1.0);
            double width = cropHandle_.x() ? std::max(1.0, span.x() * cropHandle_.x()) : cropOriginal_.width();
            double height = cropHandle_.y() ? std::max(1.0, span.y() * cropHandle_.y()) : cropOriginal_.height();
            if (cropRatio_ > 0) { const double factor = !cropHandle_.x() ? height / cropOriginal_.height() : !cropHandle_.y() ? width / cropOriginal_.width() : std::max(width / cropOriginal_.width(), height / cropOriginal_.height()); width = cropOriginal_.width() * factor; height = width / cropRatio_; }
            const QPointF center = symmetric ? anchor : anchor + QPointF(cropHandle_.x() * width / 2, cropHandle_.y() * height / 2);
            next = QRectF(center - QPointF(width / 2, height / 2), QSizeF(width, height));
        }
        next = next.normalized(); snapGuideX_.reset(); snapGuideY_.reset();
        if (!event->modifiers().testFlag(Qt::ControlModifier)) {
            QVector<double> xs;
            QVector<double> ys;
            if (session_) {
                xs = session_->cropSnapTargetsX();
                ys = session_->cropSnapTargetsY();
            } else {
                xs = {0.0, double(document_->canvasSize.width())};
                ys = {0.0, double(document_->canvasSize.height())};
                for (const Layer &layer : document_->layers) if (layer.visible && !layer.group && !layer.image.isNull()) { const QRectF bounds = transformedBounds(layer.transform); xs << std::round(bounds.left()) << std::round(bounds.right()); ys << std::round(bounds.top()) << std::round(bounds.bottom()); }
            }
            const auto nearest = [this](double value, const QVector<double> &targets) -> std::optional<double> { std::optional<double> best; for (double target : targets) if (std::abs(target-value) <= 8.0/zoom_ && (!best || std::abs(target-value) < std::abs(*best-value))) best=target; return best; };
            if (cropDrag_ == CropDrag::Move) {
                double dx = 0, dy = 0; std::optional<double> gx, gy;
                for (double edge : {next.left(), next.right()}) if (auto target=nearest(edge,xs);target&&(!gx||std::abs(*target-edge)<std::abs(dx))){dx=*target-edge;gx=target;}
                for (double edge : {next.top(), next.bottom()}) if (auto target=nearest(edge,ys);target&&(!gy||std::abs(*target-edge)<std::abs(dy))){dy=*target-edge;gy=target;}
                next.translate(dx,dy);snapGuideX_=gx;snapGuideY_=gy;
            } else if (cropRatio_ <= 0) {
                if (cropHandle_.x() <= 0 || cropDrag_ == CropDrag::Create) if (auto x=nearest(next.left(),xs)) { next.setLeft(*x); snapGuideX_=x; }
                if (cropHandle_.x() >= 0 || cropDrag_ == CropDrag::Create) if (auto x=nearest(next.right(),xs)) { next.setRight(*x); snapGuideX_=x; }
                if (cropHandle_.y() <= 0 || cropDrag_ == CropDrag::Create) if (auto y=nearest(next.top(),ys)) { next.setTop(*y); snapGuideY_=y; }
                if (cropHandle_.y() >= 0 || cropDrag_ == CropDrag::Create) if (auto y=nearest(next.bottom(),ys)) { next.setBottom(*y); snapGuideY_=y; }
            }
        }
        next = QRectF(std::round(next.x()), std::round(next.y()), std::max(1.0, std::round(next.width())), std::max(1.0, std::round(next.height())));
        if (next.width() <= 30000 && next.height() <= 30000 && std::abs(next.x()) <= 1000000 && std::abs(next.y()) <= 1000000) { cropRect_ = next; emit pendingCropChanged(true); }
        update(); event->accept(); return;
    }
    if (warpDrag_) { dragWarp(event); return; }
    if (movingLayer_ && document_ && document_->activeLayerId) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        if (duplicateOnMove_ && !duplicateIssued_ && QLineF(point, moveStartDocument_).length() > 0) {
            duplicateIssued_ = true; emit duplicateLayerForTransformRequested();
            // The copies are selected now, where the originals were: the drag carries them instead.
            if (!transformOriginals_.isEmpty() && document_) {
                transformOriginals_.clear(); maskPlacementOriginals_.clear();
                const QSet<QUuid> targets = transformLayerIds();
                for (const Layer &layer : document_->layers) {
                    if (!targets.contains(layer.id)) continue;
                    transformOriginals_.insert(layer.id, layer.transform);
                    if (layer.maskPlacement) maskPlacementOriginals_.insert(layer.id, *layer.maskPlacement);
                }
            }
            if (!document_ || !document_->activeLayerId) { event->accept(); return; }
        }
        if (transformDrag_ == TransformDrag::Distort) {
            QPointF delta = point - moveStartDocument_;
            if (event->modifiers().testFlag(Qt::ShiftModifier)) { if (std::abs(delta.x()) >= std::abs(delta.y())) delta.setY(0); else delta.setX(0); }
            distortionCorners_ = distortionOriginal_;
            QVector<int> moved;
            if (distortMoveAll_) moved = {0, 1, 2, 3};
            else if (resizeSign_ == QPoint(-1, -1)) moved = {0};
            else if (resizeSign_ == QPoint(1, -1)) moved = {1};
            else if (resizeSign_ == QPoint(1, 1)) moved = {2};
            else if (resizeSign_ == QPoint(-1, 1)) moved = {3};
            else if (resizeSign_ == QPoint(0, -1)) moved = {0, 1};
            else if (resizeSign_ == QPoint(1, 0)) moved = {1, 2};
            else if (resizeSign_ == QPoint(0, 1)) moved = {2, 3};
            else if (resizeSign_ == QPoint(-1, 0)) moved = {3, 0};
            for (int index : moved) distortionCorners_[size_t(index)] += delta;
            invalidateDocument(); event->accept(); return;
        }
        if (!transformOriginals_.isEmpty()) {
            LayerTransform group = transformStart_;
            double rotationDelta = 0.0;
            if (transformDrag_ == TransformDrag::Move) {
                QPointF delta = point - moveStartDocument_;
                if (event->modifiers().testFlag(Qt::ShiftModifier)) { if (std::abs(delta.x()) >= std::abs(delta.y())) delta.setY(0); else delta.setX(0); }
                group.origin = moveStartOrigin_ + delta;
                group.origin = QPointF(std::round(group.origin.x()), std::round(group.origin.y()));
                if (!event->modifiers().testFlag(Qt::ControlModifier)) {
                    const SnapResult snap = snappedOffset(*document_, QSet<QUuid>(transformOriginals_.keyBegin(), transformOriginals_.keyEnd()),
                                                          QRectF(group.origin, group.size), 10.0 / zoom_, session_);
                    group.origin += snap.offset; snapGuideX_ = snap.x; snapGuideY_ = snap.y;
                } else { snapGuideX_.reset(); snapGuideY_.reset(); }
            } else if (transformDrag_ == TransformDrag::Rotate) {
                snapGuideX_.reset(); snapGuideY_.reset();
                const double angle = std::atan2(point.y() - transformStart_.center().y(), point.x() - transformStart_.center().x());
                rotationDelta = std::round((angle - rotateStartAngle_) * 180.0 / M_PI);
                if (event->modifiers().testFlag(Qt::ShiftModifier)) rotationDelta = std::round(rotationDelta / 15.0) * 15.0;
            } else if (transformDrag_ == TransformDrag::Resize) {
                const bool fromCenter = event->modifiers().testFlag(Qt::AltModifier);
                const bool lock = lockTransformRatio_ != event->modifiers().testFlag(Qt::ShiftModifier);
                QPointF resizePoint = point;
                snapGuideX_.reset(); snapGuideY_.reset();
                if (session_ && !event->modifiers().testFlag(Qt::ControlModifier))   // Control drags freely
                    resizePoint = session_->snappedResizePoint(point, transformStart_, moveStartDocument_, resizeSign_, fromCenter, lock,
                                                               QSet<QUuid>(transformOriginals_.keyBegin(), transformOriginals_.keyEnd()),
                                                               10.0 / zoom_, &snapGuideX_, &snapGuideY_);
                const LayerTransform resized = resizedByHandle(transformStart_, resizeSign_, moveStartDocument_, resizePoint, fromCenter, lock);
                group.size = resized.size; group.origin = resized.origin; group.flipX = resized.flipX; group.flipY = resized.flipY;
                transformReadout_ = DragOutSize{QStringLiteral("%1 × %2 px").arg(qRound(std::abs(group.size.width()))).arg(qRound(std::abs(group.size.height()))), point};
            }
            if (transformDrag_ == TransformDrag::Rotate) {
                const int degrees = int(std::round(transformStart_.rotation + rotationDelta));
                transformReadout_ = DragOutSize{QStringLiteral("%1°").arg(((degrees + 180) % 360 + 360) % 360 - 180), point};
            }
            for (Layer &layer : document_->layers) {
                const auto originalIt = transformOriginals_.constFind(layer.id);
                if (originalIt == transformOriginals_.cend()) continue;
                const LayerTransform original = *originalIt;
                LayerTransform edited = original;
                if (transformDrag_ == TransformDrag::Rotate) {
                    QTransform rotation;
                    rotation.translate(transformStart_.center().x(), transformStart_.center().y());
                    rotation.rotate(rotationDelta);
                    rotation.translate(-transformStart_.center().x(), -transformStart_.center().y());
                    const QPointF center = rotation.map(original.center());
                    edited.origin = center - QPointF(original.size.width() / 2.0, original.size.height() / 2.0);
                    edited.rotation = original.rotation + rotationDelta;
                } else {
                    // Each layer follows the box as a point in it would, flips included (mac LayerTransform.following).
                    edited = original.following(transformStart_, group);
                }
                layer.transform = edited;
                if (!layer.mask.isNull() && layer.mask.size() != QSize(1, 1) && layer.maskLinked) {
                    const auto maskIt = maskPlacementOriginals_.constFind(layer.id);
                    if (maskIt != maskPlacementOriginals_.cend()) layer.maskPlacement = maskIt->following(original, edited);
                    else layer.maskPlacement.reset();
                }
            }
            updateMovingDistances(QRectF(group.origin, group.size), QSet<QUuid>(transformOriginals_.keyBegin(), transformOriginals_.keyEnd()));
            renderDirty_ = true; update();
            emit layerTransformChanged();
            event->accept();
            return;
        }
        for (Layer &layer : document_->layers) if (layer.id == *document_->activeLayerId) {
            if(transformMask_&&!layer.maskPlacement)layer.maskPlacement=layer.transform;
            LayerTransform &edited=transformMask_?*layer.maskPlacement:layer.transform;
            if (transformDrag_ == TransformDrag::Move) {
                QPointF delta = point - moveStartDocument_;
                if (event->modifiers().testFlag(Qt::ShiftModifier)) { if (std::abs(delta.x()) >= std::abs(delta.y())) delta.setY(0); else delta.setX(0); }
                edited.origin = moveStartOrigin_ + delta;
                edited.origin = QPointF(std::round(edited.origin.x()), std::round(edited.origin.y()));
                if (!event->modifiers().testFlag(Qt::ControlModifier)) {
                    const SnapResult snap = snappedOffset(*document_, selectedLayerIds_.isEmpty() ? QSet<QUuid>{layer.id} : selectedLayerIds_,
                                                          transformedBounds(edited), 10.0 / zoom_, session_);
                    edited.origin += snap.offset; snapGuideX_ = snap.x; snapGuideY_ = snap.y;
                } else { snapGuideX_.reset(); snapGuideY_.reset(); }
            }
            else if (transformDrag_ == TransformDrag::Rotate) {
                snapGuideX_.reset(); snapGuideY_.reset();
                // Turned by how far the pointer has gone round the centre since the grab, so there is no jump on pressing
                // (mac TransformDrag .rotate).
                const QPointF delta = point - transformStart_.center();
                edited.rotation = std::round(transformStart_.rotation + (std::atan2(delta.y(), delta.x()) - rotateStartAngle_) * 180.0 / M_PI);
                if (event->modifiers().testFlag(Qt::ShiftModifier)) edited.rotation = std::round(edited.rotation / 15.0) * 15.0;
            } else if (transformDrag_ == TransformDrag::Resize) {
                const bool fromCenter = event->modifiers().testFlag(Qt::AltModifier);
                const bool lock = lockTransformRatio_ != event->modifiers().testFlag(Qt::ShiftModifier);
                QPointF resizePoint = point;
                snapGuideX_.reset(); snapGuideY_.reset();
                if (session_ && !transformMask_ && !event->modifiers().testFlag(Qt::ControlModifier))
                    resizePoint = session_->snappedResizePoint(point, transformStart_, moveStartDocument_, resizeSign_, fromCenter, lock,
                                                               selectedLayerIds_.isEmpty() ? QSet<QUuid>{layer.id} : selectedLayerIds_,
                                                               10.0 / zoom_, &snapGuideX_, &snapGuideY_);
                const LayerTransform resized = resizedByHandle(transformStart_, resizeSign_, moveStartDocument_, resizePoint, fromCenter, lock);
                edited.size = resized.size; edited.origin = resized.origin; edited.flipX = resized.flipX; edited.flipY = resized.flipY;
                transformReadout_ = DragOutSize{QStringLiteral("%1 × %2 px").arg(qRound(std::abs(edited.size.width()))).arg(qRound(std::abs(edited.size.height()))), point};
            }
            if (transformDrag_ == TransformDrag::Rotate) {
                const int degrees = int(std::round(edited.rotation));
                transformReadout_ = DragOutSize{QStringLiteral("%1°").arg(((degrees + 180) % 360 + 360) % 360 - 180), point};
            }
            if(!transformMask_&&!layer.mask.isNull()&&layer.mask.size()!=QSize(1,1)){if(layer.maskLinked){if(maskPlacementStart_)layer.maskPlacement=maskPlacementStart_->following(transformStart_,layer.transform);else layer.maskPlacement.reset();}else layer.maskPlacement=maskPlacementStart_.value_or(transformStart_);}
            if (!transformMask_) updateMovingDistances(transformedBounds(edited), selectedLayerIds_.isEmpty() ? QSet<QUuid>{layer.id} : selectedLayerIds_);
            break;
        }
        renderDirty_ = true; update();
        emit layerTransformChanged();
        event->accept();
        return;
    }
    if (movingSelection_) {
        updateAutoscroll(event->position(), event->modifiers());
        QPoint end = ((event->position() - canvasRect().topLeft()) / zoom_).toPoint();
        // Shift keeps the move on one axis: whichever way the drag has gone further.
        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
            const QPoint delta = end - selectionAnchor_;
            if (std::abs(delta.x()) >= std::abs(delta.y())) end.setY(selectionAnchor_.y()); else end.setX(selectionAnchor_.x());
        }
        selectionCurrent_ = snapSelectionMoveEnd(end, event->modifiers());
        update(); event->accept(); return;
    }
    if (selectionDragging_) {
        if (tool_ == Tool::Lasso && !polygonalLasso_) {
            const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
            if (lassoPoints_.isEmpty() || QLineF(lassoPoints_.constLast(), point).length() >= .25) lassoPoints_ << point;
            update(); event->accept(); return;
        }
        if (tool_ == Tool::Marquee) updateAutoscroll(event->position(), event->modifiers());
        const QPoint pixel = ((event->position() - canvasRect().topLeft()) / zoom_).toPoint();
        // Space held mid-drag moves the box rather than resizing it, its corners on whole pixels (mac fc3c81a).
        if (tool_ == Tool::Marquee && spaceHeld_) {
            if (!marqueeMoveStart_) marqueeMoveStart_ = MarqueeMove{pixel, selectionAnchor_, selectionCurrent_ - selectionAnchor_};
            selectionAnchor_ = marqueeMoveStart_->anchor + pixel - marqueeMoveStart_->pixel;
            selectionCurrent_ = selectionAnchor_ + marqueeMoveStart_->size;
            emit marqueeDraftChanged();
            update(); event->accept(); return;
        }
        marqueeMoveStart_.reset();
        selectionCurrent_ = pixel;
        if (tool_ == Tool::Marquee) selectionCurrent_ = snapDragPoint(QPointF(selectionCurrent_), event->modifiers()).toPoint();
        if (!event->modifiers().testFlag(Qt::ShiftModifier)) marqueeConstrainArmed_ = true;
        if (tool_ == Tool::Marquee) emit marqueeDraftChanged();
        update(); event->accept(); return;
    }
    if (brushDrawing_) {
        QPointF pixel = *cursorDocument_;
        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
            const QPointF anchor = brushAxisAnchor_.value_or(brushLastPixel_.value_or(pixel));
            if (!brushAxisAnchor_) { brushAxisAnchor_ = anchor; brushAxisHorizontal_.reset(); }
            if (!brushAxisHorizontal_ && QLineF(anchor, pixel).length() >= 3)
                brushAxisHorizontal_ = std::abs(pixel.x() - anchor.x()) >= std::abs(pixel.y() - anchor.y());
            pixel = !brushAxisHorizontal_ ? anchor : *brushAxisHorizontal_ ? QPointF(pixel.x(), anchor.y()) : QPointF(anchor.x(), pixel.y());
        } else { brushAxisAnchor_.reset(); brushAxisHorizontal_.reset(); }
        brushLastPixel_ = pixel;
        emit brushStrokeContinued(pixel); update(); event->accept(); return;
    }
    if (creationDragging_) {
        if (tool_ == Tool::Gradient && gradientHandle_ == 1) creationAnchor_ = *cursorDocument_;
        else creationCurrent_ = tool_ == Tool::Shape ? snapDragPoint(*cursorDocument_, event->modifiers()) : *cursorDocument_;
        creationSquare_ = event->modifiers().testFlag(Qt::ShiftModifier);
        creationFromCenter_ = fromCenter(event->modifiers());
        if (tool_ == Tool::Shape) emit marqueeDraftChanged(); // the status bar shows the shape's size as it's dragged
        if (tool_ == Tool::Gradient && QLineF(creationAnchor_, creationCurrent_).length() >= .5)
            emit gradientRequested(creationAnchor_, creationCurrent_);
        update(); event->accept(); return;
    }
    const QPointF hover = cursorDocument_.value_or(QPointF());
    if (spaceHeld_) setCursor(Qt::OpenHandCursor);
    else if (hueTargeting_) setCursor(Qt::SizeHorCursor);
    else if (filterPoint_ && document_) setCursor(Qt::CrossCursor);
    else if (tool_ == Tool::Brush || tool_ == Tool::Eraser || tool_ == Tool::Healing || tool_ == Tool::Blur
        || (tool_ == Tool::Clone && cloneSource_ && !event->modifiers().testFlag(Qt::AltModifier) && !cloneSourcePickArmed_)) setCursor(Qt::BlankCursor);
    else if (tool_ == Tool::Hand) setCursor(Qt::OpenHandCursor);
    else if (warp_) setCursor(warpCursor(hover, event->modifiers()));
    else if (tool_ == Tool::Zoom) setCursor(zoomCursor(event->modifiers().testFlag(Qt::AltModifier) != zoomOutMode_));
    else if (tool_ == Tool::Text) setCursor(Qt::IBeamCursor);
    else if (tool_ == Tool::Eyedropper) setCursor(eyedropperCursor());
    else if ((tool_ == Tool::Marquee || tool_ == Tool::Lasso || tool_ == Tool::Wand) && document_) {
        const QPoint point = hover.toPoint();
        const bool insideSelection = document_->selection && QRect(QPoint(), document_->selection->size()).contains(point)
            && document_->selection->convertToFormat(QImage::Format_Grayscale8).constScanLine(point.y())[point.x()] > 0;
        if (insideSelection && event->modifiers().testFlag(Qt::ControlModifier))
            setCursor(event->modifiers().testFlag(Qt::AltModifier) ? Qt::DragCopyCursor : Qt::SizeAllCursor);
        else refreshSelectionCursor();
    } else if (tool_ == Tool::Gradient || tool_ == Tool::Shape || tool_ == Tool::Clone) setCursor(Qt::CrossCursor);
    else if (cropPerspective_ && tool_ == Tool::Crop && document_) setCursor(cropCornersCursor(hover));
    else if (tool_ == Tool::Crop && document_) {
        const QRectF crop = cropRect_.value_or(QRectF(QPointF(), QSizeF(document_->canvasSize))).normalized();
        const double tolerance = 8.0 / zoom_; QPoint handle;
        const std::array<QPair<QPoint,QPointF>,8> handles{{{QPoint(-1,-1),crop.topLeft()},{QPoint(0,-1),QPointF(crop.center().x(),crop.top())},{QPoint(1,-1),crop.topRight()},
            {QPoint(1,0),QPointF(crop.right(),crop.center().y())},{QPoint(1,1),crop.bottomRight()},{QPoint(0,1),QPointF(crop.center().x(),crop.bottom())},{QPoint(-1,1),crop.bottomLeft()},{QPoint(-1,0),QPointF(crop.left(),crop.center().y())}}};
        for (const auto &[sign,position] : handles) if (QLineF(hover,position).length()<=tolerance){handle=sign;break;}
        if (!handle.isNull()) setCursor(handle.x()==handle.y()?Qt::SizeFDiagCursor:handle.x()==-handle.y()?Qt::SizeBDiagCursor:handle.x()==0?Qt::SizeVerCursor:Qt::SizeHorCursor);
        else setCursor(cropRect_ && crop.contains(hover) ? Qt::SizeAllCursor : Qt::CrossCursor);
    } else if (tool_ == Tool::Move && document_) {
        if (session_ && session_->canEditGuides()) {
            auto hit = session_->hitGuide(hover, 5.0 / zoom_);
            if (hit) {
                setCursor(hit->axis == CanvasGuide::Axis::Vertical ? Qt::SplitHCursor : Qt::SplitVCursor);
                update();
                QWidget::mouseMoveEvent(event);
                return;
            }
        }
        if (document_->activeLayerId) {
        QRectF group = selectedLayerIds_.size()>1&&!transformMask_?selectedLayersBounds():QRectF();
        LayerTransform placement; bool hasPlacement=false;
        if (group.isEmpty()) for(const Layer &layer:document_->layers)if(layer.id==*document_->activeLayerId&&!layer.group&&!layer.image.isNull()){placement=transformMask_?layer.maskPlacement.value_or(layer.transform):layer.transform;hasPlacement=true;break;}
        bool underPointer=false;
        for(auto layer=document_->layers.crbegin();layer!=document_->layers.crend();++layer)if(layer->visible&&!layer->group&&!layer->image.isNull()&&transformContains(layer->transform,hover)){underPointer=true;break;}
        QPoint handle; const double tolerance=8.0/zoom_;
        if (!group.isEmpty()) {
            const std::array<QPoint,8> signs={QPoint(-1,-1),QPoint(0,-1),QPoint(1,-1),QPoint(-1,0),QPoint(1,0),QPoint(-1,1),QPoint(0,1),QPoint(1,1)};
            if (transformControlsVisible()) for(const QPoint &sign:signs){const QPointF position=group.center()+QPointF(sign.x()*group.width()/2,sign.y()*group.height()/2);if(QLineF(hover,position).length()<=tolerance){handle=sign;break;}}
            if(transformControlsVisible()&&handle.isNull()&&nearRotationCorner(group,hover))setCursor(rotationCursor(cornerAngle(group,hover)));
            else if(!handle.isNull())setCursor(event->modifiers().testFlag(Qt::ControlModifier)?Qt::CrossCursor:handle.x()==handle.y()?Qt::SizeFDiagCursor:handle.x()==-handle.y()?Qt::SizeBDiagCursor:handle.x()==0?Qt::SizeVerCursor:Qt::SizeHorCursor);
            else setCursor((group.contains(hover)||!transformAutoSelect_||!underPointer)?(event->modifiers().testFlag(Qt::AltModifier)?Qt::DragCopyCursor:Qt::SizeAllCursor):Qt::ArrowCursor);
        } else if (hasPlacement) {
            QTransform transform;transform.translate(placement.center().x(),placement.center().y());transform.rotate(placement.rotation);bool ok=false;const QPointF local=transform.inverted(&ok).map(hover);const QRectF box(-placement.size.width()/2,-placement.size.height()/2,placement.size.width(),placement.size.height());
            const std::array<QPoint,8> signs={QPoint(-1,-1),QPoint(0,-1),QPoint(1,-1),QPoint(-1,0),QPoint(1,0),QPoint(-1,1),QPoint(0,1),QPoint(1,1)};
            if(transformControlsVisible()&&ok)for(const QPoint &sign:signs){const QPointF position(sign.x()*box.width()/2,sign.y()*box.height()/2);if(QLineF(local,position).length()<=tolerance){handle=sign;break;}}
            if(transformControlsVisible()&&ok&&handle.isNull()&&nearRotationCorner(box,local))setCursor(rotationCursor(cornerAngle(box,local)-placement.rotation*M_PI/180));
            else if(!handle.isNull())setCursor(event->modifiers().testFlag(Qt::ControlModifier)?Qt::CrossCursor:handle.x()==handle.y()?Qt::SizeFDiagCursor:handle.x()==-handle.y()?Qt::SizeBDiagCursor:handle.x()==0?Qt::SizeVerCursor:Qt::SizeHorCursor);
            else setCursor(ok&&(box.contains(local)||!transformAutoSelect_||!underPointer)?(event->modifiers().testFlag(Qt::AltModifier)?Qt::DragCopyCursor:Qt::SizeAllCursor):Qt::ArrowCursor);
        } else setCursor(Qt::ArrowCursor);
        } else setCursor(Qt::ArrowCursor);
    } else unsetCursor();
    update();
    QWidget::mouseMoveEvent(event);
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (filterPointDragging_ && event->button() == Qt::LeftButton) { filterPointDragging_ = false; event->accept(); return; }
    if(navigatorDragging_&&event->button()==Qt::LeftButton){navigatorDragging_=false;event->accept();return;}
    if (brushTipDrag_ && event->button() == Qt::RightButton) {
        brushTipDrag_.reset();
        if (document_) cursorDocument_ = (event->position() - canvasRect().topLeft()) / zoom_;
        update(); event->accept(); return;
    }
    if (guideDragging_ && event->button() == Qt::LeftButton) {
        guideDragging_ = false;
        if (session_) {
            const bool isOverRuler = session_->showsRulers() && (event->position().x() < 0 || event->position().y() < 0);
            session_->finishGuideDrag(isOverRuler);
        }
        setTool(tool_);
        update();
        emit guideChanged();
        event->accept();
        return;
    }
    if (samplingColor_ && event->button() == Qt::LeftButton) { samplingColor_ = false; update(); event->accept(); return; }
    if (probeDragging_ && event->button() == Qt::LeftButton) {
        probeDragging_ = false; emit probeReleased((event->position() - canvasRect().topLeft()) / zoom_); event->accept(); return;
    }
    if (hueTargetDragging_ && event->button() == Qt::LeftButton) {
        hueTargetDragging_ = false; emit hueTargetFinished();
        setCursor(hueTargeting_ ? Qt::SizeHorCursor : Qt::ArrowCursor); event->accept(); return;
    }
    if (zoomDragging_ && (event->button() == Qt::LeftButton || (middleZoom_ && event->button() == Qt::MiddleButton))) {
        zoomDragging_ = false;
        const bool wasMiddle = middleZoom_; middleZoom_ = false;
        if (!zoomDragMoved_ && !wasMiddle) zoomTo(zoom_ * (event->modifiers().testFlag(Qt::AltModifier) != zoomOutMode_ ? 0.5 : 2.0), zoomDragStart_);
        event->accept(); return;
    }
    if (panning_ && (event->button() == Qt::MiddleButton || event->button() == Qt::RightButton
                     || event->button() == Qt::LeftButton)) {
        panning_ = false;
        refreshCursor();
        event->accept();
        return;
    }
    if (cropDrag_ != CropDrag::None && event->button() == Qt::LeftButton) {
        cropDrag_ = CropDrag::None; snapGuideX_.reset(); snapGuideY_.reset();
        if (cropRect_) emit pendingCropChanged(true);
        update(); event->accept(); return;
    }
    if (pixelDragging_ && event->button() == Qt::LeftButton) {
        pixelDragging_ = false; unsetCursor(); emit floatingTransformCommitRequested(); event->accept(); return;
    }
    if (warpDrag_ && event->button() == Qt::LeftButton) { warpDrag_.reset(); refreshCursor(); event->accept(); return; }
    if (movingLayer_ && event->button() == Qt::LeftButton) {
        const bool distorted = transformDrag_ == TransformDrag::Distort;
        movingLayer_ = false;
        transformDrag_ = TransformDrag::None;
        transformReadout_.reset();
        if (!distanceLines_.isEmpty()) { distanceLines_.clear(); update(); }
        transformOriginals_.clear();
        maskPlacementOriginals_.clear();
        duplicateOnMove_ = false; duplicateIssued_ = false;
        snapGuideX_.reset(); snapGuideY_.reset();
        unsetCursor();
        update();
        if (distorted) { pendingDistortion_ = true; emit pendingDistortionChanged(true); }
        else emit layerTransformFinished();
        event->accept();
        return;
    }
    if (movingSelection_ && event->button() == Qt::LeftButton) {
        movingSelection_ = false;
        QPoint end = ((event->position() - canvasRect().topLeft()) / zoom_).toPoint();
        if (event->modifiers().testFlag(Qt::ShiftModifier)) {
            const QPoint delta = end - selectionAnchor_;
            if (std::abs(delta.x()) >= std::abs(delta.y())) end.setY(selectionAnchor_.y()); else end.setX(selectionAnchor_.x());
        }
        selectionCurrent_ = snapSelectionMoveEnd(end, event->modifiers());
        snapGuideX_.reset(); snapGuideY_.reset();
        const QPoint offset = selectionCurrent_ - selectionAnchor_;
        if (!offset.isNull()) emit selectionMoveRequested(offset);
        // A click inside the selection without a drag selects afresh from that pixel with the Wand and deselects otherwise (mac).
        else if (tool_ == Tool::Wand) { if (wandMode_ == WandMode::Object) emit objectSelectionRequested(selectionAnchor_, 0); else emit magicWandRequested(selectionAnchor_, 0); }
        else emit rectangularSelectionRequested(QRect(), 0);
        update(); event->accept(); return;
    }
    if (selectionDragging_ && event->button() == Qt::LeftButton) {
        selectionDragging_ = false;
        const bool moved = marqueeMoveStart_.has_value() || (spaceHeld_ && tool_ == Tool::Marquee);
        marqueeMoveStart_.reset();
        emit marqueeDraftChanged();
        const int mode = selectionDragMode_;
        if (tool_ == Tool::Lasso && !polygonalLasso_) {
            const QPolygonF points = lassoPoints_; lassoPoints_.clear();
            emit polygonSelectionRequested(points, lassoMode_, selectionAntialiased_); update(); event->accept(); return;
        }
        // A box Space moved keeps where it was moved to; otherwise its corner is where the button came up.
        if (!moved) {
            selectionCurrent_ = ((event->position() - canvasRect().topLeft()) / zoom_).toPoint();
            if (tool_ == Tool::Marquee) selectionCurrent_ = snapDragPoint(QPointF(selectionCurrent_), event->modifiers()).toPoint();
        }
        snapGuideX_.reset(); snapGuideY_.reset();
        if (!event->modifiers().testFlag(Qt::ShiftModifier)) marqueeConstrainArmed_ = true;
        const QRect rect = tool_ == Tool::Crop ? QRect(selectionAnchor_, selectionCurrent_).normalized() : marqueeRect(event->modifiers());
        if (tool_ == Tool::Crop) emit cropRequested(rect);
        else if (ellipticalMarquee_) emit ellipticalSelectionRequested(rect, mode, selectionAntialiased_);
        else emit rectangularSelectionRequested(rect, mode);
        update(); event->accept(); return;
    }
    if (brushDrawing_ && event->button() == Qt::LeftButton) {
        brushDrawing_ = false;
        if (cursorDocument_ && document_ && document_->activeLayerId) { lastBrushPoint_ = brushLastPixel_.value_or(*cursorDocument_); lastBrushLayerId_ = document_->activeLayerId; lastBrushMask_ = maskTarget_; }
        brushAxisAnchor_.reset(); brushAxisHorizontal_.reset(); brushLastPixel_.reset();
        emit brushStrokeFinished(); update(); event->accept(); return;
    }
    if (creationDragging_ && event->button() == Qt::LeftButton) {
        creationDragging_ = false;
        if (tool_ == Tool::Gradient && gradientHandle_ == 1) creationAnchor_ = (event->position() - canvasRect().topLeft()) / zoom_;
        else creationCurrent_ = tool_ == Tool::Shape ? snapDragPoint((event->position() - canvasRect().topLeft()) / zoom_, event->modifiers())
                                                     : (event->position() - canvasRect().topLeft()) / zoom_;
        if (tool_ == Tool::Shape) { snapGuideX_.reset(); snapGuideY_.reset(); }
        if (tool_ == Tool::Gradient) {
            if (QLineF(creationAnchor_, creationCurrent_).length() < .5) {
                pendingGradient_.reset(); emit gradientCancelRequested();
            } else {
                pendingGradient_ = qMakePair(creationAnchor_, creationCurrent_);
                emit gradientRequested(creationAnchor_, creationCurrent_);
            }
        } else if (tool_ == Tool::Shape && shapeKind_ == ShapeKind::Line) {
            QPointF lineStart = creationAnchor_;
            QPointF lineEnd = creationCurrent_;
            if (event->modifiers().testFlag(Qt::ShiftModifier)) {
                const double dx = lineEnd.x() - lineStart.x();
                const double dy = lineEnd.y() - lineStart.y();
                const double angle = std::round(std::atan2(dy, dx) / (M_PI / 4.0)) * (M_PI / 4.0);
                const double len = std::hypot(dx, dy);
                lineEnd = QPointF(lineStart.x() + std::cos(angle) * len, lineStart.y() + std::sin(angle) * len);
            }
            if (QLineF(lineStart, lineEnd).length() >= 1.0) {
                const double thickness = std::max(1.0, shapeLineWidth_);
                const double minX = std::min(lineStart.x(), lineEnd.x());
                const double minY = std::min(lineStart.y(), lineEnd.y());
                const double spanW = std::abs(lineEnd.x() - lineStart.x());
                const double spanH = std::abs(lineEnd.y() - lineStart.y());
                const double pad = thickness / 2.0;
                const QRectF lineBox(minX - pad, minY - pad, std::max(1.0, spanW + thickness), std::max(1.0, spanH + thickness));
                emit shapeCreated(ShapeKind::Line, lineBox, thickness, 0.0, lineStart, lineEnd);
            }
        } else {
            const QRectF shape = dragBox(creationAnchor_, creationCurrent_, event->modifiers().testFlag(Qt::ShiftModifier),
                                          fromCenter(event->modifiers()));
            if (tool_ == Tool::Text) {
                const QRectF box = shape.width() >= 12 && shape.height() >= 12 ? shape : QRectF(creationAnchor_, QSizeF(320, 100));
                emit textBoxRequested(box, shape.width() >= 12 && shape.height() >= 12);
            } else if (shape.width() >= 1 && shape.height() >= 1) {
                emit shapeCreated(shapeKind_, shape, 0.0, shapeCornerRadius_, std::nullopt, std::nullopt);
            }
        }
        update(); event->accept(); return;
    }
    QWidget::mouseReleaseEvent(event);
}

void CanvasWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (editorInteractionBlocked_) { event->accept(); return; }
    if (warp_ && event->button() == Qt::LeftButton) { mousePressEvent(event); return; }
    if (event->button() == Qt::LeftButton && document_ && (tool_ == Tool::Move || tool_ == Tool::Text)) {
        const QPointF point = (event->position() - canvasRect().topLeft()) / zoom_;
        if (const auto hit = textLayerAt(*document_, point)) { if (tool_ != Tool::Text) setTool(Tool::Text); emit textLayerEditRequested(*hit); event->accept(); return; }
    }
    if (event->button() == Qt::LeftButton && tool_ == Tool::Lasso && polygonalLasso_ && lassoPoints_.size() >= 3) {
        const QPolygonF completed = lassoPoints_; lassoPoints_.clear(); emit polygonSelectionRequested(completed, lassoMode_, selectionAntialiased_); update(); event->accept(); return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void CanvasWidget::leaveEvent(QEvent *event)
{
    cursorDocument_.reset();
    if (probeHover_) emit probeLeft();
    if (!panning_) setCursor(Qt::ArrowCursor);
    update();
    QWidget::leaveEvent(event);
}

void CanvasWidget::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Control) updateHoverDistances(event->modifiers() | Qt::ControlModifier);
    if (editorInteractionBlocked_) { QWidget::keyPressEvent(event); return; }

    const auto translated = ShortcutManager::instance().translateCanvasKeyEvent(event);
    if (translated.suppressed) {
        event->accept();
        return;
    }
    const int effectiveKey = translated.key;
    const Qt::KeyboardModifiers effectiveModifiers = translated.modifiers;

    // Holding Space turns any tool into the Hand until it is let go (mac spaceHeld).
    if (effectiveKey == Qt::Key_Space && effectiveModifiers == Qt::NoModifier && document_ && !brushDrawing_ && !movingLayer_) {
        if (!event->isAutoRepeat() && !spaceHeld_) { spaceHeld_ = true; spaceKey_ = event->key(); marqueeMoveStart_.reset(); refreshCursor(); }
        event->accept();
        return;
    }
    if (guideDragging_ && effectiveKey == Qt::Key_Escape) {
        guideDragging_ = false;
        if (session_) session_->cancelGuideDrag();
        setTool(tool_);
        update();
        emit guideChanged();
        event->accept();
        return;
    }
    if (brushDrawing_ && effectiveKey == Qt::Key_Escape) {
        brushDrawing_ = false; emit brushStrokeCancelRequested(); update(); event->accept(); return;
    }
    if (creationDragging_ && effectiveKey == Qt::Key_Escape) {
        creationDragging_ = false;
        if (tool_ == Tool::Gradient) emit gradientCancelRequested();
        update(); event->accept(); return;
    }
    if (persistentTransform_ && effectiveKey == Qt::Key_Escape) {
        emit transformCancelRequested(); event->accept(); return;
    }
    if (persistentTransform_ && (effectiveKey == Qt::Key_Return || effectiveKey == Qt::Key_Enter)) {
        emit transformApplyRequested(); event->accept(); return;
    }
    if (effectiveKey == Qt::Key_Left || effectiveKey == Qt::Key_Right
        || effectiveKey == Qt::Key_Up || effectiveKey == Qt::Key_Down) {
        if (warp_) { event->accept(); return; }   // the mesh stays over the layer (mac nudgeLayer)
        const int step = effectiveModifiers.testFlag(Qt::ShiftModifier) ? 10 : 1;
        const QPointF delta(effectiveKey == Qt::Key_Left ? -step : effectiveKey == Qt::Key_Right ? step : 0,
                            effectiveKey == Qt::Key_Up ? -step : effectiveKey == Qt::Key_Down ? step : 0);
        if (document_ && document_->selection && effectiveModifiers.testFlag(Qt::ControlModifier)
            && !effectiveModifiers.testFlag(Qt::AltModifier)) {
            emit selectedPixelsNudgeRequested(delta.toPoint()); event->accept(); return;
        }
        if (tool_ == Tool::Move && document_ && document_->activeLayerId && effectiveModifiers.testFlag(Qt::AltModifier)
            && !effectiveModifiers.testFlag(Qt::ControlModifier) && !transformMask_) {
            emit duplicateNudgeRequested(delta); event->accept(); return;
        }
        if (tool_ == Tool::Move && document_ && document_->activeLayerId) {
            Layer *active = nullptr;
            for (Layer &layer : document_->layers) if (layer.id == *document_->activeLayerId) { active = &layer; break; }
            const QSet<QUuid> groupTargets = transformsAsGroup() ? transformLayerIds() : QSet<QUuid>();
            if (!groupTargets.isEmpty() && !transformMask_) {
                emit layerTransformStarted(false);
                for (Layer &layer : document_->layers) if (groupTargets.contains(layer.id)) {
                    layer.transform.origin += delta;
                    if (layer.maskLinked && layer.maskPlacement) layer.maskPlacement->origin += delta;
                }
                renderDirty_ = true; update(); emit layerTransformChanged(); emit layerTransformFinished(); event->accept(); return;
            }
            if (active && !active->group && (transformMask_ ? !active->mask.isNull() : !active->image.isNull())) {
                emit layerTransformStarted(false);
                if (transformMask_) {
                    if (!active->maskPlacement) active->maskPlacement = active->transform;
                    active->maskPlacement->origin += delta;
                } else {
                    const QSet<QUuid> targets = selectedLayerIds_.isEmpty() ? QSet<QUuid>{active->id} : selectedLayerIds_;
                    for (Layer &layer : document_->layers) if (!layer.group && targets.contains(layer.id)) {
                        layer.transform.origin += delta;
                        if (layer.maskLinked && layer.maskPlacement) layer.maskPlacement->origin += delta;
                    }
                }
                renderDirty_ = true; update(); emit layerTransformChanged(); emit layerTransformFinished(); event->accept(); return;
            }
        }
        if (document_ && document_->selection
            && !(effectiveModifiers & (Qt::ControlModifier | Qt::AltModifier))
            && (tool_ == Tool::Marquee || tool_ == Tool::Lasso || tool_ == Tool::Wand)) {
            emit selectionMoveRequested(delta.toPoint()); event->accept(); return;
        }
    }
    if (tool_ == Tool::Crop && cropRect_ && (effectiveKey == Qt::Key_Return || effectiveKey == Qt::Key_Enter)) {
        resolvePendingCrop(true); event->accept(); return;
    }
    if (tool_ == Tool::Crop && effectiveKey == Qt::Key_Escape) {
        resolvePendingCrop(false); event->accept(); return;
    }
    if (tool_ == Tool::Crop && cropRect_ && (effectiveKey == Qt::Key_Left || effectiveKey == Qt::Key_Right || effectiveKey == Qt::Key_Up || effectiveKey == Qt::Key_Down)) {
        const int step = effectiveModifiers.testFlag(Qt::ShiftModifier) ? 10 : 1;
        const QPointF by(effectiveKey == Qt::Key_Left ? -step : effectiveKey == Qt::Key_Right ? step : 0,
                         effectiveKey == Qt::Key_Up ? -step : effectiveKey == Qt::Key_Down ? step : 0);
        cropRect_->translate(by);
        if (cropCorners_) for (QPointF &corner : *cropCorners_) corner += by;
        update(); event->accept(); return;
    }
    if ((pendingDistortion_ || warp_) && (effectiveKey == Qt::Key_Return || effectiveKey == Qt::Key_Enter)) {
        resolvePendingDistortion(true); event->accept(); return;
    }
    if ((pendingDistortion_ || warp_) && effectiveKey == Qt::Key_Escape) {
        resolvePendingDistortion(false); event->accept(); return;
    }
    if (pendingGradient_ && (effectiveKey == Qt::Key_Return || effectiveKey == Qt::Key_Enter)) {
        resolvePendingGradient(true); event->accept(); return;
    }
    if (pendingGradient_ && effectiveKey == Qt::Key_Escape) {
        resolvePendingGradient(false); event->accept(); return;
    }
    if (floatingTransform_ && (effectiveKey == Qt::Key_Return || effectiveKey == Qt::Key_Enter)) {
        emit floatingTransformCommitRequested(); event->accept(); return;
    }
    if (floatingTransform_ && effectiveKey == Qt::Key_Escape) {
        emit floatingTransformCancelRequested(); event->accept(); return;
    }
    if (tool_ == Tool::Lasso && polygonalLasso_ && !lassoPoints_.isEmpty()) {
        if ((effectiveKey == Qt::Key_Return || effectiveKey == Qt::Key_Enter) && lassoPoints_.size() >= 3) {
            const QPolygonF completed = lassoPoints_; lassoPoints_.clear(); emit polygonSelectionRequested(completed, lassoMode_, selectionAntialiased_); update(); event->accept(); return;
        }
        if (effectiveKey == Qt::Key_Backspace || effectiveKey == Qt::Key_Delete) {
            lassoPoints_.removeLast(); update(); event->accept(); return;
        }
        if (effectiveKey == Qt::Key_Escape) { lassoPoints_.clear(); update(); event->accept(); return; }
    }
    if (effectiveKey == Qt::Key_Tab) {
        if (tool_ == Tool::Wand) {
            toggleWandMode();
            event->accept();
            return;
        }
        if (tool_ == Tool::Blur) {
            emit cycleSmearModeRequested();
            event->accept();
            return;
        }
        emit cycleToolModeRequested();
        event->accept();
        return;
    }
    if (ShortcutManager::instance().dispatchKeyEvent(event)) {
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void CanvasWidget::keyReleaseEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Control) updateHoverDistances(event->modifiers() & ~Qt::ControlModifier);
    if (spaceHeld_ && !event->isAutoRepeat() && (event->key() == spaceKey_ || event->key() == Qt::Key_Space)) {
        spaceHeld_ = false;
        if (!panning_) refreshCursor();
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void CanvasWidget::focusOutEvent(QFocusEvent *event)
{
    if (spaceHeld_) { spaceHeld_ = false; if (!panning_) refreshCursor(); }
    QWidget::focusOutEvent(event);
}

} // namespace compositor
