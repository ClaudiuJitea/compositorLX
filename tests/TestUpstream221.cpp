// macOS Compositor 2.0 – 2.2.1 (4ffa040..bc83bd5), rendering and session: each case names the macOS test it mirrors.
// The windows are in TestUpstream221Ui.cpp, movie export in TestMovieExport.cpp.

#include "core/CameraRawPresets.h"
#include "core/DocumentHistory.h"
#include "core/EditorSession.h"
#include "core/PerspectiveCrop.h"
#include "io/CMYK.h"
#include "io/ImageImporter.h"
#include "io/PrintExporter.h"
#include "io/ProjectReader.h"
#include "io/ProjectWriter.h"
#include "io/RawImporter.h"
#include "rendering/DeepImage.h"
#include "rendering/LayerRenderer.h"
#include "rendering/Pixelate.h"
#include "rendering/ProgressiveBlur.h"
#include "rendering/RasterOperations.h"
#include "rendering/RetroPrint.h"
#include "rendering/RgbSplit.h"
#include "rendering/WarpMesh.h"

#include <QColorSpace>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>

extern "C" {
#include "HealPixels.h"
#include "PatchPixels.h"
}

using namespace compositor;

class TestUpstream221 : public QObject {
    Q_OBJECT

    static QImage solid(int width, int height, const QColor &color)
    {
        QImage image(width, height, QImage::Format_RGBA8888_Premultiplied);
        image.fill(color);
        return image;
    }
    static void rect(QImage &image, const QRect &where, const QColor &color)
    {
        QPainter painter(&image);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(where, color);
    }
    static QImage bytes(const QImage &image) { return image.convertToFormat(QImage::Format_RGBA8888_Premultiplied); }
    static int channel(const QImage &image, int x, int y, int c) { return image.constScanLine(y)[x * 4 + c]; }
    static bool opaque(const QImage &image)
    {
        for (int y = 0; y < image.height(); ++y) for (int x = 0; x < image.width(); ++x) if (channel(image, x, y, 3) != 255) return false;
        return true;
    }
    // Something with detail everywhere, the same each run.
    static QImage picture(int width, int height, quint32 seed)
    {
        QImage image(width, height, QImage::Format_RGBA8888_Premultiplied);
        for (int y = 0; y < height; ++y) {
            uchar *row = image.scanLine(y);
            for (int x = 0; x < width; ++x) {
                const double wave = std::sin((x + seed) * .031) * std::cos((y + seed) * .043);
                row[x * 4] = uchar(128 + 90 * wave);
                row[x * 4 + 1] = uchar(120 + 60 * std::sin((x + y) * .02 + seed));
                row[x * 4 + 2] = uchar((x * 3 + y * 5 + int(seed) * 7) % 200 + 20);
                row[x * 4 + 3] = 255;
            }
        }
        return image;
    }
    static int worst(const QImage &a, const QImage &b)
    {
        if (a.size() != b.size()) return 999;
        const QImage x = bytes(a), y = bytes(b);
        int most = 0;
        for (int row = 0; row < x.height(); ++row)
            for (int i = 0; i < x.width() * 4; ++i) most = std::max(most, std::abs(int(x.constScanLine(row)[i]) - int(y.constScanLine(row)[i])));
        return most;
    }
    static bool near(const QPointF &a, const QPointF &b, double by = .001) { return std::abs(a.x() - b.x()) < by && std::abs(a.y() - b.y()) < by; }

    const LayerTransform square{QPointF(), QSizeF(90, 90)};

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("compositor-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("upstream221"));
        QSettings().clear();
    }

    // ---- Warp mesh (WarpMeshTests) ------------------------------------------------------------------------------------

    void centerDragArchesAcrossBothMiddleRows()
    {
        const WarpMesh mesh = WarpMesh().moved(WarpMesh::Target{-1, {.5, .5}}, {0, -20});
        const auto grid = mesh.grid(square, 48);
        for (int row : {16, 32}) {
            const double originalY = row * 90.0 / 48;
            for (int column : {0, 8, 16, 24, 32, 40, 48}) {
                const double u = column / 48.0;
                QVERIFY(std::abs(grid[size_t(row * 49 + column)].y() - (originalY - 20 * (8.0 / 9) * 4 * u * (1 - u))) < .001);
            }
        }
        QVERIFY(std::abs(grid[24 * 49 + 24].y() - 25) < .001);
    }

    void bottomDragBendsTheEdgeAndBothInteriorRows()
    {
        const WarpMesh mesh = WarpMesh().moved(WarpMesh::Target{-1, {.5, .9}}, {0, 20});
        const auto grid = mesh.grid(square, 48);
        const auto controls = mesh.controls(square);
        QVERIFY(near(grid[48 * 49], {0, 90}) && near(grid[49 * 49 - 1], {90, 90}));
        QCOMPARE(grid[24].y(), 0.0);
        const double edge = grid[48 * 49 + 24].y() - 90, close = grid[32 * 49 + 24].y() - 60, far = grid[16 * 49 + 24].y() - 30;
        QVERIFY(edge > 10 && close > edge && far > 0 && far < close);
        QVERIFY(controls[18].y() > 90 && controls[19].y() > 90);
    }

    void tangentInfluenceFallsOffTowardTheOppositeEdge()
    {
        const auto points = WarpMesh().moved(16, {0, -27}).grid(square, 3);
        const double top = -points[1].y();
        QVERIFY(std::abs(top - 24) < .001);
        QVERIFY(std::abs((30 - points[5].y()) / top - 8.0 / 27) < .001);
        QVERIFY(std::abs((60 - points[9].y()) / top - 1.0 / 27) < .001);
        QVERIFY(std::abs(points[13].y() - 90) < 1e-9);
    }

    void pinnedPointsHoldThroughCornerAndCurveEdits()
    {
        WarpMesh mesh;
        mesh.pins.insert(5);
        const auto original = mesh.controls(square);
        mesh = mesh.moved(0, {10, 20}).moved(16, {0, -25});
        QVERIFY(mesh.moved(5, {5, 3}) == mesh);
        const auto grid = mesh.grid(square, 48);
        QVERIFY(near(grid[16 * 49 + 16], original[5]));
        QVERIFY(!near(grid[16], original[1]));
        mesh.pins.remove(5);
        mesh = mesh.moved(5, {5, 3});
        QVERIFY(near(mesh.grid(square, 48)[16 * 49 + 16], {35, 33}));
    }

    void tangentBendsEdgeAndPixelsFollowWithOneUndo()
    {
        EditorSession session;
        session.createDocument(90, 90);
        const QImage red = solid(90, 90, Qt::red);
        QVERIFY(session.insertImage(red, QStringLiteral("Red")));
        Layer &layer = *std::find_if(session.document()->layers.begin(), session.document()->layers.end(), [&](const Layer &l) { return l.id == *session.document()->activeLayerId; });
        layer.transform = square;
        QImage mask(90, 90, QImage::Format_Grayscale8);
        mask.fill(0);
        for (int y = 0; y < 45; ++y) std::fill_n(mask.scanLine(y), 90, uchar(255));
        layer.mask = mask;
        const Layer before = *session.activeLayer();
        const auto steps = session.history().undoCount();
        const WarpMesh mesh = WarpMesh().moved(16, {0, -20}).moved(17, {0, -20});
        QVERIFY(session.warpActiveLayer(mesh));
        QCOMPARE(session.history().undoCount(), steps + 1);
        const Layer result = *session.activeLayer();
        QCOMPARE(result.transform.origin.y(), -30.0);
        QCOMPARE(result.mask.height(), 120);
        const QImage pixels = bytes(result.image);
        QCOMPARE(channel(pixels, 0, 0, 3), 0);
        QCOMPARE(channel(pixels, 45, 0, 3), 255);
        QCOMPARE(int(result.mask.constScanLine(0)[45]), 255);
        QCOMPARE(int(result.mask.constScanLine(80)[45]), 0);
        session.undo();
        QCOMPARE(session.activeLayer()->transform, before.transform);
        QCOMPARE(session.activeLayer()->image.cacheKey(), before.image.cacheKey());
    }

    void flippedDeepPixelsHaveNoTriangleSeams()
    {
        QImage input(90, 90, QImage::Format_RGBA64_Premultiplied);
        for (int i = 0; i < 8100; ++i) reinterpret_cast<QRgba64 *>(input.scanLine(i / 90))[i % 90] = QRgba64::fromRgba64(quint16(i), 0, 0, 65535);
        LayerTransform flipped = square;
        flipped.flipX = flipped.flipY = true;
        const auto result = WarpMesh().warp(input, flipped, false);
        QVERIFY(result);
        QCOMPARE(result->image.size(), QSize(90, 90));
        const QImage out = result->image.convertToFormat(QImage::Format_RGBA64_Premultiplied);
        for (int i = 0; i < 8100; ++i) {
            const QRgba64 pixel = reinterpret_cast<const QRgba64 *>(out.constScanLine(i / 90))[i % 90];
            QCOMPARE(pixel.red(), quint16(8099 - i));
            QCOMPARE(pixel.alpha(), quint16(65535));
        }
    }

    void strongBloomFillsAClearGapWithoutExceedingFullAlpha()
    {
        QImage cutout = solid(64, 64, Qt::white);
        rect(cutout, {31, 0, 2, 64}, Qt::transparent);
        const QImage lit = bytes(RasterOperations::bloomGlow(cutout, 100, 6, 75));
        QCOMPARE(channel(lit, 31, 32, 3), 255);
        for (int c = 0; c < 3; ++c) QVERIFY(channel(lit, 31, 32, c) <= 255);
    }

    // A 16-bit layer comes out as its 8-bit preview showed it (CameraRawApplyTests.theLayerMatchesItsPreview).
    void aDeepLayerMatchesItsPreview()
    {
        const int width = 1600, height = 1100;
        QImage deep(width, height, QImage::Format_RGBA64_Premultiplied);
        for (int y = 0; y < height; ++y) {
            auto *row = reinterpret_cast<quint16 *>(deep.scanLine(y));
            for (int x = 0; x < width; ++x) {
                const double level = x < 700 ? 9000 + double(x * 9 + y * 4) : x < 1200 ? 55050 : 24000 + 9000 * std::sin(x / 9.0) * std::cos(y / 7.0);
                row[x * 4] = quint16(level); row[x * 4 + 1] = quint16(level * .95); row[x * 4 + 2] = quint16(level * .85); row[x * 4 + 3] = 65535;
            }
        }
        const QImage copy = DeepImage::dithered(deep);
        QVector<QPair<QByteArray, CameraRawSettings>> edits(5);
        edits[0].first = "shadows up"; edits[0].second.shadows = 80;
        edits[1].first = "shadows down"; edits[1].second.shadows = -60;
        edits[2].first = "shadows after light"; { auto &s = edits[2].second; s.shadows = 80; s.exposure = .5; s.contrast = 20; s.highlights = -40; }
        edits[3].first = "light"; { auto &s = edits[3].second; s.exposure = .5; s.contrast = 30; s.highlights = -40; }
        edits[4].first = "shadows, clarity, dehaze"; { auto &s = edits[4].second; s.shadows = 40; s.clarity = 30; s.dehaze = 20; }
        for (const auto &[name, settings] : edits) {
            const QImage layer = RasterOperations::cameraRaw(deep, settings).convertToFormat(QImage::Format_RGBA64_Premultiplied), preview = bytes(RasterOperations::cameraRaw(copy, settings));
            QCOMPARE(layer.size(), deep.size());
            double worst = 0;
            for (int top = 0; top < height; top += 20) for (int left = 0; left < width; left += 20) for (int c = 0; c < 3; ++c) {
                double sum = 0;
                for (int y = top; y < top + 20; ++y) {
                    const auto *a = reinterpret_cast<const quint16 *>(layer.constScanLine(y));
                    const uchar *b = preview.constScanLine(y);
                    for (int x = left; x < left + 20; ++x) sum += a[x * 4 + c] / 257.0 - b[x * 4 + c];
                }
                worst = std::max(worst, std::abs(sum / 400));
            }
            QVERIFY2(worst < 1.5, qPrintable(QStringLiteral("%1: %2 of 255 apart").arg(QString::fromLatin1(name)).arg(worst)));
        }
    }

    // ---- Perspective Crop (PerspectiveCropTests) -----------------------------------------------------------------------

    void sizeIsTheMeanOfOppositeSidesAndMirroredOrFoldedShapesAreRefused()
    {
        const PerspectiveCrop::Corners r{QPointF(10, 10), QPointF(110, 10), QPointF(110, 60), QPointF(10, 60)};
        QCOMPARE(PerspectiveCrop::size(r), std::optional(QSize(100, 50)));
        // Top 40 and bottom 100 make 70; each side is hypot(30, 50), about 58.3.
        QCOMPARE(PerspectiveCrop::size({QPointF(30, 0), QPointF(70, 0), QPointF(100, 50), QPointF(0, 50)}), std::optional(QSize(70, 58)));
        QVERIFY(!PerspectiveCrop::size({r[1], r[0], r[3], r[2]}));
        QVERIFY(!PerspectiveCrop::size({r[0], r[2], r[1], r[3]}));
    }

    void aSquarePhotographedAtAnAngleComesOutUpright()
    {
        EditorSession session;
        session.createDocument(200, 160);
        QImage quadrants = solid(100, 100, Qt::white);
        rect(quadrants, {0, 0, 50, 50}, Qt::red); rect(quadrants, {50, 0, 50, 50}, QColor(0, 255, 0)); rect(quadrants, {0, 50, 50, 50}, Qt::blue);
        QVERIFY(session.insertImage(quadrants, QStringLiteral("Tilted"), QPointF(50, 50)));
        const PerspectiveCrop::Corners shape{QPointF(60, 20), QPointF(140, 30), QPointF(170, 140), QPointF(30, 130)};
        QVERIFY(session.distortSelectedLayers(shape));
        const Layer original = *session.activeLayer();
        const QSize size = *PerspectiveCrop::size(shape);
        QString error;
        QVERIFY2(session.perspectiveCrop(shape, &error), qPrintable(error));
        QCOMPARE(session.document()->canvasSize, size);
        const Layer *layer = session.activeLayer();
        QCOMPARE(layer->transform.origin, QPointF());
        QCOMPARE(layer->transform.size, QSizeF(size));
        const QImage image = bytes(layer->image);
        const int w = image.width(), h = image.height();
        const auto is = [&](int x, int y, std::array<bool, 3> bright) {
            for (int c = 0; c < 3; ++c) if (bright[size_t(c)] ? channel(image, x, y, c) <= 230 : channel(image, x, y, c) >= 25) return false;
            return channel(image, x, y, 3) > 230;
        };
        QVERIFY(is(w / 4, h / 4, {true, false, false}));
        QVERIFY(is(w * 3 / 4, h / 4, {false, true, false}));
        QVERIFY(is(w / 4, h * 3 / 4, {false, false, true}));
        QVERIFY(is(w * 3 / 4, h * 3 / 4, {true, true, true}));
        // The shape's corners reach the image's corners: stretching its bounds instead would leave them empty.
        for (const auto &[x, y, c] : {std::tuple{3, 3, 0}, {w - 4, 3, 1}, {3, h - 4, 2}, {w - 4, h - 4, 0}})
            QVERIFY2(channel(image, x, y, 3) > 230 && channel(image, x, y, c) > 230, qPrintable(QStringLiteral("%1, %2").arg(x).arg(y)));
        session.undo();
        QCOMPARE(session.document()->canvasSize, QSize(200, 160));
        QCOMPARE(session.activeLayer()->transform, original.transform);
        QCOMPARE(session.activeLayer()->image, original.image);
    }

    void linkedMasksCropWithTheirLayerAndFoldersCoverTheNewCanvas()
    {
        Document document;
        document.canvasSize = QSize(100, 100);
        Layer folder; folder.id = QUuid::createUuid(); folder.group = true; folder.transform = {QPointF(), QSizeF(100, 100)};
        Layer red; red.id = QUuid::createUuid(); red.parentId = folder.id; red.image = solid(40, 40, Qt::red); red.transform = {QPointF(10, 10), QSizeF(40, 40)};
        red.mask = QImage(40, 40, QImage::Format_Grayscale8);
        for (int y = 0; y < 40; ++y) for (int x = 0; x < 40; ++x) red.mask.scanLine(y)[x] = x < 20 ? 255 : 0;
        document.layers = {folder, red};
        const auto result = PerspectiveCrop::crop(document, PerspectiveCrop::corners(QRectF(5, 5, 80, 80)));
        QVERIFY(result);
        QCOMPARE(result->canvasSize, QSize(80, 80));
        QCOMPARE(result->layers[0].transform, (LayerTransform{QPointF(), QSizeF(80, 80)}));
        const Layer &layer = result->layers[1];
        QCOMPARE(layer.transform.origin, QPointF(5, 5));
        QCOMPARE(layer.transform.size, QSizeF(40, 40));
        QVERIFY(!layer.maskPlacement && layer.parentId == folder.id);
        QCOMPARE(layer.mask.size(), QSize(40, 40));
        QVERIFY(layer.mask.constScanLine(20)[5] > 230 && layer.mask.constScanLine(20)[35] < 25);
    }

    void animatedLayersAreRefusedRatherThanFlattened()
    {
        Document document;
        document.canvasSize = QSize(4, 4);
        Layer gif; gif.id = QUuid::createUuid(); gif.image = solid(4, 4, Qt::red); gif.transform = {QPointF(), QSizeF(4, 4)}; gif.gif.emplace();
        document.layers = {gif};
        QString error;
        QVERIFY(!PerspectiveCrop::crop(document, {QPointF(0, 0), QPointF(4, 0), QPointF(4, 3), QPointF(0, 4)}, &error));
        QVERIFY(error.contains(QStringLiteral("GIF")));
    }

    // ---- Pixelate (PixelateTests) --------------------------------------------------------------------------------------

    void blocksAreTheAverageOfWhatTheyCover()
    {
        QImage stripes = solid(8, 8, Qt::black);
        for (int x = 1; x < 8; x += 2) rect(stripes, {x, 0, 1, 8}, Qt::white);
        const QImage result = bytes(Pixelate::apply(stripes, 4, {}));
        for (int y = 0; y < 8; ++y) for (int i = 0; i < 32; ++i) QCOMPARE(int(result.constScanLine(y)[i]), i % 4 == 3 ? 255 : 128);
    }

    void blocksFollowTheCanvasGrid()
    {
        QImage two = solid(6, 1, Qt::transparent);
        rect(two, {0, 0, 2, 1}, Qt::white);
        // The canvas's corner sits 2 pixels to the left of this image's, so the first block is only the two white pixels.
        const QImage halves = bytes(Pixelate::apply(two, 4, {-2, 0}));
        QVERIFY(channel(halves, 0, 0, 0) == 255 && channel(halves, 1, 0, 0) == 255);
        QVERIFY(channel(halves, 2, 0, 0) == 0 && channel(halves, 5, 0, 0) == 0);
        // Through the filter, a layer's grid comes from where it sits on the canvas; one undo step.
        EditorSession session;
        session.createDocument(12, 4);
        rect(two, {1, 0, 1, 1}, Qt::transparent);
        QVERIFY(session.insertImage(two, QStringLiteral("Bar"), QPointF(5, .5)));
        QCOMPARE(session.activeLayer()->transform.origin, QPointF(2, 0));
        const auto steps = session.history().undoCount();
        QVERIFY(session.applyPixelate(4));
        QCOMPARE(session.history().undoCount(), steps + 1);
        const QImage filtered = bytes(session.activeLayer()->image);
        QVERIFY(channel(filtered, 0, 0, 3) == 128 && channel(filtered, 1, 0, 3) == 128 && channel(filtered, 2, 0, 3) == 0);
    }

    // ---- Bloom's Threshold and Retro Print (FinishingFilterTests, FilterLayerTests) -----------------------------------------

    void bloomThresholdSelectsSourcesButKeepsHalosOnDarkPixels()
    {
        QImage source = solid(160, 32, QColor::fromRgbF(.2f, .2f, .2f));
        rect(source, {36, 0, 8, 32}, QColor::fromRgbF(.5f, .5f, .5f));
        rect(source, {116, 0, 8, 32}, Qt::white);
        const auto bloom = [&](double amount, double threshold) { return bytes(RasterOperations::bloomGlow(source, amount, 5, threshold)); };
        const QImage all = bloom(35, 0), bright = bloom(35, 75);
        QVERIFY(channel(all, 34, 16, 0) > channel(source, 34, 16, 0));
        QCOMPARE(channel(bright, 34, 16, 0), channel(source, 34, 16, 0));
        QCOMPARE(channel(bright, 40, 16, 0), channel(source, 40, 16, 0));
        QVERIFY(channel(bright, 114, 16, 0) > channel(source, 114, 16, 0));
        QVERIFY(opaque(bright));
        const QImage white = bloom(50, 100), stronger = bloom(100, 100);
        QVERIFY(channel(white, 114, 16, 0) > channel(source, 114, 16, 0));
        QVERIFY(channel(stronger, 114, 16, 0) > channel(white, 114, 16, 0));
    }

    // Saved in version 25; a file calling itself older can't hold it, and one without it reads as no threshold.
    void bloomThresholdNeedsVersion25()
    {
        EditorSession session;
        session.createDocument(40, 40);
        session.insertImage(solid(40, 40, Qt::gray), QStringLiteral("Gray"));
        QVERIFY(session.addAdjustment(QStringLiteral("Bloom / Glow"), QJsonObject{{QStringLiteral("filterLayerSettings"), QJsonObject{{QStringLiteral("bloomThreshold"), 68}}}}));
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("bloom.comp"));
        ProjectWriter::save(*session.document(), path);
        QFile file(path + QStringLiteral("/manifest.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QJsonObject manifest = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        QCOMPARE(manifest.value(QStringLiteral("version")).toInt(), 25);
        const auto threshold = [](const Document &document) {
            return document.layers.last().adjustment.value(QStringLiteral("filterLayerSettings")).toObject().value(QStringLiteral("bloomThreshold")).toDouble();
        };
        QCOMPARE(threshold(ProjectReader::load(path)), 68.0);
        manifest.insert(QStringLiteral("version"), 24);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument(manifest).toJson());
        file.close();
        bool refused = false;
        try { (void)ProjectReader::load(path); } catch (const std::exception &) { refused = true; }
        QVERIFY(refused);
    }

    void retroPrintKeepsAlphaAndRepeatsThePreviewTexture()
    {
        QImage source = solid(72, 64, Qt::transparent);
        rect(source, {8, 0, 56, 64}, QColor::fromRgbF(.4f, .6f, .9f, .5f));
        const RetroPrintSettings settings;
        const QImage preview = bytes(settings.apply(source, 42));
        QVERIFY(preview != source);
        QCOMPARE(bytes(settings.apply(source, 42)), preview);
        for (int y = 0; y < 64; ++y) for (int x = 0; x < 72; ++x) {
            QCOMPARE(channel(preview, x, y, 3), channel(source, x, y, 3));
            for (int c = 0; c < 3; ++c) QVERIFY(channel(preview, x, y, c) <= channel(preview, x, y, 3));
        }
        QVERIFY(bytes(settings.apply(source, 43)) != preview);
    }

    void retroPrintGlowDiffusesHighlightsWithoutLiftingDistantBlacks()
    {
        QImage source = solid(200, 32, Qt::black);
        rect(source, {90, 0, 20, 32}, Qt::white);
        RetroPrintSettings settings;
        settings.ink = settings.grain = settings.separation = settings.distress = 0;
        const QImage result = bytes(settings.apply(source, 1));
        QVERIFY(channel(result, 89, 0, 0) > 0);
        QCOMPARE(channel(result, 0, 0, 0), 0);
        QCOMPARE(channel(result, 100, 0, 0), 255);
    }

    void retroPrintScreenAndPlateOffsetWorkIndependently()
    {
        QImage source = solid(64, 8, QColor(128, 128, 128));
        rect(source, {32, 0, 1, 8}, Qt::white);
        RetroPrintSettings settings;
        settings.ink = settings.grain = settings.separation = settings.distress = settings.glow = 0;
        QVERIFY(settings.isIdentity());
        QCOMPARE(bytes(settings.apply(source, 1)), source);
        settings.separation = 2;
        const QImage shifted = bytes(settings.apply(source, 1));
        QVERIFY(channel(shifted, 30, 0, 0) == 255 && channel(shifted, 32, 0, 1) == 255 && channel(shifted, 34, 0, 2) == 255);
        settings.separation = 0;
        settings.ink = 100;
        const QImage printed = bytes(settings.apply(source, 1));
        QSet<int> levels;
        for (int x = 0; x < 24; ++x) levels.insert(channel(printed, x, 0, 0));
        QVERIFY(levels.size() > 1);
        settings.dotSize *= 2;
        QVERIFY(bytes(settings.apply(source, 1)) != printed);
    }

    void eachFilterIsOneUndoStepAndKeepsLayerEffects()
    {
        const std::function<bool(EditorSession &)> filters[] = {
            [](EditorSession &s) { return s.applyBloomGlow(35, 20, 20); }, [](EditorSession &s) { return s.applyRetroPrint({}, 7); }, [](EditorSession &s) { return s.applyPixelate(4); }};
        for (const auto &filter : filters) {
            EditorSession session;
            session.createDocument(48, 48);
            QImage image = solid(24, 24, Qt::transparent);
            rect(image, {3, 3, 18, 18}, QColor(178, 178, 178));
            session.insertImage(image, QStringLiteral("Sample"));
            LayerEffects effects; effects.stroke = StrokeEffect{}; effects.stroke->size = 3;
            session.document()->layers.last().effects = effects;
            const auto steps = session.history().undoCount();
            QVERIFY(filter(session));
            QCOMPARE(session.history().undoCount(), steps + 1);
            QVERIFY(session.activeLayer()->effects == effects);
            QVERIFY(session.hasLastFilter());
        }
    }

    // ---- Content-Aware Fill (SmartEditTests) -----------------------------------------------------------------------------

    void parallelHealingPreservesRampAcrossTiles()
    {
        const int width = 269, height = 207;
        std::vector<uint8_t> roles(size_t(width * height), 1);
        std::vector<float> values(size_t(width * height * 4));
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
            const size_t p = size_t(y * width + x);
            if (x > 0 && y > 0 && x < width - 1 && y < height - 1) roles[p] = 2;
            for (int c = 0; c < 4; ++c) values[p * 4 + size_t(c)] = float(x + 2 * y + c);
        }
        const auto expected = values;
        for (int y = 1; y < height - 1; y += 64) for (int x = 1; x < width - 1; x += 64) for (int c = 0; c < 4; ++c) values[size_t((y * width + x) * 4 + c)] += 24;
        heal_membrane(values.data(), roles.data(), width, height, 16);
        float error = 0;
        for (size_t i = 0; i < values.size(); ++i) error = std::max(error, std::abs(values[i] - expected[i]));
        QVERIFY2(error < .02f, qPrintable(QString::number(error)));
    }

    void fillBlendsTransparentExtension()
    {
        const int width = 160, height = 112, edge = 44;
        std::vector<uint8_t> mask(size_t(width * height)), photo(size_t(width * height * 4));
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
            const size_t p = size_t(y * width + x);
            if (x < edge) mask[p] = 255;
            if (x < edge - 2) continue;
            for (int c = 0; c < 3; ++c) photo[4 * p + size_t(c)] = uint8_t(40 + y + c * 20 + x / 4);
            photo[4 * p + 3] = 255;
        }
        for (uint32_t seed : {12345u, 98765u, 13579u}) {
            auto filled = photo;
            QCOMPARE(patch_fill(filled.data(), size_t(width * 4), mask.data(), size_t(width), width, height, seed), 1);
            int jump = 0;
            for (int y = 0; y < height; ++y) {
                const size_t seam = size_t((y * width + edge) * 4);
                jump += std::abs(int(filled[seam]) - int(filled[seam - 4]));
                for (size_t i = seam; i < size_t((y + 1) * width * 4); ++i) QCOMPARE(filled[i], photo[i]);
            }
            QVERIFY(jump <= height);
            for (size_t i = 3; i < filled.size(); i += 4) QCOMPARE(int(filled[i]), 255);
        }
    }

    void irregularFillKeepsPatchMatchAndHonorsExclusions()
    {
        const int w = 96, h = 80;
        std::vector<uint8_t> photo(size_t(w * h * 4), 255), mask(size_t(w * h));
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            const size_t p = size_t(y * w + x);
            photo[4 * p] = uint8_t(x + y);
            if (x < 10 + y / 4) { mask[p] = 255; for (int c = 0; c < 4; ++c) photo[4 * p + size_t(c)] = 0; }
        }
        auto old = photo, now = photo, unchanged = photo;
        QCOMPARE(patch_fill(old.data(), w * 4, mask.data(), w, w, h, 17), 1);
        QCOMPARE(patch_fill_excluding(now.data(), w * 4, mask.data(), w, w, h, 17, nullptr), 1);
        QVERIFY(now == old);
        const std::vector<uint8_t> all(size_t(w * h), 255);
        QCOMPARE(patch_fill_excluding(unchanged.data(), w * 4, mask.data(), w, w, h, 17, all.data()), 0);
        QVERIFY(unchanged == photo);
    }

    void fillContinuesRepeatingTexture()
    {
        EditorSession session;
        session.createDocument(80, 64);
        QImage image = solid(80, 64, Qt::black);
        for (int x = 0; x < 80; ++x) { const int v = (x / 4) % 2 == 0 ? 51 : 204; rect(image, {x, 0, 1, 64}, QColor(v, v, v)); }
        rect(image, {32, 26, 12, 10}, Qt::red);
        session.insertImage(image, QStringLiteral("Stripes"));
        QVERIFY(session.setRectangularSelection(QRect(32, 26, 12, 10)));
        QVERIFY(session.contentAwareFill(12345));
        const QImage result = bytes(LayerRenderer::flattened(*session.document()));
        int matching = 0;
        for (int y = 26; y < 36; ++y) for (int x = 32; x < 44; ++x) matching += std::abs(channel(result, x, y, 0) - ((x / 4) % 2 == 0 ? 51 : 204)) <= 1;
        QVERIFY2(matching >= 114, qPrintable(QStringLiteral("Matched %1 of 120 texture pixels").arg(matching)));
    }

    void fillReconstructsBackgroundUndoesAndNeedsASource()
    {
        EditorSession session;
        session.createDocument(64, 48);
        QImage image = solid(64, 48, QColor(51, 153, 204));
        rect(image, {20, 16, 12, 10}, Qt::red);
        session.insertImage(image, QStringLiteral("Object"));
        QVERIFY(!session.canContentAwareFill());
        QVERIFY(session.setRectangularSelection(QRect(20, 16, 12, 10)));
        QVERIFY(session.canContentAwareFill());
        const QImage original = session.activeLayer()->image;
        const auto steps = session.history().undoCount();
        // Everything excluded: nothing to copy from, and nothing changed.
        bool noSource = false;
        QVERIFY(!session.contentAwareFill(1, {QRectF(0, 0, 1, 1)}, &noSource));
        QVERIFY(noSource);
        QCOMPARE(session.history().undoCount(), steps);
        QVERIFY(session.contentAwareFill(1, {QRectF(0, 0, .1, .1)}));
        QCOMPARE(session.history().undoCount(), steps + 1);
        QVERIFY(worst(LayerRenderer::flattened(*session.document()), solid(64, 48, QColor(51, 153, 204))) <= 1);
        session.undo();
        QCOMPARE(session.activeLayer()->image, original);
    }

    // ---- Blur adjustment layers at the canvas's edges (BlurLayerEdgeTests) ---------------------------------------------------

    void blurLayersMatchTheFilterAtTheCanvasEdge_data()
    {
        QTest::addColumn<QString>("kind");
        for (const char *kind : {"Gaussian Blur", "Motion Blur", "Progressive Blur"}) QTest::newRow(kind) << QString::fromLatin1(kind);
    }
    void blurLayersMatchTheFilterAtTheCanvasEdge()
    {
        QFETCH(QString, kind);
        const QJsonObject settings = kind == QLatin1String("Gaussian Blur") ? QJsonObject{{QStringLiteral("blurRadius"), 20}}
            : kind == QLatin1String("Motion Blur") ? QJsonObject{{QStringLiteral("motionDistance"), 80}, {QStringLiteral("motionAngle"), 30}}
            : QJsonObject{{QStringLiteral("filterLayerSettings"), QJsonObject{{QStringLiteral("progressiveFrom"), 25}, {QStringLiteral("progressiveTo"), 10},
                {QStringLiteral("progressiveStart"), QJsonArray{150, 40}}, {QStringLiteral("progressiveEnd"), QJsonArray{150, 180}}}}};
        const auto blurred = [&](const QImage &photo) {
            EditorSession session;
            session.createDocument(300, 200);
            session.insertImage(photo, QStringLiteral("Photo"));
            if (!session.addAdjustment(kind, settings)) qFatal("no layer");
            return session;
        };
        // One that fills the canvas keeps solid edges, and is what the filter itself makes of it.
        const QImage photo = picture(300, 200, 12);
        EditorSession filter;
        filter.createDocument(300, 200);
        filter.insertImage(photo, QStringLiteral("Photo"));
        QVERIFY(kind == QLatin1String("Gaussian Blur") ? filter.applyGaussianBlur(20) : kind == QLatin1String("Motion Blur") ? filter.applyMotionBlur(30, 80)
                : filter.applyProgressiveBlur(ProgressiveBlurSettings{25, 10, {150, 40}, {150, 180}}));
        EditorSession layer = blurred(photo);
        const QImage exported = bytes(LayerRenderer::flattened(*layer.document()));
        QVERIFY(opaque(exported));
        const int off = worst(LayerRenderer::flattened(*filter.document()), exported);
        QVERIFY2(off <= 2, qPrintable(QStringLiteral("%1 levels off").arg(off)));
        // One color filling the document is still that color, out to its edges, on the canvas too.
        EditorSession flat = blurred(solid(300, 200, QColor(204, 51, 102)));
        QVERIFY(worst(LayerRenderer::flattened(*flat.document()), solid(300, 200, QColor(204, 51, 102))) <= 1);
        QVERIFY(worst(LayerRenderer::flattened(*flat.document(), RenderPurpose::Display), solid(300, 200, QColor(204, 51, 102))) <= 3);
        // A picture that ends inside the canvas still fades out around itself.
        EditorSession inset = blurred(picture(180, 80, 12));
        const QImage soft = bytes(LayerRenderer::flattened(*inset.document()));
        QVERIFY(channel(soft, 150, 100, 3) > 220);
        QVERIFY2(channel(soft, 54, 100, 3) > 5 && channel(soft, 54, 100, 3) < 200, qPrintable(QString::number(channel(soft, 54, 100, 3))));
        QVERIFY(channel(soft, 2, 2, 3) < 3);
    }

    // ---- Camera Raw presets (CameraRawPresetTests) and 16 bits (CameraRawApplyTests) --------------------------------------------

    // Something moved in every group, so a field left out of the preset shows up as a difference.
    static CameraRawSettings edited()
    {
        CameraRawSettings s;
        s.temperature = 12; s.tint = -8; s.exposure = .7; s.contrast = 15; s.highlights = -30; s.shadows = 25; s.whites = 5; s.blacks = -5;
        s.vibrance = 20; s.saturation = -10; s.texture = 10; s.clarity = 12; s.dehaze = 4;
        s.glow = 30; s.glowStyle = CameraRawGlowStyle::Bloom; s.glowRange = 10; s.glowSpread = -5; s.glowWarmth = 7;
        s.vignetteAmount = -20; s.vignetteStyle = CameraRawVignetteStyle::PaintOverlay; s.vignetteMidpoint = 40; s.vignetteRoundness = 10; s.vignetteFeather = 60; s.vignetteHighlights = 5;
        s.grainAmount = 15; s.grainSize = 30; s.grainRoughness = 40;
        s.curve.shadows = 10; s.curve.rgb = CameraRawCurveSettings::mediumContrast; s.curve.refineSaturation = 20;
        s.mixer.hue[2] = 15; s.mixer.saturation[5] = -20; s.mixer.luminance[0] = 10;
        CameraRawPointColor point; point.hue = 30; point.saturation = .5; point.luminance = .5; point.hueShift = 10;
        s.mixer.points = {point};
        s.grading.shadows = {200, 20, -5}; s.grading.balance = 10;
        s.detail.sharpenAmount = 40; s.detail.noiseLuminance = 20;
        s.optics.enableLensProfile = true; s.optics.distortion = 5; s.optics.purpleAmount = 10;
        s.geometry.vertical = 10; s.geometry.projection = CameraRawProjection::Rectilinear; s.geometry.constrainCrop = true;
        s.calibration.redHue = 12;
        return s.normalized();
    }

    void presetsRoundTripWithoutGuides()
    {
        CameraRawSettings settings = edited();
        settings.geometry.upright = CameraRawUprightMode::Guided;
        settings.geometry.guides = {{.1, .1, .1, .9}};
        settings.mixer.points[0].visualize = true;
        const auto read = cameraRawFromPreset(QJsonDocument::fromJson(QJsonDocument(cameraRawPresetObject(settings)).toJson()).object());
        QVERIFY(read);
        CameraRawSettings expected = settings;
        expected.geometry.guides.clear();
        expected.mixer.points[0].visualize = false;
        QVERIFY(*read == expected);
        QVERIFY(cameraRawForPreset(settings) == expected);
    }

    void missingFieldsTakeTheirDefaultsAndWrongOnesAreRepaired()
    {
        QJsonObject object = cameraRawPresetObject(edited());
        object.remove(QStringLiteral("exposure"));
        object.remove(QStringLiteral("grading"));
        object.insert(QStringLiteral("aSliderFromTheFuture"), 42);
        QJsonObject mixer = object.value(QStringLiteral("mixer")).toObject();
        QJsonObject point = mixer.value(QStringLiteral("points")).toArray().at(0).toObject();
        point.remove(QStringLiteral("hueRange"));
        mixer.insert(QStringLiteral("points"), QJsonArray{point});
        object.insert(QStringLiteral("mixer"), mixer);
        auto read = cameraRawFromPreset(object);
        QVERIFY(read);
        QCOMPARE(read->exposure, 0.0);
        QVERIFY(read->grading == CameraRawGradingSettings());
        QCOMPARE(read->contrast, 15.0);
        QCOMPARE(read->mixer.points[0].hueShift, 10.0);
        QCOMPARE(read->mixer.points[0].hueRange, CameraRawPointColor().hueRange);

        object = cameraRawPresetObject({});
        object.insert(QStringLiteral("exposure"), 99);
        mixer = object.value(QStringLiteral("mixer")).toObject();
        mixer.insert(QStringLiteral("hue"), QJsonArray{10, 20, 30});
        object.insert(QStringLiteral("mixer"), mixer);
        read = cameraRawFromPreset(object);
        QVERIFY(read);
        QCOMPARE(read->exposure, 5.0);
        QVERIFY((read->mixer.hue == std::array<double, 8>{10, 20, 30, 0, 0, 0, 0, 0}));
        QVERIFY(!cameraRawFromPreset(QJsonArray{1, 2, 3}));
        object.insert(QStringLiteral("glowStyle"), QStringLiteral("Sparkle"));
        QVERIFY(!cameraRawFromPreset(object));
    }

    void savedPresetsComeBackSortedAndNamesAreKeptApart()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("CameraRawPresets.json"));
        CameraRawPresetStore store(path);
        const auto names = [](const CameraRawPresetStore &from) { QStringList list; for (const auto &preset : from.presets()) list << preset.name; return list; };
        QVERIFY(store.presets().isEmpty());
        QCOMPARE(store.save(edited(), QStringLiteral("  warm portrait ")), QString());
        QCOMPARE(store.save({}, QStringLiteral("Base")), QString());
        const CameraRawPresetStore reopened(path);
        QCOMPARE(names(reopened), (QStringList{QStringLiteral("Base"), QStringLiteral("warm portrait")}));
        QVERIFY(reopened.preset(QStringLiteral("WARM PORTRAIT")) && reopened.preset(QStringLiteral("WARM PORTRAIT"))->settings == edited());
        // A name in use is refused whatever its case, and the one there is untouched.
        QVERIFY(store.save(edited(), QStringLiteral("BASE")).contains(QStringLiteral("Base")));
        QVERIFY(store.preset(QStringLiteral("Base"))->settings == CameraRawSettings());
        // Rename and delete; renaming to the same name in other case is allowed.
        QVERIFY(!store.rename(QStringLiteral("Base"), QStringLiteral("Warm Portrait")).isEmpty());
        QCOMPARE(store.rename(QStringLiteral("Base"), QStringLiteral("BASE")), QString());
        QCOMPARE(store.remove(QStringLiteral("warm portrait")), QString());
        QCOMPARE(names(store), QStringList{QStringLiteral("BASE")});
        QCOMPARE(CameraRawPresetStore::validName(QStringLiteral("   ")), QString());
        QCOMPARE(CameraRawPresetStore::validName(QString(65, QLatin1Char('a'))), QString());
        QCOMPARE(CameraRawPresetStore::validName(QStringLiteral(" Film ")), QStringLiteral("Film"));
        QVERIFY(!store.save({}, QString()).isEmpty());
    }

    void theSettingsInUseNameTheirPreset()
    {
        QTemporaryDir dir;
        CameraRawPresetStore store(dir.filePath(QStringLiteral("p.json")));
        CameraRawSettings balanced;
        balanced.whiteBalance = CameraRawWhiteBalance::Auto; balanced.temperature = 30; balanced.contrast = 20;
        store.save(edited(), QStringLiteral("A"));
        store.save(edited(), QStringLiteral("B"));
        store.save(balanced, QStringLiteral("Auto"));
        const auto match = [&](const CameraRawSettings &s, const QString &picked = {}) { const auto *found = store.matching(s, picked); return found ? found->name : QString(); };
        QCOMPARE(match(edited(), QStringLiteral("B")), QStringLiteral("B"));
        QCOMPARE(match(edited()), QStringLiteral("A"));
        balanced.temperature = -12;
        QCOMPARE(match(balanced), QStringLiteral("Auto"));
        balanced.contrast = 21;
        QCOMPARE(match(balanced, QStringLiteral("Auto")), QString());
    }

    void unreadablePresetsSurviveAndACorruptFileIsSetAside()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("p.json"));
        const auto write = [&](const QByteArray &data) { QFile f(path); return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size(); };
        const auto read = [](const QString &from) { QFile f(from); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); };
        QVERIFY(write(R"({"version":1,"presets":[{"name":"From the future","settings":{"glowStyle":"Sparkle"}},{"name":"Old","settings":{"exposure":1}}]})"));
        CameraRawPresetStore store(path);
        QCOMPARE(store.presets().size(), 1);
        QCOMPARE(store.presets().first().settings.exposure, 1.0);
        QCOMPARE(store.save({}, QStringLiteral("New")), QString());
        QVERIFY(read(path).contains("From the future") && read(path).contains("Sparkle"));
        QVERIFY(write("not json"));
        CameraRawPresetStore broken(path);
        QVERIFY(broken.presets().isEmpty());
        QCOMPARE(broken.save({}, QStringLiteral("Fresh")), QString());
        QCOMPARE(read(path + QStringLiteral(".bak")), QByteArray("not json"));
        QCOMPARE(CameraRawPresetStore(path).presets().size(), 1);
    }

    // Both depths run the same stages: the same picture comes out of each, to within 8 bits' own rounding, grain and all.
    void eachStageMatchesItsEightBitSelf()
    {
        QImage image = picture(900, 600, 5);
        const QImage deep = image.convertToFormat(QImage::Format_RGBA64_Premultiplied);
        using Edit = void (*)(CameraRawSettings &);
        const std::pair<const char *, Edit> cases[] = {
            {"light", [](CameraRawSettings &s) { s.exposure = .4; s.contrast = 15; s.highlights = -30; s.whites = 10; s.blacks = -10; s.vibrance = 20; s.temperature = 12; }},
            {"shadows", [](CameraRawSettings &s) { s.shadows = 40; }}, {"shadows down", [](CameraRawSettings &s) { s.shadows = -40; s.contrast = 10; }},
            {"texture", [](CameraRawSettings &s) { s.texture = 40; }}, {"clarity", [](CameraRawSettings &s) { s.clarity = 40; }},
            {"clarity down", [](CameraRawSettings &s) { s.clarity = -40; s.texture = -20; }}, {"dehaze", [](CameraRawSettings &s) { s.dehaze = 40; }},
            {"dehaze down", [](CameraRawSettings &s) { s.dehaze = -40; }}, {"glow", [](CameraRawSettings &s) { s.glow = 40; s.glowSpread = 30; }},
            {"halation", [](CameraRawSettings &s) { s.glow = 40; s.glowStyle = CameraRawGlowStyle::Halation; s.glowWarmth = 20; }},
            {"vignette", [](CameraRawSettings &s) { s.vignetteAmount = -40; s.vignetteHighlights = 30; }}, {"grain", [](CameraRawSettings &s) { s.grainAmount = 40; }},
            {"curve", [](CameraRawSettings &s) { s.curve.refineSaturation = 30; s.curve.highlights = 20; s.curve.shadows = -20; }},
            {"sharpen", [](CameraRawSettings &s) { s.detail.sharpenAmount = 80; s.detail.sharpenMasking = 30; }},
            {"noise", [](CameraRawSettings &s) { s.detail.noiseLuminance = 50; s.detail.noiseLuminanceContrast = 30; s.detail.noiseColor = 50; }},
            {"optics", [](CameraRawSettings &s) { s.optics.removeChromaticAberration = true; s.optics.distortion = 20; s.optics.vignetteAmount = 30; s.optics.purpleAmount = 50; }},
            {"calibration", [](CameraRawSettings &s) { s.calibration.shadowTint = 40; s.calibration.redHue = 20; }},
        };
        for (const auto &[name, edit] : cases) {
            CameraRawSettings settings;
            edit(settings);
            const QImage eight = bytes(RasterOperations::cameraRaw(image, settings, CameraRawClipping::None, 1, 7));
            const QImage sixteen = RasterOperations::cameraRaw(deep, settings, CameraRawClipping::None, 1, 7);
            QVERIFY2(DeepImage::isDeep(sixteen), name);
            double sum = 0;
            for (int y = 0; y < eight.height(); ++y) {
                const auto *a = reinterpret_cast<const quint16 *>(sixteen.constScanLine(y));
                const uchar *b = eight.constScanLine(y);
                for (int i = 0; i < eight.width() * 4; ++i) if (i % 4 != 3) sum += std::abs(a[i] / 257.0 - b[i]);
            }
            const double mean = sum / (double(eight.width()) * eight.height() * 3);
            QVERIFY2(mean < .8, qPrintable(QStringLiteral("%1: %2 levels off").arg(QLatin1String(name)).arg(mean)));
        }
    }

    // A smooth ramp stays smooth: no step back, and none out of line with its neighbors.
    void aGradientStaysSmoothThroughCameraRaw()
    {
        QImage ramp(2000, 40, QImage::Format_RGBA64_Premultiplied);
        for (int y = 0; y < 40; ++y) for (int x = 0; x < 2000; ++x) {
            const quint16 v = quint16(6000 + x * 16);
            reinterpret_cast<QRgba64 *>(ramp.scanLine(y))[x] = QRgba64::fromRgba64(v, v, v, 65535);
        }
        CameraRawSettings settings;
        settings.exposure = .4; settings.contrast = 15; settings.shadows = 30;
        const QImage made = RasterOperations::cameraRaw(ramp, settings);
        QVERIFY(DeepImage::isDeep(made));
        const auto *row = reinterpret_cast<const quint16 *>(made.constScanLine(20));
        int back = 0, jump = 0;
        for (int x = 100; x < 1900; ++x) {
            const int before = row[(x - 1) * 4 + 1], here = row[x * 4 + 1], after = row[(x + 1) * 4 + 1];
            back += after < here;
            jump = std::max(jump, std::abs(before - 2 * here + after));
        }
        QVERIFY2(back == 0 && jump < 26, qPrintable(QStringLiteral("%1 steps back, %2 of 65535 out of line at most").arg(back).arg(jump)));
    }

    // ---- History, RAW import, CMYK ---------------------------------------------------------------------------------------

    // LargeHistoryTests.theOldestStepsGoPastTheLimit
    void theOldestStepsGoPastTheLimit()
    {
        QVERIFY(DocumentHistory::defaultByteLimit() >= 512 * 1024 * 1024);
        QCOMPARE(EditorSession().history().byteLimit(), DocumentHistory::defaultByteLimit());
    }

    // RawImportTests.onlyWhatFitsEasilyInMemoryIsPrepared
    void onlyWhatFitsEasilyInMemoryIsPrepared()
    {
        QVERIFY(RawImporter::canPrepare(20'000'000, qint64(8) << 30));
        QVERIFY(!RawImporter::canPrepare(100'000'000, qint64(8) << 30));
        QVERIFY(RawImporter::canPrepare(100'000'000, qint64(64) << 30));
    }

    // A CMYK image comes in through its own profile, and says which (mac 896d5c8).
    void cmykImagesComeInThroughTheirProfile()
    {
        const auto profiles = CMYK::installed();
        if (profiles.isEmpty()) QSKIP("no CMYK profile is installed");
        QCOMPARE(CMYK::installed().size(), profiles.size());
        const auto found = std::find_if(profiles.cbegin(), profiles.cend(), [](const auto &p) { return p.name.contains(QStringLiteral("coated")); });
        const CMYKProfile profile = found == profiles.cend() ? profiles.first() : *found;
        const QImage red = solid(32, 24, QColor(200, 40, 40));
        QTemporaryDir dir;
        const auto write = [&](const QString &name, const std::optional<QByteArray> &data) {
            QFile f(dir.filePath(name));
            return data && f.open(QIODevice::WriteOnly) && f.write(*data) == data->size();
        };
        QVERIFY(write(QStringLiteral("a.jpg"), PrintExporter::jpeg(red, 72, 95, profile)));
        QVERIFY(write(QStringLiteral("a.tif"), PrintExporter::tiff(red, 72, profile)));
        for (const QString &name : {QStringLiteral("a.jpg"), QStringLiteral("a.tif")}) {
            QByteArray ink;
            QString error;
            const QImage read = ImageImporter::read(dir.filePath(name), &error, &ink);
            QVERIFY2(!read.isNull(), qPrintable(error));
            QCOMPARE(ink, profile.data);
            QCOMPARE(read.colorSpace(), QColorSpace(QColorSpace::SRgb));
            const QColor pixel = read.pixelColor(10, 10);
            QVERIFY2(std::abs(pixel.red() - 200) < 8 && std::abs(pixel.green() - 40) < 12 && std::abs(pixel.blue() - 40) < 12, qPrintable(name + pixel.name()));
        }
        QByteArray ink;
        QVERIFY(red.save(dir.filePath(QStringLiteral("a.png"))));
        QVERIFY(!ImageImporter::read(dir.filePath(QStringLiteral("a.png")), nullptr, &ink).isNull());
        QVERIFY(ink.isEmpty());
        // Adopted, it's the one proofing and export use.
        CMYK::adopt(profile);
        QCOMPARE(CMYK::chosen()->data, profile.data);
        QCOMPARE(CMYK::chosen(profiles)->data, profile.data);
    }

    // Image Size keeps a layer's effects in proportion, by the change in area when it's stretched.
    void imageSizeScalesEffects()
    {
        EditorSession session;
        session.createDocument(100, 80);
        session.insertImage(solid(50, 40, Qt::red), QStringLiteral("Box"));
        LayerEffects effects; effects.stroke = StrokeEffect{}; effects.stroke->size = 8;
        session.document()->layers.last().effects = effects;
        QVERIFY(session.resizeImage(QSize(200, 160), 72));
        QCOMPARE(session.activeLayer()->effects->stroke->size, 16.0);
        QVERIFY(session.resizeImage(QSize(800, 160), 72));
        QCOMPARE(session.activeLayer()->effects->stroke->size, 32.0);
    }
};

QTEST_MAIN(TestUpstream221)
#include "TestUpstream221.moc"
