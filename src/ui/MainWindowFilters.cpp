#include "ui/MainWindow.h"

#include "rendering/Pixelate.h"
#include "rendering/ProgressiveBlur.h"
#include "rendering/RetroPrint.h"
#include "rendering/RgbSplit.h"
#include "ui/CanvasWidget.h"
#include "ui/ColorPickerDialog.h"
#include "ui/FilterControls.h"
#include "ui/NumericScrub.h"
#include "ui/SegmentedControl.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>

#include <functional>

// The panels of Filter's effects that share one shape (mac FilterSheet): rows of a label, a slider and a field, Preview, then
// Cancel and OK. Each opens on the values it was last committed with in the document and previews as they change.
namespace compositor {
namespace {
class FilterPanel {
public:
    FilterPanel(QWidget *window, const QString &title, bool live = false) : dialog(window), live_(live)
    {
        dialog.setWindowTitle(title);
        layout = new QVBoxLayout(&dialog);
        form = new QFormLayout;
        layout->addLayout(form);
    }
    QDoubleSpinBox *number(const QString &label, const QString &name, double value, double low, double high, const QString &unit,
                           int decimals, bool logarithmic, const QString &help, std::function<void(double)> set)
    {
        auto *field = new QDoubleSpinBox(&dialog);
        field->setObjectName(name);
        field->setDecimals(decimals);
        field->setRange(low, high);
        field->setValue(value);
        field->setSuffix(unit);
        field->setToolTip(help);
        addScrubRow(form, label, field, logarithmic)->setToolTip(help);
        QObject::connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [this, set = std::move(set)](double v) { set(v); changed(); });
        return field;
    }
    SegmentedControl *segments(const QString &label, const QString &name, const QStringList &items, int current, const QString &help, std::function<void(int)> set)
    {
        auto *control = new SegmentedControl(items, &dialog);
        control->setObjectName(name);
        control->setCurrentIndex(current);
        control->setToolTip(help);
        auto *row = new QWidget(&dialog);
        auto *line = new QHBoxLayout(row);
        line->setContentsMargins(0, 0, 0, 0);
        line->addWidget(control);
        line->addStretch();
        form->addRow(label, row);
        QObject::connect(control, &SegmentedControl::currentIndexChanged, &dialog, [this, set = std::move(set)](int i) { set(i); changed(); });
        return control;
    }
    QCheckBox *toggle(const QString &label, const QString &name, bool on, const QString &help, std::function<void(bool)> set)
    {
        auto *box = new QCheckBox(label, &dialog);
        box->setObjectName(name);
        box->setChecked(on);
        box->setToolTip(help);
        form->addRow(box);
        QObject::connect(box, &QCheckBox::toggled, &dialog, [this, set = std::move(set)](bool v) { set(v); changed(); });
        return box;
    }
    QLabel *hint(const QString &text)
    {
        auto *label = new QLabel(text, &dialog);
        label->setWordWrap(true);
        label->setEnabled(false);
        form->addRow(label);
        return label;
    }
    // Preview (not for an adjustment layer: its eye shows the picture without it), then the buttons.
    void finish()
    {
        preview = new QCheckBox(MainWindow::tr("Preview"), &dialog);
        preview->setObjectName(QStringLiteral("filterPreview"));
        preview->setChecked(true);
        preview->setVisible(!live_);
        layout->addWidget(preview);
        QObject::connect(preview, &QCheckBox::toggled, &dialog, [this] { changed(); });
        buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
    }

    QDialog dialog;
    QVBoxLayout *layout = nullptr;
    QFormLayout *form = nullptr;
    QCheckBox *preview = nullptr;
    QDialogButtonBox *buttons = nullptr;
    std::function<void()> changed = [] {};

private:
    bool live_;
};

QString px() { return MainWindow::tr(" px"); }
QString percent() { return MainWindow::tr("%"); }

// The layer's own picture, for dragging out boxes over what a fill shouldn't copy (mac FillExclusions). Boxes are in the
// picture's unit square, so a turned layer is worked on in its own pixels.
class FillExclusions final : public QWidget {
public:
    FillExclusions(const QImage &image, QVector<QRectF> &boxes, QWidget *parent) : QWidget(parent), image_(image), boxes_(boxes)
    {
        setObjectName(QStringLiteral("fillExclusionsPicture"));
        const QSizeF fitted = QSizeF(image.size()).scaled(408, 300, Qt::KeepAspectRatio);
        setFixedSize(std::max(1, qRound(fitted.width())), std::max(1, qRound(fitted.height())));
        setCursor(Qt::CrossCursor);
    }
    std::function<void()> onChange = [] {};

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(0, 0, 0, 51));
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(rect(), image_);
        painter.setPen(Qt::white);
        painter.setBrush(QColor(255, 0, 0, 102));
        const auto draw = [&](const QRectF &box) {
            painter.drawRect(QRectF(box.x() * width(), box.y() * height(), box.width() * width(), box.height() * height()).adjusted(.5, .5, -.5, -.5));
        };
        for (const QRectF &box : std::as_const(boxes_)) draw(box);
        if (draft_) draw(*draft_);
    }
    void mousePressEvent(QMouseEvent *event) override { if (event->button() == Qt::LeftButton) start_ = event->position(); }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!start_ || (!draft_ && QLineF(*start_, event->position()).length() < 2)) return;
        const QRectF box = QRectF(*start_, event->position()).normalized().intersected(QRectF(rect()));
        draft_ = QRectF(box.x() / width(), box.y() / height(), box.width() / width(), box.height() / height());
        update();
    }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) return;
        mouseMoveEvent(event);
        const auto made = std::exchange(draft_, std::nullopt);
        start_.reset();
        if (made && !made->isEmpty()) { boxes_.append(*made); onChange(); }
        update();
    }

private:
    QImage image_;
    QVector<QRectF> &boxes_;
    std::optional<QPointF> start_;
    std::optional<QRectF> draft_;
};
} // namespace

void MainWindow::progressiveBlurDialog() { filterLayerDialog(QStringLiteral("Progressive Blur")); }
void MainWindow::bloomGlowDialog() { filterLayerDialog(QStringLiteral("Bloom / Glow")); }

// Progressive Blur, RGB Split and Bloom / Glow, on the layer's pixels or as an adjustment layer's settings: the two keep them
// under the same keys.
void MainWindow::filterLayerDialog(const QString &kind)
{
    const Layer *active = session_.activeLayer();
    if (!active) return;
    const bool live = active->adjustment.value("kind").toString() == kind;
    if (!live && (active->group || active->image.isNull() || !session_.canPaint() || session_.isMaskSelected())) return;
    const Layer original = *active;
    const QUuid id = active->id;
    QJsonObject settings = live ? active->adjustment.value("filterLayerSettings").toObject()
                               : QJsonObject::fromVariantMap(session_.filterMemory.value(kind).toMap());
    // What's placed on the canvas starts in the layer's visible part each time: the line sharp near its top and blurring to
    // its foot, RGB Split's center in its middle, reaching to its corners (mac beginFilter).
    const QRectF canvasArea(QPointF(), QSizeF(session_.document()->canvasSize));
    const QRectF shown = QRectF(original.transform.origin, original.transform.size).intersected(canvasArea);
    const QRectF area = live || shown.isEmpty() ? canvasArea : shown;
    const auto place = [&](const char *key, const QJsonValue &value) { if (!live || !settings.contains(QLatin1String(key))) settings.insert(QLatin1String(key), value); };
    if (kind == "RGB Split") {
        place("rgbSplitCenter", QJsonArray{area.center().x(), area.center().y()});
        place("rgbSplitReach", std::max(1.0, std::hypot(area.width(), area.height()) / 2));
    } else if (kind == "Progressive Blur") {
        place("progressiveStart", QJsonArray{area.center().x(), area.top() + area.height() * .35});
        place("progressiveEnd", QJsonArray{area.center().x(), area.bottom()});
    }

    FilterPanel panel(this, kind, live);
    QDialog &dialog = panel.dialog;
    dialog.setObjectName(QStringLiteral("filterLayerDialog"));
    const auto number = [&](const QString &label, const QString &key, double low, double high, double fallback, const QString &unit,
                            int decimals, bool logarithmic, const QString &help) {
        settings.insert(key, settings.value(key).toDouble(fallback));
        return panel.number(label, key, settings.value(key).toDouble(), low, high, unit, decimals, logarithmic, help,
                            [&settings, key](double v) { settings.insert(key, v); });
    };
    const auto pointOf = [&](const char *key) { const auto p = settings.value(QLatin1String(key)).toArray(); return QPointF(p[0].toDouble(), p[1].toDouble()); };
    const auto setPoint = [&](const char *key, const QPointF &point) { settings.insert(QLatin1String(key), QJsonArray{point.x(), point.y()}); };
    // What's placed on the canvas follows the settings: RGB Split's center while it's radial, Progressive Blur's line.
    std::function<void()> showOnCanvas = [] {};
    QLabel *centerHint = nullptr;
    int angleRow = -1;
    const auto shape = [&](const QString &key, const QString &help) {
        panel.segments(tr("Shape"), key, {tr("Linear"), tr("Radial")}, settings.value(key).toBool() ? 1 : 0, help,
                       [&settings, &showOnCanvas, key](int i) { settings.insert(key, i == 1); showOnCanvas(); });
    };
    if (kind == "RGB Split") {
        shape(QStringLiteral("rgbSplitRadial"), tr("Linear splits along one direction; Radial splits outwards from a center, sharp there"));
        centerHint = panel.hint(tr("Click or drag on the canvas to move the center"));
        number(tr("Distance"), "rgbSplitDistance", 0, 200, 10, px(), 0, false, tr("How far the colors spread apart, red one way and blue the other"));
        number(tr("Blur"), "rgbSplitBlur", 0, 400, 0, px(), 0, false, tr("Smear the split into streaks along its direction"));
        number(tr("Angle"), "rgbSplitAngle", -180, 180, 0, tr("°"), 0, false, tr("Which way the colors spread"));
        angleRow = panel.form->rowCount() - 1;
    } else if (kind == "Bloom / Glow") {
        number(tr("Amount"), "bloomAmount", 0, 100, 40, percent(), 0, false, {});
        number(tr("Radius"), "bloomRadius", 1, 150, 24, px(), 0, true, {});
        number(tr("Threshold"), "bloomThreshold", 0, 100, 0, percent(), 0, false, tr("Raise the threshold to make only the brightest areas cast a glow"));
    } else {
        panel.hint(tr("Click and drag two points on canvas"));
        shape(QStringLiteral("progressiveRadial"), tr("Linear blurs along the line; Radial keeps the start sharp and blurs outwards"));
        number(tr("From"), "progressiveFrom", 0, 250, 0, px(), 1, false, tr("The blur where the line starts"));
        number(tr("To"), "progressiveTo", 0, 250, 20, px(), 1, false, tr("The blur where the line ends, and past it"));
        panel.toggle(tr("Invert"), QStringLiteral("progressiveInverted"), settings.value("progressiveInverted").toBool(),
                     tr("Swap From and To: blur the start and sharpen toward the end"), [&](bool on) { settings.insert("progressiveInverted", on); });
    }
    panel.finish();
    if (kind == "RGB Split" && !live) {
        // The layer's own channels, unshifted, as layers for Export As › Channel Pack.
        auto *split = panel.buttons->addButton(tr("Split to Layers"), QDialogButtonBox::ActionRole);
        split->setObjectName(QStringLiteral("splitToLayers"));
        split->setToolTip(tr("Split the layer's original channels into four grayscale layers, Red, Green, Blue and Alpha, for Export As › Channel Pack. Color under fully transparent pixels can't be recovered"));
        connect(split, &QPushButton::clicked, &dialog, [&] { dialog.done(2); });
    }

    session_.beginEdit(live ? tr("Edit %1").arg(kind) : kind);
    // A threshold of 0 is every bloom from before it: left out, so the project still opens in an older version.
    const auto stored = [&] { QJsonObject value = settings; if (value.value("bloomThreshold").toDouble() == 0) value.remove("bloomThreshold"); return value; };
    const auto filter = [&]() -> std::function<bool(EditorSession &)> {
        if (kind == "RGB Split") {
            RgbSplitSettings s;
            s.distance = settings.value("rgbSplitDistance").toDouble(); s.blur = settings.value("rgbSplitBlur").toDouble();
            s.angle = settings.value("rgbSplitAngle").toDouble(); s.radial = settings.value("rgbSplitRadial").toBool();
            s.reach = settings.value("rgbSplitReach").toDouble(); s.center = pointOf("rgbSplitCenter");
            return [s](EditorSession &session) { return session.applyRgbSplit(s); };
        }
        if (kind == "Bloom / Glow")
            return [a = settings.value("bloomAmount").toDouble(), r = settings.value("bloomRadius").toDouble(), t = settings.value("bloomThreshold").toDouble()](EditorSession &session) {
                return session.applyBloomGlow(a, r, t);
            };
        ProgressiveBlurSettings s;
        s.from = settings.value("progressiveFrom").toDouble(); s.to = settings.value("progressiveTo").toDouble();
        s.radial = settings.value("progressiveRadial").toBool(); s.inverted = settings.value("progressiveInverted").toBool();
        s.start = pointOf("progressiveStart"); s.end = pointOf("progressiveEnd");
        return [s](EditorSession &session) { return session.applyProgressiveBlur(s); };
    };
    const auto preview = [&] {
        if (live) { auto adjustment = original.adjustment; adjustment.insert("filterLayerSettings", stored()); session_.previewAdjustment(id, adjustment); }
        else if (panel.preview->isChecked()) previewFilter(&dialog, id, original, filter());
        else restoreFilterLayer(id, original);
        canvas_->invalidateDocument();
    };
    panel.changed = preview;
    // Placed on the canvas as macOS places them (EditorCanvas, TransformOverlay): a click or drag moves RGB Split's
    // center, shown as a crosshair in a ring while Radial is on; Progressive Blur's line is dragged out, sharp where it
    // starts, its ends grabbed within 10 screen pixels.
    QMetaObject::Connection placed, pressed, moved;
    bool movesStart = false;
    if (kind == "RGB Split") {
        showOnCanvas = [&] {
            const bool radial = settings.value("rgbSplitRadial").toBool();
            canvas_->setFilterPoint(radial ? std::optional<QPointF>(pointOf("rgbSplitCenter")) : std::nullopt);
            panel.form->setRowVisible(centerHint, radial);
            panel.form->setRowVisible(angleRow, !radial);
        };
        placed = connect(canvas_, &CanvasWidget::filterPointMoved, &dialog, [&](const QPointF &point) {
            if (!settings.value("rgbSplitRadial").toBool()) return;
            setPoint("rgbSplitCenter", point); canvas_->setFilterPoint(point); preview();
        });
    } else if (kind == "Progressive Blur") {
        canvas_->setProbeMode(true);
        canvas_->probeOverlay = [&](QPainter &p, const QRectF &rect, double zoom) {
            CanvasWidget::paintProgressiveLine(p, rect.topLeft() + pointOf("progressiveStart") * zoom, rect.topLeft() + pointOf("progressiveEnd") * zoom,
                                               settings.value("progressiveRadial").toBool());
        };
        showOnCanvas = [&] { canvas_->update(); };
        pressed = connect(canvas_, &CanvasWidget::probePressed, &dialog, [&](QPointF point) {
            const double threshold = 10 / std::max(.001, canvas_->zoom());
            if (QLineF(point, pointOf("progressiveEnd")).length() <= threshold) movesStart = false;
            else if (QLineF(point, pointOf("progressiveStart")).length() <= threshold) movesStart = true;
            else { setPoint("progressiveStart", point); setPoint("progressiveEnd", point); movesStart = false; }
            canvas_->update(); preview();
        });
        moved = connect(canvas_, &CanvasWidget::probeMoved, &dialog, [&](QPointF point, bool dragging) {
            if (!dragging) return;
            setPoint(movesStart ? "progressiveStart" : "progressiveEnd", point);
            canvas_->update(); preview();
        });
    }
    showOnCanvas();
    preview();
    const int result = runPortDialog(dialog);
    disconnect(placed); disconnect(pressed); disconnect(moved);
    showOnCanvas = [] {};
    canvas_->setFilterPoint(std::nullopt);
    if (kind == "Progressive Blur") { canvas_->setProbeMode(false); canvas_->probeOverlay = {}; }
    if (result == QDialog::Accepted) {
        panel.preview->setChecked(true);
        preview();
        if (!live) session_.filterMemory.insert(kind, settings.toVariantMap());
    } else if (live) {
        session_.previewAdjustment(id, original.adjustment);
    } else {
        restoreFilterLayer(id, original);
    }
    session_.endEdit();
    if (result == 2) session_.splitChannels();
    syncDocumentViews();
}

// Runs a panel whose filter works on the layer's pixels, previewing `filter`'s result and leaving it on OK as one undo step.
static bool runPixelPanel(FilterPanel &panel, EditorSession &session, CanvasWidget *canvas, const QUuid &id, const Layer &original,
                          const std::function<void()> &previewOn, const std::function<void()> &restore, const std::function<int()> &run)
{
    Q_UNUSED(id); Q_UNUSED(original);
    const auto preview = [&] {
        if (panel.preview->isChecked()) previewOn(); else restore();
        canvas->invalidateDocument();
    };
    panel.changed = preview;
    session.beginEdit(panel.dialog.windowTitle());
    preview();
    const bool accepted = run() == QDialog::Accepted;
    if (accepted) { panel.preview->setChecked(true); preview(); } else restore();
    session.endEdit();
    return accepted;
}

void MainWindow::lensCorrectionDialog()
{
    const Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull() || session_.isMaskSelected()) return;
    const Layer original = *active;
    const QUuid id = active->id;
    const QString key = QStringLiteral("lens.distortion");
    double amount = session_.filterMemory.value(key, 0).toDouble();
    FilterPanel panel(this, tr("Lens Correction"));
    panel.number(tr("Remove Distortion"), QStringLiteral("lensDistortion"), amount, -100, 100, {}, 0, false, {}, [&](double v) { amount = v; });
    panel.hint(tr("Positive straightens lines that bow outward (barrel); negative, lines that bow inward (pincushion)."));
    panel.finish();
    if (runPixelPanel(panel, session_, canvas_, id, original,
                      [&] { previewFilter(&panel.dialog, id, original, [amount](EditorSession &s) { return s.distortActiveLayer(amount); }); },
                      [&] { restoreFilterLayer(id, original); }, [&] { return runPortDialog(panel.dialog); }))
        session_.filterMemory.insert(key, amount);
    syncDocumentViews();
}

void MainWindow::pixelateDialog()
{
    const Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull() || session_.isMaskSelected()) return;
    const Layer original = *active;
    const QUuid id = active->id;
    const QString key = QStringLiteral("pixelate.size");
    double size = session_.filterMemory.value(key, Pixelate::defaultSize).toDouble();
    FilterPanel panel(this, tr("Pixelate"));
    panel.dialog.setObjectName(QStringLiteral("pixelateDialog"));
    panel.number(tr("Cell Size"), QStringLiteral("pixelateSize"), size, Pixelate::minimumSize, Pixelate::maximumSize, px(), 0, true, {}, [&](double v) { size = v; });
    panel.finish();
    if (runPixelPanel(panel, session_, canvas_, id, original,
                      [&] { previewFilter(&panel.dialog, id, original, [size](EditorSession &s) { return s.applyPixelate(size); }, fullSizePreview); },
                      [&] { restoreFilterLayer(id, original); }, [&] { return runPortDialog(panel.dialog); }))
        session_.filterMemory.insert(key, size);
    syncDocumentViews();
}

void MainWindow::retroPrintDialog()
{
    const Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull() || session_.isMaskSelected()) return;
    const Layer original = *active;
    const QUuid id = active->id;
    const QVariantMap memory = session_.filterMemory.value(QStringLiteral("retroPrint")).toMap();
    RetroPrintSettings settings;
    // One print for the whole edit, so the grain and wear stay put as the sliders move and OK gives what was shown.
    const quint32 seed = QRandomGenerator::global()->generate();
    FilterPanel panel(this, tr("Retro Print"));
    panel.dialog.setObjectName(QStringLiteral("retroPrintDialog"));
    const auto row = [&](const QString &label, const QString &name, double RetroPrintSettings::*field, double low, double high, const QString &unit,
                         int decimals, bool logarithmic, const QString &help) {
        settings.*field = std::clamp(memory.value(name, settings.*field).toDouble(), low, high);
        panel.number(label, name, settings.*field, low, high, unit, decimals, logarithmic, help, [&settings, field](double v) { settings.*field = v; });
    };
    RetroPrintSettings lowest, highest;
    lowest.dotSize = lowest.separation = -1e9; highest.dotSize = highest.separation = 1e9;
    lowest = lowest.normalized(); highest = highest.normalized();
    row(tr("Dot Size"), QStringLiteral("retroDotSize"), &RetroPrintSettings::dotSize, lowest.dotSize, highest.dotSize, px(), 1, true, tr("Spacing of the diagonal halftone dots in layer pixels"));
    row(tr("Ink"), QStringLiteral("retroInk"), &RetroPrintSettings::ink, 0, 100, percent(), 0, false, tr("Strength of the halftone, deep shadows and warm paper highlights"));
    row(tr("Grain"), QStringLiteral("retroGrain"), &RetroPrintSettings::grain, 0, 100, percent(), 0, false, tr("Fine colored grain, strongest in the midtones"));
    row(tr("Color Separation"), QStringLiteral("retroSeparation"), &RetroPrintSettings::separation, lowest.separation, highest.separation, px(), 1, false, tr("Offset the printing plates to give dots and edges colored fringes"));
    row(tr("Distress"), QStringLiteral("retroDistress"), &RetroPrintSettings::distress, 0, 100, percent(), 0, false, tr("Add flecks and fine scratches where the ink has worn away"));
    row(tr("Glow"), QStringLiteral("retroGlow"), &RetroPrintSettings::glow, 0, 100, percent(), 0, false, tr("Spread light from bright areas beneath the printed texture"));
    panel.finish();
    if (runPixelPanel(panel, session_, canvas_, id, original,
                      [&] { previewFilter(&panel.dialog, id, original, [settings, seed](EditorSession &s) { return s.applyRetroPrint(settings, seed); }, fullSizePreview); },
                      [&] { restoreFilterLayer(id, original); }, [&] { return runPortDialog(panel.dialog); }))
        session_.filterMemory.insert(QStringLiteral("retroPrint"), QVariantMap{
            {QStringLiteral("retroDotSize"), settings.dotSize}, {QStringLiteral("retroInk"), settings.ink}, {QStringLiteral("retroGrain"), settings.grain},
            {QStringLiteral("retroSeparation"), settings.separation}, {QStringLiteral("retroDistress"), settings.distress}, {QStringLiteral("retroGlow"), settings.glow}});
    syncDocumentViews();
}

void MainWindow::scanlinesDialog()
{
    const Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull() || session_.isMaskSelected()) return;
    const Layer original = *active;
    const QUuid id = active->id;
    ScanlinesSettings settings = scanlinesSettings_;
    FilterPanel panel(this, tr("Scanlines"));
    panel.dialog.setObjectName(QStringLiteral("scanlinesDialog"));
    const auto row = [&](const QString &label, const QString &name, double ScanlinesSettings::*field, double low, double high, const QString &unit, const QString &help) {
        panel.number(label, name, settings.*field, low, high, unit, 0, false, help, [&settings, field](double v) { settings.*field = v; });
    };
    row(tr("Line Spacing"), QStringLiteral("scanSpacing"), &ScanlinesSettings::lineSpacing, 2, 32, px(), tr("How far apart the screen's lines are"));
    row(tr("Thickness"), QStringLiteral("scanThickness"), &ScanlinesSettings::thickness, 5, 100, percent(), tr("How much of the gap a bright line fills; dimmer parts draw it thinner"));
    row(tr("Glow"), QStringLiteral("scanGlow"), &ScanlinesSettings::glow, 0, 100, percent(), tr("Light blooming around the lines, like a CRT's phosphors"));
    row(tr("Dots"), QStringLiteral("scanDots"), &ScanlinesSettings::dots, 0, 100, percent(), tr("Break the lines into beads where the picture is darker than this, blending into solid lines where it's brighter"));
    row(tr("Displace"), QStringLiteral("scanDisplace"), &ScanlinesSettings::displace, -100, 100, px(), tr("Lift the lines where the picture is bright, or lower them when negative, so they swell into its shapes"));
    row(tr("Smoothness"), QStringLiteral("scanSmoothness"), &ScanlinesSettings::smoothness, 0, 100, percent(), tr("How far the brightness is smoothed before it displaces the lines, from sharp ridges to rounded hills"));
    row(tr("Threshold"), QStringLiteral("scanThreshold"), &ScanlinesSettings::threshold, 0, 100, percent(), tr("Draw no line where the picture is darker than this, leaving the screen dark"));
    row(tr("Wobble"), QStringLiteral("scanWobble"), &ScanlinesSettings::wobble, 0, 64, px(), tr("Make the lines waver sideways down the screen, like a CRT losing sync"));
    row(tr("Color Split"), QStringLiteral("scanSplit"), &ScanlinesSettings::split, 0, 16, px(), tr("Move the red and blue apart, for colored fringes on the lines"));
    row(tr("Density"), QStringLiteral("scanDensity"), &ScanlinesSettings::density, -100, 100, {}, tr("Darker or lighter before the lines are drawn"));
    row(tr("Contrast"), QStringLiteral("scanContrast"), &ScanlinesSettings::contrast, -100, 100, {}, {});
    row(tr("Black Level"), QStringLiteral("scanBlackLevel"), &ScanlinesSettings::blackLevel, 0, 100, percent(), tr("How bright the lines are where the picture is black, so they show even over black"));
    auto *colors = new QComboBox(&panel.dialog);
    colors->setObjectName(QStringLiteral("scanColors"));
    colors->addItems({tr("Black & White"), tr("Two Colors"), tr("Original")});
    colors->setCurrentIndex(int(settings.colors));
    panel.form->addRow(tr("Colors"), colors);

    auto *swatches = new QWidget(&panel.dialog);
    auto *line = new QHBoxLayout(swatches);
    line->setContentsMargins(0, 0, 0, 0);
    const auto swatch = [&](const QString &label, const QString &name, DitherColor ScanlinesSettings::*field, const QString &title, const QString &help) {
        auto *button = new QPushButton(swatches);
        button->setObjectName(name);
        button->setToolTip(help);
        button->setAccessibleName(help);
        const auto show = [button, &settings, field] {
            const DitherColor c = settings.*field;
            button->setStyleSheet(QStringLiteral("background-color: %1;").arg(QColor::fromRgbF(float(c.red), float(c.green), float(c.blue)).name()));
        };
        show();
        line->addWidget(new QLabel(label, swatches));
        line->addWidget(button);
        connect(button, &QPushButton::clicked, &panel.dialog, [this, &panel, &settings, field, show, title] {
            const DitherColor before = settings.*field;
            ColorPickerDialog picker(QColor::fromRgbF(float(before.red), float(before.green), float(before.blue)), &panel.dialog);
            picker.setWindowTitle(title);
            // The picture follows the color as it's picked; Cancel puts it back.
            connect(&picker, &ColorPickerDialog::currentColorChanged, &panel.dialog, [&panel, &settings, field, show](const QColor &next) {
                if (!next.isValid()) return;
                settings.*field = DitherColor{next.redF(), next.greenF(), next.blueF()};
                show(); panel.changed();
            });
            if (runSamplingPicker(picker) != QDialog::Accepted) settings.*field = before;
            show(); panel.changed();
        });
    };
    swatch(tr("Dark"), QStringLiteral("scanDarkColor"), &ScanlinesSettings::dark, tr("Color Picker (Scanlines Dark Color)"), tr("Choose the screen's color"));
    swatch(tr("Light"), QStringLiteral("scanLightColor"), &ScanlinesSettings::light, tr("Color Picker (Scanlines Light Color)"), tr("Choose the lines' color"));
    line->addStretch();
    panel.form->addRow(QString(), swatches);
    const auto showSwatches = [&] { panel.form->setRowVisible(swatches, settings.colors == DitherColors::TwoColors); };
    connect(colors, &QComboBox::currentIndexChanged, &panel.dialog, [&](int i) { settings.colors = DitherColors(i); showSwatches(); panel.changed(); });
    showSwatches();
    panel.finish();
    if (runPixelPanel(panel, session_, canvas_, id, original,
                      [&] { previewFilter(&panel.dialog, id, original, [settings](EditorSession &s) { return s.applyScanlines(settings); }, fullSizePreview); },
                      [&] { restoreFilterLayer(id, original); }, [&] { return runPortDialog(panel.dialog); }))
        scanlinesSettings_ = settings;
    syncDocumentViews();
}

// Filter › Content-Aware Fill… (mac FilterSheet .contentAwareFill): the fill is made as the panel opens and kept ready for OK,
// with Preview on or off; areas it shouldn't copy from are boxed over the layer's picture, for this fill only.
void MainWindow::contentAwareFillDialog()
{
    if (!session_.canContentAwareFill()) { QApplication::beep(); return; }
    const Layer original = *session_.activeLayer();
    const QUuid id = original.id;
    const quint32 seed = QRandomGenerator::global()->generate();
    QImage picture;
    if (!session_.contentAwareFill(seed, {}, nullptr, &picture)) return;

    struct Fill { std::optional<Layer> layer; bool noSource = false; };
    QVector<QRectF> exclusions;
    std::optional<Layer> ready;
    bool current = false, running = false, noSource = false;

    FilterPanel panel(this, tr("Content-Aware Fill"));
    QDialog &dialog = panel.dialog;
    dialog.setObjectName(QStringLiteral("contentAwareFillDialog"));
    auto *text = new QLabel(tr("Fill the selection using surrounding pixels from this layer."), &dialog);
    text->setWordWrap(true);
    panel.form->addRow(text);
    auto *actions = new QWidget(&dialog);
    auto *line = new QHBoxLayout(actions);
    line->setContentsMargins(0, 0, 0, 0);
    auto *exclude = new QPushButton(tr("Exclude Areas…"), actions);
    exclude->setObjectName(QStringLiteral("fillExcludeAreas"));
    auto *clear = new QPushButton(tr("Clear Exclusions"), actions);
    clear->setObjectName(QStringLiteral("fillClearExclusions"));
    line->addWidget(exclude);
    line->addWidget(clear);
    line->addStretch();
    panel.form->addRow(actions);
    panel.finish();
    auto *problem = new QLabel(tr("Not enough unselected, opaque image pixels to synthesize a fill. Use a smaller selection with some surrounding image."), &dialog);
    problem->setObjectName(QStringLiteral("fillError"));
    problem->setWordWrap(true);
    problem->setStyleSheet(QStringLiteral("color: #ff9f0a;"));
    panel.layout->insertWidget(panel.layout->count() - 1, problem);
    auto *working = new QWidget(&dialog);
    auto *workingLine = new QHBoxLayout(working);
    workingLine->setContentsMargins(0, 0, 0, 0);
    auto *bar = new QProgressBar(working);
    bar->setRange(0, 0); bar->setTextVisible(false); bar->setFixedWidth(80);
    workingLine->addWidget(bar);
    workingLine->addWidget(new QLabel(tr("Working…"), working));
    workingLine->addStretch();
    panel.layout->insertWidget(panel.layout->count() - 1, working);

    const auto show = [&] {
        const bool filled = current && ready;
        clear->setVisible(!exclusions.isEmpty());
        problem->setVisible(noSource && !running);
        working->setVisible(running);
        panel.buttons->button(QDialogButtonBox::Ok)->setEnabled(filled);
        // Until a newer fill is ready the last one stays up, so the picture doesn't flash back to the original.
        if (panel.preview->isChecked() && ready) session_.adoptPreviewedLayer(id, *ready, {});
        else restoreFilterLayer(id, original);
        canvas_->invalidateDocument();
    };
    const bool atOnce = qEnvironmentVariableIsSet("COMPOSITOR_SYNC_PREVIEWS") || qint64(picture.width()) * picture.height() < 65536;
    auto *watcher = new QFutureWatcher<Fill>(&dialog);
    std::function<void()> fill;
    const auto take = [&](const Fill &made) {
        running = false;
        ready = made.layer;
        noSource = made.noSource;
        if (!current) fill(); else show();
    };
    fill = [&] {
        if (running) { current = false; return; }
        auto snapshot = std::make_shared<Document>(*session_.document());
        for (Layer &layer : snapshot->layers) if (layer.id == id) layer = original;
        snapshot->activeLayerId = id;
        current = running = true;
        const auto job = [snapshot, id, seed, exclusions] {
            EditorSession session;
            session.setDocument(snapshot);
            Fill made;
            if (session.contentAwareFill(seed, exclusions, &made.noSource))
                for (const Layer &layer : snapshot->layers) if (layer.id == id) made.layer = layer;
            return made;
        };
        if (atOnce) { take(job()); return; }
        show();
        watcher->setFuture(QtConcurrent::run(job));
    };
    connect(watcher, &QFutureWatcherBase::finished, &dialog, [&] { take(watcher->result()); });
    panel.changed = show;
    connect(clear, &QPushButton::clicked, &dialog, [&] { exclusions.clear(); fill(); });
    connect(exclude, &QPushButton::clicked, &dialog, [&] {
        auto *popover = new QFrame(&dialog, Qt::Popup);
        popover->setObjectName(QStringLiteral("fillExclusions"));
        popover->setAttribute(Qt::WA_DeleteOnClose);
        popover->setFixedWidth(440);
        auto *column = new QVBoxLayout(popover);
        column->setContentsMargins(16, 16, 16, 16);
        column->setSpacing(8);
        auto *help = new QLabel(tr("Drag over anything the fill should avoid copying."), popover);
        help->setWordWrap(true);
        column->addWidget(help);
        auto *view = new FillExclusions(picture, exclusions, popover);
        column->addWidget(view, 0, Qt::AlignHCenter);
        auto *row = new QHBoxLayout;
        auto *undoLast = new QPushButton(tr("Undo Last"), popover), *clearAll = new QPushButton(tr("Clear All"), popover);
        undoLast->setObjectName(QStringLiteral("fillUndoLast"));
        clearAll->setObjectName(QStringLiteral("fillClearAll"));
        row->addWidget(undoLast);
        row->addWidget(clearAll);
        row->addStretch();
        column->addLayout(row);
        const auto enable = [&exclusions, undoLast, clearAll] { for (auto *button : {undoLast, clearAll}) button->setEnabled(!exclusions.isEmpty()); };
        enable();
        view->onChange = [&fill, enable] { enable(); fill(); };
        connect(undoLast, &QPushButton::clicked, view, [&exclusions, &fill, view, enable] { if (!exclusions.isEmpty()) exclusions.removeLast(); view->update(); enable(); fill(); });
        connect(clearAll, &QPushButton::clicked, view, [&exclusions, &fill, view, enable] { exclusions.clear(); view->update(); enable(); fill(); });
        popover->adjustSize();
        popover->move(exclude->mapToGlobal(QPoint(0, exclude->height() + 4)));
        popover->show();
    });
    session_.beginEdit(QStringLiteral("Content-Aware Fill"));
    fill();
    const int result = runPortDialog(dialog);
    disconnect(watcher, nullptr, &dialog, nullptr);
    if (result == QDialog::Accepted && ready) session_.adoptPreviewedLayer(id, *ready, {});
    else restoreFilterLayer(id, original);
    session_.endEdit();
    syncDocumentViews();
}
} // namespace compositor
