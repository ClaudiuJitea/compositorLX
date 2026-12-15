#include "ui/MainWindow.h"
#include "ui/CanvasWidget.h"
#include "ui/ShortcutManager.h"
#include "ui/ColorPickerDialog.h"
#include "ui/SegmentedControl.h"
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
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QPainter>
#include <QRegularExpression>
#include <QTimer>
#include <QShortcut>
#include "io/PSDWriter.h"
#include <QDir>
#include <QLineF>
#include <QVBoxLayout>

namespace compositor
{
namespace
{
class ExportPreviewView final : public QGraphicsView
{
  public:
    using QGraphicsView::QGraphicsView;
    std::function<void()> resized;

  protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QGraphicsView::resizeEvent(event);
        if (resized)
            resized();
    }
};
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
void MainWindow::scanlinesDialog()
{
    const auto *layer = session_.activeLayer();
    if (!layer || layer->image.isNull())
        return;
    const Layer original = *layer;
    const QUuid id = layer->id;
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("scanlinesDialog"));
    dialog.setWindowTitle(tr("Scanlines"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    ScanlinesSettings settings = scanlinesSettings_;
    const auto field = [&](const QString &title, const QString &name, double &value, double lo, double hi) {
        auto *spin = new QDoubleSpinBox(&dialog);
        spin->setObjectName(name);
        spin->setRange(lo, hi);
        spin->setValue(value);
        form->addRow(title, spin);
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog,
                [&value](double v) { value = v; });
        return spin;
    };
    field(tr("Spacing"), QStringLiteral("scanSpacing"), settings.lineSpacing, 2, 32);
    field(tr("Thickness"), QStringLiteral("scanThickness"), settings.thickness, 5, 100);
    field(tr("Black Level"), QStringLiteral("scanBlackLevel"), settings.blackLevel, 0, 100);
    field(tr("Glow"), QStringLiteral("scanGlow"), settings.glow, 0, 100);
    field(tr("Dots by Tone"), QStringLiteral("scanDots"), settings.dots, 0, 100);
    field(tr("Wobble"), QStringLiteral("scanWobble"), settings.wobble, 0, 64);
    field(tr("Displace"), QStringLiteral("scanDisplace"), settings.displace, -100, 100);
    field(tr("Smoothness"), QStringLiteral("scanSmoothness"), settings.smoothness, 0, 100);
    field(tr("Threshold"), QStringLiteral("scanThreshold"), settings.threshold, 0, 100);
    field(tr("Color Split"), QStringLiteral("scanSplit"), settings.split, 0, 16);
    field(tr("Density"), QStringLiteral("scanDensity"), settings.density, -100, 100);
    field(tr("Contrast"), QStringLiteral("scanContrast"), settings.contrast, -100, 100);
    auto *colors = new QComboBox(&dialog);
    colors->addItems({tr("Black & White"), tr("Two Colors"), tr("Original Colors")});
    colors->setCurrentIndex(int(settings.colors));
    form->addRow(tr("Colors"), colors);
    settings.dark = {session_.foregroundColor().redF(), session_.foregroundColor().greenF(),
                     session_.foregroundColor().blueF()};
    settings.light = {session_.backgroundColor().redF(), session_.backgroundColor().greenF(),
                      session_.backgroundColor().blueF()};
    connect(colors, &QComboBox::currentIndexChanged, &dialog,
            [&](int i) { settings.colors = DitherColors(i); });
    auto *enabled = new QCheckBox(tr("Preview"), &dialog);
    enabled->setChecked(true);
    layout->addWidget(enabled);
    auto *timer = new QTimer(&dialog);
    timer->setSingleShot(true);
    timer->setInterval(60);
    session_.beginEdit(QStringLiteral("Scanlines"));
    const auto preview = [&] {
        if (enabled->isChecked())
            previewFilter(&dialog, id, original, [value = settings](EditorSession &s) { return s.applyScanlines(value); });
        else
            session_.rollbackLayer(id, original);
        canvas_->invalidateDocument();
    };
    connect(timer, &QTimer::timeout, &dialog, preview);
    for (auto *spin : dialog.findChildren<QDoubleSpinBox *>())
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), timer, qOverload<>(&QTimer::start));
    connect(enabled, &QCheckBox::toggled, &dialog, [&] { timer->start(); });
    connect(colors, &QComboBox::currentIndexChanged, &dialog, [&] { timer->start(); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    preview();
    const int result = runPortDialog(dialog);
    timer->stop();
    session_.rollbackLayer(id, original);
    if (result == QDialog::Accepted) {
        session_.applyScanlines(settings);
        scanlinesSettings_ = settings;
    }
    session_.endEdit();
    syncDocumentViews();
}
void MainWindow::progressiveBlurDialog()
{
    if (session_.activeLayer() && session_.activeLayer()->adjustment.value("kind").toString() == "Progressive Blur") { filterLayerDialog("Progressive Blur"); return; }
    const auto *layer = session_.activeLayer();
    if (!layer || layer->image.isNull())
        return;
    const Layer original = *layer;
    const QUuid id = layer->id;
    ProgressiveBlurSettings settings;
    const auto box = layer->transform;
    settings.start = box.origin + QPointF(box.size.width() / 2, box.size.height() * .35);
    settings.end = box.origin + QPointF(box.size.width() / 2, box.size.height());
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("progressiveBlurDialog"));
    dialog.setWindowTitle(tr("Progressive Blur"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *from = new QDoubleSpinBox(&dialog), *to = new QDoubleSpinBox(&dialog);
    from->setObjectName(QStringLiteral("progressiveFrom"));
    to->setObjectName(QStringLiteral("progressiveTo"));
    for (auto *spin : {from, to})
        spin->setRange(0, 250);
    to->setValue(20);
    form->addRow(tr("From"), from);
    form->addRow(tr("To"), to);
    auto *radial = new QCheckBox(tr("Radial"), &dialog), *inverted = new QCheckBox(tr("Invert"), &dialog),
         *enabled = new QCheckBox(tr("Preview"), &dialog);
    enabled->setChecked(true);
    layout->addWidget(radial);
    layout->addWidget(inverted);
    layout->addWidget(enabled);
    auto *timer = new QTimer(&dialog);
    timer->setSingleShot(true);
    timer->setInterval(70);
    session_.beginEdit(QStringLiteral("Progressive Blur"));
    const auto preview = [&] {
        settings.from = from->value();
        settings.to = to->value();
        settings.radial = radial->isChecked();
        settings.inverted = inverted->isChecked();
        if (enabled->isChecked())
            previewFilter(&dialog, id, original, [value = settings](EditorSession &s) { return s.applyProgressiveBlur(value); });
        else
            session_.rollbackLayer(id, original);
        canvas_->invalidateDocument();
    };
    connect(timer, &QTimer::timeout, &dialog, preview);
    for (auto *spin : {from, to})
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), timer, qOverload<>(&QTimer::start));
    for (auto *check : {radial, inverted, enabled})
        connect(check, &QCheckBox::toggled, &dialog, [&] { timer->start(); });
    canvas_->setProbeMode(true);
    canvas_->probeOverlay = [&](QPainter &p, const QRectF &rect, double zoom) {
        CanvasWidget::paintProgressiveLine(p, rect.topLeft() + settings.start * zoom, rect.topLeft() + settings.end * zoom, settings.radial);
    };
    bool movesStart = false;
    // Grabs the blurred end or the sharp start within 10 screen pixels, else starts a new line sharp at the pointer
    // (mac EditorCanvas.beginProgressiveDrag).
    const auto press = connect(canvas_, &CanvasWidget::probePressed, &dialog, [&](QPointF point) {
        const double threshold = 10 / std::max(.001, canvas_->zoom());
        if (QLineF(point, settings.end).length() <= threshold) movesStart = false;
        else if (QLineF(point, settings.start).length() <= threshold) movesStart = true;
        else { settings.start = settings.end = point; movesStart = false; }
        canvas_->update();
        timer->start();
    });
    const auto move = connect(canvas_, &CanvasWidget::probeMoved, &dialog, [&](QPointF point, bool dragging) {
        if (dragging) {
            if (movesStart)
                settings.start = point;
            else
                settings.end = point;
            canvas_->update();
            timer->start();
        }
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    preview();
    const int result = runPortDialog(dialog);
    timer->stop();
    disconnect(press);
    disconnect(move);
    canvas_->setProbeMode(false);
    canvas_->probeOverlay = {};
    session_.rollbackLayer(id, original);
    if (result == QDialog::Accepted)
        session_.applyProgressiveBlur(settings);
    session_.endEdit();
    syncDocumentViews();
}
} // namespace compositor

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
void MainWindow::setupCMYK(QMenu *view)
{
    auto *menu = view->addMenu(tr("CMYK"));
    auto *proof = menu->addAction(tr("Proof Colors"));
    proof->setObjectName(QStringLiteral("cmdProofColors"));
    proof->setCheckable(true);
    proof->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Y));
    addAction(proof);
    auto *gamut = menu->addAction(tr("Gamut Warning"));
    gamut->setObjectName(QStringLiteral("cmdGamutWarning"));
    gamut->setCheckable(true);
    gamut->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Y));
    addAction(gamut);
    const auto apply = [this, proof, gamut] {
        canvas_->setGamutWarning(gamut->isChecked(), proof->isChecked());
        canvas_->setProofProfile(proof->isChecked() || gamut->isChecked() ? CMYK::chosen() : std::nullopt);
    };
    connect(proof, &QAction::toggled, this, [apply] { apply(); });
    connect(gamut, &QAction::toggled, this, [apply] { apply(); });
    ShortcutManager::instance().registerAction(QStringLiteral("Menus:Proof Colors"), proof);
    ShortcutManager::instance().registerAction(QStringLiteral("Menus:Gamut Warning"), gamut);
    auto *profiles = menu->addMenu(tr("Proof Profile"));
    const auto refresh = [profiles, apply] {
        profiles->clear();
        const auto chosen = CMYK::chosen();
        for (const auto &p : CMYK::installed()) {
            auto *action = profiles->addAction(p.name);
            action->setCheckable(true);
            action->setChecked(chosen && chosen->data == p.data);
            QObject::connect(action, &QAction::triggered, profiles, [p, apply] {
                CMYK::choose(p);
                apply();
            });
        }
    };
    connect(profiles, &QMenu::aboutToShow, this, refresh);
    auto *load = menu->addAction(tr("Load Profile…"));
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
    QImage checks(16, 16, QImage::Format_RGB32);
    {
        QPainter p(&checks);
        p.fillRect(checks.rect(), QColor(228, 228, 228));
        p.fillRect(0, 0, 8, 8, QColor(188, 188, 188));
        p.fillRect(8, 8, 8, 8, QColor(188, 188, 188));
    }
    preview->setBackgroundBrush(QBrush(QPixmap::fromImage(checks)));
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
    preview->resized = [&] {
        if (fitPreview)
            preview->fitInView(scene->sceneRect(), Qt::KeepAspectRatio);
    };
    for (const QString &label : {tr("Fit"), tr("100%"), QStringLiteral("−"), QStringLiteral("+")}) {
        auto *button = new QPushButton(label, &dialog);
        zoomRow->addWidget(button);
        connect(button, &QPushButton::clicked, &dialog, [&, label] {
            if (label == tr("Fit")) {
                fitPreview = true;
                preview->fitInView(scene->sceneRect(), Qt::KeepAspectRatio);
            } else if (label == tr("100%")) {
                fitPreview = false;
                preview->resetTransform();
            } else {
                fitPreview = false;
                preview->scale(label == QStringLiteral("+") ? 1.5 : 1 / 1.5,
                               label == QStringLiteral("+") ? 1.5 : 1 / 1.5);
            }
        });
    }
    zoomRow->addStretch();
    layout->addLayout(zoomRow);
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *format = new QComboBox(&dialog);
    format->setObjectName(QStringLiteral("exportFormat"));
    enum Kind { Png, Jpeg, Pdf, Exr, Tiff, Gif, Pack, Psd, Webp };
    // JPEG and PNG first, as on macOS, then TIFF, PDF and (with an HDR layer) EXR.
    format->addItem(tr("JPEG"), Jpeg);
    format->addItem(tr("PNG"), Png);
    // WebP for the web (mac 1.9.3), after the everyday two.
    format->addItem(tr("WebP"), Webp);
    format->addItem(tr("TIFF"), Tiff);
    format->addItem(tr("Channel Pack (PNG)"), Pack);
    format->addItem(tr("PDF"), Pdf);
    format->addItem(tr("GIF"), Gif);
    if (hasHDR)
        format->addItem(tr("OpenEXR"), Exr);
    // The layers, for Photoshop and After Effects; last, as an interchange format (mac a0cc980).
    format->addItem(tr("PSD"), Psd);
    format->setToolTip(tr("Other formats: WebP for the web, TIFF, PDF and GIF%1, Channel Pack for game textures, and PSD to keep the layers for Photoshop")
                           .arg(hasHDR ? tr(", EXR to keep light brighter than white") : QString()));
    // The format this document was last exported in; else, for a document begun as an image, that image's format; else
    // the one last used in any document, remembered between launches (mac 2facf90).
    const QStringList kindExtensions{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("pdf"),
                                     QStringLiteral("exr"), QStringLiteral("tiff"), QStringLiteral("gif"), QStringLiteral("pack"),
                                     QStringLiteral("psd"), QStringLiteral("webp")};
    const QString remembered = QSettings().value(QStringLiteral("lastExportFormat"), QStringLiteral("png")).toString();
    const QString starting = !session_.exportedFormat.isEmpty() ? session_.exportedFormat
        : ImageExporter::startingFormat(session_.sourceImagePath, document_->projectPath, remembered);
    const int lastFormat = std::max(0, int(kindExtensions.indexOf(starting)));
    const int startFormat = jpegDefault ? Jpeg : lastFormat == Exr && !hasHDR ? Png : lastFormat;
    format->setCurrentIndex(std::max(0, format->findData(startFormat)));
    const auto kind = [format] { return format->currentData().toInt(); };
    form->addRow(tr("Format"), format);
    auto *gifLoop = new QCheckBox(tr("Loop forever"), &dialog); gifLoop->setChecked(true);
    auto *gifTransparent = new QCheckBox(tr("Transparency"), &dialog); gifTransparent->setChecked(true);
    form->addRow(gifLoop); form->addRow(gifTransparent);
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
    form->addRow(tr("Width"), width);
    form->addRow(tr("Height"), height);
    auto *lock = new QCheckBox(tr("Keep Aspect Ratio"), &dialog);
    lock->setChecked(true);
    auto *scale = new QComboBox(&dialog);
    scale->setObjectName(QStringLiteral("exportScale"));
    scale->setToolTip(tr("Scale the export: the document stays as it is"));
    for (int percent : {25, 50, 75, 100, 200})
        scale->addItem(QStringLiteral("%1%").arg(percent), percent);
    scale->setCurrentIndex(3);
    auto *sizeRow = new QHBoxLayout;
    sizeRow->addWidget(lock);
    sizeRow->addStretch();
    sizeRow->addWidget(scale);
    auto *sizeOptions = new QWidget(&dialog);
    sizeOptions->setLayout(sizeRow);
    sizeRow->setContentsMargins(0, 0, 0, 0);
    form->addRow(sizeOptions);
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
    form->addRow(tr("Quality"), quality);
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
    const auto chosen = CMYK::chosen();
    if (chosen && std::none_of(available.cbegin(), available.cend(),
                               [&](const auto &p) { return p.data == chosen->data; }))
        available.prepend(*chosen);
    for (const auto &p : available)
        profiles->addItem(p.name);
    form->addRow(tr("Profile"), profiles);
    QColor matte = Qt::white;
    auto *matteButton = new QPushButton(tr("Background Color…"), &dialog);
    form->addRow(tr("Matte"), matteButton);
    auto *status = new QLabel(&dialog);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto *summary = new QLabel(&dialog);
    summary->setObjectName(QStringLiteral("exportSummary"));
    layout->addWidget(summary);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *timer = new QTimer(&dialog);
    timer->setSingleShot(true);
    timer->setInterval(80);
    const auto source = [&] { return kind() == Exr || (kind() == Png && sixteenBit->isChecked()) ? deepOriginal : original; };
    const auto setRow = [form](QWidget *field, bool visible) { form->setRowVisible(field, visible); };
    QString fileSize;
    // The animated GIF, encoded off the GUI thread as the settings change (mac GIFExporter.encode), then played from
    // its own decoded frames, so the preview is the file that will be written.
    struct GifResult { QByteArray data; QVector<QImage> frames; QVector<qint64> durations; QString error; };
    struct GifRequest { QSize size; bool loop = true, transparency = true; bool operator==(const GifRequest &) const = default; };
    std::optional<GifRequest> gifReady, gifPending;   // what gifResult was encoded for, and what's being encoded
    GifResult gifResult;
    int gifGeneration = 0, gifIndex = 0;
    bool gifPlaying = true;
    auto gifCancel = std::make_shared<std::atomic_bool>(false);
    QFuture<GifResult> gifFuture;
    QFutureWatcher<GifResult> gifWatcher;
    QGraphicsPixmapItem *shownItem = nullptr;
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
        const GifRequest request{size, gifLoop->isChecked(), gifTransparent->isChecked()};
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
            });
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
        setRow(gifLoop, f == Gif); setRow(gifTransparent, f == Gif);
        // A Photoshop file keeps every layer as it is, at the document's size.
        setRow(width, f != Psd); setRow(height, f != Psd); setRow(sizeOptions, f != Psd);
        setRow(psdChanges, f == Psd && !psdChanges->text().isEmpty());
        if (f == Psd) { const QSignalBlocker a(width), b(height); width->setValue(original.width()); height->setValue(original.height()); }
        setRow(color, f != Psd); setRow(profiles, f != Psd);
        const bool supportsCMYK = f == Jpeg || f == Pdf || f == Tiff;
        setRow(quality, f == Jpeg || f == Webp);
        quality->setToolTip(f == Webp ? tr("At 100%, WebP is lossless: every pixel is kept, as in a PNG.") : QString());
        setRow(sixteenBit, f == Png && hasDeep);
        color->setEnabled(supportsCMYK);
        if (!supportsCMYK)
            color->setCurrentIndex(0);
        profiles->setEnabled(color->currentIndex() == 1);
        quality->setEnabled(f == Jpeg || f == Webp);
        if (f == Webp && std::max(width->value(), height->value()) > ImageExporter::webpMaxSide()) {
            buttons->button(QDialogButtonBox::Save)->setEnabled(false);
            status->setText(tr("WebP images can be up to 16,383 pixels on a side. Export a smaller size."));
            return;
        }
        const bool valid = qint64(width->value()) * height->value() <= DocumentLimits::maxSurfacePixels &&
                           (color->currentIndex() != 1 || !available.isEmpty());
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
        if (f == Jpeg || f == Pdf || color->currentIndex() == 1) {
            QImage flat(shown.size(), QImage::Format_RGB32);
            flat.fill(matte);
            {
                QPainter p(&flat);
                p.drawImage(0, 0, shown);
            }
            shown = flat;
        }
        if (color->currentIndex() == 1 && !available.isEmpty())
            shown = CMYK::proof(shown, available[profiles->currentIndex()]);
        if (f == Webp) {
            const auto encoded = ImageExporter::webp(shown, quality->value() / 100.0);
            if (encoded) shown = encoded->preview;
            if (encoded && size == requested) fileSize = QLocale().formattedDataSize(encoded->data.size());
        }
        if (f == Jpeg && color->currentIndex() == 0) {
            const auto encoded = ImageExporter::jpeg(shown, quality->value(), matte, document_->resolution);
            if (encoded)
                shown = encoded->preview;
            // The preview is the full export up to 8192 pixels a side, so its size is the file's.
            if (encoded && size == requested)
                fileSize = QLocale().formattedDataSize(encoded->data.size());
        }
        if (f == Gif && !gifTransparent->isChecked()) {
            QImage flat(shown.size(), QImage::Format_RGB32);
            flat.fill(Qt::white);
            { QPainter p(&flat); p.drawImage(0, 0, shown); }
            shown = flat;
        }
        summary->setText(f == Psd ? tr("Layers, folders and masks kept · sRGB")
                         : f == Pack ? tr("Each channel from a layer, read as grayscale · PNG")
                         : f == Gif ? tr("Up to 256 colors · sRGB")
                         : f == Exr ? tr("Brighter than white kept · Transparency kept")
                         : color->currentIndex() == 1 ? tr("CMYK – %1").arg(profiles->currentText())
                         : f == Webp ? tr("Transparency kept · sRGB") + (quality->value() >= 100 ? tr(" · Lossless") : QString())
                             + (fileSize.isEmpty() ? QString() : QStringLiteral("    ") + fileSize)
                         : f == Png || f == Tiff ? tr("Transparency kept · sRGB") : tr("sRGB")
                         + (fileSize.isEmpty() ? QString() : QStringLiteral("    ") + fileSize));
        scene->clear();
        auto *item = scene->addPixmap(QPixmap::fromImage(DeepImage::dithered(shown)));
        shownItem = item;
        item->setScale(double(requested.width()) / shown.width());
        scene->setSceneRect(QRectF(QPointF(), QSizeF(requested)));
        if (fitPreview)
            preview->fitInView(scene->sceneRect(), Qt::KeepAspectRatio);
        // GIF: the still above shows until the file's own frames are ready, which then play.
        if (f == Gif && valid && size == requested) encodeGif(requested);
        matteButton->setEnabled(f == Jpeg || f == Pdf || color->currentIndex() == 1);
        setRow(matteButton, f == Jpeg || f == Pdf || color->currentIndex() == 1);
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
        const QColor color = ColorPickerDialog::getColor(matte, &dialog, tr("Export Background Color"));
        if (color.isValid()) {
            matte = color;
            timer->start();
        }
    });
    for (auto *spin : {width, height, quality})
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), timer, qOverload<>(&QTimer::start));
    for (auto *combo : {format, color, profiles})
        connect(combo, &QComboBox::currentIndexChanged, timer, qOverload<>(&QTimer::start));
    refresh();
    const int accepted = dialog.exec();
    preview->resized = {};
    gifTimer->stop();
    const bool gifCurrent = gifReady && *gifReady == GifRequest{QSize(width->value(), height->value()), gifLoop->isChecked(), gifTransparent->isChecked()};
    const QByteArray encodedGif = gifCurrent ? gifResult.data : QByteArray();
    stopGifEncoding();
    gifFuture.waitForFinished();
    if (accepted != QDialog::Accepted)
        return;
    timer->stop();
    session_.exportedFormat = kindExtensions[kind()];
    QSettings().setValue(QStringLiteral("lastExportFormat"), kindExtensions[kind()]);
    if (kind() == Jpeg || kind() == Webp)
        QSettings().setValue(QStringLiteral("jpegExportQuality"), quality->value());
    const QStringList extensions{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("pdf"),
                                 QStringLiteral("exr"), QStringLiteral("tiff"), QStringLiteral("gif"), QStringLiteral("png"), QStringLiteral("psd"), QStringLiteral("webp")};
    const QString ext = extensions[kind()];
    // Named after the project or the image it began as and, for an image, in its folder (mac exportName).
    const QString folder = ImageExporter::exportFolder(document_->projectPath, session_.sourceImagePath);
    const QString suggested = ImageExporter::exportName(document_->projectPath, session_.sourceImagePath, ext);
    QString path = QFileDialog::getSaveFileName(this, tr("Export As"), folder.isEmpty() ? suggested : QDir(folder).filePath(suggested),
                                                tr("%1 files (*.%2)").arg(ext.toUpper(), ext));
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += QLatin1Char('.') + ext;
    if (kind() == Psd) {
        QString error;
        const QByteArray bytes = PSDWriter::write(*document_, &error);
        if (bytes.isEmpty() || !ImageExporter::writeAtomically(bytes, path, &error))
            QMessageBox::warning(this, tr("Could Not Export PSD"), error.isEmpty() ? tr("Could not write the Photoshop file.") : error);
        return;
    }
    if (kind() == Pack) {
        const auto bytes = ChannelPack::png(pack(QSize(width->value(), height->value())), document_->resolution);
        QString error;
        if (bytes.isEmpty() || !ImageExporter::writeAtomically(bytes, path, &error)) QMessageBox::warning(this, tr("Could Not Export Channel Pack"), error.isEmpty() ? tr("Could not render channel pack.") : error);
        return;
    }
    if (kind() == Gif) {
        QString error;
        // The file previewed is the one written; encoded again only if the preview hadn't finished.
        if (!encodedGif.isEmpty() ? !ImageExporter::writeAtomically(encodedGif, path, &error)
                                  : !GifIO::write(*document_, path, QSize(width->value(), height->value()), gifLoop->isChecked(), gifTransparent->isChecked(), &error))
            QMessageBox::warning(this, tr("Could Not Export GIF"), error);
        return;
    }
    QImage image =
        source().scaled(width->value(), height->value(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const std::optional<CMYKProfile> profile =
        color->currentIndex() == 1 && !available.isEmpty()
            ? std::optional<CMYKProfile>(available[profiles->currentIndex()])
            : std::nullopt;
    if (kind() == Jpeg || kind() == Pdf || profile) {
        QImage flat(image.size(), QImage::Format_RGB32);
        flat.fill(matte);
        {
            QPainter p(&flat);
            p.drawImage(0, 0, image);
        }
        image = flat;
    }
    QString error;
    std::optional<QByteArray> bytes;
    switch (kind()) {
    case Png:
        bytes = ImageExporter::png(image, document_->resolution, &error);
        break;
    case Jpeg:
        if (profile)
            bytes = PrintExporter::jpeg(image, document_->resolution, quality->value(), *profile, &error);
        else {
            const auto jpeg =
                ImageExporter::jpeg(image, quality->value(), matte, document_->resolution, &error);
            if (jpeg)
                bytes = jpeg->data;
        }
        break;
    case Pdf:
        bytes = PrintExporter::pdf(image, document_->resolution, profile, &error);
        break;
    case Exr:
        bytes = HdrImage::encode(image, &error);
        break;
    case Webp:
        if (const auto encoded = ImageExporter::webp(image, quality->value() / 100.0, &error)) bytes = encoded->data;
        break;
    case Tiff:
        bytes = PrintExporter::tiff(image, document_->resolution, profile, &error);
        break;
    }
    if (!bytes || !ImageExporter::writeAtomically(*bytes, path, &error))
        QMessageBox::warning(this, tr("Export Failed"), error);
}
} // namespace compositor
