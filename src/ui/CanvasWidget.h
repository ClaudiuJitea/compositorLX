#pragma once
#include "core/PerspectiveCrop.h"
#include "rendering/WarpMesh.h"
#include "core/LayerDistances.h"
#include "io/CMYK.h"
#include <functional>

#include "core/Document.h"
#include "core/EditorSession.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QWidget>
#include <QSet>
#include <QHash>
#include <QFutureWatcher>
#include <QPainterPath>

#include <memory>
#include <array>
#include <algorithm>

namespace compositor {

class EditorSession;

class CanvasWidget final : public QWidget {
    Q_OBJECT
public:
    // A size or angle shown beside the pointer as something is dragged out (see dragOutSize).
    struct DragOutSize { QString text; QPointF corner; bool line = false, shape = false; };
    // While a filter's panel is open: where its point is (a crosshair in a ring, mac TransformOverlay's
    // drawRGBSplitCenter), which a click or drag on the canvas moves, even though the panel holds the other tools.
    // While a filter's point is placed on the canvas (Volumetric Light's light), a click places it: the tool's cursor and
    // brush outline give way to a crosshair (mac 962d78f).
    void setFilterPoint(const std::optional<QPointF> &documentPoint)
    {
        const bool was = filterPoint_.has_value();
        filterPoint_ = documentPoint; filterPointDragging_ = false;
        if (was != filterPoint_.has_value()) refreshCursor();
        update();
    }
    [[nodiscard]] std::optional<QPointF> filterPoint() const { return filterPoint_; }
    // While a color picker is open, a click on the canvas samples into it whatever the tool, with the Eyedropper's
    // pointer (mac EditorCanvas: colorPicker != nil samples), so a shape or text being edited stays as it is.
    void setPickerSampling(bool on) { pickerSampling_ = on; refreshCursor(); update(); }
    [[nodiscard]] bool pickerSampling() const { return pickerSampling_; }
    // How much a Ctrl- or Alt-scroll zooms (mac CanvasView.wheelZoomFactor).
    [[nodiscard]] static double wheelZoomFactor(double deltaY, bool inverted);
    enum class Tool { Move, Marquee, Lasso, Wand, Crop, Brush, Eraser, Healing, Clone, Blur, Gradient, Shape, Text, Eyedropper, Hand, Zoom, Other };
    enum class WandMode { Wand, Object };
    explicit CanvasWidget(QWidget *parent = nullptr);

    void setEditorSession(EditorSession *session) { session_ = session; update(); }
    [[nodiscard]] EditorSession *editorSession() const { return session_; }
    void setDocument(std::shared_ptr<Document> document, bool invalidate = true);
    void fitCanvas();
    void setGamutWarning(bool enabled,bool proof) { gamutWarning_=enabled; proofEnabled_=proof; proofCache_={}; update(); }
    [[nodiscard]] const std::optional<CMYKProfile> &proofProfile() const { return proofProfile_; }
    void setProofProfile(const std::optional<CMYKProfile> &profile) { proofProfile_=profile; proofCache_={}; update(); }
    void setNavigatorVisible(bool value) { navigatorVisible_=value; update(); }
    // Toggle Fullscreen (F): the canvas alone on black, without the navigator (mac canvasOnly).
    void setCanvasOnly(bool value) { canvasOnly_ = value; update(); }
    [[nodiscard]] bool canvasOnly() const { return canvasOnly_; }
    // Nothing in progress for Escape to cancel, so in fullscreen it leaves fullscreen instead (mac escapeHasNothingToCancel).
    [[nodiscard]] bool escapeHasNothingToCancel() const;
    QRectF navigatorRect() const;
    void centerViewOn(const QPointF &point);
    [[nodiscard]] EditorSession::ViewState viewState() const { return {true, zoom_, panOffset_, fitPending_}; }
    void restoreViewState(const EditorSession::ViewState &state);
    void actualPixels();
    // Mac keyboardZoomLevels stepping: the next level above (step > 0) or below the given zoom.
    [[nodiscard]] static double keyboardZoomTarget(double zoom, int step);
    void zoomIn();
    void zoomOut();
    void setZoom(double zoom) { zoomTo(zoom, rect().center()); }
    [[nodiscard]] double zoom() const { return zoom_; }
    [[nodiscard]] QPointF panOffset() const { return panOffset_; }
    void setPanOffset(const QPointF &offset) { panOffset_ = offset; fitPending_ = false; emit viewportChanged(); update(); }
    [[nodiscard]] QRectF canvasRect() const;
    [[nodiscard]] std::optional<QPointF> documentPointAt(const QPointF &widgetPoint) const;
    [[nodiscard]] QRectF widgetRectForDocumentRect(const QRectF &rect) const;
    [[nodiscard]] QRectF documentRectForWidgetRect(const QRectF &rect) const;
    void setTool(Tool tool);
    [[nodiscard]] Tool tool() const { return tool_; }
    void setBrushDiameter(double diameter) { brushDiameter_ = diameter; update(); }
    // Clone Stamp: the next click sets the source (what Alt-click does). Zoom: clicks zoom out (Alt inverts either way).
    // Shape and Crop: drawn out from the center (Alt inverts).
    void setCloneSourcePickArmed(bool armed) { if (cloneSourcePickArmed_ == armed) return; cloneSourcePickArmed_ = armed; refreshCursor(); emit cloneSourcePickChanged(armed); }
    [[nodiscard]] bool cloneSourcePickArmed() const { return cloneSourcePickArmed_; }
    void setZoomOutMode(bool out) { zoomOutMode_ = out; refreshCursor(); }
    [[nodiscard]] bool zoomOutMode() const { return zoomOutMode_; }
    void setDrawFromCenter(bool center) { drawFromCenter_ = center; }
    [[nodiscard]] bool drawFromCenter() const { return drawFromCenter_; }
    // Clone Stamp's cursor previews what a click would stamp, through the tip's hardness and at the brush's opacity.
    void setBrushTip(double hardness, double opacity) { brushHardness_ = hardness; brushOpacity_ = opacity; update(); }
    [[nodiscard]] double brushDiameter() const { return brushDiameter_; }
    void setBrushSmoothing(double smoothing) { brushSmoothing_ = smoothing; }
    [[nodiscard]] double brushSmoothing() const { return brushSmoothing_; }
    void setShapeCornerRadius(double radius) { shapeCornerRadius_ = radius; }
    void setShapeSmoothing(bool value) { shapeSmoothing_ = value; update(); }
    // What a dragged-out shape is drawn in: its fill, and a rectangle or ellipse's inside stroke (mac 503bda6).
    void setShapeDraftStyle(const QColor &fill, const QColor &stroke, double strokeWidth) { shapeDraftFill_ = fill; shapeDraftStroke_ = stroke; shapeDraftStrokeWidth_ = strokeWidth; update(); }
    bool shapeSmoothing() const { return shapeSmoothing_; }
    [[nodiscard]] double shapeCornerRadius() const { return shapeCornerRadius_; }
    void setCropRatio(double ratio);
    void setTransformAutoSelect(bool enabled) { transformAutoSelect_ = enabled; }
    void setLockTransformRatio(bool enabled) { lockTransformRatio_ = enabled; }
    void setShowTransformControls(bool enabled) { showTransformControls_ = enabled; update(); }
    [[nodiscard]] bool transformAutoSelects() const { return transformAutoSelect_; }
    [[nodiscard]] bool locksTransformRatio() const { return lockTransformRatio_; }
    [[nodiscard]] bool showsTransformControls() const { return showTransformControls_; }
    void setShowPixelGrid(bool enabled) { showPixelGrid_ = enabled; update(); }
    void setShowSampleRing(bool enabled) { showSampleRing_ = enabled; update(); }
    void setPaletteForeground(const QColor &color) { paletteForeground_ = color; }
    // While hardness is being changed the cursor also shows the fraction of its radius painted at full strength.
    void setHardnessRing(std::optional<double> hardness) { hardnessRing_ = hardness; update(); }
    [[nodiscard]] bool showsPixelGrid() const { return showPixelGrid_; }
    void setCloneSource(const QPointF &point) { setCloneTracking(point, std::nullopt); }
    void setCloneTracking(const std::optional<QPointF> &source, const std::optional<QPointF> &offset)
    { cloneSource_ = source; cloneOffset_ = offset; update(); }
    void setCloneAligned(bool aligned) { cloneAligned_ = aligned; update(); }
    [[nodiscard]] std::optional<QPointF> cloneIndicatorPosition() const
    {
        if (cloneSource_ && cloneOffset_ && cursorDocument_ && (brushDrawing_ || cloneAligned_)) return *cursorDocument_ + *cloneOffset_;
        return cloneSource_;
    }
    void setTransformMask(bool enabled) { transformMask_ = enabled; update(); }
    void setMaskTarget(bool enabled) { maskTarget_ = enabled; }
    void setEditorInteractionBlocked(bool blocked);
    [[nodiscard]] bool editorInteractionBlocked() const { return editorInteractionBlocked_; }
    // A dialog's pointer probe (Camera Raw: eyedroppers, targeted adjustment, guide lines, RGB readout). While on, the
    // canvas reports the pointer in document pixels instead of using the current tool, and `probeOverlay` may paint.
    void setProbeMode(bool enabled) { probeMode_ = enabled; probeDragging_ = false; setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor); update(); }
    [[nodiscard]] bool probeMode() const { return probeMode_; }
    void setProbeHover(bool enabled) { probeHover_ = enabled; }
    std::function<void(QPainter &, const QRectF &canvasRect, double zoom)> probeOverlay;
    // Progressive Blur's line in view coordinates, as macOS draws it (TransformOverlay.drawProgressiveLine): a solid
    // handle where it's sharp, a gray ring where it's fully blurred and, when radial, the dashed circle of full blur.
    static void paintProgressiveLine(QPainter &painter, const QPointF &start, const QPointF &end, bool radial);
    void setHueTargeting(bool enabled) { hueTargeting_ = enabled; hueTargetDragging_ = false; update(); }
    void setFloatingTransform(bool enabled) { floatingTransform_ = enabled; if (!enabled) { pixelDragging_ = false; pixelDragOffset_ = {}; } update(); }
    void setPersistentTransform(bool enabled) { persistentTransform_ = enabled; update(); }
    void setSelectedLayerIds(const QSet<QUuid> &ids) { selectedLayerIds_=ids; update(); }
    void toggleMarqueeKind() { setMarqueeElliptical(!ellipticalMarquee_); }
    void toggleLassoKind() { setPolygonalLasso(!polygonalLasso_); }
    [[nodiscard]] bool polygonalLasso() const { return polygonalLasso_; }
    void setMarqueeElliptical(bool enabled) { if (ellipticalMarquee_ == enabled) return; ellipticalMarquee_ = enabled; emit marqueeKindChanged(enabled); update(); }
    void setPolygonalLasso(bool enabled) { if (polygonalLasso_ == enabled) return; polygonalLasso_ = enabled; lassoPoints_.clear(); selectionDragging_ = false; emit lassoKindChanged(enabled); update(); }
    [[nodiscard]] bool isPolygonalLasso() const { return polygonalLasso_; }
    [[nodiscard]] int chosenSelectionMode() const { return selectionMode_; }
    // The cursor advertises the mode the next outline will have: a drag in progress keeps its own, otherwise the held
    // Shift (add) / Option (subtract) or the options-bar choice (mac EditorCanvas lassoCursor).
    void refreshSelectionCursor();
    [[nodiscard]] WandMode wandMode() const { return wandMode_; }
    void setWandMode(WandMode mode) {
        if (wandMode_ == mode) return;
        wandMode_ = mode;
        emit wandModeChanged(mode);
        update();
    }
    void toggleWandMode() {
        setWandMode(wandMode_ == WandMode::Wand ? WandMode::Object : WandMode::Wand);
    }
    void setSelectionMode(int mode) { selectionMode_ = std::clamp(mode, 0, 2); }
    void setSelectionAntialiased(bool enabled) { selectionAntialiased_ = enabled; }
    [[nodiscard]] ShapeKind shapeKind() const { return shapeKind_; }
    void setShapeKind(ShapeKind kind) {
        if (shapeKind_ == kind) return;
        shapeKind_ = kind;
        ellipticalShape_ = (kind == ShapeKind::Ellipse);
        emit shapeKindChanged(kind);
        update();
    }
    void toggleShapeKind() {
        if (shapeKind_ == ShapeKind::Rectangle) setShapeKind(ShapeKind::Ellipse);
        else if (shapeKind_ == ShapeKind::Ellipse) setShapeKind(ShapeKind::Line);
        else setShapeKind(ShapeKind::Rectangle);
    }
    [[nodiscard]] bool ellipticalShape() const { return shapeKind_ == ShapeKind::Ellipse; }
    void setEllipticalShape(bool enabled) { setShapeKind(enabled ? ShapeKind::Ellipse : ShapeKind::Rectangle); }
    [[nodiscard]] double shapeLineWidth() const { return shapeLineWidth_; }
    QString shapeLineStyle() const { return shapeLineStyle_; }
    QString shapeLineCap() const { return shapeLineCap_; }
    void setShapeLineStyle(const QString &style) { shapeLineStyle_ = style; update(); }
    void setShapeLineCap(const QString &cap) { shapeLineCap_ = cap; update(); }
    double penPressure() const { return penPressure_; }
    bool usingPen() const { return tabletDispatch_; }
    void setShapeLineWidth(double width) { shapeLineWidth_ = std::clamp(width, 1.0, 5000.0); update(); }
    void refreshPendingGradient();
    void resolvePendingGradient(bool commit = true);
    [[nodiscard]] bool hasPendingGradient() const { return pendingGradient_.has_value(); }
    // Applies or drops a distortion or a warp being shaped.
    void resolvePendingDistortion(bool apply = true);
    // The Move bar's Warp: bends the active picture layer over a mesh, until it's applied or cancelled.
    [[nodiscard]] bool canBeginWarp() const;
    void beginWarp();
    void resetWarp();
    [[nodiscard]] const std::optional<WarpMesh> &warp() const { return warp_; }
    void setWarp(const WarpMesh &mesh);
    void resolvePendingCrop(bool apply = true);
    [[nodiscard]] std::optional<QRectF> cropRect() const { return cropRect_; }
    [[nodiscard]] double cropRatio() const { return cropRatio_; }
    // Crop's Perspective: the four corners on show, the frame's own until one is dragged.
    void setCropPerspective(bool on);
    [[nodiscard]] std::optional<PerspectiveCrop::Corners> visibleCropCorners() const;
    [[nodiscard]] const std::optional<PerspectiveCrop::Corners> &cropCorners() const { return cropCorners_; }
    void setCropCorners(const PerspectiveCrop::Corners &corners);
    void invalidateDocument();
    // The composite on show (for tests and sampling).
    [[nodiscard]] const QImage &renderedImage() const { return renderedDocument_; }
    [[nodiscard]] quint64 renderGeneration() const { return renderGeneration_; }
    void setBlendModePreview(const std::optional<QUuid> &layerId, const std::optional<BlendMode> &mode);
    // A movie layer's frame while it plays or is scrubbed, drawn in place of the layer's image without touching the
    // document (mac moviePreview, displayedAsset(for:onCanvas:)). A null image clears it.
    void setMoviePreview(const QUuid &layerId, const QImage &frame);
    [[nodiscard]] bool hasMoviePreview() const { return moviePreview_.has_value(); }
    void setTextEditingLayer(const std::optional<QUuid> &id) { textEditingLayer_ = id; invalidateDocument(); }

signals:
    void penUsed();
    void zoomChanged(double zoom);
    void viewportChanged();
    void toolChanged(Tool tool);
    void cycleSmearModeRequested();
    void cycleToolModeRequested();
    void marqueeKindChanged(bool elliptical);
    // The Marquee being drawn changed size or place, or ended (the status bar shows its size).
    void marqueeDraftChanged();
    // A filter's point (Volumetric Light's light) clicked or dragged on the canvas, in document coordinates.
    void filterPointMoved(const QPointF &documentPoint);
    // Move tool, Alt-arrow: duplicate the selected layers and move the copies (mac aef9f9b).
    void duplicateNudgeRequested(const QPointF &offset);
    void lassoKindChanged(bool polygonal);
    void shapeKindChanged(ShapeKind kind);
    void layerTransformStarted(bool duplicate);
    void layerTransformChanged();
    void layerTransformFinished();
    void transformApplyRequested();
    void transformCancelRequested();
    void layerDistortionRequested(const QPolygonF &corners, bool maskOnly);
    void pendingDistortionChanged(bool pending);
    void layerWarpRequested(const WarpMesh &mesh);
    void warpChanged(bool warping);
    void pendingCropChanged(bool pending);
    void duplicateLayerForTransformRequested();
    void rectangularSelectionRequested(const QRect &rect, int mode);
    void ellipticalSelectionRequested(const QRect &rect, int mode, bool antialiased);
    void polygonSelectionRequested(const QPolygonF &points, int mode, bool antialiased);
    void selectionMoveRequested(const QPoint &offset);
    void selectedPixelsNudgeRequested(const QPoint &offset);
    void selectedPixelsDragStarted(bool duplicate);
    void cropRequested(const QRect &rect);
    void perspectiveCropRequested(const PerspectiveCrop::Corners &corners);
    void wandModeChanged(WandMode mode);
    void magicWandRequested(const QPoint &point, int mode);
    void objectSelectionRequested(const QPoint &point, int mode);
    void brushStrokeStarted(const QPointF &point, bool erasing);
    // Right-drag with a brush tool: the tip's new size (and, with Shift, hardness 0-1) (mac rightMouseDragged).
    void brushTipDragged(double diameter, double hardness);
    void brushStrokeContinued(const QPointF &point);
    void brushStrokeFinished();
    void brushStrokeCancelRequested();
    void cloneSourceRequested(const QPointF &point);
    void cloneStrokeStarted(const QPointF &point);
    void healingStrokeStarted(const QPointF &point);
    void blurStrokeStarted(const QPointF &point);
    void gradientRequested(const QPointF &start, const QPointF &end);
    void gradientCommitRequested();
    void gradientCancelRequested();
    void shapeCreated(ShapeKind kind, const QRectF &rect, double strokeWidth, double cornerRadius,
                      const std::optional<QPointF> &start = std::nullopt,
                      const std::optional<QPointF> &end = std::nullopt);
    void textBoxRequested(const QRectF &box, bool areaText);
    void textLayerEditRequested(const QUuid &id);
    void colorSampleRequested(const QPoint &point);
    void probePressed(const QPointF &documentPoint);
    void probeMoved(const QPointF &documentPoint, bool dragging);
    void probeReleased(const QPointF &documentPoint);
    void probeLeft();   // the pointer left the canvas
    void hueTargetStarted(const QPoint &point);
    void hueTargetDragged(double viewDelta, bool adjustsHue);
    void hueTargetFinished();
    void maskAloneExitRequested();
    void floatingTransformCommitRequested();
    void floatingTransformCancelRequested();
    void layerSelectionRequested(const QUuid &id);
    void layerSelectionExtendRequested(const QUuid &id);
    void cloneSourcePickChanged(bool armed);
    void guideChanged();

protected:
    void tabletEvent(QTabletEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    bool event(QEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool focusNextPrevChild(bool next) override { Q_UNUSED(next); return false; }

private:
    QWidget *gpuViewport_ = nullptr;
    bool gpuViewportAttempted_ = false;
    int gpuViewportMode_ = -1; // The CanvasPresentation the viewport was created (or refused) for.
    QImage displayImageCache_;
    qint64 displayImageKey_ = 0;
    void configurePresentation();
    void paintCanvas(QPainter &painter);
    [[nodiscard]] QRectF selectedLayersBounds() const;
    [[nodiscard]] QSet<QUuid> transformLayerIds() const;
    [[nodiscard]] bool transformsAsGroup() const;
    // Only the Move tool shows (and grabs) the transform box, as mac TransformOverlay does; painting must never move a layer.
    [[nodiscard]] bool transformControlsVisible() const { return tool_ == Tool::Move && (showTransformControls_ || persistentTransform_); }
    void drawCheckerboard(QPainter &painter, const QRectF &area) const;
    void startBackgroundRender();
    // Syncs the stroke's copy of the painted image into `snapshot`; the canvas rectangle the stroke changed since the
    // last render, or nothing when that render must be of the whole document.
    std::optional<QRect> mirrorStroke(Document &snapshot);
    [[nodiscard]] QImage reducedDisplay(int level);
    void patchReductions(const QRect &region);
    void zoomTo(double value, const QPointF &anchor);
    void refreshCursor();
    bool spaceHeld_ = false;
    // Right-drag with a brush tool resizes the tip (Shift: hardness) from its size at the press, the circle staying put.
    struct BrushTipDrag { QPointF start; QPointF document; double diameter = 0, hardness = 0; };
    std::optional<BrushTipDrag> brushTipDrag_;
    // Hold-to-use tool keys (see event()): the key held, the tool to go back to, and how long it has been down.
    std::optional<int> springKey_;
    Tool springFrom_ = Tool::Move;
    QElapsedTimer springTimer_;
    // The options bar's stand-ins for Alt gestures, which a desktop using Alt to move windows keeps for itself.
    bool cloneSourcePickArmed_ = false, zoomOutMode_ = false, drawFromCenter_ = false;
    [[nodiscard]] bool fromCenter(Qt::KeyboardModifiers modifiers) const { return modifiers.testFlag(Qt::AltModifier) != drawFromCenter_; }
    // A Marquee drawn, or a selection moved, against or past the view's edge pans the view toward the pointer.
    QTimer *autoscrollTimer_ = nullptr;
    QPointF autoscrollPosition_;
    Qt::KeyboardModifiers autoscrollModifiers_;
    [[nodiscard]] QPointF autoscrollDelta(const QPointF &position) const;
    void updateAutoscroll(const QPointF &position, Qt::KeyboardModifiers modifiers);
    // Shift during a stroke keeps it on a straight line across or down from where Shift was pressed (or the stroke began),
    // the axis settled by the first few pixels of movement (mac brushAxisAnchor).
    std::optional<QPointF> brushAxisAnchor_, brushLastPixel_;
    std::optional<bool> brushAxisHorizontal_;
    void startBrushAxis(const QPointF &point, Qt::KeyboardModifiers modifiers)
    {
        brushAxisAnchor_ = modifiers.testFlag(Qt::ShiftModifier) ? std::optional<QPointF>(point) : std::nullopt;
        brushAxisHorizontal_.reset(); brushLastPixel_ = point;
    }
    [[nodiscard]] bool isBrushTool() const { return tool_ == Tool::Brush || tool_ == Tool::Eraser || tool_ == Tool::Healing || tool_ == Tool::Clone || tool_ == Tool::Blur; }
    int spaceKey_ = 0;
    bool zoomDragging_ = false, zoomDragMoved_ = false;
    QPointF zoomDragStart_;
    double zoomDragOrigin_ = 1.0;

    std::shared_ptr<Document> document_;
    QImage renderedDocument_;
    bool renderDirty_ = true;
    bool renderAgain_ = false;
    quint64 renderGeneration_ = 0;
    QFutureWatcher<QImage> renderWatcher_;
    bool renderActive_ = false;
    // The image a stroke is painting, as the last render was given it. Renders get this copy, kept up to date one dirty
    // rectangle at a time, instead of the session's own image: a render in flight then never shares the image the
    // next dab writes into, which would make that dab copy all of it (tens of milliseconds on a large picture).
    struct StrokeMirror { QUuid layerId; bool mask = false; qint64 serial = 0; QImage image; };
    std::optional<StrokeMirror> strokeMirror_;
    // The last document sent to render, without its pixels (known by cache key), so the next render can tell whether
    // only the stroke's layer changed and redraw just its dirty rectangle into renderedDocument_.
    struct RenderedLayer {
        Layer layer; qint64 image = 0, mask = 0;
        bool operator==(const RenderedLayer &) const = default;
    };
    std::optional<QVector<RenderedLayer>> lastRendered_;
    // The display's power-of-two reductions of renderedDocument_ (8-bit), kept up to date rectangle by rectangle.
    QVector<QImage> reducedLevels_;
    qint64 reducedKey_ = 0;
    std::optional<QPair<QUuid, BlendMode>> blendModePreview_;
    std::optional<QPair<QUuid, QImage>> moviePreview_;
    std::optional<QUuid> textEditingLayer_;
    double zoom_ = 1.0;
    void fitOpened();
    bool fitPending_ = true;   // the opened document's fit waits for the canvas to be on screen
    QPointF panOffset_;
    QPoint lastMousePosition_;
    bool panning_ = false;
    bool navigatorVisible_ = true, navigatorDragging_ = false;
    bool canvasOnly_ = false;
    std::optional<CMYKProfile> proofProfile_;
    QImage proofCache_;
    bool gamutWarning_=false,proofEnabled_=true;
    qint64 proofSourceKey_ = 0;
    bool movingLayer_ = false;
    bool duplicateOnMove_ = false;
    bool duplicateIssued_ = false;
    enum class TransformDrag { None, Move, Resize, Rotate, Distort };
    TransformDrag transformDrag_ = TransformDrag::None;
    QPointF moveStartDocument_;
    QPointF moveStartOrigin_;
    LayerTransform transformStart_;
    std::optional<LayerTransform> maskPlacementStart_;
    bool transformMask_ = false;
    bool maskTarget_ = false;
    bool editorInteractionBlocked_ = false;
    bool probeMode_ = false;
    bool probeHover_ = false;
    bool probeDragging_ = false;
    bool hueTargeting_ = false;
    bool hueTargetDragging_ = false;
    QPointF hueTargetStart_;
    bool transformAutoSelect_ = false;
    bool lockTransformRatio_ = true;
    bool showTransformControls_ = true;
    bool showPixelGrid_ = true;
    bool floatingTransform_ = false;
    bool pixelDragging_ = false;
    QPointF pixelDragStart_;
    QPointF pixelDragOriginalOrigin_;
    QPoint pixelDragOffset_;
    bool persistentTransform_ = false;
    QSet<QUuid> selectedLayerIds_;
    QHash<QUuid,LayerTransform> transformOriginals_;
    QHash<QUuid,LayerTransform> maskPlacementOriginals_;
    double rotateStartAngle_ = 0.0;
    // Marquee and shape points snap to View > Snap To, as moved layers do (Control drags freely); a selection being
    // moved snaps its edges and middle.
    // The preview-only changes every render of the canvas applies: text being edited hidden, a blend mode being
    // tried, and a mask shown alone.
    void applyPreviewState(Document &snapshot) const;
    QRectF maskAloneBadgeRect() const;
    QPointF snapDragPoint(const QPointF &point, Qt::KeyboardModifiers modifiers);
    QPoint snapSelectionMoveEnd(const QPoint &current, Qt::KeyboardModifiers modifiers);
    std::optional<double> snapGuideX_;
    std::optional<double> snapGuideY_;
    QPoint resizeSign_;
    QPointF resizeOpposite_;
    std::array<QPointF, 4> distortionOriginal_{};
    std::array<QPointF, 4> distortionCorners_{};
    bool pendingDistortion_ = false;
    void endWarp(bool apply);
    [[nodiscard]] const Layer *warpedLayer() const;
    [[nodiscard]] std::optional<WarpMesh::Target> warpTargetAt(const QPointF &documentPoint) const;
    [[nodiscard]] QCursor warpCursor(const QPointF &documentPoint, Qt::KeyboardModifiers modifiers) const;
    void pressWarp(QMouseEvent *event);
    void dragWarp(QMouseEvent *event);
    void previewWarp(Document &snapshot) const;
    void paintWarp(QPainter &painter, const QRectF &canvas) const;
    std::optional<WarpMesh> warp_;
    struct WarpDrag { WarpMesh mesh; WarpMesh::Target target; QPointF start; };
    std::optional<WarpDrag> warpDrag_;
    // The layer as last warped for the canvas, and what it was made from.
    struct WarpPreview {
        WarpMesh mesh;
        LayerTransform transform;
        qint64 image = 0, mask = 0;
        std::optional<LayerTransform> maskPlacement;
        bool maskLinked = true;
        std::optional<LayerEffects> effects;
        std::optional<Layer> result;
        [[nodiscard]] bool sameSource(const WarpPreview &other) const {
            return mesh == other.mesh && transform == other.transform && image == other.image && mask == other.mask
                && maskPlacement == other.maskPlacement && maskLinked == other.maskLinked && effects == other.effects;
        }
    };
    mutable std::optional<WarpPreview> warpPreview_;
    bool distortMoveAll_ = false;
    Tool tool_ = Tool::Move;
    bool selectionDragging_ = false;
    bool movingSelection_ = false;
    enum class CropDrag { None, Create, Move, Resize, Corners };
    [[nodiscard]] int cropCornerAt(const QPointF &documentPoint) const;
    bool pressCropCorners(const QPointF &point);
    void dragCropCorners(const QPointF &point);
    [[nodiscard]] QCursor cropCornersCursor(const QPointF &documentPoint) const;
    void paintCropCorners(QPainter &painter, const QRectF &canvas) const;
    bool cropPerspective_ = false;
    std::optional<PerspectiveCrop::Corners> cropCorners_;
    PerspectiveCrop::Corners cropCornersStart_{};
    int cropCornerDragged_ = -1;
    CropDrag cropDrag_ = CropDrag::None;
    std::optional<QRectF> cropRect_;
    QRectF cropOriginal_;
    QPointF cropStart_;
    QPoint cropHandle_;
    double cropRatio_ = 0;
    QPoint selectionAnchor_;
    QPoint selectionCurrent_;
    QPolygonF lassoPoints_;
    bool polygonalLasso_ = false;
    int lassoMode_ = 0;
    bool ellipticalMarquee_ = false;
    WandMode wandMode_ = WandMode::Wand;
    int selectionMode_ = 0;
    int selectionDragMode_ = 0;              // the mode a marquee drag started with, whatever is held when it ends
    bool marqueeConstrainArmed_ = true;      // a Shift held from the press chose Add; only a fresh Shift squares the box
    QRect marqueeRect(Qt::KeyboardModifiers modifiers) const;
    // Where the pointer and the Marquee's starting corner were when Space went down mid-drag, and the box's size.
    struct MarqueeMove { QPoint pixel, anchor, size; };
    std::optional<MarqueeMove> marqueeMoveStart_;
    // A Move tool resize's size or rotation's angle, and where the pointer is (document pixels), while dragging.
    std::optional<DragOutSize> transformReadout_;
    bool showsDistances_ = false;
    QVector<DistanceLine> distanceLines_;
    [[nodiscard]] QVector<QRectF> layerBoxes(const QSet<QUuid> &excluding) const;
    void updateMovingDistances(const QRectF &box, const QSet<QUuid> &moving);
    std::optional<QPointF> filterPoint_;
    bool filterPointDragging_ = false;
    bool pickerSampling_ = false;
public:
    // What's being dragged out, for the label beside the pointer (mac de6837b dragOutSize, 1315aae): a Marquee's or
    // shape's width and height at the corner being dragged, a line's length at its end, a layer's size as the Move tool
    // resizes it or its angle as it turns, with that point in document pixels. None between drags.
    [[nodiscard]] std::optional<DragOutSize> dragOutSize() const;
    // Rotation is from just outside a corner of `box`, within 26 screen points of it (mac 90e7948).
    [[nodiscard]] bool nearRotationCorner(const QRectF &box, const QPointF &point) const;
    // The direction of `box`'s corner nearest `point`, counterclockwise from the right with y up, for the pointer.
    [[nodiscard]] static double cornerAngle(const QRectF &box, const QPointF &point);
    [[nodiscard]] static QCursor rotationCursor(double angle);
    // View › Show › Distances (mac 8fb163e): pixel gaps while a layer is moved, and with Ctrl held over another layer.
    void setShowsDistances(bool shown);
    [[nodiscard]] bool showsDistances() const { return showsDistances_; }
    [[nodiscard]] const QVector<DistanceLine> &distanceLines() const { return distanceLines_; }
    // The hover gaps for the pointer where it is, as Ctrl goes down or up or the pointer moves.
    void updateHoverDistances(Qt::KeyboardModifiers modifiers);
    // The Marquee being drawn, in document pixels (mac selectionSize: the status bar shows it as it's drawn).
    [[nodiscard]] std::optional<QRect> marqueeDraft() const
    {
        if (!selectionDragging_ || tool_ != Tool::Marquee) return std::nullopt;
        return marqueeRect(QGuiApplication::keyboardModifiers());
    }
private:
    bool selectionAntialiased_ = true;
    bool brushDrawing_ = false;
    std::optional<QPointF> lastBrushPoint_;
    std::optional<QUuid> lastBrushLayerId_;
    bool lastBrushMask_ = false;
    bool creationDragging_ = false;
    std::optional<double> hardnessRing_;
    double brushHardness_ = 1, brushOpacity_ = 1;
    int gradientHandle_ = 0; // 0: new/end, 1: start, 2: end
    std::optional<QPair<QPointF, QPointF>> pendingGradient_;
    bool creationSquare_ = false;
    bool creationFromCenter_ = false;
    QPointF creationAnchor_;
    QPointF creationCurrent_;
    ShapeKind shapeKind_ = ShapeKind::Rectangle;
    bool ellipticalShape_ = false;
    double shapeCornerRadius_ = 0;
    double penPressure_ = 1;
    bool tabletDispatch_ = false;
    bool shapeSmoothing_ = false;
    QString shapeLineStyle_ = "Solid", shapeLineCap_ = "Square";
    bool middleZoom_ = false;
    double zoomDragPreviousX_ = 0;
    double shapeLineWidth_ = 4.0;
    QColor shapeDraftFill_ = Qt::black, shapeDraftStroke_ = Qt::black;
    double shapeDraftStrokeWidth_ = 0;
    double brushDiameter_ = 40;
    double brushSmoothing_ = 0.0;
    std::optional<QPointF> cursorDocument_;
    std::optional<QPointF> cloneSource_;
    std::optional<QPointF> cloneOffset_;
    bool cloneAligned_ = true;
    bool showSampleRing_ = true;
    bool samplingColor_ = false;
    QColor paletteForeground_ = Qt::black;
    QColor sampleOriginal_ = Qt::black;
    QColor sampleCurrent_ = Qt::black;
    qint64 selectionOutlineKey_ = 0;
    QPainterPath selectionOutline_;
    EditorSession *session_ = nullptr;
    bool guideDragging_ = false;
};

} // namespace compositor
