#include "core/EditorSession.h"
#include "io/ImageExporter.h"
#include "io/PSDReader.h"
#include "io/PSDText.h"
#include "io/PSDWriter.h"
#include "rendering/DeepImage.h"
#include "io/ProjectReader.h"
#include "io/ProjectWriter.h"
#include "rendering/LayerEffectsRenderer.h"
#include "rendering/LayerRenderer.h"
#include "ui/MainWindow.h"
#include "ui/PanelUndo.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QMessageBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QJsonDocument>
#include <QSlider>
#include <QJsonObject>
#include <QJsonArray>
#include <QPainter>
#include <QTemporaryDir>
#include <zlib.h>
#include <webp/decode.h>

#include <QtTest>

using namespace compositor;

// Compositor 1.8.0 – 1.9.3, each case naming the macOS commit (and test) it mirrors.
class TestUpstream193 : public QObject {
    Q_OBJECT

    static constexpr int width = 320, height = 120;
    using Kind = EditorSession::BrushKind;

    static std::unique_ptr<EditorSession> brushSession(Kind kind)
    {
        auto session = std::make_unique<EditorSession>();
        session->createDocument(width, height);
        session->addBlankLayer();
        session->brushKind = kind;
        return session;
    }

    // Mac BrushKindTests.paint: a stroke through `points`, with a pen's pressures when given.
    static void paint(EditorSession &session, const QVector<QPointF> &points, double size, const QVector<double> &pressures = {})
    {
        const auto press = [&](int i) { if (!pressures.isEmpty()) session.setPenInput(pressures.at(i), false, false, true); };
        press(0);
        QVERIFY(session.beginBrushStroke(points.first(), Qt::black, size, 1, 1, false));
        for (int i = 1; i < points.size(); ++i) { press(i); session.continueBrushStroke(points.at(i)); }
        session.endBrushStroke();
        session.setPenInput(1, false, false, false);
    }

    // The active layer's alpha over the whole document, top row first.
    static QVector<int> alphas(EditorSession &session)
    {
        Document only = *session.document();
        const Layer *active = session.activeLayer();
        only.layers.erase(std::remove_if(only.layers.begin(), only.layers.end(), [&](const Layer &layer) { return layer.id != active->id; }), only.layers.end());
        const QImage flat = LayerRenderer::flattened(only).convertToFormat(QImage::Format_ARGB32);
        QVector<int> result(width * height);
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) result[y * width + x] = qAlpha(flat.pixel(x, y));
        return result;
    }
    // How many pixels of column `x` are at least half painted: the line's thickness there.
    static int thickness(const QVector<int> &alpha, int x)
    {
        int count = 0;
        for (int y = 0; y < height; ++y) count += alpha.at(y * width + x) >= 128;
        return count;
    }
    static QVector<QPointF> line(double start, double end, double y = 60, double step = 4)
    {
        QVector<QPointF> points;
        for (double x = start; x <= end + 1e-9; x += step) points.push_back(QPointF(x, y));
        return points;
    }


    // Mac FillEffectTests.disc: a 200 × 200 image with a black disc of radius 60 in the middle.
    static QImage disc()
    {
        QImage image(200, 200, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen); p.setBrush(Qt::black);
        p.drawEllipse(QRectF(40, 40, 120, 120));
        return image;
    }
    static QVector<int> rgba(const QImage &image, int x, int y)
    {
        const QRgb c = image.convertToFormat(QImage::Format_ARGB32_Premultiplied).pixel(x, y);
        return {qRed(c), qGreen(c), qBlue(c), qAlpha(c)};
    }
    static bool close(const QVector<int> &a, const QVector<int> &b, int within = 3)
    {
        for (int i = 0; i < 4; ++i) if (std::abs(a[i] - b[i]) > within) return false;
        return true;
    }

    // A Photoshop action descriptor, written as the specification lays it out, for PSDEffects.parse.
    struct Bytes {
        QByteArray data;
        void u32(quint32 v) { for (int s = 24; s >= 0; s -= 8) data.append(char((v >> s) & 0xff)); }
        void id(const QByteArray &key) { if (key.size() == 4) { u32(0); data.append(key); } else { u32(quint32(key.size())); data.append(key); } }
        void unicode(const QString &t) { u32(quint32(t.size())); for (const QChar c : t) { data.append(char(c.unicode() >> 8)); data.append(char(c.unicode() & 0xff)); } }
        void doub(double v) { quint64 b; std::memcpy(&b, &v, 8); for (int s = 56; s >= 0; s -= 8) data.append(char((b >> s) & 0xff)); }
    };
    using Item = std::function<void(Bytes &)>;
    static Item number(const QByteArray &key, double v) { return [=](Bytes &b) { b.id(key); b.data.append("doub"); b.doub(v); }; }
    static Item unitNumber(const QByteArray &key, double v) { return [=](Bytes &b) { b.id(key); b.data.append("UntF#Pxl"); b.doub(v); }; }
    static Item boolean(const QByteArray &key, bool v) { return [=](Bytes &b) { b.id(key); b.data.append("bool"); b.data.append(char(v)); }; }
    static Item enumerated(const QByteArray &key, const QByteArray &type, const QByteArray &value)
    { return [=](Bytes &b) { b.id(key); b.data.append("enum"); b.id(type); b.id(value); }; }
    static void body(Bytes &b, const QVector<Item> &items) { b.unicode({}); b.id("null"); b.u32(quint32(items.size())); for (const auto &i : items) i(b); }
    static Item object(const QByteArray &key, const QVector<Item> &items) { return [=](Bytes &b) { b.id(key); b.data.append("Objc"); body(b, items); }; }
    static Item color(double r, double g, double bl) { return object("Clr ", {number("Rd  ", r), number("Grn ", g), number("Bl  ", bl)}); }
    static QByteArray lfx2(const QVector<Item> &items)
    {
        Bytes b; b.u32(0); b.u32(16); body(b, items);
        return b.data;
    }

private slots:
    // ---- Pen and Pencil (70d61be, c045cf4, 2684023 BrushKindTests) ----------------------------------------------

    void aMousePenStrokeTapersAtBothEnds()
    {
        auto session = brushSession(Kind::Pen);
        paint(*session, line(20, 300), 12);
        const auto alpha = alphas(*session);
        const int middle = thickness(alpha, 160);
        QVERIFY2(middle >= 11 && middle <= 13, qPrintable(QStringLiteral("full width in the middle: %1").arg(middle)));
        QVERIFY2(thickness(alpha, 24) < middle - 3, "narrower where it starts");
        QVERIFY2(thickness(alpha, 296) < middle / 2, "and narrower still where it lifts away");
        // Ink, not a soft brush: across the middle, only the two edge pixels are partly painted.
        int soft = 0;
        for (int y = 0; y < height; ++y) soft += alpha.at(y * width + 160) >= 1 && alpha.at(y * width + 160) <= 254;
        QVERIFY(soft <= 2);
    }

    // c045cf4 lettingGoOfAPenStrokeChangesNothing: the end is drawn tapering to the pointer while the mouse is down.
    void lettingGoOfAPenStrokeChangesNothing()
    {
        auto session = brushSession(Kind::Pen);
        const auto points = line(20, 300);
        QVERIFY(session->beginBrushStroke(points.first(), Qt::black, 12, 1, 1, false));
        for (int i = 1; i < points.size(); ++i) session->continueBrushStroke(points.at(i));
        const auto before = alphas(*session);
        session->endBrushStroke();
        const auto after = alphas(*session);
        int changed = 0;
        for (int i = 0; i < before.size(); ++i) changed += std::abs(before.at(i) - after.at(i)) > 32;
        QVERIFY2(changed < 10, qPrintable(QStringLiteral("%1 pixels changed on letting go").arg(changed)));
    }

    void aPenClickIsAFullDot()
    {
        auto session = brushSession(Kind::Pen);
        paint(*session, {QPointF(160, 60)}, 12);
        const int dot = thickness(alphas(*session), 160);
        QVERIFY2(dot >= 11 && dot <= 13, qPrintable(QString::number(dot)));
    }

    void aPensPressureSetsTheWidth()
    {
        auto session = brushSession(Kind::Pen);
        const auto points = line(20, 300);
        QVector<double> pressures;
        for (const QPointF &point : points) pressures.push_back(.2 + .8 * (point.x() - 20) / 280);
        paint(*session, points, 16, pressures);
        const auto alpha = alphas(*session);
        QVERIFY2(thickness(alpha, 60) < thickness(alpha, 260) - 5, "a light touch draws a thinner line");
    }

    void thePencilShowsThePapersGrainAndBuildsUp()
    {
        auto session = brushSession(Kind::Pencil);
        paint(*session, line(20, 300), 10);
        const auto once = alphas(*session);
        int low = 255, high = 0;
        for (int x = 60; x <= 260; ++x) { const int a = once.at(60 * width + x); low = std::min(low, a); high = std::max(high, a); }
        QVERIFY2(low > 0, "the line is unbroken");
        QVERIFY2(high < 230, "graphite never covers the paper outright");
        QVERIFY2(high - low > 60, "the grain shows: some pixels catch more than others");
        paint(*session, line(20, 300), 10);
        const auto twice = alphas(*session);
        const auto mean = [](const QVector<int> &alpha) { int sum = 0; for (int x = 60; x <= 260; ++x) sum += alpha.at(60 * width + x); return sum; };
        QVERIFY2(mean(twice) > mean(once) + 2000, "going over it again darkens it");
    }

    // 2684023 wigglingInPlaceDoesntDarkenThePencil
    void wigglingInPlaceDoesntDarkenThePencil()
    {
        auto steady = brushSession(Kind::Pencil);
        paint(*steady, line(60, 300), 32);
        auto wiggly = brushSession(Kind::Pencil);
        QVector<QPointF> wiggles;
        for (int i = 0; i < 80; ++i) wiggles.push_back(QPointF(60 + i % 2, 60 + (i % 3) * .5));
        paint(*wiggly, wiggles + line(60, 300), 32);
        const auto start = [](const QVector<int> &alpha) { int sum = 0; for (int x = 50; x <= 70; ++x) sum += alpha.at(60 * width + x); return sum; };
        const int calm = start(alphas(*steady)), shaky = start(alphas(*wiggly));
        QVERIFY2(shaky < calm + calm / 10, qPrintable(QStringLiteral("the start stays as dark as a steady stroke's: %1 against %2").arg(shaky).arg(calm)));
    }

    // 2684023 thePencilDoesntStartOnABlot
    void thePencilDoesntStartOnABlot()
    {
        auto stroke = brushSession(Kind::Pencil);
        paint(*stroke, line(60, 300, 60, 2), 32);
        const auto alpha = alphas(*stroke);
        const auto around = [&](int from, int to) { int sum = 0; for (int x = from; x <= to; ++x) sum += alpha.at(60 * width + x); return sum / (to - from + 1); };
        QVERIFY2(around(62, 80) < around(150, 168) + 10, qPrintable(QStringLiteral("the start, %1, no darker than the middle, %2").arg(around(62, 80)).arg(around(150, 168))));
        auto click = brushSession(Kind::Pencil);
        paint(*click, {QPointF(160, 60)}, 32);
        QVERIFY(alphas(*click).at(60 * width + 160) > 60);
    }

    // The Pen and Pencil are hard whatever the Hardness field says, and their strokes keep the Brush's undo names.
    void penAndPencilIgnoreHardness()
    {
        auto session = brushSession(Kind::Pen);
        QVERIFY(session->beginBrushStroke(QPointF(40, 60), Qt::black, 12, 0, 1, false));
        session->continueBrushStroke(QPointF(200, 60));
        session->endBrushStroke();
        int soft = 0;
        const auto alpha = alphas(*session);
        for (int y = 0; y < height; ++y) soft += alpha.at(y * width + 120) >= 1 && alpha.at(y * width + 120) <= 254;
        QVERIFY(soft <= 2);
        QCOMPARE(session->history().undoName(), QStringLiteral("Brush Stroke"));
    }

    // ---- Fill (mac bae2e81 FillEffectTests) --------------------------------------------------------------------------
    void atZeroOnlyTheStrokeIsLeft()
    {
        LayerEffects effects;
        StrokeEffect stroke; stroke.size = 12; stroke.red = 1; effects.stroke = stroke;
        effects.fill = FillEffect();
        const auto [image, inset] = LayerEffectsRenderer::render(disc(), {}, effects);
        const int center = 100 + int(inset);
        QCOMPARE(rgba(image, center, center)[3], 0);
        QVERIFY2(close(rgba(image, center + 66, center), {255, 0, 0, 255}), "the stroke stays");
    }
    void halfFillHalvesThePixels()
    {
        LayerEffects effects; FillEffect fill; fill.opacity = .5; effects.fill = fill;
        const auto [image, inset] = LayerEffectsRenderer::render(disc(), {}, effects);
        const int center = 100 + int(inset);
        QVERIFY(close(rgba(image, center, center), {0, 0, 0, 128}));
    }
    // A half-white overlay on black at half fill is half white over a quarter of black.
    void interiorEffectsStayAsThePixelsFade()
    {
        LayerEffects effects;
        ColorOverlayEffect overlay; overlay.red = overlay.green = overlay.blue = 1; overlay.opacity = .5; effects.colorOverlay = overlay;
        FillEffect fill; fill.opacity = .5; effects.fill = fill;
        const auto [image, inset] = LayerEffectsRenderer::render(disc(), {}, effects);
        const int center = 100 + int(inset);
        const auto middle = rgba(image, center, center);
        QVERIFY2(close(middle, {128, 128, 128, 191}), qPrintable(QStringLiteral("%1 %2 %3 %4").arg(middle[0]).arg(middle[1]).arg(middle[2]).arg(middle[3])));
        QCOMPARE(rgba(image, 10 + int(inset), 10 + int(inset))[3], 0);
        // The same on a 16-bit layer.
        const auto [deep, deepInset] = LayerEffectsRenderer::render(disc().convertToFormat(QImage::Format_RGBA64_Premultiplied), {}, effects);
        QVERIFY(close(rgba(deep, 100 + int(deepInset), 100 + int(deepInset)), {128, 128, 128, 191}));
    }
    void aHiddenFillLeavesThePixels()
    {
        LayerEffects effects; StrokeEffect stroke; stroke.size = 4; effects.stroke = stroke;
        FillEffect fill; fill.enabled = false; effects.fill = fill;
        QCOMPARE(effects.fillOpacity(), 1.0);
        const auto [image, inset] = LayerEffectsRenderer::render(disc(), {}, effects);
        QCOMPARE(rgba(image, 100 + int(inset), 100 + int(inset))[3], 255);
    }
    // A project keeps its Fill, and an older version can't claim one.
    void fillIsSavedAndReopened()
    {
        EditorSession session;
        session.createDocument(48, 48);
        QImage square(24, 24, QImage::Format_ARGB32_Premultiplied); square.fill(QColor(178, 102, 51));
        session.insertImage(square, QStringLiteral("Sample"), QPointF(24, 24));
        const QUuid id = session.activeLayer()->id;
        LayerEffects effects; StrokeEffect stroke; stroke.size = 4; effects.stroke = stroke;
        FillEffect fill; fill.opacity = .25; effects.fill = fill;
        QVERIFY(session.setLayerEffects(id, effects));
        QCOMPARE(ProjectWriter::computeTargetVersion(*session.document()), 24);
        QTemporaryDir dir;
        const QString project = dir.filePath(QStringLiteral("fill.comp"));
        ProjectWriter::save(*session.document(), project);
        const Document loaded = ProjectReader::load(project);
        QCOMPARE(loaded.formatVersion, 24);
        bool found = false;
        for (const Layer &layer : loaded.layers)
            if (layer.id == id) { found = true; QVERIFY(layer.effects && layer.effects->fill); QCOMPARE(layer.effects->fill->opacity, .25); }
        QVERIFY(found);
        // Declared as version 23, the same project is refused; without the fill, it opens.
        const QString manifestPath = project + QStringLiteral("/manifest.json");
        const auto declare23 = [&](bool keepingFill) {
            QFile file(manifestPath); QVERIFY(file.open(QIODevice::ReadOnly));
            QJsonObject json = QJsonDocument::fromJson(file.readAll()).object(); file.close();
            json[QStringLiteral("version")] = 23;
            QJsonArray layers = json[QStringLiteral("layers")].toArray();
            for (int i = 0; i < layers.size() && !keepingFill; ++i) {
                QJsonObject layer = layers[i].toObject();
                QJsonObject fx = layer[QStringLiteral("effects")].toObject();
                fx.remove(QStringLiteral("fill"));
                if (layer.contains(QStringLiteral("effects"))) layer[QStringLiteral("effects")] = fx;
                layers[i] = layer;
            }
            json[QStringLiteral("layers")] = layers;
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            file.write(QJsonDocument(json).toJson());
        };
        declare23(true);
        bool refused = false;
        try { (void)ProjectReader::load(project); } catch (...) { refused = true; }
        QVERIFY(refused);
        declare23(false);
        (void)ProjectReader::load(project);
    }
    void addingFillStartsWithThePixelsGone()
    {
        EditorSession session;
        session.createDocument(48, 48);
        QImage square(24, 24, QImage::Format_ARGB32_Premultiplied); square.fill(QColor(178, 102, 51));
        session.insertImage(square, QStringLiteral("Sample"), QPointF(24, 24));
        const QUuid id = session.activeLayer()->id;
        QVERIFY(session.addLayerEffect(id, LayerEffectKind::Fill));
        QCOMPARE(session.layerEffects(id)->fill->opacity, 0.0);
        QCOMPARE(session.layerEffects(id)->kinds(), QVector<LayerEffectKind>{LayerEffectKind::Fill});
        QCOMPARE(session.history().undoName(), QStringLiteral("Add Fill"));
        QCOMPARE(session.document()->formatVersion, 24);
        LayerEffects off = *session.layerEffects(id); off.setEnabled(LayerEffectKind::Fill, false);
        QCOMPARE(off.fillOpacity(), 1.0);
    }

    // ---- PSD effects (mac 1.9.3 PSDEffects) -------------------------------------------------------------------------
    void photoshopEffectsComeAcross()
    {
        QMap<QString, QByteArray> extra;
        extra.insert(QStringLiteral("lfx2"), lfx2({
            unitNumber("Scl ", 100), boolean("masterFXSwitch", true),
            object("FrFX", {boolean("enab", true), boolean("present", true), enumerated("Styl", "FStl", "CtrF"),
                            enumerated("PntT", "FrFl", "SClr"), unitNumber("Sz  ", 9), color(255, 0, 0), unitNumber("Opct", 50)}),
            object("DrSh", {boolean("enab", false), boolean("uglg", true), unitNumber("lagl", 30), unitNumber("Dstn", 7),
                            unitNumber("blur", 4), color(0, 0, 255), unitNumber("Opct", 75)}),
            object("ebbl", {boolean("enab", true)}),
        }));
        const auto parsed = PSDEffects::parse(extra, 128, 45);
        QVERIFY(parsed);
        const LayerEffects &e = parsed->effects;
        QVERIFY(e.stroke && e.shadow && e.fill);
        QCOMPARE(e.stroke->size, 5.0);   // a 9 px center stroke: an outside stroke half as wide, rounded up
        QCOMPARE(e.stroke->inside, false);
        QCOMPARE(e.stroke->red, 1.0);
        QCOMPARE(e.stroke->opacity, .5);
        QCOMPARE(e.shadow->isEnabled(), false);   // the bool's value, not 0 for every bool
        QCOMPARE(e.stroke->isEnabled(), true);
        QCOMPARE(e.shadow->angle, 45.0);          // the global angle
        QCOMPARE(e.shadow->distance, 7.0);
        QCOMPARE(e.fill->opacity, 128 / 255.0);
        QVERIFY(parsed->notes.contains(QStringLiteral("A center stroke became an outside stroke half as wide.")));
        QVERIFY(parsed->notes.contains(QStringLiteral("Bevel & Emboss isn’t supported and was left out.")));
        // With the master switch off, all of them come in hidden.
        extra.insert(QStringLiteral("lfx2"), lfx2({boolean("masterFXSwitch", false),
                                                   object("SoFi", {boolean("enab", true), color(0, 255, 0), unitNumber("Opct", 100)})}));
        const auto hidden = PSDEffects::parse(extra, 255, 120);
        QVERIFY(hidden && hidden->effects.colorOverlay);
        QCOMPARE(hidden->effects.colorOverlay->isEnabled(), false);
        QVERIFY(!hidden->effects.fill);
    }

    // ---- 16-bit PSD (mac 1.9.3 PSDExportTests) ----------------------------------------------------------------------
    // A 16-bit PSD comes back in as 16-bit layers, finer than 8 bits, as the writer wrote it.
    void aSixteenBitFileImportsAtSixteenBits()
    {
        QImage ramp(64, 32, QImage::Format_RGBA64_Premultiplied);
        for (int y = 0; y < 32; ++y) for (int x = 0; x < 64; ++x)
            reinterpret_cast<QRgba64 *>(ramp.scanLine(y))[x] = QRgba64::fromRgba64(quint16(x * 1000), 20000, 40000, 65535);
        EditorSession session;
        session.createDocument(64, 32);
        session.insertImage(ramp, QStringLiteral("Ramp"), QPointF(32, 16));
        QVERIFY(DeepImage::isDeep(session.activeLayer()->image));
        QString error;
        const QByteArray written = PSDWriter::write(*session.document(), &error);
        QVERIFY2(!written.isEmpty(), qPrintable(error));
        QCOMPARE(int(quint8(written[23])), 16);
        PSDImportResult result;
        QVERIFY2(PSDReader::read(written, result, &error), qPrintable(error));
        const Layer *imported = nullptr;
        for (const Layer &layer : result.document.layers) if (layer.name == QStringLiteral("Ramp")) imported = &layer;
        QVERIFY(imported);
        QVERIFY(DeepImage::isDeep(imported->image));
        QCOMPARE(imported->image.width(), 64);
        const int red = imported->image.convertToFormat(QImage::Format_RGBA64).pixelColor(3, 5).rgba64().red();
        QVERIFY2(std::abs(red - 3000) < 40, qPrintable(QString::number(red)));
        QVERIFY(result.document.formatVersion >= 12);
    }
    // Photoshop's ZIP with prediction, as it stores 16-bit layers: each sample its difference from the one before.
    void zipWithPredictionUnpacks()
    {
        const int w = 5, h = 2;
        const quint16 values[] = {100, 300, 65000, 7, 7, 0, 65535, 1, 2, 40000};
        QByteArray predicted;
        for (int row = 0; row < h; ++row) {
            quint16 previous = 0;
            for (int x = 0; x < w; ++x) {
                const quint16 value = values[row * w + x], delta = quint16(value - previous);
                previous = value;
                predicted.append(char(delta >> 8)); predicted.append(char(delta & 0xff));
            }
        }
        uLongf size = compressBound(uLong(predicted.size()));
        QByteArray stream(int(size), 0);
        QCOMPARE(compress(reinterpret_cast<Bytef *>(stream.data()), &size, reinterpret_cast<const Bytef *>(predicted.constData()), uLong(predicted.size())), Z_OK);
        stream.resize(int(size));
        QVector<quint8> plane;
        QVERIFY(PSDReader::decodeChannel(3, w, h, stream, 2, plane));
        for (int i = 0; i < w * h; ++i) QCOMPARE(quint16((plane[i * 2] << 8) | plane[i * 2 + 1]), values[i]);
        // And 8-bit ZIP without prediction.
        const QByteArray bytes("\x01\x02\x03\x04", 4);
        size = compressBound(4); stream = QByteArray(int(size), 0);
        compress(reinterpret_cast<Bytef *>(stream.data()), &size, reinterpret_cast<const Bytef *>(bytes.constData()), 4);
        stream.resize(int(size));
        QVERIFY(PSDReader::decodeChannel(2, 2, 2, stream, 1, plane));
        QCOMPARE(plane, (QVector<quint8>{1, 2, 3, 4}));
    }
    void unsupportedDepthSaysWhich()
    {
        QCOMPARE(psdErrorMessage(PSDErrorCode::UnsupportedDepth), QStringLiteral("Only 8-bit and 16-bit Photoshop files can be imported."));
        QCOMPARE(psdErrorMessage(PSDErrorCode::UnsupportedColorMode), QStringLiteral("Only RGB and CMYK Photoshop files can be imported."));
    }

    // ---- WebP export (mac 1.9.3 WebPExportTests) --------------------------------------------------------------------
    // Noisy color on the left, a half-transparent band in the middle, nothing on the right.
    static QImage webpPicture()
    {
        QImage image(64, 48, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        for (int y = 0; y < 48; ++y) for (int x = 0; x < 48; ++x) {
            const QColor c((x * 37 + y * 17) % 256, (x * 11 + y * 53) % 256, (x * 79 + y * 7) % 256, x < 32 ? 255 : 128);
            image.setPixel(x, y, qPremultiply(c.rgba()));
        }
        return image;
    }
    static QImage webpDecoded(const QByteArray &data)
    {
        int w = 0, h = 0;
        uint8_t *pixels = WebPDecodeRGBA(reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()), &w, &h);
        if (!pixels) return {};
        QImage image = QImage(pixels, w, h, w * 4, QImage::Format_RGBA8888).convertToFormat(QImage::Format_ARGB32_Premultiplied);
        WebPFree(pixels);
        return image;
    }
    void webpAtFullQualityKeepsEveryPixel()
    {
        const QImage original = webpPicture();
        const auto result = ImageExporter::webp(original, 1);
        QVERIFY(result);
        QVERIFY(result->data.startsWith("RIFF") && result->data.mid(8, 4) == "WEBP");
        const QImage after = webpDecoded(result->data);
        QCOMPARE(after.size(), original.size());
        int worst = 0;
        for (int y = 0; y < 48; ++y) for (int x = 0; x < 64; ++x) {
            const QRgb a = original.pixel(x, y), b = after.pixel(x, y);
            worst = std::max({worst, std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b)), std::abs(qAlpha(a) - qAlpha(b))});
        }
        QVERIFY2(worst <= 1, qPrintable(QString::number(worst)));
    }
    void webpLossyKeepsTransparencyAndQualityTradesSize()
    {
        const auto low = ImageExporter::webp(webpPicture(), .2), high = ImageExporter::webp(webpPicture(), .9);
        QVERIFY(low && high);
        QVERIFY(low->data.size() < high->data.size());
        const QImage after = webpDecoded(high->data);
        QCOMPARE(qAlpha(after.pixel(10, 10)), 255);
        QVERIFY(std::abs(qAlpha(after.pixel(40, 10)) - 128) <= 3);
        QCOMPARE(qAlpha(after.pixel(60, 10)), 0);
        QCOMPARE(high->preview.width(), 64);
    }
    void webpTooWideSaysSo()
    {
        QImage wide(16384, 1, QImage::Format_ARGB32_Premultiplied);
        wide.fill(Qt::transparent);
        QString error;
        QVERIFY(!ImageExporter::webp(wide, .8, &error));
        QCOMPARE(error, QStringLiteral("WebP images can be up to 16,383 pixels on a side. Export a smaller size."));
    }

    // ---- A filter panel's own undo (mac d220042 FilterPanelUndoTests) ----------------------------------------------
    void aFilterPanelUndoesItsSettingsAChangeAtATime()
    {
        QDialog dialog;
        auto *radius = new QDoubleSpinBox(&dialog); radius->setRange(0, 100); radius->setValue(10);
        auto *slider = new QSlider(Qt::Horizontal, &dialog); slider->setRange(0, 100); slider->setValue(10);
        // A field and its slider kept together, as the panels' are.
        connect(slider, &QSlider::valueChanged, radius, [radius](int v) { radius->setValue(v); });
        connect(radius, &QDoubleSpinBox::valueChanged, slider, [slider](double v) { const QSignalBlocker b(slider); slider->setValue(qRound(v)); });
        auto *preview = new QCheckBox(&dialog); preview->setObjectName(QStringLiteral("filterPreview")); preview->setChecked(true);
        PanelUndo *undo = PanelUndo::attach(dialog);
        QVERIFY(!undo->canUndo());
        radius->setValue(20); QCoreApplication::processEvents();
        radius->setValue(35); QCoreApplication::processEvents();
        preview->setChecked(false); QCoreApplication::processEvents(); // not a setting
        QVERIFY(undo->canUndo());
        undo->undo();
        QCOMPARE(radius->value(), 20.0);
        QCOMPARE(slider->value(), 20);
        undo->undo();
        QCOMPARE(radius->value(), 10.0);
        QVERIFY(!undo->canUndo());
        undo->redo();
        QCOMPARE(radius->value(), 20.0);
        // A new change drops what was undone.
        radius->setValue(50); QCoreApplication::processEvents();
        QVERIFY(!undo->canRedo());
        undo->undo();
        QCOMPARE(radius->value(), 20.0);
        QCOMPARE(preview->isChecked(), false);
    }

    // A text field that isn't a number's keeps its own typing undo inside a panel with undo.
    void aTextFieldKeepsItsTypingUndo()
    {
        QDialog dialog;
        auto *layout = new QVBoxLayout(&dialog);
        auto *amount = new QDoubleSpinBox(&dialog); amount->setRange(0, 100); amount->setValue(10); layout->addWidget(amount);
        auto *name = new QLineEdit(&dialog); layout->addWidget(name);
        PanelUndo *undo = PanelUndo::attach(dialog);
        dialog.show();
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        amount->setValue(30); QCoreApplication::processEvents();
        name->setFocus();
        QTest::keyClicks(name, QStringLiteral("abc"));
        QTest::keyClick(name, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY2(name->text() != QStringLiteral("abc"), "the field's own undo took the key");
        QCOMPARE(amount->value(), 30.0);
        QVERIFY(undo->canUndo());
    }

    // The panels' own undo is where macOS has it (d220042, d98a747 FilterPanelUndoTests): filter panels and
    // Hue/Saturation, not every dialog; and every number field steps by macOS's ArrowStep (76dca78, 675efd1).
    void panelUndoAndArrowStepsAreWhereMacOSHasThem()
    {
        MainWindow window;
        window.resize(1200, 800);
        window.show();
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("Panels.png"));
        QImage picture(200, 120, QImage::Format_ARGB32); picture.fill(QColor(90, 140, 200)); QVERIFY(picture.save(path));
        QVERIFY(window.receiveFiles({path}));
        window.syncDocumentViews();
        const auto openPanel = [&](const char *action, const std::function<void(QDialog &)> &check) {
            QAction *command = window.findChild<QAction *>(QLatin1String(action));
            QVERIFY2(command && command->isEnabled(), action);
            bool seen = false;
            QTimer::singleShot(300, &window, [&] {
                for (QWidget *top : QApplication::topLevelWidgets())
                    if (auto *dialog = qobject_cast<QDialog *>(top); dialog && dialog->isVisible() && static_cast<QWidget *>(dialog) != &window) { seen = true; check(*dialog); dialog->reject(); return; }
            });
            command->trigger();
            QCoreApplication::processEvents();
            QVERIFY2(seen, action);
        };
        openPanel("cmdHueSaturation", [](QDialog &dialog) {
            PanelUndo *undo = dialog.findChild<PanelUndo *>();
            QVERIFY2(undo, "Hue/Saturation has its own undo");
            QSlider *slider = nullptr;
            for (QSlider *candidate : dialog.findChildren<QSlider *>()) if (candidate->isEnabled() && candidate->isVisible()) { slider = candidate; break; }
            QVERIFY(slider);
            const int before = slider->value();
            slider->setValue(before + (slider->maximum() > before + 20 ? 20 : -20));
            QCoreApplication::processEvents();
            QVERIFY(undo->canUndo());
            undo->undo();
            QCOMPARE(slider->value(), before);
        });
        openPanel("cmdGaussianBlur", [](QDialog &dialog) { QVERIFY2(dialog.findChild<PanelUndo *>(), "a filter's panel has its own undo"); });
        openPanel("cmdImageSize", [](QDialog &dialog) { QVERIFY2(!dialog.findChild<PanelUndo *>(), "Image Size has none, as on macOS"); });
        openPanel("cmdCurves", [](QDialog &dialog) { QVERIFY2(!dialog.findChild<PanelUndo *>(), "Curves has none, as on macOS"); });
        openPanel("cmdExposure", [](QDialog &dialog) {
            QCOMPARE(dialog.findChild<QDoubleSpinBox *>(QStringLiteral("exposureStops"))->singleStep(), 1.0);   // −20…20
            QCOMPARE(dialog.findChild<QDoubleSpinBox *>(QStringLiteral("exposureOffset"))->singleStep(), 0.01); // −0.5…0.5
            QCOMPARE(dialog.findChild<QDoubleSpinBox *>(QStringLiteral("exposureGamma"))->singleStep(), 0.1);   // 0.01…9.99
        });
        openPanel("cmdLevels", [](QDialog &dialog) {
            bool gamma = false;
            for (QDoubleSpinBox *field : dialog.findChildren<QDoubleSpinBox *>())
                if (field->maximum() == 9.99) { gamma = true; QCOMPARE(field->singleStep(), 0.1); }
            QVERIFY(gamma);
        });
        // Grid Settings floats, as the edit panels do, and the grid shows while it's open (a0a0ec3).
        QVERIFY(!window.session().showsGrid());
        openPanel("commandGridSettings", [&window](QDialog &dialog) {
            QCOMPARE(dialog.windowModality(), Qt::NonModal);
            QVERIFY(window.session().showsGrid());
        });
        QVERIFY(!window.session().showsGrid());
    }

    // bf3ff57 SavePromptNameTests: closing an opened, edited image asks about it by its tab's name, not Untitled.
    void theClosePromptUsesTheOpenedImagesName()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("Beach Day.png"));
        QImage red(8, 8, QImage::Format_ARGB32); red.fill(Qt::red); QVERIFY(red.save(path));
        QStringList asked;
        MainWindow::setMessageDialogHook([&asked](const QString &title, const QString &text) -> std::optional<QMessageBox::StandardButton> {
            asked << title + QStringLiteral(": ") + text; return QMessageBox::Cancel;
        });
        MainWindow window;
        window.receiveFiles({path});
        const bool opened = window.document() != nullptr;
        if (opened) { window.session().addBlankLayer(); window.syncDocumentViews(); }
        const QStringList beforeClose = asked;
        if (opened) window.close();
        MainWindow::setMessageDialogHook(nullptr);
        QVERIFY2(opened, qPrintable(beforeClose.join(QStringLiteral(" | "))));
        QVERIFY2(asked.contains(QStringLiteral("Unsaved Changes: Save changes to Beach Day?")), qPrintable(asked.join(QStringLiteral(" | "))));
    }
};

QTEST_MAIN(TestUpstream193)
#include "TestUpstream193.moc"
