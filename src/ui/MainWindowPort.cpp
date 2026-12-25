#include "ui/MainWindow.h"
#include "ui/CanvasWidget.h"
#include "ui/FilterMenuSettings.h"
#include "ui/ShortcutManager.h"
#include "ui/ColorPickerDialog.h"
#include "ui/SegmentedControl.h"
#include "ui/EditorStyle.h"
#include <QGraphicsView>
#include <QGraphicsScene>
#include <QGraphicsPixmapItem>
#include "rendering/LayerRenderer.h"
#include "rendering/DeepImage.h"
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QPointer>
#include <QProgressBar>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QtMath>
#include <QRegularExpression>
#include <QTimer>
#include <QShortcut>
#include "io/MovieExporter.h"
#include "io/PSDWriter.h"
#include <QDir>
#include <QLineF>
#include <QVBoxLayout>
#include "io/ImageExporter.h"
#include "io/GifIO.h"
#include "io/ChannelPack.h"
#include "io/PrintExporter.h"
#include "io/HdrImage.h"
#include "io/CMYK.h"
#include "core/GifPlayback.h"
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QStyle>
#include <QtConcurrent>
#include <atomic>
#include <QFileDialog>
#include <QLabel>
#include <QMessageBox>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QPushButton>
#include <QFileInfo>
#include <QSettings>

namespace compositor
{
namespace
{
class ExportPreviewView final : public QGraphicsView
{
  public:
    using QGraphicsView::QGraphicsView;
    std::function<void()> resized;
    std::function<void()> doubleClicked;

  protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QGraphicsView::resizeEvent(event);
        if (resized)
            resized();
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && doubleClicked)
            doubleClicked();
    }
    // The checkerboard lies behind the picture alone, at one size however far it's zoomed (mac JPEGPreview).
    void drawBackground(QPainter *painter, const QRectF &) override
    {
        const theme::PaintedColors colors = theme::paintedColors(palette());
        QPixmap tile(20, 20);
        tile.fill(colors.checkerLight);
        {
            QPainter p(&tile);
            p.fillRect(0, 0, 10, 10, colors.checkerDark);
            p.fillRect(10, 10, 10, 10, colors.checkerDark);
        }
        painter->save();
        painter->resetTransform();
        painter->fillRect(viewport()->rect(), QColor(31, 31, 31));
        if (scene()) {
            const QRectF picture = viewportTransform().mapRect(scene()->sceneRect());
            painter->setClipRect(QRect(QPoint(qCeil(picture.left()), qCeil(picture.top())), QPoint(qFloor(picture.right()) - 1, qFloor(picture.bottom()) - 1)));
            painter->drawTiledPixmap(picture.toAlignedRect(), tile);
        }
        painter->restore();
    }
};

namespace exportKinds {
enum Kind { Png, Jpeg, Pdf, Exr, Tiff, Gif, Pack, Psd, Webp, Mov };
}
// Everything a still export's bytes depend on, besides the document.
struct StillRequest {
    int kind = 0;
    QSize size;
    bool sixteenBit = false;
    int quality = 0;
    QRgb matte = 0;
    std::optional<CMYKProfile> profile;   // written as CMYK
    std::array<ChannelSource, 4> channels;
    bool operator==(const StillRequest &o) const
    {
        for (int c = 0; c < 4; ++c) if (channels[c].layer != o.channels[c].layer || channels[c].white != o.channels[c].white) return false;
        return kind == o.kind && size == o.size && sixteenBit == o.sixteenBit && quality == o.quality && matte == o.matte && profile == o.profile;
    }
};
struct StillFile { QByteArray data; QString error; };
// The file Export As writes, from the flattened document (at its full depth for EXR and a 16-bit PNG).
StillFile encodeStill(const Document &document, const QImage &flattened, const StillRequest &request)
{
    using namespace exportKinds;
    StillFile file;
    if (request.kind == Psd) {
        file.data = PSDWriter::write(document, &file.error);
        if (file.data.isEmpty() && file.error.isEmpty()) file.error = QObject::tr("Could not write the Photoshop file.");
        return file;
    }
    if (request.kind == Pack) {
        file.data = ChannelPack::png(ChannelPack::render(document, request.channels, request.size), document.resolution);
        if (file.data.isEmpty()) file.error = QObject::tr("Could not render channel pack.");
        return file;
    }
    QImage image = flattened.scaled(request.size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (request.kind == Jpeg || request.kind == Pdf || request.profile) {
        QImage flat(image.size(), QImage::Format_RGB32);
        flat.fill(request.matte);
        QPainter p(&flat);
        p.drawImage(0, 0, image);
        p.end();
        image = flat;
    }
    std::optional<QByteArray> bytes;
    switch (request.kind) {
    case Png:
        bytes = ImageExporter::png(image, document.resolution, &file.error);
        break;
    case Jpeg:
        if (request.profile)
            bytes = PrintExporter::jpeg(image, document.resolution, request.quality, *request.profile, &file.error);
        else if (const auto jpeg = ImageExporter::jpeg(image, request.quality, QColor::fromRgb(request.matte), document.resolution, &file.error))
            bytes = jpeg->data;
        break;
    case Pdf:
        bytes = PrintExporter::pdf(image, document.resolution, request.profile, &file.error);
        break;
    case Exr:
        bytes = HdrImage::encode(image, &file.error);
        break;
    case Webp:
        if (const auto encoded = ImageExporter::webp(image, request.quality / 100.0, &file.error)) bytes = encoded->data;
        break;
    case Tiff:
        bytes = PrintExporter::tiff(image, document.resolution, request.profile, &file.error);
        break;
    }
    if (bytes) file.data = *bytes;
    if (file.data.isEmpty() && file.error.isEmpty()) file.error = QObject::tr("Could not render export preview.");
    return file;
}
} // namespace
void MainWindow::searchCommands()
{
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("commandPalette"));
    dialog.setWindowTitle(tr("Search Commands"));
    dialog.resize(520, 390);
    auto *layout = new QVBoxLayout(&dialog);
    auto *search = new QLineEdit(&dialog);
    search->setObjectName(QStringLiteral("commandSearch"));
    search->setPlaceholderText(tr("Search commands and tools…"));
    layout->addWidget(search);
    auto *list = new QListWidget(&dialog);
    list->setObjectName(QStringLiteral("commandResults"));
    layout->addWidget(list, 1);
    struct Command {
        QString title;
        QPointer<QAction> action;
        QString key; // a tool's key, shown where a command's shortcut would be
        int score = 0;
        int order = 0;
    };
    QVector<Command> commands;
    const auto clean = [](QString title) {
        title.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
        title.remove('&');
        title.replace(QChar(1), '&');
        return title;
    };
    // Brought up to date as the menus would be when opened: states, titles and menus rebuilt on aboutToShow.
    updateCommandStates();
    // Left out as on macOS: the palette itself and Help.
    const QStringList skipped{tr("Search Commands…"), tr("Help")};
    std::function<void(QMenu *, const QString &)> collect = [&](QMenu *menu, const QString &prefix) {
        emit menu->aboutToShow();
        for (QAction *action : menu->actions()) {
            if (action->isSeparator() || !action->isVisible())
                continue;
            const QString name = clean(action->text());
            if (name.isEmpty() || skipped.contains(name))
                continue;
            if (action->menu()) {
                collect(action->menu(), prefix + name + QStringLiteral(" › "));
                continue;
            }
            commands.push_back({prefix + name, action});
        }
    };
    for (QAction *action : menuBar()->actions())
        if (action->menu() && !skipped.contains(clean(action->text())))
            collect(action->menu(), clean(action->text()) + QStringLiteral(" › "));
    // Filters hidden from the menus (Settings › Filters) have no item there: both ways of running them stay searchable.
    const QSet<QString> hidden = FilterMenuSettings::hidden();
    const QStringList *names[] = {&FilterMenuSettings::layerFilters(), &FilterMenuSettings::otherFilters()};
    for (qsizetype group = 0; group < filterActions_.size(); ++group)
        for (qsizetype i = 0; i < filterActions_[group].size(); ++i)
            if (hidden.contains(names[group]->at(i))) commands.push_back({tr("Filter › %1…").arg(names[group]->at(i)), filterActions_[group][i]});
    for (const QString &kind : FilterMenuSettings::layerFilters()) {
        if (!hidden.contains(kind) || !session_.canSaveAdjustment(kind)) continue;
        auto *action = new QAction(&dialog);
        action->setEnabled(session_.canEditLayers());
        connect(action, &QAction::triggered, this, [this, kind] { addAdjustmentLayer(kind); });
        commands.push_back({tr("Layer › New Adjustment Layer › %1…").arg(kind), action});
    }
    // Commands that live on buttons rather than in the menu bar: adding a layer mask, as the mask button does.
    const bool hasSelection = document_ && document_->selection.has_value();
    const bool canAddMask = session_.canEditMask() && session_.activeLayer() && session_.activeLayer()->mask.isNull();
    for (bool revealing : {true, false}) {
        auto *action = new QAction(&dialog);
        action->setEnabled(canAddMask);
        connect(action, &QAction::triggered, this, [this, revealing] { if (session_.addLayerMask(revealing)) syncDocumentViews(); });
        commands.push_back({revealing ? (hasSelection ? tr("Layer › Add Layer Mask from Selection") : tr("Layer › Add Layer Mask"))
                                      : (hasSelection ? tr("Layer › Add Layer Mask Hiding Selection") : tr("Layer › Add Layer Mask (Hide All)")),
                            action});
    }
    // Every tool, and each of a tool's modes on its own, by the name someone would search for: Liquify is a mode of
    // the Blur tool and Polygonal Lasso a mode of the Lasso, neither in a menu. Disabled with no canvas to use them on.
    using Tool = CanvasWidget::Tool;
    struct ToolEntry { QString name; QString shortcutId; Tool tool; std::function<void()> setup; };
    const auto smear = [this](int index) { return [this, index] { if (smearMode_) { smearMode_->setCurrentIndex(index); updateSmearStatusHint(); } }; };
    const QVector<ToolEntry> tools{
        {tr("Move / Transform"), QStringLiteral("Move / Transform tool"), Tool::Move, {}},
        {tr("Rectangular Marquee"), QStringLiteral("Marquee / cycle shape"), Tool::Marquee, [this] { canvas_->setMarqueeElliptical(false); }},
        {tr("Elliptical Marquee"), QStringLiteral("Marquee / cycle shape"), Tool::Marquee, [this] { canvas_->setMarqueeElliptical(true); }},
        {tr("Lasso"), QStringLiteral("Lasso / cycle mode"), Tool::Lasso, [this] { canvas_->setPolygonalLasso(false); }},
        {tr("Polygonal Lasso"), QStringLiteral("Lasso / cycle mode"), Tool::Lasso, [this] { canvas_->setPolygonalLasso(true); }},
        {tr("Magic Wand"), QStringLiteral("Magic"), Tool::Wand, [this] { canvas_->setWandMode(CanvasWidget::WandMode::Wand); }},
        {tr("Object Selection"), QStringLiteral("Magic"), Tool::Wand, [this] { canvas_->setWandMode(CanvasWidget::WandMode::Object); }},
        {tr("Crop"), QStringLiteral("Crop tool"), Tool::Crop, {}},
        {tr("Brush"), QStringLiteral("Brush tool"), Tool::Brush, {}},
        {tr("Eraser"), QStringLiteral("Eraser"), Tool::Eraser, {}},
        {tr("Spot Healing Brush"), QStringLiteral("Spot Healing"), Tool::Healing, {}},
        {tr("Clone Stamp"), QStringLiteral("Clone Stamp"), Tool::Clone, {}},
        {tr("Liquify"), QStringLiteral("Blur / Smudge / Liquify"), Tool::Blur, smear(0)},
        {tr("Blur"), QStringLiteral("Blur / Smudge / Liquify"), Tool::Blur, smear(1)},
        {tr("Smudge"), QStringLiteral("Blur / Smudge / Liquify"), Tool::Blur, smear(2)},
        {tr("Gradient"), QStringLiteral("Gradient tool"), Tool::Gradient, {}},
        {tr("Rectangle"), QStringLiteral("Shape tool"), Tool::Shape, [this] { canvas_->setShapeKind(ShapeKind::Rectangle); }},
        {tr("Ellipse"), QStringLiteral("Shape tool"), Tool::Shape, [this] { canvas_->setShapeKind(ShapeKind::Ellipse); }},
        {tr("Line"), QStringLiteral("Shape tool"), Tool::Shape, [this] { canvas_->setShapeKind(ShapeKind::Line); }},
        {tr("Type"), QStringLiteral("Type tool"), Tool::Text, {}},
        {tr("Eyedropper"), QStringLiteral("Eyedropper tool"), Tool::Eyedropper, {}},
        {tr("Hand"), QStringLiteral("Hand tool"), Tool::Hand, {}},
        {tr("Zoom"), QStringLiteral("Zoom tool"), Tool::Zoom, {}},
    };
    for (const ToolEntry &entry : tools) {
        auto *action = new QAction(&dialog);
        action->setEnabled(session_.hasDocument());
        connect(action, &QAction::triggered, this, [this, tool = entry.tool, setup = entry.setup] {
            canvas_->setTool(tool);
            // Only once the tool is in hand, as its own Tab or key would switch it.
            if (canvas_->tool() == tool && setup) setup();
        });
        const QKeySequence key = ShortcutManager::instance().shortcut(QStringLiteral("Canvas & Layers:") + entry.shortcutId);
        commands.push_back({tr("Tool › %1").arg(entry.name), action, key.toString(QKeySequence::NativeText)});
    }
    for (int i = 0; i < commands.size(); ++i)
        commands[i].order = i;
    // Fuzzy matching as launchers do it (mac CommandPaletteSearch): the query's letters in order, scored more at a
    // word's start and right after the previous match; then ranked by how the typed text was found, best first.
    const auto wordsStartWords = [](const QStringList &words, const QString &title) {
        qsizetype from = 0;
        for (const QString &word : words) {
            qsizetype search = from, found = -1;
            for (qsizetype at; (at = title.indexOf(word, search)) >= 0; search = at + 1)
                if (at == 0 || !title[at - 1].isLetter()) { found = at + word.size(); break; }
            if (found < 0) return false;
            from = found;
        }
        return true;
    };
    const auto score = [&](const QString &query, const QString &text) -> std::optional<int> {
        QString wanted = query.toLower();
        wanted.remove(QRegularExpression(QStringLiteral("\\s")));
        if (wanted.isEmpty()) return 0;
        const QString title = text.toLower();
        int total = 0, previous = -2;
        qsizetype from = 0;
        for (QChar character : wanted) {
            const qsizetype found = title.indexOf(character, from);
            if (found < 0) return std::nullopt;
            const bool wordStart = found == 0 || !title[found - 1].isLetterOrNumber();
            total += 1 + (wordStart ? 8 : 0) + (found == previous + 1 ? 5 : 0);
            previous = int(found);
            from = found + 1;
        }
        const QString phrase = query.toLower().trimmed();
        const QStringList words = phrase.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QString compact = title; compact.remove(QLatin1Char(' '));
        const int tier = wordsStartWords({phrase}, title) ? 5
            : words.size() > 1 && wordsStartWords(words, title) ? 4
            : title.contains(phrase) ? 3
            : compact.contains(wanted) ? 2 : 1;
        return tier * 1'000'000 + (tier == 1 ? total * 100 : 0) - int(title.size()) / 4;
    };
    QVector<Command> matches;
    const auto refresh = [&] {
        matches.clear();
        list->clear();
        const QString query = search->text();
        for (auto command : commands) {
            if (!command.action) continue;
            if (const auto value = score(query, command.title)) {
                command.score = *value;
                matches.push_back(command);
            }
        }
        // Enabled ahead of disabled; with no query, menu order.
        std::sort(matches.begin(), matches.end(), [&](const Command &a, const Command &b) {
            const bool ae = a.action->isEnabled(), be = b.action->isEnabled();
            if (ae != be) return ae;
            if (query.trimmed().isEmpty() || a.score == b.score) return a.order < b.order;
            return a.score > b.score;
        });
        for (const auto &c : matches) {
            QAction *a = c.action;
            const QString key = !c.key.isEmpty() ? c.key : a->shortcut().toString(QKeySequence::NativeText);
            auto *row = new QListWidgetItem(
                (a->isCheckable() ? (a->isChecked() ? QStringLiteral("✓ ") : QStringLiteral("   ")) : QString())
                    + c.title + (key.isEmpty() ? QString() : QStringLiteral("    ") + key),
                list);
            if (!a->isEnabled())
                row->setFlags(row->flags() & ~Qt::ItemIsEnabled);
        }
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->flags().testFlag(Qt::ItemIsEnabled)) {
                list->setCurrentRow(i);
                break;
            }
    };
    QPointer<QAction> chosen;
    const auto choose = [&] {
        const int row = list->currentRow();
        if (row >= 0 && row < matches.size() && matches[row].action && matches[row].action->isEnabled()) {
            chosen = matches[row].action;
            dialog.accept();
        }
    };
    connect(search, &QLineEdit::textChanged, &dialog, refresh);
    connect(search, &QLineEdit::returnPressed, &dialog, choose);
    connect(list, &QListWidget::itemActivated, &dialog, [&] { choose(); });
    for (int direction : {-1, 1}) {
        auto *key = new QShortcut(QKeySequence(direction < 0 ? Qt::Key_Up : Qt::Key_Down), &dialog);
        connect(key, &QShortcut::activated, &dialog, [&, direction] {
            int row = list->currentRow();
            for (int count = 0; count < list->count(); ++count) {
                row = (row + direction + list->count()) % list->count();
                if (list->item(row)->flags().testFlag(Qt::ItemIsEnabled)) {
                    list->setCurrentRow(row);
                    break;
                }
            }
        });
    }
    refresh();
    search->setFocus();
    if (dialog.exec() == QDialog::Accepted && chosen)
        chosen->trigger();
}
} // namespace compositor


namespace compositor
{
void MainWindow::setupCMYK(QMenu *view)
{
    auto *menu = view->addMenu(tr("CMYK"));
    auto *proof = menu->addAction(tr("Proof Colors"));
    proof->setObjectName(QStringLiteral("cmdProofColors"));
    proof->setCheckable(true);
    addAction(proof);
    auto *gamut = menu->addAction(tr("Gamut Warning"));
    gamut->setObjectName(QStringLiteral("cmdGamutWarning"));
    gamut->setCheckable(true);
    addAction(gamut);
    const auto apply = [this, proof, gamut] {
        canvas_->setGamutWarning(gamut->isChecked(), proof->isChecked());
        canvas_->setProofProfile(proof->isChecked() || gamut->isChecked() ? CMYK::chosen() : std::nullopt);
    };
    connect(proof, &QAction::toggled, this, [apply] { apply(); });
    connect(gamut, &QAction::toggled, this, [apply] { apply(); });
    ShortcutManager::instance().registerAction(QStringLiteral("Menus:CMYK Proof Colors"), proof);
    ShortcutManager::instance().registerAction(QStringLiteral("Menus:CMYK Gamut Warning"), gamut);
    menu->addSeparator();
    auto *profiles = menu->addMenu(tr("Profile"));
    profiles->setObjectName(QStringLiteral("cmykProfiles"));
    auto *load = new QAction(tr("Load Profile…"), this);
    load->setObjectName(QStringLiteral("cmdLoadCMYKProfile"));
    connect(load, &QAction::triggered, this, [this, apply] {
        const QString path =
            QFileDialog::getOpenFileName(this, tr("Load CMYK Profile"), {}, tr("ICC Profiles (*.icc *.icm)"));
        if (path.isEmpty())
            return;
        if (!CMYK::load(path))
            QMessageBox::warning(this, tr("CMYK Profile"), tr("Choose a valid CMYK ICC profile."));
        else
            apply();
    });
    const auto refresh = [profiles, load, apply] {
        profiles->clear();
        const auto available = CMYK::installed();
        const auto chosen = CMYK::chosen(available);
        for (const auto &p : available) {
            auto *action = profiles->addAction(p.name);
            action->setCheckable(true);
            action->setChecked(chosen && chosen->data == p.data);
            QObject::connect(action, &QAction::triggered, profiles, [p, apply] {
                CMYK::choose(p);
                apply();
            });
        }
        profiles->addSeparator();
        profiles->addAction(load);
    };
    refresh();
    connect(profiles, &QMenu::aboutToShow, this, refresh);
}
void MainWindow::adoptCMYK(const CMYKProfile &profile)
{
    const CMYKProfile kept = CMYK::adopt(profile);
    if (canvas_->proofProfile()) canvas_->setProofProfile(kept);
}
void MainWindow::exportAsDialog(bool jpegDefault)
{
    finishInlineText();
    if (!document_)
        return;
    // Flattened at the document's depth: in floats when it has a 16-bit or HDR layer. Written at 8 bits (dithered)
    // unless a 16-bit PNG is asked for, or an EXR, which is offered only with an HDR layer, as on macOS.
    const QImage deepOriginal = LayerRenderer::flattened(*document_);
    if (deepOriginal.isNull())
        return;
    const bool hasDeep = DeepImage::isDeep(deepOriginal);
    const bool hasHDR = std::any_of(document_->layers.cbegin(), document_->layers.cend(),
                                    [](const Layer &layer) { return DeepImage::isHDR(layer.image); });
    const QImage original = hasDeep ? DeepImage::dithered(deepOriginal) : deepOriginal;
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("exportAsDialog"));
    dialog.setWindowTitle(tr("Export As"));
    dialog.resize(660, 610);
    auto *layout = new QVBoxLayout(&dialog);
    auto *preview = new ExportPreviewView(&dialog);
    preview->setObjectName(QStringLiteral("exportPreview"));
    preview->setMinimumSize(500, 250);
    preview->setDragMode(QGraphicsView::ScrollHandDrag);
    auto *scene = new QGraphicsScene(preview);
    preview->setScene(scene);
    layout->addWidget(preview, 1);
    auto *zoomRow = new QHBoxLayout;
    // With an animated GIF, the preview plays the file as written; this pauses and resumes it (mac ExportAsSheet).
    auto *gifPlay = new QPushButton(&dialog);
    gifPlay->setObjectName(QStringLiteral("exportGifPlay"));
    gifPlay->setVisible(false);
    zoomRow->addWidget(gifPlay);
    bool fitPreview = true;
    preview->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    preview->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Fit, or 100% (one pixel of the export is one of the screen) and the steps around it; double-click switches between
    // the two (mac JPEGPreview).
    static constexpr double zoomSteps[] = {0.25, 0.5, 1, 2, 4, 8};
    QGraphicsPixmapItem *shownItem = nullptr;
    const auto shownZoom = [&] { return preview->transform().m11() * preview->devicePixelRatioF(); };
    const auto zoomStep = [&](int direction) -> std::optional<double> {
        const double zoom = shownZoom();
        if (direction > 0) {
            for (double step : zoomSteps) if (step > zoom * 1.001) return step;
        } else {
            for (int i = int(std::size(zoomSteps)) - 1; i >= 0; --i) if (zoomSteps[i] < zoom * 0.999) return zoomSteps[i];
        }
        return std::nullopt;
    };
    auto *fitButton = new QPushButton(tr("Fit"), &dialog), *actualButton = new QPushButton(tr("100%"), &dialog);
    auto *zoomOutButton = new QPushButton(QStringLiteral("−"), &dialog), *zoomInButton = new QPushButton(QStringLiteral("+"), &dialog);
    fitButton->setObjectName(QStringLiteral("exportFit"));
    actualButton->setObjectName(QStringLiteral("exportActual"));
    zoomOutButton->setObjectName(QStringLiteral("exportZoomOut"));
    zoomInButton->setObjectName(QStringLiteral("exportZoomIn"));
    zoomOutButton->setAccessibleName(tr("Zoom Out"));
    zoomInButton->setAccessibleName(tr("Zoom In"));
    const auto showZoom = [&] {
        const int percent = qRound(shownZoom() * 100);
        fitButton->setEnabled(!fitPreview);
        fitButton->setToolTip(tr("Show the whole image"));
        actualButton->setToolTip(tr("One pixel of the export is one pixel of the screen"));
        zoomInButton->setEnabled(zoomStep(1).has_value());
        zoomOutButton->setEnabled(zoomStep(-1).has_value());
        zoomInButton->setToolTip(tr("Zoom in, now %1%. At 100% each pixel of the export is one pixel of the screen").arg(percent));
        zoomOutButton->setToolTip(tr("Zoom out, now %1%").arg(percent));
        // Its own pixels from 100% up, so what the format did to them shows as it is.
        if (shownItem) shownItem->setTransformationMode(!fitPreview && percent >= 100 ? Qt::FastTransformation : Qt::SmoothTransformation);
    };
    const auto zoomTo = [&](std::optional<double> zoom) {
        fitPreview = !zoom;
        if (zoom) {
            const QPointF middle = preview->viewportTransform().inverted().map(QRectF(preview->viewport()->rect()).center());
            const double scale = *zoom / preview->devicePixelRatioF();
            preview->setTransform(QTransform::fromScale(scale, scale));
            preview->centerOn(middle);
        } else preview->fitInView(scene->sceneRect(), Qt::KeepAspectRatio);
        showZoom();
        preview->viewport()->update();
    };
    preview->setToolTip(tr("Enabled masks apply here, as on the canvas. Drag or scroll to move around; double-click switches between Fit and 100%."));
    preview->resized = [&] { if (fitPreview) zoomTo(std::nullopt); };
    preview->doubleClicked = [&] { zoomTo(fitPreview ? std::optional<double>(1) : std::nullopt); };
    const auto zoomBy = [&](int direction) { if (const auto step = zoomStep(direction)) zoomTo(step); };
    connect(fitButton, &QPushButton::clicked, &dialog, [&] { zoomTo(std::nullopt); });
    connect(actualButton, &QPushButton::clicked, &dialog, [&] { zoomTo(1); });
    connect(zoomOutButton, &QPushButton::clicked, &dialog, [&] { zoomBy(-1); });
    connect(zoomInButton, &QPushButton::clicked, &dialog, [&] { zoomBy(1); });
    for (auto *button : {fitButton, actualButton, zoomOutButton, zoomInButton}) { button->setAutoDefault(false); zoomRow->addWidget(button); }
    // The View menu's zoom keys zoom this preview while it's open.
    for (const auto &[name, button] : {std::pair{"cmdFit", fitButton}, {"cmdActual", actualButton}, {"cmdZoomIn", zoomInButton}, {"cmdZoomOut", zoomOutButton}})
        if (auto *action = findChild<QAction *>(QLatin1String(name)))
            for (const QKeySequence &keys : action->shortcuts())
                connect(new QShortcut(keys, &dialog), &QShortcut::activated, button, &QAbstractButton::click);
    zoomRow->addStretch();
    layout->addLayout(zoomRow);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *format = new QComboBox(&dialog);
    format->setObjectName(QStringLiteral("exportFormat"));
    using namespace exportKinds;
    // In macOS's order: the everyday formats first, JPEG before PNG; GIF after PDF, as fewer need it, then MOV, only with a movie layer, and EXR, only with an HDR one.
    format->addItem(tr("JPEG"), Jpeg);
    format->addItem(tr("PNG"), Png);
    format->addItem(tr("WebP"), Webp);
    format->addItem(tr("TIFF"), Tiff);
    format->addItem(tr("PDF"), Pdf);
    format->addItem(tr("GIF"), Gif);
    const bool hasMovie = MovieExporter::isAvailable() && !MovieExporter::movieLayers(*document_).isEmpty();
    if (hasMovie)
        format->addItem(tr("MOV"), Mov);
    if (hasHDR)
        format->addItem(tr("EXR"), Exr);
    format->addItem(tr("Channel Pack (PNG)"), Pack);
    // The layers, for Photoshop and After Effects; last, as an interchange format (mac a0cc980).
    format->addItem(tr("PSD"), Psd);
    format->setToolTip(tr("Other formats: WebP for the web, TIFF, PDF and GIF%1%2, Channel Pack for game textures, and PSD to keep the layers for Photoshop")
                           .arg(hasMovie ? tr(", MOV to play a movie layer") : QString(), hasHDR ? tr(", EXR to keep light brighter than white") : QString()));
    // The format this document was last exported in; else, for a document begun as an image, that image's format; else
    // the one last used in any document, remembered between launches (mac 2facf90).
    const QStringList kindExtensions{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("pdf"),
                                     QStringLiteral("exr"), QStringLiteral("tiff"), QStringLiteral("gif"), QStringLiteral("pack"),
                                     QStringLiteral("psd"), QStringLiteral("webp"), QStringLiteral("mov")};
    const QString remembered = QSettings().value(QStringLiteral("lastExportFormat"), QStringLiteral("png")).toString();
    const QString starting = !session_.exportedFormat.isEmpty() ? session_.exportedFormat
        : ImageExporter::startingFormat(session_.sourceImagePath, document_->projectPath, remembered);
    const int lastFormat = std::max(0, int(kindExtensions.indexOf(starting)));
    const int startFormat = jpegDefault ? Jpeg : (lastFormat == Exr && !hasHDR) || (lastFormat == Mov && !hasMovie) ? Png : lastFormat;
    format->setCurrentIndex(std::max(0, format->findData(startFormat)));
    const auto kind = [format] { return format->currentData().toInt(); };
    constexpr int movieWritten = 2;   // the dialog's result once a movie is in its place
    form->addRow(tr("Format"), format);
    std::array<QComboBox *, 4> channels{};
    const QStringList channelNames{"Red", "Green", "Blue", "Alpha"};
    for (int c = 0; c < 4; ++c) {
        auto *combo = new QComboBox(&dialog); channels[c] = combo; combo->setObjectName("pack" + channelNames[c]);
        combo->addItem(tr("Black"), QStringLiteral("black")); combo->addItem(tr("White"), QStringLiteral("white")); combo->setCurrentIndex(c == 3 ? 1 : 0);
        for (const auto &layer : document_->layers) {
            combo->addItem(layer.name, layer.id.toString());
            const QString name = layer.name.trimmed().toLower();
            if (name == channelNames[c].toLower() || name == channelNames[c].left(1).toLower()) combo->setCurrentIndex(combo->count() - 1);
        }
        form->addRow(channelNames[c], combo);
    }
    const auto pack = [&](const QSize &size) {
        std::array<ChannelSource, 4> sources;
        for (int c = 0; c < 4; ++c) { const auto id = channels[c]->currentData().toString(); sources[c] = {QUuid(id), id == "white"}; }
        return ChannelPack::render(*document_, sources, size);
    };
    auto *width = new QSpinBox(&dialog), *height = new QSpinBox(&dialog);
    width->setObjectName(QStringLiteral("exportWidth"));
    height->setObjectName(QStringLiteral("exportHeight"));
    for (auto *spin : {width, height})
        spin->setRange(1, DocumentLimits::maxSide);
    width->setValue(original.width());
    height->setValue(original.height());
    width->setToolTip(tr("Width in pixels; the height follows, keeping the proportions"));
    height->setToolTip(tr("Height in pixels; the width follows, keeping the proportions"));
    auto *lock = new QCheckBox(tr("Keep Aspect Ratio"), &dialog);
    lock->setObjectName(QStringLiteral("exportKeepAspect"));
    lock->setChecked(true);
    auto *scale = new QComboBox(&dialog);
    scale->setObjectName(QStringLiteral("exportScale"));
    scale->setToolTip(tr("Scale the export: the document stays as it is"));
    for (int percent : {25, 50, 75, 100, 200})
        scale->addItem(QStringLiteral("%1%").arg(percent), percent);
    auto *sizeOptions = new QWidget(&dialog);
    auto *sizeRow = new QHBoxLayout(sizeOptions);
    sizeRow->setContentsMargins(0, 0, 0, 0);
    sizeRow->addWidget(width);
    sizeRow->addWidget(new QLabel(QStringLiteral("×"), sizeOptions));
    sizeRow->addWidget(height);
    sizeRow->addWidget(new QLabel(tr("px"), sizeOptions));
    sizeRow->addWidget(scale);
    sizeRow->addWidget(lock);
    sizeRow->addStretch();
    form->addRow(tr("Size"), sizeOptions);
    // The menu names the export's size as it is, one of its steps or not.
    scale->setEditable(false);
    const auto showScale = [&] {
        const int percent = qRound(100.0 * width->value() / original.width());
        const int step = scale->findData(percent);
        scale->setCurrentIndex(step);
        scale->setPlaceholderText(QStringLiteral("%1%").arg(percent));
    };
    showScale();
    // What a Photoshop file changes: text and effects drawn as pixels, adjustment layers left out.
    auto *psdChanges = new QLabel(PSDWriter::summary(PSDWriter::notes(*document_)), &dialog);
    psdChanges->setObjectName(QStringLiteral("exportPsdChanges"));
    psdChanges->setWordWrap(true);
    psdChanges->setMaximumWidth(420);
    psdChanges->setForegroundRole(QPalette::PlaceholderText);
    form->addRow(tr("Changes"), psdChanges);
    connect(width, qOverload<int>(&QSpinBox::valueChanged), &dialog, [&](int value) {
        if (lock->isChecked()) {
            QSignalBlocker block(height);
            height->setValue(std::max(1, qRound(double(value) * original.height() / original.width())));
        }
    });
    connect(height, qOverload<int>(&QSpinBox::valueChanged), &dialog, [&](int value) {
        if (lock->isChecked()) {
            QSignalBlocker block(width);
            width->setValue(std::max(1, qRound(double(value) * original.width() / original.height())));
        }
    });
    auto *quality = new QSpinBox(&dialog);
    quality->setObjectName(QStringLiteral("exportQuality"));
    quality->setRange(0, 100);
    // JPEG's and WebP's quality from the last export, which the next one starts from. WebP at 100% is lossless.
    quality->setValue(std::clamp(QSettings().value(QStringLiteral("jpegExportQuality"), 85).toInt(), 0, 100));
    quality->setSuffix(QStringLiteral("%"));
    form->addRow(tr("Quality"), quality);
    auto *movieQuality = new QComboBox(&dialog);
    movieQuality->setObjectName(QStringLiteral("exportMovieQuality"));
    movieQuality->addItems({tr("High"), tr("Medium"), tr("Low")});
    movieQuality->setToolTip(tr("Medium and Low make a smaller file at the same size in pixels"));
    form->addRow(tr("Quality"), movieQuality);
    // A PNG at 16 bits a channel: off by default, it's about twice the size.
    auto *sixteenBit = new QCheckBox(tr("16 bits per channel"), &dialog);
    sixteenBit->setObjectName(QStringLiteral("exportSixteenBit"));
    sixteenBit->setToolTip(tr("Keep the 16-bit layers' full precision, in a file about twice the size"));
    form->addRow(tr("Depth"), sixteenBit);
    auto *color = new QComboBox(&dialog);
    color->setObjectName(QStringLiteral("exportColor"));
    color->addItems({tr("RGB"), tr("CMYK")});
    form->addRow(tr("Color"), color);
    auto *profiles = new QComboBox(&dialog);
    auto available = CMYK::installed();
    const auto chosen = CMYK::chosen(available);
    if (chosen && std::none_of(available.cbegin(), available.cend(),
                               [&](const auto &p) { return p.data == chosen->data; }))
        available.prepend(*chosen);
    for (const auto &p : available)
        profiles->addItem(p.name);
    profiles->setObjectName(QStringLiteral("exportProfile"));
    if (chosen) profiles->setCurrentIndex(std::max(0, profiles->findText(chosen->name)));
    auto *loadProfile = new QPushButton(tr("Load Profile…"), &dialog);
    loadProfile->setObjectName(QStringLiteral("exportLoadProfile"));
    loadProfile->setAutoDefault(false);
    loadProfile->setToolTip(tr("Use a CMYK ICC profile, such as the one your printer gave you"));
    auto *profileRow = new QWidget(&dialog);
    auto *profileLine = new QHBoxLayout(profileRow);
    profileLine->setContentsMargins(0, 0, 0, 0);
    profileLine->addWidget(profiles, 1);
    profileLine->addWidget(loadProfile);
    form->addRow(tr("Profile"), profileRow);
    connect(loadProfile, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("Load CMYK Profile"), {}, tr("ICC Profiles (*.icc *.icm)"));
        if (path.isEmpty()) return;
        const auto loaded = CMYK::load(path);
        if (!loaded) { QMessageBox::warning(&dialog, tr("CMYK Profile"), tr("Choose a valid CMYK ICC profile.")); return; }
        // View › CMYK › Profile's too, as there's one for proofing and export.
        if (canvas_->proofProfile()) canvas_->setProofProfile(*loaded);
        int at = int(std::find_if(available.cbegin(), available.cend(), [&](const auto &p) { return p.data == loaded->data; }) - available.cbegin());
        if (at == available.size()) { available.append(*loaded); profiles->addItem(loaded->name); }
        profiles->setCurrentIndex(at);
    });
    // The PDF page: the export's pixels at the document's resolution.
    auto *page = new QLabel(&dialog);
    page->setObjectName(QStringLiteral("exportPage"));
    page->setForegroundRole(QPalette::PlaceholderText);
    form->addRow(tr("Page"), page);
    auto *gifLoop = new QCheckBox(tr("Forever"), &dialog); gifLoop->setChecked(true);
    gifLoop->setObjectName(QStringLiteral("exportGifLoop"));
    auto *gifTransparent = new QCheckBox(tr("Keep transparent areas"), &dialog); gifTransparent->setChecked(true);
    gifTransparent->setObjectName(QStringLiteral("exportGifTransparent"));
    gifTransparent->setToolTip(tr("GIF keeps fully transparent or opaque pixels; soft edges use a 50% threshold."));
    form->addRow(tr("Loop"), gifLoop); form->addRow(tr("Transparency"), gifTransparent);
    // How many frames the GIF has, and how long they last.
    const auto gifSchedule = GifIO::schedule(*document_);
    auto *gifFrames = new QLabel(&dialog);
    gifFrames->setObjectName(QStringLiteral("exportGifFrames"));
    gifFrames->setForegroundRole(QPalette::PlaceholderText);
    if (!gifSchedule) gifFrames->setText(QStringLiteral("—"));
    else if (gifSchedule->tracks.isEmpty()) gifFrames->setText(tr("1 frame · Still canvas"));
    else {
        const int count = int(gifSchedule->starts.size());
        gifFrames->setText(tr("%1 %2 · %3 s").arg(count).arg(count == 1 ? tr("frame") : tr("frames"), QLocale().toString(gifSchedule->end / 100.0, 'g', 6)));
    }
    form->addRow(tr("Frames"), gifFrames);
    const bool gifMoves = gifSchedule && std::any_of(gifSchedule->tracks.cbegin(), gifSchedule->tracks.cend(), [](const auto &track) { return track.starts.size() > 1; });
    gifLoop->setEnabled(gifMoves);
    // JPEG has no transparency, and a PDF's page shows through it, so both are filled with a color; a GIF has its own.
    QColor matte = Qt::white, gifMatte = Qt::white;
    auto *matteButton = new QPushButton(&dialog);
    matteButton->setObjectName(QStringLiteral("exportBackground"));
    matteButton->setAutoDefault(false);
    matteButton->setFixedWidth(64);
    matteButton->setToolTip(tr("Color that fills transparent areas"));
    matteButton->setAccessibleName(tr("Export Background"));
    form->addRow(tr("Background"), matteButton);
    auto *status = new QLabel(&dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    status->setObjectName(QStringLiteral("exportStatus"));
    auto *summary = new QLabel(&dialog);
    summary->setObjectName(QStringLiteral("exportSummary"));
    layout->addWidget(summary);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("Export…"));
    layout->addWidget(buttons);
    // A movie takes a while: it's written from here, with its progress, rather than after the dialog closes.
    auto *movieProgress = new QProgressBar(&dialog);
    movieProgress->setObjectName(QStringLiteral("exportMovieProgress"));
    movieProgress->setRange(0, 1000);
    movieProgress->setTextVisible(false);
    movieProgress->hide();
    layout->insertWidget(layout->indexOf(buttons), movieProgress);
    auto movieCancel = std::make_shared<std::atomic_bool>(false);
    QFutureWatcher<QPair<bool, QString>> movieJob;
    // Where the document is exported to: named after the project or the image it began as and, for an image, in its folder
    // (mac exportName).
    const auto askPath = [&](const QString &ext, QWidget *over) {
        const QString folder = ImageExporter::exportFolder(document_->projectPath, session_.sourceImagePath);
        const QString suggested = ImageExporter::exportName(document_->projectPath, session_.sourceImagePath, ext);
        QString path = QFileDialog::getSaveFileName(over, tr("Export As"), folder.isEmpty() ? suggested : QDir(folder).filePath(suggested),
                                                    tr("%1 files (*.%2)").arg(ext.toUpper(), ext));
        if (!path.isEmpty() && QFileInfo(path).suffix().isEmpty())
            path += QLatin1Char('.') + ext;
        return path;
    };
    const auto exportMovie = [&] {
        const QString path = askPath(QStringLiteral("mov"), &dialog);
        if (path.isEmpty()) return;
        session_.exportedFormat = QStringLiteral("mov");
        QSettings().setValue(QStringLiteral("lastExportFormat"), QStringLiteral("mov"));
        movieCancel->store(false);
        movieProgress->setValue(0);
        movieProgress->show();
        for (int i = 0; i < form->rowCount(); ++i)
            for (const auto role : {QFormLayout::FieldRole, QFormLayout::SpanningRole})
                if (QLayoutItem *item = form->itemAt(i, role); item && item->widget()) item->widget()->setEnabled(false);
        buttons->button(QDialogButtonBox::Save)->setEnabled(false);
        const QPointer<QProgressBar> bar(movieProgress);
        movieJob.setFuture(QtConcurrent::run([snapshot = *document_, size = QSize(width->value(), height->value()), quality = MovieQuality(movieQuality->currentIndex()),
                                              background = matte, path, cancel = movieCancel, bar] {
            QString error;
            const bool written = MovieExporter::write(snapshot, size, quality, background, path, &error, [cancel, bar](double done) {
                QMetaObject::invokeMethod(qApp, [bar, done] { if (bar) bar->setValue(qRound(done * 1000)); }, Qt::QueuedConnection);
                return !cancel->load();
            });
            return qMakePair(written, error);
        }));
    };
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] { if (kind() == Mov) exportMovie(); else dialog.accept(); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, [&] { if (movieJob.isRunning()) movieCancel->store(true); else dialog.reject(); });
    connect(&dialog, &QDialog::finished, &dialog, [&] { movieCancel->store(true); });
    connect(&movieJob, &QFutureWatcherBase::finished, &dialog, [&] {
        if (!dialog.isVisible()) return;
        const auto [written, error] = movieJob.result();
        if (written) { dialog.done(movieWritten); return; }
        movieProgress->hide();
        for (int i = 0; i < form->rowCount(); ++i)
            for (const auto role : {QFormLayout::FieldRole, QFormLayout::SpanningRole})
                if (QLayoutItem *item = form->itemAt(i, role); item && item->widget()) item->widget()->setEnabled(true);
        gifLoop->setEnabled(gifMoves);
        buttons->button(QDialogButtonBox::Save)->setEnabled(true);
        status->setText(error);   // nothing when it was canceled
    });
    auto *timer = new QTimer(&dialog);
    timer->setSingleShot(true);
    timer->setInterval(80);
    const auto source = [&] { return kind() == Exr || (kind() == Png && sixteenBit->isChecked()) ? deepOriginal : original; };
    const auto setRow = [form](QWidget *field, bool visible) { form->setRowVisible(field, visible); };
    const auto supportsCMYK = [&] { return kind() == Jpeg || kind() == Pdf || kind() == Tiff; };
    // CMYK is kept while another format shows, and off each time the dialog opens, as most exports are for screens.
    const auto cmykProfile = [&]() -> std::optional<CMYKProfile> {
        if (!supportsCMYK() || color->currentIndex() != 1 || profiles->currentIndex() < 0 || profiles->currentIndex() >= available.size()) return std::nullopt;
        return available[profiles->currentIndex()];
    };
    QString fileSize, described;
    // The file, written off the GUI thread as the settings change, so its size shows before it's saved; the same bytes are
    // saved when nothing changed since (mac ExportAsSheet). One at a time: what changed meanwhile is written next.
    std::optional<StillRequest> stillWanted, stillRunning, stillReady;
    StillFile still;
    QFutureWatcher<StillFile> stillWatcher;
    const auto stillRequest = [&] {
        StillRequest request;
        request.kind = kind();
        if (request.kind == Psd) return request;
        request.size = QSize(width->value(), height->value());
        if (request.kind == Pack) {
            for (int c = 0; c < 4; ++c) { const auto id = channels[c]->currentData().toString(); request.channels[c] = {QUuid(id), id == QLatin1String("white")}; }
            return request;
        }
        request.sixteenBit = request.kind == Png && hasDeep && sixteenBit->isChecked();
        if (request.kind == Jpeg || request.kind == Webp) request.quality = quality->value();
        request.profile = cmykProfile();
        if (request.kind == Jpeg || request.kind == Pdf || request.profile) request.matte = matte.rgb();
        return request;
    };
    const auto showStill = [&] {
        const bool ready = stillReady && stillWanted && *stillReady == *stillWanted;
        summary->setText(described + QStringLiteral("    ") + (!ready ? tr("Updating…") : still.error.isEmpty() ? QLocale().formattedDataSize(still.data.size()) : QString()));
        if (ready && !still.error.isEmpty()) {
            status->setText(still.error);
            buttons->button(QDialogButtonBox::Save)->setEnabled(false);
        }
    };
    const auto startStill = [&] {
        if (!stillWanted || stillRunning || (stillReady && *stillReady == *stillWanted)) return;
        stillRunning = stillWanted;
        stillWatcher.setFuture(QtConcurrent::run([document = *document_, image = source(), request = *stillWanted] { return encodeStill(document, image, request); }));
    };
    connect(&stillWatcher, &QFutureWatcherBase::finished, &dialog, [&] {
        if (!stillRunning) return;
        still = stillWatcher.result();
        stillReady = std::exchange(stillRunning, std::nullopt);
        startStill();
        if (stillWanted) showStill();
    });
    // The animated GIF, encoded off the GUI thread as the settings change (mac GIFExporter.encode), then played from
    // its own decoded frames, so the preview is the file that will be written.
    struct GifResult { QByteArray data; QVector<QImage> frames; QVector<qint64> durations; QString error; };
    struct GifRequest { QSize size; bool loop = true, transparency = true; QRgb background = 0; bool operator==(const GifRequest &) const = default; };
    std::optional<GifRequest> gifReady, gifPending;   // what gifResult was encoded for, and what's being encoded
    GifResult gifResult;
    int gifGeneration = 0, gifIndex = 0;
    bool gifPlaying = true;
    auto gifCancel = std::make_shared<std::atomic_bool>(false);
    QFuture<GifResult> gifFuture;
    QFutureWatcher<GifResult> gifWatcher;
    const auto gifRequest = [&](const QSize &size) {
        return GifRequest{size, gifLoop->isChecked(), gifTransparent->isChecked(), gifTransparent->isChecked() ? 0 : gifMatte.rgb()};
    };
    GifPlayback gifPlayback;
    QElapsedTimer gifClock;
    auto *gifTimer = new QTimer(&dialog);
    gifTimer->setSingleShot(true);
    gifTimer->setTimerType(Qt::PreciseTimer);
    const auto showGifFrame = [&](int index) {
        if (!shownItem || index < 0 || index >= gifResult.frames.size()) return;
        gifIndex = index;
        const QImage &frame = gifResult.frames[index];
        shownItem->setPixmap(QPixmap::fromImage(frame));
        shownItem->setScale(frame.width() > 0 ? scene->sceneRect().width() / frame.width() : 1.0);
    };
    const auto updateGifPlay = [&] {
        const bool animated = kind() == Gif && gifReady && gifResult.frames.size() > 1;
        gifPlay->setVisible(animated);
        gifPlay->setIcon(dialog.style()->standardIcon(gifPlaying ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
        gifPlay->setToolTip(gifPlaying ? tr("Pause the animation preview.") : tr("Play the animation preview."));
        gifPlay->setAccessibleName(gifPlaying ? tr("Pause animation preview") : tr("Play animation preview"));
    };
    const auto scheduleGif = [&] {
        if (!gifPlayback.valid()) return;
        gifTimer->start(int(std::max<qint64>(0, (gifPlayback.next() - gifClock.nsecsElapsed() / 1000 + 999) / 1000)));
    };
    const auto startGif = [&] {
        gifTimer->stop();
        if (!gifPlaying || !gifReady || gifResult.frames.size() < 2) return;
        gifPlayback = GifPlayback(gifResult.durations, gifIndex, gifReady->loop);
        gifClock.restart();
        scheduleGif();
    };
    connect(gifTimer, &QTimer::timeout, &dialog, [&] {
        const auto step = gifPlayback.advance(gifClock.nsecsElapsed() / 1000);
        if (step.show >= 0) showGifFrame(step.show);
        if (step.finished) { gifPlaying = false; updateGifPlay(); return; }
        scheduleGif();
    });
    connect(gifPlay, &QPushButton::clicked, &dialog, [&] {
        // Played once to its end, Play starts it again from the first frame.
        if (!gifPlaying && gifReady && !gifReady->loop && gifIndex == gifResult.frames.size() - 1) showGifFrame(0);
        gifPlaying = !gifPlaying;
        updateGifPlay();
        if (gifPlaying) startGif(); else gifTimer->stop();
    });
    const auto stopGifEncoding = [&] {
        gifCancel->store(true);
        gifCancel = std::make_shared<std::atomic_bool>(false);
        ++gifGeneration;
    };
    connect(&gifWatcher, &QFutureWatcher<GifResult>::finished, &dialog, [&] {
        if (gifWatcher.property("generation").toInt() != gifGeneration) return;
        GifResult result = gifWatcher.result();
        if (!gifPending) return;
        const GifRequest request = *gifPending;
        if (!result.error.isEmpty() || result.frames.isEmpty()) {
            status->setText(result.error.isEmpty() ? tr("Could not render export preview.") : result.error);
            buttons->button(QDialogButtonBox::Save)->setEnabled(false);
            return;
        }
        gifResult = std::move(result);
        gifReady = request;
        gifIndex = 0; gifPlaying = true;
        showGifFrame(0);
        summary->setText(tr("Up to 256 colors · sRGB") + QStringLiteral("    ") + QLocale().formattedDataSize(gifResult.data.size()));
        buttons->button(QDialogButtonBox::Save)->setEnabled(true);
        updateGifPlay();
        startGif();
    });
    const auto encodeGif = [&](const QSize &size) {
        const GifRequest request = gifRequest(size);
        if (gifReady && *gifReady == request) {
            showGifFrame(gifIndex);
            summary->setText(tr("Up to 256 colors · sRGB") + QStringLiteral("    ") + QLocale().formattedDataSize(gifResult.data.size()));
            updateGifPlay(); startGif(); return;
        }
        stopGifEncoding();
        gifReady.reset(); gifResult = {};
        buttons->button(QDialogButtonBox::Save)->setEnabled(false);
        summary->setText(tr("Up to 256 colors · sRGB") + QStringLiteral("    ") + tr("Updating…"));
        updateGifPlay();
        const int generation = gifGeneration;
        const auto cancel = gifCancel;
        QPointer<QLabel> progressLabel(summary);
        QPointer<QDialog> owner(&dialog);
        gifFuture = QtConcurrent::run([snapshot = *document_, request, cancel, generation, progressLabel, owner, &gifGeneration]() {
            GifResult result;
            QString error;
            const auto encoded = GifIO::encode(snapshot, request.size, request.loop, request.transparency, &error, [&](int done, int total) {
                if (cancel->load()) return false;
                if (done < total && owner) QMetaObject::invokeMethod(owner, [progressLabel, done, total, generation, &gifGeneration] {
                    if (progressLabel && generation == gifGeneration)
                        progressLabel->setText(QObject::tr("Up to 256 colors · sRGB") + QStringLiteral("    ") +
                                               QObject::tr("Encoding frame %1 of %2…").arg(std::min(done + 1, total)).arg(total));
                }, Qt::QueuedConnection);
                return true;
            }, QColor::fromRgb(request.background));
            if (!encoded) { result.error = cancel->load() ? QString() : error; return result; }
            result.data = *encoded;
            const auto animation = GifIO::read(result.data, &error);
            if (!animation) { result.error = error; return result; }
            for (const auto &frame : animation->frames) {
                result.frames.append(animation->frame(frame.index));
                result.durations.append(qint64(std::max(1, animation->delay(frame.index))) * 1000);
            }
            return result;
        });
        gifWatcher.setProperty("generation", generation);
        gifPending = request;
        gifWatcher.setFuture(gifFuture);
    };
    const auto refresh = [&] {
        fileSize.clear();
        gifTimer->stop();
        const int f = kind();
        if (f != Gif) { stopGifEncoding(); gifReady.reset(); gifResult = {}; updateGifPlay(); }
        for (auto *channel : channels) setRow(channel, f == Pack);
        setRow(gifLoop, f == Gif); setRow(gifTransparent, f == Gif); setRow(gifFrames, f == Gif);
        // A Photoshop file keeps every layer as it is, at the document's size.
        setRow(sizeOptions, f != Psd);
        setRow(psdChanges, f == Psd && !psdChanges->text().isEmpty());
        if (f == Psd) { const QSignalBlocker a(width), b(height); width->setValue(original.width()); height->setValue(original.height()); }
        showScale();
        setRow(color, supportsCMYK());
        const bool cmyk = supportsCMYK() && color->currentIndex() == 1;
        const auto profile = cmykProfile();
        setRow(profileRow, cmyk);
        setRow(quality, f == Jpeg || f == Webp);
        setRow(movieQuality, f == Mov);
        quality->setToolTip(f == Webp ? tr("At 100%, WebP is lossless: every pixel is kept, as in a PNG.") : QString());
        setRow(sixteenBit, f == Png && hasDeep);
        const double dpi = document_->resolution > 0 ? document_->resolution : 72;
        const auto inches = [&](int pixels) { return QLocale().toString(std::round(pixels / dpi * 100) / 100, 'g', 8); };
        page->setText(tr("%1 × %2 in at %3 DPI").arg(inches(width->value()), inches(height->value())).arg(qRound(dpi)));
        setRow(page, f == Pdf);
        const QColor background = f == Gif ? gifMatte : matte;
        matteButton->setStyleSheet(QStringLiteral("background-color: %1;").arg(background.name()));
        setRow(matteButton, f == Jpeg || f == Pdf || f == Mov || cmyk || (f == Gif && !gifTransparent->isChecked()));
        stillWanted.reset();
        if (f == Webp && std::max(width->value(), height->value()) > ImageExporter::webpMaxSide()) {
            buttons->button(QDialogButtonBox::Save)->setEnabled(false);
            status->setText(tr("WebP images can be up to 16,383 pixels on a side. Export a smaller size."));
            return;
        }
        qint64 movieSize = 0;
        if (f == Mov) {
            QString error;
            movieSize = MovieExporter::estimatedSize(*document_, QSize(width->value(), height->value()), &error);
            if (movieSize <= 0) {
                buttons->button(QDialogButtonBox::Save)->setEnabled(false);
                status->setText(error);
                return;
            }
        }
        const bool valid = qint64(width->value()) * height->value() <= DocumentLimits::maxSurfacePixels &&
                           (!cmyk || profile);
        buttons->button(QDialogButtonBox::Save)->setEnabled(valid);
        status->setText(
            valid ? QString()
                  : tr("Choose dimensions within the surface limit and a CMYK profile when exporting CMYK."));
        const QSize requested(width->value(), height->value());
        const QSize size = requested.width() > 8192 || requested.height() > 8192
                               ? requested.scaled(8192, 8192, Qt::KeepAspectRatio)
                               : requested;
        QImage shown = f == Pack ? pack(size) : source().scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        if (f == Pack) for (int y = 0; y < shown.height(); ++y) for (int x = 0; x < shown.width(); ++x) shown.scanLine(y)[x * 4 + 3] = 255;
        if (shown.isNull()) { status->setText(tr("Could not render export preview.")); buttons->button(QDialogButtonBox::Save)->setEnabled(false); return; }
        if (f == Jpeg || f == Pdf || f == Mov || cmyk) {
            QImage flat(shown.size(), QImage::Format_RGB32);
            flat.fill(matte);
            {
                QPainter p(&flat);
                p.drawImage(0, 0, shown);
            }
            shown = flat;
        }
        if (profile)
            shown = CMYK::proof(shown, *profile);
        if (f == Webp) {
            const auto encoded = ImageExporter::webp(shown, quality->value() / 100.0);
            if (encoded) shown = encoded->preview;
            if (encoded && size == requested) fileSize = QLocale().formattedDataSize(encoded->data.size());
        }
        if (f == Jpeg && !cmyk) {
            const auto encoded = ImageExporter::jpeg(shown, quality->value(), matte, document_->resolution);
            if (encoded)
                shown = encoded->preview;
            // The preview is the full export up to 8192 pixels a side, so its size is the file's.
            if (encoded && size == requested)
                fileSize = QLocale().formattedDataSize(encoded->data.size());
        }
        if (f == Gif && !gifTransparent->isChecked()) {
            QImage flat(shown.size(), QImage::Format_RGB32);
            flat.fill(gifMatte);
            { QPainter p(&flat); p.drawImage(0, 0, shown); }
            shown = flat;
        }
        described = f == Psd ? tr("Layers, folders and masks kept · sRGB")
            : f == Pack ? tr("Each channel from a layer, read as grayscale · PNG")
            : f == Gif ? tr("Up to 256 colors · sRGB")
            : f == Mov ? tr("Plays the longest movie layer, with its sound")
            : f == Exr ? tr("Brighter than white kept · Transparency kept")
            : cmyk ? tr("CMYK – %1").arg(profile ? profile->name : tr("No profile"))
            : f == Webp ? tr("Transparency kept · sRGB") + (quality->value() >= 100 ? tr(" · Lossless") : QString())
            : f == Png || f == Tiff ? tr("Transparency kept · sRGB") : tr("sRGB");
        if (f == Mov) {
            summary->setText(described + QStringLiteral("    ") + tr("About %1").arg(QLocale().formattedDataSize(qint64(double(movieSize) * MovieExporter::share(MovieQuality(movieQuality->currentIndex()))))));
            summary->setToolTip(tr("An estimate: plain footage takes less, busy footage can take more"));
        } else {
            summary->setText(fileSize.isEmpty() ? described : described + QStringLiteral("    ") + fileSize);
            summary->setToolTip({});
        }
        if (valid && f != Gif && f != Mov && fileSize.isEmpty()) { stillWanted = stillRequest(); startStill(); showStill(); }
        scene->clear();
        auto *item = scene->addPixmap(QPixmap::fromImage(DeepImage::dithered(shown)));
        shownItem = item;
        item->setScale(double(requested.width()) / shown.width());
        scene->setSceneRect(QRectF(QPointF(), QSizeF(requested)));
        if (fitPreview) zoomTo(std::nullopt); else showZoom();
        // GIF: the still above shows until the file's own frames are ready, which then play.
        if (f == Gif && valid && size == requested) encodeGif(requested);
    };
    connect(scale, &QComboBox::activated, &dialog, [&] {
        const double factor = scale->currentData().toInt() / 100.0;
        const QSignalBlocker blockWidth(width), blockHeight(height);
        width->setValue(std::max(1, qRound(original.width() * factor)));
        height->setValue(std::max(1, qRound(original.height() * factor)));
        timer->start();
    });
    for (auto *channel : channels) connect(channel, &QComboBox::currentIndexChanged, timer, qOverload<>(&QTimer::start));
    for (auto *option : {gifLoop, gifTransparent}) connect(option, &QCheckBox::toggled, timer, qOverload<>(&QTimer::start));
    connect(sixteenBit, &QCheckBox::toggled, timer, qOverload<>(&QTimer::start));
    connect(timer, &QTimer::timeout, &dialog, refresh);
    connect(matteButton, &QPushButton::clicked, &dialog, [&] {
        QColor &background = kind() == Gif ? gifMatte : matte;
        const QColor color = ColorPickerDialog::getColor(background, &dialog, tr("Export Background"));
        if (color.isValid()) {
            background = color;
            timer->start();
        }
    });
    for (auto *spin : {width, height, quality})
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), timer, qOverload<>(&QTimer::start));
    for (auto *combo : {format, color, profiles, movieQuality})
        connect(combo, &QComboBox::currentIndexChanged, timer, qOverload<>(&QTimer::start));
    refresh();
    const int accepted = dialog.exec();
    preview->resized = {};
    preview->doubleClicked = {};
    gifTimer->stop();
    const bool gifCurrent = gifReady && *gifReady == gifRequest(QSize(width->value(), height->value()));
    const QByteArray encodedGif = gifCurrent ? gifResult.data : QByteArray();
    stopGifEncoding();
    gifFuture.waitForFinished();
    movieJob.disconnect(&dialog);
    movieJob.waitForFinished();
    if (accepted != QDialog::Accepted)
        return;
    timer->stop();
    session_.exportedFormat = kindExtensions[kind()];
    QSettings().setValue(QStringLiteral("lastExportFormat"), kindExtensions[kind()]);
    if (kind() == Jpeg || kind() == Webp)
        QSettings().setValue(QStringLiteral("jpegExportQuality"), quality->value());
    const QStringList extensions{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("pdf"),
                                 QStringLiteral("exr"), QStringLiteral("tiff"), QStringLiteral("gif"), QStringLiteral("png"), QStringLiteral("psd"), QStringLiteral("webp"), QStringLiteral("mov")};
    const QString ext = extensions[kind()];
    const QString path = askPath(ext, this);
    if (path.isEmpty())
        return;
    if (kind() == Gif) {
        QString error;
        // The file previewed is the one written; encoded again only if the preview hadn't finished.
        if (!encodedGif.isEmpty() ? !ImageExporter::writeAtomically(encodedGif, path, &error)
                                  : !GifIO::write(*document_, path, QSize(width->value(), height->value()), gifLoop->isChecked(), gifTransparent->isChecked(), &error, gifMatte))
            QMessageBox::warning(this, tr("Could Not Export GIF"), error);
        return;
    }
    const StillRequest wanted = stillRequest();
    StillFile file;
    if (stillReady && *stillReady == wanted) file = still;
    else {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        file = stillRunning && *stillRunning == wanted ? stillWatcher.result() : encodeStill(*document_, source(), wanted);
        QApplication::restoreOverrideCursor();
    }
    QString error = file.error;
    if (file.data.isEmpty() || !ImageExporter::writeAtomically(file.data, path, &error))
        QMessageBox::warning(this, tr("Export Failed"), error);
}
} // namespace compositor
