#include "core/EditorSession.h"
#include "rendering/ShapeLine.h"
#include "io/PdfImporter.h"
#include "rendering/ShapePath.h"
#include "rendering/DeepImage.h"
#include "core/SelectionOps.h"
#include "io/ProjectReader.h"
#include "io/ProjectWriter.h"
#include "io/AdjustmentJson.h"
#include "io/PSDReader.h"
#include "io/SvgImporter.h"
#include "rendering/TextLayout.h"
#include <QRegularExpression>

#include "rendering/LayerRenderer.h"
#include "rendering/RasterOperations.h"
#include "rendering/SubjectRemoval.h"
extern "C" {
#include "BrushPixels.h"
}

#include <QPainter>
#include <QThread>
#include <cstring>
#include <QPainterPath>
#include <QFontMetrics>
#include <QFileInfo>
#include <QJsonArray>
#include <QRandomGenerator>

#include <algorithm>
#include <cmath>
#include <deque>

namespace compositor {

quint64 EditorSession::advanceRevision() noexcept
{
    ++sessionRevision_;
    if (document_) {
        document_->generation = sessionRevision_;
    }
    return sessionRevision_;
}

void EditorSession::setDocument(std::shared_ptr<Document> document, bool markSaved)
{
    floating_.reset();
    document_ = std::move(document);
    selectedLayerIds_.clear();
    advanceRevision();
    if (document_) {
        if (document_->activeLayerId) selectedLayerIds_.insert(*document_->activeLayerId);
    }
    history_.reset();
    editDepth_ = 0;
    pendingFilter_ = {};
    if (markSaved) history_.markSaved(); else history_.markModified();
}

int EditorSession::indexOf(const QUuid &id) const
{
    if (!document_) return -1;
    for (int i = 0; i < document_->layers.size(); ++i) if (document_->layers.at(i).id == id) return i;
    return -1;
}

Layer *EditorSession::activeLayer()
{
    if (!document_ || !document_->activeLayerId) return nullptr;
    const int index = indexOf(*document_->activeLayerId);
    return index < 0 ? nullptr : &document_->layers[index];
}

const Layer *EditorSession::activeLayer() const
{
    if (!document_ || !document_->activeLayerId) return nullptr;
    const int index = indexOf(*document_->activeLayerId);
    return index < 0 ? nullptr : &document_->layers.at(index);
}

void EditorSession::createDocument(int width, int height, bool emptyLayer, double resolution, const std::optional<QColor> &background)
{
    if (width < 1 || width > 30000 || height < 1 || height > 30000 || qint64(width)*height>DocumentLimits::maxSurfacePixels || !std::isfinite(resolution) || resolution<1 || resolution>9600) return;
    beginEdit(QStringLiteral("New Canvas"));
    document_ = std::make_shared<Document>();
    document_->formatVersion = 9;
    document_->id = QUuid::createUuid();
    document_->generation = 1;
    document_->canvasSize = QSize(width, height);
    document_->resolution = resolution;
    if (emptyLayer) {
        Layer layer;
        layer.id = QUuid::createUuid();
        layer.name = QStringLiteral("Layer 1");
        if(background){layer.image=QImage(QSize(width,height),QImage::Format_RGBA8888_Premultiplied);layer.image.fill(*background);}
        layer.transform.size = document_->canvasSize;
        document_->layers.push_back(layer);
        document_->activeLayerId = layer.id;
        selectedLayerIds_ = {layer.id};
    } else {
        selectedLayerIds_.clear();
    }
    endEdit();
}

bool EditorSession::openProject(const QString &path)
{
    ProjectWriter::recoverInterruptedPackage(path);
    auto loaded = std::make_shared<Document>(ProjectReader::load(path));
    setDocument(std::move(loaded));
    return true;
}

bool EditorSession::insertImage(const QImage &image, const QString &name, const std::optional<QPointF> &center)
{
    if (image.isNull() || image.width() < 1 || image.height() < 1 || image.width() > 30000 || image.height() > 30000) return false;
    qint64 used = 0;
    if (document_) {
        for (const Layer &layer : document_->layers) {
            used += qint64(layer.image.width()) * layer.image.height();
            used += qint64(layer.mask.width()) * layer.mask.height();
        }
    }
    if (qint64(image.width()) * image.height() > DocumentLimits::documentPixelBudget() - used) return false;
    beginEdit(QStringLiteral("Import Image"));
    // With no document the image decides the canvas, so a drop point means nothing yet (mac importImages).
    const std::optional<QPointF> placement = document_ ? center : std::nullopt;
    if (!document_) {
        document_ = std::make_shared<Document>();
        document_->formatVersion = 9;
        document_->id = QUuid::createUuid();
        document_->generation = 1;
        document_->canvasSize = image.size();
    }
    Layer layer;
    layer.id = QUuid::createUuid();
    layer.name = name.trimmed().isEmpty() ? nextName(QStringLiteral("Layer")) : name.trimmed();
    layer.image = DeepImage::canonical(image);
    layer.transform.size = image.size();
    const QPointF target = placement.value_or(QPointF(document_->canvasSize.width() / 2.0, document_->canvasSize.height() / 2.0));
    layer.transform.origin = QPointF(std::floor(target.x() - image.width() / 2.0), std::floor(target.y() - image.height() / 2.0));
    if (const Layer *active = activeLayer()) layer.parentId = active->group ? document_->activeLayerId : active->parentId;
    document_->layers.push_back(layer);
    selectLayer(layer.id);
    endEdit();
    return true;
}

bool EditorSession::insertSvg(const QString &path, const std::optional<QPointF> &center, QString *error)
{
    qint64 usedPixels = 0;
    if (document_) {
        for (const Layer &l : document_->layers) {
            if (!l.image.isNull()) usedPixels += (qint64(l.image.width()) * l.image.height());
            if (!l.mask.isNull()) usedPixels += (qint64(l.mask.width()) * l.mask.height());
        }
    }
    const qint64 remaining = std::max(0LL, DocumentLimits::documentPixelBudget() - usedPixels);
    const std::optional<QSize> fitting = document_ ? std::make_optional(document_->canvasSize) : std::nullopt;
    const QImage image = SvgImporter::read(path, fitting, remaining, error);
    if (image.isNull()) return false;
    return insertImage(image, QFileInfo(path).completeBaseName(), center);
}

bool EditorSession::insertPhotoshop(const PSDImportResult &imported, const QString &named,
                                    const std::optional<QPointF> &center, QString *error)
{
    if (confirmConversions_ && !imported.conversions.isEmpty()) {
        if (!confirmConversions_(imported.conversions)) {
            if (error) *error = QStringLiteral("Import cancelled by user.");
            return false;
        }
    }

    const auto &incoming = imported.document.layers;
    const bool wrapping = (document_ != nullptr);
    const int added = incoming.size() + (wrapping ? 1 : 0);
    const int currentCount = document_ ? document_->layers.size() : 0;
    if (currentCount + added > 10000) {
        if (error) *error = QStringLiteral("The document exceeds the 10,000 layer limit.");
        return false;
    }

    qint64 usedPixels = 0;
    if (document_) {
        for (const Layer &l : document_->layers) {
            if (!l.image.isNull()) usedPixels += (qint64(l.image.width()) * l.image.height());
            if (!l.mask.isNull()) usedPixels += (qint64(l.mask.width()) * l.mask.height());
        }
    }
    for (const Layer &l : incoming) {
        if (!l.image.isNull()) usedPixels += (qint64(l.image.width()) * l.image.height());
        if (!l.mask.isNull()) usedPixels += (qint64(l.mask.width()) * l.mask.height());
    }
    if (usedPixels > DocumentLimits::documentPixelBudget()) {
        if (error) *error = QStringLiteral("The image is too large to import.");
        return false;
    }

    beginEdit(QStringLiteral("Import Photoshop File"));

    if (!document_) {
        document_ = std::make_shared<Document>();
        document_->formatVersion = 9;
        document_->id = QUuid::createUuid();
        document_->generation = 1;
        document_->canvasSize = imported.document.canvasSize;
        document_->resolution = imported.document.resolution;
        document_->layers = incoming;
        QUuid activeId;
        for (int i = document_->layers.size() - 1; i >= 0; --i) {
            if (!document_->layers[i].parentId) {
                activeId = document_->layers[i].id;
                break;
            }
        }
        if (activeId.isNull() && !document_->layers.isEmpty()) {
            activeId = document_->layers.last().id;
        }
        document_->activeLayerId = activeId;
        selectedLayerIds_ = activeId.isNull() ? QSet<QUuid>{} : QSet<QUuid>{activeId};
        endEdit();
        return true;
    }

    Layer group;
    group.id = QUuid::createUuid();
    group.name = named.trimmed().isEmpty() ? nextName(QStringLiteral("Folder")) : named.trimmed();
    group.group = true;
    group.transform.origin = QPointF(0, 0);
    group.transform.size = document_->canvasSize;

    const Layer *active = activeLayer();
    group.parentId = (active && active->group) ? std::optional<QUuid>(active->id) : (active ? active->parentId : std::nullopt);

    QVector<Layer> adjustedIncoming = incoming;
    if (center.has_value()) {
        QRectF box;
        bool hasBox = false;
        for (const Layer &l : adjustedIncoming) {
            if (!l.group && l.transform.size.width() > 0 && l.transform.size.height() > 0) {
                const QRectF r(l.transform.origin, l.transform.size);
                box = hasBox ? box.united(r) : r;
                hasBox = true;
            }
        }
        if (hasBox && !box.isNull() && !box.isEmpty() && std::isfinite(box.x()) && std::isfinite(box.y())) {
            const double dx = center->x() - box.center().x();
            const double dy = center->y() - box.center().y();
            for (Layer &l : adjustedIncoming) {
                l.transform.origin.rx() += dx;
                l.transform.origin.ry() += dy;
            }
        }
    }

    for (Layer &l : adjustedIncoming) {
        if (!l.parentId) {
            l.parentId = group.id;
        }
    }

    document_->layers.push_back(std::move(group));
    for (Layer &l : adjustedIncoming) {
        document_->layers.push_back(std::move(l));
    }

    document_->activeLayerId = group.id;
    selectedLayerIds_ = {group.id};

    endEdit();
    return true;
}

bool EditorSession::insertPixelLayer(const QImage &image, const QPointF &origin, const QString &name,
                                     const QString &historyName, bool dropsSelection, bool besideFolder)
{
    if (!document_ || image.isNull() || image.width() > 30000 || image.height() > 30000
        || qint64(image.width()) * image.height() > DocumentLimits::maxSurfacePixels) return false;
    Layer layer; layer.id = QUuid::createUuid(); layer.name = name.trimmed().isEmpty() ? nextName(QStringLiteral("Layer")) : name.trimmed();
    layer.image = DeepImage::canonical(image); layer.transform.origin = origin; layer.transform.size = image.size();
    const Layer *active = activeLayer();
    const bool intoFolder = active && active->group && !besideFolder;
    layer.parentId = intoFolder ? document_->activeLayerId : active ? active->parentId : std::nullopt;
    // Into a folder, at its top; beside one, just above the folder and all it holds.
    int index = intoFolder ? newLayerIndex() : active ? indexOf(active->id) + 1 : document_->layers.size();
    if (active && active->group && besideFolder) {
        const QSet<QUuid> inside = descendantIds(active->id);
        for (int i = document_->layers.size() - 1; i >= 0; --i) if (inside.contains(document_->layers.at(i).id)) { index = std::max(index, i + 1); break; }
    }
    beginEdit(historyName); document_->layers.insert(index, layer); adoptClipping(layer.id, document_->layers);
    if (dropsSelection) document_->selection.reset(); selectLayer(layer.id); endEdit(); return true;
}

std::optional<QPair<QImage, QPoint>> EditorSession::copiedPixels(bool merged) const
{
    if (!document_) return std::nullopt;
    QImage canvas;
    if (merged) canvas = LayerRenderer::flattened(*document_);
    else {
        const Layer *layer = activeLayer(); if (!layer || layer->group) return std::nullopt;
        // The layer's own pixels as they sit on the canvas, without its mask, opacity, blend mode or effects (mac
        // renderSelectedPixels); a mask comes as opaque gray, where it sits, its edge tone past its pixels.
        Layer copy = *layer; copy.parentId.reset(); copy.maskSourceId.reset(); copy.visible = true; copy.opacity = 1;
        copy.blendMode = BlendMode::Normal; copy.effects.reset(); copy.adjustment = {};
        if (maskSelected_) {
            if (copy.mask.isNull()) return std::nullopt;
            const QImage gray = copy.mask.convertToFormat(QImage::Format_Grayscale8);
            int edge = 0, count = 0;
            for (int y = 0; y < gray.height(); ++y) for (int x = 0; x < gray.width(); ++x)
                if (x == 0 || y == 0 || x + 1 == gray.width() || y + 1 == gray.height()) { edge += gray.constScanLine(y)[x]; ++count; }
            // Covering the layer, a mask is black past it; placed apart, it shows its edge tone (mac LayerMask.background).
            const int background = !copy.maskPlacement ? 0 : (count && edge * 2 >= count * 255 ? 255 : 0);
            canvas = QImage(document_->canvasSize, QImage::Format_RGBA8888_Premultiplied);
            canvas.fill(QColor(background, background, background));
            if (copy.maskPlacement) copy.transform = *copy.maskPlacement;
            copy.image = gray.convertToFormat(QImage::Format_RGBA8888); copy.mask = {}; copy.maskPlacement.reset();
            Document one = *document_; one.layers = {copy}; one.selection.reset();
            QPainter painter(&canvas); LayerRenderer::draw(painter, one); painter.end();
        } else {
            if (copy.image.isNull()) return std::nullopt;
            copy.mask = {}; copy.maskPlacement.reset();
            Document one = *document_; one.layers = {copy}; one.selection.reset(); canvas = LayerRenderer::flattened(one);
        }
    }
    QRect region(QPoint(), document_->canvasSize);
    if (document_->selection) {
        const QImage selection = document_->selection->convertToFormat(QImage::Format_Grayscale8);
        int left = selection.width(), top = selection.height(), right = -1, bottom = -1;
        for (int y = 0; y < selection.height(); ++y) { const uchar *row = selection.constScanLine(y); for (int x = 0; x < selection.width(); ++x) if (row[x]) {
            left = std::min(left, x); top = std::min(top, y); right = std::max(right, x); bottom = std::max(bottom, y);
        } }
        if (right < left) return std::nullopt;
        region = QRect(QPoint(left, top), QPoint(right, bottom));
        QImage coverage(selection.size(), QImage::Format_RGBA8888_Premultiplied); coverage.fill(Qt::transparent);
        for (int y = 0; y < selection.height(); ++y) { const uchar *source = selection.constScanLine(y); uchar *out = coverage.scanLine(y); for (int x = 0; x < selection.width(); ++x) {
            out[x * 4] = out[x * 4 + 1] = out[x * 4 + 2] = out[x * 4 + 3] = source[x];
        } }
        QPainter clip(&canvas); clip.setCompositionMode(QPainter::CompositionMode_DestinationIn); clip.drawImage(0, 0, coverage); clip.end();
    }
    return QPair<QImage, QPoint>(canvas.copy(region), region.topLeft());
}

static bool maskHasCoverage(const QImage &source);

bool EditorSession::replaceSelection(const QImage &mask, const QString &historyName)
{
    if (!document_) return false;
    if (mask.isNull() || !maskHasCoverage(mask)) { deselect(); return false; }
    beginEdit(historyName);
    document_->selection = mask.convertToFormat(QImage::Format_Grayscale8);
    endEdit();
    return true;
}

void EditorSession::previewSelection(const std::optional<QImage> &mask)
{
    if (!document_) return;
    document_->selection = mask;
}

void EditorSession::selectAll()
{
    if (!document_) return;
    QImage mask(document_->canvasSize, QImage::Format_Grayscale8); mask.fill(255);
    if (document_->selection && *document_->selection == mask) return;
    beginEdit(QStringLiteral("Select All")); document_->selection = mask; endEdit();
}

void EditorSession::deselect()
{
    if (!document_ || !document_->selection) return;
    beginEdit(QStringLiteral("Deselect")); document_->selection.reset(); endEdit();
}

void EditorSession::invertSelection()
{
    if (!document_ || !document_->selection) return;
    beginEdit(QStringLiteral("Inverse"));
    QImage mask = document_->selection->convertToFormat(QImage::Format_Grayscale8);
    for (int y = 0; y < mask.height(); ++y) {
        uchar *row = mask.scanLine(y);
        for (int x = 0; x < mask.width(); ++x) row[x] = uchar(255 - row[x]);
    }
    // The inverse of everything is no selection at all, as in Photoshop (mac 133c34a) - not an invisible empty one
    // that quietly stops every brush.
    const bool empty = std::all_of(mask.constBits(), mask.constBits() + mask.sizeInBytes(), [](uchar v) { return v == 0; });
    if (empty) document_->selection.reset(); else document_->selection = mask;
    endEdit();
}

static bool maskHasCoverage(const QImage &source)
{
    const QImage mask = source.convertToFormat(QImage::Format_Grayscale8);
    for (int y = 0; y < mask.height(); ++y) {
        const uchar *row = mask.constScanLine(y);
        for (int x = 0; x < mask.width(); ++x) if (row[x]) return true;
    }
    return false;
}

// The selection as an upright rectangle of whole pixels, fully selected inside and not at all outside, when it is one.
static std::optional<QRect> rectangularSelection(const QImage &selection)
{
    const QImage mask = selection.convertToFormat(QImage::Format_Grayscale8);
    QRect box;
    for (int y = 0; y < mask.height(); ++y) {
        const uchar *row = mask.constScanLine(y);
        for (int x = 0; x < mask.width(); ++x) {
            if (row[x] != 0 && row[x] != 255) return std::nullopt;
            if (row[x]) box |= QRect(x, y, 1, 1);
        }
    }
    if (box.isEmpty()) return std::nullopt;
    for (int y = box.top(); y <= box.bottom(); ++y) {
        const uchar *row = mask.constScanLine(y);
        for (int x = box.left(); x <= box.right(); ++x) if (!row[x]) return std::nullopt;
    }
    return box;
}

static bool resizeSelectionMask(std::shared_ptr<Document> &document, int amount, bool expand, DocumentHistory &history)
{
    if (!document || !document->selection || amount < 1 || amount > 500 || !maskHasCoverage(*document->selection)) return false;
    QImage result;
    // A rectangle grows and shrinks as a rectangle, its corners sharp (mac 9986d12: the band's joins are mitered); any
    // other outline by a disc, its curves staying round.
    if (const auto box = rectangularSelection(*document->selection)) {
        const QRect grown = box->adjusted(expand ? -amount : amount, expand ? -amount : amount, expand ? amount : -amount, expand ? amount : -amount);
        // Contracted past its own size it is nothing (QRect would turn the inverted box the right way round again).
        const QRect sized = grown.width() > 0 && grown.height() > 0 ? grown.intersected(QRect(QPoint(), document->selection->size())) : QRect();
        result = QImage(document->selection->size(), QImage::Format_Grayscale8);
        result.fill(0);
        if (!sized.isEmpty()) { QPainter p(&result); p.fillRect(sized, QColor(255, 255, 255)); }
    } else {
        result = expand ? SelectionOps::dilated(*document->selection, amount) : SelectionOps::eroded(*document->selection, amount);
    }
    if (result == *document->selection) return false;
    history.begin(expand ? QStringLiteral("Expand Selection") : QStringLiteral("Contract Selection"), document);
    document->selection = result;
    history.end(document);
    return true;
}

bool EditorSession::expandSelection(int amount) { return resizeSelectionMask(document_, amount, true, history_); }
bool EditorSession::contractSelection(int amount) { return resizeSelectionMask(document_, amount, false, history_); }

bool EditorSession::featherSelection(int amount)
{
    if (!document_ || !document_->selection || amount < 1 || amount > 250 || !maskHasCoverage(*document_->selection))
        return false;
    // Each Feather adds to the last, up to 250 pixels: the hard edge feathered by the total (mac 9986d12).
    const bool feathered = document_->selectionHard && document_->selectionFeatherKey == document_->selection->cacheKey();
    const QImage hard = feathered ? *document_->selectionHard : *document_->selection;
    const double total = std::min(250.0, (feathered ? document_->selectionFeather : 0.0) + amount);
    const QImage result = RasterOperations::featherMask(hard, total);
    if (result == *document_->selection) return false;
    beginEdit(QStringLiteral("Feather Selection"));
    document_->selection = result;
    document_->selectionHard = hard;
    document_->selectionFeather = total;
    document_->selectionFeatherKey = document_->selection->cacheKey();
    endEdit();
    return true;
}

bool EditorSession::showsSelectionEdges() const
{
    return !document_ || !document_->selection || !hiddenSelectionEdges_ || *hiddenSelectionEdges_ != document_->selection->cacheKey();
}

void EditorSession::setShowsSelectionEdges(bool shows)
{
    if (shows || !document_ || !document_->selection) hiddenSelectionEdges_.reset();
    else hiddenSelectionEdges_ = document_->selection->cacheKey();
}

std::optional<QSize> EditorSession::selectionSize() const
{
    if (!document_ || !document_->selection) return std::nullopt;
    const std::optional<QRect> box = selectionBounds();
    if (!box || box->isEmpty()) return std::nullopt;
    const QRect onCanvas = box->intersected(QRect(QPoint(), document_->canvasSize));
    return onCanvas.isEmpty() ? std::nullopt : std::optional<QSize>(onCanvas.size());
}

std::optional<int> EditorSession::selectionFeather() const
{
    if (!document_ || !document_->selection || !document_->selectionHard || document_->selectionFeatherKey != document_->selection->cacheKey()
        || document_->selectionFeather <= 0) return std::nullopt;
    return std::max(1, int(std::lround(document_->selectionFeather)));
}

bool EditorSession::moveSelection(const QPoint &offset)
{
    if (!document_ || !document_->selection || offset.isNull()) return false;
    // A run of moves is applied to the mask the run started from, so an outline taken off the canvas and back is whole again.
    QImage base;
    QPoint total = offset;
    if (selectionMoveRun_ && selectionMoveRun_->resultKey == document_->selection->cacheKey()) {
        base = selectionMoveRun_->base;
        total = selectionMoveRun_->offset + offset;
    } else {
        base = document_->selection->convertToFormat(QImage::Format_Grayscale8);
    }
    if (!SelectionOps::hasCoverage(base)) return false;
    const QImage moved = SelectionOps::shifted(base, total);
    beginEdit(QStringLiteral("Move Selection")); document_->selection = moved; endEdit();
    selectionMoveRun_ = SelectionMoveRun{base, total, document_->selection->cacheKey()};
    return true;
}

bool EditorSession::nudgeSelectedPixels(const QPoint &offset)
{
    if (offset.isNull() || !beginSelectionTransform(false, QStringLiteral("Move Pixels"))) return false;
    Layer *floating = activeLayer();
    if (!floating) { cancelSelectionTransform(); return false; }
    floating->transform.origin += offset;
    return commitSelectionTransform();
}

static QImage combineSelection(const std::optional<QImage> &current, const QImage &shape, SelectionMode mode)
{
    if (mode == SelectionMode::Replace || !current) return shape;
    QImage result = current->convertToFormat(QImage::Format_Grayscale8);
    const QImage input = shape.convertToFormat(QImage::Format_Grayscale8);
    for (int y = 0; y < result.height(); ++y) {
        uchar *out = result.scanLine(y); const uchar *in = input.constScanLine(y);
        for (int x = 0; x < result.width(); ++x)
            out[x] = mode == SelectionMode::Add ? std::max(out[x], in[x]) : uchar((int(out[x]) * (255 - int(in[x])) + 127) / 255);
    }
    return result;
}

static QImage clippedPixels(const QImage &originalImage, const QImage &editedImage,
                            const Layer &layer, const std::optional<QImage> &selection)
{
    if (!selection) return editedImage;
    if(DeepImage::isDeep(originalImage)||DeepImage::isDeep(editedImage)) {
        QImage result=originalImage.convertToFormat(QImage::Format_RGBA32FPx4_Premultiplied);
        const QImage changed=editedImage.convertToFormat(result.format());
        const QImage mask=selection->convertToFormat(QImage::Format_Grayscale8);
        const QTransform mapping=LayerRenderer::pixelToDocument(layer.transform,result.size());
        for(int y=0;y<result.height();++y){auto *p=reinterpret_cast<float *>(result.scanLine(y));const auto *e=reinterpret_cast<const float *>(changed.constScanLine(y));for(int x=0;x<result.width();++x){const QPointF at=mapping.map(QPointF(x+.5,y+.5));const QPoint pos(qFloor(at.x()),qFloor(at.y()));const float t=mask.rect().contains(pos)?mask.constScanLine(pos.y())[pos.x()]/255.0f:0;for(int c=0;c<4;++c)p[x*4+c]=p[x*4+c]*(1-t)+e[x*4+c]*t;}}
        return result.convertToFormat(DeepImage::canonical(originalImage).format());
    }
    QImage original = originalImage.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    const QImage edited = editedImage.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    const QImage mask = selection->convertToFormat(QImage::Format_Grayscale8);
    QTransform toDocument;
    toDocument.translate(layer.transform.center().x(), layer.transform.center().y());
    toDocument.rotate(layer.transform.rotation);
    toDocument.scale(layer.transform.flipX ? -1 : 1, layer.transform.flipY ? -1 : 1);
    const double sx = layer.transform.size.width() / std::max(1, original.width());
    const double sy = layer.transform.size.height() / std::max(1, original.height());
    for (int y = 0; y < original.height(); ++y) {
        uchar *out = original.scanLine(y); const uchar *change = edited.constScanLine(y);
        for (int x = 0; x < original.width(); ++x) {
            const QPointF local((x + .5) * sx - layer.transform.size.width() / 2,
                                (y + .5) * sy - layer.transform.size.height() / 2);
            const QPointF mapped = toDocument.map(local);
            const QPoint point(qFloor(mapped.x()), qFloor(mapped.y()));
            const int coverage = QRect(QPoint(), mask.size()).contains(point) ? mask.constScanLine(point.y())[point.x()] : 0;
            for (int channel = 0; channel < 4; ++channel) {
                const int offset = x * 4 + channel;
                out[offset] = uchar((int(out[offset]) * (255 - coverage) + int(change[offset]) * coverage + 127) / 255);
            }
        }
    }
    return original;
}

// A drawn outline combined with the selection, as one undo step. A shape that encloses nothing deselects in New mode, as
// a lasso click does in Photoshop; subtracting from no selection selects nothing new, so nothing changes.
static bool commitShape(EditorSession &session, std::shared_ptr<Document> &document, const QImage &shape, SelectionMode mode, const QString &name)
{
    if (!document || (mode == SelectionMode::Subtract && !document->selection)) return false;
    const QImage result = combineSelection(document->selection, shape, mode);
    if (document->selection && *document->selection == result) return false;
    session.beginEdit(name); document->selection = result; session.endEdit();
    return true;
}

static bool encloses(const QRectF &bounds) { return bounds.width() > 0 && bounds.height() > 0; }

bool EditorSession::setRectangularSelection(const QRect &rect, SelectionMode mode)
{
    if (!document_) return false;
    if (rect.width() <= 0 || rect.height() <= 0) {
        if (mode != SelectionMode::Replace || !document_->selection) return false;
        deselect(); return true;
    }
    QImage shape(document_->canvasSize, QImage::Format_Grayscale8); shape.fill(0);
    QPainter painter(&shape); painter.fillRect(rect.intersected(QRect(QPoint(), document_->canvasSize)), Qt::white); painter.end();
    return commitShape(*this, document_, shape, mode, QStringLiteral("Rectangular Marquee"));
}

static bool paintedSelection(EditorSession &session, std::shared_ptr<Document> &document, const QPainterPath &path,
                             SelectionMode mode, const QString &name, bool antialiased)
{
    if (!document) return false;
    if (!encloses(path.boundingRect())) {
        if (mode != SelectionMode::Replace || !document->selection) return false;
        session.deselect(); return true;
    }
    QImage shape(document->canvasSize, QImage::Format_Grayscale8); shape.fill(0);
    QPainter painter(&shape); painter.setRenderHint(QPainter::Antialiasing, antialiased); painter.fillPath(path, Qt::white); painter.end();
    return commitShape(session, document, shape, mode, name);
}

bool EditorSession::setEllipticalSelection(const QRect &rect, SelectionMode mode, bool antialiased)
{
    QPainterPath path; path.addEllipse(QRectF(rect));
    return paintedSelection(*this, document_, path, mode, QStringLiteral("Elliptical Marquee"), antialiased);
}

bool EditorSession::setPolygonSelection(const QPolygonF &points, SelectionMode mode, bool antialiased, const QString &name)
{
    QPainterPath path;
    if (points.size() >= 3) { path.addPolygon(points); path.closeSubpath(); }
    return paintedSelection(*this, document_, path, mode, name, antialiased);
}

// What selection-from-image tools read at canvas size: every visible layer as shown, or just the active layer's own
// pixels without its mask, opacity, blend mode or effects, as Cmd-click selection reads them. A folder or blank layer
// reads as transparent (mac Magic Wand selectionSample).
static QImage selectionSampleImage(const Document &document, const Layer *active, bool sampleAllLayers)
{
    if (sampleAllLayers) return LayerRenderer::flattened(document);
    Document one = document; one.selection.reset(); one.layers.clear();
    if (active && !active->group && !active->image.isNull() && active->adjustment.isEmpty()) {
        Layer copy = *active;
        copy.parentId.reset(); copy.visible = true; copy.opacity = 1; copy.blendMode = BlendMode::Normal;
        copy.mask = {}; copy.maskPlacement.reset(); copy.maskSourceId.reset(); copy.effects.reset();
        one.layers = {copy};
    }
    return LayerRenderer::flattened(one);
}

bool EditorSession::magicWand(const QPoint &documentPoint, int tolerance, int sampleRadius,
                              bool contiguous, bool sampleAllLayers, SelectionMode mode, bool antialiased)
{
    Q_UNUSED(antialiased); // The traced outline lies on exact pixel edges, so smoothing changes nothing, as on the Mac.
    if (!document_ || !QRect(QPoint(), document_->canvasSize).contains(documentPoint)) return false;
    const QImage sample = selectionSampleImage(*document_, activeLayer(), sampleAllLayers);
    const auto shape = RasterOperations::magicWandMask(sample, documentPoint, tolerance, sampleRadius, contiguous);
    if (!shape) return false;
    // Nothing matched: New clears the selection, as a lasso click enclosing nothing does.
    if (!SelectionOps::hasCoverage(*shape)) {
        if (mode != SelectionMode::Replace || !document_->selection) return false;
        deselect(); return true;
    }
    return commitShape(*this, document_, *shape, mode, QStringLiteral("Magic Wand"));
}

EditorSession::SelectionSnapshot EditorSession::createSelectionSnapshot(bool sampleAllLayers, QString *error) const
{
    SelectionSnapshot snapshot;
    if (!document_) {
        if (error) *error = QObject::tr("No document is open.");
        snapshot.error = error ? *error : QObject::tr("No document is open.");
        return snapshot;
    }
    if (qint64(document_->canvasSize.width()) * document_->canvasSize.height() > DocumentLimits::maxSurfacePixels ||
        document_->canvasSize.width() > 30000 || document_->canvasSize.height() > 30000) {
        if (error) *error = QObject::tr("Image dimensions exceed memory limits.");
        snapshot.error = error ? *error : QObject::tr("Image dimensions exceed memory limits.");
        return snapshot;
    }

    snapshot.documentId = document_->id;
    snapshot.documentGeneration = sessionRevision_;
    snapshot.canvasSize = document_->canvasSize;

    if (sampleAllLayers) {
        snapshot.sampleImage = LayerRenderer::flattened(*document_);
    } else if (const Layer *layer = activeLayer(); layer && !layer->group) {
        if (layer->image.isNull()) {
            if (error) *error = QObject::tr("The selected layer has no pixels.");
            snapshot.error = error ? *error : QObject::tr("The selected layer has no pixels.");
            return snapshot;
        }
        snapshot.sampleImage = selectionSampleImage(*document_, layer, false);
    } else {
        if (error) *error = QObject::tr("No active layer selected.");
        snapshot.error = error ? *error : QObject::tr("No active layer selected.");
        return snapshot;
    }

    snapshot.sampleImage.detach();
    snapshot.valid = true;
    return snapshot;
}

EditorSession::SelectionComputationResult EditorSession::computeSubjectSelection(
    const SelectionSnapshot &snapshot,
    quint64 requestId,
    std::atomic<bool> *cancelled)
{
    SelectionComputationResult result;
    result.documentId = snapshot.documentId;
    result.documentGeneration = snapshot.documentGeneration;
    result.requestId = requestId;

    if (!snapshot.valid || snapshot.sampleImage.isNull()) {
        result.error = snapshot.error.isEmpty() ? QObject::tr("Invalid selection snapshot.") : snapshot.error;
        return result;
    }
    if (cancelled && cancelled->load()) return result;

    QString error;
    const QImage raw = SubjectRemoval::rawMask(snapshot.sampleImage, &error, cancelled);
    if (cancelled && cancelled->load()) return result;
    if (raw.isNull() || !maskHasCoverage(raw)) {
        result.error = error.isEmpty() ? QObject::tr("No foreground subject was detected in this layer.") : error;
        return result;
    }

    const int width = raw.width(), height = raw.height();
    QImage binary(width, height, QImage::Format_Grayscale8);
    for (int y = 0; y < height; ++y) {
        const uchar *in = raw.constScanLine(y);
        uchar *out = binary.scanLine(y);
        for (int x = 0; x < width; ++x)
            out[x] = in[x] >= 128 ? 255 : 0;
    }

    if (!maskHasCoverage(binary)) {
        result.error = QObject::tr("No foreground subject was detected in this layer.");
        return result;
    }

    if (cancelled && cancelled->load()) return result;
    result.mask = SubjectRemoval::smoothBinaryMask(binary);
    if (cancelled && cancelled->load()) {
        result.mask = QImage();
        return result;
    }

    result.success = true;
    return result;
}

EditorSession::SelectionComputationResult EditorSession::computeObjectSelection(
    const SelectionSnapshot &snapshot,
    const QPoint &documentPoint,
    int edgeOffset,
    bool smoothEdges,
    quint64 requestId,
    std::atomic<bool> *cancelled)
{
    SelectionComputationResult result;
    result.documentId = snapshot.documentId;
    result.documentGeneration = snapshot.documentGeneration;
    result.requestId = requestId;

    if (!snapshot.valid || snapshot.sampleImage.isNull()) {
        result.error = snapshot.error.isEmpty() ? QObject::tr("Invalid selection snapshot.") : snapshot.error;
        return result;
    }
    if (!QRect(QPoint(), snapshot.canvasSize).contains(documentPoint)) {
        return result;
    }
    if (cancelled && cancelled->load()) return result;

    QString error;
    const QImage raw = SubjectRemoval::rawMask(snapshot.sampleImage, &error, cancelled);
    if (cancelled && cancelled->load()) return result;
    if (raw.isNull()) {
        result.error = error;
        return result;
    }

    QImage maskToTrace = raw;
    if (!snapshot.sampleImage.isNull()) {
        SubjectRemovalSettings refSettings;
        refSettings.advanced = true;
        refSettings.refineEdges = 2.0;
        maskToTrace = SubjectRemoval::refined(raw, snapshot.sampleImage, refSettings);
        if (maskToTrace.isNull()) maskToTrace = raw;
    }

    if (cancelled && cancelled->load()) return result;
    const QImage instance = SubjectRemoval::connectedInstance(maskToTrace, documentPoint, cancelled);
    if (cancelled && cancelled->load()) return result;
    if (instance.isNull() || !maskHasCoverage(instance)) {
        return result;
    }

    QImage adjusted = instance;
    if (edgeOffset != 0) {
        adjusted = SubjectRemoval::adjustEdgeOffset(adjusted, edgeOffset);
        if (cancelled && cancelled->load()) return result;
    }

    const QImage finalMask = smoothEdges ? SubjectRemoval::smoothBinaryMask(adjusted) : adjusted;
    if (cancelled && cancelled->load()) return result;

    result.mask = finalMask;
    result.success = true;
    return result;
}

bool EditorSession::applySelectionResult(
    const SelectionComputationResult &result,
    SelectionMode mode,
    const QString &historyName,
    QString *error)
{
    if (!document_) {
        if (error) *error = QObject::tr("No document is open.");
        return false;
    }
    if (document_->id != result.documentId) {
        if (error) *error = QObject::tr("Document identity mismatch.");
        return false;
    }
    if (sessionRevision_ != result.documentGeneration || document_->generation != result.documentGeneration) {
        if (error) *error = QObject::tr("Document generation mismatch.");
        return false;
    }
    if (mode == SelectionMode::Subtract && !document_->selection) {
        return false;
    }
    if (!result.success || result.mask.isNull() || !maskHasCoverage(result.mask)) {
        if (mode == SelectionMode::Replace && document_->selection.has_value()) {
            deselect();
        }
        if (error && !result.error.isEmpty()) *error = result.error;
        return false;
    }

    const QImage combined = combineSelection(document_->selection, result.mask, mode);
    beginEdit(historyName.isEmpty() ? QStringLiteral("Selection") : historyName);
    document_->selection = combined;
    endEdit();
    return true;
}

bool EditorSession::selectSubject(bool sampleAllLayers, SelectionMode mode, QString *error, std::atomic<bool> *cancelled)
{
    if (cancelled && cancelled->load()) return false;
    if (mode == SelectionMode::Subtract && (!document_ || !document_->selection)) return false;

    auto snapshot = createSelectionSnapshot(sampleAllLayers, error);
    if (!snapshot.valid) return false;
    if (cancelled && cancelled->load()) return false;

    auto compResult = computeSubjectSelection(snapshot, 0, cancelled);
    if (cancelled && cancelled->load()) return false;

    return applySelectionResult(compResult, mode, QStringLiteral("Select Subject"), error);
}

bool EditorSession::selectObject(const QPoint &documentPoint, int edgeOffset, bool smoothEdges,
                                bool sampleAllLayers, SelectionMode mode, QString *error,
                                std::atomic<bool> *cancelled)
{
    if (cancelled && cancelled->load()) return false;
    if (mode == SelectionMode::Subtract && (!document_ || !document_->selection)) return false;

    auto snapshot = createSelectionSnapshot(sampleAllLayers, error);
    if (!snapshot.valid) return false;
    if (cancelled && cancelled->load()) return false;

    auto compResult = computeObjectSelection(snapshot, documentPoint, edgeOffset, smoothEdges, 0, cancelled);
    if (cancelled && cancelled->load()) return false;

    return applySelectionResult(compResult, mode, QStringLiteral("Object Selection"), error);
}

static void rasterizeLayer(Layer &layer)
{
    layer.shape = {};
    layer.shapeStyle = std::nullopt;
    layer.text = std::nullopt;
}

bool EditorSession::invertActiveLayerPixels()
{
    const Layer *layer = activeLayer();
    // With the mask targeted, Invert inverts the mask (inside the selection, if any), folders' included (mac invertPixels).
    if (layer && maskSelected_ && !layer->mask.isNull() && layer->maskEnabled) {
        const int maskIndex = indexOf(layer->id);
        QImage mask = layer->mask.convertToFormat(QImage::Format_Grayscale8);
        if (document_->selection) {
            const QImage selection = document_->selection->convertToFormat(QImage::Format_Grayscale8);
            const QTransform toDocument = LayerRenderer::pixelToDocument(layer->maskPlacement.value_or(layer->transform), mask.size());
            for (int y = 0; y < mask.height(); ++y) {
                uchar *row = mask.scanLine(y);
                for (int x = 0; x < mask.width(); ++x) {
                    const QPointF at = toDocument.map(QPointF(x + .5, y + .5));
                    const int sx = qFloor(at.x()), sy = qFloor(at.y());
                    const int cov = QRect(QPoint(), selection.size()).contains(sx, sy) ? selection.constScanLine(sy)[sx] : 0;
                    row[x] = uchar(row[x] + (255 - 2 * row[x]) * cov / 255);
                }
            }
        } else {
            for (int y = 0; y < mask.height(); ++y) { uchar *row = mask.scanLine(y); for (int x = 0; x < mask.width(); ++x) row[x] = uchar(255 - row[x]); }
        }
        if (mask == layer->mask.convertToFormat(QImage::Format_Grayscale8)) return false;
        beginEdit(QStringLiteral("Invert")); document_->layers[maskIndex].mask = mask; endEdit(); return true;
    }
    if (!layer || layer->group || layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::inverted(layer->image), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Invert"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    endEdit(); return true;
}

static std::optional<QRect> growMaskOverCanvas(Layer &layer, const QSize &canvas);
static void trimGrownMask(Layer &layer, const QRect &sourceRect, const QRect &painted, const std::optional<LayerTransform> &originalPlacement);
static QRect nonzeroBounds(const QImage &gray);

static QImage expandedMaskImage(const Layer &layer)
{
    if (layer.mask.size() != QSize(1, 1)) return layer.mask.convertToFormat(QImage::Format_Grayscale8);
    const QSize size = layer.image.isNull() ? layer.transform.size.toSize() : layer.image.size();
    QImage result(size.expandedTo(QSize(1, 1)), QImage::Format_Grayscale8);
    result.fill(qGray(layer.mask.pixel(0, 0)));
    return result;
}

static QImage clippedGrayscale(const QImage &originalImage, int value, const Layer &layer,
                               const std::optional<QImage> &selection)
{
    QImage result = originalImage.convertToFormat(QImage::Format_Grayscale8);
    if (!selection) { result.fill(value); return result; }
    const QImage mask = selection->convertToFormat(QImage::Format_Grayscale8);
    QTransform toDocument;
    toDocument.translate(layer.transform.center().x(), layer.transform.center().y());
    toDocument.rotate(layer.transform.rotation);
    toDocument.scale((layer.transform.flipX ? -1 : 1) * layer.transform.size.width() / result.width(),
                     (layer.transform.flipY ? -1 : 1) * layer.transform.size.height() / result.height());
    toDocument.translate(-result.width() / 2.0, -result.height() / 2.0);
    for (int y = 0; y < result.height(); ++y) {
        uchar *out = result.scanLine(y);
        for (int x = 0; x < result.width(); ++x) {
            const QPointF mapped = toDocument.map(QPointF(x + .5, y + .5));
            const QPoint point(qFloor(mapped.x()), qFloor(mapped.y()));
            const int coverage = QRect(QPoint(), mask.size()).contains(point) ? mask.constScanLine(point.y())[point.x()] : 0;
            out[x] = uchar((int(out[x]) * (255 - coverage) + value * coverage + 127) / 255);
        }
    }
    return result;
}

bool EditorSession::fillSelection(const QColor &color)
{
    Layer *layer = activeLayer();
    if (!document_ || !layer || !color.isValid() || !canPaint()) return false;
    if (layer->group && !maskSelected_) return false;
    // A text layer that is still text takes the color as its own, rather than being painted over: the letters change
    // color and stay editable (mac SelectionEdits.swift fillSelection).
    if (!maskSelected_ && !document_->selection && layer->text && recolorText(layer->id, color)) return true;
    // A shape that is still a shape takes the color as its fill and stays editable, stroke included (mac 3adce92).
    if (!maskSelected_ && !document_->selection && layer->shapeStyle && !layer->text && recolorShape(layer->id, color)) return true;
    const int index = indexOf(layer->id);
    if (maskSelected_) {
        if (layer->mask.isNull() || !layer->maskEnabled) return false;
        // A fill covers the whole canvas (or the selection on it), past the mask's own area, as the brush does (mac
        // applyPixelEdit growsMask); the mask keeps only its old pixels and what changed.
        Layer working = *layer;
        const std::optional<QRect> old = growMaskOverCanvas(working, document_->canvasSize);
        const QImage original = old ? working.mask.convertToFormat(QImage::Format_Grayscale8) : expandedMaskImage(*layer);
        // A mask moved apart from its layer is filled in its own grid, where it sits.
        Layer placed = working; placed.transform = working.maskPlacement.value_or(working.transform);
        const QImage result = clippedGrayscale(original, qGray(color.rgb()), placed, document_->selection);
        if (result == original) return false;
        working.mask = result;
        if (old) {
            QImage difference(result.size(), QImage::Format_Grayscale8);
            for (int y = 0; y < result.height(); ++y) {
                const uchar *a = result.constScanLine(y), *b = original.constScanLine(y); uchar *out = difference.scanLine(y);
                for (int x = 0; x < result.width(); ++x) out[x] = a[x] != b[x] ? 255 : 0;
            }
            trimGrownMask(working, *old, nonzeroBounds(difference), layer->maskPlacement);
        }
        beginEdit(QStringLiteral("Fill Mask"));
        document_->layers[index].mask = working.mask;
        document_->layers[index].maskPlacement = working.maskPlacement;
        endEdit(); return true;
    }
    QImage original = layer->image;
    if (original.isNull()) {
        const QSize size = layer->transform.size.toSize().expandedTo(QSize(1, 1));
        if (qint64(size.width()) * size.height() > DocumentLimits::maxSurfacePixels) return false;
        original = QImage(size, QImage::Format_RGBA8888_Premultiplied); original.fill(Qt::transparent);
    }
    QImage painted(original.size(), DeepImage::canonical(original).format()); painted.fill(color);
    const QImage result = clippedPixels(original, painted, *layer, document_->selection);
    if (result == original) return false;
    beginEdit(QStringLiteral("Fill")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::clearSelectedPixels()
{
    Layer *layer = activeLayer();
    if (!document_ || !document_->selection || !layer || !canPaint()) return false;
    // On a mask the selection fills with the background swatch, as in Photoshop (mac clearSelectedPixels).
    if (maskSelected_) return fillSelection(paletteColor(true));
    if (layer->group) return false;
    if (layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    QImage cleared(layer->image.size(), QImage::Format_RGBA8888_Premultiplied); cleared.fill(Qt::transparent);
    const QImage result = clippedPixels(layer->image, cleared, *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Clear")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

static QTransform pixelToDocument(const LayerTransform &placement, const QSize &pixels)
{
    QTransform transform;
    transform.translate(placement.center().x(), placement.center().y());
    transform.rotate(placement.rotation);
    transform.scale((placement.flipX ? -1.0 : 1.0) * placement.size.width() / pixels.width(),
                    (placement.flipY ? -1.0 : 1.0) * placement.size.height() / pixels.height());
    transform.translate(-pixels.width() / 2.0, -pixels.height() / 2.0);
    return transform;
}

bool EditorSession::beginSelectionTransform(bool duplicate, const QString &historyName)
{
    Layer *source = activeLayer();
    if (!document_ || floating_ || maskSelected_ || !document_->selection || !source || source->group || source->image.isNull()
        || !canPaint()) return false;
    const auto copied = copiedPixels(false);
    if (!copied || copied->first.isNull()) return false;
    const int sourceIndex = indexOf(source->id);
    const Document before = *document_;
    const std::optional<QUuid> beforeActive = document_->activeLayerId;
    const QUuid sourceId = source->id;
    beginEdit(!historyName.isEmpty() ? historyName : duplicate ? QStringLiteral("Duplicate Pixels") : QStringLiteral("Transform Selection"));
    QImage cleared(source->image.size(), QImage::Format_RGBA8888_Premultiplied); cleared.fill(Qt::transparent);
    document_->layers[sourceIndex].image = clippedPixels(source->image, cleared, *source, document_->selection);
    if (!duplicate) rasterizeLayer(document_->layers[sourceIndex]);
    if (duplicate) document_->layers[sourceIndex].image = before.layers.at(sourceIndex).image;
    Layer layer;
    layer.id = QUuid::createUuid();
    layer.name = QStringLiteral("Floating Selection");
    layer.image = DeepImage::canonical(copied->first);
    layer.transform.origin = copied->second;
    layer.transform.size = layer.image.size();
    layer.parentId = source->parentId;
    layer.opacity = source->opacity;
    layer.blendMode = source->blendMode;
    document_->layers.insert(sourceIndex + 1, layer);
    document_->activeLayerId = layer.id;
    selectedLayerIds_ = {layer.id};
    maskSelected_ = false;
    floating_ = FloatingSelectionState{sourceId, layer.id, before, beforeActive, layer.transform, layer.image.size(), duplicate};
    return true;
}

bool EditorSession::commitSelectionTransform()
{
    if (!document_ || !floating_) return false;
    const FloatingSelectionState state = *floating_;
    const int floatingIndex = indexOf(state.layerId), sourceIndex = indexOf(state.sourceId);
    if (floatingIndex < 0 || sourceIndex < 0) { cancelSelectionTransform(); return false; }
    const Layer floating = document_->layers.at(floatingIndex);
    if (floating.transform == state.original) {
        *document_ = state.before;
        floating_.reset();
        selectedLayerIds_.clear();
        if (document_->activeLayerId) selectedLayerIds_.insert(*document_->activeLayerId);
        endEdit();
        return true;
    }
    Layer source = document_->layers.at(sourceIndex);
    bool invertible = false;
    const QTransform sourceToDocument = pixelToDocument(source.transform, source.image.size());
    const QTransform documentToSource = sourceToDocument.inverted(&invertible);
    if (!invertible) { cancelSelectionTransform(); return false; }
    const QTransform floatingToSource = pixelToDocument(floating.transform, floating.image.size()) * documentToSource;
    const QRectF movedBounds = floatingToSource.mapRect(QRectF(QPointF(), floating.image.size()));
    const QRectF originalBounds(QPointF(), source.image.size());
    const QRect extent = originalBounds.united(movedBounds).toAlignedRect();
    if (extent.width() < 1 || extent.height() < 1 || extent.width() > 30000 || extent.height() > 30000
        || qint64(extent.width()) * extent.height() > DocumentLimits::maxSurfacePixels) { cancelSelectionTransform(); return false; }
    QImage merged(extent.size(), DeepImage::canonical(source.image).format()); merged.fill(Qt::transparent);
    QPainter painter(&merged);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, floating.transform.sampling != Sampling::Nearest);
    painter.drawImage(-extent.topLeft(), source.image);
    painter.translate(-extent.left(), -extent.top());
    painter.setTransform(floatingToSource, true);
    painter.drawImage(QPointF(), floating.image);
    painter.end();
    // QRect::center() is integer-valued and biases even-sized rasters by half a
    // pixel. Use the geometric center so a pure move never shifts the source.
    const QPointF newCenter = sourceToDocument.map(QRectF(extent).center());
    source.image = merged;
    rasterizeLayer(source);
    source.transform.size = QSizeF(extent.width() * source.transform.size.width() / originalBounds.width(),
                                   extent.height() * source.transform.size.height() / originalBounds.height());
    source.transform.origin = newCenter - QPointF(source.transform.size.width() / 2.0, source.transform.size.height() / 2.0);
    if (!source.mask.isNull() && !source.maskPlacement && source.mask.size() == originalBounds.size().toSize() && extent != originalBounds.toRect()) {
        QImage grown(extent.size(), QImage::Format_Grayscale8); grown.fill(255);
        QPainter maskPainter(&grown); maskPainter.drawImage(-extent.topLeft(), source.mask); maskPainter.end(); source.mask = grown;
    }
    const QTransform selectionMap = pixelToDocument(state.original, state.pixelSize).inverted()
        * pixelToDocument(floating.transform, state.pixelSize);
    if (document_->selection) {
        QImage moved(document_->canvasSize, QImage::Format_Grayscale8); moved.fill(0);
        QPainter selectionPainter(&moved); selectionPainter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        selectionPainter.setTransform(selectionMap); selectionPainter.drawImage(QPointF(), *document_->selection); selectionPainter.end();
        document_->selection = moved;
    }
    document_->layers.removeAt(floatingIndex);
    const int updatedSourceIndex = indexOf(state.sourceId);
    document_->layers[updatedSourceIndex] = source;
    document_->activeLayerId = state.sourceId;
    selectedLayerIds_ = {state.sourceId};
    floating_.reset();
    endEdit();
    return true;
}

bool EditorSession::cancelSelectionTransform()
{
    if (!document_ || !floating_) return false;
    const Document before = floating_->before;
    *document_ = before;
    selectedLayerIds_.clear();
    if (document_->activeLayerId) selectedLayerIds_.insert(*document_->activeLayerId);
    maskSelected_ = false;
    floating_.reset();
    endEdit();
    return true;
}

static std::optional<QPointF> documentToPixel(const Layer &layer, const QPointF &point, const QSize &size);
static QImage selectionCoverageForLayer(const Layer &layer, const QSize &size, const std::optional<QImage> &selection);

bool EditorSession::applyGradient(const QPointF &start, const QPointF &end, const QColor &foreground,
                                  const QColor &background, bool radial, bool foregroundTransparent,
                                  bool reversed, double opacity)
{
    Layer *layer = activeLayer();
    if (!canPaint()) return false;
    if (!document_ || !layer || layer->group || !foreground.isValid() || !background.isValid()
        || QLineF(start, end).length() < .5 || !std::isfinite(opacity) || opacity < .01 || opacity > 1) return false;
    const int index = indexOf(layer->id);
    const bool maskTarget = maskSelected_;
    if (maskTarget && layer->mask.isNull()) return false;
    QImage original = maskTarget ? expandedMaskImage(*layer) : layer->image;
    if (!maskTarget && original.isNull()) {
        const QSize size = layer->transform.size.toSize().expandedTo(QSize(1, 1));
        if (qint64(size.width()) * size.height() > DocumentLimits::maxSurfacePixels) return false;
        original = QImage(size, QImage::Format_RGBA8888_Premultiplied); original.fill(Qt::transparent);
    }
    Layer target = *layer;
    if (maskTarget) target.transform = layer->maskPlacement.value_or(layer->transform);
    const auto first = documentToPixel(target, start, original.size()), last = documentToPixel(target, end, original.size());
    if (!first || !last) return false;
    const QImage::Format paintFormat = DeepImage::canonical(original).format();
    QColor firstColor = foreground;
    QColor secondColor = foregroundTransparent ? foreground : background;
    firstColor.setAlphaF(opacity);
    secondColor.setAlphaF(foregroundTransparent ? 0 : opacity);
    if (maskTarget) {
        firstColor.setRgb(qGray(foreground.rgb()), qGray(foreground.rgb()), qGray(foreground.rgb()), qRound(opacity * 255));
        secondColor.setRgb(qGray((foregroundTransparent ? foreground : background).rgb()),
                           qGray((foregroundTransparent ? foreground : background).rgb()),
                           qGray((foregroundTransparent ? foreground : background).rgb()),
                           foregroundTransparent ? 0 : qRound(opacity * 255));
    }
    if (reversed) std::swap(firstColor, secondColor);
    // A mask is laid out as opaque RGBA first; a layer's own pixels are copied band by band below, into a new image.
    QImage source = maskTarget ? original.convertToFormat(QImage::Format_RGBA8888_Premultiplied) : DeepImage::canonical(original);
    if (maskTarget) for (int y = 0; y < original.height(); ++y) {
        const uchar *gray = original.constScanLine(y); uchar *rgba = source.scanLine(y);
        for (int x = 0; x < original.width(); ++x) rgba[x * 4] = rgba[x * 4 + 1] = rgba[x * 4 + 2] = gray[x], rgba[x * 4 + 3] = 255;
    }
    QImage base = maskTarget ? std::move(source) : QImage(source.size(), source.format());
    // The gradient is drawn and laid over the layer in bands of rows on all cores: it runs on every pointer move while
    // the Gradient tool is dragged, and doing it in one go over a large picture takes tens of milliseconds, much of it
    // first touching freshly allocated memory. Each band paints the same document-wide gradient through a translated
    // painter into a scratch image of its own, then lays it over its rows of the result.
    {
        const bool copyRows = !maskTarget;
        uchar *baseBits = base.bits(); // made writable here, on one thread
        const qsizetype baseStride = base.bytesPerLine(), rowBytes = qsizetype(base.width()) * base.depth() / 8;
        const int height = base.height(), width = base.width();
        const int bands = qint64(width) * height < 262144 ? 1 : std::clamp(height / 64, 1, 4 * std::max(1, QThread::idealThreadCount()));
        const QPointF from = *first, to = *last;
        #pragma omp parallel for schedule(dynamic, 1) if(bands > 1)
        for (int band = 0; band < bands; ++band) {
            const int top = int(qint64(height) * band / bands), rows = int(qint64(height) * (band + 1) / bands) - top;
            if (rows <= 0) continue;
            if (copyRows) for (int y = top; y < top + rows; ++y) std::memcpy(baseBits + y * baseStride, source.constScanLine(y), size_t(rowBytes));
            QImage baseRows(baseBits + top * baseStride, width, rows, baseStride, base.format());
            QImage paintedRows(width, rows, paintFormat); paintedRows.fill(Qt::transparent);
            QPainter painter(&paintedRows);
            painter.translate(0, -top);
            const QRect area(0, top, width, rows);
            if (radial) { QRadialGradient gradient(from, QLineF(from, to).length()); gradient.setColorAt(0, firstColor); gradient.setColorAt(1, secondColor); painter.fillRect(area, gradient); }
            else { QLinearGradient gradient(from, to); gradient.setColorAt(0, firstColor); gradient.setColorAt(1, secondColor); painter.fillRect(area, gradient); }
            painter.end();
            QPainter composite(&baseRows); composite.setCompositionMode(QPainter::CompositionMode_SourceOver); composite.drawImage(QPoint(), paintedRows); composite.end();
        }
    }
    const QImage result = clippedPixels(maskTarget ? original.convertToFormat(QImage::Format_RGBA8888_Premultiplied) : original,
                                        base, target, document_->selection);
    if (maskTarget) {
        QImage gray(result.size(), QImage::Format_Grayscale8);
        for (int y = 0; y < gray.height(); ++y) { const uchar *rgba = result.constScanLine(y); uchar *out = gray.scanLine(y); for (int x = 0; x < gray.width(); ++x) out[x] = uchar(qGray(rgba[x*4], rgba[x*4+1], rgba[x*4+2])); }
        if (gray == original) return false;
        beginEdit(QStringLiteral("Gradient Mask")); document_->layers[index].mask = gray; endEdit(); return true;
    }
    if (result == original) return false;
    beginEdit(QStringLiteral("Gradient")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::insertPdf(const QString &path, const std::optional<QPointF> &center, QString *error)
{
    qint64 used = 0;
    if (document_) for (const Layer &layer : document_->layers) used += qint64(layer.image.width()) * layer.image.height();
    const auto pages = PdfImporter::read(path, document_ ? document_->canvasSize : QSize(), error, DocumentLimits::documentPixelBudget() - used);
    if (pages.isEmpty() || (document_ ? document_->layers.size() : 0) + pages.size() > 10000) return false;
    const bool fresh = !document_;
    beginEdit(QStringLiteral("Import PDF"));
    for (int i = 0; i < pages.size(); ++i) {
        if (!insertImage(pages[i], QFileInfo(path).completeBaseName() + QStringLiteral(" — Page %1").arg(i + 1), center)) {
            endEdit(); return false;
        }
    }
    if (fresh) document_->resolution = 300;
    endEdit();
    return true;
}

bool EditorSession::addShape(ShapeKind kind, const QRectF &input, const QColor &fill, const QColor &stroke,
                             double strokeWidth, double cornerRadius,
                             const std::optional<QPointF> &start,
                             const std::optional<QPointF> &end, bool smoothing, const QString &lineStyle, const QString &lineCap)
{
    if (!document_ || !fill.isValid() || !stroke.isValid() || !std::isfinite(strokeWidth) || strokeWidth < 0 || strokeWidth > 5000
        || !std::isfinite(cornerRadius) || cornerRadius < 0 || cornerRadius > 5000) return false;
    QRectF rect = input.normalized();
    if (rect.width() < 1 || rect.height() < 1 || rect.width() > 30000 || rect.height() > 30000) return false;

    QPointF startUnit(0.0, 0.0);
    QPointF endUnit(1.0, 1.0);
    QPointF origin;
    QSize size;

    if (kind == ShapeKind::Line) {
        const double thickness = std::max(1.0, strokeWidth > 0 ? strokeWidth : 2.0);
        QPointF from, to;
        if (start && end) {
            from = *start;
            to = *end;
        } else {
            from = rect.topLeft();
            to = rect.bottomRight();
        }
        const double minX = std::min(from.x(), to.x());
        const double minY = std::min(from.y(), to.y());
        const double spanW = std::abs(to.x() - from.x());
        const double spanH = std::abs(to.y() - from.y());
        const double length = QLineF(from, to).length();
        const double corner = length > 0 ? thickness / 2 * (std::abs(to.x() - from.x()) + std::abs(to.y() - from.y())) / length : thickness / 2;
        const double pad = thickness / 2 + (lineCap == "Square" ? std::ceil(corner - thickness / 2 - .0001) : 0);
        rect = QRectF(minX - pad, minY - pad, std::max(1.0, spanW + pad * 2), std::max(1.0, spanH + pad * 2));
        startUnit = QPointF(rect.width() > 0 ? (from.x() - rect.left()) / rect.width() : 0.5,
                            rect.height() > 0 ? (from.y() - rect.top()) / rect.height() : 0.5);
        endUnit = QPointF(rect.width() > 0 ? (to.x() - rect.left()) / rect.width() : 0.5,
                          rect.height() > 0 ? (to.y() - rect.top()) / rect.height() : 0.5);
        size = QSize(qCeil(rect.width()), qCeil(rect.height()));
        origin = rect.topLeft();
    } else {
        // A rectangle or ellipse fills its box; a stroke goes inside it (mac 3adce92).
        size = QSize(qCeil(rect.width()), qCeil(rect.height()));
        origin = QPointF(std::floor(rect.left()), std::floor(rect.top()));
    }

    if (qint64(size.width()) * size.height() > DocumentLimits::maxSurfacePixels) return false;
    QImage image(size, QImage::Format_RGBA8888_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);

    if (kind == ShapeKind::Line) {
        const double thickness = std::max(1.0, strokeWidth > 0 ? strokeWidth : 2.0);
        const QColor color = (fill.isValid() && fill != Qt::transparent) ? fill : (stroke.isValid() ? stroke : Qt::black);
        drawShapeLine(painter, QPointF(startUnit.x() * size.width(), startUnit.y() * size.height()),
                      QPointF(endUnit.x() * size.width(), endUnit.y() * size.height()), thickness, color, lineStyle, lineCap);
    } else {
        LayerShapeStyle drawn;
        drawn.kind = kind;
        drawn.red = fill.toRgb().redF(); drawn.green = fill.toRgb().greenF(); drawn.blue = fill.toRgb().blueF();
        drawn.cornerRadius = kind == ShapeKind::Rectangle ? cornerRadius : 0;
        if (kind == ShapeKind::Rectangle && smoothing) drawn.smoothing = true;
        if (stroke.alpha() > 0) drawn.setStroke(strokeWidth, stroke);
        painter.drawImage(0, 0, shapeImage(drawn, size));
    }
    painter.end();

    const QString kindStr = (kind == ShapeKind::Line) ? QStringLiteral("Line")
                          : (kind == ShapeKind::Ellipse) ? QStringLiteral("Ellipse")
                          : QStringLiteral("Rectangle");

    beginEdit(kindStr);
    if (!insertPixelLayer(image, origin, nextName(kindStr), kindStr, false)) { endEdit(); return false; }
    Layer *shapeLayer = activeLayer();
    if (shapeLayer) {
        LayerShapeStyle style;
        style.kind = kind;
        const QColor shapeColor = (kind == ShapeKind::Line && fill == Qt::transparent && stroke.isValid()) ? stroke : fill;
        style.red = shapeColor.redF();
        style.green = shapeColor.greenF();
        style.blue = shapeColor.blueF();
        style.cornerRadius = (kind == ShapeKind::Rectangle) ? cornerRadius : 0.0;
        if (kind == ShapeKind::Rectangle && smoothing) style.smoothing = true;
        if (kind != ShapeKind::Line && stroke.alpha() > 0) style.setStroke(strokeWidth, stroke);
        if (style.strokeWidth) document_->formatVersion = std::max(document_->formatVersion, 22);
        if (kind == ShapeKind::Line) {
            style.lineWidth = strokeWidth > 0 ? strokeWidth : 2.0;
            if (lineStyle != "Solid") style.lineStyle = lineStyle;
            if (lineCap != "Round") style.lineCap = lineCap;
            style.start = startUnit;
            style.end = endUnit;
        }
        shapeLayer->shapeStyle = style;
        shapeLayer->shape.insert(QStringLiteral("kind"), kindStr);
        shapeLayer->shape.insert(QStringLiteral("fill"), fill.name(QColor::HexArgb));
        shapeLayer->shape.insert(QStringLiteral("red"), style.red);
        shapeLayer->shape.insert(QStringLiteral("green"), style.green);
        shapeLayer->shape.insert(QStringLiteral("blue"), style.blue);
        // The inside stroke lives in the style; the legacy centered-stroke keys stay empty for a rectangle or ellipse.
        shapeLayer->shape.insert(QStringLiteral("stroke"), (kind == ShapeKind::Line ? stroke : QColor(Qt::transparent)).name(QColor::HexArgb));
        shapeLayer->shape.insert(QStringLiteral("strokeWidth"), kind == ShapeKind::Line ? strokeWidth : 0.0);
        shapeLayer->shape.insert(QStringLiteral("cornerRadius"), style.cornerRadius);
        if (kind == ShapeKind::Line) {
            shapeLayer->shape.insert(QStringLiteral("lineWidth"), *style.lineWidth);
            shapeLayer->shape.insert(QStringLiteral("start"), QJsonArray{startUnit.x(), startUnit.y()});
            shapeLayer->shape.insert(QStringLiteral("end"), QJsonArray{endUnit.x(), endUnit.y()});
        }
    }
    endEdit();
    return true;
}

bool EditorSession::addShape(const QRectF &rect, const QColor &fill, const QColor &stroke, double strokeWidth, bool ellipse, double cornerRadius)
{
    return addShape(ellipse ? ShapeKind::Ellipse : ShapeKind::Rectangle, rect, fill, stroke, strokeWidth, cornerRadius);
}

namespace {
// A point given in the layer's own unit square (0,0 top-left, 1,1 bottom-right), in document pixels.
QPointF layerUnitPoint(const LayerTransform &value, const QPointF &unit)
{
    QTransform map;
    map.translate(value.center().x(), value.center().y());
    map.rotate(value.rotation);
    map.scale((value.flipX ? -1 : 1) * value.size.width(), (value.flipY ? -1 : 1) * value.size.height());
    map.translate(-0.5, -0.5);
    return map.map(unit);
}

// Moves `transform` so that its unit point `unit` lands on `target`.
void pinUnitPoint(LayerTransform &transform, const QPointF &unit, const QPointF &target)
{
    const QPointF moved = layerUnitPoint(transform, unit);
    transform.origin += target - moved;
}

// A text layer's name: its first words on one line (macOS EditorSession.layerName).
QString textLayerName(const QString &content)
{
    const QStringList words = content.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    const QString flat = words.join(QLatin1Char(' '));
    return flat.isEmpty() ? QStringLiteral("Text") : flat.left(40);
}

// Bold and Italic are part of a face's name (macOS has no separate flags): turning one on folds it into the base face.
TextStyle styleWithTraits(TextStyle style, bool bold, bool italic)
{
    if (!bold && !italic) return style;
    const TextFace face = resolveTextFace(style.fontName);
    style.fontName = composeTextFace(style.fontName, bold || face.bold(), italic || face.italic);
    return style;
}

TextStyle flatTextStyle(const QString &text, const QString &fontFamily, int pixelSize, int alignment, const QColor &color,
                        double tracking, double leading)
{
    TextStyle ts;
    ts.content = text;
    ts.fontName = fontFamily;
    ts.fontSize = double(pixelSize);
    ts.red = color.redF();
    ts.green = color.greenF();
    ts.blue = color.blueF();
    ts.alignment = (alignment == 1 ? TextAlignment::Center : alignment == 2 ? TextAlignment::Right : TextAlignment::Left);
    ts.tracking = tracking;
    ts.leading = leading;
    return ts;
}

// Runs that do not fit the content are dropped rather than rendered or saved out of place.
void sanitizeTextRuns(TextStyle &style)
{
    if (!style.colorRunsAreValid()) style.colorRuns.reset();
    if (!style.fontRunsAreValid()) style.fontRuns.reset();
}

// The style as it is stored for a box: area text keeps the box's size, point text has none.
bool boxedStyle(TextStyle &style, const QRectF &box, bool areaText)
{
    if (areaText) {
        const QSizeF size = box.isEmpty() && style.boxSize ? *style.boxSize : QSizeF(std::ceil(box.width()), std::ceil(box.height()));
        style.boxSize = QSizeF(std::max(16.0, std::round(size.width())), std::max(16.0, std::round(size.height())));
    } else style.boxSize.reset();
    return style.isValid();
}
} // namespace

bool EditorSession::addText(const QString &text, const QRectF &input, const QString &fontFamily,
                            int pixelSize, bool bold, bool italic, bool underline, int alignment, const QColor &color, bool areaText,
                            double tracking, double leading)
{
    if (!color.isValid()) return false;
    return addText(flatTextStyle(text, QFont(fontFamily).family(), pixelSize, alignment, color, tracking, leading), input, bold, italic, underline, areaText);
}

bool EditorSession::addText(const TextStyle &input, const QRectF &boxInput, bool bold, bool italic, bool /*underline*/, bool areaText)
{
    TextStyle ts = styleWithTraits(input, bold, italic);
    sanitizeTextRuns(ts);
    const QRectF box = boxInput.normalized();
    if (!document_ || ts.content.trimmed().isEmpty() || !std::isfinite(box.x()) || !std::isfinite(box.y())
        || !boxedStyle(ts, box, areaText)) return false;
    const QImage image = renderStyledText(ts);
    if (image.isNull()) return false;
    beginEdit(QStringLiteral("New Text Layer"));
    if (!insertPixelLayer(image, box.topLeft(), textLayerName(ts.content), QStringLiteral("New Text Layer"), false)) { endEdit(); return false; }
    if (Layer *layer = activeLayer()) {
        layer->text = ts;
        if (ts.requiredFormatVersion() > 1) document_->formatVersion = std::max(document_->formatVersion, ts.requiredFormatVersion());
    }
    endEdit();
    return true;
}

bool EditorSession::updateText(const QUuid &id, const QString &text, const QRectF &input, const QString &fontFamily,
                               int pixelSize, bool bold, bool italic, bool underline, int alignment, const QColor &color, bool areaText,
                               double tracking, double leading)
{
    if (!document_ || !color.isValid()) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    TextStyle ts = flatTextStyle(text, QFont(fontFamily).family(), pixelSize, alignment, color, tracking, leading);
    // The flat arguments describe one color and one face. Keep the layer's per-letter runs through the edit unless
    // those arguments changed the base color or face, which restyles the whole text.
    if (const std::optional<TextStyle> &old = document_->layers[index].text; old && (old->colorRuns || old->fontRuns)) {
        TextStyle kept = *old;
        int prefix = 0;
        const int limit = std::min<int>(old->content.size(), text.size());
        while (prefix < limit && old->content.at(prefix) == text.at(prefix)) ++prefix;
        int suffix = 0;
        while (suffix < limit - prefix && old->content.at(old->content.size() - 1 - suffix) == text.at(text.size() - 1 - suffix)) ++suffix;
        kept.replaceCharacters(prefix, int(old->content.size()) - prefix - suffix, int(text.size()) - prefix - suffix);
        kept.content = text;
        const QColor oldColor = QColor::fromRgbF(old->red, old->green, old->blue);
        if (oldColor != color) kept.setColor({color.redF(), color.greenF(), color.blueF()}, 0, 0);
        if (old->fontName != ts.fontName) kept.setFont(ts.fontName, 0, 0);
        kept.fontSize = ts.fontSize; kept.alignment = ts.alignment; kept.tracking = tracking; kept.leading = leading;
        ts = kept;
    }
    return updateText(id, ts, input, bold, italic, underline, areaText);
}

bool EditorSession::updateText(const QUuid &id, const TextStyle &input, const QRectF &boxInput, bool bold, bool italic, bool /*underline*/, bool areaText,
                               const QString &historyName)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    const Layer existing = document_->layers.at(index);
    if (!existing.text.has_value()) return false;
    TextStyle ts = styleWithTraits(input, bold, italic);
    sanitizeTextRuns(ts);
    const QRectF box = boxInput.normalized();
    // The layer's user scale (its transform against its own pixels) survives the edit, as macOS keeps it.
    const QSize oldPixels = existing.image.size();
    const double scaleX = oldPixels.width() > 0 ? existing.transform.size.width() / oldPixels.width() : 1.0;
    const double scaleY = oldPixels.height() > 0 ? existing.transform.size.height() / oldPixels.height() : 1.0;
    if (areaText && !box.isEmpty()) {
        // The box is on the canvas, in document pixels; the style's box is in the layer's own pixels.
        TextStyle sized = ts;
        sized.boxSize = QSizeF(box.width() / scaleX, box.height() / scaleY);
        ts = sized;
    }
    if (!boxedStyle(ts, QRectF(QPointF(), ts.boxSize.value_or(QSizeF())), areaText)) return false;
    const QImage image = renderStyledText(ts);
    if (image.isNull()) return false;
    LayerTransform transform = existing.transform;
    const QPointF anchor = layerUnitPoint(transform, QPointF(0, 0));
    transform.size = QSizeF(image.width() * scaleX, image.height() * scaleY);
    if (transform.rotation == 0.0 && !transform.flipX && !transform.flipY && !box.isEmpty()) transform.origin = box.topLeft();
    else pinUnitPoint(transform, QPointF(0, 0), anchor);
    if (!transform.isValid()) return false;
    if (existing.text == ts && existing.transform == transform && existing.image == image) return true;
    beginEdit(historyName);
    // Taken after beginEdit: a reference from before it would write into the buffer the history snapshot shares.
    Layer &layer = document_->layers[index];
    if (!layer.mask.isNull() && !layer.maskPlacement) layer.maskPlacement = layer.transform;
    layer.image = image;
    layer.transform = transform;
    if (layer.shape.value(QStringLiteral("kind")).toString() == QStringLiteral("Text")) layer.shape = {};
    layer.text = ts;
    // Per-letter colors and faces need a project format that can carry them; undo restores the older version.
    if (ts.requiredFormatVersion() > 1) document_->formatVersion = std::max(document_->formatVersion, ts.requiredFormatVersion());
    endEdit();
    return true;
}

bool EditorSession::recolorText(const QUuid &id, const QColor &color)
{
    if (!document_ || !color.isValid()) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    const Layer &layer = document_->layers.at(index);
    if (layer.group || !layer.text || layer.image.isNull()) return false;
    TextStyle style = *layer.text;
    const TextStyle::Rgb target{color.redF(), color.greenF(), color.blueF()};
    if (style.red == target.r && style.green == target.g && style.blue == target.b && !style.colorRuns) return true;
    style.setColor(target, 0, 0);
    const QJsonObject shape = layer.shape;
    const QRectF box(layer.transform.origin, layer.transform.size);
    return updateText(id, style, box, shape.value(QStringLiteral("bold")).toBool(), shape.value(QStringLiteral("italic")).toBool(),
                      shape.value(QStringLiteral("underline")).toBool(), shape.value(QStringLiteral("areaText")).toBool(),
                      QStringLiteral("Fill Text"));
}

void EditorSession::redrawSelectedShapes()
{
    if (!document_) return;
    const QSet<QUuid> targets = selectedTransformLayerIds();
    for (Layer &layer : document_->layers) {
        if (!targets.contains(layer.id) || layer.group) continue;
        if (layer.shape.isEmpty() && !layer.shapeStyle && !layer.text) continue;
        const int width = std::max(1, qRound(layer.transform.size.width()));
        const int height = std::max(1, qRound(layer.transform.size.height()));
        if (width == layer.image.width() && height == layer.image.height()) continue;
        if (qint64(width) * height > DocumentLimits::maxSurfacePixels) continue;
        const LayerTransform oldPlacement = layer.transform;

        if (layer.text) {
            // Text stays text: a box reflows its words at the same type size; point text scaled evenly changes its size
            // (and spacing); stretched unevenly it stays a stretched bitmap, still editable (as on macOS).
            TextStyle style = *layer.text;
            const double sx = layer.transform.size.width() / std::max(1, layer.image.width());
            const double sy = layer.transform.size.height() / std::max(1, layer.image.height());
            LayerTransform placed = layer.transform;
            if (style.boxSize) {
                style.boxSize = QSizeF(std::max(16, width), std::max(16, height));
            } else {
                if (std::abs(sx - sy) > 0.02 * std::max(sx, sy)) continue;
                const double s = (sx + sy) / 2.0;
                style.fontSize = std::clamp(style.fontSize * s, 1.0, 2000.0);
                style.tracking = std::clamp(style.tracking * s, -100.0, 1000.0);
                style.leading = style.leading > 0 ? std::clamp(style.leading * s, 0.0, 5000.0) : 0.0;
            }
            if (!style.isValid()) continue;
            const QImage rendered = renderStyledText(style);
            if (rendered.isNull()) continue;
            if (!style.boxSize) {
                // Keep where the first letter starts.
                const QPointF pad(kTextPadding, kTextPadding);
                const QPointF target = layerUnitPoint(layer.transform, QPointF(pad.x() / std::max(1, layer.image.width()), pad.y() / std::max(1, layer.image.height())));
                placed.size = rendered.size();
                pinUnitPoint(placed, QPointF(pad.x() / rendered.width(), pad.y() / rendered.height()), target);
            } else placed.size = rendered.size();
            if (!layer.mask.isNull() && !layer.maskPlacement) layer.maskPlacement = oldPlacement;
            layer.image = rendered;
            layer.transform = placed;
            layer.text = style;
            continue;
        }

        const QString kindStr = layer.shapeStyle
            ? shapeKindToString(layer.shapeStyle->kind)
            : layer.shape.value(QStringLiteral("kind")).toString();
        const bool isText = (kindStr == QStringLiteral("Text") || layer.text.has_value());

        QImage image(QSize(width, height), QImage::Format_RGBA8888_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);

        if (isText) {
            continue;   // handled above for live text; legacy text metadata alone cannot be redrawn
        } else if (kindStr == QStringLiteral("Line") || (layer.shapeStyle && layer.shapeStyle->kind == ShapeKind::Line)) {
            double thickness = 2.0;
            QPointF startUnit(0.0, 0.0);
            QPointF endUnit(1.0, 1.0);
            QColor lineColor = Qt::black;
            if (layer.shapeStyle) {
                thickness = layer.shapeStyle->lineWidth.value_or(2.0);
                startUnit = layer.shapeStyle->start.value_or(QPointF(0, 0));
                endUnit = layer.shapeStyle->end.value_or(QPointF(1, 1));
                lineColor = QColor::fromRgbF(layer.shapeStyle->red, layer.shapeStyle->green, layer.shapeStyle->blue);
            } else {
                thickness = layer.shape.value(QStringLiteral("lineWidth")).toDouble(layer.shape.value(QStringLiteral("strokeWidth")).toDouble(2.0));
                if (layer.shape.contains(QStringLiteral("start"))) {
                    const QJsonArray s = layer.shape.value(QStringLiteral("start")).toArray();
                    if (s.size() >= 2) startUnit = QPointF(s.at(0).toDouble(), s.at(1).toDouble());
                }
                if (layer.shape.contains(QStringLiteral("end"))) {
                    const QJsonArray e = layer.shape.value(QStringLiteral("end")).toArray();
                    if (e.size() >= 2) endUnit = QPointF(e.at(0).toDouble(), e.at(1).toDouble());
                }
                lineColor = QColor(layer.shape.value(QStringLiteral("stroke")).toString(layer.shape.value(QStringLiteral("fill")).toString()));
                if (!lineColor.isValid()) lineColor = Qt::black;
            }
            thickness = std::max(1.0, thickness);
            const double oldWidth = std::max(1, layer.image.width()), oldHeight = std::max(1, layer.image.height());
            painter.save(); painter.scale(width / oldWidth, height / oldHeight);
            drawShapeLine(painter, QPointF(startUnit.x() * oldWidth, startUnit.y() * oldHeight),
                          QPointF(endUnit.x() * oldWidth, endUnit.y() * oldHeight), thickness, lineColor,
                          layer.shapeStyle ? layer.shapeStyle->lineStyle.value_or("Solid") : "Solid",
                          layer.shapeStyle ? layer.shapeStyle->lineCap.value_or("Round") : "Round");
            painter.restore();
            if (layer.shapeStyle) layer.shapeStyle->lineWidth = std::clamp(thickness * std::sqrt(width / oldWidth * height / oldHeight), 0.0, 5000.0);
        } else if (layer.shapeStyle) {
            // Its radius and inside stroke stay in document pixels, the shape drawn again at the new size (mac 3adce92).
            painter.drawImage(0, 0, shapeImage(*layer.shapeStyle, QSize(width, height)));
        } else {
            const QColor fill = layer.shapeStyle
                ? QColor::fromRgbF(layer.shapeStyle->red, layer.shapeStyle->green, layer.shapeStyle->blue)
                : QColor(layer.shape.value(QStringLiteral("fill")).toString());
            const QColor stroke = layer.shape.contains(QStringLiteral("stroke"))
                ? QColor(layer.shape.value(QStringLiteral("stroke")).toString())
                : Qt::transparent;
            const double strokeWidth = layer.shape.value(QStringLiteral("strokeWidth")).toDouble(0.0);
            const double cornerRadius = layer.shapeStyle
                ? layer.shapeStyle->cornerRadius
                : layer.shape.value(QStringLiteral("cornerRadius")).toDouble(0.0);

            const double margin = strokeWidth > 0 ? std::min(double(qCeil(strokeWidth / 2.0) + 2), std::min(width, height) / 2.0) : 0;
            const QRectF bounds(margin, margin, std::max(0.0, width - margin * 2), std::max(0.0, height - margin * 2));
            QPainterPath path;
            if (kindStr == QStringLiteral("Ellipse") || (layer.shapeStyle && layer.shapeStyle->kind == ShapeKind::Ellipse)) {
                path.addEllipse(bounds);
            } else if (cornerRadius > 0) {
                const double radius = std::min({cornerRadius, bounds.width() / 2.0, bounds.height() / 2.0});
                path = rectanglePath(bounds, radius, layer.shapeStyle && layer.shapeStyle->smoothing.value_or(false));
            } else {
                path.addRect(bounds);
            }
            painter.fillPath(path, fill);
            if (strokeWidth > 0 && stroke.isValid() && stroke != Qt::transparent) {
                painter.strokePath(path, QPen(stroke, strokeWidth));
            }
        }
        painter.end();
        if (!layer.mask.isNull() && !layer.maskPlacement) layer.maskPlacement = oldPlacement;
        layer.image = image;
    }
}

bool EditorSession::addNoiseToActiveLayer(float amount, bool gaussian, bool monochromatic, quint32 seed)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || amount < 0 || amount > 400) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::addNoise(layer->image, amount, gaussian, monochromatic, seed), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Add Noise"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_=[=](EditorSession &s){return s.addNoiseToActiveLayer(amount,gaussian,monochromatic,QRandomGenerator::global()->generate());}; endEdit(); return true;
}

bool EditorSession::distortActiveLayer(double amount)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || !std::isfinite(amount) || amount < -100 || amount > 100) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::lensDistorted(layer->image, amount / 100.0 * .35), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Lens Correction"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_=[=](EditorSession &s){return s.distortActiveLayer(amount);}; endEdit(); return true;
}

bool EditorSession::applyLevels(const LevelsSettings &settings)
{
    const Layer *layer = activeLayer(); if (!layer || layer->group || layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::levels(layer->image, settings), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Levels")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyExposure(double stops, double offset, double gamma)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || !std::isfinite(stops) || !std::isfinite(offset)
        || !std::isfinite(gamma) || gamma <= 0) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::exposure(layer->image, stops, offset, gamma), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Exposure")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyHueSaturation(const HueSaturationSettings &settings)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || settings.isIdentity()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::hueSaturation(layer->image, settings), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Hue/Saturation")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyCurves(const CurvesSettings &settings)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || !settings.isValid()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::curves(layer->image, settings), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Curves")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyGradientMap(const QColor &shadows, const QColor &highlights, bool reversed)
{
    const Layer *layer = activeLayer(); if (!layer || layer->group || layer->image.isNull() || !shadows.isValid() || !highlights.isValid()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, RasterOperations::gradientMap(layer->image, shadows, highlights, reversed), *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Gradient Map")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyGrain(double amount, double size, double roughness, quint32 seed)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || amount < 0 || amount > 100 || size < .5 || size > 20 || roughness < 0 || roughness > 100) return false;
    const int index = indexOf(layer->id);
    const double units = (layer->transform.size.width() / layer->image.width() + layer->transform.size.height() / layer->image.height()) / 2;
    const QImage adjusted = RasterOperations::grain(layer->image, amount, size, roughness, seed, layer->transform.origin, units);
    const QImage result = clippedPixels(layer->image, adjusted, *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Grain")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyGaussianBlur(double radius, bool preserveTransparency)
{
    const Layer *layer = activeLayer(); if (!layer || layer->group || layer->image.isNull() || radius < .1 || radius > 250) return false;
    const double sigma = radius * filterScale_;
    if (preserveTransparency) {
        // Each color from the layer's own pixels: dividing by the blurred alpha takes out the pull of the clear ones around
        // them, which would otherwise darken and thin the colors near the outline. Then the original alpha, so it doesn't move.
        const int pad=int(std::ceil(sigma*3))+2;
        const QImage base=DeepImage::floating(layer->image);
        QImage room(base.width()+2*pad,base.height()+2*pad,base.format());
        if(room.isNull())return false;
        room.fill(Qt::transparent);
        for(int y=0;y<base.height();++y)std::copy_n(base.constScanLine(y),qsizetype(base.width())*16,room.scanLine(y+pad)+qsizetype(pad)*16);
        const QImage soft=DeepImage::floating(DeepImage::gaussianBlur(room,sigma));
        QImage blurred=base;
        for(int y=0;y<blurred.height();++y){
            auto *p=reinterpret_cast<float *>(blurred.scanLine(y));const auto *b=reinterpret_cast<const float *>(soft.constScanLine(y+pad))+pad*4;
            for(int x=0;x<blurred.width();++x)for(int c=0;c<3;++c)p[x*4+c]=b[x*4+3]>1e-6f?b[x*4+c]/b[x*4+3]*p[x*4+3]:p[x*4+c];
        }
        if(layer->image.depth()<=32)blurred=blurred.convertToFormat(QImage::Format_RGBA64_Premultiplied);
        const int index=indexOf(layer->id);
        const QImage result=clippedPixels(layer->image,blurred.convertToFormat(layer->image.format()),*layer,document_->selection);
        if(result==layer->image)return false;
        beginEdit(QStringLiteral("Gaussian Blur"));document_->layers[index].image=result;rasterizeLayer(document_->layers[index]);
        pendingFilter_=[=](EditorSession &s){return s.applyGaussianBlur(radius,true);};endEdit();return true;
    }
    beginEdit(QStringLiteral("Gaussian Blur"));
    const bool changed=applySpreadingFilter(QStringLiteral("Gaussian Blur"), std::ceil(sigma * 3 + 2),
                                [sigma](const QImage &image) { return RasterOperations::gaussianBlur(image, sigma); });
    if(changed) pendingFilter_=[=](EditorSession &s){return s.applyGaussianBlur(radius,false);};
    endEdit();return changed;
}

bool EditorSession::applyMotionBlur(double angleDegrees, double distance)
{
    const Layer *layer = activeLayer(); if (!layer || layer->group || layer->image.isNull() || angleDegrees < -90 || angleDegrees > 90 || distance < 1 || distance > 2000) return false;
    const double streak = distance * filterScale_;
    const int room = int(std::ceil(streak / 2 + 2));
    const QPoint corner = layer->transform.origin.toPoint() - QPoint(room, room);   // of the padded picture, so the streaks step as a layer's do
    beginEdit(QStringLiteral("Motion Blur"));
    const bool changed=applySpreadingFilter(QStringLiteral("Motion Blur"), room,
                                [angleDegrees, streak, corner](const QImage &image) { return RasterOperations::motionBlur(image, angleDegrees, streak, false, corner); });
    if(changed)pendingFilter_=[=](EditorSession &s){return s.applyMotionBlur(angleDegrees,distance);};
    endEdit();return changed;
}

bool EditorSession::applyBlackWhite(const float *weights, bool tint, double tintHue, double tintSaturation)
{
    const Layer *layer = activeLayer(); if (!layer || layer->group || layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    const QImage adjusted = RasterOperations::blackWhite(layer->image, weights, tint, tintHue, tintSaturation);
    const QImage result = clippedPixels(layer->image, adjusted, *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Black & White")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyColorBalance(const float *shadows, const float *midtones, const float *highlights, bool preserveLuminosity)
{
    const Layer *layer = activeLayer(); if (!layer || layer->group || layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    const QImage adjusted = RasterOperations::colorBalance(layer->image, shadows, midtones, highlights, preserveLuminosity);
    const QImage result = clippedPixels(layer->image, adjusted, *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Color Balance")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); endEdit(); return true;
}

bool EditorSession::applyVignette(double amount, const QColor &color, double midpoint, double roundness, double feather, double highlights)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || amount <= 0) return false;
    const int index = indexOf(layer->id);
    if (index < 0) return false;

    if (layer->image.isNull()) {
        if (!layer->adjustment.isEmpty()) return false;
        const QSize canvasSize = document_->canvasSize;
        if (canvasSize.width() <= 0 || canvasSize.height() <= 0) return false;

        QImage base(canvasSize, QImage::Format_RGBA8888_Premultiplied);
        base.fill(0);
        const QRectF canvasFrame(0.0, 0.0, canvasSize.width(), canvasSize.height());
        const QImage adjusted = RasterOperations::vignette(base, amount, color, midpoint, roundness, feather, highlights, canvasFrame);

        Layer canvasLayer = *layer;
        canvasLayer.transform.origin = QPointF(0, 0);
        canvasLayer.transform.size = canvasSize;
        const QImage result = clippedPixels(base, adjusted, canvasLayer, document_->selection);
        if (result == base) return false;

        beginEdit(QStringLiteral("Vignette"));
        Layer &dst = document_->layers[index];
        dst.image = result;
        dst.transform.origin = QPointF(0, 0);
        dst.transform.size = canvasSize;
        rasterizeLayer(dst);
         pendingFilter_=[=](EditorSession &s){return s.applyVignette(amount,color,midpoint,roundness,feather,highlights);};endEdit();
        return true;
    }

    const QImage adjusted = RasterOperations::vignette(layer->image, amount, color, midpoint, roundness, feather, highlights);
    const QImage result = clippedPixels(layer->image, adjusted, *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Vignette"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
     pendingFilter_=[=](EditorSession &s){return s.applyVignette(amount,color,midpoint,roundness,feather,highlights);};endEdit();
    return true;
}

bool EditorSession::applyLastFilter()
{
    const Layer *layer=activeLayer();
    if(!lastFilter_||!document_||!layer||layer->group||isMaskSelected()||selectedLayerIds_.size()!=1||!LayerRenderer::effectivelyVisible(*document_,*layer))return false;
    const auto run=lastFilter_;return run(*this);
}
QVector<int> EditorSession::depthTargets() const
{
    QVector<int> targets;
    if (!document_) return targets;
    QSet<QUuid> selected = selectedLayerIds_;
    if (document_->activeLayerId) selected.insert(*document_->activeLayerId);
    QHash<QUuid, std::optional<QUuid>> parents;
    for (const Layer &layer : document_->layers) parents.insert(layer.id, layer.parentId);
    for (int i = 0; i < document_->layers.size(); ++i) {
        const Layer &layer = document_->layers.at(i);
        // GIF frames stay in their 8-bit grid, and live text, adjustments and folders have no pixels to convert.
        if (layer.group || layer.gif || layer.text || !layer.adjustment.isEmpty()) continue;
        std::optional<QUuid> id = layer.id;
        for (int seen = 0; id && seen < 64; ++seen) {
            if (selected.contains(*id)) { targets.push_back(i); break; }
            id = parents.value(*id);
        }
    }
    return targets;
}

bool EditorSession::canConvertToSixteenBit() const
{
    for (int i : depthTargets()) {
        const QImage &image = document_->layers.at(i).image;
        if (image.isNull() || !DeepImage::isDeep(image) || DeepImage::isHDR(image)) return true;
    }
    return false;
}

bool EditorSession::canConvertToEightBit() const
{
    for (int i : depthTargets()) if (DeepImage::isDeep(document_->layers.at(i).image)) return true;
    return false;
}

bool EditorSession::convertLayers(bool sixteenBit)
{
    if (!document_) return false;
    QMap<int, std::pair<QImage, std::optional<LayerTransform>>> converted;
    for (int i : depthTargets()) {
        const QImage &image = document_->layers.at(i).image;
        if (sixteenBit) {
            if (image.isNull()) {
                QImage clear(document_->canvasSize, QImage::Format_RGBA64_Premultiplied);
                if (clear.isNull()) continue;
                clear.fill(Qt::transparent);
                LayerTransform canvas; canvas.size = document_->canvasSize;
                converted.insert(i, {clear, canvas});
            } else if (!DeepImage::isDeep(image) || DeepImage::isHDR(image)) {
                converted.insert(i, {image.convertToFormat(QImage::Format_RGBA64_Premultiplied), std::nullopt});
            }
        } else if (DeepImage::isDeep(image)) {
            converted.insert(i, {DeepImage::dithered(image), std::nullopt});
        }
    }
    if (converted.isEmpty()) return false;
    beginEdit(sixteenBit ? QStringLiteral("Convert to 16-Bit") : QStringLiteral("Convert to 8-Bit"));
    for (auto it = converted.begin(); it != converted.end(); ++it) {
        Layer &layer = document_->layers[it.key()];
        layer.image = it.value().first;
        if (it.value().second) layer.transform = *it.value().second;
    }
    // The one edit that makes a 16-bit layer 8-bit on purpose.
    convertsToEightBit_ = !sixteenBit;
    endEdit();
    convertsToEightBit_ = false;
    return true;
}

void EditorSession::keepLayerDepths(const Document &before)
{
    if (convertsToEightBit_ || !document_) return;
    QHash<QUuid, QImage> deep;
    for (const Layer &layer : before.layers) if (DeepImage::isDeep(layer.image)) deep.insert(layer.id, layer.image);
    if (deep.isEmpty()) return;
    for (Layer &layer : document_->layers) {
        if (layer.gif || layer.text || layer.image.isNull() || DeepImage::isDeep(layer.image)) continue;
        const auto it = deep.constFind(layer.id);
        if (it == deep.cend()) continue;
        const QImage &original = it.value();
        // Where the result matches the layer's 8-bit copy nothing changed and the 16-bit pixels stay; elsewhere the new
        // 8-bit values are taken at 16 bits. A result of another size is all new.
        layer.image = original.size() == layer.image.size()
            ? DeepImage::takePainted(original, layer.image, original.convertToFormat(QImage::Format_RGBA8888_Premultiplied))
            : layer.image.convertToFormat(DeepImage::isHDR(original) ? QImage::Format_RGBA16FPx4_Premultiplied : QImage::Format_RGBA64_Premultiplied);
    }
}

bool EditorSession::convertDepth(bool sixteenBit)
{
    Layer *layer = activeLayer();
    if (!document_ || !layer || selectedLayerIds().size() != 1 || !canPaint()
        || isMaskSelected() || layer->group || layer->text || !layer->adjustment.isEmpty()) return false;
    QImage source = layer->image;
    if (source.isNull()) {
        if (!sixteenBit) return false;
        const QSize size = layer->transform.size.toSize().expandedTo(QSize(1, 1));
        if (qint64(size.width()) * size.height() > DocumentLimits::maxSurfacePixels) return false;
        source = QImage(size, QImage::Format_RGBA64_Premultiplied);
        source.fill(Qt::transparent);
    } else if (sixteenBit == DeepImage::isDeep(source) && !DeepImage::isHDR(source)) return false;
    const QImage converted = sixteenBit ? source.convertToFormat(QImage::Format_RGBA64_Premultiplied)
                                       : DeepImage::dithered(source);
    const int index = indexOf(layer->id);
    beginEdit(sixteenBit ? QStringLiteral("Convert to 16-Bit") : QStringLiteral("Convert to 8-Bit"));
    document_->layers[index].image = converted;
    convertsToEightBit_ = !sixteenBit;
    endEdit();
    convertsToEightBit_ = false;
    return true;
}
bool EditorSession::applyScanlines(const ScanlinesSettings &settings)
{
    const Layer *layer=activeLayer();if(!layer||layer->group||layer->image.isNull())return false;
    const int index=indexOf(layer->id);const QImage result=clippedPixels(layer->image,settings.apply(layer->image),*layer,document_->selection);
    if(result.isNull()||result==layer->image)return false;
    beginEdit(QStringLiteral("Scanlines"));document_->layers[index].image=result;rasterizeLayer(document_->layers[index]);
    pendingFilter_=[=](EditorSession &s){return s.applyScanlines(settings);};endEdit();return true;
}
bool EditorSession::applyRgbSplit(const RgbSplitSettings &settings)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->image.isNull() || !canPaint() || maskSelected_) return false;
    auto local = settings;
    local.distance *= filterScale_;
    local.blur *= filterScale_;
    // Radial reaches farther than its distance past `reach` from the center (mac FilterEdit.blurMargin).
    const double margin = std::ceil((local.distance + local.blur) * (settings.radial ? 2 : 1) + 2);
    bool ok = false;
    const auto map = LayerRenderer::pixelToDocument(layer->transform, layer->image.size()).inverted(&ok);
    if (!ok) return false;
    local.center = map.map(settings.center) + QPointF(margin, margin);
    local.reach = settings.reach * std::hypot(map.m11(), map.m12());
    beginEdit(QStringLiteral("RGB Split"));
    const bool changed = applySpreadingFilter(QStringLiteral("RGB Split"), margin,
        [local](const QImage &image) { return local.apply(image); });
    if (changed) pendingFilter_ = [settings](EditorSession &s) { return s.applyRgbSplit(settings); };
    endEdit();
    return changed;
}

bool EditorSession::applyLensEffects(const LensEffectSettings &settings)
{
    // mac FilterEdit: with nothing to do (Amount 0), OK closes as Cancel does and leaves no undo step.
    const LensEffectSettings s = settings.normalized();
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || maskSelected_ || s.isIdentity()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, s.apply(layer->image), *layer, document_->selection);
    if (result.isNull() || result == layer->image) return false;
    beginEdit(QStringLiteral("Lens Effects"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_ = [s](EditorSession &session) { return session.applyLensEffects(s); };
    endEdit();
    return true;
}

bool EditorSession::applySharpen(const SharpenSettings &settings)
{
    // mac FilterEdit: Amount 0 closes as Cancel does and leaves no undo step.
    const SharpenSettings s = settings.normalized();
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || maskSelected_ || s.isIdentity()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, FilterLayers::sharpen(layer->image, s, filterScale_), *layer, document_->selection);
    if (result.isNull() || result == layer->image) return false;
    beginEdit(QStringLiteral("Sharpen"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_ = [s](EditorSession &session) { return session.applySharpen(s); };
    endEdit();
    return true;
}

bool EditorSession::applyReduceNoise(const ReduceNoiseSettings &settings)
{
    // Strength and Color Noise both 0: nothing to do (mac FilterEdit).
    const ReduceNoiseSettings s = settings.normalized();
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || maskSelected_ || s.isIdentity()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, FilterLayers::reduceNoise(layer->image, s, filterScale_), *layer, document_->selection);
    if (result.isNull() || result == layer->image) return false;
    beginEdit(QStringLiteral("Reduce Noise"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_ = [s](EditorSession &session) { return session.applyReduceNoise(s); };
    endEdit();
    return true;
}

bool EditorSession::applyRimLight(const RimLightSettings &settings, QString *error)
{
    const RimLightSettings s = settings.normalized();
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || maskSelected_ || s.isIdentity()) return false;
    const int index = indexOf(layer->id);
    const QImage lit = RimLighting::apply(layer->image, s, RenderBackend::Auto, nullptr, error);
    if (lit.isNull()) return false;
    const QImage result = clippedPixels(layer->image, lit, *layer, document_->selection);
    if (result.isNull() || result == layer->image) return false;
    beginEdit(QStringLiteral("Rim Light"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_ = [s](EditorSession &session) { return session.applyRimLight(s); };
    endEdit();
    return true;
}

bool EditorSession::applyVolumetricLight(const VolumetricLightSettings &settings)
{
    const VolumetricLightSettings s = settings.normalized();
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || maskSelected_ || s.isIdentity()) return false;
    const int index = indexOf(layer->id);
    // The light from the document into this layer's pixels (rows top-down).
    QPointF light = VolumetricLighting::brightestPoint(layer->image);
    if (s.center) {
        bool ok = false;
        const QTransform toPixels = LayerRenderer::pixelToDocument(layer->transform, layer->image.size()).inverted(&ok);
        if (ok) light = toPixels.map(*s.center);
    }
    const QImage lit = VolumetricLighting::apply(layer->image, s, light);
    if (lit.isNull()) return false;
    const QImage result = clippedPixels(layer->image, lit, *layer, document_->selection);
    if (result.isNull() || result == layer->image) return false;
    beginEdit(QStringLiteral("Volumetric Light"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_ = [s](EditorSession &session) { return session.applyVolumetricLight(s); };
    endEdit();
    return true;
}

bool EditorSession::extractDepth(const VolumetricLightSettings &settings, QString *error)
{
    const Layer *source = activeLayer();
    if (!document_ || !source || source->group || source->image.isNull() || document_->layers.size() >= 10000) return false;
    const QImage map = VolumetricLighting::depthMap(source->image, settings, error);
    if (map.isNull()) return false;
    Layer layer;
    layer.id = QUuid::createUuid();
    layer.name = QStringLiteral("Depth");
    layer.image = map;
    layer.transform = source->transform;
    layer.parentId = source->parentId;
    const int index = indexOf(source->id);
    beginEdit(QStringLiteral("Extract Depth"));
    document_->layers.insert(index + 1, layer);
    document_->activeLayerId = layer.id;
    selectedLayerIds_ = {layer.id};
    endEdit();
    return true;
}

bool EditorSession::splitChannels()
{
    const Layer *active = activeLayer();
    if (!active || active->image.isNull() || maskSelected_ || selectedLayerIds_.size() > 1 || document_->layers.size() > 9996) return false;
    const Layer original = *active;
    const QImage source = original.image.convertToFormat(QImage::Format_RGBA8888);
    QVector<Layer> children;
    Layer group;
    group.id = QUuid::createUuid(); group.name = original.name; group.group = true;
    group.parentId = original.parentId; group.transform.size = document_->canvasSize;
    const QStringList names{"Red", "Green", "Blue", "Alpha"};
    for (int c = 3; c >= 0; --c) {
        Layer child;
        child.id = QUuid::createUuid(); child.name = names[c]; child.parentId = group.id;
        child.transform = original.transform;
        child.image = QImage(source.size(), QImage::Format_RGBA8888_Premultiplied);
        if (child.image.isNull()) return false;
        for (int y = 0; y < source.height(); ++y) {
            const auto *in = source.constScanLine(y); auto *out = child.image.scanLine(y);
            for (int x = 0; x < source.width(); ++x) {
                out[x*4] = out[x*4+1] = out[x*4+2] = in[x*4+c]; out[x*4+3] = 255;
            }
        }
        children.append(child);
    }
    // Preserve clipping links by retaining the source identity as the red plane.
    children.last().id = original.id;
    beginEdit(QStringLiteral("Split Channels"));
    const int index = indexOf(original.id);
    document_->layers[index] = group;
    for (int c = 0; c < children.size(); ++c) document_->layers.insert(index + 1 + c, children[c]);
    document_->activeLayerId = children.last().id;
    document_->formatVersion = std::max(2, document_->formatVersion);
    endEdit();
    return true;
}

bool EditorSession::applyProgressiveBlur(const ProgressiveBlurSettings &settings)
{
    const Layer *layer=activeLayer();
    if(!layer||layer->group||layer->image.isNull()||!std::isfinite(settings.from)||!std::isfinite(settings.to))return false;
    bool ok=false;
    const QTransform mapping=LayerRenderer::pixelToDocument(layer->transform,layer->image.size()).inverted(&ok);
    if(!ok)return false;
    auto local=settings;
    local.from=std::clamp(settings.from,0.0,250.0)*filterScale_;local.to=std::clamp(settings.to,0.0,250.0)*filterScale_;
    const double margin=std::ceil(std::max(local.from,local.to)*3+2);
    local.start=mapping.map(settings.start)+QPointF(margin,margin);
    local.end=mapping.map(settings.end)+QPointF(margin,margin);
    beginEdit(QStringLiteral("Progressive Blur"));
    const bool changed=applySpreadingFilter(QStringLiteral("Progressive Blur"),margin,[local](const QImage &image){return local.apply(image);});
    if(changed)pendingFilter_=[settings](EditorSession &s){return s.applyProgressiveBlur(settings);};
    endEdit();return changed;
}

bool EditorSession::applyDither(const DitherSettings &settings)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    if (index < 0) return false;
    const QImage dithered = settings.apply(layer->image);
    if (dithered.isNull()) return false;
    const QImage result = clippedPixels(layer->image, dithered, *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Dither")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); pendingFilter_=[=](EditorSession &s){return s.applyDither(settings);}; endEdit(); return true;
}

bool EditorSession::applyBloomGlow(double amount, double radius, double threshold)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || amount <= 0 || radius <= 0) return false;
    const double spread = radius * filterScale_;
    beginEdit(QStringLiteral("Bloom / Glow"));
    const bool changed=applySpreadingFilter(QStringLiteral("Bloom / Glow"), std::ceil(spread * 3.0 + 2.0),
                                [amount, spread, threshold](const QImage &image) { return RasterOperations::bloomGlow(image, amount, spread, threshold); });
    if(changed)pendingFilter_=[=](EditorSession &s){return s.applyBloomGlow(amount,radius,threshold);};
    endEdit();return changed;
}

bool EditorSession::applyPixelate(double size)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || maskSelected_ || !std::isfinite(size)) return false;
    size = std::clamp(size, Pixelate::minimumSize, Pixelate::maximumSize);
    const int index = indexOf(layer->id);
    // The canvas's grid in this image's pixels: its corner, and a canvas pixel's width here.
    bool ok = false;
    const QTransform toPixels = LayerRenderer::pixelToDocument(layer->transform, layer->image.size()).inverted(&ok);
    if (!ok) return false;
    const QImage blocks = Pixelate::apply(layer->image, size * std::hypot(toPixels.m11(), toPixels.m12()), toPixels.map(QPointF()));
    const QImage result = clippedPixels(layer->image, blocks, *layer, document_->selection);
    if (result.isNull() || result == layer->image) return false;
    beginEdit(QStringLiteral("Pixelate"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_ = [size](EditorSession &s) { return s.applyPixelate(size); };
    endEdit();
    return true;
}

bool EditorSession::applyRetroPrint(const RetroPrintSettings &settings, quint32 seed)
{
    // With everything at 0, OK closes as Cancel does and leaves no undo step (mac FilterEdit).
    const RetroPrintSettings value = settings.normalized();
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull() || maskSelected_ || value.isIdentity()) return false;
    const int index = indexOf(layer->id);
    const QImage result = clippedPixels(layer->image, value.apply(layer->image, seed), *layer, document_->selection);
    if (result.isNull() || result == layer->image) return false;
    beginEdit(QStringLiteral("Retro Print"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    // Run again, it is a print of its own.
    pendingFilter_ = [value](EditorSession &s) { return s.applyRetroPrint(value, QRandomGenerator::global()->generate()); };
    endEdit();
    return true;
}

bool EditorSession::applySpreadingFilter(const QString &historyName, double margin, const std::function<QImage(const QImage &)> &filter)
{
    const Layer *layer = activeLayer();
    if (!layer || layer->group || layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    if (index < 0) return false;
    const QRectF bounds(0, 0, layer->image.width(), layer->image.height());
    const QRectF extent = bounds.adjusted(-margin, -margin, margin, margin);
    const int grownWidth = qRound(extent.width());
    const int grownHeight = qRound(extent.height());

    if (grownWidth > 30000 || grownHeight > 30000 || qint64(grownWidth) * grownHeight > DocumentLimits::maxSurfacePixels) {
        return false;
    }

    // 2. Pad original image into grown buffer
    QImage grown(grownWidth, grownHeight, DeepImage::canonical(layer->image).format());
    grown.fill(0);
    {
        QPainter p(&grown);
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.drawImage(QPoint(int(margin), int(margin)), layer->image);
    }

    // Where the layer reaches the canvas's edge, a blur carries its edge pixels on past it rather than fading into clear ones
    // that aren't there, and the layer doesn't grow on that side (mac FilterEdit.canvasSides). A turned layer's sides don't
    // run along the canvas's, so it has none at its edge.
    const int pad = int(margin);
    const QTransform toDoc = LayerRenderer::pixelToDocument(layer->transform, layer->image.size());
    bool left = false, top = false, right = false, bottom = false;
    if ((historyName == QStringLiteral("Gaussian Blur") || historyName == QStringLiteral("Motion Blur") || historyName == QStringLiteral("Progressive Blur"))
        && layer->transform.rotation == 0) {
        const QRectF canvas = toDoc.inverted().mapRect(QRectF(QPointF(), QSizeF(document_->canvasSize)));
        left = canvas.left() >= -.5; top = canvas.top() >= -.5;
        right = canvas.right() <= bounds.width() + .5; bottom = canvas.bottom() <= bounds.height() + .5;
        const QImage source = DeepImage::canonical(layer->image);
        const int bytes = source.depth() / 8;
        for (int y = 0; y < grownHeight; ++y) {
            const int sy = y - pad;
            if ((sy < 0 && !top) || (sy >= source.height() && !bottom)) continue;
            const uchar *row = source.constScanLine(std::clamp(sy, 0, source.height() - 1));
            uchar *out = grown.scanLine(y);
            if (sy < 0 || sy >= source.height()) std::copy_n(row, qsizetype(source.width()) * bytes, out + qsizetype(pad) * bytes);
            if (left) for (int x = 0; x < pad; ++x) std::copy_n(row, bytes, out + qsizetype(x) * bytes);
            if (right) for (int x = pad + source.width(); x < grownWidth; ++x) std::copy_n(row + qsizetype(source.width() - 1) * bytes, bytes, out + qsizetype(x) * bytes);
        }
    }

    // 3. Run the filter on the grown image, then leave out the room past the canvas's edge again.
    QImage bloomed = filter(grown);
    if (bloomed.isNull()) return false;
    const QRect room(left ? pad : 0, top ? pad : 0, grownWidth - (left ? pad : 0) - (right ? pad : 0), grownHeight - (top ? pad : 0) - (bottom ? pad : 0));
    if (room.size() != grown.size()) { bloomed = bloomed.copy(room); grown = grown.copy(room); }
    const QRectF kept = QRectF(room).translated(-pad, -pad);   // in the layer's own pixels

    // 4. Compute grown transform placing the larger grid at identical document coordinates
    LayerTransform grownTransform = layer->transform;
    grownTransform.size = QSizeF(kept.width() * layer->transform.size.width() / bounds.width(),
                                 kept.height() * layer->transform.size.height() / bounds.height());
    const QPointF centerInDoc = toDoc.map(kept.center());
    grownTransform.origin = QPointF(centerInDoc.x() - grownTransform.size.width() / 2.0,
                                    centerInDoc.y() - grownTransform.size.height() / 2.0);

    // 5. Apply selection clipping
    Layer grownLayer = *layer;
    grownLayer.image = grown;
    grownLayer.transform = grownTransform;
    const QImage clipped = clippedPixels(grown, bloomed, grownLayer, document_->selection);

    // 6. Trimming: cut away transparent padding left empty (matching macOS PixelFilter.trimmed)
    size_t edges[4] = {0, 0, 0, 0};
    const QImage boundsImage=DeepImage::dithered(clipped);
    brush_alpha_bounds(boundsImage.constBits(), boundsImage.width(), boundsImage.height(), boundsImage.bytesPerLine(), edges);
    const int cropX = static_cast<int>(edges[0]);
    const int cropY = static_cast<int>(edges[1]);
    const int cropW = static_cast<int>(edges[2] - edges[0]);
    const int cropH = static_cast<int>(edges[3] - edges[1]);
    const QRect crop(cropX, cropY, cropW, cropH);

    QImage finalImage = clipped;
    LayerTransform finalTransform = grownTransform;

    if (crop.width() >= 1 && crop.height() >= 1 && crop != QRect(0, 0, clipped.width(), clipped.height())) {
        finalImage = clipped.copy(crop);
        finalTransform.size = QSizeF(crop.width() * grownTransform.size.width() / double(clipped.width()),
                                     crop.height() * grownTransform.size.height() / double(clipped.height()));
        const QTransform grownToDoc = LayerRenderer::pixelToDocument(grownTransform, clipped.size());
        const QPointF cropCenterDoc = grownToDoc.map(QRectF(crop).center());
        finalTransform.origin = QPointF(cropCenterDoc.x() - finalTransform.size.width() / 2.0,
                                        cropCenterDoc.y() - finalTransform.size.height() / 2.0);
    }

    // 7. Mask handling: carried onto new grid
    QImage finalMask = layer->mask;
    std::optional<LayerTransform> finalMaskPlacement = layer->maskPlacement;
    if (!layer->mask.isNull()) {
        if (!layer->maskPlacement) {
            Layer targetLayer = *layer;
            targetLayer.transform = finalTransform;
            finalMask = LayerRenderer::placedMask(*layer, targetLayer, finalImage.size());
            finalMaskPlacement.reset();
        }
    }

    if (finalImage == layer->image && finalTransform == layer->transform && finalMask == layer->mask) {
        return false;
    }

    // 8. Commit
    beginEdit(historyName);
    Layer &dst = document_->layers[index];
    dst.image = finalImage;
    dst.transform = finalTransform;
    if (!layer->mask.isNull()) {
        dst.mask = finalMask;
        dst.maskPlacement = finalMaskPlacement;
    }
    rasterizeLayer(dst);
    endEdit();
    return true;
}

bool EditorSession::applyTonalContrast(double amount, double radius, double shadows, double midtones, double highlights)
{
    const Layer *layer = activeLayer(); if (!layer || layer->group || layer->image.isNull() || amount <= 0) return false;
    const int index = indexOf(layer->id);
    const QImage adjusted = RasterOperations::tonalContrast(layer->image, amount, radius * filterScale_, shadows, midtones, highlights);
    const QImage result = clippedPixels(layer->image, adjusted, *layer, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Tonal Contrast")); document_->layers[index].image = result; rasterizeLayer(document_->layers[index]); pendingFilter_=[=](EditorSession &s){return s.applyTonalContrast(amount,radius,shadows,midtones,highlights);}; endEdit(); return true;
}

bool EditorSession::applyCameraRaw(const CameraRawSettings &settings)
{
    const Layer *layer = activeLayer();
    if (!layer) return false;
    return applyCameraRaw(layer->id, settings);
}

bool EditorSession::applyCameraRaw(const QUuid &id, const CameraRawSettings &settings)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    const Layer &layer = document_->layers.at(index);
    if (layer.group || layer.image.isNull()) return false;
    if (settings.isIdentity()) return false;
    const QImage graded = RasterOperations::cameraRaw(layer.image, settings);
    const QImage result = clippedPixels(layer.image, graded, layer, document_->selection);
    if (result == layer.image) return false;
    beginEdit(QStringLiteral("Camera Raw Filter"));
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_=[=](EditorSession &s){return s.applyCameraRaw(settings);}; endEdit();
    return true;
}

bool EditorSession::commitFilterResult(const QUuid &id, const QImage &edited, const QString &historyName,
                                       const std::function<bool(EditorSession &)> &filter)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    const Layer &layer = document_->layers.at(index);
    if (layer.group || layer.image.isNull() || edited.size() != layer.image.size()) return false;
    const QImage result = clippedPixels(layer.image, edited, layer, document_->selection);
    if (result == layer.image) return false;
    beginEdit(historyName);
    document_->layers[index].image = result;
    rasterizeLayer(document_->layers[index]);
    pendingFilter_ = filter; endEdit();
    return true;
}

bool EditorSession::canContentAwareFill() const
{
    const Layer *layer = activeLayer();
    return document_ && !maskSelected_ && document_->selection && SelectionOps::hasCoverage(*document_->selection) && layer && !layer->group
        && !layer->image.isNull() && layer->adjustment.isEmpty() && selectedLayerIds_.size() <= 1 && LayerRenderer::effectivelyVisible(*document_, *layer);
}

bool EditorSession::contentAwareFill(quint32 seed, const QVector<QRectF> &exclusions, bool *noSource, QImage *grid)
{
    if (noSource) *noSource = false;
    const Layer *layer = activeLayer();
    if (!document_ || maskSelected_ || !document_->selection || !SelectionOps::hasCoverage(*document_->selection)
        || !layer || layer->group || layer->image.isNull()) return false;
    const int index = indexOf(layer->id);
    QImage image = layer->image;
    LayerTransform placed = layer->transform;
    const QRect selected = SelectionOps::coverageBounds(*document_->selection);
    // The layer grows over any of the selection that lies on the canvas past its edge, so the fill reaches it (mac Filters.swift
    // FilterEdit(growingTo:)). The padding is transparent; selected pixels are filled whether or not anything was there.
    const QTransform toDocument = pixelToDocument(layer->transform, image.size());
    bool invertible = false;
    const QTransform toPixels = toDocument.inverted(&invertible);
    if (!invertible) return false;
    const QRectF wanted = toPixels.mapRect(QRectF(selected));
    const QRect bounds(QPoint(), image.size());
    const QRect extent = QRectF(bounds).united(wanted).toAlignedRect();
    if (extent != bounds) {
        if (extent.width() > 30000 || extent.height() > 30000 || qint64(extent.width()) * extent.height() > DocumentLimits::maxSurfacePixels) return false;
        QImage grown(extent.size(), QImage::Format_RGBA8888_Premultiplied); grown.fill(Qt::transparent);
        QPainter painter(&grown); painter.drawImage(-extent.topLeft(), image); painter.end();
        image = grown;
        placed.size = QSizeF(extent.width() * layer->transform.size.width() / bounds.width(),
                             extent.height() * layer->transform.size.height() / bounds.height());
        const QPointF middle = toDocument.map(QRectF(extent).center());
        placed.origin = middle - QPointF(placed.size.width() / 2.0, placed.size.height() / 2.0);
    }
    Layer target = *layer; target.transform = placed;
    const QImage coverage = selectionCoverageForLayer(target, image.size(), document_->selection);
    if (grid) { *grid = image; return true; }
    const auto filled = RasterOperations::contentAwareFill(image, coverage, seed, exclusions);
    if (!filled) { if (noSource) *noSource = true; return false; }
    // Soft selection edges blend the fill with what was there, as every filter does.
    QImage result = clippedPixels(image, *filled, target, document_->selection);
    if (result == layer->image) return false;
    beginEdit(QStringLiteral("Content-Aware Fill"));
    Layer &edited = document_->layers[index];
    if (extent != bounds && !edited.mask.isNull() && !edited.maskPlacement && edited.mask.size() == bounds.size()) {
        // The mask covering the old grid carries onto the new one, its edge tone continuing past the old edge.
        const QImage old = edited.mask.convertToFormat(QImage::Format_Grayscale8);
        QImage carried(extent.size(), QImage::Format_Grayscale8);
        for (int y = 0; y < carried.height(); ++y) {
            uchar *out = carried.scanLine(y);
            const uchar *row = old.constScanLine(std::clamp(y + extent.top(), 0, old.height() - 1));
            for (int x = 0; x < carried.width(); ++x) out[x] = row[std::clamp(x + extent.left(), 0, old.width() - 1)];
        }
        edited.mask = carried;
    }
    edited.image = result; edited.transform = placed;
    rasterizeLayer(edited);
    endEdit();
    return true;
}

static std::optional<QPointF> documentToPixel(const LayerTransform &placement, const QPointF &point, const QSize &size)
{
    const int width = size.width(), height = size.height();
    if (width < 1 || height < 1 || placement.size.width() <= 0 || placement.size.height() <= 0) return std::nullopt;
    QTransform transform;
    transform.translate(placement.center().x(), placement.center().y());
    transform.rotate(placement.rotation);
    transform.scale((placement.flipX ? -1 : 1) * placement.size.width() / width,
                    (placement.flipY ? -1 : 1) * placement.size.height() / height);
    transform.translate(-width / 2.0, -height / 2.0);
    bool invertible = false;
    const QTransform inverse = transform.inverted(&invertible);
    return invertible ? std::optional<QPointF>(inverse.map(point)) : std::nullopt;
}
static std::optional<QPointF> documentToPixel(const Layer &layer, const QPointF &point, const QSize &size)
{
    return documentToPixel(layer.transform, point, size);
}

static QImage selectionCoverageForPlacement(const LayerTransform &placement, const QSize &size, const std::optional<QImage> &selection)
{
    QImage local(size, QImage::Format_Grayscale8); local.fill(selection ? 0 : 255);
    if (!selection) return local;
    QTransform toDocument;
    toDocument.translate(placement.center().x(), placement.center().y());
    toDocument.rotate(placement.rotation);
    toDocument.scale((placement.flipX ? -1 : 1) * placement.size.width() / size.width(),
                     (placement.flipY ? -1 : 1) * placement.size.height() / size.height());
    toDocument.translate(-size.width() / 2.0, -size.height() / 2.0);
    const QImage mask = selection->convertToFormat(QImage::Format_Grayscale8);
    for (int y = 0; y < size.height(); ++y) { uchar *out = local.scanLine(y); for (int x = 0; x < size.width(); ++x) {
        const QPointF mapped = toDocument.map(QPointF(x + .5, y + .5)); const QPoint point(qFloor(mapped.x()), qFloor(mapped.y()));
        out[x] = QRect(QPoint(), mask.size()).contains(point) ? mask.constScanLine(point.y())[point.x()] : 0;
    } }
    return local;
}
static QImage selectionCoverageForLayer(const Layer &layer, const QSize &size, const std::optional<QImage> &selection)
{
    return selectionCoverageForPlacement(layer.transform, size, selection);
}

bool EditorSession::removeBackground(const SubjectRemovalSettings &settings, const QImage &preparedMask, QString *error, bool preview)
{
    const Layer *layer = activeLayer();
    if (!document_ || !layer || layer->group || layer->image.isNull()
        || !std::isfinite(settings.refineEdges) || settings.refineEdges < 0 || settings.refineEdges > 40
        || !std::isfinite(settings.matteContrast) || settings.matteContrast < 0 || settings.matteContrast > 100
        || !std::isfinite(settings.shiftEdge) || settings.shiftEdge < -10 || settings.shiftEdge > 10) return false;
    const QUuid id = layer->id; const QSize size = layer->image.size();
    const QImage raw = preparedMask.isNull() ? SubjectRemoval::rawMask(layer->image, error) : preparedMask;
    if (raw.isNull()) return false;
    QImage subject = SubjectRemoval::refined(raw, layer->image, settings, preview ? 1400 : 1e9);
    if (subject.isNull()) return false;
    subject = subject.convertToFormat(QImage::Format_Grayscale8);

    QImage base(size, QImage::Format_Grayscale8); base.fill(255);
    const bool composableMask = !layer->mask.isNull() && !layer->maskPlacement && layer->mask.size() == size;
    if (composableMask) base = layer->mask.convertToFormat(QImage::Format_Grayscale8);
    QImage combined = subject;
    if (composableMask) for (int y = 0; y < size.height(); ++y) {
        uchar *out = combined.scanLine(y); const uchar *under = base.constScanLine(y);
        for (int x = 0; x < size.width(); ++x) out[x] = uchar((int(out[x]) * under[x] + 127) / 255);
    }
    if (document_->selection) {
        const QImage selection = selectionCoverageForLayer(*layer, size, document_->selection);
        for (int y = 0; y < size.height(); ++y) {
            uchar *out = combined.scanLine(y); const uchar *under = base.constScanLine(y), *clip = selection.constScanLine(y);
            for (int x = 0; x < size.width(); ++x) out[x] = uchar((int(out[x]) * clip[x] + int(under[x]) * (255 - clip[x]) + 127) / 255);
        }
    }
    const int index = indexOf(id); if (index < 0) return false;
    beginEdit(QStringLiteral("Remove Background"));
    document_->layers[index].mask = combined;
    document_->layers[index].maskEnabled = true;
    maskSelected_ = true;
    pendingFilter_=[settings](EditorSession &s){return s.removeBackground(settings);};
    endEdit();
    return true;
}

LevelsHistogram EditorSession::levelsHistogram() const
{
    const Layer *layer=activeLayer();if(!document_||!layer)return {};
    if(!layer->adjustment.isEmpty()){Document below=*document_;const int index=indexOf(layer->id);below.layers=below.layers.mid(0,index);const QImage image=LayerRenderer::flattened(below,RenderPurpose::Display);return RasterOperations::levelsHistogram(image,document_->selection?*document_->selection:QImage());}
    if(layer->image.isNull())return {};
    return RasterOperations::levelsHistogram(layer->image,selectionCoverageForLayer(*layer,layer->image.size(),document_->selection));
}

std::optional<QColor> EditorSession::levelsSampleAt(const QPointF &documentPoint) const
{
    const Layer *layer = activeLayer();
    if (!document_ || !layer || !QRectF(QPointF(), document_->canvasSize).contains(documentPoint)) return std::nullopt;
    if (!layer->adjustment.isEmpty()) {
        Document below = *document_;
        below.layers = below.layers.mid(0, indexOf(layer->id));
        const QImage image = LayerRenderer::flattened(below, RenderPurpose::Display);
        const QPoint point(qFloor(documentPoint.x()), qFloor(documentPoint.y()));
        const QColor color = image.pixelColor(point);
        return color.alpha() ? std::optional<QColor>(color) : std::nullopt;
    }
    if (layer->image.isNull()) return std::nullopt;
    const auto pixel = documentToPixel(*layer, documentPoint, layer->image.size());
    if (!pixel) return std::nullopt;
    const QPoint point(qFloor(pixel->x()), qFloor(pixel->y()));
    if (!QRect(QPoint(), layer->image.size()).contains(point)) return std::nullopt;
    const QColor color = layer->image.pixelColor(point);
    return color.alpha() ? std::optional<QColor>(color) : std::nullopt;
}

static QImage selectionCoverageForLayer(const Layer &layer, const QSize &size, const std::optional<QImage> &selection);

void EditorSession::raiseFormatVersion()
{
    // 0 means "work it out from the content when saving"; only an explicit version needs raising.
    if (!document_ || document_->formatVersion < 1 || document_->formatVersion >= ProjectWriter::currentVersion) return;
    document_->formatVersion = std::max(document_->formatVersion, ProjectWriter::minimumRequiredVersion(*document_));
}

QString EditorSession::paintRefusal() const
{
    // In the order macOS asks (EditorSession+Brush.swift paintRefusal); the empty selection comes last.
    if (!document_) return {};
    const Layer *layer = activeLayer();
    if (!layer) return {};
    const bool paintingMask = maskSelected_;
    if (selectedLayerIds_.size() > 1) return QObject::tr("Several layers are selected. Select just one to paint on it.");
    if (layer->group && !paintingMask)
        return QObject::tr("“%1” is a folder, which has no pixels of its own. Paint on a layer inside it, or on the folder’s mask.").arg(layer->name);
    // A layer inside a hidden folder is hidden too.
    if (!LayerRenderer::effectivelyVisible(*document_, *layer))
        return QObject::tr("“%1” is hidden, or inside a hidden folder. Show it to paint on it.").arg(layer->name);
    if (paintingMask && (layer->mask.isNull() || !layer->maskEnabled))
        return QObject::tr("The layer mask is turned off. Shift-click its thumbnail to turn it on, then paint.");
    if (!paintingMask && !layer->adjustment.isEmpty())
        return QObject::tr("“%1” is an adjustment layer, with no pixels to paint. Paint on its mask instead.").arg(layer->name);
    if (document_->selection && !SelectionOps::hasCoverage(*document_->selection))
        return QObject::tr("Nothing is selected, so there’s nowhere to paint. Choose Select › Deselect (Ctrl+D) to paint anywhere.");
    return {};
}

// Grows a layer's pixels to take in the whole canvas, keeping every pixel exactly where it is on the document (mac
// BrushStroke.init: extent = the layer's pixels united with the canvas, seen in the layer's own grid). A mask that
// follows the layer's grid grows with it, white where it is new. Returns where the old pixels now start, or none when
// the layer already reaches the canvas (or the grown layer would be past the pixel budget).
// How many pixels the layer would hold grown over the whole canvas at its own resolution (0 when it can't be mapped).
static qint64 ownResolutionCanvasArea(const Layer &layer, const QSize &canvas)
{
    const QSize size = layer.image.size();
    const LayerTransform &base = layer.transform;
    if (size.isEmpty() || base.size.width() <= 0 || base.size.height() <= 0) return 0;
    QTransform mapping;
    mapping.translate(base.center().x(), base.center().y());
    mapping.rotate(base.rotation);
    mapping.scale((base.flipX ? -1 : 1) * base.size.width() / size.width(), (base.flipY ? -1 : 1) * base.size.height() / size.height());
    mapping.translate(-size.width() / 2.0, -size.height() / 2.0);
    bool invertible = false;
    const QTransform inverse = mapping.inverted(&invertible);
    if (!invertible) return 0;
    const QRect extent = QRect(QPoint(), size).united(inverse.mapRect(QRectF(QPointF(), QSizeF(canvas))).toAlignedRect());
    return qint64(extent.width()) * extent.height();
}

static std::optional<QPoint> growLayerOverCanvas(Layer &layer, const QSize &canvas, const std::optional<QRectF> &area = std::nullopt)
{
    if (layer.image.isNull() || canvas.isEmpty()) return std::nullopt;
    const QSize size = layer.image.size();
    const LayerTransform &base = layer.transform;
    if (size.width() < 1 || size.height() < 1 || base.size.width() <= 0 || base.size.height() <= 0) return std::nullopt;
    QTransform mapping;
    mapping.translate(base.center().x(), base.center().y());
    mapping.rotate(base.rotation);
    mapping.scale((base.flipX ? -1 : 1) * base.size.width() / size.width(), (base.flipY ? -1 : 1) * base.size.height() / size.height());
    mapping.translate(-size.width() / 2.0, -size.height() / 2.0);
    bool invertible = false;
    const QTransform inverse = mapping.inverted(&invertible);
    if (!invertible) return std::nullopt;
    const QRect extent = QRect(QPoint(), size).united(inverse.mapRect(area.value_or(QRectF(QPointF(), QSizeF(canvas)))).toAlignedRect());
    if (extent == QRect(QPoint(), size)) return std::nullopt;
    if (qint64(extent.width()) * extent.height() > DocumentLimits::maxSurfacePixels || extent.width() > 200000 || extent.height() > 200000) return std::nullopt;
    const QPoint offset = -extent.topLeft();
    const QImage source=DeepImage::canonical(layer.image);
    QImage grown(extent.size(),source.format());grown.fill(Qt::transparent);
    const int bytes=source.depth()/8;
    for(int y=0;y<size.height();++y)std::copy_n(source.constScanLine(y),size.width()*bytes,grown.scanLine(y+offset.y())+offset.x()*bytes);
    if (!layer.mask.isNull() && !layer.maskPlacement) {
        QImage mask = layer.mask.convertToFormat(QImage::Format_Grayscale8);
        // A solid mask is one pixel stretched over the layer, and a coarser one is stretched to its pixels: give it the
        // layer's grid so the two grow together.
        if (mask.size() != size) mask = mask.size() == QSize(1, 1) ? [&] { QImage full(size, QImage::Format_Grayscale8); full.fill(mask.constScanLine(0)[0]); return full; }()
                                                                   : mask.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QImage widened(extent.size(), QImage::Format_Grayscale8);
        widened.fill(255);
        for (int y = 0; y < size.height(); ++y) std::copy_n(mask.constScanLine(y), size.width(), widened.scanLine(y + offset.y()) + offset.x());
        layer.mask = widened;
    }
    LayerTransform placed = base;
    placed.size = QSizeF(extent.width() * base.size.width() / size.width(), extent.height() * base.size.height() / size.height());
    const QPointF center = mapping.map(QPointF(extent.x() + extent.width() / 2.0, extent.y() + extent.height() / 2.0));
    placed.origin = QPointF(center.x() - placed.size.width() / 2, center.y() - placed.size.height() / 2);
    layer.image = grown;
    layer.transform = placed;
    return offset;
}

// After a stroke on a blank or grown layer: the layer keeps its own pixels and what was painted, and no more (mac
// BrushStroke.paintSnapshot, painting only adds alpha). Returns false when nothing at all was painted.
static bool trimPaintedLayer(Layer &layer, const QRect &sourceRect)
{
    if (layer.image.isNull()) return false;
    const QImage &image = layer.image;
    int left = image.width(), top = image.height(), right = -1, bottom = -1;
    for (int y = 0; y < image.height(); ++y) {
        const uchar *row = image.constScanLine(y);
        int first = 0;
        while (first < image.width() && (DeepImage::isDeep(image) ? image.pixelColor(first,y).alphaF() <= 0 : row[first * 4 + 3] == 0)) ++first;
        if (first == image.width()) continue;
        int last = image.width() - 1;
        while (last > first && (DeepImage::isDeep(image) ? image.pixelColor(last,y).alphaF() <= 0 : row[last * 4 + 3] == 0)) --last;
        left = std::min(left, first); right = std::max(right, last); top = std::min(top, y); bottom = y;
    }
    QRect bounds = right >= left ? QRect(QPoint(left, top), QPoint(right, bottom)) : QRect();
    if (!sourceRect.isEmpty()) bounds = bounds.isEmpty() ? sourceRect : bounds.united(sourceRect);
    if (bounds.isEmpty()) return false;
    if (bounds == QRect(QPoint(), image.size())) return true;
    // The same part of the document, in the cropped grid.
    const QSize size = image.size();
    const LayerTransform &base = layer.transform;
    QTransform mapping;
    mapping.translate(base.center().x(), base.center().y());
    mapping.rotate(base.rotation);
    mapping.scale((base.flipX ? -1 : 1) * base.size.width() / size.width(), (base.flipY ? -1 : 1) * base.size.height() / size.height());
    mapping.translate(-size.width() / 2.0, -size.height() / 2.0);
    LayerTransform placed = base;
    placed.size = QSizeF(bounds.width() * base.size.width() / size.width(), bounds.height() * base.size.height() / size.height());
    const QPointF center = mapping.map(QPointF(bounds.x() + bounds.width() / 2.0, bounds.y() + bounds.height() / 2.0));
    placed.origin = QPointF(center.x() - placed.size.width() / 2, center.y() - placed.size.height() / 2);
    if (!layer.mask.isNull() && !layer.maskPlacement && layer.mask.size() == size) layer.mask = layer.mask.copy(bounds);
    layer.image = image.copy(bounds);
    layer.transform = placed;
    return true;
}

// What a mask is past its own pixels: white or black, whichever most of its edge is, so a reveal-all mask keeps revealing
// and a hide-all mask hiding (mac LayerMask.background).
static int maskBackground(const QImage &mask)
{
    const QImage gray = mask.convertToFormat(QImage::Format_Grayscale8);
    qint64 total = 0, count = 0;
    for (int y = 0; y < gray.height(); ++y) {
        const uchar *row = gray.constScanLine(y);
        if (y == 0 || y + 1 == gray.height()) { for (int x = 0; x < gray.width(); ++x) total += row[x]; count += gray.width(); }
        else { total += row[0]; ++count; if (gray.width() > 1) { total += row[gray.width() - 1]; ++count; } }
    }
    return count && total * 2 >= count * 255 ? 255 : 0;
}

// A layer's mask grown to reach the whole canvas, in its own grid, its edge tone filling the new area: a brush or a fill
// on a mask reaches past its layer, as Photoshop's does (mac BrushStroke growsMask). A uniform 1 x 1 mask is first given
// the grid it stands for. Returns where the old mask sits in the grown grid, or none when the mask is missing or the grown
// one would be past the size limits (the mask is then left as it was, apart from a 1 x 1 mask taking its grid).
static std::optional<QRect> growMaskOverCanvas(Layer &layer, const QSize &canvas)
{
    if (layer.mask.isNull() || canvas.isEmpty()) return std::nullopt;
    const LayerTransform base = layer.maskPlacement.value_or(layer.transform);
    QImage mask = layer.mask.convertToFormat(QImage::Format_Grayscale8);
    if (mask.size() == QSize(1, 1)) {
        const QSize grid = (layer.maskPlacement || layer.image.isNull() ? base.size.toSize() : layer.image.size()).expandedTo(QSize(1, 1));
        if (qint64(grid.width()) * grid.height() > DocumentLimits::maxSurfacePixels) return std::nullopt;
        const int value = mask.constScanLine(0)[0];
        mask = QImage(grid, QImage::Format_Grayscale8); mask.fill(value);
        layer.mask = mask;
    }
    const QSize size = mask.size();
    if (base.size.width() <= 0 || base.size.height() <= 0) return std::nullopt;
    bool invertible = false;
    const QTransform mapping = LayerRenderer::pixelToDocument(base, size);
    const QTransform inverse = mapping.inverted(&invertible);
    if (!invertible) return std::nullopt;
    const QRect extent = QRect(QPoint(), size).united(inverse.mapRect(QRectF(QPointF(), QSizeF(canvas))).toAlignedRect());
    if (extent == QRect(QPoint(), size)) return QRect(QPoint(), size);
    if (extent.width() > DocumentLimits::maxSide || extent.height() > DocumentLimits::maxSide
        || qint64(extent.width()) * extent.height() > DocumentLimits::maxSurfacePixels) return std::nullopt;
    QImage grown(extent.size(), QImage::Format_Grayscale8);
    grown.fill(maskBackground(mask));
    const QPoint offset = -extent.topLeft();
    for (int y = 0; y < size.height(); ++y) std::copy_n(mask.constScanLine(y), size.width(), grown.scanLine(y + offset.y()) + offset.x());
    LayerTransform placed = base;
    placed.size = QSizeF(extent.width() * base.size.width() / size.width(), extent.height() * base.size.height() / size.height());
    const QPointF center = mapping.map(QRectF(extent).center());
    placed.origin = QPointF(center.x() - placed.size.width() / 2, center.y() - placed.size.height() / 2);
    layer.mask = grown;
    layer.maskPlacement = placed;
    return QRect(offset, size);
}

// After a grown mask was painted: it keeps its old pixels and what was painted (`painted`, in the grown grid), and no more.
// Left on its old pixels it goes back to its old place, following its layer again if it did (mac paintSnapshot: a mask is
// placed apart only once it reaches past its pixels).
static void trimGrownMask(Layer &layer, const QRect &sourceRect, const QRect &painted, const std::optional<LayerTransform> &originalPlacement)
{
    if (layer.mask.isNull() || !layer.maskPlacement) return;
    const QRect bounds = (painted.isEmpty() ? sourceRect : sourceRect.united(painted)).intersected(QRect(QPoint(), layer.mask.size()));
    if (bounds.isEmpty() || bounds == QRect(QPoint(), layer.mask.size())) return;
    const LayerTransform grown = *layer.maskPlacement;
    const QTransform mapping = LayerRenderer::pixelToDocument(grown, layer.mask.size());
    if (bounds == sourceRect) {
        layer.mask = layer.mask.copy(bounds);
        layer.maskPlacement = originalPlacement;
        return;
    }
    LayerTransform placed = grown;
    placed.size = QSizeF(bounds.width() * grown.size.width() / layer.mask.width(), bounds.height() * grown.size.height() / layer.mask.height());
    const QPointF center = mapping.map(QRectF(bounds).center());
    placed.origin = QPointF(center.x() - placed.size.width() / 2, center.y() - placed.size.height() / 2);
    layer.mask = layer.mask.copy(bounds);
    layer.maskPlacement = placed;
}

// The bounds of the nonzero pixels of a Grayscale8 image.
static QRect nonzeroBounds(const QImage &gray)
{
    int left = gray.width(), top = gray.height(), right = -1, bottom = -1;
    for (int y = 0; y < gray.height(); ++y) {
        const uchar *row = gray.constScanLine(y);
        for (int x = 0; x < gray.width(); ++x) if (row[x]) { left = std::min(left, x); right = std::max(right, x); top = std::min(top, y); bottom = y; }
    }
    return right < left ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
}

// mac ac4f304 BrushSettings: the Brush's airbrush feather, (1 − hardness)², widens the tip by up to 35% and its dab
// spacing from 2.5% to 16% of the tip, so a 0% stroke fades over a wider, smoother rim.
static double airbrushFeather(bool airbrush, bool antialiased, double hardness)
{
    return airbrush && antialiased ? (1 - hardness) * (1 - hardness) : 0;
}

bool EditorSession::beginBrushStroke(const QPointF &documentPoint, const QColor &color, double diameter,
                                     double hardness, double opacity, bool erasing, const std::optional<QPointF> &cloneSource,
                                     int healMode, quint32 effectSeed)
{
    const Layer *layer = activeLayer();
    const bool paintingMask = maskSelected_;
    // Hidden layers, adjustment layers and several selected layers refuse paint (mac canPaint); an adjustment layer given
    // pixels could no longer be saved.
    if (!canPaint()) return false;
    if (brush_ || !layer || (layer->group && !paintingMask) || (paintingMask && (layer->mask.isNull() || !layer->maskEnabled))
        || !std::isfinite(diameter) || diameter < 1 || diameter > 2000
        || !std::isfinite(hardness) || hardness < 0 || hardness > 1 || opacity <= 0 || opacity > 1) return false;
    const QUuid id = layer->id;
    const int index = indexOf(id);
    if ((cloneSource || healMode >= 0) && paintingMask) return false;
    // The Brush (paint and erase, on pixels or a mask) feathers like an airbrush; Clone, Healing and Blur don't. The
    // Pen and the Pencil are the Brush's too, and have edges of their own (mac 70d61be).
    const BrushKind kind = !cloneSource && healMode < 0 ? brushKind : BrushKind::Airbrush;
    const bool airbrush = !cloneSource && healMode < 0 && kind == BrushKind::Airbrush;
    if (kind != BrushKind::Airbrush) hardness = 1;
    const double feather = airbrushFeather(airbrush, brushAntialiased, hardness);
    const double tipDiameter = diameter * (1 + .35 * feather);
    if (!restartingBrush_) beginEdit(paintingMask ? QStringLiteral("Paint Mask") : cloneSource ? QStringLiteral("Clone Stamp") : healMode == 3 ? QStringLiteral("Blur")
                                                              : healMode >= 0 ? QStringLiteral("Spot Healing")
                                                              : erasing ? QStringLiteral("Erase") : QStringLiteral("Brush Stroke"));
    // What the layer was before this stroke grew or filled it in, to put back if nothing ends up painted.
    BrushState::Restore restore;
    bool blank = false, grown = false, maskGrown = false, sparseBlank = false, deferredGrowth = false;
    QRect maskSourceRect;
    QRect sourceRect;
    if (!paintingMask) {
        Layer &target = document_->layers[index];
        restore = {true, target.image, target.transform, target.mask, target.maskPlacement};
        blank = target.image.isNull();
        if (blank) {
            QSize size(std::max(1, qRound(layer->transform.size.width())), std::max(1, qRound(layer->transform.size.height())));
            sparseBlank = !cloneSource && healMode < 0 && target.transform.rotation == 0 && !target.transform.flipX && !target.transform.flipY;
            if (sparseBlank) {
                const double radius = tipDiameter/2+3;
                const QRect patch = QRectF(documentPoint-QPointF(radius,radius),QSizeF(radius*2,radius*2)).toAlignedRect()
                    .intersected(QRect(QPoint(),document_->canvasSize));
                if (patch.isEmpty()) { endEdit(); return false; }
                if (!target.mask.isNull() && !target.maskPlacement) target.maskPlacement = target.transform;
                size = patch.size(); target.transform.origin = patch.topLeft(); target.transform.size = size;
            }
            if (qint64(size.width()) * size.height() > DocumentLimits::maxSurfacePixels) { endEdit(); return false; }
            target.image = QImage(size, QImage::Format_RGBA8888_Premultiplied);
            target.image.fill(Qt::transparent);
        }
        sourceRect = QRect(QPoint(), target.image.size());
        // A layer shown much smaller than its pixels would grow past four canvases' worth at its own resolution: it isn't
        // grown yet, and only if the stroke reaches past it does the stroke start again on the layer at its displayed
        // size (mac acfc5eb). Painting within it keeps its resolution.
        if (!blank && !sparseBlank && healMode < 0 && !cloneSource && !DeepImage::isDeep(target.image)) {
            const double own = double(target.image.width()) * target.image.height();
            if (target.transform.size.width() * target.transform.size.height() < own * .98) {
                const double canvasArea = double(document_->canvasSize.width()) * document_->canvasSize.height();
                const double budget = std::min(double(DocumentLimits::maxSurfacePixels), std::max(16e6, 4 * canvasArea));
                if (double(ownResolutionCanvasArea(target, document_->canvasSize)) > std::max(budget, own * 2)) deferredGrowth = true;
            }
        }
        // Painting past the layer's edge grows it over the canvas, without moving its pixels (or its mask).
        // Blur softens the layer's own pixels (mac: the sample is the layer, so nothing is painted past it) and so does not grow it.
        if (healMode != 3 && !sparseBlank && !deferredGrowth) {
            if (const auto offset = growLayerOverCanvas(target, document_->canvasSize)) { grown = true; sourceRect.translate(*offset); }
        }
        if (blank) sourceRect = QRect();
    } else {
        Layer &target = document_->layers[index];
        restore = {true, target.image, target.transform, target.mask, target.maskPlacement};
        // The Brush paints a mask anywhere on the canvas, past its layer (mac growsMask: tool == .brush only).
        if (healMode < 0 && !cloneSource) {
            if (const auto old = growMaskOverCanvas(target, document_->canvasSize)) { maskGrown = true; maskSourceRect = *old; }
        } else if (target.mask.size() == QSize(1, 1)) {
            const QSize size = (layer->image.isNull() ? layer->transform.size.toSize() : layer->image.size()).expandedTo(QSize(1, 1));
            const int value = qGray(target.mask.pixel(0, 0)); target.mask = QImage(size, QImage::Format_Grayscale8); target.mask.fill(value);
        }
    }
    const auto abandon = [&] {
        if (restore.valid) { Layer &target = document_->layers[index]; target.image = restore.image; target.transform = restore.transform; target.mask = restore.mask; target.maskPlacement = restore.maskPlacement; }
        endEdit();
        return false;
    };
    Layer &editable = document_->layers[index];
    const LayerTransform placement = paintingMask ? editable.maskPlacement.value_or(editable.transform) : editable.transform;
    const QImage original = paintingMask ? editable.mask.convertToFormat(QImage::Format_Grayscale8)
                                         : editable.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    const auto pixel = documentToPixel(placement, documentPoint, original.size());
    if (!pixel) return abandon();
    const auto clonePixel = cloneSource ? documentToPixel(placement, *cloneSource, original.size()) : std::optional<QPointF>();
    if (cloneSource && !clonePixel) return abandon();
    QImage coverage(original.size(), QImage::Format_Grayscale8); coverage.fill(0);
    // On a mask the brush paints black (hide) or white (reveal), as the palette says; erasing means nothing there.
    const int maskValue = paintingMask ? (qGray(color.rgb()) >= 128 && color.alpha() > 0 ? 255 : 0) : 0;
    brush_ = BrushState{id, *pixel, color, diameter, hardness, opacity, erasing, paintingMask, cloneSource.has_value(),
                        maskValue, clonePixel ? *clonePixel - *pixel : QPointF(),
                        healMode, effectSeed, original, original, coverage, coverage, {}, {}, {}, {}};
    if(!paintingMask&&DeepImage::isDeep(editable.image)){brush_->deepBase=editable.image;editable.image=original;}
    brush_->pressureStroke = !cloneSource && healMode < 0 && kind == BrushKind::Airbrush && (penSize_ || penOpacity_);
    // Anti-alias off is the Airbrush's alone (it paints and erases); a pencil is always hard (mac 1f1d84c).
    brush_->pencil = !brushAntialiased && !cloneSource && healMode < 0 && kind == BrushKind::Airbrush;
    brush_->kind = kind;
    brush_->fromPen = penInput_;
    // The paper's grain is the canvas's: pixel (0, 0) of the layer lies at its origin (mac lays it in the canvas's grid).
    if (kind == BrushKind::Pencil && original.width() > 0 && original.height() > 0)
        brush_->toothShift = -QPointF(placement.origin.x() * original.width() / std::max(1e-9, placement.size.width()),
                                      placement.origin.y() * original.height() / std::max(1e-9, placement.size.height())).toPoint();
    if (brush_->pencil) brush_->hardness = 1;
    brush_->tipDiameter = tipDiameter;
    brush_->spacingFraction = .025 + .135 * feather;
    brush_->pressureSize = penSize_; brush_->pressureOpacity = penOpacity_; brush_->previousPressure = penPressure_;
    brush_->sparseBlank = sparseBlank;
    brush_->deferredGrowth = deferredGrowth;
    brush_->restore = restore; brush_->blank = blank; brush_->grown = grown; brush_->sourceRect = sourceRect;
    brush_->maskGrown = maskGrown; brush_->maskSourceRect = maskSourceRect;
    if (document_->selection) brush_->selectionCoverage = selectionCoverageForPlacement(placement, original.size(), document_->selection);

    // Audit against macOS EditorSession+Brush.swift:
    // Smoothing is enabled only for tool == .brush (which includes Paint and Erase).
    // Clone Stamp, Spot Healing, and Blur/Smear do NOT enable smoothing.
    const bool enablesSmoothing = (!cloneSource.has_value() && healMode < 0);
    brushSmoothingEnabled_ = enablesSmoothing && (brushSmoothing_ > 0.0);
    brushAnchor_ = documentPoint;
    brushPointer_ = documentPoint;

    continueBrushStrokeInternal(documentPoint);
    return true;
}

void EditorSession::restartBrushAtDisplayedSize(const QPointF &documentPoint)
{
    BrushState old = std::move(*brush_);
    brush_.reset();
    QVector<QPointF> inputs = old.inputs;
    inputs.push_back(documentPoint);
    const int index = indexOf(old.layerId);
    if (index < 0 || inputs.isEmpty()) { endEdit(); return; }
    // The layer as it was before the stroke, resampled to the size it's shown at; one undo brings the original back.
    Layer &layer = document_->layers[index];
    layer.image = old.restore.image; layer.transform = old.restore.transform; layer.mask = old.restore.mask; layer.maskPlacement = old.restore.maskPlacement;
    const QSize displayed(std::max(1, qRound(layer.transform.size.width())), std::max(1, qRound(layer.transform.size.height())));
    layer.image = DeepImage::canonical(layer.image).scaled(displayed, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    restartingBrush_ = true;
    const bool started = beginBrushStroke(inputs.first(), old.color, old.diameter, old.hardness, old.opacity, old.erasing);
    if (started && brush_) {
        brush_->restore = old.restore;
        for (int i = 1; i < inputs.size(); ++i) continueBrushStrokeInternal(inputs.at(i));
    }
    restartingBrush_ = false;
}

void EditorSession::setCloneSource(const QPointF &documentPoint)
{
    if (!std::isfinite(documentPoint.x()) || !std::isfinite(documentPoint.y())) return;
    cloneSource_ = documentPoint; cloneOffset_.reset();
}

bool EditorSession::beginCloneStroke(const QPointF &documentPoint, double diameter, double hardness, double opacity,
                                     bool aligned, bool sampleAllLayers)
{
    if (!cloneSource_) return false;
    const QPointF offset = aligned ? cloneOffset_.value_or(*cloneSource_ - documentPoint) : *cloneSource_ - documentPoint;
    if(aligned)cloneOffset_=offset;
    if(!beginBrushStroke(documentPoint,Qt::transparent,diameter,hardness,opacity,false,documentPoint+offset))return false;
    if(sampleAllLayers&&brush_&&document_){const Layer *layer=activeLayer();const QImage composite=DeepImage::dithered(LayerRenderer::flattened(*document_));QImage sample(brush_->original.size(),QImage::Format_RGBA8888_Premultiplied);sample.fill(Qt::transparent);QTransform map;map.translate(layer->transform.center().x(),layer->transform.center().y());map.rotate(layer->transform.rotation);map.scale((layer->transform.flipX?-1:1)*layer->transform.size.width()/sample.width(),(layer->transform.flipY?-1:1)*layer->transform.size.height()/sample.height());map.translate(-sample.width()/2.0,-sample.height()/2.0);for(int y=0;y<sample.height();++y){uchar *out=sample.scanLine(y);for(int x=0;x<sample.width();++x){const QPointF point=map.map(QPointF(x+.5,y+.5));const int sx=qFloor(point.x()),sy=qFloor(point.y());if(QRect(QPoint(),composite.size()).contains(sx,sy)){const uchar *source=composite.constScanLine(sy)+sx*4;std::copy_n(source,4,out+x*4);}}}brush_->cloneSample=sample;brush_->coverage.fill(0);brush_->settledCoverage.fill(0);brush_->samples.clear();brush_->tailBounds={};brush_->dirtyPixels={};document_->layers[indexOf(brush_->layerId)].image=brush_->original;continueBrushStroke(documentPoint);}
    return true;
}

bool EditorSession::beginHealingStroke(const QPointF &documentPoint, double diameter, double hardness,
                                       double opacity, int mode, quint32 seed)
{
    if (mode < 0 || mode > 2) return false;
    return beginBrushStroke(documentPoint, Qt::transparent, diameter, hardness, opacity, false, std::nullopt, mode, seed);
}

bool EditorSession::beginBlurStroke(const QPointF &documentPoint, double diameter, double hardness, double opacity, double radius)
{
    if (!std::isfinite(radius)) return false;
    if (!beginBrushStroke(documentPoint, Qt::transparent, diameter, hardness, opacity, false, std::nullopt, 3, 0)) return false;
    brush_->blurRadius = std::clamp(radius, .5, 50.0);
    updateBlurStroke(nonzeroBounds(brush_->coverage));
    return true;
}

bool EditorSession::beginWarpStroke(const QPointF &documentPoint, int mode, double diameter, double hardness, double strength)
{
    const Layer *layer = activeLayer();
    if (!canPaint()) return false;
    if (brush_ || warp_ || mode < 0 || mode > 1 || maskSelected_ || !layer || layer->group || layer->image.isNull()
        || diameter < 2 || diameter > 2000 || hardness < 0 || hardness > 1 || strength <= 0 || strength > 1) return false;
    if (!documentToPixel(*layer, documentPoint, layer->image.size())) return false;
    beginEdit(mode == 0 ? QStringLiteral("Liquify") : QStringLiteral("Smudge"));
    // Grown over the canvas first, so the stroke can push pixels past the layer's edge; trimmed back when it ends.
    Layer &target = document_->layers[indexOf(layer->id)];
    const BrushState::Restore restore{true, target.image, target.transform, target.mask, target.maskPlacement};
    const std::optional<QPoint> offset = growLayerOverCanvas(target, document_->canvasSize);
    const auto pixel = documentToPixel(target, documentPoint, target.image.size());
    if (!pixel) { target.image = restore.image; target.transform = restore.transform; target.mask = restore.mask; endEdit(); return false; }
    QImage original = target.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    QImage coverage(original.size(), QImage::Format_Grayscale8); coverage.fill(0);
    warp_ = WarpState{layer->id, mode, diameter, std::min(.98, hardness), strength, *pixel, original, original, coverage, {}};
    if(DeepImage::isDeep(target.image)){warp_->deepBase=target.image;warp_->deepWorking=target.image.convertToFormat(QImage::Format_RGBA32FPx4_Premultiplied);}
    warp_->restore = restore; warp_->grown = offset.has_value();
    warp_->sourceRect = QRect(offset.value_or(QPoint()), restore.image.size());
    if (mode == 1) {
        const double scale = std::max(1e-9, (layer->transform.size.width() / original.width() + layer->transform.size.height() / original.height()) / 2.0);
        const int radius = std::max(1, qCeil(diameter / scale / 2)); const int side = radius * 2 + 1;
        if(!warp_->deepBase.isNull())warp_->deepCarried.fill(0,qsizetype(side)*side*4);
        warp_->carried.fill(0, qint64(side) * side * 4); const int cx = qRound(pixel->x()), cy = qRound(pixel->y());
        for (int dy = -radius; dy <= radius; ++dy) for (int dx = -radius; dx <= radius; ++dx) {
            const int x = cx + dx, y = cy + dy; if (!QRect(QPoint(), original.size()).contains(x, y)) continue;
            const uchar *source = original.constScanLine(y) + x * 4; const qint64 target = (qint64(dy + radius) * side + dx + radius) * 4;
            for (int c = 0; c < 4; ++c) warp_->carried[target + c] = char(source[c]);
            if(!warp_->deepCarried.isEmpty()){const auto *p=reinterpret_cast<const float *>(warp_->deepWorking.constScanLine(y))+x*4;for(int c=0;c<4;++c)warp_->deepCarried[target+c]=p[c];}
        }
    }
    return true;
}

// One dab of the tip. Hard tips keep their anti-aliased silhouette (the strongest edge wins), soft tips pile up
// like paint (a screen of the dabs), so a stroke builds up along its length while keeping its feathered rim
// (mac BrushStroke.dab: .lighten for hardness 1, .screen below).
static void stampBrushCoverage(QImage &coverage, const QPointF &center, double radius, double hardness, bool pencil = false)
{
    // A hard dab is the anti-aliased circle Core Graphics fills (mac BrushStroke fillEllipse): each pixel covered by how
    // far its center is inside the edge, across one pixel. With Anti-alias off (a pencil) a pixel whose center the tip
    // reaches is painted fully and any other not at all (mac 1f1d84c), which the lookup below gives at hardness 1.
    if (hardness >= 1 && !pencil) {
        const int left = std::max(0, qFloor(center.x() - radius - 1)), right = std::min(coverage.width() - 1, qCeil(center.x() + radius + 1));
        const int top = std::max(0, qFloor(center.y() - radius - 1)), bottom = std::min(coverage.height() - 1, qCeil(center.y() + radius + 1));
        if (left > right || top > bottom) return;
        uchar *pixels = coverage.bits();
        const qsizetype stride = coverage.bytesPerLine();
        // Inside the rim the pixel is covered fully and outside it not at all: only the one-pixel band takes a root.
        const double inner = radius > .5 ? (radius - .5) * (radius - .5) : 0, outer = (radius + .5) * (radius + .5);
        #pragma omp parallel for schedule(static) if(qint64(right - left + 1) * (bottom - top + 1) > 65536)
        for (int y = top; y <= bottom; ++y) { uchar *row = pixels + y * stride; for (int x = left; x <= right; ++x) {
            const double dx = x + .5 - center.x(), dy = y + .5 - center.y(), squared = dx * dx + dy * dy;
            if (squared >= outer) continue;
            const int value = squared <= inner && radius > .5 ? 255 : qRound(std::clamp(radius + .5 - std::sqrt(squared), 0.0, 1.0) * 255);
            if (value > row[x]) row[x] = uchar(value);
        } }
        return;
    }
    constexpr int lookupSize = 4096;
    struct FalloffLookup { double radius = -1, hardness = -1; std::array<uchar, lookupSize + 1> values{}; };
    static thread_local FalloffLookup lookup;
    if (lookup.radius != radius || lookup.hardness != hardness) {
        lookup.radius = radius; lookup.hardness = hardness;
        const double edge = std::exp(-2.5), normalization = 1 - edge;
        for (int i = 0; i <= lookupSize; ++i) {
            const double distance = std::sqrt(double(i) / lookupSize);
            double strength = 1;
            if (distance >= 1) strength = 0;
            else if (hardness < 1 && distance > hardness) {
                const double u = (distance - hardness) / (1 - hardness);
                strength = (std::exp(-2.5 * u * u) - edge) / normalization;
            }
            lookup.values[size_t(i)] = uchar(std::clamp(qRound(strength * 255), 0, 255));
        }
    }
    const int left = std::max(0, qFloor(center.x() - radius)), right = std::min(coverage.width() - 1, qCeil(center.x() + radius));
    const int top = std::max(0, qFloor(center.y() - radius)), bottom = std::min(coverage.height() - 1, qCeil(center.y() + radius));
    if (left > right || top > bottom) return;
    const double lookupScale = lookupSize / (radius * radius);
    const bool accumulate = hardness < 1;
    // A large dab's rows run on all cores (each is its own); the coverage is made writable here, on one thread.
    uchar *pixels = coverage.bits();
    const qsizetype stride = coverage.bytesPerLine();
    const FalloffLookup &values = lookup;
    #pragma omp parallel for schedule(static) if(qint64(right - left + 1) * (bottom - top + 1) > 65536)
    for (int y = top; y <= bottom; ++y) { uchar *row = pixels + y * stride; for (int x = left; x <= right; ++x) {
        const double dx = x + .5 - center.x(), dy = y + .5 - center.y();
        const int sample = int((dx * dx + dy * dy) * lookupScale);
        if (sample >= lookupSize) continue;
        const int value = values.values[size_t(std::max(0, sample))];
        if (accumulate) { const int old = row[x]; row[x] = uchar(old + value - (old * value + 127) / 255); }
        else row[x] = std::max(row[x], uchar(value));
    } }
}

// Dabs laid evenly along a straight run, the leftover distance carried into the next run so the spacing holds across
// the pieces of a curve: how much paint piles up depends on how far the brush travelled, not on how many mouse events
// described the way (mac BrushStroke.walk).
static QVector<QPointF> dabsAlong(const QPointF &from, const QPointF &to, double spacing, double &distanceToNext)
{
    QVector<QPointF> dabs;
    const double length = QLineF(from, to).length();
    if (length <= 0) return dabs;
    double distance = distanceToNext;
    while (distance <= length) { dabs.push_back(from + (to - from) * (distance / length)); distance += spacing; }
    distanceToNext = distance - length;
    return dabs;
}

// A soft tip's dab spacing as a share of its diameter (mac BrushSettings.dabSpacing), at least a quarter pixel.
static double softDabSpacing(double radius, double fraction) { return std::max(0.25, radius * 2 * fraction); }


// A run of the stroke on the settled coverage and (when given) the coverage that also shows the provisional tail.
static void stampCoverageLine(QImage &coverage, const QPointF &from, const QPointF &to, double radius, double hardness,
                              double spacing = 0, double *carry = nullptr, QImage *twin = nullptr, bool pencil = false)
{
    if (hardness < 1 && carry) {
        for (const QPointF &dab : dabsAlong(from, to, spacing, *carry)) {
            stampBrushCoverage(coverage, dab, radius, hardness);
            if (twin) stampBrushCoverage(*twin, dab, radius, hardness);
        }
        return;
    }
    const double length = QLineF(from, to).length();
    const int steps = std::max(1, qCeil(length / std::max(1.0, radius * .12)));
    for (int step = 0; step <= steps; ++step) {
        const QPointF point = from + (to - from) * (double(step) / steps);
        stampBrushCoverage(coverage, point, radius, hardness, pencil);
        if (twin) stampBrushCoverage(*twin, point, radius, hardness, pencil);
    }
}

static QVector<QPointF> smoothBrushCurve(const QPointF &before, const QPointF &start,
                                         const QPointF &end, const QPointF &after)
{
    const auto knot = [](double t, const QPointF &a, const QPointF &b) { return t + std::max(.0001, std::sqrt(QLineF(a, b).length())); };
    const double t0 = 0, t1 = knot(t0, before, start), t2 = knot(t1, start, end), t3 = knot(t2, end, after);
    const auto mix = [](const QPointF &a, const QPointF &b, double ta, double tb, double t) { return a * ((tb - t) / (tb - ta)) + b * ((t - ta) / (tb - ta)); };
    const auto point = [&](double u) {
        if (u <= 0) return start;
        if (u >= 1) return end;
        const double t = t1 + (t2 - t1) * u;
        const QPointF a = mix(before, start, t0, t1, t), b = mix(start, end, t1, t2, t), c = mix(end, after, t2, t3, t);
        return mix(mix(a, b, t0, t2, t), mix(b, c, t1, t3, t), t1, t2, t);
    };
    QVector<QPointF> result{start};
    const auto subdivide = [&](auto &&self, const QPointF &a, const QPointF &b, double lo, double hi, int depth) -> void {
        const QPointF delta = b - a; const double lengthSquared = QPointF::dotProduct(delta, delta);
        const auto error = [&](const QPointF &p) { const double u = lengthSquared > 0 ? std::clamp(QPointF::dotProduct(p - a, delta) / lengthSquared, 0.0, 1.0) : 0; return QLineF(p, a + delta * u).length(); };
        const double mid = (lo + hi) / 2; const QPointF center = point(mid);
        const double deviation = std::max({error(center), error(point((lo + mid) / 2)), error(point((mid + hi) / 2))});
        if (deviation <= .2 || depth >= 10) { result.push_back(b); return; }
        self(self, a, center, lo, mid, depth + 1); self(self, center, b, mid, hi, depth + 1);
    };
    subdivide(subdivide, start, end, 0, 1, 0);
    return result;
}

static QRect brushPathBounds(const QPointF &from, const QPointF &to, double radius, const QSize &size)
{
    const double reach = radius + 1;
    return QRect(QPoint(qFloor(std::min(from.x(), to.x()) - reach), qFloor(std::min(from.y(), to.y()) - reach)),
                 QPoint(qCeil(std::max(from.x(), to.x()) + reach), qCeil(std::max(from.y(), to.y()) + reach)))
        .intersected(QRect(QPoint(), size));
}

static void restoreCoverage(QImage &destination, const QImage &settled, const QRect &rect)
{
    if (rect.isEmpty()) return;
    for (int y = rect.top(); y <= rect.bottom(); ++y)
        std::copy_n(settled.constScanLine(y) + rect.left(), rect.width(), destination.scanLine(y) + rect.left());
}

// The chords of the centripetal curve from `start` to `end`, each with where it begins and ends along it, 0 to 1
// (mac BrushStroke.curvePieces; smoothBrushCurve without the places).
static void brushCurvePieces(const QPointF &before, const QPointF &start, const QPointF &end, const QPointF &after,
                             const std::function<void(const QPointF &, const QPointF &, double, double)> &piece)
{
    const auto knot = [](double t, const QPointF &a, const QPointF &b) { return t + std::max(.0001, std::sqrt(QLineF(a, b).length())); };
    const double t0 = 0, t1 = knot(t0, before, start), t2 = knot(t1, start, end), t3 = knot(t2, end, after);
    const auto mix = [](const QPointF &a, const QPointF &b, double ta, double tb, double t) { return a * ((tb - t) / (tb - ta)) + b * ((t - ta) / (tb - ta)); };
    const auto point = [&](double u) {
        if (u <= 0) return start;
        if (u >= 1) return end;
        const double t = t1 + (t2 - t1) * u;
        const QPointF a = mix(before, start, t0, t1, t), b = mix(start, end, t1, t2, t), c = mix(end, after, t2, t3, t);
        return mix(mix(a, b, t0, t2, t), mix(b, c, t1, t3, t), t1, t2, t);
    };
    const auto subdivide = [&](auto &&self, const QPointF &a, const QPointF &b, double lo, double hi, int depth) -> void {
        const QPointF delta = b - a; const double lengthSquared = QPointF::dotProduct(delta, delta);
        const auto error = [&](const QPointF &p) { const double u = lengthSquared > 0 ? std::clamp(QPointF::dotProduct(p - a, delta) / lengthSquared, 0.0, 1.0) : 0; return QLineF(p, a + delta * u).length(); };
        const double mid = (lo + hi) / 2; const QPointF center = point(mid);
        const double deviation = std::max({error(center), error(point((lo + mid) / 2)), error(point((mid + hi) / 2))});
        if (deviation <= .2 || depth >= 10) { piece(a, b, lo, hi); return; }
        self(self, a, center, lo, mid, depth + 1); self(self, center, b, mid, hi, depth + 1);
    };
    subdivide(subdivide, start, end, 0, 1, 0);
}

static double penSmoothstep(double x) { const double t = std::clamp(x, 0.0, 1.0); return t * t * (3 - 2 * t); }

// A hard round tip laid from `from` to `to`, its radius going from r0 to r1 (in pixels), the strongest edge winning, on
// `coverage` and, when given, `twin`.
static QRect stampTaperedLine(QImage &coverage, QImage *twin, const QPointF &from, const QPointF &to, double r0, double r1)
{
    const double length = QLineF(from, to).length();
    const int steps = std::max(1, qCeil(length / std::max(.35, std::min(r0, r1) * .12)));
    QRect bounds;
    for (int step = 0; step <= steps; ++step) {
        const double t = double(step) / steps;
        const QPointF point = from + (to - from) * t;
        const double radius = std::max(.5, r0 + (r1 - r0) * t);
        stampBrushCoverage(coverage, point, radius, 1);
        if (twin) stampBrushCoverage(*twin, point, radius, 1);
        bounds |= brushPathBounds(point, point, radius, coverage.size());
    }
    return bounds;
}

// The Pen's provisional and settled pieces, with their widths, tapered once the stroke's length is known (mac
// BrushStroke.penSegment / penTaper). Lengths are in the layer's pixels, the Mac's in points: `pixelScale` converts.
QRect EditorSession::layPenPieces(const QVector<BrushState::PenPiece> &settled, const QVector<BrushState::PenPiece> &tail,
                                  std::optional<double> total)
{
    BrushState &b = *brush_;
    const double scale = b.pixelScale, diameter = b.diameter;
    const bool tapers = !b.fromPen;
    const double endTaper = std::min(160.0, std::max(14.0, diameter * 6)) / scale, startTaper = endTaper * .4;
    const auto taper = [&](double arc, std::optional<double> length) {
        const double start = std::min(startTaper, length.value_or(b.penTravel) * .3);
        double factor = 1;
        if (start > 0) factor *= .25 + .75 * penSmoothstep(arc / start);
        if (length) {
            const double end = std::min(endTaper, *length * .45);
            if (end > 0) factor *= .06 + .94 * std::pow(penSmoothstep((*length - arc) / end), .8);
        }
        return factor;
    };
    const double radius = b.tipDiameter / 2 / scale;
    const auto widthScale = [&](double width) { return std::max(width, std::min(1.0, .5 / diameter)); };
    const auto lay = [&](const BrushState::PenPiece &piece, std::optional<double> length, bool keep) {
        double w0 = piece.w0, w1 = piece.w1;
        if (tapers) { w0 *= taper(piece.arc0, length); w1 *= taper(piece.arc1, length); }
        return keep ? stampTaperedLine(b.settledCoverage, &b.coverage, piece.a, piece.b, radius * widthScale(w0), radius * widthScale(w1))
                    : stampTaperedLine(b.coverage, nullptr, piece.a, piece.b, radius * widthScale(w0), radius * widthScale(w1));
    };
    QRect dirty = b.tailBounds;
    restoreCoverage(b.coverage, b.settledCoverage, b.tailBounds);
    b.tailBounds = {};
    for (const auto &piece : settled) dirty |= lay(piece, total, true);
    for (const auto &piece : tail) b.tailBounds |= lay(piece, total ? total : std::optional<double>(tapers ? std::optional<double>(b.penTravel) : std::nullopt), false);
    return dirty | b.tailBounds;
}

// The Pencil's graphite: each segment lays density along it by the distance travelled, divided by the tip's width, with
// a solid tip and a narrow soft rim (mac MetalBrushCoverage pencilDensity / pencilProfile, 2684023's firm broad edge); a
// click lays a pass's worth where the lead touched. The coverage shown is 1 − e^−density through the paper's grain.
QRect EditorSession::layPencil(const QVector<QLineF> &settled, const QVector<QLineF> &tail)
{
    BrushState &b = *brush_;
    const double scale = b.pixelScale;
    // A pen's press sets how much graphite goes down, and a little of the width; a mouse's is a full press (mac
    // BrushSettings.dynamics for the Pencil).
    const double press = b.fromPen ? penPressure_ : 1;
    const double strength = b.fromPen ? .15 + 1.6 * std::pow(press, 1.5) : 1;
    const double radiusDocument = b.tipDiameter / 2 * (b.fromPen ? .7 + .3 * press : 1);
    const double radius = std::max(.5, radiusDocument / scale);
    const double edge = std::max(.8 * scale, std::min(.35 * radiusDocument, 2.5 + .08 * radiusDocument)) / scale;
    const QSize size = b.coverage.size();
    constexpr int tile = 128;
    const auto profile = [&](double distanceSquared) { return std::clamp((radius - std::sqrt(distanceSquared)) / edge, 0.0, 1.0); };
    // Density laid by one segment, into `add(x, y, amount)`.
    const auto laySegment = [&](const QLineF &line, const std::function<void(int, int, float)> &add) {
        const QRect area = brushPathBounds(line.p1(), line.p2(), radius + 1, size);
        if (area.isEmpty()) return area;
        const double length = line.length();
        if (length < 1e-6) {
            for (int y = area.top(); y <= area.bottom(); ++y) for (int x = area.left(); x <= area.right(); ++x) {
                const double dx = x + .5 - line.x1(), dy = y + .5 - line.y1(), value = 1.25 * strength * profile(dx * dx + dy * dy);
                if (value > 0) add(x, y, float(value));
            }
            return area;
        }
        // Integrated along the segment with the Mac's four-point Gauss–Legendre rule on each side of the projection.
        const QPointF direction = (line.p2() - line.p1()) / length;
        static constexpr double nodes[4] = {0.1834346425, 0.5255324099, 0.7966664774, 0.9602898565};
        static constexpr double weights[4] = {0.3626837834, 0.3137066459, 0.2223810345, 0.1012285363};
        for (int y = area.top(); y <= area.bottom(); ++y) for (int x = area.left(); x <= area.right(); ++x) {
            const QPointF p(x + .5, y + .5);
            const double projection = QPointF::dotProduct(p - line.p1(), direction);
            const QPointF perpendicular = p - line.p1() - direction * projection;
            const double perpendicularSquared = QPointF::dotProduct(perpendicular, perpendicular);
            if (perpendicularSquared >= radius * radius) continue;
            const double reach = std::sqrt(radius * radius - perpendicularSquared);
            const double lo = std::max(0.0, projection - reach), hi = std::min(length, projection + reach);
            if (hi <= lo) continue;
            const double midpoint = (lo + hi) / 2, halfLength = (hi - lo) / 2;
            double integral = 0;
            for (int i = 0; i < 4; ++i) for (int side = -1; side <= 1; side += 2) {
                const double a = midpoint + side * halfLength * nodes[i] - projection;
                integral += weights[i] * profile(perpendicularSquared + a * a) / (2 * radius);
            }
            const double value = 1.25 * strength * integral * halfLength;
            if (value > 0) add(x, y, float(value));
        }
        return area;
    };
    const auto settledAt = [&](int x, int y) -> float {
        const auto found = b.pencilDensity.constFind((qint64(y / tile) << 32) | (x / tile));
        return found == b.pencilDensity.constEnd() ? 0.f : found->at((y % tile) * tile + x % tile);
    };
    // Shows `density` over `area` through the grain: into `target` (and `twin`).
    const auto show = [&](const QRect &area, const std::function<float(int, int)> &density, QImage &target, QImage *twin) {
        if (area.isEmpty()) return;
        std::vector<uint8_t> laid(size_t(area.width()) * area.height()), tooth(laid.size()), shown(laid.size());
        for (int y = area.top(); y <= area.bottom(); ++y) for (int x = area.left(); x <= area.right(); ++x)
            laid[size_t(y - area.top()) * area.width() + x - area.left()] = uint8_t(qRound(255 * (1 - std::exp(-std::min(20.f, density(x, y))))));
        pencil_tooth(tooth.data(), area.width(), area.height(), area.left() - b.toothShift.x(), area.top() - b.toothShift.y());
        pencil_through_tooth(laid.data(), size_t(area.width()), tooth.data(), shown.data(), size_t(area.width()), area.width(), area.height());
        for (int y = area.top(); y <= area.bottom(); ++y) {
            const uint8_t *row = shown.data() + size_t(y - area.top()) * area.width();
            std::copy_n(row, area.width(), target.scanLine(y) + area.left());
            if (twin) std::copy_n(row, area.width(), twin->scanLine(y) + area.left());
        }
    };
    QRect dirty = b.tailBounds;
    restoreCoverage(b.coverage, b.settledCoverage, b.tailBounds);
    b.tailBounds = {};
    QRect settledArea;
    for (const QLineF &line : settled) settledArea |= laySegment(line, [&](int x, int y, float amount) {
        QVector<float> &cells = b.pencilDensity[(qint64(y / tile) << 32) | (x / tile)];
        if (cells.isEmpty()) cells.fill(0.f, tile * tile);
        float &cell = cells[(y % tile) * tile + x % tile];
        cell = std::min(20.f, cell + amount);
    });
    show(settledArea, settledAt, b.settledCoverage, &b.coverage);
    dirty |= settledArea;
    QRect tailArea;
    for (const QLineF &line : tail) tailArea |= brushPathBounds(line.p1(), line.p2(), radius + 1, size);
    if (!tailArea.isEmpty()) {
        std::vector<float> extra(size_t(tailArea.width()) * tailArea.height(), 0.f);
        for (const QLineF &line : tail) laySegment(line, [&](int x, int y, float amount) { extra[size_t(y - tailArea.top()) * tailArea.width() + x - tailArea.left()] += amount; });
        show(tailArea, [&](int x, int y) { return settledAt(x, y) + extra[size_t(y - tailArea.top()) * tailArea.width() + x - tailArea.left()]; }, b.coverage, nullptr);
        b.tailBounds = tailArea;
    }
    return dirty | tailArea;
}

// A new sample for the Pen or the Pencil (mac BrushStroke.advanceContinuous / advancePen): the dirty pixels.
QRect EditorSession::advanceShapedBrush(const QPointF &pixel)
{
    BrushState &b = *brush_;
    if (b.shapedFlushed) return {};
    const double scale = b.pixelScale;
    if (b.kind == BrushKind::Pencil) {
        // Small wiggles in place lay nothing: graphite goes down for every bit of travel (2684023).
        if (!b.samples.isEmpty() && QLineF(b.samples.constLast(), pixel).length() * scale < std::max(1.0, b.diameter * .06)) return {};
        if (!b.samples.isEmpty() && b.samples.constLast() == pixel) return {};
        b.samples.push_back(pixel);
        if (b.samples.size() > 4) b.samples.removeFirst();
        const int n = b.samples.size();
        QVector<QLineF> settled;
        if (n == 1) {
            // The touch-down stays provisional: laid under a line going on from it, it would darken the start.
            b.pencilTouchDown = pixel;
            return layPencil({}, {QLineF(pixel, pixel)});
        }
        b.pencilTouchDown.reset();
        if (n >= 3) brushCurvePieces(b.samples.at(std::max(0, n - 4)), b.samples.at(n - 3), b.samples.at(n - 2), pixel,
                                     [&](const QPointF &a, const QPointF &c, double, double) { settled.push_back(QLineF(a, c)); });
        return layPencil(settled, {QLineF(b.samples.at(n - 2), pixel)});
    }
    // The Pen: its width at this sample, a pen's pressure or, with a mouse, thinner as it moves faster, eased.
    if (!b.penSamples.isEmpty() && b.penSamples.constLast() == pixel) return {};
    const double step = b.penLast ? QLineF(*b.penLast, pixel).length() : 0;
    const bool first = !b.penLast;
    b.penLast = pixel;
    b.penTravel += step;
    double width;
    if (b.fromPen) width = .12 + .88 * std::pow(penPressure_, 1.3);
    else {
        const double x = step * scale / std::max(b.diameter, 2.0);
        const double target = 1 - .45 * penSmoothstep((x - .6) / (5 - .6));
        b.penEase += (target - b.penEase) * (first ? 1 : .3);
        width = b.penEase;
    }
    b.penSamples.push_back(pixel); b.penWidths.push_back(width); b.penArcs.push_back(b.penTravel);
    if (b.penSamples.size() > 4) { b.penSamples.removeFirst(); b.penWidths.removeFirst(); b.penArcs.removeFirst(); }
    const int n = b.penSamples.size();
    using Piece = BrushState::PenPiece;
    const auto curve = [&](int from, int to, int before, int after) {
        QVector<Piece> pieces;
        brushCurvePieces(b.penSamples.at(before), b.penSamples.at(from), b.penSamples.at(to), b.penSamples.at(after),
                         [&](const QPointF &a, const QPointF &c, double lo, double hi) {
            const auto mixed = [](double p, double q, double u) { return p + (q - p) * u; };
            pieces.push_back({a, c, mixed(b.penWidths.at(from), b.penWidths.at(to), lo), mixed(b.penWidths.at(from), b.penWidths.at(to), hi),
                              mixed(b.penArcs.at(from), b.penArcs.at(to), lo), mixed(b.penArcs.at(from), b.penArcs.at(to), hi)});
        });
        return pieces;
    };
    QVector<Piece> fresh;
    if (n == 1) fresh = {{pixel, pixel, width, width, b.penTravel, b.penTravel}};
    else if (n >= 3) fresh = curve(n - 3, n - 2, std::max(0, n - 4), n - 1);
    const QVector<Piece> newest = n >= 2 ? QVector<Piece>{{b.penSamples.at(n - 2), pixel, b.penWidths.at(n - 2), width, b.penArcs.at(n - 2), b.penTravel}} : QVector<Piece>{};
    if (b.fromPen) return layPenPieces(fresh, newest, std::nullopt);
    // With a mouse, the last stretch and the start of a short stroke stay provisional, drawn tapering to the pointer as
    // the stroke would end if let go here, so letting go changes nothing (c045cf4).
    b.penPending += fresh;
    QVector<Piece> settled;
    const double endTaper = std::min(160.0, std::max(14.0, b.diameter * 6)) / scale, startTaper = endTaper * .4;
    if (b.penTravel >= startTaper + endTaper) {
        while (!b.penPending.isEmpty() && b.penPending.constFirst().arc1 < b.penTravel - endTaper) settled.push_back(b.penPending.takeFirst());
    }
    // The settled pieces keep the start's taper (it is known by now) and no end.
    QRect dirty = layPenPieces(settled, {}, std::nullopt);
    return dirty | layPenPieces({}, b.penPending + newest, b.penTravel);
}

// The end of a Pen or Pencil stroke: the last piece of its curve settled, and the Pen's tapers now its length is known.
QRect EditorSession::flushShapedBrush()
{
    BrushState &b = *brush_;
    b.shapedFlushed = true;
    if (b.kind == BrushKind::Pencil) {
        if (b.pencilTouchDown) { const QPointF dot = *b.pencilTouchDown; b.pencilTouchDown.reset(); return layPencil({QLineF(dot, dot)}, {}); }
        const int n = b.samples.size();
        if (n < 2) return layPencil({}, {});
        QVector<QLineF> settled;
        brushCurvePieces(b.samples.at(std::max(0, n - 3)), b.samples.at(n - 2), b.samples.at(n - 1), b.samples.at(n - 1),
                         [&](const QPointF &a, const QPointF &c, double, double) { settled.push_back(QLineF(a, c)); });
        return layPencil(settled, {});
    }
    const int n = b.penSamples.size();
    QVector<BrushState::PenPiece> last;
    if (n >= 2) brushCurvePieces(b.penSamples.at(std::max(0, n - 3)), b.penSamples.at(n - 2), b.penSamples.at(n - 1), b.penSamples.at(n - 1),
                                 [&](const QPointF &a, const QPointF &c, double lo, double hi) {
        const auto mixed = [](double p, double q, double u) { return p + (q - p) * u; };
        last.push_back({a, c, mixed(b.penWidths.at(n - 2), b.penWidths.at(n - 1), lo), mixed(b.penWidths.at(n - 2), b.penWidths.at(n - 1), hi),
                        mixed(b.penArcs.at(n - 2), b.penArcs.at(n - 1), lo), mixed(b.penArcs.at(n - 2), b.penArcs.at(n - 1), hi)});
    });
    if (b.fromPen) return layPenPieces(last, {}, std::nullopt);
    const QVector<BrushState::PenPiece> settled = b.penPending + last;
    b.penPending.clear();
    return layPenPieces(settled, {}, b.penTravel);
}

std::optional<QPointF> EditorSession::smoothedBrushPoint(const QPointF &point)
{
    if (!brushSmoothingEnabled_ || brushSmoothing_ <= 0.0 || !brushAnchor_) {
        return point;
    }
    const double radius = brushSmoothing_ / std::max(0.01, viewportZoom_);
    const QPointF delta = point - *brushAnchor_;
    const double distance = std::hypot(delta.x(), delta.y());
    if (distance <= radius) {
        return std::nullopt;
    }
    const double step = (distance - radius) / distance;
    const QPointF moved = *brushAnchor_ + delta * step;
    brushAnchor_ = moved;
    return moved;
}

void EditorSession::continueBrushStroke(const QPointF &documentPoint)
{
    if (warp_) {
        continueBrushStrokeInternal(documentPoint);
        return;
    }
    if (!brush_ || !document_) return;

    brushPointer_ = documentPoint;
    if (brushSmoothingEnabled_) {
        const auto painted = smoothedBrushPoint(documentPoint);
        if (!painted) {
            return;
        }
        continueBrushStrokeInternal(*painted);
    } else {
        brushAnchor_ = documentPoint;
        continueBrushStrokeInternal(documentPoint);
    }
}

void EditorSession::updateBlurStroke(const QRect &dirty)
{
    if (!brush_ || !document_ || brush_->healMode != 3 || dirty.isEmpty()) return;
    const int index = indexOf(brush_->layerId);
    if (index < 0) return;
    Layer &layer = document_->layers[index];
    const QImage original = brush_->deepBase.isNull() ? brush_->original : brush_->deepBase;
    const QRect affected = dirty.intersected(original.rect());
    const double scale = std::max(1e-9, (layer.transform.size.width() / original.width()
                                      + layer.transform.size.height() / original.height()) / 2);
    const double sigma = brush_->blurRadius / scale;
    const int margin = qCeil(3 * sigma) + 2;
    const QRect region = affected.adjusted(-margin, -margin, margin, margin).intersected(original.rect());
    const qint64 budget = std::max<qint64>(4 * qint64(document_->canvasSize.width()) * document_->canvasSize.height(), 4000000);
    const double shrink = std::max(1.0, std::sqrt(double(qint64(region.width()) * region.height()) / budget));
    QImage piece = original.copy(region);
    if (shrink > 1)
        piece = piece.scaled(std::max(1, qRound(region.width()/shrink)), std::max(1, qRound(region.height()/shrink)),
                             Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage soft = DeepImage::isDeep(original) ? DeepImage::gaussianBlur(piece, sigma/shrink)
                                              : RasterOperations::gaussianBlur(piece, sigma/shrink);
    if (shrink > 1) soft = soft.scaled(region.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const bool deep = DeepImage::isDeep(original);
    const auto format = deep ? QImage::Format_RGBA32FPx4_Premultiplied : QImage::Format_RGBA8888_Premultiplied;
    const QImage base = original.convertToFormat(format);
    soft = soft.convertToFormat(format);
    // Written in place when the layer is already in the working format (the usual case): converting it, or comparing
    // all of it with the original, on every pointer move would cost far more than the dab on a large picture.
    const bool inPlace = layer.image.format() == format && original.format() == format && layer.image.size() == original.size();
    QImage converted = inPlace ? QImage() : (deep && !DeepImage::isDeep(layer.image) ? original : layer.image).convertToFormat(format);
    QImage &result = inPlace ? layer.image : converted;
    bool changed = false;
    for (int y = affected.top(); y <= affected.bottom(); ++y) {
        const uchar *coverage = brush_->coverage.constScanLine(y);
        const uchar *clip = brush_->selectionCoverage.isNull() ? nullptr : brush_->selectionCoverage.constScanLine(y);
        uchar *row = result.scanLine(y); const uchar *baseRow = base.constScanLine(y), *softRow = soft.constScanLine(y - region.y());
        for (int x = affected.left(); x <= affected.right(); ++x) {
            const double t = coverage[x] / 255.0 * brush_->opacity * (clip ? clip[x]/255.0 : 1);
            if (deep) {
                const auto *a = reinterpret_cast<const float *>(baseRow) + x*4;
                const auto *b = reinterpret_cast<const float *>(softRow) + (x-region.x())*4;
                auto *out = reinterpret_cast<float *>(row) + x*4;
                for (int c = 0; c < 4; ++c) { out[c] = float(a[c]*(1-t)+b[c]*t); changed |= out[c] != a[c]; }
            } else {
                const uchar *a = baseRow+x*4, *b = softRow+(x-region.x())*4;
                uchar *out = row+x*4;
                for (int c = 0; c < 4; ++c) { out[c] = uchar(qRound(a[c]*(1-t)+b[c]*t)); changed |= out[c] != a[c]; }
            }
        }
    }
    if (inPlace) { brush_->changed = brush_->changed || changed; return; }
    layer.image = converted.convertToFormat(original.format());
    brush_->changed = layer.image != original;
}

void EditorSession::continueBrushStrokeInternal(const QPointF &documentPoint)
{
    if (warp_ && document_) {
        const int index = indexOf(warp_->layerId); if (index < 0) return;
        Layer &layer = document_->layers[index]; if (layer.image.format() != warp_->original.format() || layer.image.size() != warp_->original.size()) layer.image = warp_->original; QImage &working = layer.image; const auto target = documentToPixel(layer, documentPoint, warp_->original.size()); if (!target) return;
        const double scale = std::max(1e-9, (layer.transform.size.width() / warp_->original.width() + layer.transform.size.height() / warp_->original.height()) / 2.0);
        const double radiusValue = std::max(1.0, warp_->diameter / scale / 2.0); const int radius = qCeil(radiusValue);
        const double distance = QLineF(warp_->previousPixel, *target).length();
        // Smudge dabs come about a canvas pixel apart (a little more on a brush over 200 wide), so the steps run
        // together into one smear rather than a row of echoes; Liquify's come every hundred and twenty-fifth of the brush
        // (mac 93a96fa: at a fortieth a big brush moved the pixels in visible jumps).
        const double spacing = warp_->mode == 1 ? std::max(1.0, std::max(1.0, warp_->diameter * .005) / scale) : std::max(1.0, radiusValue * .016);
        if (distance < spacing) return;
        const int steps = qCeil(distance / spacing);
        QPointF previous = warp_->previousPixel;
        constexpr int tileSide = 64, falloffSize = 4096;
        const QImage &source = warp_->original;
        const QSize bounds = working.size();
        // The dab's falloff by squared distance from its centre, looked up rather than worked out per pixel.
        std::array<float, falloffSize + 1> falloff{};
        for (int i = 0; i <= falloffSize; ++i) {
            const double u = std::sqrt(double(i) / falloffSize);
            if (u >= 1) falloff[i] = 0; else if (u <= warp_->hardness) falloff[i] = 1;
            else { const double t = (1 - u) / (1 - warp_->hardness); falloff[i] = float(t * t * (3 - 2 * t)); }
        }
        const double falloffScale = falloffSize / (radiusValue * radiusValue);
        const auto span = [&](int dy) { return int(std::sqrt(std::max(0.0, radiusValue * radiusValue - double(dy) * dy))); };
        for (int step = 1; step <= steps; ++step) {
            const QPointF center = warp_->previousPixel + (*target - warp_->previousPixel) * (double(step) / steps);
            const int cx = qRound(center.x()), cy = qRound(center.y());
            if (warp_->mode == 1) {
                // What was under the brush at the last dab, laid down here at the smudge's strength, and carried on
                // in turn: nothing older, which would stamp a ghost copy of it at every dab.
                const qint64 side = radius * 2 + 1; const float strength = float(warp_->strength);
                // Every pixel of a dab is its own: the rows run on all cores. The buffers are made writable here,
                // on one thread, so the rows only ever write through plain pointers.
                uchar *pixels = working.bits(); const qsizetype stride = working.bytesPerLine();
                char *carried = warp_->carried.data();
                const bool deep = !warp_->deepCarried.isEmpty();
                uchar *deepPixels = deep ? warp_->deepWorking.bits() : nullptr; const qsizetype deepStride = deep ? warp_->deepWorking.bytesPerLine() : 0;
                float *deepCarried = deep ? warp_->deepCarried.data() : nullptr;
                const int firstRow = std::max(-radius, -cy), lastRow = std::min(radius, bounds.height() - 1 - cy);
                #pragma omp parallel for schedule(dynamic, 4) if(radius > 32)
                for (int dy = firstRow; dy <= lastRow; ++dy) {
                    const int reach = span(dy); uchar *line = pixels + (cy + dy) * stride;
                    for (int dx = std::max(-reach, -cx); dx <= reach && cx + dx < bounds.width(); ++dx) {
                        const float w = falloff[std::min(falloffSize, int((dx * dx + dy * dy) * falloffScale))] * strength; if (w <= 0) continue;
                        uchar *out = line + (cx + dx) * 4; char *held = carried + ((dy + radius) * side + dx + radius) * 4;
                        if(deep){auto *p=reinterpret_cast<float *>(deepPixels+(cy+dy)*deepStride)+(cx+dx)*4;auto *h=deepCarried+((dy+radius)*side+dx+radius)*4;for(int c=0;c<4;++c){p[c]+=(h[c]-p[c])*w;h[c]=p[c];}}
                        for (int c = 0; c < 4; ++c) { const float under = out[c], painted = under + (uchar(held[c]) - under) * w; out[c] = uchar(std::clamp(int(painted + .5f), 0, 255)); held[c] = char(out[c]); }
                    }
                }
            } else {
                // Each dab moves the offsets, and the pixels under it are drawn once from the untouched layer, so a
                // long stroke does not soften them a little with every dab.
                const QPointF movement = (center - previous) * warp_->strength;
                const int margin = qCeil(std::hypot(movement.x(), movement.y())) + 2;
                const QRect box = QRect(cx - radius, cy - radius, radius * 2 + 1, radius * 2 + 1).intersected(QRect(QPoint(), bounds));
                if (!box.isEmpty()) {
                    const QRect area = box.adjusted(-margin, -margin, margin, margin).intersected(QRect(QPoint(), bounds));
                    const int areaWidth = area.width();
                    QVector<float> old(qsizetype(areaWidth) * area.height() * 2, 0.0f);
                    for (int ty = area.top() / tileSide; ty <= area.bottom() / tileSide; ++ty) for (int tx = area.left() / tileSide; tx <= area.right() / tileSide; ++tx) {
                        const auto tile = warp_->offsets.constFind((qint64(ty) << 32) | tx); if (tile == warp_->offsets.constEnd()) continue;
                        const QRect part = QRect(tx * tileSide, ty * tileSide, tileSide, tileSide).intersected(area);
                        for (int y = part.top(); y <= part.bottom(); ++y)
                            std::copy_n(tile->constData() + ((y - ty * tileSide) * tileSide + part.left() - tx * tileSide) * 2, part.width() * 2,
                                        old.data() + (qsizetype(y - area.top()) * areaWidth + part.left() - area.left()) * 2);
                    }
                    // The tiles the dab writes exist before its rows run on all cores, each writing only its own
                    // pixels and offsets through plain pointers taken here, on one thread.
                    const int tileLeft = box.left() / tileSide, tileTop = box.top() / tileSide;
                    const int tileColumns = box.right() / tileSide - tileLeft + 1, tileRows = box.bottom() / tileSide - tileTop + 1;
                    std::vector<float *> tiles(size_t(tileColumns) * tileRows, nullptr);
                    for (int y = box.top(); y <= box.bottom(); ++y) {
                        const int reach = span(y - cy), left = std::max(box.left(), cx - reach), right = std::min(box.right(), cx + reach);
                        for (int tx = left / tileSide; left <= right && tx <= right / tileSide; ++tx) {
                            float *&tile = tiles[size_t(y / tileSide - tileTop) * tileColumns + tx - tileLeft];
                            if (tile) continue;
                            QVector<float> &stored = warp_->offsets[(qint64(y / tileSide) << 32) | tx];
                            if (stored.isEmpty()) stored.fill(0.0f, tileSide * tileSide * 2);
                            tile = stored.data();
                        }
                    }
                    uchar *pixels = working.bits(); const qsizetype stride = working.bytesPerLine();
                    #pragma omp parallel for schedule(dynamic, 4) if(radius > 32)
                    for (int y = box.top(); y <= box.bottom(); ++y) {
                        const int dy = y - cy, reach = span(dy); float *store = nullptr; int storeTile = -1;
                        uchar *out = pixels + y * stride;
                        for (int x = std::max(box.left(), cx - reach); x <= std::min(box.right(), cx + reach); ++x) {
                            const double w = falloff[std::min(falloffSize, int(((x - cx) * (x - cx) + dy * dy) * falloffScale))]; if (w <= 0) continue;
                            const double qx = std::clamp(x - movement.x()*w, double(area.left()), double(area.right())), qy = std::clamp(y - movement.y()*w, double(area.top()), double(area.bottom()));
                            const int ax = qFloor(qx) - area.left(), ay = qFloor(qy) - area.top(), bx = std::min(ax + 1, areaWidth - 1), by = std::min(ay + 1, area.height() - 1); const double fx = qx - qFloor(qx), fy = qy - qFloor(qy);
                            const float *p00 = old.constData() + (qsizetype(ay) * areaWidth + ax) * 2, *p10 = old.constData() + (qsizetype(ay) * areaWidth + bx) * 2;
                            const float *p01 = old.constData() + (qsizetype(by) * areaWidth + ax) * 2, *p11 = old.constData() + (qsizetype(by) * areaWidth + bx) * 2;
                            double offset[2];
                            for (int k = 0; k < 2; ++k) offset[k] = (p00[k]*(1-fx) + p10[k]*fx)*(1-fy) + (p01[k]*(1-fx) + p11[k]*fx)*fy;
                            offset[0] -= movement.x()*w; offset[1] -= movement.y()*w;
                            if (x / tileSide != storeTile) {
                                storeTile = x / tileSide;
                                store = tiles[size_t(y / tileSide - tileTop) * tileColumns + storeTile - tileLeft]
                                        + (y % tileSide) * tileSide * 2 - storeTile * tileSide * 2;
                            }
                            store[x * 2] = float(offset[0]); store[x * 2 + 1] = float(offset[1]);
                            const double sx = std::clamp(x + offset[0], 0.0, double(bounds.width()-1)), sy = std::clamp(y + offset[1], 0.0, double(bounds.height()-1));
                            const int x0=qFloor(sx), y0=qFloor(sy), x1=std::min(x0+1,bounds.width()-1), y1=std::min(y0+1,bounds.height()-1); const double gx=sx-x0, gy=sy-y0;
                            const uchar *a=source.constScanLine(y0)+x0*4,*b=source.constScanLine(y0)+x1*4,*c=source.constScanLine(y1)+x0*4,*d=source.constScanLine(y1)+x1*4;
                            for(int channel=0;channel<4;++channel) out[x*4+channel]=uchar(std::clamp(qRound((a[channel]*(1-gx)+b[channel]*gx)*(1-gy)+(c[channel]*(1-gx)+d[channel]*gx)*gy),0,255));
                        }
                    }
                }
            }
            strokeWrites_ |= QRect(cx - radius, cy - radius, radius * 2 + 1, radius * 2 + 1).intersected(QRect(QPoint(), bounds));
            stampBrushCoverage(warp_->coverage, center, radiusValue + 2, 1); previous = center;
        }
        warp_->previousPixel = *target; warp_->changed = true; return;
    }
    if (!brush_ || !document_) return;
    const int index = indexOf(brush_->layerId);
    if (index < 0) return;
    if (brush_->deferredGrowth && !restartingBrush_) {
        const Layer &shown = document_->layers.at(index);
        const auto pixel = documentToPixel(shown.transform, documentPoint, brush_->original.size());
        const double scale = std::max(1e-9, std::min(shown.transform.size.width() / std::max(1, brush_->original.width()),
                                                     shown.transform.size.height() / std::max(1, brush_->original.height())));
        const double reach = brush_->tipDiameter / 2 / scale;
        if (!pixel || !QRectF(brush_->sourceRect).adjusted(reach, reach, -reach, -reach).contains(*pixel)) {
            restartBrushAtDisplayedSize(documentPoint);
            return;
        }
        brush_->inputs.push_back(documentPoint);
    }
    Layer &layer = document_->layers[index];
    if (brush_->sparseBlank) {
        const double radius = brush_->tipDiameter/2+3;
        const QRectF patch = QRectF(documentPoint-QPointF(radius,radius),QSizeF(radius*2,radius*2))
            .intersected(QRectF(QPointF(),document_->canvasSize));
        if (!patch.isEmpty()) if (const auto offset = growLayerOverCanvas(layer,document_->canvasSize,patch)) {
            const auto expand = [&](const QImage &image) {
                QImage out(layer.image.size(),image.format()); out.fill(0);
                QPainter painter(&out); painter.drawImage(*offset,image); return out;
            };
            brush_->original = expand(brush_->original);
            brush_->cloneSample = expand(brush_->cloneSample);
            brush_->coverage = expand(brush_->coverage);
            brush_->settledCoverage = expand(brush_->settledCoverage);
            brush_->previousPixel += *offset;
            for (QPointF &point : brush_->samples) point += *offset;
            for (QPointF &point : brush_->penSamples) point += *offset;
            for (auto &piece : brush_->penPending) { piece.a += *offset; piece.b += *offset; }
            if (brush_->penLast) *brush_->penLast += *offset;
            if (brush_->pencilTouchDown) *brush_->pencilTouchDown += *offset;
            brush_->toothShift += *offset;
            if (!brush_->pencilDensity.isEmpty()) {
                // The graphite moves with the pixels: tiles are laid again at their new place.
                constexpr int tile = 128;
                QHash<qint64, QVector<float>> moved;
                for (auto it = brush_->pencilDensity.cbegin(); it != brush_->pencilDensity.cend(); ++it) {
                    const int tx = int(it.key() & 0xffffffff), ty = int(it.key() >> 32);
                    for (int y = 0; y < tile; ++y) for (int x = 0; x < tile; ++x) {
                        const float value = it.value().at(y * tile + x); if (value == 0) continue;
                        const int nx = tx * tile + x + offset->x(), ny = ty * tile + y + offset->y();
                        QVector<float> &cells = moved[(qint64(ny / tile) << 32) | (nx / tile)];
                        if (cells.isEmpty()) cells.fill(0.f, tile * tile);
                        cells[(ny % tile) * tile + nx % tile] = value;
                    }
                }
                brush_->pencilDensity = std::move(moved);
            }
            brush_->tailBounds.translate(*offset); brush_->dirtyPixels.translate(*offset);
            if (document_->selection) brush_->selectionCoverage = selectionCoverageForLayer(layer,layer.image.size(),document_->selection);
        }
    }
    // A mask placed apart from its layer is painted in its own grid.
    const LayerTransform placement = brush_->mask ? layer.maskPlacement.value_or(layer.transform) : layer.transform;
    const auto current = documentToPixel(placement, documentPoint, brush_->original.size());
    if (!current) return;
    const double scale = std::max(1e-9, (placement.size.width() / brush_->original.width()
                                      + placement.size.height() / brush_->original.height()) / 2.0);
    const double radius = std::max(.5, brush_->tipDiameter / scale / 2.0);
    const double spacing = softDabSpacing(radius, brush_->spacingFraction);
    QRect dirty = brush_->dirtyPixels;
    brush_->dirtyPixels = {};
    brush_->pixelScale = scale;
    if (brush_->kind != BrushKind::Airbrush) {
        dirty |= advanceShapedBrush(*current);
    } else if (brush_->pressureStroke) {
        const QPointF first = brush_->samples.isEmpty() ? *current : brush_->previousPixel;
        const double distance = QLineF(first, *current).length();
        const int steps = std::max(1, int(std::ceil(distance / std::max(.5, radius * .08))));
        for (int step = 0; step <= steps; ++step) {
            const double t = double(step) / steps;
            const QPointF center = first + (*current - first) * t;
            const double pressure = brush_->previousPressure * (1 - t) + penPressure_ * t;
            const double r = brush_->pressureSize ? std::max(.5, radius * pressure) : radius;
            const double opacity = brush_->pressureOpacity ? pressure : 1;
            if (pressure <= 0) continue;
            const QRect bounds = brushPathBounds(center, center, r, brush_->coverage.size());
            dirty |= bounds;
            for (int y = bounds.top(); y <= bounds.bottom(); ++y) {
                auto *row = brush_->coverage.scanLine(y);
                for (int x = bounds.left(); x <= bounds.right(); ++x) {
                    const double d = std::hypot(x + .5 - center.x(), y + .5 - center.y());
                    double cover;
                    if (brush_->pencil) cover = d < r ? 1 : 0;
                    else if (brush_->hardness >= .999) cover = std::clamp(r + .5 - d, 0.0, 1.0);
                    else { const double f = std::clamp((r - d) / std::max(.001, r * (1 - brush_->hardness)), 0.0, 1.0); cover = f * f * (3 - 2 * f); }
                    row[x] = std::max(row[x], uchar(qRound(255 * cover * opacity)));
                }
            }
        }
        brush_->samples = {*current}; brush_->previousPressure = penPressure_;
    } else if (brush_->samples.isEmpty()) {
        brush_->samples.push_back(*current);
        stampBrushCoverage(brush_->settledCoverage, *current, radius, brush_->hardness, brush_->pencil);
        stampBrushCoverage(brush_->coverage, *current, radius, brush_->hardness, brush_->pencil);
        brush_->settledCarry = spacing;
        dirty |= brushPathBounds(*current, *current, radius, brush_->coverage.size());
    } else if (brush_->samples.constLast() != *current) {
        dirty |= brush_->tailBounds;
        restoreCoverage(brush_->coverage, brush_->settledCoverage, brush_->tailBounds);
        brush_->tailBounds = {};
        brush_->samples.push_back(*current);
        const int count = brush_->samples.size();
        if (count >= 3) {
            const QPointF before = brush_->samples.at(std::max(0, count - 4));
            const QVector<QPointF> curve = smoothBrushCurve(before, brush_->samples.at(count - 3),
                                                            brush_->samples.at(count - 2), brush_->samples.at(count - 1));
            for (int i = 1; i < curve.size(); ++i) {
                stampCoverageLine(brush_->settledCoverage, curve.at(i - 1), curve.at(i), radius, brush_->hardness, spacing, &brush_->settledCarry, &brush_->coverage, brush_->pencil);
                dirty |= brushPathBounds(curve.at(i - 1), curve.at(i), radius, brush_->coverage.size());
            }
        }
        const QPointF tailStart = brush_->samples.at(count - 2), tailEnd = brush_->samples.at(count - 1);
        double tailCarry = brush_->settledCarry;
        stampCoverageLine(brush_->coverage, tailStart, tailEnd, radius, brush_->hardness, spacing, &tailCarry, nullptr, brush_->pencil);
        brush_->tailBounds = brushPathBounds(tailStart, tailEnd, radius, brush_->coverage.size());
        dirty |= brush_->tailBounds;
        if (brush_->samples.size() > 5) brush_->samples.removeFirst();
    }
    if (dirty.isEmpty()) return;
    strokeWrites_ |= dirty;
    if (brush_->healMode == 3) {
        updateBlurStroke(dirty);
        brush_->previousPixel = *current;
        return;
    }
    const QImage &selection = brush_->selectionCoverage;
    bool changedPixels = false;
    if (brush_->mask) {
        QImage &result = layer.mask;
        // The dirty rows run on all cores; the mask is made writable here, on one thread.
        uchar *bits = result.bits(); const qsizetype stride = result.bytesPerLine();
        #pragma omp parallel for schedule(static) reduction(||: changedPixels) if(qint64(dirty.width()) * dirty.height() > 65536)
        for (int y = dirty.top(); y <= dirty.bottom(); ++y) { uchar *out = bits + y * stride; const uchar *coverage = brush_->coverage.constScanLine(y), *clip = selection.isNull() ? nullptr : selection.constScanLine(y); for (int x = dirty.left(); x <= dirty.right(); ++x) {
            const int alpha = qRound(coverage[x] * brush_->opacity * (clip ? clip[x] : 255) / 255.0);
            const uchar value = uchar((int(brush_->original.constScanLine(y)[x]) * (255 - alpha) + brush_->maskValue * alpha + 127) / 255);
            changedPixels |= value != brush_->original.constScanLine(y)[x]; out[x] = value;
        } }
    } else if (brush_->healMode < 0) {
        QImage &result = layer.image;
        // The dirty rows run on all cores; the layer is made writable here, on one thread.
        uchar *bits = result.bits(); const qsizetype stride = result.bytesPerLine();
        #pragma omp parallel for schedule(static) reduction(||: changedPixels) if(qint64(dirty.width()) * dirty.height() > 65536)
        for (int y = dirty.top(); y <= dirty.bottom(); ++y) { uchar *out = bits + y * stride; const uchar *original = brush_->original.constScanLine(y), *coverage = brush_->coverage.constScanLine(y), *clip = selection.isNull() ? nullptr : selection.constScanLine(y); for (int x = dirty.left(); x <= dirty.right(); ++x) {
            const int alpha = qRound(coverage[x] * brush_->opacity * (clip ? clip[x] : 255) / 255.0), inverse = 255 - alpha; uchar *pixel = out + x * 4; const uchar *base = original + x * 4;
            if (brush_->erasing) for (int c = 0; c < 4; ++c) pixel[c] = uchar((int(base[c]) * inverse + 127) / 255);
            else if (brush_->clone) {
                const int sx = qFloor(x + brush_->cloneOffsetPixel.x()), sy = qFloor(y + brush_->cloneOffsetPixel.y());
                if (sx < 0 || sx >= brush_->cloneSample.width() || sy < 0 || sy >= brush_->cloneSample.height()) { for (int c = 0; c < 4; ++c) pixel[c] = base[c]; continue; }
                const uchar *sample = brush_->cloneSample.constScanLine(sy) + sx * 4;
                const int sourceAlpha = (int(sample[3]) * alpha + 127) / 255, sourceInverse = 255 - sourceAlpha;
                for (int c = 0; c < 3; ++c) pixel[c] = uchar(std::min(255, (int(sample[c]) * alpha + 127) / 255 + (int(base[c]) * sourceInverse + 127) / 255));
                pixel[3] = uchar(std::min(255, sourceAlpha + (int(base[3]) * sourceInverse + 127) / 255));
            } else { pixel[0] = uchar(std::min(255, brush_->color.red() * alpha / 255 + (int(base[0]) * inverse + 127) / 255)); pixel[1] = uchar(std::min(255, brush_->color.green() * alpha / 255 + (int(base[1]) * inverse + 127) / 255)); pixel[2] = uchar(std::min(255, brush_->color.blue() * alpha / 255 + (int(base[2]) * inverse + 127) / 255)); pixel[3] = uchar(std::min(255, alpha + (int(base[3]) * inverse + 127) / 255)); }
            changedPixels |= !std::equal(pixel, pixel + 4, base);
        } }
        if (changedPixels) rasterizeLayer(layer);
    }
    brush_->previousPixel = *current;
    brush_->changed |= changedPixels;
}

std::optional<EditorSession::StrokeWrites> EditorSession::takeStrokeWrites()
{
    const QRect pixels = std::exchange(strokeWrites_, QRect());
    if (warp_) return StrokeWrites{warp_->layerId, false, pixels};
    if (brush_) return StrokeWrites{brush_->layerId, brush_->mask, pixels};
    return std::nullopt;
}

bool EditorSession::endBrushStroke()
{
    if (warp_) {
        const int index = document_ ? indexOf(warp_->layerId) : -1;
        if (index >= 0) {
            Layer &layer = document_->layers[index]; const QImage selection = selectionCoverageForLayer(layer, warp_->original.size(), document_->selection); QImage result = warp_->original;
            result.detach(); // Its rows are written from several threads.
            #pragma omp parallel for schedule(static)
            for (int y=0;y<result.height();++y) { uchar *out=result.scanLine(y); const uchar *changed=layer.image.constScanLine(y),*coverage=warp_->coverage.constScanLine(y),*clip=selection.constScanLine(y); for(int x=0;x<result.width();++x) {
                const int amount=(int(coverage[x])*clip[x]+127)/255, inverse=255-amount; for(int c=0;c<4;++c) out[x*4+c]=uchar((int(out[x*4+c])*inverse+int(changed[x*4+c])*amount+127)/255);
            } }
            layer.image=result; warp_->changed=result!=warp_->original; if (warp_->changed) rasterizeLayer(layer);
            if(!warp_->deepBase.isNull()) {
                const QImage source=warp_->deepBase.convertToFormat(QImage::Format_RGBA32FPx4_Premultiplied);
                QImage deep=warp_->mode==1?warp_->deepWorking:source;
                deep.detach(); // Its rows are written from several threads.
                if(warp_->mode==0)
                #pragma omp parallel for schedule(static)
                for(int y=0;y<deep.height();++y){auto *out=reinterpret_cast<float *>(deep.scanLine(y));for(int x=0;x<deep.width();++x){const auto tile=warp_->offsets.constFind((qint64(y/64)<<32)|(x/64));if(tile==warp_->offsets.constEnd())continue;const float *offset=tile->constData()+((y%64)*64+x%64)*2;const double sx=std::clamp(x+double(offset[0]),0.0,double(deep.width()-1)),sy=std::clamp(y+double(offset[1]),0.0,double(deep.height()-1));const int x0=qFloor(sx),y0=qFloor(sy),x1=std::min(x0+1,deep.width()-1),y1=std::min(y0+1,deep.height()-1);const double fx=sx-x0,fy=sy-y0;for(int c=0;c<4;++c){const auto p=[&](int xx,int yy){return reinterpret_cast<const float *>(source.constScanLine(yy))[xx*4+c];};out[x*4+c]=float((p(x0,y0)*(1-fx)+p(x1,y0)*fx)*(1-fy)+(p(x0,y1)*(1-fx)+p(x1,y1)*fx)*fy);}}}
                const QImage selection=selectionCoverageForLayer(layer,deep.size(),document_->selection);
                #pragma omp parallel for schedule(static)
                for(int y=0;y<deep.height();++y){auto *out=reinterpret_cast<float *>(deep.scanLine(y));const auto *base=reinterpret_cast<const float *>(source.constScanLine(y));for(int x=0;x<deep.width();++x){const float t=warp_->coverage.constScanLine(y)[x]/255.0f*selection.constScanLine(y)[x]/255.0f;for(int c=0;c<4;++c)out[x*4+c]=base[x*4+c]*(1-t)+out[x*4+c]*t;}}
                layer.image=deep.convertToFormat(warp_->deepBase.format());
            }
            // A grown layer keeps its own pixels and where the stroke pushed pixels to, and no more.
            if (warp_->grown && (!warp_->changed || !trimPaintedLayer(layer, warp_->sourceRect))) {
                warp_->changed = false;
                layer.image = warp_->restore.image; layer.transform = warp_->restore.transform; layer.mask = warp_->restore.mask;
            }
        }
        const bool changed=warp_->changed; warp_.reset(); endEdit(); return changed;
    }
    if (!brush_) return false;

    // Smoothing leaves the brush short of the pointer; the stroke ends where the hand did.
    if (brushSmoothingEnabled_ && brushSmoothing_ > 0.0 && brushPointer_ && brushAnchor_ && *brushPointer_ != *brushAnchor_) {
        continueBrushStrokeInternal(*brushPointer_);
        brushAnchor_ = brushPointer_;
    }
    brushAnchor_.reset();
    brushPointer_.reset();
    brushSmoothingEnabled_ = false;

    if (document_ && brush_->kind != BrushKind::Airbrush) {
        const int index = indexOf(brush_->layerId);
        const QPointF lastPixel = brush_->kind == BrushKind::Pen ? (brush_->penSamples.isEmpty() ? brush_->previousPixel : brush_->penSamples.constLast())
                                                                  : (brush_->samples.isEmpty() ? brush_->previousPixel : brush_->samples.constLast());
        brush_->dirtyPixels |= flushShapedBrush();
        if (index >= 0) {
            const Layer &layer = document_->layers.at(index);
            const LayerTransform placement = brush_->mask ? layer.maskPlacement.value_or(layer.transform) : layer.transform;
            continueBrushStrokeInternal(pixelToDocument(placement, brush_->original.size()).map(lastPixel));
        }
    } else if (document_ && brush_->samples.size() >= 2) {
        const int index = indexOf(brush_->layerId);
        if (index >= 0) {
            const Layer &layer = document_->layers.at(index);
            const LayerTransform placement = brush_->mask ? layer.maskPlacement.value_or(layer.transform) : layer.transform;
            const double scale = std::max(1e-9, (placement.size.width() / brush_->original.width()
                                              + placement.size.height() / brush_->original.height()) / 2.0);
            const double radius = std::max(.5, brush_->tipDiameter / scale / 2.0);
            const double spacing = softDabSpacing(radius, brush_->spacingFraction);
            const int count = brush_->samples.size();
            QRect dirty = brush_->tailBounds;
            restoreCoverage(brush_->coverage, brush_->settledCoverage, brush_->tailBounds);
            const QVector<QPointF> curve = smoothBrushCurve(brush_->samples.at(std::max(0, count - 3)),
                brush_->samples.at(count - 2), brush_->samples.at(count - 1), brush_->samples.at(count - 1));
            for (int i = 1; i < curve.size(); ++i) {
                stampCoverageLine(brush_->settledCoverage, curve.at(i - 1), curve.at(i), radius, brush_->hardness, spacing, &brush_->settledCarry, &brush_->coverage, brush_->pencil);
                dirty |= brushPathBounds(curve.at(i - 1), curve.at(i), radius, brush_->coverage.size());
            }
            brush_->tailBounds = {};
            brush_->dirtyPixels |= dirty;
            const QPointF lastDocument = pixelToDocument(placement, brush_->original.size()).map(brush_->samples.constLast());
            continueBrushStrokeInternal(lastDocument);
        }
    }
    if (brush_->healMode >= 0 && document_) {
        const int index = indexOf(brush_->layerId);
        if (index >= 0) {
            Layer &layer = document_->layers[index];
            QImage coverage = brush_->coverage;
            const QImage &selection = brush_->selectionCoverage;
            if (!selection.isNull()) for (int y = 0; y < coverage.height(); ++y) { uchar *out = coverage.scanLine(y); const uchar *clip = selection.constScanLine(y); for (int x = 0; x < coverage.width(); ++x) out[x] = uchar((int(out[x]) * clip[x] + 127) / 255); }
            if (brush_->healMode == 3) {
                if (brush_->changed) rasterizeLayer(layer);
} else {
                bool touchesSource=false;
                const QRect area=brush_->sourceRect.intersected(coverage.rect());
                for(int y=area.top();y<=area.bottom()&&!touchesSource;++y)for(int x=area.left();x<=area.right();++x)if(coverage.constScanLine(y)[x]){touchesSource=true;break;}
                const auto healed = touchesSource ? RasterOperations::spotHeal(brush_->original, coverage, brush_->opacity, brush_->healMode, brush_->effectSeed) : std::optional<QImage>{};
                if (healed) { layer.image = *healed; brush_->changed = layer.image != brush_->original; if (brush_->changed) rasterizeLayer(layer); }
            }
        }
    }
    bool changed = brush_->changed;
    if (document_ && !brush_->deepBase.isNull() && brush_->healMode != 3) {
        const int i = indexOf(brush_->layerId);
        if (i >= 0) document_->layers[i].image = DeepImage::takePainted(brush_->deepBase, document_->layers[i].image, brush_->original);
    }
    if (document_ && brush_->mask && brush_->maskGrown) {
        const int index = indexOf(brush_->layerId);
        if (index >= 0) {
            Layer &layer = document_->layers[index];
            if (!changed) { layer.mask = brush_->restore.mask; layer.maskPlacement = brush_->restore.maskPlacement; }
            else trimGrownMask(layer, brush_->maskSourceRect, nonzeroBounds(brush_->coverage), brush_->restore.maskPlacement);
        }
    }
    if (document_ && (brush_->blank || brush_->grown)) {
        const int index = indexOf(brush_->layerId);
        if (index >= 0) {
            Layer &layer = document_->layers[index];
            if (!changed || !trimPaintedLayer(layer, brush_->sourceRect)) {
                changed = false;
                if (brush_->restore.valid) { layer.image = brush_->restore.image; layer.transform = brush_->restore.transform; layer.mask = brush_->restore.mask; }
            }
        }
    }
    brush_.reset();
    endEdit();
    return changed;
}

bool EditorSession::cancelBrushStroke()
{
    brushAnchor_.reset();
    brushPointer_.reset();
    brushSmoothingEnabled_ = false;
    if (!document_ || (!brush_ && !warp_)) return false;
    if (brush_) {
        const int index = indexOf(brush_->layerId);
        if (index >= 0) {
            if (brush_->mask) {
                Layer &layer = document_->layers[index];
                layer.mask = brush_->restore.valid ? brush_->restore.mask : brush_->original;
                if (brush_->restore.valid) layer.maskPlacement = brush_->restore.maskPlacement;
            } else if (brush_->restore.valid) {
                Layer &layer = document_->layers[index];
                layer.image = brush_->restore.image; layer.transform = brush_->restore.transform; layer.mask = brush_->restore.mask;
            } else document_->layers[index].image = brush_->original;
        }
        brush_.reset();
    }
    if (warp_) {
        const int index = indexOf(warp_->layerId);
        if (index >= 0) {
            Layer &layer = document_->layers[index];
            if (warp_->restore.valid) { layer.image = warp_->restore.image; layer.transform = warp_->restore.transform; layer.mask = warp_->restore.mask; }
            else layer.image = warp_->original;
        }
        warp_.reset();
    }
    endEdit();
    return true;
}

bool EditorSession::addLayerMask(bool revealing, bool useSelection)
{
    const Layer *layer = activeLayer();
    if (!document_ || !layer || !layer->mask.isNull()) return false;
    const int index = indexOf(layer->id);
    QImage mask;
    const bool fromSelection = useSelection && document_->selection.has_value();
    if (fromSelection) {
        const int width = layer->image.isNull() ? std::max(1, qRound(layer->transform.size.width())) : layer->image.width();
        const int height = layer->image.isNull() ? std::max(1, qRound(layer->transform.size.height())) : layer->image.height();
        if (qint64(width) * height > DocumentLimits::maxSurfacePixels) return false;
        mask = QImage(width, height, QImage::Format_Grayscale8);
        const QImage selection = document_->selection->convertToFormat(QImage::Format_Grayscale8);
        QTransform toDocument;
        toDocument.translate(layer->transform.center().x(), layer->transform.center().y());
        toDocument.rotate(layer->transform.rotation);
        toDocument.scale((layer->transform.flipX ? -1 : 1) * layer->transform.size.width() / width,
                         (layer->transform.flipY ? -1 : 1) * layer->transform.size.height() / height);
        toDocument.translate(-width / 2.0, -height / 2.0);
        for (int y = 0; y < height; ++y) {
            uchar *out = mask.scanLine(y);
            for (int x = 0; x < width; ++x) {
                const QPointF mapped = toDocument.map(QPointF(x + .5, y + .5));
                const QPoint point(qFloor(mapped.x()), qFloor(mapped.y()));
                const int coverage = QRect(QPoint(), selection.size()).contains(point) ? selection.constScanLine(point.y())[point.x()] : 0;
                out[x] = uchar(revealing ? coverage : 255 - coverage);   // mac b3419ab: the button reveals the selection
            }
        }
    } else { mask = QImage(1, 1, QImage::Format_Grayscale8); mask.fill(revealing ? 255 : 0); }
    beginEdit(fromSelection ? (revealing ? QStringLiteral("Reveal Selection") : QStringLiteral("Hide Selection"))
                            : revealing ? QStringLiteral("Add Reveal-All Mask") : QStringLiteral("Add Hide-All Mask"));
    document_->layers[index].mask = mask;
    if (fromSelection) document_->selection.reset();
    maskSelected_ = true;
    endEdit(); return true;
}

bool EditorSession::toggleLayerMask()
{
    const Layer *layer = activeLayer(); if (!layer || layer->mask.isNull()) return false;
    const int index = indexOf(layer->id);
    beginEdit(layer->maskEnabled ? QStringLiteral("Disable Layer Mask") : QStringLiteral("Enable Layer Mask"));
    document_->layers[index].maskEnabled = !document_->layers.at(index).maskEnabled;
    endEdit(); return true;
}

bool EditorSession::toggleMaskLink()
{
    const Layer *layer=activeLayer();if(!layer||layer->mask.isNull())return false;const int index=indexOf(layer->id);
    beginEdit(layer->maskLinked?QStringLiteral("Unlink Layer Mask"):QStringLiteral("Link Layer Mask"));document_->layers[index].maskLinked=!layer->maskLinked;endEdit();return true;
}

bool EditorSession::deleteLayerMask()
{
    const Layer *layer = activeLayer(); if (!layer || layer->mask.isNull()) return false;
    const int index = indexOf(layer->id);
    beginEdit(QStringLiteral("Delete Layer Mask")); document_->layers[index].mask = {}; document_->layers[index].maskPlacement.reset(); maskSelected_ = false; endEdit(); return true;
}

bool EditorSession::invertLayerMask()
{
    const Layer *layer = activeLayer(); if (!layer || layer->mask.isNull()) return false;
    const int index = indexOf(layer->id);
    // A selection limits the invert (mac invertPixels on a mask); a uniform 1 x 1 mask is first given the layer's grid.
    const bool limited = document_->selection.has_value();
    QImage mask = limited ? expandedMaskImage(*layer) : layer->mask.convertToFormat(QImage::Format_Grayscale8);
    QImage inverted = mask;
    for (int y = 0; y < inverted.height(); ++y) { uchar *row = inverted.scanLine(y); for (int x = 0; x < inverted.width(); ++x) row[x] = uchar(255 - row[x]); }
    if (limited) {
        const QImage coverage = document_->selection->convertToFormat(QImage::Format_Grayscale8);
        const LayerTransform placement = layer->maskPlacement.value_or(layer->transform);
        QTransform toDocument;
        toDocument.translate(placement.center().x(), placement.center().y());
        toDocument.rotate(placement.rotation);
        toDocument.scale((placement.flipX ? -1 : 1) * placement.size.width() / mask.width(),
                         (placement.flipY ? -1 : 1) * placement.size.height() / mask.height());
        toDocument.translate(-mask.width() / 2.0, -mask.height() / 2.0);
        for (int y = 0; y < mask.height(); ++y) {
            uchar *out = inverted.scanLine(y); const uchar *keep = mask.constScanLine(y);
            for (int x = 0; x < mask.width(); ++x) {
                const QPointF mapped = toDocument.map(QPointF(x + .5, y + .5));
                const QPoint point(qFloor(mapped.x()), qFloor(mapped.y()));
                const int amount = QRect(QPoint(), coverage.size()).contains(point) ? coverage.constScanLine(point.y())[point.x()] : 0;
                out[x] = uchar((int(keep[x]) * (255 - amount) + int(out[x]) * amount + 127) / 255);
            }
        }
    }
    if (inverted == layer->mask) return false;
    beginEdit(QStringLiteral("Invert Mask")); document_->layers[index].mask = inverted; endEdit(); return true;
}

bool EditorSession::canCopyLayerMask(const QUuid &sourceId, const QUuid &targetId) const
{
    if (!document_ || sourceId == targetId || !canEditLayers()) return false;
    const int srcIdx = indexOf(sourceId);
    const int dstIdx = indexOf(targetId);
    if (srcIdx < 0 || dstIdx < 0) return false;
    const Layer &srcLayer = document_->layers.at(srcIdx);
    const Layer &dstLayer = document_->layers.at(dstIdx);
    return !srcLayer.mask.isNull() && !dstLayer.group;
}

bool EditorSession::copyLayerMask(const QUuid &sourceId, const QUuid &targetId)
{
    if (!canCopyLayerMask(sourceId, targetId)) return false;
    const int srcIdx = indexOf(sourceId);
    const int dstIdx = indexOf(targetId);
    if (srcIdx < 0 || dstIdx < 0) return false;
    const bool wasNull = document_->layers.at(dstIdx).mask.isNull();
    beginEdit(wasNull ? QStringLiteral("Copy Layer Mask") : QStringLiteral("Replace Layer Mask"));
    const Layer &srcLayer = document_->layers.at(srcIdx);
    Layer &dstLayer = document_->layers[dstIdx];
    dstLayer.mask = srcLayer.mask;
    dstLayer.maskPlacement = srcLayer.maskPlacement.value_or(srcLayer.transform);
    dstLayer.maskEnabled = srcLayer.maskEnabled;
    dstLayer.maskLinked = srcLayer.maskLinked;
    selectLayer(targetId);
    maskSelected_ = true;
    endEdit();
    return true;
}

static QImage placedBinarySelection(const QSize &canvasSize, const QImage &source, const LayerTransform &placement, bool selectDark)
{
    const QImage input = source.convertToFormat(selectDark ? QImage::Format_Grayscale8 : QImage::Format_RGBA8888_Premultiplied);
    QImage binary(input.size(), QImage::Format_Grayscale8); binary.fill(0);
    for (int y = 0; y < input.height(); ++y) {
        uchar *out = binary.scanLine(y); const uchar *row = input.constScanLine(y);
        for (int x = 0; x < input.width(); ++x) out[x] = selectDark ? (row[x] < 128 ? 255 : 0) : (row[x * 4 + 3] >= 128 ? 255 : 0);
    }
    QImage selection(canvasSize, QImage::Format_Grayscale8); selection.fill(0);
    QPainter painter(&selection); painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.translate(placement.center()); painter.rotate(placement.rotation);
    painter.scale(placement.flipX ? -1 : 1, placement.flipY ? -1 : 1);
    painter.drawImage(QRectF(-placement.size.width() / 2, -placement.size.height() / 2,
                            placement.size.width(), placement.size.height()), binary);
    painter.end();
    return selection;
}

bool EditorSession::loadMaskAsSelection(SelectionMode mode, const std::optional<QUuid> &id)
{
    if (!document_ || (mode == SelectionMode::Subtract && !document_->selection)) return false;
    const Layer *layer = id ? nullptr : activeLayer();
    if (id) for (const Layer &candidate : document_->layers) if (candidate.id == *id) { layer = &candidate; break; }
    if (!layer || layer->mask.isNull()) return false;
    const LayerTransform placement = layer->maskPlacement.value_or(layer->transform);
    const QImage traced = placedBinarySelection(document_->canvasSize, layer->mask, placement, true);
    if (!maskHasCoverage(traced)) return false;
    const QImage result = combineSelection(document_->selection, traced, mode);
    beginEdit(QStringLiteral("Load Mask Selection")); document_->selection = result; endEdit(); return true;
}

bool EditorSession::loadLayerAsSelection(SelectionMode mode, const std::optional<QUuid> &id)
{
    if (!document_ || (mode == SelectionMode::Subtract && !document_->selection)) return false;
    const Layer *layer = id ? nullptr : activeLayer();
    if (id) for (const Layer &candidate : document_->layers) if (candidate.id == *id) { layer = &candidate; break; }
    if (!layer || layer->group || layer->image.isNull()) return false;
    const QImage traced = placedBinarySelection(document_->canvasSize, layer->image, layer->transform, false);
    if (!maskHasCoverage(traced)) return false;
    const QImage result = combineSelection(document_->selection, traced, mode);
    beginEdit(QStringLiteral("Load Layer Selection")); document_->selection = result; endEdit(); return true;
}

void EditorSession::selectMaskTarget(bool mask)
{
    const Layer *layer = activeLayer(); maskSelected_ = mask && layer && !layer->mask.isNull();
}

std::optional<QUuid> EditorSession::maskAloneLayerId() const
{
    const Layer *layer = activeLayer();
    if (maskAlone_ && maskSelected_ && layer && layer->id == *maskAlone_ && !layer->mask.isNull()) return maskAlone_;
    return std::nullopt;
}

void EditorSession::toggleMaskAlone(const QUuid &id)
{
    const bool showing = maskAloneLayerId() == std::optional<QUuid>(id);
    selectLayer(id);
    selectMaskTarget(true);
    const Layer *layer = activeLayer();
    if (!layer || layer->id != id || !maskSelected_) { maskAlone_.reset(); return; }
    if (showing) maskAlone_.reset(); else maskAlone_ = id;
}

bool EditorSession::canLinkMask(const QUuid &source, const QUuid &target) const
{
    if (!document_ || source == target) return false;
    const Layer *sourceLayer = nullptr, *targetLayer = nullptr;
    for (const Layer &layer : document_->layers) {
        if (layer.id == source) sourceLayer = &layer;
        if (layer.id == target) targetLayer = &layer;
    }
    if (!sourceLayer || !targetLayer || sourceLayer->group || targetLayer->group || !sourceLayer->adjustment.isEmpty()) return false;
    QSet<QUuid> visited{target};
    const Layer *current = sourceLayer;
    while (current) {
        if (visited.contains(current->id)) return false;
        visited.insert(current->id);
        if (!current->maskSourceId) break;
        const QUuid next = *current->maskSourceId;
        current = nullptr;
        for (const Layer &layer : document_->layers) if (layer.id == next) { current = &layer; break; }
        if (!current) return false;
    }
    return true;
}

bool EditorSession::linkMask(const QUuid &source, const QUuid &target)
{
    if (!canLinkMask(source, target)) return false;
    const int index = indexOf(target); if (document_->layers.at(index).maskSourceId == source) return true;
    beginEdit(QStringLiteral("Create Clipping Mask")); document_->layers[index].maskSourceId = source; endEdit(); return true;
}

bool EditorSession::toggleClippingMask(const QUuid &target)
{
    if (!document_) return false;
    const int targetIndex = indexOf(target); if (targetIndex < 0 || document_->layers.at(targetIndex).group) return false;
    const Layer targetLayer = document_->layers.at(targetIndex);
    if (targetLayer.maskSourceId) {
        const QUuid source = *targetLayer.maskSourceId;
        beginEdit(QStringLiteral("Release Clipping Mask"));
        // Releasing a base releases the layers clipped to it above; only siblings count, so a folder's contents lying
        // between them in the list don't cut the run short (mac removeLiveMask).
        for (int i = targetIndex; i < document_->layers.size(); ++i) {
            Layer &layer = document_->layers[i];
            if (layer.parentId != targetLayer.parentId) continue;
            if (i != targetIndex && layer.maskSourceId != source) break;
            layer.maskSourceId.reset();
        }
        endEdit(); return true;
    }
    int below = -1;
    for (int i = targetIndex - 1; i >= 0; --i) if (document_->layers.at(i).parentId == targetLayer.parentId) { below = i; break; }
    if (below < 0 || document_->layers.at(below).group) return false;
    const QUuid source = document_->layers.at(below).maskSourceId.value_or(document_->layers.at(below).id);
    return linkMask(source, target);
}

static bool validDocumentSize(const QSize &size)
{
    return size.width() >= 1 && size.width() <= 30000 && size.height() >= 1 && size.height() <= 30000;
}

void EditorSession::translateCanvas(const QSize &newSize, const QPointF &offset)
{
    if (!document_) return;
    for (Layer &layer : document_->layers) {
        layer.transform.origin += offset;
        if (layer.maskPlacement) {
            layer.maskPlacement->origin += offset;
        }
    }
    for (CanvasGuide &guide : document_->guides) {
        guide = guide.offset(offset.x(), offset.y());
    }
    if (document_->selection) {
        QImage moved(newSize, QImage::Format_Grayscale8);
        moved.fill(0);
        QPainter painter(&moved);
        painter.drawImage(offset, *document_->selection);
        painter.end();
        document_->selection = moved;
    }
    document_->canvasSize = newSize;
}

bool EditorSession::resizeCanvas(const QSize &size, int anchor, const std::optional<QColor> &extension)
{
    if (!document_ || !validDocumentSize(size) || anchor < 0 || anchor > 8) return false;
    const QSize old = document_->canvasSize;
    const QPointF offset(std::floor(double(size.width() - old.width()) * (anchor % 3) / 2.0),
                         std::floor(double(size.height() - old.height()) * (anchor / 3) / 2.0));
    if (size == old && offset.isNull()) return false;
    if (extension && (size.width() > old.width() || size.height() > old.height())) {
        // The colored extension is real pixels: refuse what the document's pixel budget cannot hold (mac CanvasResizer).
        qint64 used = 0;
        for (const Layer &layer : document_->layers) used += qint64(layer.image.width()) * layer.image.height();
        if (qint64(size.width()) * size.height() > DocumentLimits::documentPixelBudget() - used) return false;
    }
    beginEdit(QStringLiteral("Canvas Size"));
    translateCanvas(size, offset);
    if (extension && (size.width() > old.width() || size.height() > old.height())) {
        QImage image(size, QImage::Format_RGBA8888_Premultiplied); image.fill(*extension);
        QPainter painter(&image); painter.setCompositionMode(QPainter::CompositionMode_Clear);
        painter.fillRect(QRectF(offset, old), Qt::transparent); painter.end();
        Layer layer; layer.id = QUuid::createUuid(); layer.name = QStringLiteral("Canvas Extension");
        layer.image = image; layer.transform.size = size;
        document_->layers.prepend(layer);
    }
    endEdit(); return true;
}

bool EditorSession::crop(const QRect &documentRect)
{
    if (!document_ || !validDocumentSize(documentRect.size()) || std::abs(documentRect.x()) > 1000000
        || std::abs(documentRect.y()) > 1000000) return false;
    const QPointF offset(-documentRect.x(), -documentRect.y());
    beginEdit(QStringLiteral("Crop"));
    translateCanvas(documentRect.size(), offset);
    endEdit(); return true;
}

bool EditorSession::perspectiveCrop(const PerspectiveCrop::Corners &corners, QString *error)
{
    if (!document_) return false;
    std::optional<Document> cropped = PerspectiveCrop::crop(*document_, corners, error);
    if (!cropped) return false;
    beginEdit(QStringLiteral("Perspective Crop"));
    *document_ = std::move(*cropped);
    endEdit();
    return true;
}

bool EditorSession::trim(const TrimOptions &options)
{
    if (!document_ || !options.trimsAny()) return false;
    const QImage composite = LayerRenderer::flattened(*document_);
    const auto rectOpt = ImageTrim::calculateTrimRect(composite, options);
    if (!rectOpt) return false;
    const QRect rect = *rectOpt;
    if (rect.x() == 0 && rect.y() == 0 && rect.size() == document_->canvasSize) {
        return false;
    }

    if (!validDocumentSize(rect.size()) || std::abs(rect.x()) > 1000000 || std::abs(rect.y()) > 1000000) {
        return false;
    }

    const QPointF offset(-rect.x(), -rect.y());
    beginEdit(QStringLiteral("Trim"));
    translateCanvas(rect.size(), offset);
    endEdit();
    return true;
}

std::optional<QRect> EditorSession::selectionBounds() const
{
    if (!document_ || !document_->selection) return std::nullopt;
    // Asked on every command-state refresh: remembered for as long as the selection image is the same one.
    const qint64 key = document_->selection->cacheKey();
    if (key == selectionBoundsKey_) return selectionBoundsCache_;
    const QImage mask = document_->selection->format() == QImage::Format_Grayscale8 ? *document_->selection
                                                                                   : document_->selection->convertToFormat(QImage::Format_Grayscale8);
    int left = mask.width(), top = mask.height(), right = -1, bottom = -1;
    for (int y = 0; y < mask.height(); ++y) {
        const uchar *row = mask.constScanLine(y);
        for (int x = 0; x < mask.width(); ++x) {
            if (row[x] > 0) {
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }
    selectionBoundsKey_ = key;
    selectionBoundsCache_ = right < left ? std::nullopt : std::optional<QRect>(QRect(left, top, right - left + 1, bottom - top + 1));
    return selectionBoundsCache_;
}

static std::array<QPointF, 4> layerCorners(const LayerTransform &value)
{
    QTransform transform; transform.translate(value.center().x(), value.center().y()); transform.rotate(value.rotation);
    const double w = value.size.width() / 2, h = value.size.height() / 2;
    return {transform.map(QPointF(-w, -h)), transform.map(QPointF(w, -h)),
            transform.map(QPointF(w, h)), transform.map(QPointF(-w, h))};
}

QSet<QUuid> EditorSession::selectedTransformLayerIds() const
{
    QSet<QUuid> result;
    if (!document_) return result;
    for (const Layer &layer : document_->layers) {
        if (layer.group || !layer.transform.isValid()) continue;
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

QRectF EditorSession::selectedLayersBounds() const
{
    QRectF bounds; bool first = true;
    if (!document_) return bounds;
    const QSet<QUuid> targets = selectedTransformLayerIds();
    for (const Layer &layer : document_->layers) {
        if (!targets.contains(layer.id)) continue;
        const auto corners = layerCorners(layer.transform);
        double left = corners[0].x(), right = left, top = corners[0].y(), bottom = top;
        for (const QPointF &point : corners) { left = std::min(left, point.x()); right = std::max(right, point.x()); top = std::min(top, point.y()); bottom = std::max(bottom, point.y()); }
        const QRectF layerBounds(QPointF(left, top), QPointF(right, bottom));
        bounds = first ? layerBounds : bounds.united(layerBounds); first = false;
    }
    return bounds;
}

bool EditorSession::transformSelectedLayers(const QRectF &input, double rotationDegrees)
{
    if (!document_ || !std::isfinite(rotationDegrees)) return false;
    const Layer *active = activeLayer();
    const bool groupTransform = selectedLayerIds_.size() > 1 || (active && active->group);
    const QSet<QUuid> targets = selectedTransformLayerIds();
    if (!groupTransform || targets.isEmpty()) return false;
    const QRectF originalBounds = selectedLayersBounds(); const QRectF bounds = input.normalized();
    if (originalBounds.width() <= 0 || originalBounds.height() <= 0 || bounds.width() < 1 || bounds.height() < 1
        || bounds.width() > 300000 || bounds.height() > 300000) return false;
    const double sx = bounds.width() / originalBounds.width(), sy = bounds.height() / originalBounds.height();
    if (bounds == originalBounds && qFuzzyIsNull(rotationDegrees)) return false;
    beginEdit(QStringLiteral("Transform Layers"));
    for (Layer &layer : document_->layers) {
        if (!targets.contains(layer.id)) continue;
        const LayerTransform old = layer.transform; const std::optional<LayerTransform> oldMask = layer.maskPlacement;
        const QPointF relative = old.center() - originalBounds.topLeft();
        QPointF center(bounds.left() + relative.x() * sx, bounds.top() + relative.y() * sy);
        if (!qFuzzyIsNull(rotationDegrees)) {
            QTransform rotation; rotation.translate(bounds.center().x(), bounds.center().y()); rotation.rotate(rotationDegrees); rotation.translate(-bounds.center().x(), -bounds.center().y());
            center = rotation.map(center);
        }
        layer.transform.size = QSizeF(std::max(1.0, old.size.width() * sx), std::max(1.0, old.size.height() * sy));
        layer.transform.origin = center - QPointF(layer.transform.size.width() / 2, layer.transform.size.height() / 2);
        layer.transform.rotation = old.rotation + rotationDegrees;
        if (!layer.mask.isNull() && layer.mask.size() != QSize(1, 1) && layer.maskLinked) {
            if (oldMask) layer.maskPlacement = oldMask->following(old, layer.transform); else layer.maskPlacement.reset();
        }
    }
    redrawSelectedShapes(); endEdit(); return true;
}

static bool finiteDistortion(const std::array<QPointF, 4> &corners)
{
    for (const QPointF &a : corners)
        if (!std::isfinite(a.x()) || !std::isfinite(a.y()) || std::abs(a.x()) > 1000000 || std::abs(a.y()) > 1000000) return false;
    return true;
}

static double triangleArea(const QPointF &a, const QPointF &b, const QPointF &c)
{
    return (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
}

// Four finite corners with some area to them. A convex shape is warped in perspective; anything else - a corner pulled
// past its neighbours, which folds the shape over - is warped as two triangles instead (mac DistortWarp.isUsable).
static bool usableDistortion(const std::array<QPointF, 4> &corners)
{
    return finiteDistortion(corners) && std::abs(triangleArea(corners[0], corners[1], corners[2])) > 0.01
        && std::abs(triangleArea(corners[0], corners[2], corners[3])) > 0.01;
}

// A shape a perspective warp can take: convex, wound consistently either way (so a mirrored one counts).
static bool convexDistortion(const std::array<QPointF, 4> &corners)
{
    if (!usableDistortion(corners)) return false;
    double sign = 0;
    for (int i = 0; i < 4; ++i) {
        const QPointF &a = corners[size_t(i)], &b = corners[size_t((i + 1) % 4)], &c = corners[size_t((i + 2) % 4)];
        const double cross = (b.x() - a.x()) * (c.y() - b.y()) - (b.y() - a.y()) * (c.x() - b.x());
        if (std::abs(cross) <= .01) return false;
        if (sign == 0) sign = cross < 0 ? -1 : 1; else if ((cross < 0) != (sign < 0)) return false;
    }
    return true;
}

// The affine map taking three source points to three destination points.
static std::optional<QTransform> affineFrom(const std::array<QPointF, 3> &from, const std::array<QPointF, 3> &to)
{
    const QPointF u = from[1] - from[0], v = from[2] - from[0], uu = to[1] - to[0], vv = to[2] - to[0];
    const double det = u.x() * v.y() - v.x() * u.y();
    if (std::abs(det) < 1e-9) return std::nullopt;
    const double a = (uu.x() * v.y() - vv.x() * u.y()) / det, c = (vv.x() * u.x() - uu.x() * v.x()) / det;
    const double b = (uu.y() * v.y() - vv.y() * u.y()) / det, d = (vv.y() * u.x() - uu.y() * v.x()) / det;
    return QTransform(a, b, c, d, to[0].x() - (a * from[0].x() + c * from[0].y()), to[0].y() - (b * from[0].x() + d * from[0].y()));
}

static QRect alphaBounds(const QImage &image);

struct WarpedRaster { QImage image; LayerTransform placement; QRect crop; };

static std::optional<WarpedRaster> warpRaster(const QImage &source, const LayerTransform &placement,
                                               const std::array<QPointF, 4> &corners, bool mask, int background = 0,
                                               const std::optional<QRect> &forcedCrop = std::nullopt)
{
    if (source.isNull() || !usableDistortion(corners)) return std::nullopt;
    double left = corners[0].x(), right = left, top = corners[0].y(), bottom = top;
    for (const QPointF &point : corners) { left = std::min(left, point.x()); right = std::max(right, point.x()); top = std::min(top, point.y()); bottom = std::max(bottom, point.y()); }
    const QPointF origin(std::floor(left), std::floor(top));
    const QSize size(qCeil(right) - int(origin.x()), qCeil(bottom) - int(origin.y()));
    if (size.width() < 1 || size.height() < 1 || size.width() > 30000 || size.height() > 30000
        || qint64(size.width()) * size.height() > DocumentLimits::maxSurfacePixels) return std::nullopt;
    const int order[4] = {0, 1, 3, 2};
    QPolygonF target;
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
        const int u = placement.flipX ? 1 - x : x, v = placement.flipY ? 1 - y : y;
        target << corners[size_t(order[v * 2 + u])] - origin;
    }
    // QTransform expects polygon order around the perimeter, not scan-line order.
    std::swap(target[2], target[3]);
    const QPolygonF sourceQuad{QPointF(0, 0), QPointF(source.width(), 0),
                               QPointF(source.width(), source.height()), QPointF(0, source.height())};
    QImage output(size, mask ? QImage::Format_Grayscale8 : DeepImage::canonical(source).format());
    output.fill(mask ? background : 0);
    QPainter painter(&output); painter.setRenderHint(QPainter::SmoothPixmapTransform, placement.sampling != Sampling::Nearest);
    if (convexDistortion(corners)) {
        QTransform mapping;
        if (!QTransform::quadToQuad(sourceQuad, target, mapping)) return std::nullopt;
        painter.setTransform(mapping); painter.drawImage(QPointF(0, 0), source);
    } else {
        // A folded shape has no perspective that takes the image to it, so each half is taken there on its own, as two
        // triangles meeting along the shape's diagonal (mac DistortWarp.warpFolded).
        const std::array<QPointF, 4> src{sourceQuad[0], sourceQuad[1], sourceQuad[2], sourceQuad[3]};
        const std::array<std::array<int, 3>, 2> halves{{{0, 1, 2}, {0, 2, 3}}};
        for (const auto &half : halves) {
            const std::array<QPointF, 3> from{src[size_t(half[0])], src[size_t(half[1])], src[size_t(half[2])]};
            const std::array<QPointF, 3> to{target[half[0]], target[half[1]], target[half[2]]};
            const auto map = affineFrom(from, to);
            if (!map) continue;
            painter.save();
            QPainterPath triangle; triangle.addPolygon(QPolygonF{to[0], to[1], to[2], to[0]}); triangle.closeSubpath();
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setClipPath(triangle);
            painter.setTransform(*map);
            painter.drawImage(QPointF(0, 0), source);
            painter.restore();
        }
    }
    painter.end();
    QRect crop = forcedCrop.value_or(mask ? output.rect() : alphaBounds(output));
    crop = crop.intersected(output.rect());
    if (crop.isEmpty()) crop = output.rect();
    WarpedRaster result{crop == output.rect() ? output : output.copy(crop), {}, crop};
    result.placement.origin = origin + crop.topLeft(); result.placement.size = crop.size(); result.placement.sampling = placement.sampling;
    return result;
}

bool EditorSession::distortSelectedLayers(const std::array<QPointF, 4> &corners, bool maskOnly)
{
    if (!document_) return false;
    Document next = *document_;
    const int changed = distortLayersInto(next, corners, maskOnly);
    if (changed == 0) return false;
    beginEdit(maskOnly ? QStringLiteral("Distort Layer Mask") : changed > 1 ? QStringLiteral("Distort Layers") : QStringLiteral("Distort"));
    document_->layers = std::move(next.layers);
    endEdit(); return true;
}

// One picture layer: not a folder, a mask, several layers, or something that plays (mac EditorSession.canStartWarp).
bool EditorSession::canWarpLayer() const
{
    const Layer *layer = activeLayer();
    return document_ && layer && !maskSelected_ && selectedTransformLayerIds().size() <= 1 && !layer->group && !layer->image.isNull()
        && !layer->gif && !layer->movie;
}

bool EditorSession::warpLayerInto(Layer &layer, const WarpMesh &mesh, int limit) const
{
    const auto warped = mesh.warp(layer.image, layer.transform, false, limit);
    if (!warped) return false;
    // A linked mask warps with the picture: one placed on its own is first brought to the layer's pixels.
    QImage mask = layer.mask;
    std::optional<LayerTransform> maskPlacement = layer.maskPlacement;
    QRect crop = warped->image.rect();
    if (limit <= 0) if (const QRect visible = alphaBounds(warped->image); !visible.isEmpty()) crop = visible;
    if (!mask.isNull() && layer.maskLinked) {
        const auto moved = mesh.warp(maskPlacement ? LayerRenderer::placedMask(layer, layer, layer.image.size()) : mask, layer.transform, true, limit);
        if (!moved) return false;
        mask = moved->image.size() == QSize(1, 1) || crop == moved->image.rect() ? moved->image : moved->image.copy(crop);
        maskPlacement.reset();
    } else if (!mask.isNull() && !maskPlacement) maskPlacement = layer.transform;
    // A preview has fewer pixels than the layer will: its effects shrink with it.
    if (limit > 0 && layer.effects) layer.effects = layer.effects->scaled(warped->image.width() / warped->transform.size.width());
    layer.image = crop == warped->image.rect() ? warped->image : warped->image.copy(crop);
    layer.transform = warped->transform;
    if (crop != warped->image.rect()) { layer.transform.origin += crop.topLeft(); layer.transform.size = crop.size(); }
    layer.mask = mask;
    layer.maskPlacement = maskPlacement;
    rasterizeLayer(layer);
    return true;
}

bool EditorSession::warpActiveLayer(const WarpMesh &mesh)
{
    if (!canWarpLayer() || !mesh.changed()) return false;
    Layer next = *activeLayer();
    if (!warpLayerInto(next, mesh)) return false;
    beginEdit(QStringLiteral("Warp Layer"));
    history_.rename(QStringLiteral("Warp Layer"));   // inside a transform waiting for Apply, too
    *activeLayer() = std::move(next);
    endEdit();
    return true;
}

// What a layer is warped from. Its pixels, except for text, which is drawn again with as many more pixels across as the
// shape enlarges it most (up to 4x), so the letters stay sharp where they are stretched instead of being enlarged pixels.
static QImage distortionSource(const Layer &layer, const std::array<QPointF, 4> &corners)
{
    if (!layer.text || layer.image.isNull()) return layer.image;
    const QSizeF pixels = layer.image.size();
    // Each side of the shape against the matching side of the layer's pixels: across for top and bottom, down for the sides.
    double enlarge = 1.0;
    for (int i = 0; i < 4; ++i) {
        const double length = QLineF(corners[size_t(i)], corners[size_t((i + 1) % 4)]).length();
        enlarge = std::max(enlarge, length / (i % 2 == 0 ? pixels.width() : pixels.height()));
    }
    const double scale = std::min(4.0, std::ceil(enlarge * 4.0) / 4.0);
    if (scale <= 1.0) return layer.image;
    // Only when the text draws to the pixels the layer holds (anything else means they were changed some other way).
    if (renderStyledText(*layer.text).size() != layer.image.size()) return layer.image;
    const QImage sharp = renderStyledText(*layer.text, scale);
    return sharp.isNull() ? layer.image : sharp;
}

int EditorSession::distortLayersInto(Document &target, const std::array<QPointF, 4> &corners, bool maskOnly) const
{
    if (!document_ || !usableDistortion(corners) || target.layers.size() != document_->layers.size()) return 0;
    const Layer *active = activeLayer();
    if (!active || (maskOnly && (active->group || active->mask.isNull()))) return 0;
    QSet<QUuid> ids;
    if (maskOnly) ids.insert(active->id);
    else {
        ids = selectedTransformLayerIds();
        if (ids.isEmpty() && !active->group) ids.insert(active->id);
    }
    if (ids.isEmpty()) return 0;
    // One layer (or one mask) is warped from its own corners, which the shape the person dragged started as; several
    // layers, or a folder, from the upright box around them, each point carried as the box's is.
    const bool single = maskOnly || (ids.size() == 1 && !active->group);
    std::array<QPointF, 4> sourceCorners;
    if (single) sourceCorners = layerCorners(maskOnly ? active->maskPlacement.value_or(active->transform) : active->transform);
    else {
        const QRectF box = selectedLayersBounds();
        sourceCorners = {box.topLeft(), box.topRight(), box.bottomRight(), box.bottomLeft()};
    }
    const QRectF groupBounds = QPolygonF{sourceCorners[0], sourceCorners[1], sourceCorners[2], sourceCorners[3]}.boundingRect();
    if (groupBounds.width() <= 0 || groupBounds.height() <= 0) return 0;
    QTransform quadMap;
    const bool perspective = QTransform::quadToQuad(QPolygonF{sourceCorners[0], sourceCorners[1], sourceCorners[2], sourceCorners[3]},
                                                    QPolygonF{corners[0], corners[1], corners[2], corners[3]}, quadMap)
                             && convexDistortion(corners);
    // Where a point of the original box lands in the distorted shape: by perspective when the shape allows it, else
    // by bilinear blending of its corners (a folded shape has no perspective).
    const auto groupWarp = [&](const QPointF &p) {
        if (perspective) return quadMap.map(p);
        const QPointF ex = sourceCorners[1] - sourceCorners[0], ey = sourceCorners[3] - sourceCorners[0], d = p - sourceCorners[0];
        const double det = ex.x() * ey.y() - ex.y() * ey.x();
        const double u = det == 0 ? 0 : (d.x() * ey.y() - d.y() * ey.x()) / det, v = det == 0 ? 0 : (ex.x() * d.y() - ex.y() * d.x()) / det;
        return corners[0] * (1 - u) * (1 - v) + corners[1] * u * (1 - v) + corners[2] * u * v + corners[3] * (1 - u) * v;
    };

    struct Result { int index; QImage image; LayerTransform transform; QImage mask; std::optional<LayerTransform> maskPlacement; bool maskOnly; };
    QVector<Result> results;
    for (int index = 0; index < document_->layers.size(); ++index) {
        const Layer &layer = document_->layers.at(index);
        if (!ids.contains(layer.id) || layer.group) continue;
        if (maskOnly) {
            const LayerTransform old = layer.maskPlacement.value_or(layer.transform);
            const auto oldCorners = layerCorners(old);
            std::array<QPointF, 4> moved; for (int i = 0; i < 4; ++i) moved[size_t(i)] = single ? corners[size_t(i)] : groupWarp(oldCorners[size_t(i)]);
            int background = 0; if (!layer.mask.isNull()) { int total = 0, count = 0; for (int x = 0; x < layer.mask.width(); ++x) { total += qGray(layer.mask.pixel(x, 0)); total += qGray(layer.mask.pixel(x, layer.mask.height() - 1)); count += 2; } background = count && total * 2 >= count * 255 ? 255 : 0; }
            const auto warped = warpRaster(layer.mask, old, moved, true, background); if (!warped) return 0;
            results.push_back({index, {}, {}, warped->image, warped->placement, true});
            continue;
        }
        if (layer.image.isNull()) continue;
        const auto oldCorners = layerCorners(layer.transform);
        std::array<QPointF, 4> moved; for (int i = 0; i < 4; ++i) moved[size_t(i)] = single ? corners[size_t(i)] : groupWarp(oldCorners[size_t(i)]);
        const auto warped = warpRaster(distortionSource(layer, moved), layer.transform, moved, false); if (!warped) return 0;
        QImage newMask = layer.mask; std::optional<LayerTransform> newMaskPlacement = layer.maskPlacement;
        if (!layer.mask.isNull() && layer.maskLinked) {
            if (!layer.maskPlacement && layer.mask.size() == QSize(1, 1)) {
                // A uniform 1 x 1 mask already covers any shape.
            } else if (!layer.maskPlacement) {
                const auto warpedMask = warpRaster(layer.mask, layer.transform, moved, true, 0, warped->crop);
                if (!warpedMask) return 0;
                newMask = warpedMask->image; newMaskPlacement.reset();
            } else {
                const auto maskCorners = layerCorners(*layer.maskPlacement); std::array<QPointF, 4> movedMask;
                for (int i = 0; i < 4; ++i) movedMask[size_t(i)] = groupWarp(maskCorners[size_t(i)]);
                const auto warpedMask = warpRaster(layer.mask, *layer.maskPlacement, movedMask, true, 255);
                if (!warpedMask) return 0;
                newMask = warpedMask->image; newMaskPlacement = warpedMask->placement;
            }
        } else if (!layer.mask.isNull() && !layer.maskPlacement) newMaskPlacement = layer.transform;
        results.push_back({index, warped->image, warped->placement, newMask, newMaskPlacement, false});
    }
    if (results.isEmpty()) return 0;
    for (const Result &result : results) {
        Layer &layer = target.layers[result.index];
        if (result.maskOnly) { layer.mask = result.mask; layer.maskPlacement = result.maskPlacement; }
        else {
            layer.image = result.image; layer.transform = result.transform; layer.mask = result.mask; layer.maskPlacement = result.maskPlacement; rasterizeLayer(layer);
            // The warped frame is plain pixels from now on (mac e234dd4); moving or scaling a movie layer keeps its link.
            layer.movie.reset();
        }
    }
    return int(results.size());
}

static QImage rasterizedScaled(const QImage &source, const LayerTransform &transform, double sx, double sy,
                               const QRectF &bounds, Sampling sampling, bool grayscale)
{
    QImage output(qMax(1, qCeil(bounds.width())), qMax(1, qCeil(bounds.height())),
                  grayscale ? QImage::Format_Grayscale8 : DeepImage::canonical(source).format());
    output.fill(grayscale ? Qt::black : Qt::transparent);
    QPainter painter(&output);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, sampling != Sampling::Nearest);
    painter.translate(-bounds.left(), -bounds.top()); painter.scale(sx, sy);
    painter.translate(transform.center()); painter.rotate(transform.rotation);
    painter.scale(transform.flipX ? -1 : 1, transform.flipY ? -1 : 1);
    painter.drawImage(QRectF(-transform.size.width() / 2, -transform.size.height() / 2,
                            transform.size.width(), transform.size.height()), source);
    return output;
}

bool EditorSession::resizeImage(const QSize &size, double resolution, Sampling sampling)
{
    if (!document_ || !validDocumentSize(size) || !std::isfinite(resolution) || resolution < 1 || resolution > 9600
        || qint64(size.width()) * size.height() > DocumentLimits::maxSurfacePixels) return false;
    const QSize old = document_->canvasSize;
    if (size == old && qFuzzyCompare(resolution, document_->resolution)) return false;
    const double sx = double(size.width()) / old.width(), sy = double(size.height()) / old.height();
    beginEdit(QStringLiteral("Image Size"));
    if (size != old) for (Layer &layer : document_->layers) {
        if (layer.effects) layer.effects = layer.effects->scaled(std::sqrt(sx * sy));
        // A movie stays a movie: its frames keep the movie's own pixels, as every other frame it shows will have, and only
        // the box they're drawn in is scaled (mac a6b56d1). Turned and then stretched more one way than the other it would
        // shear, which no box can hold: that becomes a still of its frame. Under half a pixel off, it doesn't show.
        if (layer.movie) {
            if (std::fmod(layer.transform.rotation, 180) == 0 || std::abs(sx - sy) * std::max(layer.transform.size.width(), layer.transform.size.height()) < .5) {
                const QPointF center = layer.transform.center();
                layer.transform.size = QSizeF(layer.transform.size.width() * sx, layer.transform.size.height() * sy);
                layer.transform.origin = QPointF(center.x() * sx - layer.transform.size.width() / 2, center.y() * sy - layer.transform.size.height() / 2);
                layer.transform.sampling = sampling;
                if (layer.maskPlacement) layer.maskPlacement = layer.maskPlacement->placing(layer.maskPlacement->unitToDocument() * QTransform::fromScale(sx, sy));
                continue;
            }
            layer.movie.reset();
        }
        const auto corners = layerCorners(layer.transform);
        double left = corners[0].x() * sx, right = left, top = corners[0].y() * sy, bottom = top;
        for (const QPointF &p : corners) { left = std::min(left, p.x() * sx); right = std::max(right, p.x() * sx); top = std::min(top, p.y() * sy); bottom = std::max(bottom, p.y() * sy); }
        const QRectF bounds(QPointF(std::floor(left), std::floor(top)), QPointF(std::ceil(right), std::ceil(bottom)));
        if (!layer.image.isNull()) layer.image = rasterizedScaled(layer.image, layer.transform, sx, sy, bounds, sampling, false);
        // A mask on its own placement keeps its pixels, and the placement scales with the canvas; any other mask is
        // resampled over the layer (a uniform 1 x 1 mask is resolution independent).
        if (layer.maskPlacement) layer.maskPlacement = layer.maskPlacement->placing(layer.maskPlacement->unitToDocument() * QTransform::fromScale(sx, sy));
        else if (!layer.mask.isNull() && layer.mask.size() != QSize(1, 1)) layer.mask = rasterizedScaled(layer.mask, layer.transform, sx, sy, bounds, sampling, true);
        if (!layer.image.isNull()) rasterizeLayer(layer);
        layer.transform.origin = bounds.topLeft(); layer.transform.size = bounds.size(); layer.transform.rotation = 0;
        layer.transform.flipX = false; layer.transform.flipY = false; layer.transform.sampling = sampling;
    }
    if (document_->selection && size != old) document_->selection = document_->selection->scaled(size, Qt::IgnoreAspectRatio,
        sampling == Sampling::Nearest ? Qt::FastTransformation : Qt::SmoothTransformation);
    if (size != old) {
        for (CanvasGuide &guide : document_->guides) guide = guide.scaled(sx, sy);
    }
    document_->canvasSize = size; document_->resolution = resolution;
    endEdit(); return true;
}

static LayerTransform mirroredTransform(LayerTransform value, bool horizontally, double axis)
{
    if (horizontally) {
        value.flipX = !value.flipX;
        value.origin.setX(2 * axis - value.center().x() - value.size.width() / 2);
    } else {
        value.flipY = !value.flipY;
        value.origin.setY(2 * axis - value.center().y() - value.size.height() / 2);
    }
    value.rotation = -value.rotation;
    return value;
}

bool EditorSession::rotateCanvas(bool clockwise)
{
    if (!document_) return false;
    const QSize old = document_->canvasSize;
    const auto turn = [&](LayerTransform t) {
        const QPointF center = t.center();
        const QPointF moved = clockwise ? QPointF(old.height()-center.y(),center.x()) : QPointF(center.y(),old.width()-center.x());
        t.origin = moved-QPointF(t.size.width()/2,t.size.height()/2);
        t.rotation = std::fmod(t.rotation+(clockwise?90:-90),360.0);
        return t;
    };
    beginEdit(clockwise ? QStringLiteral("Rotate Canvas 90° Clockwise") : QStringLiteral("Rotate Canvas 90° Counterclockwise"));
    for (auto &layer : document_->layers) {
        layer.transform=turn(layer.transform);
        if (layer.maskPlacement) layer.maskPlacement=turn(*layer.maskPlacement);
    }
    for (auto &g : document_->guides) {
        if (g.axis==CanvasGuide::Axis::Vertical) {
            g.axis=CanvasGuide::Axis::Horizontal;
            if (!clockwise) g.position=old.width()-g.position;
        } else {
            g.axis=CanvasGuide::Axis::Vertical;
            if (clockwise) g.position=old.height()-g.position;
        }
    }
    if (document_->selection) document_->selection=document_->selection->transformed(QTransform().rotate(clockwise?90:-90));
    document_->canvasSize.transpose();
    endEdit(); return true;
}

bool EditorSession::flipLayers(bool horizontally)
{
    if (!document_ || !activeLayer()) return false;
    QSet<QUuid> ids = selectedLayerIds_;
    if (ids.isEmpty()) ids.insert(activeLayer()->id);
    for (const QUuid &id : QSet<QUuid>(ids)) ids.unite(descendantIds(id));
    QVector<int> indices;
    QRectF bounds;
    for (int i = 0; i < document_->layers.size(); ++i) {
        const Layer &layer = document_->layers.at(i);
        // Only what shows and has pixels flips, as only that transforms (mac groupTransformMembers / canTransform).
        if (!ids.contains(layer.id) || layer.group || layer.image.isNull() || !LayerRenderer::effectivelyVisible(*document_, layer)) continue;
        indices.push_back(i);
        for (const QPointF &corner : layerCorners(layer.transform)) bounds |= QRectF(corner, QSizeF(0, 0));
    }
    if (indices.isEmpty()) return false;
    const bool group = indices.size() > 1 || activeLayer()->group;
    const double axis = group ? (horizontally ? bounds.center().x() : bounds.center().y())
                              : (horizontally ? document_->layers.at(indices.front()).transform.center().x()
                                              : document_->layers.at(indices.front()).transform.center().y());
    beginEdit(horizontally ? QStringLiteral("Flip Horizontal") : QStringLiteral("Flip Vertical"));
    for (int index : indices) {Layer &layer=document_->layers[index];const LayerTransform old=layer.transform;const std::optional<LayerTransform> mask=layer.maskPlacement;layer.transform=mirroredTransform(old,horizontally,axis);if(!layer.mask.isNull()&&layer.mask.size()!=QSize(1,1)){if(layer.maskLinked){if(mask)layer.maskPlacement=mask->following(old,layer.transform);else layer.maskPlacement.reset();}else layer.maskPlacement=mask.value_or(old);}}
    endEdit(); return true;
}

bool EditorSession::flipCanvas(bool horizontally)
{
    if (!document_) return false;
    const double axis = horizontally ? document_->canvasSize.width() / 2.0 : document_->canvasSize.height() / 2.0;
    beginEdit(horizontally ? QStringLiteral("Flip Canvas Horizontal") : QStringLiteral("Flip Canvas Vertical"));
    for (Layer &layer : document_->layers) {
        layer.transform = mirroredTransform(layer.transform, horizontally, axis);
        // A mask placed apart from its layer is part of the canvas too, and mirrors with it (mac LayerFlip.flipCanvas).
        if (layer.maskPlacement) layer.maskPlacement = mirroredTransform(*layer.maskPlacement, horizontally, axis);
    }
    for (CanvasGuide &guide : document_->guides) guide = guide.mirrored(horizontally, axis);
    if (document_->selection) document_->selection = document_->selection->flipped(
        horizontally ? Qt::Horizontal : Qt::Vertical);
    endEdit(); return true;
}

static QRect alphaBounds(const QImage &image)
{
    const QImage flat = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    size_t edges[4] = {};
    brush_alpha_bounds(flat.constBits(), size_t(flat.width()), size_t(flat.height()), size_t(flat.bytesPerLine()), edges);
    return edges[2] <= edges[0] || edges[3] <= edges[1] ? QRect() : QRect(int(edges[0]), int(edges[1]), int(edges[2] - edges[0]), int(edges[3] - edges[1]));
}

bool EditorSession::canMergeLayers() const
{
    const Layer *active = activeLayer();
    if (!document_ || !active) return false;
    if (selectedLayerIds_.size() > 1) {
        QSet<QUuid> rendered = selectedLayerIds_;
        for (const QUuid &id : selectedLayerIds_) rendered.unite(descendantIds(id));
        return std::any_of(document_->layers.cbegin(), document_->layers.cend(), [&rendered](const Layer &layer) { return rendered.contains(layer.id) && !layer.group; });
    }
    if (active->group) {
        const QSet<QUuid> rendered = descendantIds(active->id);
        return std::any_of(document_->layers.cbegin(), document_->layers.cend(), [&rendered](const Layer &layer) { return rendered.contains(layer.id) && !layer.group; });
    }
    const int activeIndex = indexOf(active->id);
    for (int i = activeIndex - 1; i >= 0; --i) if (document_->layers.at(i).parentId == active->parentId) return !document_->layers.at(i).group;
    return false;
}

QString EditorSession::mergeTitle() const
{
    const Layer *active = activeLayer();
    if (selectedLayerIds_.size() > 1) return QStringLiteral("Merge Layers");
    if (active && active->group) return QStringLiteral("Merge Group");
    return QStringLiteral("Merge Down");
}

bool EditorSession::mergeLayers()
{
    Layer *active = activeLayer();
    if (!document_ || !active) return false;
    const QVector<Layer> original = document_->layers;
    QSet<QUuid> rendered, removed;
    QString name, action;
    std::optional<QUuid> parent;
    QUuid anchor;
    if (selectedLayerIds_.size() > 1) {
        rendered = selectedLayerIds_;
        for (const QUuid &id : selectedLayerIds_) rendered.unite(descendantIds(id));
        // The result takes the name and place of the topmost selected layer, whichever is active (mac mergePlan).
        const Layer *top = active;
        for (const Layer &layer : original) if (selectedLayerIds_.contains(layer.id)) top = &layer;
        removed = rendered; name = top->name; parent = top->parentId; anchor = top->id; action = QStringLiteral("Merge Layers");
    } else if (active->group) {
        rendered = descendantIds(active->id); removed = rendered; removed.insert(active->id);
        name = active->name; parent = active->parentId; anchor = active->id; action = QStringLiteral("Merge Group");
    } else {
        const int activeIndex = indexOf(active->id); int below = -1;
        for (int i = activeIndex - 1; i >= 0; --i) if (original.at(i).parentId == active->parentId) { below = i; break; }
        if (below < 0 || original.at(below).group) return false;
        rendered = {original.at(below).id, active->id}; removed = rendered;
        name = original.at(below).name; parent = active->parentId; anchor = active->id; action = QStringLiteral("Merge Down");
    }
    bool hasPixels = false;
    for (const Layer &layer : original) if (rendered.contains(layer.id) && !layer.group) { hasPixels = true; break; }
    if (!hasPixels) return false;
    Document subset = *document_; subset.layers.clear(); subset.selection.reset();
    for (Layer layer : original) if (rendered.contains(layer.id)) {
        if (layer.parentId && !rendered.contains(*layer.parentId)) layer.parentId.reset();
        if (layer.maskSourceId && !rendered.contains(*layer.maskSourceId)) layer.maskSourceId.reset();
        subset.layers.push_back(std::move(layer));
    }
    const QImage full = LayerRenderer::flattened(subset);
    const QRect trim = alphaBounds(full);
    if (trim.isEmpty()) return false;
    Layer merged; merged.id = QUuid::createUuid(); merged.name = name; merged.parentId = parent;
    merged.image = full.copy(trim); merged.transform.origin = trim.topLeft(); merged.transform.size = trim.size();
    int slot = 0;
    for (; slot < original.size() && original.at(slot).id != anchor; ++slot) {}
    int insertion = slot;
    for (int i = 0; i < slot; ++i) if (removed.contains(original.at(i).id)) --insertion;
    beginEdit(action);
    QVector<Layer> next;
    for (Layer layer : original) if (!removed.contains(layer.id)) {
        if (layer.maskSourceId && removed.contains(*layer.maskSourceId)) layer.maskSourceId = merged.id;
        next.push_back(std::move(layer));
    }
    next.insert(std::clamp(insertion, 0, int(next.size())), merged);
    document_->layers = std::move(next); document_->activeLayerId = merged.id;
    selectedLayerIds_ = {merged.id}; maskSelected_ = false;
    endEdit(); return true;
}

bool EditorSession::flattenImage()
{
    if (!document_ || document_->layers.isEmpty()) return false;
    const QImage full = LayerRenderer::flattened(*document_);
    Layer merged; merged.id = QUuid::createUuid(); merged.name = QStringLiteral("Background");
    merged.image = full; merged.transform.size = document_->canvasSize;
    beginEdit(QStringLiteral("Flatten Image"));
    document_->layers = {merged}; document_->activeLayerId = merged.id;
    selectedLayerIds_ = {merged.id}; maskSelected_ = false;
    endEdit(); return true;
}

void EditorSession::selectLayer(const std::optional<QUuid> &id)
{
    if (!document_) return;
    if (id && indexOf(*id) < 0) return;
    if (document_->activeLayerId != id) maskSelected_ = false;
    document_->activeLayerId = id;
    selectedLayerIds_.clear();
    if (id) selectedLayerIds_.insert(*id);
}

void EditorSession::selectLayers(const QSet<QUuid> &ids, const std::optional<QUuid> &primary)
{
    if (!document_) return;
    QSet<QUuid> valid;
    for (const Layer &layer : document_->layers) if (ids.contains(layer.id)) valid.insert(layer.id);
    selectedLayerIds_ = valid;
    const std::optional<QUuid> next = primary && valid.contains(*primary) ? primary
        : valid.isEmpty() ? std::nullopt : std::optional<QUuid>(*valid.cbegin());
    if (document_->activeLayerId != next || valid.size() != 1) maskSelected_ = false;
    document_->activeLayerId = next;
}

void EditorSession::extendSelection(const QUuid &id)
{
    if (!document_ || indexOf(id) < 0) return;
    QSet<QUuid> ids = selectedLayerIds_;
    if (ids.isEmpty() && document_->activeLayerId) ids.insert(*document_->activeLayerId);
    if (ids.contains(id) && ids.size() > 1) {
        ids.remove(id);
        selectLayers(ids, document_->activeLayerId == id ? std::optional<QUuid>(*ids.cbegin()) : document_->activeLayerId);
    } else {
        ids.insert(id);
        selectLayers(ids, id);
    }
}

QString EditorSession::nextName(const QString &base) const
{
    QSet<QString> names;
    if (document_) for (const Layer &layer : document_->layers) names.insert(layer.name);
    int number = 1;
    while (names.contains(QStringLiteral("%1 %2").arg(base).arg(number))) ++number;
    return QStringLiteral("%1 %2").arg(base).arg(number);
}

int EditorSession::newLayerIndex() const
{
    if (!document_) return 0;
    int insertion = document_->activeLayerId ? indexOf(*document_->activeLayerId) + 1 : int(document_->layers.size());
    if (const Layer *active = activeLayer(); active && active->group) {
        const QSet<QUuid> descendants = descendantIds(active->id);
        for (int i = document_->layers.size() - 1; i >= 0; --i) if (descendants.contains(document_->layers.at(i).id)) { insertion = std::max(insertion, i + 1); break; }
    }
    return insertion;
}

void EditorSession::adoptClipping(const QUuid &id, QVector<Layer> &layers)
{
    int position = -1;
    for (int i = 0; i < layers.size(); ++i) if (layers.at(i).id == id) position = i;
    if (position < 0 || layers.at(position).group) return;
    QVector<int> siblings;
    for (int i = 0; i < layers.size(); ++i) if (layers.at(i).parentId == layers.at(position).parentId) siblings.push_back(i);
    const int index = int(siblings.indexOf(position));
    if (index <= 0 || index + 1 >= siblings.size()) return;
    const std::optional<QUuid> source = layers.at(siblings[index + 1]).maskSourceId;
    if (!source || *source == id) return;
    const Layer &below = layers.at(siblings[index - 1]);
    if (below.id == *source || below.maskSourceId == source) layers[position].maskSourceId = source;
}

void EditorSession::addBlankLayer()
{
    if (!document_ || document_->layers.size() >= 10000) return;
    Layer layer;
    layer.id = QUuid::createUuid();
    layer.name = nextName(QStringLiteral("Layer"));
    layer.transform.size = document_->canvasSize;
    if (const Layer *active = activeLayer()) layer.parentId = active->group ? document_->activeLayerId : active->parentId;
    const int insertion = newLayerIndex();
    beginEdit(QStringLiteral("New Blank Layer"));
    document_->layers.insert(insertion, layer);
    adoptClipping(layer.id, document_->layers);
    selectLayer(layer.id);
    endEdit();
}

void EditorSession::addGroup()
{
    if (!document_ || document_->layers.size() >= 10000) return;
    Layer group;
    group.id = QUuid::createUuid();
    group.name = nextName(QStringLiteral("Folder"));
    group.group = true;
    group.transform.size = document_->canvasSize;
    if (const Layer *active = activeLayer()) group.parentId = active->group ? document_->activeLayerId : active->parentId;
    const int insertion = document_->activeLayerId ? indexOf(*document_->activeLayerId) + 1 : document_->layers.size();
    beginEdit(QStringLiteral("New Folder"));
    document_->layers.insert(insertion, group);
    selectLayer(group.id);
    endEdit();
}

bool EditorSession::canSaveAdjustment(AdjustmentKind kind) const
{
    Q_UNUSED(kind);
    return bool(document_);
}

bool EditorSession::canSaveAdjustment(const QString &kind) const
{
    const auto optKind = adjustmentKindFromString(kind);
    return optKind.has_value() && canSaveAdjustment(*optKind);
}

bool EditorSession::addAdjustment(const QString &kind, const QJsonObject &settings)
{
    const auto optKind = adjustmentKindFromString(kind);
    if (!document_ || document_->layers.size() >= 10000 || !optKind) return false;
    if (!canSaveAdjustment(*optKind)) return false;

    Layer layer; layer.id = QUuid::createUuid(); layer.name = kind; layer.transform.size = document_->canvasSize;
    layer.adjustment = settings;
    if (kind == QStringLiteral("Grain") && !layer.adjustment.contains(QStringLiteral("grainSettings"))) {
        layer.adjustment.insert(QStringLiteral("grainSettings"), QJsonObject{{QStringLiteral("amount"), 25.0},
            {QStringLiteral("size"), 1.5}, {QStringLiteral("roughness"), 50.0},
            {QStringLiteral("seed"), double(QRandomGenerator::global()->generate())}});
    } else if (kind == QStringLiteral("Gradient Map") && !layer.adjustment.contains(QStringLiteral("gradientMapSettings"))) {
        layer.adjustment.insert(QStringLiteral("gradientMapSettings"), QJsonObject{
            {QStringLiteral("shadows"), QJsonObject{{QStringLiteral("red"), 0.0}, {QStringLiteral("green"), 0.0}, {QStringLiteral("blue"), 0.0}}},
            {QStringLiteral("highlights"), QJsonObject{{QStringLiteral("red"), 1.0}, {QStringLiteral("green"), 1.0}, {QStringLiteral("blue"), 1.0}}},
            {QStringLiteral("reversed"), false}
        });
    } else if (kind == QStringLiteral("Black & White") && !layer.adjustment.contains(QStringLiteral("blackWhiteSettings"))) {
        layer.adjustment.insert(QStringLiteral("blackWhiteSettings"), QJsonObject{
            {QStringLiteral("reds"), 40.0}, {QStringLiteral("yellows"), 60.0}, {QStringLiteral("greens"), 40.0},
            {QStringLiteral("cyans"), 60.0}, {QStringLiteral("blues"), 20.0}, {QStringLiteral("magentas"), 80.0},
            {QStringLiteral("tint"), false}, {QStringLiteral("tintHue"), 40.0}, {QStringLiteral("tintSaturation"), 20.0}
        });
    } else if (kind == QStringLiteral("Color Balance") && !layer.adjustment.contains(QStringLiteral("colorBalanceSettings"))) {
        layer.adjustment.insert(QStringLiteral("colorBalanceSettings"), QJsonObject{
            {QStringLiteral("shadowCyanRed"), 0.0}, {QStringLiteral("shadowMagentaGreen"), 0.0}, {QStringLiteral("shadowYellowBlue"), 0.0},
            {QStringLiteral("midCyanRed"), 0.0}, {QStringLiteral("midMagentaGreen"), 0.0}, {QStringLiteral("midYellowBlue"), 0.0},
            {QStringLiteral("highlightCyanRed"), 0.0}, {QStringLiteral("highlightMagentaGreen"), 0.0}, {QStringLiteral("highlightYellowBlue"), 0.0},
            {QStringLiteral("preserveLuminosity"), true}
        });
    } else if (kind == QStringLiteral("Gaussian Blur") && !layer.adjustment.contains(QStringLiteral("blurRadius"))) {
        layer.adjustment.insert(QStringLiteral("blurRadius"), 10.0);
    } else if (kind == QStringLiteral("Motion Blur")) {
        if (!layer.adjustment.contains(QStringLiteral("motionAngle"))) layer.adjustment.insert(QStringLiteral("motionAngle"), 0.0);
        if (!layer.adjustment.contains(QStringLiteral("motionDistance"))) layer.adjustment.insert(QStringLiteral("motionDistance"), 10.0);
    } else if (kind == QStringLiteral("Add Noise")) {
        if (!layer.adjustment.contains(QStringLiteral("noiseAmount"))) layer.adjustment.insert(QStringLiteral("noiseAmount"), 10.0);
        if (!layer.adjustment.contains(QStringLiteral("noiseGaussian"))) layer.adjustment.insert(QStringLiteral("noiseGaussian"), false);
        if (!layer.adjustment.contains(QStringLiteral("noiseMonochromatic"))) layer.adjustment.insert(QStringLiteral("noiseMonochromatic"), false);
        if (!layer.adjustment.contains(QStringLiteral("noiseSeed"))) layer.adjustment.insert(QStringLiteral("noiseSeed"), double(QRandomGenerator::global()->generate()));
    }
    // Vignette, Lens Effects, Tonal Contrast, Sharpen and Reduce Noise keep their settings in an object of their own
    // inside filterLayerSettings (mac FilterLayerSettings, versions 18, 19 and 21), starting at the filter's defaults.
    if (adjustmentKindVersion(*optKind) >= 18) {
        QJsonObject filter = layer.adjustment.value(QStringLiteral("filterLayerSettings")).toObject();
        const auto ensure = [&](const QString &key, const QJsonObject &defaults) { if (!filter.contains(key)) filter.insert(key, defaults); };
        if (*optKind == AdjustmentKind::Vignette) ensure(QStringLiteral("vignette"), VignetteLayerSettings().json());
        if (*optKind == AdjustmentKind::TonalContrast) ensure(QStringLiteral("tonal"), TonalLayerSettings().json());
        if (*optKind == AdjustmentKind::LensEffects) ensure(QStringLiteral("lens"), lensSettingsJson(LensEffectSettings()));
        if (*optKind == AdjustmentKind::Sharpen) ensure(QStringLiteral("sharpen"), SharpenSettings().json());
        if (*optKind == AdjustmentKind::ReduceNoise) ensure(QStringLiteral("reduceNoise"), ReduceNoiseSettings().json());
        layer.adjustment.insert(QStringLiteral("filterLayerSettings"), filter);
    }
    if (isVersion16Adjustment(*optKind) && !layer.adjustment.contains("filterLayerSettings")) {
        const double w = document_->canvasSize.width(), h = document_->canvasSize.height();
        layer.adjustment.insert("filterLayerSettings", QJsonObject{{"progressiveStart", QJsonArray{w / 2, h * .35}},
            {"progressiveEnd", QJsonArray{w / 2, h}}, {"rgbSplitCenter", QJsonArray{w / 2, h / 2}},
            {"rgbSplitReach", std::max(1.0, std::hypot(w, h) / 2)}});
    }
    layer.adjustment.insert(QStringLiteral("kind"), kind);
    if (const Layer *active = activeLayer()) layer.parentId = active->group ? document_->activeLayerId : active->parentId;
    const int insertion = document_->activeLayerId ? indexOf(*document_->activeLayerId) + 1 : document_->layers.size();
    beginEdit(QStringLiteral("New %1 Adjustment").arg(kind));
    if (isVersion16Adjustment(*optKind)) document_->formatVersion = std::max(document_->formatVersion, 16);
    if (isVersion9Adjustment(*optKind)) {
        document_->formatVersion = std::max(document_->formatVersion, 9);
    }
    document_->layers.insert(insertion, layer);
    selectLayer(layer.id);
    endEdit();
    return true;
}

bool EditorSession::updateAdjustment(const QUuid &id, const QJsonObject &settings, const QString &historyName)
{
    // Only a kind the renderer knows: an unknown one could not be drawn or saved.
    const int index = indexOf(id); if (index < 0 || document_->layers.at(index).adjustment.isEmpty()
        || !adjustmentKindFromString(settings.value(QStringLiteral("kind")).toString())) return false;
    if (document_->layers.at(index).adjustment == settings) return true;
    beginEdit(historyName);
    const auto optKind = adjustmentKindFromString(settings.value(QStringLiteral("kind")).toString());
    if (optKind && isVersion9Adjustment(*optKind)) {
        document_->formatVersion = std::max(document_->formatVersion, 9);
    }
    document_->layers[index].adjustment = settings;
    endEdit();
    return true;
}

bool EditorSession::previewAdjustment(const QUuid &id, const QJsonObject &settings)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0 || document_->layers.at(index).adjustment.isEmpty()
        || !adjustmentKindFromString(settings.value(QStringLiteral("kind")).toString())) return false;
    document_->layers[index].adjustment = settings;
    advanceRevision();
    return true;
}

bool EditorSession::previewLayerEffects(const QUuid &id, const std::optional<LayerEffects> &effects)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    document_->layers[index].effects = effects;
    advanceRevision();
    return true;
}

bool EditorSession::previewLayerImage(const QUuid &id, const QImage &image)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    document_->layers[index].image = image;
    advanceRevision();
    return true;
}

bool EditorSession::rollbackLayer(const QUuid &id, const Layer &originalLayer)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    document_->layers[index] = originalLayer;
    advanceRevision();
    return true;
}

bool EditorSession::rollbackLayerImage(const QUuid &id, const QImage &originalImage)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    document_->layers[index].image = originalImage;
    advanceRevision();
    return true;
}

bool EditorSession::previewCameraRaw(const QUuid &id, const CameraRawSettings &settings,
                                    CameraRawClipping clipping)
{
    if (!document_) return false;
    const int index = indexOf(id);
    if (index < 0) return false;
    const Layer &layer = document_->layers.at(index);
    if (layer.group || layer.image.isNull()) return false;
    const QImage graded = RasterOperations::cameraRaw(layer.image, settings, clipping);
    return previewLayerImage(id, graded);
}

QSet<QUuid> EditorSession::descendantIds(const QUuid &id) const

{
    QSet<QUuid> result;
    if (!document_) return result;
    QVector<QUuid> pending{id};
    while (!pending.isEmpty()) {
        const QUuid parent = pending.takeLast();
        for (const Layer &layer : document_->layers) if (layer.parentId == parent && !result.contains(layer.id)) {
            result.insert(layer.id);
            pending.push_back(layer.id);
        }
    }
    return result;
}

void EditorSession::deleteIds(const QSet<QUuid> &ids, const QString &historyName)
{
    if (!document_ || ids.isEmpty()) return;
    QSet<QUuid> removed = ids;
    for (const QUuid &id : ids) removed.unite(descendantIds(id));
    const std::optional<QUuid> active = document_->activeLayerId;
    const bool activeRemoved = active && removed.contains(*active);
    // Deleting the active layer hands the selection to the layer that takes its place (mac finishDeletingLayer).
    int reference = active ? indexOf(*active) : -1;
    if (!activeRemoved) {
        // Not the active layer that goes: it stays active, as it was.
    } else {
        for (int i = 0; i < document_->layers.size(); ++i) if (removed.contains(document_->layers.at(i).id)) { reference = std::min(reference, i); break; }
    }
    beginEdit(historyName);
    for (int i = document_->layers.size() - 1; i >= 0; --i) if (removed.contains(document_->layers.at(i).id)) document_->layers.removeAt(i);
    for (Layer &layer : document_->layers) if (layer.maskSourceId && removed.contains(*layer.maskSourceId)) layer.maskSourceId.reset();
    if (document_->layers.isEmpty()) { document_->activeLayerId.reset(); selectedLayerIds_.clear(); }
    else if (activeRemoved || !active) {
        selectedLayerIds_.clear();
        reference = std::clamp(reference, 0, int(document_->layers.size()) - 1);
        document_->activeLayerId = document_->layers.at(reference).id;
        selectedLayerIds_.insert(*document_->activeLayerId);
    } else {
        selectedLayerIds_.clear();
        selectedLayerIds_.insert(*active);
    }
    endEdit();
}

void EditorSession::deleteActiveLayer()
{
    if (document_ && document_->activeLayerId) deleteIds({*document_->activeLayerId}, QStringLiteral("Delete Layer"));
}

void EditorSession::deleteSelectedLayers()
{
    deleteSelectedLayers(false);
}

QSet<QUuid> EditorSession::selectedDeletionLiveMaskDependents() const
{
    QSet<QUuid> result; if (!document_) return result;
    QSet<QUuid> removed = selectedLayerIds_; if (removed.isEmpty() && document_->activeLayerId) removed.insert(*document_->activeLayerId);
    const QSet<QUuid> roots = removed; for (const QUuid &id : roots) removed.unite(descendantIds(id));
    for (const Layer &layer : document_->layers) if (!removed.contains(layer.id) && layer.maskSourceId && removed.contains(*layer.maskSourceId)) result.insert(layer.id);
    return result;
}

void EditorSession::deleteSelectedLayers(bool bakeLiveMasks)
{
    if (bakeLiveMasks && document_) {
        const QSet<QUuid> targets = selectedDeletionLiveMaskDependents();
        if (!targets.isEmpty()) {
            beginEdit(QStringLiteral("Bake and Delete Layers"));
            for (Layer &layer : document_->layers) if (targets.contains(layer.id)) {
                if (layer.image.isNull() || !layer.adjustment.isEmpty()) { layer.maskSourceId.reset(); continue; }
                // Only the live coverage goes into the pixels, in the layer's own grid; its raster mask, effects and
                // transform stay (mac LiveMaskBaker), so its look is unchanged once the source is gone.
                const QImage baked = LayerRenderer::bakeLiveMask(*document_, layer);
                if (!baked.isNull()) { layer.image = baked; rasterizeLayer(layer); }
                layer.maskSourceId.reset();
            }
            if (selectedLayerIds_.size() <= 1) deleteActiveLayer(); else deleteIds(selectedLayerIds_, QStringLiteral("Delete Layers"));
            endEdit(); return;
        }
    }
    if (selectedLayerIds_.size() <= 1) deleteActiveLayer();
    else deleteIds(selectedLayerIds_, QStringLiteral("Delete Layers"));
}

void EditorSession::renameLayer(const QUuid &id, const QString &name)
{
    const QString trimmed = name.trimmed();
    const int index = indexOf(id);
    if (index < 0 || trimmed.isEmpty() || trimmed.toUtf8().size() > 16384 || document_->layers.at(index).name == trimmed) return;
    beginEdit(QStringLiteral("Rename Layer"));
    document_->layers[index].name = trimmed;
    endEdit();
}

std::optional<QVector<QUuid>> EditorSession::hiddenClippingStack(const QUuid &id) const
{
    const int index = indexOf(id);
    if (index < 0 || !document_->layers.at(index).maskSourceId) return std::nullopt;
    const Layer &layer = document_->layers.at(index);
    const int baseIndex = indexOf(*layer.maskSourceId);
    if (baseIndex < 0) return std::nullopt;
    const Layer &base = document_->layers.at(baseIndex);
    if (base.parentId != layer.parentId || base.visible) return std::nullopt;
    QVector<QUuid> stack{base.id};
    for (const Layer &l : document_->layers) if (l.maskSourceId == base.id && l.parentId == base.parentId) stack.push_back(l.id);
    return stack;
}

void EditorSession::toggleLayerVisibility(const QUuid &id)
{
    const int index = indexOf(id);
    if (index < 0) return;
    if (const auto stack = hiddenClippingStack(id)) {
        beginEdit(QStringLiteral("Show Layers"));
        for (const QUuid &member : *stack) document_->layers[indexOf(member)].visible = true;
        endEdit();
        return;
    }
    beginEdit(document_->layers.at(index).visible ? QStringLiteral("Hide Layer") : QStringLiteral("Show Layer"));
    document_->layers[index].visible = !document_->layers.at(index).visible;
    endEdit();
}

void EditorSession::setLayerOpacity(const QUuid &id, double opacity)
{
    const int index = indexOf(id);
    opacity = std::clamp(opacity, 0.0, 1.0);
    if (index < 0 || qFuzzyCompare(document_->layers.at(index).opacity, opacity)) return;
    beginEdit(QStringLiteral("Layer Opacity"));
    if (document_->layers.at(index).group && opacity < 0.999999) {
        document_->formatVersion = std::max(document_->formatVersion, 8);
    }
    document_->layers[index].opacity = opacity;
    endEdit();
}

void EditorSession::setSelectedLayersOpacity(double opacity)
{
    if (!document_ || !std::isfinite(opacity)) return;
    opacity = std::clamp(opacity, 0.0, 1.0);
    QSet<QUuid> ids = selectedLayerIds_;
    if (ids.isEmpty() && document_->activeLayerId) ids.insert(*document_->activeLayerId);
    QVector<int> changed;
    for (int i = 0; i < document_->layers.size(); ++i) {
        const Layer &layer = document_->layers.at(i);
        // A selected folder takes the value too, dimming its contents on top of their own opacity (mac 1.1.6).
        if (ids.contains(layer.id) && !qFuzzyCompare(layer.opacity, opacity)) changed.push_back(i);
    }
    if (changed.isEmpty()) return;
    beginEdit(QStringLiteral("Layer Opacity"));
    for (int index : changed) {
        if (document_->layers.at(index).group && opacity < 0.999999) document_->formatVersion = std::max(document_->formatVersion, 8);
        document_->layers[index].opacity = opacity;
    }
    endEdit();
}

void EditorSession::setLayerBlendMode(const QUuid &id, BlendMode mode)
{
    const int index = indexOf(id);
    if (index < 0 || document_->layers.at(index).blendMode == mode) return;
    beginEdit(QStringLiteral("Layer Blend Mode"));
    document_->layers[index].blendMode = mode;
    endEdit();
}

bool EditorSession::canMoveActiveLayer(int offset) const
{
    const Layer *active = activeLayer();
    if (!active || !document_) return false;
    QVector<QUuid> siblings;
    for (const Layer &layer : document_->layers) if (layer.parentId == active->parentId) siblings.push_back(layer.id);
    const int index = siblings.indexOf(active->id);
    return index >= 0 && index + offset >= 0 && index + offset < siblings.size();
}

void EditorSession::moveActiveLayer(int offset)
{
    if (!canMoveActiveLayer(offset) || !document_->activeLayerId) return;
    const Layer *active = activeLayer();
    QVector<QUuid> siblings;
    for (const Layer &layer : document_->layers) if (layer.parentId == active->parentId) siblings.push_back(layer.id);
    const int siblingIndex = siblings.indexOf(active->id);
    const int a = indexOf(active->id), b = indexOf(siblings.at(siblingIndex + offset));
    beginEdit(QStringLiteral("Reorder Layers"));
    document_->layers.swapItemsAt(a, b);
    endEdit();
}

bool EditorSession::reorderLayers(const QVector<int> &topFirstRows, int destination)
{
    if (!document_ || topFirstRows.isEmpty() || destination < 0 || destination > document_->layers.size()) return false;
    QVector<Layer> topFirst(document_->layers.crbegin(), document_->layers.crend());
    QVector<int> rows = topFirstRows;
    std::sort(rows.begin(), rows.end());
    for (int row : rows) if (row < 0 || row >= topFirst.size()) return false;
    QVector<Layer> moved;
    for (int i = rows.size() - 1; i >= 0; --i) moved.prepend(topFirst.takeAt(rows.at(i)));
    int adjusted = destination;
    for (int row : rows) if (row < destination) --adjusted;
    adjusted = std::clamp(adjusted, 0, int(topFirst.size()));
    for (int i = 0; i < moved.size(); ++i) topFirst.insert(adjusted + i, moved.at(i));
    QVector<Layer> bottomFirst(topFirst.crbegin(), topFirst.crend());
    if (bottomFirst == document_->layers) return false;
    beginEdit(QStringLiteral("Reorder Layers"));
    document_->layers = std::move(bottomFirst);
    endEdit();
    return true;
}

bool EditorSession::canPlaceLayer(const QUuid &id, const std::optional<QUuid> &parent) const
{
    if (indexOf(id) < 0) return false;
    if (!parent) return true;
    const int parentIndex = indexOf(*parent);
    return *parent != id && parentIndex >= 0 && document_->layers.at(parentIndex).group && !descendantIds(id).contains(*parent);
}

bool EditorSession::moveActiveLayerOutOfGroup()
{
    const Layer *layer = activeLayer(); if (!document_ || !layer || !layer->parentId) return false;
    const QUuid id = layer->id, parentId = *layer->parentId;
    const Layer *group = nullptr; for (const Layer &candidate : document_->layers) if (candidate.id == parentId) { group = &candidate; break; }
    if (!group) return false;
    return placeLayer(id, group->parentId, group->id);
}

bool EditorSession::canUngroupLayers() const
{
    const Layer *layer = activeLayer();
    return document_ && layer && layer->group;
}

// Reverses Group Layers (mac 1318f1e): the folder's direct children take its place among its own siblings, in the
// order they had inside it, and the folder goes. Its own opacity, blend mode, mask and effects go with it, as
// Photoshop's Ungroup does. Clipping between two of its own layers survives; clipping that no longer makes sense
// (a clipped layer whose base is no longer its sibling right below it) is released.
void EditorSession::ungroupLayers()
{
    if (!canUngroupLayers()) return;
    const QUuid groupId = *document_->activeLayerId;
    const int groupIndex = indexOf(groupId);
    if (groupIndex < 0) return;
    const std::optional<QUuid> newParent = document_->layers.at(groupIndex).parentId;
    QVector<Layer> layers;
    QSet<QUuid> childIds;
    std::optional<QUuid> firstChild;
    QVector<Layer> children;
    for (const Layer &layer : document_->layers) if (layer.parentId == groupId) children.append(layer);
    for (Layer &child : children) { child.parentId = newParent; childIds.insert(child.id); if (!firstChild) firstChild = child.id; }
    for (const Layer &layer : document_->layers) {
        if (layer.id == groupId) layers += children;           // spliced in where the folder sat
        else if (!childIds.contains(layer.id)) layers.append(layer);
    }
    // Release clipping that no longer makes sense: a clipped layer stays clipped only when every sibling between it and
    // its base (in the same folder) is clipped to that base too.
    for (int i = 0; i < layers.size(); ++i) {
        Layer &layer = layers[i];
        if (!layer.maskSourceId) continue;
        bool keep = false;
        for (int j = i - 1; j >= 0; --j) {
            if (layers.at(j).parentId != layer.parentId) continue;
            if (layers.at(j).id == *layer.maskSourceId) { keep = !layers.at(j).maskSourceId; break; }
            if (layers.at(j).maskSourceId != layer.maskSourceId) break;
        }
        if (!keep) layer.maskSourceId.reset();
    }
    beginEdit(QStringLiteral("Ungroup Layers"));
    document_->layers = layers;
    selectLayers(childIds, firstChild);
    endEdit();
}

bool EditorSession::canEditEffects() const
{
    if (!document_ || !document_->activeLayerId) return false;
    const int idx = indexOf(*document_->activeLayerId);
    if (idx < 0 || idx >= document_->layers.size()) return false;
    const Layer &l = document_->layers[idx];
    return !l.group && l.adjustment.isEmpty() && !l.image.isNull();
}

std::optional<LayerEffects> EditorSession::activeLayerEffects() const
{
    if (!document_ || !document_->activeLayerId) return std::nullopt;
    return layerEffects(*document_->activeLayerId);
}

std::optional<LayerEffects> EditorSession::layerEffects(const QUuid &id) const
{
    if (!document_) return std::nullopt;
    const int idx = indexOf(id);
    if (idx < 0 || idx >= document_->layers.size()) return std::nullopt;
    return document_->layers[idx].effects;
}

bool EditorSession::setLayerEffects(const QUuid &id, const LayerEffects &effects, const QString &historyName)
{
    if (!document_ || !effects.isValid()) return false;
    const int idx = indexOf(id);
    if (idx < 0 || idx >= document_->layers.size()) return false;
    const Layer &layer = document_->layers.at(idx);
    if (layer.group || !layer.adjustment.isEmpty() || layer.image.isNull()) return false;

    const std::optional<LayerEffects> newEffects = effects.isEmpty() ? std::nullopt : std::optional<LayerEffects>(effects);
    if (layer.effects == newEffects) return true;

    beginEdit(historyName.isEmpty() ? QStringLiteral("Layer Effects") : historyName);
    document_->layers[idx].effects = newEffects;
    // Fill is a version 24 effect (mac bae2e81); the edit's undo puts the older version back.
    if (newEffects && newEffects->fill) document_->formatVersion = std::max(document_->formatVersion, 24);
    endEdit();
    return true;
}

bool EditorSession::addLayerEffect(const QUuid &id, LayerEffectKind kind)
{
    if (!document_ || !canEditEffects()) return false;
    const int idx = indexOf(id);
    if (idx < 0 || idx >= document_->layers.size()) return false;
    const LayerEffects eff = withAddedEffect(document_->layers[idx].effects.value_or(LayerEffects()), kind);
    const QString name = QStringLiteral("Add ") + layerEffectKindToString(kind);
    return setLayerEffects(id, eff, name);
}

LayerEffects EditorSession::withAddedEffect(LayerEffects eff, LayerEffectKind kind)
{
    eff.setEnabled(kind, true);
    switch (kind) {
    case LayerEffectKind::Stroke:
        if (!eff.stroke) {
            StrokeEffect s;
            s.enabled = true;
            s.size = 3.0;
            s.inside = false;
            eff.stroke = s;
        }
        break;
    case LayerEffectKind::DropShadow:
        if (!eff.shadow) {
            ShadowEffect s;
            s.enabled = true;
            eff.shadow = s;
        }
        break;
    case LayerEffectKind::ColorOverlay:
        if (!eff.colorOverlay) {
            ColorOverlayEffect s;
            s.enabled = true;
            eff.colorOverlay = s;
        }
        break;
    case LayerEffectKind::InnerShadow:
        if (!eff.innerShadow) {
            InnerShadowEffect s;
            s.enabled = true;
            eff.innerShadow = s;
        }
        break;
    case LayerEffectKind::OuterGlow:
        if (!eff.outerGlow) {
            OuterGlowEffect s;
            s.enabled = true;
            eff.outerGlow = s;
        }
        break;
    case LayerEffectKind::InnerGlow:
        if (!eff.innerGlow) {
            InnerGlowEffect s;
            s.enabled = true;
            eff.innerGlow = s;
        }
        break;
    case LayerEffectKind::Fill:
        if (!eff.fill) eff.fill = FillEffect();
        break;
    }
    return eff;
}

bool EditorSession::toggleLayerEffect(const QUuid &id, LayerEffectKind kind)
{
    if (!document_) return false;
    const int idx = indexOf(id);
    if (idx < 0 || idx >= document_->layers.size()) return false;
    Layer &layer = document_->layers[idx];
    if (!layer.effects) return false;
    LayerEffects eff = *layer.effects;
    const bool enabled = eff.isEnabled(kind);
    eff.setEnabled(kind, !enabled);
    const QString name = (enabled ? QStringLiteral("Hide ") : QStringLiteral("Show ")) + layerEffectKindToString(kind);
    return setLayerEffects(id, eff, name);
}

bool EditorSession::removeLayerEffect(const QUuid &id, LayerEffectKind kind)
{
    if (!document_) return false;
    const int idx = indexOf(id);
    if (idx < 0 || idx >= document_->layers.size()) return false;
    Layer &layer = document_->layers[idx];
    if (!layer.effects) return false;
    LayerEffects eff = *layer.effects;
    eff.remove(kind);
    const QString name = QStringLiteral("Remove ") + layerEffectKindToString(kind);
    return setLayerEffects(id, eff, name);
}

bool EditorSession::canCopyLayerEffect(LayerEffectKind kind, const QUuid &sourceId, const QUuid &targetId) const
{
    if (!document_ || sourceId == targetId || !canEditLayers()) return false;
    const int srcIdx = indexOf(sourceId);
    const int dstIdx = indexOf(targetId);
    if (srcIdx < 0 || dstIdx < 0) return false;
    const Layer &srcLayer = document_->layers.at(srcIdx);
    const Layer &dstLayer = document_->layers.at(dstIdx);
    if (!srcLayer.effects || !srcLayer.effects->contains(kind)) return false;
    if (dstLayer.group || !dstLayer.adjustment.isEmpty() || (dstLayer.image.isNull() && !dstLayer.text && dstLayer.shape.isEmpty())) return false;
    return true;
}

bool EditorSession::copyLayerEffect(LayerEffectKind kind, const QUuid &sourceId, const QUuid &targetId)
{
    if (!canCopyLayerEffect(kind, sourceId, targetId)) return false;
    const int srcIdx = indexOf(sourceId);
    const int dstIdx = indexOf(targetId);
    if (srcIdx < 0 || dstIdx < 0) return false;
    const Layer &srcLayer = document_->layers.at(srcIdx);
    const Layer &dstLayer = document_->layers.at(dstIdx);
    LayerEffects dstEffects = dstLayer.effects.value_or(LayerEffects());
    switch (kind) {
    case LayerEffectKind::Stroke: dstEffects.stroke = srcLayer.effects->stroke; break;
    case LayerEffectKind::DropShadow: dstEffects.shadow = srcLayer.effects->shadow; break;
    case LayerEffectKind::ColorOverlay: dstEffects.colorOverlay = srcLayer.effects->colorOverlay; break;
    case LayerEffectKind::InnerShadow: dstEffects.innerShadow = srcLayer.effects->innerShadow; break;
    case LayerEffectKind::OuterGlow: dstEffects.outerGlow = srcLayer.effects->outerGlow; break;
    case LayerEffectKind::InnerGlow: dstEffects.innerGlow = srcLayer.effects->innerGlow; break;
    case LayerEffectKind::Fill: dstEffects.fill = srcLayer.effects->fill; break;
    }
    return setLayerEffects(targetId, dstEffects, QStringLiteral("Copy ") + layerEffectKindToString(kind));
}

bool EditorSession::copyAllLayerEffects(const QUuid &sourceId, const QUuid &targetId)
{
    if (!document_ || sourceId == targetId) return false;
    const int srcIdx = indexOf(sourceId);
    const int dstIdx = indexOf(targetId);
    if (srcIdx < 0 || dstIdx < 0) return false;
    const Layer &srcLayer = document_->layers[srcIdx];
    Layer &dstLayer = document_->layers[dstIdx];
    if (!srcLayer.effects) return false;
    if (dstLayer.group || !dstLayer.adjustment.isEmpty() || dstLayer.image.isNull()) return false;
    return setLayerEffects(targetId, *srcLayer.effects, QStringLiteral("Copy Layer Effects"));
}

bool EditorSession::clearLayerEffects(const QUuid &id)
{
    return setLayerEffects(id, LayerEffects(), QStringLiteral("Clear Layer Effects"));
}

void EditorSession::restore(const DocumentHistory::Snapshot &snapshot)
{
    const bool keepMaskTarget = maskSelected_ && document_ && document_->activeLayerId == snapshot.activeLayerId;
    document_ = snapshot.document ? std::make_shared<Document>(*snapshot.document) : nullptr;
    advanceRevision();
    selectedLayerIds_.clear();
    if (document_ && snapshot.activeLayerId) {
        document_->activeLayerId = snapshot.activeLayerId;
        selectedLayerIds_.insert(*snapshot.activeLayerId);
    }
    const Layer *layer = activeLayer();
    maskSelected_ = keepMaskTarget && layer && !layer->mask.isNull();
}

void EditorSession::undo()
{
    if (const auto value = history_.undo()) restore(*value);
}

void EditorSession::redo()
{
    if (const auto value = history_.redo()) restore(*value);
}

bool EditorSession::canClearGuides() const
{
    return document_ && !document_->guides.isEmpty();
}

bool EditorSession::canEditGuides() const
{
    return document_ != nullptr && !locksGuides_;
}

QVector<CanvasGuide> EditorSession::displayedGuides() const
{
    QVector<CanvasGuide> guides = document_ ? document_->guides : QVector<CanvasGuide>{};
    if (!guideDrag_) return guides;
    CanvasGuide current;
    current.id = guideDrag_->id;
    current.axis = guideDrag_->axis;
    current.position = guideDrag_->position;
    bool found = false;
    for (int i = 0; i < guides.size(); ++i) {
        if (guides[i].id == guideDrag_->id) {
            guides[i] = current;
            found = true;
            break;
        }
    }
    if (!found && guideDrag_->isNew) {
        guides.append(current);
    }
    return guides;
}

std::optional<CanvasGuide> EditorSession::hitGuide(const QPointF &docPoint, double tolerance) const
{
    if (!showsGuides_ || locksGuides_ || !document_) return std::nullopt;
    std::optional<CanvasGuide> best;
    double bestDist = tolerance + 1.0;
    for (const CanvasGuide &guide : displayedGuides()) {
        const double dist = (guide.axis == CanvasGuide::Axis::Vertical)
            ? std::abs(docPoint.x() - guide.position)
            : std::abs(docPoint.y() - guide.position);
        if (dist <= tolerance && dist < bestDist) {
            best = guide;
            bestDist = dist;
        }
    }
    return best;
}

void EditorSession::beginGuideCreation(CanvasGuide::Axis axis, double position)
{
    extrasHideGuides_ = false;   // making a guide brings the guides back from Show Extras (mac 9cd704d)
    if (!canEditGuides()) return;
    showsGuides_ = true;
    GuideDrag drag;
    drag.id = QUuid::createUuid();
    drag.axis = axis;
    drag.position = snappedGuidePosition(position, axis, std::nullopt);
    drag.isNew = true;
    drag.original = std::nullopt;
    guideDrag_ = drag;
}

void EditorSession::beginGuideMove(const CanvasGuide &guide)
{
    if (!canEditGuides()) return;
    GuideDrag drag;
    drag.id = guide.id;
    drag.axis = guide.axis;
    drag.position = guide.position;
    drag.isNew = false;
    drag.original = guide.position;
    guideDrag_ = drag;
}

void EditorSession::moveGuideDrag(double position)
{
    if (!guideDrag_) return;
    guideDrag_->position = snappedGuidePosition(position, guideDrag_->axis, guideDrag_->id);
}

void EditorSession::finishGuideDrag(bool deleteGuide)
{
    if (!guideDrag_ || !document_) {
        guideDrag_ = std::nullopt;
        return;
    }
    const GuideDrag drag = *guideDrag_;
    guideDrag_ = std::nullopt;

    if (deleteGuide) {
        if (drag.isNew) return;
        beginEdit(QStringLiteral("Delete Guide"));
        for (auto it = document_->guides.begin(); it != document_->guides.end(); ) {
            if (it->id == drag.id) it = document_->guides.erase(it);
            else ++it;
        }
        endEdit();
        return;
    }

    if (drag.isNew) {
        beginEdit(QStringLiteral("New Guide"));
        if (document_->formatVersion < 8) document_->formatVersion = 8;
        CanvasGuide guide;
        guide.id = drag.id;
        guide.axis = drag.axis;
        guide.position = drag.position;
        document_->guides.append(guide);
        endEdit();
    } else if (!drag.original || *drag.original != drag.position) {
        beginEdit(QStringLiteral("Move Guide"));
        for (auto &g : document_->guides) {
            if (g.id == drag.id) {
                g.position = drag.position;
                break;
            }
        }
        endEdit();
    }
}

void EditorSession::cancelGuideDrag()
{
    guideDrag_ = std::nullopt;
}

void EditorSession::clearGuides()
{
    if (!canClearGuides() || !document_) return;
    beginEdit(QStringLiteral("Clear Guides"));
    document_->guides.clear();
    endEdit();
}

void EditorSession::addGuide(const CanvasGuide &guide)
{
    if (!canEditGuides() || !document_) return;
    showsGuides_ = true;
    beginEdit(QStringLiteral("New Guide"));
    if (document_->formatVersion < 8) document_->formatVersion = 8;
    document_->guides.append(guide);
    endEdit();
}

double EditorSession::snappedGuidePosition(double position, CanvasGuide::Axis axis,
                                          const std::optional<QUuid> &excluding,
                                          double tolerance) const
{
    if (!snapEnabled_ || !document_) return position;
    QVector<double> targets;
    const double length = (axis == CanvasGuide::Axis::Vertical)
        ? double(document_->canvasSize.width())
        : double(document_->canvasSize.height());

    if (snapToGrid_ && showsGrid_) {
        targets += layoutGrid_.lines(length);
    }
    if (snapToGuides_ && showsGuides_) {
        for (const CanvasGuide &g : displayedGuides()) {
            if (g.axis == axis && (!excluding || g.id != *excluding)) {
                targets.append(g.position);
            }
        }
    }
    if (snapToDocumentBounds_) {
        targets.append(0.0);
        targets.append(length / 2.0);
        targets.append(length);
    }
    if (snapToLayers_) {
        for (const Layer &layer : document_->layers) {
            if (layer.group || layer.image.isNull() || !layer.transform.isValid()) continue;
            const auto corners = layerCorners(layer.transform);
            double minV = (axis == CanvasGuide::Axis::Vertical) ? corners[0].x() : corners[0].y();
            double maxV = minV;
            for (int i = 1; i < 4; ++i) {
                const double v = (axis == CanvasGuide::Axis::Vertical) ? corners[i].x() : corners[i].y();
                minV = std::min(minV, v);
                maxV = std::max(maxV, v);
            }
            targets.append(std::round(minV));
            targets.append(std::round((minV + maxV) / 2.0));
            targets.append(std::round(maxV));
        }
    }
    std::optional<double> best;
    double bestDiff = tolerance + 1.0;
    for (double target : targets) {
        const double diff = std::abs(target - position);
        if (diff <= tolerance) {
            if (!best || diff < bestDiff) {
                best = target;
                bestDiff = diff;
            }
        }
    }
    return best.value_or(position);
}

static std::optional<double> nearestTarget(double value, const QVector<double> &lines, double tolerance)
{
    std::optional<double> best;
    for (const double line : lines)
        if (std::abs(line - value) <= tolerance && (!best || std::abs(line - value) < std::abs(*best - value))) best = line;
    return best;
}

QPointF EditorSession::snappedResizePoint(const QPointF &point, const LayerTransform &start, const QPointF &startPoint,
                                          const QPoint &sign, bool fromCenter, bool lockRatio, const QSet<QUuid> &moving,
                                          double tolerance, std::optional<double> *guideX, std::optional<double> *guideY) const
{
    if (guideX) guideX->reset();
    if (guideY) guideY->reset();
    if (!snapEnabled_ || !document_ || start.rotation != 0.0) return point;
    const SnapTargets targets = transformSnapTargets(moving);
    const QPointF handlePoint = start.center() + QPointF(sign.x() * start.size.width() / 2.0, sign.y() * start.size.height() / 2.0);
    const QPointF at = handlePoint + point - startPoint;   // where the dragged handle is, to tell its edge from the far one
    const auto edge = [&](const LayerTransform &t, bool horizontal) {
        const QRectF box(t.origin, t.size);
        return horizontal ? (std::abs(box.left() - at.x()) <= std::abs(box.right() - at.x()) ? box.left() : box.right())
                          : (std::abs(box.top() - at.y()) <= std::abs(box.bottom() - at.y()) ? box.top() : box.bottom());
    };
    const auto update = [&](const QPointF &p) { return resizedByHandle(start, sign, startPoint, p, fromCenter, lockRatio); };
    const LayerTransform draft = update(point);
    struct Snap { bool horizontal; double target; };
    QVector<Snap> snaps;
    if (sign.x() != 0) if (const auto x = nearestTarget(edge(draft, true), targets.xs, tolerance)) snaps.append({true, *x});
    if (sign.y() != 0) if (const auto y = nearestTarget(edge(draft, false), targets.ys, tolerance)) snaps.append({false, *y});
    if (lockRatio && snaps.size() == 2) {
        const Snap nearer = std::abs(snaps[0].target - edge(draft, snaps[0].horizontal)) <= std::abs(snaps[1].target - edge(draft, snaps[1].horizontal)) ? snaps[0] : snaps[1];
        snaps = {nearer};
    }
    // An edge follows the pointer in a straight line along each axis, so one step measured across a pixel lands it.
    QPointF result = point;
    for (const Snap &snap : snaps) {
        const double before = edge(update(result), snap.horizontal);
        QPointF nudged = result;
        (snap.horizontal ? nudged.rx() : nudged.ry()) += 1.0;
        const double perPixel = edge(update(nudged), snap.horizontal) - before;
        if (std::abs(perPixel) <= 0.01) continue;
        (snap.horizontal ? result.rx() : result.ry()) += (snap.target - before) / perPixel;
        if (snap.horizontal) { if (guideX) *guideX = snap.target; } else if (guideY) *guideY = snap.target;
    }
    return result;
}

QPointF EditorSession::snappedPoint(const QPointF &point, double tolerance, std::optional<double> *guideX, std::optional<double> *guideY) const
{
    if (guideX) guideX->reset();
    if (guideY) guideY->reset();
    if (!snapEnabled_ || !document_) return point;
    const SnapTargets targets = cropSnapTargets();
    const auto x = nearestTarget(point.x(), targets.xs, tolerance), y = nearestTarget(point.y(), targets.ys, tolerance);
    if (guideX) *guideX = x;
    if (guideY) *guideY = y;
    return QPointF(x.value_or(point.x()), y.value_or(point.y()));
}

QPointF EditorSession::snappedSelectionOffset(const QRectF &box, const QPointF &offset, double tolerance, bool horizontal, bool vertical,
                                              std::optional<double> *guideX, std::optional<double> *guideY) const
{
    if (guideX) guideX->reset();
    if (guideY) guideY->reset();
    const QPointF rounded(std::round(offset.x()), std::round(offset.y()));
    if (!snapEnabled_ || !document_) return rounded;
    const SnapTargets targets = cropSnapTargets();
    const QRectF moved = box.translated(rounded);
    QPointF result = rounded;
    const auto snapAxis = [&](const QVector<double> &lines, double a, double mid, double b, double &out, std::optional<double> *guide) {
        std::optional<double> best; double delta = 0;
        for (const double edge : {a, mid, b}) {
            const auto t = nearestTarget(edge, lines, tolerance);
            if (t && (!best || std::abs(*t - edge) < std::abs(delta))) { best = t; delta = *t - edge; }
        }
        if (best) { out += delta; if (guide) *guide = best; }
    };
    if (horizontal) snapAxis(targets.xs, moved.left(), moved.center().x(), moved.right(), result.rx(), guideX);
    if (vertical) snapAxis(targets.ys, moved.top(), moved.center().y(), moved.bottom(), result.ry(), guideY);
    return result;
}

EditorSession::SnapTargets EditorSession::alignmentSnapTargets(const QSet<QUuid> &excludingLayers, bool includeCenters) const
{
    if (!snapEnabled_ || !document_) return {};
    QVector<double> xs;
    QVector<double> ys;

    if (snapToDocumentBounds_) {
        xs.append(0.0);
        xs.append(double(document_->canvasSize.width()));
        ys.append(0.0);
        ys.append(double(document_->canvasSize.height()));
        if (includeCenters) {
            xs.append(double(document_->canvasSize.width()) / 2.0);
            ys.append(double(document_->canvasSize.height()) / 2.0);
        }
    }

    if (snapToLayers_) {
        for (const Layer &layer : document_->layers) {
            if (layer.group || layer.image.isNull() || !layer.transform.isValid() || excludingLayers.contains(layer.id)) continue;
            const auto corners = layerCorners(layer.transform);
            double minX = corners[0].x(), maxX = corners[0].x();
            double minY = corners[0].y(), maxY = corners[0].y();
            for (int i = 1; i < 4; ++i) {
                minX = std::min(minX, corners[i].x());
                maxX = std::max(maxX, corners[i].x());
                minY = std::min(minY, corners[i].y());
                maxY = std::max(maxY, corners[i].y());
            }
            if (includeCenters) {
                xs.append(std::round(minX));
                xs.append(std::round((minX + maxX) / 2.0));
                xs.append(std::round(maxX));
                ys.append(std::round(minY));
                ys.append(std::round((minY + maxY) / 2.0));
                ys.append(std::round(maxY));
            } else {
                xs.append(std::round(minX));
                xs.append(std::round(maxX));
                ys.append(std::round(minY));
                ys.append(std::round(maxY));
            }
        }
    }

    // Hidden extras do not snap, matching Photoshop.
    if (snapToGrid_ && showsGrid_) {
        xs += layoutGrid_.lines(document_->canvasSize.width());
        ys += layoutGrid_.lines(document_->canvasSize.height());
    }

    if (snapToGuides_ && showsGuides_) {
        for (const CanvasGuide &guide : displayedGuides()) {
            if (guide.axis == CanvasGuide::Axis::Vertical) {
                xs.append(guide.position);
            } else {
                ys.append(guide.position);
            }
        }
    }

    return {xs, ys};
}

QVector<double> EditorSession::cropSnapTargetsX() const
{
    return alignmentSnapTargets({}, false).xs;
}

QVector<double> EditorSession::cropSnapTargetsY() const
{
    return alignmentSnapTargets({}, false).ys;
}

} // namespace compositor
