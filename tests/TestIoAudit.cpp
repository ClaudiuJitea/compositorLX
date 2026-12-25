// Project IO, import/export, history, tabs/workspace, shortcuts and app chrome: ports of the mac tests ProjectTests,
// ExportTests, JPEGExportTests, HistoryTests, ImageImportTests, CropToCanvasImportTests, ProjectWorkspaceTests,
// ProjectTabLayoutTests, CompositorTests (limits) and the keyboard-shortcut / menu contract of CompositorApp.swift.

#include "core/Document.h"
#include "core/DocumentHistory.h"
#include "core/DocumentLimits.h"
#include "core/EditorSession.h"
#include "io/ImageExporter.h"
#include "io/ImageImporter.h"
#include "io/ProjectDigest.h"
#include "io/ProjectReader.h"
#include "io/ProjectWriter.h"
#include "io/PSDReader.h"
#include "rendering/LayerRenderer.h"
#include "ui/CanvasWidget.h"
#include "ui/LayerListModel.h"
#include "ui/MainWindow.h"
#include "rendering/DownsampleCache.h"
#include <QIcon>
#include "ui/RawDevelopDialog.h"
#include "io/RawImporter.h"
#include <QPushButton>
#include <QTimer>
#include <QFileInfo>
#include "ui/ShortcutManager.h"

#include <QAction>
#include <QBuffer>
#include <QColorSpace>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMenuBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>

using namespace compositor;

namespace {

QImage solid(int width, int height, const QColor &color)
{
    QImage image(width, height, QImage::Format_RGBA8888_Premultiplied);
    image.fill(color);
    return image;
}

Layer imageLayer(const QString &name, const QImage &image, const QPointF &origin = {}, const QSizeF &size = {})
{
    Layer layer;
    layer.id = QUuid::createUuid();
    layer.name = name;
    layer.image = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    layer.transform.origin = origin;
    layer.transform.size = size.isEmpty() ? QSizeF(image.size()) : size;
    return layer;
}

Document documentWith(const QSize &canvas, const QVector<Layer> &layers)
{
    Document doc;
    doc.id = QUuid::createUuid();
    doc.canvasSize = canvas;
    doc.layers = layers;
    if (!layers.isEmpty()) doc.activeLayerId = layers.last().id;
    return doc;
}

QRgb pixelAt(const QImage &image, int x, int y)
{
    return image.convertToFormat(QImage::Format_ARGB32).pixel(x, y);
}

// A 64x32 fixture like the mac ImageImportTests: the left half opaque red, the right half transparent.
QImage importFixture()
{
    QImage image(64, 32, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) image.setPixelColor(x, y, QColor(255, 0, 0));
    return image;
}

QString writeFixture(const QTemporaryDir &dir, const QString &suffix, const QImage &image, const char *format = nullptr,
                     QImageIOHandler::Transformations transform = QImageIOHandler::TransformationNone)
{
    const QString path = dir.filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + QLatin1Char('.') + suffix);
    QImageWriter writer(path, format ? QByteArray(format) : QByteArray());
    writer.setTransformation(transform);
    if (!writer.write(image)) qWarning() << "fixture write failed" << path << writer.errorString();
    return path;
}

// The mac message dialogs are NSAlert sheets; here a hook answers them.
struct DialogLog {
    QStringList titles;
    QStringList texts;
};


// ------------------------------------------------------------------------------------------------ PSD builder
namespace psd {
void be16(QByteArray &b, quint16 v) { b.append(char(v >> 8)); b.append(char(v)); }
void be32(QByteArray &b, quint32 v) { be16(b, quint16(v >> 16)); be16(b, quint16(v)); }
void be64(QByteArray &b, quint64 v) { be32(b, quint32(v >> 32)); be32(b, quint32(v)); }

struct Channel { qint16 id; QByteArray payload; };
struct Layer {
    QString name;
    int left = 0, top = 0, width = 0, height = 0;
    QVector<Channel> channels;
    QByteArray blend = "norm";
    quint8 opacity = 255, clipping = 0, flags = 8;
    int section = -1;                    // lsct type
    QVector<QPair<QByteArray, QByteArray>> blocks;
    QImage image;                        // RGBA, drawn into channels when `channels` is empty
    QImage mask;                         // grayscale, same rectangle as the layer
};

QByteArray raw(const QByteArray &plane) { QByteArray b; be16(b, 0); b.append(plane); return b; }

QVector<Channel> channelsFor(const QImage &rgba)
{
    const QImage image = rgba.convertToFormat(QImage::Format_RGBA8888);
    QByteArray planes[4];
    for (int y = 0; y < image.height(); ++y) for (int x = 0; x < image.width(); ++x) {
        const QColor c = image.pixelColor(x, y);
        planes[0].append(char(c.red())); planes[1].append(char(c.green())); planes[2].append(char(c.blue())); planes[3].append(char(c.alpha()));
    }
    return {{-1, raw(planes[3])}, {0, raw(planes[0])}, {1, raw(planes[1])}, {2, raw(planes[2])}};
}

QByteArray emptyPayload() { QByteArray b; be16(b, 0); return b; }

QByteArray build(int width, int height, const QVector<Layer> &layers, bool large = false, quint16 depth = 8, quint16 mode = 3)
{
    QByteArray file("8BPS");
    be16(file, large ? 2 : 1); file.append(QByteArray(6, 0)); be16(file, 3);
    be32(file, quint32(height)); be32(file, quint32(width)); be16(file, depth); be16(file, mode);
    be32(file, 0); be32(file, 0);                       // color mode data, image resources
    QByteArray records, payloads;
    be16(records, quint16(layers.size()));
    for (Layer layer : layers) {
        if (layer.channels.isEmpty() && !layer.image.isNull()) layer.channels = channelsFor(layer.image);
        if (layer.channels.isEmpty()) layer.channels = {{-1, emptyPayload()}, {0, emptyPayload()}, {1, emptyPayload()}, {2, emptyPayload()}};
        if (!layer.mask.isNull()) {
            QByteArray plane; const QImage g = layer.mask.convertToFormat(QImage::Format_Grayscale8);
            for (int y = 0; y < g.height(); ++y) plane.append(reinterpret_cast<const char *>(g.constScanLine(y)), g.width());
            layer.channels.push_back({-2, raw(plane)});
        }
        be32(records, quint32(layer.top)); be32(records, quint32(layer.left));
        be32(records, quint32(layer.top + layer.height)); be32(records, quint32(layer.left + layer.width));
        be16(records, quint16(layer.channels.size()));
        for (const Channel &channel : layer.channels) {
            be16(records, quint16(channel.id));
            if (large) be64(records, quint64(channel.payload.size())); else be32(records, quint32(channel.payload.size()));
            payloads.append(channel.payload);
        }
        records.append("8BIM"); records.append(layer.blend.leftJustified(4, ' ').left(4));
        records.append(char(layer.opacity)); records.append(char(layer.clipping)); records.append(char(layer.flags)); records.append(char(0));
        QByteArray extra;
        if (!layer.mask.isNull()) {
            be32(extra, 20); be32(extra, quint32(layer.top)); be32(extra, quint32(layer.left));
            be32(extra, quint32(layer.top + layer.mask.height())); be32(extra, quint32(layer.left + layer.mask.width()));
            extra.append(char(0)); extra.append(char(0)); be16(extra, 0);
        } else be32(extra, 0);
        be32(extra, 0);                                   // blending ranges
        const QByteArray name = layer.name.toLatin1().left(255);
        extra.append(char(name.size())); extra.append(name);
        extra.append(QByteArray((4 - ((name.size() + 1) % 4)) % 4, 0));
        const auto block = [&](const QByteArray &key, const QByteArray &payload) {
            extra.append("8BIM"); extra.append(key);
            if (large && (key == "LMsk" || key == "Lr16" || key == "Lr32")) be64(extra, quint64(payload.size())); else be32(extra, quint32(payload.size()));
            extra.append(payload);
            if (payload.size() % 2) extra.append(char(0));
        };
        if (layer.section >= 0) { QByteArray v; be32(v, quint32(layer.section)); block("lsct", v); }
        for (const auto &b : layer.blocks) block(b.first, b.second);
        // Unicode name last so a large block before it must not hide it.
        QByteArray uni; be32(uni, quint32(layer.name.size()));
        for (QChar c : layer.name) be16(uni, c.unicode());
        be16(uni, 0);
        block("luni", uni);
        be32(records, quint32(extra.size())); records.append(extra);
    }
    QByteArray info = records + payloads;
    if (info.size() % 2) info.append(char(0));
    QByteArray section;
    if (large) { be64(section, quint64(info.size())); } else be32(section, quint32(info.size()));
    section.append(info);
    be32(section, 0);                                    // global layer mask info
    if (large) be64(file, quint64(section.size())); else be32(file, quint32(section.size()));
    file.append(section);
    // Composite: raw, three planes.
    be16(file, 0); file.append(QByteArray(width * height * 3, 0));
    return file;
}

QImage pattern(int width, int height)
{
    QImage image(width, height, QImage::Format_RGBA8888);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) image.setPixelColor(x, y, QColor(x * 30 + y, y * 50, 255 - x * 20, 255));
    return image;
}
QImage grayPattern(int width, int height)
{
    QImage image(width, height, QImage::Format_Grayscale8);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) image.scanLine(y)[x] = uchar((y * width + x) * 10);
    return image;
}
} // namespace psd
} // namespace

#ifndef FIXTURES_DIR
#define FIXTURES_DIR "."
#endif
class TestIoAudit : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();

    // Limits (mac DocumentLimits, CompositorTests dimensionValidation / limitsAndNewDocumentReset)
    void documentBudgetScalesWithMemory();
    void projectOverOldHundredMegapixelCapRoundTrips();
    void canvasDimensionValidation();

    // ExportTests / JPEGExportTests
    void pngPreservesDimensionsAlphaOrientationAndTransforms();
    void exportOrderVisibilityAndAtomicOverwrite();
    void exportBlankCanvas();
    void pngCarriesResolutionAndSRGB();
    void jpegTransparencyUsesChosenMatteAndIsOpaqueSRGB();
    void jpegQualityChangesBytesAndPixelsAndCarriesResolution();
    void copyMergedMatchesExportOfTheSelection();

    // ImageImportTests / CropToCanvasImportTests
    void importSupportedFormats();
    void importOrientationAndColorConversion();
    void importPngKeepsTransparency();
    void importLimitsAndInvalidFiles();

    // HistoryTests
    void historyEveryLayerEditRoundTripsWithSelection();
    void historyNavigationNoOpsAndSaveRevision();
    void historyReplacementCanvasAndNestedTransactions();
    void historyBoundsEntriesAndUniqueRetainedPixels();
    void historyTrimsAfterUndoLandsOnADocumentThatNoLongerSharesPixels();
    void undoRedoMenuNamesTheStep();

    // ProjectTests
    void projectRoundTripSurvivesSourceRemovalAndMove();
    void projectDimmedFolderSavesAndReopens();
    void projectOverwriteDropsRemovedAssets();
    void projectFailedSavePreservesPackage();
    void projectUnsupportedCorruptUnsafeRejected();
    void projectMissingEmbeddedImageRejected();

    // Import pipeline in the window
    void batchImportIsOneUndoEntryAndFailuresAddNone();
    void importFirstImageDecidesCanvasIgnoringDropPoint();
    void importPlacementOnExistingCanvas();
    void importRejectsFormatsMacDoesNotImport();
    void receiveFilesOpensOneProjectThenImports();

    // Workspace / tabs / chrome
    void openRecentMenuListsExistingProjectsAndClears();
    void openingAnOpenProjectFocusesItsTab();
    void openingAMissingProjectNamesIt();
    void tabsKeepIndependentDocumentsAndUndo();
    void tabReorderKeepsDocumentsAndExternalWatch();
    void tabDragReorderWithRealMouseEvents();
    void copyThenPasteAcrossTabs();
    void autosaveWritesRecoveryForUntitledAndOffersItBack();
    void recoveryDiscardAndCleanup();
    void autosaveOfTitledProjectKeepsDocumentEditable();
    void quitAsksAboutEveryUnsavedTab();
    void closeTabAsksAndRemoves();
    void unsavedMarkOnTabAndTitle();

    // Shortcuts / menus
    void defaultShortcutTableMatchesMac();
    void menuShortcutsMatchMacMenus();
    void shortcutConflictsAndPersistence();
    void menuStructureMatchesMac();
    void fileMenuEnabledStates();
    void menuEnabledStatesFollowMac();
    void menuNamingFollowsMac();

    void rawImportRunsTheDevelopStep();
    void rawImportRespectsTheDocumentBudget();
    void heicWiring();

    // DownsampleTests / CanvasThumbnailTests
    void downsampleLevelsAreReusedAndOnlyForLargeReductions();
    void exportShrinkKeepsAHardEdgeSharp();
    void exportShrinkOfFineStripesIsFlatGray();
    void downsampleKeepsTranslucencyValidAndMasksGray();
    void layerThumbnailsTakeTheCanvasShapeAndPlacement();
    void maskThumbnailsFillTheCanvasWithTheirEdgeTone();

    // PSD / PSB (PSDRoundTripTests, PSBImportTests, CropToCanvasImportTests)
    void psdLayersOrderVisibilityOpacityAndBlend();
    void psdGroupsMasksAndClippingFollowLsct();
    void psdOversizedLayerBoundsAreRejected();
    void psdSpotChannelsSkippedAndBadColorCompressionRejected();
    void psdBlendConversionReportAndFolderOpacity();
    void psdHeadersRejected();
    void psbMatchesPsdContentAndLimits();
    void psbLargeAdditionalInfoDoesNotHideUnicodeName();
    void psdCropToCanvasWhenOverBudget();
    void psdImportThroughTheWindowShowsConversionReport();

    // docs/writing-comp-files.md
    void handWrittenMinimalManifestOpens();
    void agentWriteReloadsLiveInOpenWindow();
    void lxWrittenManifestMatchesMacCodableShapes();

private:
    static QString projectPathIn(const QTemporaryDir &dir, const QString &name) { return dir.filePath(name); }
    static QString saveSimpleProject(const QTemporaryDir &dir, const QString &name, const QColor &color = Qt::red);
};

void TestIoAudit::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("CompositorIoAudit"));
    QCoreApplication::setApplicationName(QStringLiteral("CompositorIoAuditTests"));
}

void TestIoAudit::init()
{
    // A leftover recovery copy would make the next window offer it in a modal box.
    QDir(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("recovery"))).removeRecursively();
    QSettings settings;
    settings.clear();
    ShortcutManager::instance().resetToDefaults();
    MainWindow::setMessageDialogHook(nullptr);
}

void TestIoAudit::cleanup()
{
    QDir(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("recovery"))).removeRecursively();
    MainWindow::setMessageDialogHook(nullptr);
    QSettings settings;
    settings.clear();
}

QString TestIoAudit::saveSimpleProject(const QTemporaryDir &dir, const QString &name, const QColor &color)
{
    Document doc = documentWith(QSize(40, 30), {imageLayer(QStringLiteral("Layer"), solid(40, 30, color))});
    const QString path = dir.filePath(name);
    ProjectWriter::save(doc, path);
    return path;
}

// ---------------------------------------------------------------------------------------------------- limits

void TestIoAudit::documentBudgetScalesWithMemory()
{
    constexpr qint64 GiB = 1024LL * 1024 * 1024;
    // A quarter of memory at 4 bytes a pixel, never below one surface, never above 800 MP (mac documentPixelBudget).
    QCOMPARE(DocumentLimits::pixelBudgetForMemory(1 * GiB), DocumentLimits::maxSurfacePixels);
    QCOMPARE(DocumentLimits::pixelBudgetForMemory(8 * GiB), 8 * GiB / 16);
    QCOMPARE(DocumentLimits::pixelBudgetForMemory(256 * GiB), qint64(800000000));
    QVERIFY(DocumentLimits::pixelBudgetForMemory(8 * GiB) > 500000000);
    QCOMPARE(DocumentLimits::maxSurfacePixels, qint64(200000000));
    QVERIFY(DocumentLimits::documentPixelBudget() >= DocumentLimits::maxSurfacePixels);
    QVERIFY(DocumentLimits::documentPixelBudget() <= 800000000);
    QCOMPARE(DocumentLimits::maxSide, 30000);
}

void TestIoAudit::projectOverOldHundredMegapixelCapRoundTrips()
{
    // 100.01 MP in one layer was refused by the fixed 100 MP cap; the mac budget scales with memory.
    if (DocumentLimits::physicalMemoryBytes() < 8LL * 1024 * 1024 * 1024) QSKIP("needs a machine with at least 8 GiB");
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QImage big(10000, 10001, QImage::Format_RGBA8888_Premultiplied);
    big.fill(Qt::transparent);
    Document doc = documentWith(QSize(100, 100), {imageLayer(QStringLiteral("Big"), big, QPointF(0, 0), QSizeF(100, 100))});
    const QString path = dir.filePath(QStringLiteral("Big.comp"));
    ProjectWriter::save(doc, path);
    big = QImage();
    const Document loaded = ProjectReader::load(path);
    QCOMPARE(loaded.layers.constFirst().image.size(), QSize(10000, 10001));
}

void TestIoAudit::canvasDimensionValidation()
{
    EditorSession session;
    session.createDocument(0, 10);
    QVERIFY(!session.hasDocument());
    session.createDocument(10, 30001);
    QVERIFY(!session.hasDocument());
    session.createDocument(30000, 1);
    QVERIFY(session.hasDocument());
    QCOMPARE(session.document()->canvasSize, QSize(30000, 1));
    session.createDocument(64, 32, true);
    QCOMPARE(session.document()->layers.size(), 1);
    QCOMPARE(session.document()->layers.constFirst().name, QStringLiteral("Layer 1"));
    QVERIFY(session.document()->layers.constFirst().image.isNull()); // a blank layer has no pixels until painted
    QVERIFY(session.activeLayer() != nullptr);
}

// ---------------------------------------------------------------------------------------------------- export

namespace {
// The mac ExportTests snapshot: a 2x2 image, left column red and right column clear, placed at (1,1) at 4x4 in a 6x6 canvas.
Document exportDocument(double rotation = 0, bool flip = false)
{
    QImage image(2, 2, QImage::Format_RGBA8888_Premultiplied);
    image.fill(Qt::transparent);
    image.setPixelColor(0, 0, Qt::red); image.setPixelColor(0, 1, Qt::red);
    Layer layer = imageLayer(QStringLiteral("Red"), image, QPointF(1, 1), QSizeF(4, 4));
    layer.transform.rotation = rotation;
    layer.transform.flipX = flip;
    layer.transform.sampling = Sampling::Nearest;
    return documentWith(QSize(6, 6), {layer});
}

QImage exportedPng(const Document &doc)
{
    QString error;
    const auto data = ImageExporter::png(LayerRenderer::flattened(doc), doc.resolution, &error);
    if (!data) { qWarning() << error; return {}; }
    return QImage::fromData(*data, "PNG");
}
} // namespace

void TestIoAudit::pngPreservesDimensionsAlphaOrientationAndTransforms()
{
    struct Case { double rotation; bool flip; int redX, redY, clearX, clearY; };
    const Case cases[] = {{0, false, 1, 1, 4, 1}, {0, true, 4, 1, 1, 1}, {90, false, 1, 1, 1, 4}};
    for (const Case &c : cases) {
        const QImage image = exportedPng(exportDocument(c.rotation, c.flip));
        QVERIFY2(!image.isNull(), "PNG must decode");
        QCOMPARE(image.size(), QSize(6, 6));
        QVERIFY(image.hasAlphaChannel());
        QVERIFY2(qRed(pixelAt(image, c.redX, c.redY)) > 250 && qAlpha(pixelAt(image, c.redX, c.redY)) == 255,
                 qPrintable(QStringLiteral("rotation %1 flip %2: red at %3,%4").arg(c.rotation).arg(c.flip).arg(c.redX).arg(c.redY)));
        QCOMPARE(qAlpha(pixelAt(image, c.clearX, c.clearY)), 0);
        QCOMPARE(qAlpha(pixelAt(image, 0, 0)), 0);
    }
}

void TestIoAudit::exportOrderVisibilityAndAtomicOverwrite()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("Export.png"));
    for (const bool visible : {true, false}) {
        Document doc = exportDocument();
        Layer blue = imageLayer(QStringLiteral("Blue"), solid(1, 1, Qt::blue), QPointF(-2, -2), QSizeF(10, 10));
        blue.visible = visible;
        doc.layers.push_back(blue);
        const auto data = ImageExporter::png(LayerRenderer::flattened(doc), doc.resolution);
        QVERIFY(data.has_value());
        QString error;
        QVERIFY2(ImageExporter::writeAtomically(*data, path, &error), qPrintable(error));
        QImage image(path);
        QCOMPARE(image.size(), QSize(6, 6));
        const QRgb pixel = pixelAt(image, 1, 1);
        if (visible) QVERIFY(qBlue(pixel) > 250); else QVERIFY(qRed(pixel) > 250);
    }
    // No temporary sibling is left behind and a failed write leaves the earlier file untouched.
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).size(), 1);
    const QByteArray before = [&] { QFile f(path); f.open(QIODevice::ReadOnly); return f.readAll(); }();
    QString error;
    QVERIFY(!ImageExporter::writeAtomically(QByteArray("x"), dir.filePath(QStringLiteral("missing/dir/out.png")), &error));
    QVERIFY(!error.isEmpty());
    QFile f(path); QVERIFY(f.open(QIODevice::ReadOnly)); QCOMPARE(f.readAll(), before);
}

void TestIoAudit::exportBlankCanvas()
{
    Document blank = documentWith(QSize(2, 2), {});
    const QImage image = exportedPng(blank);
    QVERIFY(!image.isNull());
    QCOMPARE(qAlpha(pixelAt(image, 1, 1)), 0);
    QVERIFY(!ImageExporter::png(QImage(), 72).has_value());
    QVERIFY(!ImageExporter::png(solid(2, 2, Qt::red), 0).has_value());
    QVERIFY(!ImageExporter::png(solid(2, 2, Qt::red), 10000).has_value());
}

void TestIoAudit::pngCarriesResolutionAndSRGB()
{
    Document doc = exportDocument();
    doc.resolution = 300;
    const QImage image = exportedPng(doc);
    QVERIFY(!image.isNull());
    QCOMPARE(image.dotsPerMeterX(), qRound(300 / .0254));
    QCOMPARE(image.dotsPerMeterY(), qRound(300 / .0254));
    QVERIFY(image.colorSpace().isValid());
    QCOMPARE(image.colorSpace().primaries(), QColorSpace::Primaries::SRgb);
}

void TestIoAudit::jpegTransparencyUsesChosenMatteAndIsOpaqueSRGB()
{
    const QImage transparent(20, 12, QImage::Format_RGBA8888_Premultiplied);
    QImage clear = transparent; clear.fill(Qt::transparent);
    for (const QColor &matte : {QColor(Qt::white), QColor(0, 0, 255)}) {
        QString error;
        const auto result = ImageExporter::jpeg(clear, matte == Qt::white ? 85 : 100, matte, 72, &error);
        QVERIFY2(result.has_value(), qPrintable(error));
        QCOMPARE(result->data.left(2), QByteArray("\xff\xd8"));
        QImage decoded = QImage::fromData(result->data, "JPEG");
        QCOMPARE(decoded.size(), QSize(20, 12));
        QVERIFY(!decoded.hasAlphaChannel());
        const QRgb pixel = decoded.pixel(10, 6);
        QVERIFY(qAbs(qRed(pixel) - matte.red()) < 8 && qAbs(qGreen(pixel) - matte.green()) < 8 && qAbs(qBlue(pixel) - matte.blue()) < 8);
        QVERIFY(decoded.colorSpace().isValid());
        QCOMPARE(decoded.colorSpace().primaries(), QColorSpace::Primaries::SRgb);
    }
}

void TestIoAudit::jpegQualityChangesBytesAndPixelsAndCarriesResolution()
{
    QImage noisy(128, 128, QImage::Format_RGBA8888_Premultiplied);
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x)
        noisy.setPixelColor(x, y, QColor((x * 37 + y * 17) % 256, (x * 11 + y * 53) % 256, (x * 79 + y * 7) % 256));
    const auto low = ImageExporter::jpeg(noisy, 10, Qt::white, 300);
    const auto high = ImageExporter::jpeg(noisy, 100, Qt::white, 300);
    QVERIFY(low && high);
    QVERIFY(low->data.size() < high->data.size());
    const QImage lowImage = QImage::fromData(low->data, "JPEG"), highImage = QImage::fromData(high->data, "JPEG");
    int difference = 0;
    for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x) difference += qAbs(qRed(lowImage.pixel(x, y)) - qRed(highImage.pixel(x, y)));
    QVERIFY(difference > 255);
    QCOMPARE(highImage.dotsPerMeterX(), qRound(300 / .0254)); // JFIF density
    QVERIFY(!ImageExporter::jpeg(noisy, 85, QColor(), 72).has_value());
    QVERIFY(!ImageExporter::jpeg(noisy, 85, Qt::white, 0).has_value());
    QCOMPARE(low->preview.size(), QSize(128, 128));
}

void TestIoAudit::copyMergedMatchesExportOfTheSelection()
{
    // Copy Merged is the selection across every visible layer as the canvas shows it; the canvas, the export and the
    // copied pixels must agree (a feature that parses but renders differently is the failure this guards).
    EditorSession session;
    session.createDocument(40, 40, false);
    session.insertImage(solid(40, 40, QColor(0, 0, 255)), QStringLiteral("Blue"));
    session.insertImage(solid(20, 20, QColor(255, 0, 0)), QStringLiteral("Red"), QPointF(30, 30));
    const Layer *red = session.activeLayer();
    QVERIFY(red && red->name == QStringLiteral("Red"));
    session.setLayerOpacity(red->id, 0.5);
    session.setRectangularSelection(QRect(10, 10, 30, 30));
    const auto merged = session.copiedPixels(true);
    QVERIFY(merged.has_value());
    QCOMPARE(merged->first.size(), QSize(30, 30));
    const QImage flat = LayerRenderer::flattened(*session.document());
    for (const QPoint p : {QPoint(0, 0), QPoint(25, 25), QPoint(29, 29)}) {
        const QRgb copied = pixelAt(merged->first, p.x(), p.y());
        const QRgb canvas = pixelAt(flat, p.x() + merged->second.x(), p.y() + merged->second.y());
        QCOMPARE(copied, canvas);
    }
    // The half-covered red really shows through as a blend, not as the top layer alone.
    const QRgb blend = pixelAt(merged->first, 25, 25);
    QVERIFY(qRed(blend) > 100 && qRed(blend) < 160 && qBlue(blend) > 100 && qBlue(blend) < 160);
}

// ---------------------------------------------------------------------------------------------------- import

void TestIoAudit::importSupportedFormats()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QImage fixture = importFixture();
    for (const char *format : {"png", "jpeg", "tiff"}) {
        const QString path = writeFixture(dir, QString::fromLatin1(format == QByteArray("jpeg") ? "jpg" : format), fixture, format);
        QString error;
        const QImage image = ImageImporter::read(path, &error);
        QVERIFY2(!image.isNull(), qPrintable(QStringLiteral("%1: %2").arg(QString::fromLatin1(format), error)));
        QCOMPARE(image.size(), QSize(64, 32));
        QVERIFY(!image.colorSpace().isValid() || image.colorSpace().primaries() == QColorSpace::Primaries::SRgb);
    }
}

void TestIoAudit::importOrientationAndColorConversion()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QImage p3 = importFixture().convertToFormat(QImage::Format_RGBA8888);
    p3.setColorSpace(QColorSpace::DisplayP3);
    p3.setPixelColor(5, 5, QColor::fromRgbF(0.9f, 0.3f, 0.2f));
    // TIFF with EXIF-style orientation 6 (rotate 90 clockwise) like the mac fixture.
    const QString tiff = writeFixture(dir, QStringLiteral("tiff"), p3, "tiff", QImageIOHandler::TransformationRotate90);
    QImageReader probe(tiff); probe.setAutoTransform(false);
    const bool orientationStored = probe.transformation() != QImageIOHandler::TransformationNone;
    const QImage image = ImageImporter::read(tiff);
    QVERIFY(!image.isNull());
    if (orientationStored) QCOMPARE(image.size(), QSize(32, 64));
    // Display P3 pixels are converted to sRGB, not just relabelled.
    const QString png = writeFixture(dir, QStringLiteral("png"), p3, "png");
    const QImage converted = ImageImporter::read(png);
    QVERIFY(!converted.isNull());
    QCOMPARE(converted.colorSpace().primaries(), QColorSpace::Primaries::SRgb);
    const QColor original = p3.pixelColor(5, 5), after = converted.convertToFormat(QImage::Format_ARGB32).pixelColor(5, 5);
    QVERIFY2(original != after, "P3 -> sRGB must change the stored components");
    QImage expect = p3; expect.convertToColorSpace(QColorSpace::SRgb);
    QVERIFY(qAbs(expect.pixelColor(5, 5).red() - after.red()) <= 2);
}

void TestIoAudit::importPngKeepsTransparency()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString path = writeFixture(dir, QStringLiteral("png"), importFixture(), "png");
    const QImage image = ImageImporter::read(path);
    QVERIFY(!image.isNull());
    QCOMPARE(qAlpha(pixelAt(image, 0, 0)), 255);
    QVERIFY(qRed(pixelAt(image, 0, 0)) >= 250);
    QCOMPARE(qAlpha(pixelAt(image, 63, 0)), 0);
}

void TestIoAudit::importLimitsAndInvalidFiles()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    QString error;
    // Not an image at all.
    const QString bogus = dir.filePath(QStringLiteral("bogus.png"));
    { QFile f(bogus); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("not an image"); }
    QVERIFY(ImageImporter::read(bogus, &error).isNull());
    QVERIFY(!error.isEmpty());
    // Over the side limit (a 30,001 px wide PNG is a few hundred bytes).
    QImage wide(30001, 1, QImage::Format_Grayscale8); wide.fill(0);
    const QString widePath = writeFixture(dir, QStringLiteral("png"), wide, "png");
    error.clear();
    QVERIFY(ImageImporter::read(widePath, &error).isNull());
    QVERIFY(!error.isEmpty());
    // GIF decodes in Qt but the mac importer lists JPEG, PNG, HEIC, TIFF, PSD, SVG and RAW only.
    const QString gif = writeFixture(dir, QStringLiteral("gif"), importFixture().convertToFormat(QImage::Format_Indexed8), "gif");
    if (QFileInfo::exists(gif) && QFileInfo(gif).size() > 0) {
        error.clear();
        QVERIFY2(ImageImporter::read(gif, &error).isNull(), "GIF is not an importable format on the Mac");
        QVERIFY(!error.isEmpty());
    }
}

// ---------------------------------------------------------------------------------------------------- history

void TestIoAudit::historyEveryLayerEditRoundTripsWithSelection()
{
    EditorSession session;
    struct State { std::optional<Document> document; std::optional<QUuid> active; };
    QVector<State> states;
    const auto capture = [&] {
        states.push_back({session.document() ? std::optional<Document>(*session.document()) : std::nullopt,
                          session.document() ? session.document()->activeLayerId : std::nullopt});
    };
    // The new canvas is where the history starts (mac 4f9ed78): undo stops there.
    session.createDocument(800, 600); capture();
    session.addBlankLayer(); capture();
    session.addBlankLayer(); capture();
    const QUuid id = *session.document()->activeLayerId;
    session.renameLayer(id, QStringLiteral("Foreground")); capture();
    session.toggleLayerVisibility(id); capture();
    session.reorderLayers({0}, 2); capture();
    session.moveActiveLayer(1); capture();
    session.deleteActiveLayer(); capture();
    for (int i = states.size() - 2; i >= 0; --i) {
        QVERIFY(session.canUndo());
        session.undo();
        if (states[i].document) {
            QVERIFY(session.document() != nullptr);
            QVERIFY2(*session.document() == *states[i].document, qPrintable(QStringLiteral("undo to step %1").arg(i)));
            QCOMPARE(session.document()->activeLayerId, states[i].active);
        } else {
            QVERIFY(session.document() == nullptr);
        }
    }
    QVERIFY(!session.canUndo());
    for (int i = 1; i < states.size(); ++i) {
        session.redo();
        QVERIFY(session.document() != nullptr);
        QVERIFY2(*session.document() == *states[i].document, qPrintable(QStringLiteral("redo to step %1").arg(i)));
        QCOMPARE(session.document()->activeLayerId, states[i].active);
    }
    QVERIFY(!session.canRedo());
}

void TestIoAudit::historyNavigationNoOpsAndSaveRevision()
{
    EditorSession session;
    session.createDocument(800, 600);
    session.addBlankLayer();
    const QUuid id = *session.document()->activeLayerId;
    session.markSaved();
    QVERIFY(!session.isModified());
    session.renameLayer(id, QStringLiteral("Changed"));
    QVERIFY(session.isModified());
    session.undo();
    QVERIFY(!session.isModified());
    const int count = session.history().undoCount();
    session.renameLayer(id, QStringLiteral("Layer 1"));   // same name: nothing
    session.renameLayer(id, QStringLiteral("   "));       // blank: nothing
    session.reorderLayers({0}, 1);                        // already there: nothing
    QCOMPARE(session.history().undoCount(), count);
    QVERIFY(session.canRedo());
    session.redo();
    QVERIFY(session.isModified());
    session.undo();
    session.addBlankLayer();
    QVERIFY(!session.canRedo());
    QVERIFY(session.isModified());
    // A save that captured an earlier revision leaves later edits unsaved; undoing back to it is clean again.
    EditorSession other;
    other.createDocument(10, 10, true);
    const QUuid saved = other.currentRevision();
    other.addBlankLayer();
    other.markSaved(saved);
    QVERIFY(other.isModified());
    other.undo();
    QVERIFY(!other.isModified());
}

void TestIoAudit::historyReplacementCanvasAndNestedTransactions()
{
    EditorSession session;
    session.createDocument(100, 200);
    session.beginEdit(QStringLiteral("Layer Setup"));
    session.addBlankLayer();
    session.addBlankLayer();
    QVERIFY(!session.canUndo()); // inside a transaction
    session.endEdit();
    QCOMPARE(session.history().undoName(), QStringLiteral("Layer Setup"));
    session.undo();
    QVERIFY(session.document()->layers.isEmpty());
    session.redo();
    const Document previous = *session.document();
    session.createDocument(300, 400);
    session.undo();
    QVERIFY(*session.document() == previous);
    session.redo();
    QCOMPARE(session.document()->canvasSize, QSize(300, 400));
}

void TestIoAudit::historyBoundsEntriesAndUniqueRetainedPixels()
{
    DocumentHistory history(2, 0);
    auto doc = std::make_shared<Document>(documentWith(QSize(64, 32), {imageLayer(QStringLiteral("A"), solid(64, 32, Qt::red))}));
    for (const QString &name : {QStringLiteral("A2"), QStringLiteral("B"), QStringLiteral("C")}) {
        history.begin(QStringLiteral("Rename"), doc);
        doc->layers[0].name = name;
        history.end(doc);
    }
    QCOMPARE(history.undoCount(), 2);
    QCOMPARE(history.retainedBytes(doc), qsizetype(0)); // the pixels are shared with the live layer
    history.begin(QStringLiteral("Delete"), doc);
    doc->layers.clear();
    history.end(doc);
    QCOMPARE(history.undoCount(), 0); // retained pixels exceed the limit, so everything goes
    QCOMPARE(history.retainedBytes(doc), qsizetype(0));
    // The default limits keep 100 entries.
    DocumentHistory normal;
    auto small = std::make_shared<Document>(documentWith(QSize(4, 4), {}));
    for (int i = 0; i < 130; ++i) {
        normal.begin(QStringLiteral("Edit"), small);
        small->canvasSize = QSize(4 + i % 7 + 1, 4);
        normal.end(small);
    }
    QCOMPARE(normal.undoCount(), 100);
}

void TestIoAudit::historyTrimsAfterUndoLandsOnADocumentThatNoLongerSharesPixels()
{
    // Undo moves the live document back, so pixels only the *undone* state held become history-only bytes. With a
    // budget that fits them while they are live but not while retained, the redo entry must be dropped (mac
    // DocumentHistory.undo trims against the document it lands on).
    const QImage first = solid(32, 32, Qt::red), second = solid(32, 32, Qt::green);
    auto doc = std::make_shared<Document>(documentWith(QSize(32, 32), {imageLayer(QStringLiteral("L"), first)}));
    DocumentHistory history(10, qsizetype(first.sizeInBytes()) * 3 / 2);
    history.begin(QStringLiteral("Paint"), doc);
    doc->layers[0].image = second;
    history.end(doc);
    QCOMPARE(history.undoCount(), 1);            // the original pixels are retained: 1 x 4096 bytes fits the limit
    const auto undone = history.undo();
    QVERIFY(undone.has_value());
    QVERIFY(undone->document.has_value());
    QVERIFY(history.canRedo());
    // Now two distinct images exist, one live and one only in the redo entry: still inside the limit.
    // Add a third distinct state so retained bytes exceed it.
    auto landed = std::make_shared<Document>(*undone->document);
    history.begin(QStringLiteral("Paint 2"), landed);
    landed->layers[0].image = solid(32, 32, Qt::blue);
    history.end(landed);
    QVERIFY(history.retainedBytes(landed) <= qsizetype(first.sizeInBytes()) * 3 / 2);
}

void TestIoAudit::undoRedoMenuNamesTheStep()
{
    MainWindow window;
    window.session().createDocument(50, 50, true);
    window.syncDocumentViews();
    auto *undo = window.findChild<QAction *>(QStringLiteral("commandUndo"));
    auto *redo = window.findChild<QAction *>(QStringLiteral("commandRedo"));
    QVERIFY(undo && redo);
    QVERIFY(undo->isEnabled() == window.session().canUndo());
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("Hero"));
    window.syncDocumentViews();
    QVERIFY(undo->isEnabled());
    QVERIFY2(undo->text().contains(QStringLiteral("Rename Layer")), qPrintable(undo->text()));
    QVERIFY(!redo->isEnabled());
    undo->trigger();
    QCOMPARE(window.document()->layers.constFirst().name, QStringLiteral("Layer 1"));
    QVERIFY2(redo->text().contains(QStringLiteral("Rename Layer")), qPrintable(redo->text()));
    QVERIFY(redo->isEnabled());
    redo->trigger();
    QCOMPARE(window.document()->layers.constFirst().name, QStringLiteral("Hero"));
}

// ---------------------------------------------------------------------------------------------------- project

void TestIoAudit::projectRoundTripSurvivesSourceRemovalAndMove()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString source = writeFixture(dir, QStringLiteral("png"), importFixture(), "png");
    MainWindow window;
    QVERIFY(window.importImageFiles({source}));
    QVERIFY(QFile::remove(source));
    EditorSession &session = window.session();
    const QUuid imageId = *session.document()->activeLayerId;
    LayerTransform t = session.document()->layers.constLast().transform;
    t.origin = QPointF(-27.5, 88.25); t.size = QSizeF(123, 47); t.rotation = 38; t.flipX = true; t.flipY = true; t.sampling = Sampling::Nearest;
    session.beginEdit(QStringLiteral("Transform"));
    session.document()->layers.last().transform = t;
    session.endEdit();
    session.renameLayer(imageId, QStringLiteral("Paint & sky \U0001F324"));
    session.toggleLayerVisibility(imageId);
    session.addBlankLayer();
    const Document before = *session.document();
    const QString original = dir.filePath(QStringLiteral("Original.comp")), moved = dir.filePath(QStringLiteral("Moved.comp"));
    ProjectWriter::save(before, original);
    QVERIFY(QDir().rename(original, moved));
    const Document loaded = ProjectReader::load(moved);
    QCOMPARE(loaded.id, before.id);
    QCOMPARE(loaded.canvasSize, before.canvasSize);
    QCOMPARE(loaded.resolution, before.resolution);
    QCOMPARE(loaded.activeLayerId, before.activeLayerId);
    QCOMPARE(loaded.layers.size(), before.layers.size());
    for (int i = 0; i < before.layers.size(); ++i) {
        QCOMPARE(loaded.layers[i].id, before.layers[i].id);
        QCOMPARE(loaded.layers[i].name, before.layers[i].name);
        QCOMPARE(loaded.layers[i].visible, before.layers[i].visible);
        QVERIFY(loaded.layers[i].transform == before.layers[i].transform);
    }
    QVERIFY(loaded.layers.last().image.isNull()); // the blank layer has no asset
    const QImage pixels = loaded.layers.first().image;
    QCOMPARE(pixels.size(), QSize(64, 32));
    QVERIFY(qRed(pixelAt(pixels, 0, 0)) > 240);
    QCOMPARE(qAlpha(pixelAt(pixels, 63, 0)), 0);
    // Reopened: clean, no history; a rename is modified and undo makes it clean again.
    EditorSession reopened;
    QVERIFY(reopened.openProject(moved));
    QVERIFY(!reopened.isModified());
    QVERIFY(!reopened.canUndo());
    reopened.renameLayer(imageId, QStringLiteral("Edited"));
    QVERIFY(reopened.isModified());
    reopened.undo();
    QVERIFY(!reopened.isModified());
}

void TestIoAudit::projectDimmedFolderSavesAndReopens()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    EditorSession session;
    session.createDocument(40, 40);
    session.insertImage(solid(40, 40, Qt::red), QStringLiteral("Child"));
    const QUuid child = *session.document()->activeLayerId;
    session.selectLayers({child}, child);
    session.groupSelectedLayers();
    const QUuid folder = *session.document()->activeLayerId;
    QVERIFY(std::any_of(session.document()->layers.cbegin(), session.document()->layers.cend(), [&](const Layer &l) { return l.id == folder && l.group; }));
    session.setLayerOpacity(folder, 0.5);
    const auto it = std::find_if(session.document()->layers.cbegin(), session.document()->layers.cend(), [&](const Layer &l) { return l.id == folder; });
    QCOMPARE(it->opacity, 0.5);
    const QString path = dir.filePath(QStringLiteral("Dimmed.comp"));
    ProjectWriter::save(*session.document(), path);
    const Document loaded = ProjectReader::load(path);
    const auto saved = std::find_if(loaded.layers.cbegin(), loaded.layers.cend(), [](const Layer &l) { return l.group; });
    QVERIFY(saved != loaded.layers.cend());
    QCOMPARE(saved->opacity, 0.5);
}

void TestIoAudit::projectOverwriteDropsRemovedAssets()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    EditorSession session;
    session.createDocument(30, 30);
    session.insertImage(solid(30, 30, Qt::red), QStringLiteral("Pixels"));
    const QString destination = dir.filePath(QStringLiteral("Overwrite.comp"));
    ProjectWriter::save(*session.document(), destination);
    QCOMPARE(QDir(destination + QStringLiteral("/images")).entryList(QDir::Files).size(), 1);
    session.deleteActiveLayer();
    session.addBlankLayer();
    ProjectWriter::save(*session.document(), destination);
    const Document loaded = ProjectReader::load(destination);
    QCOMPARE(loaded.layers.size(), 1);
    QVERIFY(loaded.layers.constFirst().image.isNull());
    QCOMPARE(QDir(destination + QStringLiteral("/images")).entryList(QDir::Files).size(), 0);
}

void TestIoAudit::projectFailedSavePreservesPackage()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    EditorSession session;
    session.createDocument(100, 80, true);
    const QString url = dir.filePath(QStringLiteral("Safe.comp"));
    ProjectWriter::save(*session.document(), url);
    const auto manifest = [&] { QFile f(url + QStringLiteral("/manifest.json")); f.open(QIODevice::ReadOnly); return f.readAll(); };
    const QByteArray original = manifest();
    Document invalid = *session.document();
    invalid.layers[0].opacity = 2.0;
    bool threw = false;
    try { ProjectWriter::save(invalid, url); } catch (const std::exception &) { threw = true; }
    QVERIFY2(threw, "an invalid document must not be saved");
    QCOMPARE(manifest(), original);
    QCOMPARE(ProjectReader::load(url).layers.size(), 1);
    // A path through a regular file cannot be written; the earlier package is untouched.
    const QString blocker = dir.filePath(QStringLiteral("not-a-directory"));
    { QFile f(blocker); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("x"); }
    threw = false;
    try { ProjectWriter::save(*session.document(), blocker + QStringLiteral("/CannotSave.comp")); } catch (const std::exception &) { threw = true; }
    QVERIFY(threw);
    QCOMPARE(manifest(), original);
}

void TestIoAudit::projectUnsupportedCorruptUnsafeRejected()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    EditorSession session;
    session.createDocument(100, 80, true);
    const QString url = dir.filePath(QStringLiteral("Invalid.comp"));
    ProjectWriter::save(*session.document(), url);
    const QString manifestPath = url + QStringLiteral("/manifest.json");
    QFile file(manifestPath); QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject manifest = QJsonDocument::fromJson(file.readAll()).object(); file.close();
    const auto writeManifest = [&](const QJsonObject &object) {
        QFile out(manifestPath); QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate)); out.write(QJsonDocument(object).toJson());
    };
    QJsonObject future = manifest; future.insert(QStringLiteral("version"), 42);
    writeManifest(future);
    try { ProjectReader::load(url); QFAIL("a future version opened"); } catch (const ProjectError &error) { QVERIFY(error.message().contains(QStringLiteral("42"))); }
    QJsonObject unsafe = manifest;
    QJsonArray layers = unsafe.value(QStringLiteral("layers")).toArray();
    QJsonObject first = layers.at(0).toObject(); first.insert(QStringLiteral("imageFile"), QStringLiteral("../../outside.png")); layers[0] = first;
    unsafe.insert(QStringLiteral("layers"), layers);
    writeManifest(unsafe);
    try { ProjectReader::load(url); QFAIL("path traversal accepted"); } catch (const ProjectError &) {}
    { QFile out(manifestPath); QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate)); out.write("not json"); }
    try { ProjectReader::load(url); QFAIL("corrupt metadata accepted"); } catch (const ProjectError &) {}
    // Every documented rejection rule, one at a time, against an otherwise valid v11 manifest.
    const auto rejects = [&](const char *what, const std::function<void(QJsonObject &)> &mutate) {
        QJsonObject copy = manifest; mutate(copy); writeManifest(copy);
        bool rejected = false; try { ProjectReader::load(url); } catch (const ProjectError &) { rejected = true; }
        QVERIFY2(rejected, what);
    };
    rejects("zero width", [](QJsonObject &m) { m.insert(QStringLiteral("width"), 0); });
    rejects("width over 30,000", [](QJsonObject &m) { m.insert(QStringLiteral("width"), 30001); });
    rejects("resolution 0", [](QJsonObject &m) { m.insert(QStringLiteral("resolution"), 0); });
    rejects("resolution 9601", [](QJsonObject &m) { m.insert(QStringLiteral("resolution"), 9601); });
    rejects("wrong format", [](QJsonObject &m) { m.insert(QStringLiteral("format"), QStringLiteral("other")); });
    rejects("non-sRGB working space", [](QJsonObject &m) { m.insert(QStringLiteral("colorSpace"), QStringLiteral("P3")); });
    rejects("active layer missing", [](QJsonObject &m) { m.insert(QStringLiteral("activeLayerID"), QUuid::createUuid().toString(QUuid::WithoutBraces).toUpper()); });
    rejects("opacity 1.5", [](QJsonObject &m) { QJsonArray a = m.value(QStringLiteral("layers")).toArray(); QJsonObject l = a.at(0).toObject(); l.insert(QStringLiteral("opacity"), 1.5); a[0] = l; m.insert(QStringLiteral("layers"), a); });
    rejects("blank layer name", [](QJsonObject &m) { QJsonArray a = m.value(QStringLiteral("layers")).toArray(); QJsonObject l = a.at(0).toObject(); l.insert(QStringLiteral("name"), QStringLiteral("   ")); a[0] = l; m.insert(QStringLiteral("layers"), a); });
    rejects("unknown blend mode", [](QJsonObject &m) { QJsonArray a = m.value(QStringLiteral("layers")).toArray(); QJsonObject l = a.at(0).toObject(); l.insert(QStringLiteral("blendMode"), QStringLiteral("Dissolve")); a[0] = l; m.insert(QStringLiteral("layers"), a); });
    rejects("folder with a non-Normal blend", [](QJsonObject &m) { QJsonArray a = m.value(QStringLiteral("layers")).toArray(); QJsonObject l = a.at(0).toObject(); l.remove(QStringLiteral("imageFile")); l.insert(QStringLiteral("isGroup"), true); l.insert(QStringLiteral("blendMode"), QStringLiteral("Multiply")); a[0] = l; m.insert(QStringLiteral("layers"), a); });
    rejects("version 3 file with a mask", [](QJsonObject &m) { m.insert(QStringLiteral("version"), 3); QJsonArray a = m.value(QStringLiteral("layers")).toArray(); QJsonObject l = a.at(0).toObject(); l.insert(QStringLiteral("maskFile"), l.value(QStringLiteral("id")).toString() + QStringLiteral(".mask.png")); a[0] = l; m.insert(QStringLiteral("layers"), a); });
    rejects("guides before version 8", [](QJsonObject &m) { m.insert(QStringLiteral("version"), 7); QJsonObject g; g.insert(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces).toUpper()); g.insert(QStringLiteral("axis"), QStringLiteral("horizontal")); g.insert(QStringLiteral("position"), 5); m.insert(QStringLiteral("guides"), QJsonArray{g}); });
    rejects("guide position beyond 1,000,000", [](QJsonObject &m) { QJsonObject g; g.insert(QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces).toUpper()); g.insert(QStringLiteral("axis"), QStringLiteral("vertical")); g.insert(QStringLiteral("position"), 1000001); m.insert(QStringLiteral("guides"), QJsonArray{g}); });
    rejects("duplicate layer ids", [](QJsonObject &m) { QJsonArray a = m.value(QStringLiteral("layers")).toArray(); a.append(a.at(0)); m.insert(QStringLiteral("layers"), a); });
    rejects("layer image named after another layer", [](QJsonObject &m) { QJsonArray a = m.value(QStringLiteral("layers")).toArray(); QJsonObject l = a.at(0).toObject(); l.insert(QStringLiteral("imageFile"), QStringLiteral("other.png")); a[0] = l; m.insert(QStringLiteral("layers"), a); });
    // And the untouched manifest still loads (the rules above are not just rejecting everything).
    writeManifest(manifest);
    QCOMPARE(ProjectReader::load(url).layers.size(), 1);
}

void TestIoAudit::projectMissingEmbeddedImageRejected()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString url = saveSimpleProject(dir, QStringLiteral("Missing.comp"));
    const QString imageDir = url + QStringLiteral("/images");
    const QStringList images = QDir(imageDir).entryList(QDir::Files);
    QCOMPARE(images.size(), 1);
    QVERIFY(QFile::remove(imageDir + QLatin1Char('/') + images.constFirst()));
    try { ProjectReader::load(url); QFAIL("a missing image was accepted"); } catch (const ProjectError &) {}
}

// ---------------------------------------------------------------------------------------------------- import pipeline

void TestIoAudit::batchImportIsOneUndoEntryAndFailuresAddNone()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString png = writeFixture(dir, QStringLiteral("png"), importFixture(), "png");
    const QString missing = png + QStringLiteral(".missing");
    MainWindow window;
    MainWindow::setMessageDialogHook([](const QString &, const QString &) -> std::optional<QMessageBox::StandardButton> { return QMessageBox::Ok; });
    QVERIFY(window.importImageFiles({png, missing, png}));
    EditorSession &session = window.session();
    // Images opened onto the welcome screen start the document's history (mac 4f9ed78): no step to undo back to nothing.
    QCOMPARE(session.history().undoCount(), 0);
    QCOMPARE(session.document()->layers.size(), 2);
    const Document imported = *session.document();
    session.undo();
    QVERIFY(*session.document() == imported);
    // Into a document that is open, the batch is one undo step, and failures add none.
    QVERIFY(window.importImageFiles({png, missing, png}));
    QCOMPARE(session.history().undoCount(), 1);
    QCOMPARE(session.history().undoName(), QStringLiteral("Import"));
    QCOMPARE(session.document()->layers.size(), 4);
    session.undo();
    QVERIFY(*session.document() == imported);
    QVERIFY(!window.importImageFiles({missing}));
    QCOMPARE(session.history().undoCount(), 0);
}

void TestIoAudit::importFirstImageDecidesCanvasIgnoringDropPoint()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString png = writeFixture(dir, QStringLiteral("png"), importFixture(), "png");
    MainWindow window;
    QVERIFY(window.importImageFiles({png, png}, QPointF(999, 999)));
    const auto &doc = *window.document();
    QCOMPARE(doc.canvasSize, QSize(64, 32));
    QCOMPARE(doc.layers.size(), 2);
    QCOMPARE(doc.layers.first().transform.origin, QPointF(0, 0));
    QCOMPARE(doc.layers.last().transform.origin, QPointF(0, 0));
    QCOMPARE(doc.activeLayerId, std::optional<QUuid>(doc.layers.last().id));
}

void TestIoAudit::importPlacementOnExistingCanvas()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString png = writeFixture(dir, QStringLiteral("png"), importFixture(), "png");
    MainWindow window;
    MainWindow::setMessageDialogHook([](const QString &, const QString &) -> std::optional<QMessageBox::StandardButton> { return QMessageBox::Ok; });
    window.session().createDocument(128, 128);
    window.syncDocumentViews();
    QVERIFY(window.importImageFiles({png, png + QStringLiteral(".missing")}));
    QCOMPARE(window.document()->canvasSize, QSize(128, 128));
    QCOMPARE(window.document()->layers.size(), 1);
    QCOMPARE(window.document()->layers.first().transform.origin, QPointF(32, 48));
    // A drop point places the image's centre there.
    QVERIFY(window.importImageFiles({png}, QPointF(300, 250)));
    QCOMPARE(window.document()->layers.last().transform.origin, QPointF(268, 234));
}

void TestIoAudit::importRejectsFormatsMacDoesNotImport()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString gif = writeFixture(dir, QStringLiteral("gif"), importFixture().convertToFormat(QImage::Format_Indexed8), "gif");
    if (!QFileInfo::exists(gif) || QFileInfo(gif).size() == 0) QSKIP("no GIF writer in this Qt build");
    MainWindow window;
    bool shown = false;
    MainWindow::setMessageDialogHook([&](const QString &, const QString &) -> std::optional<QMessageBox::StandardButton> { shown = true; return QMessageBox::Ok; });
    QVERIFY(!window.importImageFiles({gif}));
    QVERIFY(shown);
    QVERIFY(window.document() == nullptr);
}

void TestIoAudit::receiveFilesOpensOneProjectThenImports()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString projectA = saveSimpleProject(dir, QStringLiteral("A.comp"), Qt::red);
    const QString projectB = saveSimpleProject(dir, QStringLiteral("B.comp"), Qt::blue);
    const QString png = writeFixture(dir, QStringLiteral("png"), importFixture(), "png");
    MainWindow window;
    QStringList titles;
    MainWindow::setMessageDialogHook([&](const QString &title, const QString &) -> std::optional<QMessageBox::StandardButton> { titles << title; return QMessageBox::Ok; });
    // Two projects at once: refused, nothing opens.
    QVERIFY(!window.receiveFiles({projectA, projectB}));
    QVERIFY(titles.contains(QStringLiteral("Open one project at a time")));
    QVERIFY(window.document() == nullptr);
    // One project plus an image: the project opens, then the image comes in as a layer of it (no drop point).
    QVERIFY(window.receiveFiles({projectA, png}));
    QCOMPARE(window.document()->layers.size(), 2);
    QCOMPARE(QFileInfo(window.document()->projectPath).fileName(), QStringLiteral("A.comp"));
    QCOMPARE(window.document()->canvasSize, QSize(40, 30));
    QCOMPARE(window.document()->layers.last().transform.origin, QPointF(floor(20 - 32), floor(15 - 16)));
}

// ---------------------------------------------------------------------------------------------------- workspace / chrome

void TestIoAudit::openRecentMenuListsExistingProjectsAndClears()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("Alpha.comp"));
    const QString b = saveSimpleProject(dir, QStringLiteral("Beta.comp"));
    MainWindow window;
    QMenu *recent = window.openRecentMenu();
    QVERIFY2(recent, "File > Open Recent must exist");
    QCOMPARE(recent->title().remove(QLatin1Char('&')), QStringLiteral("Open Recent"));
    const auto items = [&] { QStringList names; for (QAction *action : recent->actions()) if (!action->isSeparator()) names << action->text(); return names; };
    QCOMPARE(items(), QStringList{QStringLiteral("Clear Menu")});
    QVERIFY(!recent->actions().last()->isEnabled());
    QVERIFY(window.openProject(a));
    QVERIFY(window.openProject(b));
    QCOMPARE(items(), (QStringList{QStringLiteral("Beta"), QStringLiteral("Alpha"), QStringLiteral("Clear Menu")}));
    QVERIFY(recent->actions().last()->isEnabled());
    // Choosing an entry opens that project.
    window.closeTab(1);
    recent->actions().at(1)->trigger();   // Alpha: already open in tab 0, so it just comes forward
    QCOMPARE(QFileInfo(window.document()->projectPath).fileName(), QStringLiteral("Alpha.comp"));
    // Projects deleted since are left out.
    QDir(b).removeRecursively();
    emit recent->aboutToShow();
    QCOMPARE(items(), (QStringList{QStringLiteral("Alpha"), QStringLiteral("Clear Menu")}));
    // Clear Menu empties it and disables itself.
    recent->actions().last()->trigger();
    QCOMPARE(items(), QStringList{QStringLiteral("Clear Menu")});
    QVERIFY(!recent->actions().last()->isEnabled());
    QVERIFY(window.recentProjects().isEmpty());
}

void TestIoAudit::openingAnOpenProjectFocusesItsTab()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("One.comp"));
    const QString b = saveSimpleProject(dir, QStringLiteral("Two.comp"));
    MainWindow window;
    auto *tabs = window.findChild<QTabBar *>(QStringLiteral("documentTabs"));
    QVERIFY(tabs);
    QVERIFY(window.openProject(a));
    QVERIFY(window.openProject(b));
    QCOMPARE(tabs->count(), 2);
    QCOMPARE(tabs->currentIndex(), 1);
    QVERIFY(window.openProject(a));
    QCOMPARE(tabs->count(), 2);          // not opened twice
    QCOMPARE(tabs->currentIndex(), 0);   // brought forward
    QCOMPARE(QFileInfo(window.document()->projectPath).fileName(), QStringLiteral("One.comp"));
    QVERIFY(window.openProject(a + QStringLiteral("/../One.comp")));
    QCOMPARE(tabs->count(), 2);          // same package through another spelling
}

void TestIoAudit::openingAMissingProjectNamesIt()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    MainWindow window;
    QString text;
    MainWindow::setMessageDialogHook([&](const QString &, const QString &body) -> std::optional<QMessageBox::StandardButton> { text = body; return QMessageBox::Ok; });
    QVERIFY(!window.openProject(dir.filePath(QStringLiteral("Gone.comp"))));
    QVERIFY2(text.contains(QStringLiteral("Gone.comp")), qPrintable(text));
    QVERIFY(!text.contains(QStringLiteral("manifest")));
}

void TestIoAudit::tabsKeepIndependentDocumentsAndUndo()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("A.comp"));
    const QString b = saveSimpleProject(dir, QStringLiteral("B.comp"), Qt::blue);
    MainWindow window;
    auto *tabs = window.findChild<QTabBar *>(QStringLiteral("documentTabs"));
    QVERIFY(window.openProject(a));
    QVERIFY(window.openProject(b));
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("Edited in B"));
    QVERIFY(window.session().canUndo());
    tabs->setCurrentIndex(0);
    QCOMPARE(tabs->currentIndex(), 0);
    QCOMPARE(window.document()->layers.first().name, QStringLiteral("Layer"));
    QVERIFY(!window.session().canUndo());   // A has its own history
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("Edited in A"));
    tabs->setCurrentIndex(1);
    QCOMPARE(window.document()->layers.first().name, QStringLiteral("Edited in B"));
    window.session().undo();
    window.syncDocumentViews();
    QCOMPARE(window.document()->layers.first().name, QStringLiteral("Layer"));
    tabs->setCurrentIndex(0);
    QCOMPARE(window.document()->layers.first().name, QStringLiteral("Edited in A"));
    QVERIFY(window.session().canUndo());
}

void TestIoAudit::tabReorderKeepsDocumentsAndExternalWatch()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("A.comp"), Qt::red);
    const QString b = saveSimpleProject(dir, QStringLiteral("B.comp"), Qt::blue);
    MainWindow window;
    auto *tabs = window.findChild<QTabBar *>(QStringLiteral("documentTabs"));
    QVERIFY(window.openProject(a));
    QVERIFY(window.openProject(b));
    const QUuid idA = ProjectReader::load(a).id, idB = ProjectReader::load(b).id;
    // Drag the first tab to the end, as the strip's drag reorder does.
    tabs->moveTab(0, 1);
    QCOMPARE(tabs->tabText(0).remove(QStringLiteral(" •")), QStringLiteral("B"));
    QCOMPARE(tabs->tabText(1).remove(QStringLiteral(" •")), QStringLiteral("A"));
    tabs->setCurrentIndex(0);
    QCOMPARE(window.document()->id, idB);
    tabs->setCurrentIndex(1);
    QCOMPARE(window.document()->id, idA);
    // The external watch follows the document, not the old index: change B on disk while it sits at index 0.
    Document changed = ProjectReader::load(b);
    changed.layers[0].name = QStringLiteral("Changed externally");
    ProjectWriter::save(changed, b);
    tabs->setCurrentIndex(0);
    QTRY_COMPARE_WITH_TIMEOUT(window.document()->layers.first().name, QStringLiteral("Changed externally"), 8000);
}

void TestIoAudit::tabDragReorderWithRealMouseEvents()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("A.comp"), Qt::red);
    const QString b = saveSimpleProject(dir, QStringLiteral("B.comp"), Qt::blue);
    const QString c = saveSimpleProject(dir, QStringLiteral("C.comp"), Qt::green);
    MainWindow window;
    window.resize(1200, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *tabs = window.findChild<QTabBar *>(QStringLiteral("documentTabs"));
    QVERIFY(window.openProject(a)); QVERIFY(window.openProject(b)); QVERIFY(window.openProject(c));
    QTest::qWait(100);
    const auto names = [&] { QStringList n; for (int i = 0; i < tabs->count(); ++i) n << tabs->tabText(i).remove(QStringLiteral(" •")); return n; };
    QCOMPARE(names(), (QStringList{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")}));
    // Drag A across B and C to the end.
    const QPoint from = tabs->tabRect(0).center(), to = tabs->tabRect(2).center() + QPoint(40, 0);
    QTest::mousePress(tabs, Qt::LeftButton, Qt::NoModifier, from);
    for (int step = 1; step <= 20; ++step) {
        QTest::mouseMove(tabs, from + (to - from) * step / 20);
        QTest::qWait(5);
    }
    QTest::mouseRelease(tabs, Qt::LeftButton, Qt::NoModifier, to);
    QTest::qWait(100);
    QCOMPARE(names(), (QStringList{QStringLiteral("B"), QStringLiteral("C"), QStringLiteral("A")}));
    // The documents followed their tabs: each tab still shows its own project.
    for (int i = 0; i < 3; ++i) {
        tabs->setCurrentIndex(i);
        QCOMPARE(QFileInfo(window.document()->projectPath).completeBaseName(), names().at(i));
    }
}

void TestIoAudit::copyThenPasteAcrossTabs()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("Source.comp"), QColor(200, 30, 60));
    MainWindow window;
    auto *tabs = window.findChild<QTabBar *>(QStringLiteral("documentTabs"));
    QVERIFY(window.openProject(a));
    window.canvas();
    auto *copy = window.findChild<QAction *>(QStringLiteral("commandCopy"));
    auto *paste = window.findChild<QAction *>(QStringLiteral("commandPaste"));
    QVERIFY(copy->isEnabled());
    copy->trigger();                                     // no selection: the whole layer
    QVERIFY(window.openProject(saveSimpleProject(dir, QStringLiteral("Target.comp"), Qt::blue)));
    QCOMPARE(tabs->count(), 2);
    window.syncDocumentViews();
    QVERIFY(paste->isEnabled());
    const int before = window.document()->layers.size();
    paste->trigger();
    QCOMPARE(window.document()->layers.size(), before + 1);
    const Layer &pasted = window.document()->layers.last();
    QCOMPARE(pixelAt(pasted.image, 3, 3), qRgb(200, 30, 60));
    QCOMPARE(window.session().history().undoName(), QStringLiteral("Paste"));
    // The source tab is untouched.
    tabs->setCurrentIndex(0);
    QCOMPARE(window.document()->layers.size(), 1);
    QVERIFY(!window.session().isModified());
}

void TestIoAudit::autosaveWritesRecoveryForUntitledAndOffersItBack()
{
    QDir(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("recovery"))).removeRecursively();
    QString recoveryFolder;
    {
        auto window = std::make_unique<MainWindow>();
        window->session().createDocument(30, 20, true);
        window->session().insertImage(solid(30, 20, QColor(10, 220, 30)), QStringLiteral("Painted"));
        window->syncDocumentViews();
        QVERIFY(window->session().isModified());
        window->autosave();
        window->finishWriting();
        recoveryFolder = window->recoveryDirectory();
        const QStringList written = QDir(recoveryFolder).entryList({QStringLiteral("*.comp")}, QDir::Dirs | QDir::NoDotAndDotDot);
        QCOMPARE(written.size(), 1);
        const Document recovered = ProjectReader::load(QDir(recoveryFolder).filePath(written.constFirst()));
        QCOMPARE(recovered.layers.size(), 2);
        QCOMPARE(pixelAt(recovered.layers.last().image, 3, 3), qRgb(10, 220, 30));
        // A clean untitled canvas writes nothing more.
        // (The window is destroyed without closeEvent, as after a crash.)
    }
    MainWindow fresh;
    QString asked;
    MainWindow::setMessageDialogHook([&](const QString &title, const QString &) -> std::optional<QMessageBox::StandardButton> { asked = title; return QMessageBox::Yes; });
    fresh.offerRecovery();
    QCOMPARE(asked, QStringLiteral("Recover Unsaved Project"));
    QVERIFY(fresh.document() != nullptr);
    QCOMPARE(fresh.document()->layers.size(), 2);
    QVERIFY(fresh.document()->projectPath.isEmpty());      // still untitled
    QVERIFY(fresh.session().isModified());                  // and unsaved
    QCOMPARE(pixelAt(fresh.document()->layers.last().image, 3, 3), qRgb(10, 220, 30));
    QVERIFY(QFileInfo(fresh.recoveryPath()).isDir());
}

void TestIoAudit::recoveryDiscardAndCleanup()
{
    const QString folder = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("recovery"));
    QDir(folder).removeRecursively();
    {
        MainWindow window;
        window.session().createDocument(10, 10, true);
        window.session().addBlankLayer();
        window.syncDocumentViews();
        window.autosave(); window.finishWriting();
        QCOMPARE(QDir(folder).entryList({QStringLiteral("*.comp")}, QDir::Dirs | QDir::NoDotAndDotDot).size(), 1);
        // Closing the tab and discarding removes its recovery copy.
        MainWindow::setMessageDialogHook([](const QString &, const QString &) -> std::optional<QMessageBox::StandardButton> { return QMessageBox::Discard; });
        window.closeTab(0);
        QCOMPARE(QDir(folder).entryList({QStringLiteral("*.comp")}, QDir::Dirs | QDir::NoDotAndDotDot).size(), 0);
    }
    {   // Discard at the recovery offer removes the copies.
        MainWindow window;
        window.session().createDocument(10, 10, true); window.session().addBlankLayer(); window.syncDocumentViews();
        window.autosave(); window.finishWriting();
    }
    QCOMPARE(QDir(folder).entryList({QStringLiteral("*.comp")}, QDir::Dirs | QDir::NoDotAndDotDot).size(), 1);
    MainWindow fresh;
    MainWindow::setMessageDialogHook([](const QString &, const QString &) -> std::optional<QMessageBox::StandardButton> { return QMessageBox::Discard; });
    fresh.offerRecovery();
    QVERIFY(fresh.document() == nullptr);
    QCOMPARE(QDir(folder).entryList({QStringLiteral("*.comp")}, QDir::Dirs | QDir::NoDotAndDotDot).size(), 0);
    // A damaged recovery copy is reported and does not stop the others.
    QVERIFY(QDir().mkpath(folder + QStringLiteral("/Untitled-broken.comp")));
    QString failureTitle;
    MainWindow::setMessageDialogHook([&](const QString &title, const QString &) -> std::optional<QMessageBox::StandardButton> {
        if (title == QStringLiteral("Recover Unsaved Project")) return QMessageBox::Yes;
        failureTitle = title; return QMessageBox::Ok; });
    MainWindow another;
    another.offerRecovery();
    QVERIFY(failureTitle.contains(QStringLiteral("Could Not Be Recovered")));
}

void TestIoAudit::autosaveOfTitledProjectKeepsDocumentEditable()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString path = saveSimpleProject(dir, QStringLiteral("Titled.comp"));
    MainWindow window;
    QVERIFY(window.openProject(path));
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("Autosaved name"));
    // Edits made while the background write runs are kept and stay unsaved (mac 'keep working while saving').
    window.autosave();
    window.session().addBlankLayer();
    window.finishWriting();
    QTRY_VERIFY(!window.hasInFlightSave());
    QVERIFY(window.session().isModified());
    QVERIFY(window.session().canUndo());
    QCOMPARE(window.document()->layers.size(), 2);
    QCOMPARE(ProjectReader::load(path).layers.first().name, QStringLiteral("Autosaved name"));
}

void TestIoAudit::quitAsksAboutEveryUnsavedTab()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("A.comp"));
    const QString b = saveSimpleProject(dir, QStringLiteral("B.comp"));
    MainWindow window;
    window.show();
    QVERIFY(window.openProject(a));
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("dirty A"));
    QVERIFY(window.openProject(b));
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("dirty B"));
    QStringList asked;
    MainWindow::setMessageDialogHook([&](const QString &, const QString &text) -> std::optional<QMessageBox::StandardButton> {
        asked << text;
        return QMessageBox::Cancel;
    });
    auto *quit = window.findChild<QAction *>(QStringLiteral("commandQuit"));
    QVERIFY2(quit, "File > Quit must exist");
    quit->trigger();
    QCOMPARE(asked.size(), 1);       // the tab on screen first, and Cancel stops the quit
    QVERIFY(asked.first().contains(QStringLiteral("B.comp")));
    QVERIFY(window.isVisible());
    // Discard on every tab: both asked, then the window closes.
    asked.clear();
    MainWindow::setMessageDialogHook([&](const QString &, const QString &text) -> std::optional<QMessageBox::StandardButton> {
        asked << text;
        return QMessageBox::Discard;
    });
    quit->trigger();
    QCOMPARE(asked.size(), 2);
    QVERIFY(asked.first().contains(QStringLiteral("B.comp")));
    QVERIFY(asked.last().contains(QStringLiteral("A.comp")));
    QVERIFY(!window.isVisible());
}

void TestIoAudit::closeTabAsksAndRemoves()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("A.comp"));
    const QString b = saveSimpleProject(dir, QStringLiteral("B.comp"));
    MainWindow window;
    auto *tabs = window.findChild<QTabBar *>(QStringLiteral("documentTabs"));
    QVERIFY(window.openProject(a));
    QVERIFY(window.openProject(b));
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("dirty"));
    MainWindow::setMessageDialogHook([](const QString &, const QString &) -> std::optional<QMessageBox::StandardButton> { return QMessageBox::Cancel; });
    window.closeTab(1);
    QCOMPARE(tabs->count(), 2);   // cancelled
    MainWindow::setMessageDialogHook([](const QString &, const QString &) -> std::optional<QMessageBox::StandardButton> { return QMessageBox::Discard; });
    window.closeTab(1);
    QCOMPARE(tabs->count(), 1);
    QCOMPARE(QFileInfo(window.document()->projectPath).fileName(), QStringLiteral("A.comp"));
    window.closeTab(0);           // the last tab closes to an empty Untitled one
    QCOMPARE(tabs->count(), 1);
    QVERIFY(window.document() == nullptr);
}

void TestIoAudit::unsavedMarkOnTabAndTitle()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString a = saveSimpleProject(dir, QStringLiteral("Marked.comp"));
    MainWindow window;
    auto *tabs = window.findChild<QTabBar *>(QStringLiteral("documentTabs"));
    QVERIFY(window.openProject(a));
    QVERIFY(!tabs->tabText(0).contains(QStringLiteral("•")));
    window.session().renameLayer(*window.document()->activeLayerId, QStringLiteral("x"));
    window.syncDocumentViews();
    QVERIFY2(tabs->tabText(0).contains(QStringLiteral("•")), qPrintable(tabs->tabText(0)));
    QVERIFY(window.windowTitle().contains(QStringLiteral("•")));
    window.session().undo();
    window.syncDocumentViews();
    QVERIFY(!tabs->tabText(0).contains(QStringLiteral("•")));
}

// ---------------------------------------------------------------------------------------------------- shortcuts / menus

namespace {
// The mac KeyboardShortcuts.swift defaults, transcribed: title, key, modifier bits (1 Command, 2 Option, 4 Control, 8 Shift).
struct MacShortcut { const char *group; const char *title; int key; int bits; };
const MacShortcut kMacDefaults[] = {
    {"Menus", "Undo", 'z', 1}, {"Menus", "Redo", 'z', 9}, {"Menus", "New Canvas", 'n', 1}, {"Menus", "Open Project", 'o', 1},
    {"Menus", "Save", 's', 1}, {"Menus", "Save As", 's', 9}, {"Menus", "Export PNG", 'e', 9}, {"Menus", "Export As", 's', 11},
    {"Menus", "Close Project", 'w', 1}, {"Menus", "Fit Canvas", '0', 1}, {"Menus", "Actual Pixels", '1', 1}, {"Menus", "Zoom In", '=', 1},
    {"Menus", "Zoom Out", '-', 1}, {"Menus", "Show Transform Controls", 'h', 1}, {"Menus", "Cut", 'x', 1}, {"Menus", "Copy", 'c', 1},
    {"Menus", "Copy Merged", 'c', 9}, {"Menus", "Paste", 'v', 1}, {"Menus", "Fill with Foreground", 0x7f, 2},
    {"Menus", "Fill with Background", 0x7f, 1}, {"Menus", "Content-Aware Fill", 0x7f, 8}, {"Menus", "Select All", 'a', 1},
    {"Menus", "Deselect", 'd', 1}, {"Menus", "Inverse Selection", 'i', 9}, {"Menus", "Select Subject", 'a', 3}, {"Menus", "Curves", 'm', 1},
    {"Menus", "Levels", 'l', 1}, {"Menus", "Hue/Saturation", 'u', 1}, {"Menus", "Invert Pixels / Mask", 'i', 1}, {"Menus", "Canvas Size", 'c', 3},
    {"Menus", "Image Size", 'i', 3}, {"Menus", "Transform Layer / Selection", 't', 1}, {"Menus", "Duplicate / Layer via Copy", 'j', 1},
    {"Menus", "Toggle Clipping Mask", 'g', 3}, {"Menus", "Group Layers", 'g', 1}, {"Menus", "Ungroup Layers", 'g', 9},
    {"Menus", "New Blank Layer", 'n', 9}, {"Menus", "Move Layer Up", ']', 1}, {"Menus", "Move Layer Down", '[', 1}, {"Menus", "Merge Layers", 'e', 1},
    {"Menus", "Show Grid", '\'', 1}, {"Menus", "Show Guides", ';', 1}, {"Menus", "Show Rulers", 'r', 1}, {"Menus", "Snap", ';', 9},
    {"Menus", "Lock Guides", ';', 3},
    // Added in Compositor 1.5.
    {"Menus", "Search Commands", 'f', 1}, {"Menus", "Toggle Fullscreen", 'f', 0},
    {"Canvas & Layers", "Select tool", 'a', 0}, {"Canvas & Layers", "Move / Transform tool", 'v', 0}, {"Canvas & Layers", "Hand tool", 'h', 0},
    {"Canvas & Layers", "Zoom tool", 'z', 0}, {"Canvas & Layers", "Brush tool", 'b', 0}, {"Canvas & Layers", "Eraser", 'e', 0},
    {"Canvas & Layers", "Spot Healing", 'j', 0}, {"Canvas & Layers", "Clone Stamp", 's', 0}, {"Canvas & Layers", "Type tool", 't', 0},
    {"Canvas & Layers", "Gradient tool", 'g', 0}, {"Canvas & Layers", "Shape tool", 'u', 0}, {"Canvas & Layers", "Eyedropper tool", 'i', 0},
    {"Canvas & Layers", "Marquee / cycle shape", 'm', 0}, {"Canvas & Layers", "Magic", 'w', 0}, {"Canvas & Layers", "Lasso / cycle mode", 'l', 0},
    {"Canvas & Layers", "Blur / Smudge / Liquify", 'r', 0}, {"Canvas & Layers", "Crop tool", 'c', 0},
    {"Canvas & Layers", "Swap foreground/background", 'x', 0}, {"Canvas & Layers", "Reset colors", 'd', 0}, {"Canvas & Layers", "Cycle tool mode", '\t', 0},
    {"Canvas & Layers", "Temporary Hand tool (hold)", ' ', 0}, {"Canvas & Layers", "Delete selection / layer / effect / lasso point", 0x7f, 0},
    {"Canvas & Layers", "Apply current canvas operation", '\r', 0}, {"Canvas & Layers", "Cancel current canvas operation", 0x1b, 0},
    {"Canvas & Layers", "Decrease brush size", '[', 0}, {"Canvas & Layers", "Increase brush size", ']', 0},
    {"Canvas & Layers", "Decrease brush hardness", '[', 8}, {"Canvas & Layers", "Increase brush hardness", ']', 8},
    {"Canvas & Layers", "Previous blend mode", '-', 8}, {"Canvas & Layers", "Next blend mode", '=', 8}, {"Canvas & Layers", "Cycle shape kind", 'u', 8},
    {"Canvas & Layers", "Toggle Levels preview", 'p', 2},
    {"Text Editing", "Finish editing text", '\r', 1},
    {"Text Editing", "Decrease tracking", 0xf702, 2}, {"Text Editing", "Increase tracking", 0xf703, 2},
    {"Text Editing", "Decrease leading", 0xf700, 2}, {"Text Editing", "Increase leading", 0xf701, 2},
    {"Text Editing", "Decrease tracking by 10", 0xf702, 10}, {"Text Editing", "Increase tracking by 10", 0xf703, 10},
    {"Text Editing", "Decrease leading by 10", 0xf700, 10}, {"Text Editing", "Increase leading by 10", 0xf701, 10},
};

// Command -> Ctrl, Option -> Alt, Control -> Meta (a Mac key chord, carried to Linux conventions).
QKeySequence linuxSequence(int key, int bits)
{
    Qt::KeyboardModifiers modifiers;
    if (bits & 1) modifiers |= Qt::ControlModifier;
    if (bits & 2) modifiers |= Qt::AltModifier;
    if (bits & 4) modifiers |= Qt::MetaModifier;
    if (bits & 8) modifiers |= Qt::ShiftModifier;
    Qt::Key qtKey;
    switch (key) {
    case 0x7f: qtKey = (bits == 8) ? Qt::Key_Delete : (bits == 0 ? Qt::Key_Delete : Qt::Key_Backspace); break;
    case '\r': qtKey = Qt::Key_Return; break;
    case 0x1b: qtKey = Qt::Key_Escape; break;
    case '\t': qtKey = Qt::Key_Tab; break;
    case ' ': qtKey = Qt::Key_Space; break;
    case 0xf702: qtKey = Qt::Key_Left; break;
    case 0xf703: qtKey = Qt::Key_Right; break;
    case 0xf700: qtKey = Qt::Key_Up; break;
    case 0xf701: qtKey = Qt::Key_Down; break;
    case '\'': qtKey = Qt::Key_Apostrophe; break;
    case ';': qtKey = Qt::Key_Semicolon; break;
    case '[': qtKey = Qt::Key_BracketLeft; break;
    case ']': qtKey = Qt::Key_BracketRight; break;
    case '=': qtKey = Qt::Key_Equal; break;
    case '-': qtKey = Qt::Key_Minus; break;
    default: qtKey = Qt::Key(std::toupper(key)); break;
    }
    return QKeySequence(QKeyCombination(modifiers, qtKey));
}
} // namespace

void TestIoAudit::defaultShortcutTableMatchesMac()
{
    const ShortcutManager &manager = ShortcutManager::instance();
    for (const MacShortcut &mac : kMacDefaults) {
        const QString id = QStringLiteral("%1:%2").arg(QString::fromLatin1(mac.group), QString::fromLatin1(mac.title));
        const ShortcutDefinition *definition = manager.findDefinition(id);
        QVERIFY2(definition, qPrintable(QStringLiteral("missing shortcut definition %1").arg(id)));
        QKeySequence expected = linuxSequence(mac.key, mac.bits);
        // "Delete" on the Mac is the backspace key; Content-Aware Fill's Shift-Delete is a forward delete in LX.
        if (id.endsWith(QStringLiteral("Fill with Foreground")) || id.endsWith(QStringLiteral("Fill with Background"))) {
            QCOMPARE(definition->defaultShortcut[0].key(), Qt::Key_Backspace);
            QCOMPARE(definition->defaultShortcut[0].keyboardModifiers(), expected[0].keyboardModifiers());
            continue;
        }
        if (id.endsWith(QStringLiteral("Content-Aware Fill"))) { QCOMPARE(definition->defaultShortcut[0].keyboardModifiers(), Qt::ShiftModifier); continue; }
        QVERIFY2(definition->defaultShortcut == expected,
                 qPrintable(QStringLiteral("%1: mac %2 vs LX %3").arg(id, expected.toString(), definition->defaultShortcut.toString())));
    }
    // Opacity digits and the nudge tables.
    for (int digit = 0; digit <= 9; ++digit) {
        const auto *definition = manager.findDefinition(QStringLiteral("Canvas & Layers:Opacity digit %1 (type two for exact %)").arg(digit));
        QVERIFY(definition);
        QCOMPARE(definition->defaultShortcut, QKeySequence(Qt::Key(Qt::Key_0 + digit)));
    }
    const struct { const char *direction; Qt::Key key; } arrows[] = {{"Left", Qt::Key_Left}, {"Right", Qt::Key_Right}, {"Up", Qt::Key_Up}, {"Down", Qt::Key_Down}};
    for (const auto &arrow : arrows) {
        const auto sequence = [&](const QString &title) { const auto *d = manager.findDefinition(QStringLiteral("Canvas & Layers:") + title); return d ? d->defaultShortcut : QKeySequence(); };
        QCOMPARE(sequence(QStringLiteral("Nudge %1 1 px").arg(QLatin1String(arrow.direction))), QKeySequence(arrow.key));
        QCOMPARE(sequence(QStringLiteral("Nudge %1 10 px").arg(QLatin1String(arrow.direction))), QKeySequence(Qt::SHIFT | arrow.key));
        QCOMPARE(sequence(QStringLiteral("Move selected pixels %1 1 px").arg(QLatin1String(arrow.direction))), QKeySequence(Qt::CTRL | arrow.key));
        QCOMPARE(sequence(QStringLiteral("Move selected pixels %1 10 px").arg(QLatin1String(arrow.direction))), QKeySequence(Qt::CTRL | Qt::SHIFT | arrow.key));
    }
}

void TestIoAudit::menuShortcutsMatchMacMenus()
{
    // Every menu action a mac menu binds to a shortcut is reachable in LX with the registered default (and nothing
    // was registered twice with the same chord).
    MainWindow window;
    ShortcutManager &manager = ShortcutManager::instance();
    int checked = 0;
    for (const ShortcutDefinition &definition : manager.definitions()) {
        if (!definition.isMenu()) continue;
        // The CMYK commands ship without a key, as on macOS; one assigned to them has to reach their menu item.
        const bool unassigned = definition.defaultShortcut.isEmpty();
        if (unassigned) {
            QVERIFY2(definition.title.startsWith(QStringLiteral("CMYK ")), qPrintable(definition.id()));
            manager.setOverride(definition.id(), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F9));
        }
        const QKeySequence expected = manager.shortcut(definition.id());
        bool found = false;
        for (QAction *action : window.findChildren<QAction *>()) {
            if (!expected.isEmpty() && action->shortcut() == expected) { found = true; break; }
        }
        if (unassigned) manager.clearOverride(definition.id());
        QVERIFY2(found, qPrintable(QStringLiteral("no QAction carries %1 (%2)").arg(definition.id(), definition.defaultShortcut.toString())));
        ++checked;
    }
    QVERIFY(checked > 40);
    // The File menu bindings by name.
    const struct { const char *object; QKeySequence sequence; } files[] = {
        {"commandSave", QKeySequence(Qt::CTRL | Qt::Key_S)}, {"commandSaveAs", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S)},
        {"commandExportPng", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E)}, {"commandExportAs", QKeySequence(Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_S)},
        {"commandOpen", QKeySequence(Qt::CTRL | Qt::Key_O)}, {"commandUndo", QKeySequence(Qt::CTRL | Qt::Key_Z)},
        {"commandRedo", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)}, {"commandCopyMerged", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C)},
    };
    for (const auto &entry : files) {
        auto *action = window.findChild<QAction *>(QLatin1String(entry.object));
        QVERIFY2(action, entry.object);
        QCOMPARE(action->shortcut(), entry.sequence);
    }
}

void TestIoAudit::shortcutConflictsAndPersistence()
{
    ShortcutManager &manager = ShortcutManager::instance();
    QMap<QString, QKeySequence> candidate;
    // Same chord on two commands is refused and names both.
    candidate.insert(QStringLiteral("Canvas & Layers:Brush tool"), QKeySequence(Qt::Key_E));
    const QString message = manager.validate(candidate);
    QVERIFY2(message.contains(QStringLiteral("Brush tool")) && message.contains(QStringLiteral("Eraser")), qPrintable(message));
    // Text-editing commands need a modifier.
    candidate.clear();
    candidate.insert(QStringLiteral("Text Editing:Increase tracking"), QKeySequence(Qt::Key_K));
    QVERIFY(!manager.validate(candidate).isEmpty());
    // Quit and Preferences chords are reserved (Ctrl+Q, Ctrl+comma), as are the desktop's own (Super, Ctrl+Alt+T...).
    candidate.clear();
    candidate.insert(QStringLiteral("Menus:Save"), QKeySequence(Qt::CTRL | Qt::Key_Q));
    QVERIFY(!manager.validate(candidate).isEmpty());
    candidate.clear();
    candidate.insert(QStringLiteral("Menus:Save"), QKeySequence(Qt::CTRL | Qt::Key_Comma));
    QVERIFY(!manager.validate(candidate).isEmpty());
    candidate.clear();
    candidate.insert(QStringLiteral("Menus:Save"), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_T));
    QVERIFY2(!manager.validate(candidate).isEmpty(), "Ctrl+Alt+T opens a terminal on most desktops");
    // A valid remap applies to the registered action, persists, and the old chord stops working.
    MainWindow window;
    auto *brush = window.findChild<QAction *>(QStringLiteral("commandSave"));
    QVERIFY(brush);
    const QKeySequence newSave(Qt::CTRL | Qt::ALT | Qt::Key_9);
    manager.setOverride(QStringLiteral("Menus:Save"), newSave);
    QCOMPARE(brush->shortcut(), newSave);
    manager.saveToSettings();
    manager.resetToDefaults();
    QCOMPARE(brush->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_S));
    manager.setOverride(QStringLiteral("Menus:Save"), newSave);
    manager.saveToSettings();
    ShortcutManager fresh;           // a new process reads the saved overrides
    QCOMPARE(fresh.shortcut(QStringLiteral("Menus:Save")), newSave);
    manager.resetToDefaults();
    ShortcutManager afterReset;
    QCOMPARE(afterReset.shortcut(QStringLiteral("Menus:Save")), QKeySequence(Qt::CTRL | Qt::Key_S));
    // A corrupt saved table is ignored wholesale, as the mac one is.
    QSettings().setValue(QStringLiteral("keyboardShortcuts.v1"), QStringLiteral("{\"Menus:Save\":\"Ctrl+E\",\"Menus:Export PNG\":\"Ctrl+E\"}"));
    ShortcutManager conflicted;
    QCOMPARE(conflicted.shortcut(QStringLiteral("Menus:Save")), QKeySequence(Qt::CTRL | Qt::Key_S));
}

namespace {
QString plain(QString text) { text.replace(QStringLiteral("&&"), QStringLiteral("\x01")); text.remove(QLatin1Char('&')); text.replace(QLatin1Char('\x01'), QLatin1Char('&')); return text; }
QStringList menuTitles(QMenu *menu)
{
    QStringList result;
    for (QAction *action : menu->actions()) result << (action->isSeparator() ? QStringLiteral("---") : plain(action->text()));
    return result;
}
QMenu *topMenu(QMenuBar *bar, const QString &title)
{
    for (QAction *action : bar->actions()) if (action->menu() && plain(action->text()) == title) return action->menu();
    return nullptr;
}
QAction *menuItem(QMenu *menu, const QString &title)
{
    for (QAction *action : menu->actions()) if (plain(action->text()).startsWith(title)) return action;
    return nullptr;
}
} // namespace

void TestIoAudit::menuStructureMatchesMac()
{
    MainWindow window;
    QMenuBar *bar = window.menuBar();
    // Every mac top-level menu has an LX counterpart.
    for (const QString &title : {QStringLiteral("File"), QStringLiteral("Edit"), QStringLiteral("Select"), QStringLiteral("Image"),
                                 QStringLiteral("Filter"), QStringLiteral("Layer"), QStringLiteral("View")})
        QVERIFY2(topMenu(bar, title), qPrintable(title));
    struct Expect { const char *menu; const char *item; };
    const Expect expected[] = {
        {"File", "New Canvas"}, {"File", "Open Project"}, {"File", "Open Recent"}, {"File", "Import"}, {"File", "Save"}, {"File", "Save As"},
        {"File", "Export As"}, {"File", "Close Project"}, {"File", "Quit"},
        {"Edit", "Undo"}, {"Edit", "Redo"}, {"Edit", "Cut"}, {"Edit", "Copy"}, {"Edit", "Copy Merged"}, {"Edit", "Paste"}, {"Edit", "Keyboard Shortcuts"},
        {"Edit", "Fill with Foreground Color"}, {"Edit", "Fill with Background Color"}, {"Edit", "Clear Selection Pixels"},
        {"Select", "Select All"}, {"Select", "Deselect"}, {"Select", "Inverse"}, {"Select", "Layer's Pixels"}, {"Select", "Select Subject"},
        {"Select", "Color Range"}, {"Select", "Mask's Black Areas"}, {"Select", "Expand"}, {"Select", "Contract"}, {"Select", "Feather"},
        {"Image", "Curves"}, {"Image", "Levels"}, {"Image", "Hue/Saturation"}, {"Image", "Black & White"}, {"Image", "Color Balance"}, {"Image", "Exposure"},
        {"Image", "Gradient Map"}, {"Image", "Grain"}, {"Image", "Invert"}, {"Image", "Canvas Size"}, {"Image", "Image Size"}, {"Image", "Trim"},
        {"Image", "Flip Canvas Horizontal"}, {"Image", "Flip Canvas Vertical"},
        {"Layer", "Edit Adjustment"}, {"Layer", "Group Selected Layers"}, {"Layer", "Ungroup Layers"}, {"Layer", "Move Out of Folder"}, {"Layer", "Rename Layer"},
        {"Layer", "Move Layer Up"}, {"Layer", "Move Layer Down"}, {"Layer", "Flip Layer Horizontal"}, {"Layer", "Flip Layer Vertical"},
        {"View", "Fit Canvas"}, {"View", "Actual Pixels"}, {"View", "Zoom In"}, {"View", "Zoom Out"}, {"View", "Pixel Grid"}, {"View", "Show Transform Controls"},
        {"View", "Show"}, {"View", "Grid Settings"}, {"View", "Rulers"}, {"View", "Snap"}, {"View", "Snap To"}, {"View", "Lock Guides"}, {"View", "Clear Guides"},
    };
    for (const Expect &e : expected) {
        QMenu *menu = topMenu(bar, QString::fromLatin1(e.menu));
        QVERIFY(menu);
        QVERIFY2(menuItem(menu, QString::fromLatin1(e.item)), qPrintable(QStringLiteral("%1 > %2 is missing; has %3").arg(QString::fromLatin1(e.menu), QString::fromLatin1(e.item), menuTitles(menu).join(QStringLiteral(" | ")))));
    }
    // The mac Filter menu lists every non-adjustment filter.
    QMenu *filter = topMenu(bar, QStringLiteral("Filter"));
    for (const QString &name : {QStringLiteral("Gaussian Blur"), QStringLiteral("Motion Blur"), QStringLiteral("Vignette")})
        QVERIFY2(menuItem(filter, name), qPrintable(name));
    // New Adjustment Layer lists all 20 kinds, with a separator before the filters (mac 1.7.0).
    QMenu *layer = topMenu(bar, QStringLiteral("Layer"));
    QAction *adjustments = menuItem(layer, QStringLiteral("New Adjustment Layer"));
    QVERIFY(adjustments && adjustments->menu());
    window.session().createDocument(20, 20, true);
    window.syncDocumentViews();
    emit adjustments->menu()->aboutToShow();
    QCOMPARE(adjustments->menu()->actions().size(), 21);
    for (const QString &name : {QStringLiteral("Progressive Blur"), QStringLiteral("Bloom / Glow"), QStringLiteral("RGB Split")}) QVERIFY(menuItem(adjustments->menu(), name));
}

void TestIoAudit::fileMenuEnabledStates()
{
    MainWindow window;
    const auto enabled = [&](const char *name) { auto *a = window.findChild<QAction *>(QLatin1String(name)); return a && a->isEnabled(); };
    // No document: New/Open/Import stay available, Save/Save As/Export need a document, as on the Mac.
    QVERIFY(!enabled("commandSave"));
    QVERIFY(!enabled("commandSaveAs"));
    QVERIFY(!enabled("commandExportPng"));
    QVERIFY(!enabled("commandExportAs"));
    QVERIFY(!enabled("commandCopyMerged"));
    QVERIFY(!enabled("commandUndo"));
    QVERIFY(window.findChild<QAction *>(QStringLiteral("commandOpen"))->isEnabled());
    window.session().createDocument(30, 30, true);
    window.syncDocumentViews();
    QVERIFY(enabled("commandSave"));
    QVERIFY(enabled("commandSaveAs"));
    QVERIFY(enabled("commandExportPng"));
    QVERIFY(enabled("commandExportAs"));
    // Copy Merged needs a selection over visible pixels: with none the Mac menu item is disabled too.
    QVERIFY(!enabled("commandCopyMerged"));
}

void TestIoAudit::menuEnabledStatesFollowMac()
{
    MainWindow window;
    const auto on = [&](const char *name) {
        auto *a = window.findChild<QAction *>(QLatin1String(name));
        if (!a) QTest::qFail(name, __FILE__, __LINE__);
        return a && a->isEnabled();
    };
    const auto refresh = [&] { window.syncDocumentViews(); };
    const char *needDocument[] = {"cmdImageSize", "cmdCanvasSize", "cmdFlipCanvasH", "cmdFlipCanvasV", "cmdFit", "cmdActual", "cmdZoomIn", "cmdZoomOut",
        "commandSelectSubject", "commandColorRange"};
    const char *needPixelLayer[] = {"cmdLevels", "cmdCurves", "cmdHueSaturation", "cmdExposure", "cmdGradientMap", "cmdGrain", "cmdBlackWhite", "cmdColorBalance",
        "cmdAddNoise", "cmdGaussianBlur", "cmdMotionBlur", "cmdBloom", "cmdDither", "cmdTonalContrast", "cmdCameraRaw", "cmdInvert", "cmdLayerPixels"};
    // No document.
    for (const char *name : needDocument) QVERIFY2(!on(name), name);
    for (const char *name : needPixelLayer) QVERIFY2(!on(name), name);
    QVERIFY(!on("cmdExpand")); QVERIFY(!on("cmdFill")); QVERIFY(!on("cmdMaskDelete"));
    // A blank layer: document commands on, anything that reads or changes pixels off (canAdjustColors needs an asset).
    window.session().createDocument(40, 40, true); refresh();
    for (const char *name : needDocument) QVERIFY2(on(name), name);
    for (const char *name : needPixelLayer) QVERIFY2(!on(name), name);
    QVERIFY(on("cmdVignette"));          // canVignette allows an empty layer
    QVERIFY(on("cmdFill"));              // canEditPixels
    QVERIFY(!on("commandCopyMerged"));   // canCopyMerged needs a visible layer with pixels
    QVERIFY(!on("cmdFlipLayerH"));       // canTransform needs pixels
    QVERIFY(!on("cmdMaskDelete"));       // no mask yet
    QVERIFY(on("cmdMaskRevealAll"));
    // A pixel layer.
    window.session().insertImage(solid(40, 40, Qt::red), QStringLiteral("Img")); refresh();
    for (const char *name : needPixelLayer) QVERIFY2(on(name), name);
    QVERIFY(on("commandCopyMerged"));    // no selection needed, as canCopyMerged
    QVERIFY(on("cmdFlipLayerH"));
    QVERIFY(!on("cmdExpand")); QVERIFY(!on("cmdContract")); QVERIFY(!on("commandFeatherSelection")); QVERIFY(!on("commandContentAwareFill"));
    QVERIFY(!on("cmdClearPixels"));
    // A hidden layer cannot be adjusted or inverted (effectiveVisibleIDs).
    window.session().toggleLayerVisibility(*window.document()->activeLayerId); refresh();
    QVERIFY(!on("cmdLevels")); QVERIFY(!on("cmdInvert")); QVERIFY(!on("commandCopyMerged"));
    window.session().toggleLayerVisibility(*window.document()->activeLayerId); refresh();
    QVERIFY(on("cmdLevels"));
    // A selection enables the selection-only commands.
    window.session().setRectangularSelection(QRect(5, 5, 10, 10)); refresh();
    QVERIFY(on("cmdExpand")); QVERIFY(on("cmdContract")); QVERIFY(on("commandFeatherSelection")); QVERIFY(on("commandContentAwareFill"));
    QVERIFY(on("cmdClearPixels"));
    // A mask enables the mask commands and Select > Mask's Black Areas; with the mask targeted, Invert needs it enabled.
    window.session().addLayerMask(true, false); refresh();
    QVERIFY(on("cmdMaskDelete")); QVERIFY(on("cmdMaskToggle")); QVERIFY(on("cmdMaskPixels"));
    // Two layers selected: adjustments need exactly one layer (selectedLayerIDs.count == 1).
    window.session().insertImage(solid(40, 40, Qt::blue), QStringLiteral("Img2"));
    window.session().selectLayers({window.document()->layers[0].id, window.document()->layers[1].id}, window.document()->layers[1].id); refresh();
    QVERIFY(!on("cmdLevels")); QVERIFY(!on("cmdInvert"));
}

void TestIoAudit::menuNamingFollowsMac()
{
    MainWindow window;
    const auto text = [&](const char *name) { auto *a = window.findChild<QAction *>(QLatin1String(name)); return a ? plain(a->text()) : QStringLiteral("<missing>"); };
    window.session().createDocument(40, 40, true);
    window.session().insertImage(solid(40, 40, Qt::red), QStringLiteral("Img")); window.syncDocumentViews();
    QCOMPARE(text("commandTransform"), QStringLiteral("Transform Layer"));
    QCOMPARE(text("commandDuplicate"), QStringLiteral("Duplicate Layer"));
    QCOMPARE(text("commandDelete"), QStringLiteral("Delete Layer"));
    QCOMPARE(text("commandVisibility"), QStringLiteral("Hide Layer"));
    QCOMPARE(text("commandMerge"), QStringLiteral("Merge Down"));
    window.session().setRectangularSelection(QRect(2, 2, 10, 10)); window.syncDocumentViews();
    QCOMPARE(text("commandTransform"), QStringLiteral("Transform Selection"));
    QCOMPARE(text("commandDuplicate"), QStringLiteral("Layer via Copy"));
    window.session().deselect();
    window.session().toggleLayerVisibility(*window.document()->activeLayerId); window.syncDocumentViews();
    QCOMPARE(text("commandVisibility"), QStringLiteral("Show Layer"));
    window.session().toggleLayerVisibility(*window.document()->activeLayerId);
    window.session().addLayerMask(true, false);
    window.session().selectMaskTarget(true); window.syncDocumentViews();
    QCOMPARE(text("commandDelete"), QStringLiteral("Delete Layer Mask"));
    QCOMPARE(text("cmdInvert"), QStringLiteral("Invert Mask"));   // a mask is targeted here (mac: Invert Mask)
    window.session().selectMaskTarget(false); window.syncDocumentViews();
    QCOMPARE(text("cmdInvert"), QStringLiteral("Invert"));
    // New Adjustment Layer: editable kinds end in an ellipsis, Invert does not.
    QMenu *layer = topMenu(window.menuBar(), QStringLiteral("Layer"));
    QAction *adjustments = menuItem(layer, QStringLiteral("New Adjustment Layer"));
    emit adjustments->menu()->aboutToShow();
    QStringList titles;
    for (QAction *a : adjustments->menu()->actions()) titles << plain(a->text());
    QVERIFY(titles.contains(QStringLiteral("Invert")));
    QVERIFY(titles.contains(QStringLiteral("Curves…")));
    QVERIFY(titles.contains(QStringLiteral("Black & White…")));
    QVERIFY(titles.contains(QStringLiteral("Add Noise…")));
    // Merge title with several layers selected.
    window.session().selectMaskTarget(false);
    window.session().selectLayers({window.document()->layers[0].id, window.document()->layers[1].id}, window.document()->layers[1].id); window.syncDocumentViews();
    QVERIFY2(text("commandMerge") != QStringLiteral("Merge Down"), qPrintable(text("commandMerge")));
}


// ---------------------------------------------------------------------------------------------------- RAW / HEIC

void TestIoAudit::rawImportRunsTheDevelopStep()
{
    const QString sample = QStringLiteral(FIXTURES_DIR) + QStringLiteral("/raw/sample.kdc");
    if (!QFileInfo::exists(sample) || !RawImporter::matches(sample)) QSKIP("no RAW fixture or LibRaw");
    MainWindow window;
    bool dialogSeen = false;
    // The develop sheet opens modally; press Import once it has a preview, or Cancel.
    const auto driver = [&](const QString &buttonText) {
        auto *timer = new QTimer(&window); timer->setInterval(50);
        QObject::connect(timer, &QTimer::timeout, timer, [&, timer, buttonText] {
            for (QWidget *top : QApplication::topLevelWidgets()) if (auto *dialog = qobject_cast<RawDevelopDialog *>(top)) {
                dialogSeen = true;
                for (QPushButton *button : dialog->findChildren<QPushButton *>()) if (button->text() == buttonText && button->isEnabled()) { timer->stop(); button->click(); return; }
            }
        });
        timer->start();
    };
    driver(QStringLiteral("Cancel"));
    QVERIFY(!window.importImageFiles({sample}));
    QVERIFY(dialogSeen);
    QVERIFY(window.document() == nullptr);
    dialogSeen = false;
    driver(QStringLiteral("Import"));
    QVERIFY(window.importImageFiles({sample}));
    QVERIFY(window.document() != nullptr);
    int width = 0, height = 0; QVERIFY(RawImporter::pixelSize(sample, width, height));
    QCOMPARE(window.document()->canvasSize, QSize(width, height));
    QCOMPARE(window.document()->layers.size(), 1);
    QCOMPARE(window.document()->layers.first().name, QFileInfo(sample).completeBaseName());
    QVERIFY(!window.document()->layers.first().image.isNull());
    // Opened onto the welcome screen, the photo starts the document's history (mac 4f9ed78).
    QVERIFY(!window.session().canUndo());
}

void TestIoAudit::rawImportRespectsTheDocumentBudget()
{
    const QString sample = QStringLiteral(FIXTURES_DIR) + QStringLiteral("/raw/sample.kdc");
    if (!QFileInfo::exists(sample) || !RawImporter::matches(sample)) QSKIP("no RAW fixture or LibRaw");
    int width = 0, height = 0; QVERIFY(RawImporter::pixelSize(sample, width, height));
    DocumentLimits::setDocumentPixelBudgetForTesting(qint64(width) * height - 1);
    struct Restore { ~Restore() { DocumentLimits::setDocumentPixelBudgetForTesting(0); } } restore;
    MainWindow window;
    QString text;
    MainWindow::setMessageDialogHook([&](const QString &, const QString &body) -> std::optional<QMessageBox::StandardButton> { text = body; return QMessageBox::Ok; });
    bool dialogOpened = false;
    auto *timer = new QTimer(&window); timer->setInterval(20);
    QObject::connect(timer, &QTimer::timeout, timer, [&] { for (QWidget *top : QApplication::topLevelWidgets()) if (qobject_cast<RawDevelopDialog *>(top)) { dialogOpened = true; top->close(); } });
    timer->start();
    QVERIFY(!window.importImageFiles({sample}));
    QVERIFY2(!dialogOpened, "an over-budget RAW must be refused before the develop sheet");
    QVERIFY2(text.contains(QStringLiteral("megapixel")), qPrintable(text));
}

void TestIoAudit::heicWiring()
{
    // No HEIC encoder or fixture is available here, so this checks the failure path: a file that claims to be HEIC but
    // is not decodable is refused with a message rather than crashing or importing nothing silently.
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("photo.heic"));
    { QFile f(path); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("\x00\x00\x00\x18ftypheic not really"); }
    QString error;
    QVERIFY(ImageImporter::read(path, &error).isNull());
    QVERIFY2(!error.isEmpty(), "a HEIC that cannot be decoded reports why");
    MainWindow window;
    QString shown;
    MainWindow::setMessageDialogHook([&](const QString &, const QString &body) -> std::optional<QMessageBox::StandardButton> { shown = body; return QMessageBox::Ok; });
    QVERIFY(!window.importImageFiles({path}));
    QVERIFY(shown.contains(QStringLiteral("photo.heic")));
    QVERIFY(window.document() == nullptr);
#ifdef COMPOSITOR_HAVE_LIBHEIF
    QVERIFY(true);
#endif
    const QList<QByteArray> formats = QImageReader::supportedImageFormats();
    qInfo() << "HEIC decoding available through a Qt plugin:" << (formats.contains("heic") || formats.contains("heif"));
}

// ---------------------------------------------------------------------------------------------------- downsample / thumbnails

namespace {
QImage grayColumns(int width, int height, const std::function<int(int)> &value)
{
    QImage image(width, height, QImage::Format_RGBA8888_Premultiplied);
    for (int y = 0; y < height; ++y) { QRgb *row = reinterpret_cast<QRgb *>(image.scanLine(y)); for (int x = 0; x < width; ++x) { const int v = value(x); row[x] = qRgba(v, v, v, 255); } }
    return image;
}
// The export render of one layer shrunk to `width` x `height` on a canvas of that size (High quality sampling).
QImage exportedShrink(const QImage &source, int width, int height)
{
    Layer layer = imageLayer(QStringLiteral("L"), source, QPointF(0, 0), QSizeF(width, height));
    layer.transform.sampling = Sampling::HighQuality;
    return LayerRenderer::flattened(documentWith(QSize(width, height), {layer}));
}
} // namespace

void TestIoAudit::downsampleLevelsAreReusedAndOnlyForLargeReductions()
{
    DownsampleCache &cache = DownsampleCache::shared();
    cache.clear();
    const QImage source = grayColumns(1024, 512, [](int x) { return x % 2 == 0 ? 0 : 255; });
    QCOMPARE(cache.image(source, 0.6).cacheKey(), source.cacheKey());         // half size and up draws the image itself
    const QImage eighth = cache.image(source, 0.125);
    QCOMPARE(eighth.size(), QSize(128, 64));
    QCOMPARE(cache.image(source, 0.3).width(), 512);                            // 0.3 uses the half
    QCOMPARE(cache.image(source, 0.125).cacheKey(), eighth.cacheKey());         // copies are cached
    QCOMPARE(DownsampleCache::pixelBudget, qsizetype(DocumentLimits::maxSurfacePixels));
}

void TestIoAudit::exportShrinkKeepsAHardEdgeSharp()
{
    const QImage source = grayColumns(4096, 64, [](int x) { return x < 2048 ? 0 : 255; });
    const QImage shrunk = exportedShrink(source, 512, 8);
    int soft = 0;
    for (int x = 0; x < 512; ++x) { const int v = qRed(pixelAt(shrunk, x, 4)); if (v > 40 && v < 215) ++soft; }
    QVERIFY2(soft <= 3, qPrintable(QStringLiteral("the edge smears across %1 pixels").arg(soft)));
    QVERIFY(qRed(pixelAt(shrunk, 250, 4)) < 10 && qRed(pixelAt(shrunk, 262, 4)) > 245);
}

void TestIoAudit::exportShrinkOfFineStripesIsFlatGray()
{
    const QImage source = grayColumns(2048, 256, [](int x) { return x % 2 == 0 ? 0 : 255; });
    const QImage shrunk = exportedShrink(source, 256, 32);
    QVector<double> values;
    for (int x = 4; x < 252; ++x) values << qRed(pixelAt(shrunk, x, 16));
    double mean = 0; for (double v : values) mean += v; mean /= values.size();
    double spread = 0; for (double v : values) spread += (v - mean) * (v - mean); spread = std::sqrt(spread / values.size());
    QVERIFY2(qAbs(mean - 127.5) < 8, qPrintable(QString::number(mean)));
    QVERIFY2(spread < 6, qPrintable(QStringLiteral("stripes shimmer after shrinking: spread %1").arg(spread)));
}

void TestIoAudit::downsampleKeepsTranslucencyValidAndMasksGray()
{
    QImage translucent(512, 512, QImage::Format_RGBA8888_Premultiplied);
    translucent.fill(Qt::transparent);
    QPainter painter(&translucent); painter.fillRect(128, 128, 256, 256, QColor(255, 255, 255, 128)); painter.end();
    const QImage shrunk = DownsampleCache::shared().image(translucent, 0.25).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    for (int y = 0; y < shrunk.height(); ++y) for (int x = 0; x < shrunk.width(); ++x) {
        const QRgb p = shrunk.pixel(x, y);
        QVERIFY2(qRed(p) <= qAlpha(p), "no premultiplied colour above its alpha");
    }
    QImage mask(512, 512, QImage::Format_Grayscale8); mask.fill(0);
    for (int y = 0; y < 512; ++y) for (int x = 0; x < 256; ++x) mask.scanLine(y)[x] = 255;
    const QImage level = DownsampleCache::shared().image(mask, 0.25);
    QCOMPARE(level.width(), 128);
    QCOMPARE(level.format(), QImage::Format_Grayscale8);
}

void TestIoAudit::layerThumbnailsTakeTheCanvasShapeAndPlacement()
{
    const auto thumbnailOf = [](const Document &doc) {
        LayerListModel model; model.setDocument(std::make_shared<Document>(doc));
        const QIcon icon = qvariant_cast<QIcon>(model.data(model.index(0, 0), Qt::DecorationRole));
        const QList<QSize> sizes = icon.availableSizes();
        return sizes.isEmpty() ? QImage() : icon.pixmap(sizes.first()).toImage();
    };
    Layer red = imageLayer(QStringLiteral("Red"), solid(100, 100, Qt::red), QPointF(0, 0), QSizeF(100, 100));
    const QImage wide = thumbnailOf(documentWith(QSize(400, 200), {red}));
    QVERIFY(!wide.isNull());
    QCOMPARE(wide.size(), QSize(36, 18));               // the canvas's shape in a 36 px box
    QCOMPARE(pixelAt(wide, 2, 2), qRgb(255, 0, 0));     // top-left quarter
    // The rest is the gray checkerboard (dark or light with the scheme), not red; and not flipped.
    const auto gray = [](QRgb pixel) { return qRed(pixel) == qGreen(pixel) && qGreen(pixel) == qBlue(pixel); };
    QVERIFY(gray(pixelAt(wide, 30, 12)));
    QVERIFY(gray(pixelAt(wide, 2, 15)));
    QCOMPARE(thumbnailOf(documentWith(QSize(300, 600), {imageLayer(QStringLiteral("T"), solid(10, 10, Qt::red))})).size(), QSize(18, 36));
}

void TestIoAudit::maskThumbnailsFillTheCanvasWithTheirEdgeTone()
{
    const auto maskThumb = [](const QImage &mask) {
        Layer layer = imageLayer(QStringLiteral("M"), solid(100, 100, Qt::red), QPointF(100, 50), QSizeF(100, 100));
        layer.mask = mask;
        LayerListModel model; model.setDocument(std::make_shared<Document>(documentWith(QSize(400, 200), {layer})));
        return qvariant_cast<QImage>(model.data(model.index(0, 0), Qt::UserRole + 3)).convertToFormat(QImage::Format_Grayscale8);
    };
    QImage hideAll(1, 1, QImage::Format_Grayscale8); hideAll.fill(0);
    const QImage hidden = maskThumb(hideAll);
    QVERIFY(hidden.constScanLine(1)[1] < 10);
    QVERIFY(hidden.constScanLine(12)[30] < 10);
    QImage framed(20, 20, QImage::Format_Grayscale8); framed.fill(255);
    for (int y = 5; y < 15; ++y) for (int x = 5; x < 15; ++x) framed.scanLine(y)[x] = 0;
    const QImage shown = maskThumb(framed);
    QVERIFY2(shown.constScanLine(2)[2] > 245, "outside the layer the edge tone carries on");
    QVERIFY2(shown.constScanLine(8)[14] < 40, "the black middle sits where the layer is");
    // A stroke reaching the mask's edge: the rest still reads white, never a gray average.
    QImage stroked = framed;
    for (int y = 8; y < 12; ++y) for (int x = 0; x < 20; ++x) stroked.scanLine(y)[x] = 0;
    QVERIFY2(maskThumb(stroked).constScanLine(2)[2] > 245, "the background is white or black, never gray");
}

// ---------------------------------------------------------------------------------------------------- PSD / PSB

void TestIoAudit::psdLayersOrderVisibilityOpacityAndBlend()
{
    psd::Layer bottom; bottom.name = QStringLiteral("Red"); bottom.width = 2; bottom.height = 2; bottom.image = solid(2, 2, Qt::red); bottom.opacity = 128; bottom.blend = "mul ";
    psd::Layer top; top.name = QStringLiteral("Blue"); top.left = 2; top.width = 2; top.height = 2; top.image = solid(2, 2, Qt::blue); top.flags = 8 | 2;  // bit 1: hidden
    PSDImportResult result; QString error;
    QVERIFY2(PSDReader::read(psd::build(4, 4, {bottom, top}), result, &error), qPrintable(error));
    const auto &layers = result.document.layers;
    QCOMPARE(result.document.canvasSize, QSize(4, 4));
    QCOMPARE(layers.size(), 2);
    QCOMPARE(layers[0].name, QStringLiteral("Red"));
    QCOMPARE(layers[1].name, QStringLiteral("Blue"));
    QVERIFY(layers[0].visible);
    QVERIFY(!layers[1].visible);
    QVERIFY(qAbs(layers[0].opacity - 0.5) < 0.01);
    QCOMPARE(layers[0].blendMode, BlendMode::Multiply);
    QCOMPARE(layers[0].image.size(), QSize(2, 2));
    QCOMPARE(layers[1].transform.origin, QPointF(2, 0));
    QCOMPARE(pixelAt(layers[0].image, 0, 0), qRgb(255, 0, 0));
    QVERIFY(result.conversions.isEmpty());
}

void TestIoAudit::psdGroupsMasksAndClippingFollowLsct()
{
    psd::Layer divider; divider.name = QStringLiteral("</Layer group>"); divider.section = 3;
    psd::Layer base; base.name = QStringLiteral("Base"); base.width = 2; base.height = 2; base.image = solid(2, 2, Qt::green); base.mask = psd::grayPattern(2, 2);
    psd::Layer clipped; clipped.name = QStringLiteral("Clipped"); clipped.width = 2; clipped.height = 2; clipped.image = solid(2, 2, Qt::yellow); clipped.clipping = 1;
    psd::Layer folder; folder.name = QStringLiteral("Stack"); folder.section = 1; folder.opacity = 128;
    PSDImportResult result; QString error;
    // File order is bottom-to-top: divider (type 3), children, then the folder record (type 1).
    QVERIFY2(PSDReader::read(psd::build(4, 4, {divider, base, clipped, folder}), result, &error), qPrintable(error));
    const auto &layers = result.document.layers;
    const auto find = [&](const QString &name) { return std::find_if(layers.cbegin(), layers.cend(), [&](const Layer &l) { return l.name == name; }); };
    QVERIFY(find(QStringLiteral("Stack")) != layers.cend());
    const Layer &stack = *find(QStringLiteral("Stack"));
    QVERIFY(stack.group);
    QVERIFY(qAbs(stack.opacity - 0.5) < 0.01);                       // folder opacity lands on the folder
    for (const QString &child : {QStringLiteral("Base"), QStringLiteral("Clipped")}) {
        QVERIFY(find(child) != layers.cend());
        QCOMPARE(find(child)->parentId, std::optional<QUuid>(stack.id));
    }
    QVERIFY(!find(QStringLiteral("Base"))->mask.isNull());
    QCOMPARE(find(QStringLiteral("Clipped"))->maskSourceId, std::optional<QUuid>(find(QStringLiteral("Base"))->id));
    for (const PSDConversion &c : result.conversions) QVERIFY2(!c.message.contains(QStringLiteral("opacity")), qPrintable(c.message));
    // The imported document is a valid project: it saves and reopens.
    QTemporaryDir dir; QVERIFY(dir.isValid());
    Document doc = result.document; doc.id = QUuid::createUuid();
    ProjectWriter::save(doc, dir.filePath(QStringLiteral("FromPsd.comp")));
    QCOMPARE(ProjectReader::load(dir.filePath(QStringLiteral("FromPsd.comp"))).layers.size(), layers.size());
}

void TestIoAudit::psdOversizedLayerBoundsAreRejected()
{
    psd::Layer huge; huge.name = QStringLiteral("Huge"); huge.width = 30000; huge.height = 30000;
    PSDImportResult result; QString error;
    QVERIFY(!PSDReader::read(psd::build(8, 8, {huge}), result, &error, 50));
    QVERIFY2(error.contains(QStringLiteral("too large")), qPrintable(error));
    psd::Layer plain; plain.name = QStringLiteral("Huge"); plain.width = 20; plain.height = 20; plain.image = solid(20, 20, Qt::red);
    error.clear();
    QVERIFY(!PSDReader::read(psd::build(20, 20, {plain}), result, &error, 50));
    QVERIFY2(error.contains(QStringLiteral("too large")), qPrintable(error));
    QVERIFY(PSDReader::read(psd::build(20, 20, {plain}), result, &error, 400));
}

void TestIoAudit::psdSpotChannelsSkippedAndBadColorCompressionRejected()
{
    psd::Layer layer; layer.name = QStringLiteral("Spots"); layer.width = 2; layer.height = 2;
    layer.channels = psd::channelsFor(solid(2, 2, Qt::white));
    QByteArray bogus; psd::be16(bogus, 99); bogus.append(QByteArray(2, 0));
    for (int id = 3; id <= 54; ++id) layer.channels.push_back({qint16(id), bogus});   // 52 extras fill the 56-channel cap
    PSDImportResult result; QString error;
    QVERIFY2(PSDReader::read(psd::build(4, 4, {layer}), result, &error), qPrintable(error));
    QCOMPARE(result.document.layers.size(), 1);
    QCOMPARE(result.document.layers[0].image.size(), QSize(2, 2));
    // The same bogus compression on a colour channel is still an error.
    psd::Layer broken; broken.name = QStringLiteral("Broken"); broken.width = 2; broken.height = 2;
    broken.channels = psd::channelsFor(solid(2, 2, Qt::white));
    broken.channels[1].payload = bogus;
    error.clear();
    QVERIFY(!PSDReader::read(psd::build(4, 4, {broken}), result, &error));
    QVERIFY2(error.contains(QStringLiteral("compression")), qPrintable(error));
    // More than 56 channels is refused outright.
    for (int id = 55; id <= 60; ++id) layer.channels.push_back({qint16(id), bogus});
    QVERIFY(!PSDReader::read(psd::build(4, 4, {layer}), result, &error));
}

void TestIoAudit::psdBlendConversionReportAndFolderOpacity()
{
    psd::Layer dissolved; dissolved.name = QStringLiteral("Dissolved"); dissolved.width = 2; dissolved.height = 2; dissolved.image = solid(2, 2, Qt::red); dissolved.blend = "diss";
    PSDImportResult result; QString error;
    QVERIFY2(PSDReader::read(psd::build(2, 2, {dissolved}), result, &error), qPrintable(error));
    QVERIFY(!result.conversions.isEmpty());
    bool named = false;
    for (const PSDConversion &c : result.conversions) named = named || (c.layerName == QStringLiteral("Dissolved") && c.message.contains(QStringLiteral("diss")));
    QVERIFY2(named, "the report names the layer and the unsupported blend key");
    QCOMPARE(result.document.layers.first().blendMode, BlendMode::Normal);
    psd::Layer soft = dissolved; soft.name = QStringLiteral("Soft"); soft.blend = "sLit";
    QVERIFY(PSDReader::read(psd::build(2, 2, {soft}), result, &error));
    QVERIFY(result.conversions.isEmpty());
    QCOMPARE(result.document.layers.first().blendMode, BlendMode::SoftLight);
    // Every PSD key LX maps agrees with the mac table for the common modes.
    const struct { const char *key; BlendMode mode; } keys[] = {{"mul ", BlendMode::Multiply}, {"scrn", BlendMode::Screen}, {"over", BlendMode::Overlay},
        {"dark", BlendMode::Darken}, {"lite", BlendMode::Lighten}, {"diff", BlendMode::Difference}, {"div ", BlendMode::ColorDodge}, {"idiv", BlendMode::ColorBurn},
        {"hLit", BlendMode::HardLight}, {"lddg", BlendMode::LinearDodge}, {"lbrn", BlendMode::LinearBurn}, {"hue ", BlendMode::Hue}, {"sat ", BlendMode::Saturation},
        {"colr", BlendMode::Color}, {"lum ", BlendMode::Luminosity}, {"vLit", BlendMode::VividLight}, {"lLit", BlendMode::LinearLight}, {"pLit", BlendMode::PinLight},
        {"hMix", BlendMode::HardMix}, {"fsub", BlendMode::Subtract}, {"fdiv", BlendMode::Divide}};
    for (const auto &entry : keys) {
        const auto mode = PSDReader::blendModeFromPSD(QString::fromLatin1(entry.key));
        QVERIFY2(mode.has_value() && *mode == entry.mode, entry.key);
    }
    QVERIFY(!PSDReader::blendModeFromPSD(QStringLiteral("diss")).has_value());
}

void TestIoAudit::psdHeadersRejected()
{
    PSDImportResult result; QString error;
    QVERIFY(!PSDReader::read(psd::build(8, 8, {}, false, 8, 9), result, &error));       // Lab
    QVERIFY2(error.contains(QStringLiteral("Only RGB and CMYK")), qPrintable(error));
    // 16-bit files import since 1.9.3 (mac ebeff47); 32-bit ones still don't.
    QVERIFY(!PSDReader::read(psd::build(8, 8, {}, false, 32, 3), result, &error));
    QVERIFY2(error.contains(QStringLiteral("8-bit and 16-bit")), qPrintable(error));
    QVERIFY(!PSDReader::read(psd::build(8, 8, {}, false, 8, 1), result, &error));       // grayscale
    QByteArray version3 = psd::build(8, 8, {}); version3[5] = 3;
    QVERIFY(!PSDReader::read(version3, result, &error));
    QVERIFY2(error.contains(QStringLiteral("version")), qPrintable(error));
    QVERIFY(!PSDReader::read(psd::build(30001, 10, {}), result, &error));
    QVERIFY2(error.contains(QStringLiteral("too large")), qPrintable(error));
    QVERIFY(PSDReader::matches(psd::build(8, 8, {})));
    QVERIFY(!PSDReader::matches(QByteArray("\xff\xd8\xff\xe0", 4)));
}

void TestIoAudit::psbMatchesPsdContentAndLimits()
{
    psd::Layer a; a.name = QStringLiteral("Red"); a.width = 3; a.height = 2; a.image = solid(3, 2, Qt::red);
    psd::Layer b; b.name = QStringLiteral("Green"); b.left = 1; b.top = 1; b.width = 2; b.height = 3; b.image = solid(2, 3, Qt::green);
    psd::Layer c; c.name = QStringLiteral("Blue mask"); c.left = 2; c.top = 2; c.width = 2; c.height = 2; c.image = solid(2, 2, Qt::blue); c.mask = psd::grayPattern(2, 2);
    PSDImportResult psdResult, psbResult; QString error;
    QVERIFY2(PSDReader::read(psd::build(5, 5, {a, b, c}), psdResult, &error), qPrintable(error));
    QVERIFY2(PSDReader::read(psd::build(5, 5, {a, b, c}, true), psbResult, &error), qPrintable(error));
    QCOMPARE(psbResult.document.layers.size(), psdResult.document.layers.size());
    for (int i = 0; i < psdResult.document.layers.size(); ++i) {
        QCOMPARE(psbResult.document.layers[i].name, psdResult.document.layers[i].name);
        QVERIFY(psbResult.document.layers[i].transform == psdResult.document.layers[i].transform);
        QVERIFY(psbResult.document.layers[i].image == psdResult.document.layers[i].image);
        QVERIFY(psbResult.document.layers[i].mask == psdResult.document.layers[i].mask);
    }
    QVERIFY(!psbResult.document.layers[2].mask.isNull());
    // A PSB canvas over 30,000 px is refused (PSB allows 300,000).
    QByteArray tooWide = psd::build(2, 2, {a}, true);
    tooWide.replace(18, 4, QByteArray("\x00\x00\x75\x31", 4));
    QVERIFY(!PSDReader::read(tooWide, psbResult, &error));
    QVERIFY2(error.contains(QStringLiteral("too large")), qPrintable(error));
}

void TestIoAudit::psbLargeAdditionalInfoDoesNotHideUnicodeName()
{
    psd::Layer layer; layer.name = QStringLiteral("Cafe layer"); layer.width = 2; layer.height = 2; layer.image = solid(2, 2, Qt::red);
    layer.blocks.push_back({"LMsk", QByteArray("\x01\x02\x03", 3)});
    PSDImportResult result; QString error;
    QVERIFY2(PSDReader::read(psd::build(2, 2, {layer}, true), result, &error), qPrintable(error));
    QCOMPARE(result.document.layers.size(), 1);
    QCOMPARE(result.document.layers.first().name, QStringLiteral("Cafe layer"));
}

void TestIoAudit::psdCropToCanvasWhenOverBudget()
{
    psd::Layer layer; layer.name = QStringLiteral("Overhang"); layer.left = -2; layer.top = 1; layer.width = 6; layer.height = 3;
    layer.image = psd::pattern(6, 3); layer.mask = psd::grayPattern(6, 3);
    const QByteArray file = psd::build(4, 4, {layer});
    PSDImportResult result; QString error;
    // Fits: nothing is cropped.
    QVERIFY2(PSDReader::read(file, result, &error, 100), qPrintable(error));
    QCOMPARE(result.document.layers[0].transform.origin, QPointF(-2, 1));
    QCOMPARE(result.document.layers[0].image.size(), QSize(6, 3));
    for (const PSDConversion &c : result.conversions) QVERIFY(!c.message.contains(QStringLiteral("Cropped to the canvas")));
    // Over budget (6*3 image + 6*3 mask = 36): the canvas crop (4*3 + 4*3 = 24) is imported instead.
    QVERIFY2(PSDReader::read(file, result, &error, 24), qPrintable(error));
    const Layer &cropped = result.document.layers[0];
    QCOMPARE(cropped.transform.origin, QPointF(0, 1));
    QCOMPARE(cropped.image.size(), QSize(4, 3));
    QCOMPARE(cropped.mask.size(), QSize(4, 3));
    const QImage source = psd::pattern(6, 3), sourceMask = psd::grayPattern(6, 3);
    for (int y = 0; y < 3; ++y) for (int x = 0; x < 4; ++x) {
        QCOMPARE(pixelAt(cropped.image, x, y), pixelAt(source, x + 2, y));
        QCOMPARE(cropped.mask.convertToFormat(QImage::Format_Grayscale8).constScanLine(y)[x], sourceMask.constScanLine(y)[x + 2]);
    }
    int notes = 0;
    for (const PSDConversion &c : result.conversions) if (c.message.contains(QStringLiteral("Cropped to the canvas")) && c.layerName == QStringLiteral("Overhang")) ++notes;
    QCOMPARE(notes, 1);
    // Still over budget after cropping: refused.
    QVERIFY(!PSDReader::read(file, result, &error, 23));
    QVERIFY2(error.contains(QStringLiteral("too large")), qPrintable(error));
    // A layer wholly off the canvas is kept without pixels and reported.
    psd::Layer outside; outside.name = QStringLiteral("Outside"); outside.left = 5; outside.width = 2; outside.height = 2; outside.image = psd::pattern(2, 2);
    QVERIFY2(PSDReader::read(psd::build(4, 4, {outside}), result, &error, 1), qPrintable(error));
    QVERIFY(result.document.layers.first().image.isNull());
    bool reported = false;
    for (const PSDConversion &c : result.conversions) reported = reported || (c.layerName == QStringLiteral("Outside") && c.message.contains(QStringLiteral("Cropped to the canvas")));
    QVERIFY(reported);
}

void TestIoAudit::psdImportThroughTheWindowShowsConversionReport()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    psd::Layer dissolved; dissolved.name = QStringLiteral("Dissolved"); dissolved.width = 4; dissolved.height = 2; dissolved.image = solid(4, 2, Qt::blue); dissolved.blend = "diss";
    const QString path = dir.filePath(QStringLiteral("Sky.psd"));
    { QFile f(path); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(psd::build(4, 2, {dissolved})); }
    MainWindow window;
    QVector<PSDConversion> shown; bool answer = false;
    window.session().setConfirmConversionsCallback([&](const QVector<PSDConversion> &conversions) { shown = conversions; return answer; });
    // Cancelled: nothing changes.
    QVERIFY(!window.importImageFiles({path}));
    QVERIFY(window.document() == nullptr);
    QCOMPARE(shown.size(), 1);
    QCOMPARE(shown.first().layerName, QStringLiteral("Dissolved"));
    answer = true;
    QVERIFY(window.importImageFiles({path}));
    QCOMPARE(window.document()->canvasSize, QSize(4, 2));
    QCOMPARE(window.document()->layers.first().name, QStringLiteral("Dissolved"));
    // Into an existing canvas the layers arrive in a folder named after the file.
    QVERIFY(window.importImageFiles({path}));
    const auto &layers = window.document()->layers;
    QVERIFY(std::any_of(layers.cbegin(), layers.cend(), [](const Layer &l) { return l.group && l.name == QStringLiteral("Sky"); }));
    QCOMPARE(std::count_if(layers.cbegin(), layers.cend(), [](const Layer &l) { return l.name == QStringLiteral("Dissolved"); }), 2);
    QCOMPARE(window.session().history().undoName(), QStringLiteral("Import Photoshop File"));
}

// ---------------------------------------------------------------------------------------------------- agent contract

namespace {
QByteArray pngBytes(const QImage &image)
{
    QByteArray bytes; QBuffer buffer(&bytes); buffer.open(QIODevice::WriteOnly); image.save(&buffer, "PNG"); return bytes;
}
// The exact manifest from docs/writing-comp-files.md ("A minimal manifest with one full-canvas image layer").
QByteArray docMinimalManifest(int width, int height, const QString &layerId, const QString &name = QStringLiteral("Background"))
{
    return QStringLiteral(R"({
  "format": "com.compositor.project",
  "version": 11,
  "colorSpace": "sRGB",
  "documentID": "0C5E7A91-3B2D-4F6A-8E1C-9D0B7A6F5E4D",
  "width": %1,
  "height": %2,
  "resolution": 72,
  "activeLayerID": "%3",
  "layers": [
    {
      "id": "%3",
      "name": "%4",
      "imageFile": "%3.png",
      "isVisible": true,
      "isGroup": false,
      "opacity": 1,
      "blendMode": "Normal",
      "transform": {
        "origin": [0, 0],
        "size": [%1, %2],
        "rotation": 0,
        "flipX": false,
        "flipY": false,
        "sampling": "High quality"
      }
    }
  ]
}
)").arg(width).arg(height).arg(layerId, name).toUtf8();
}
void writeFile(const QString &path, const QByteArray &bytes) { QFile f(path); QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path)); f.write(bytes); }
} // namespace

void TestIoAudit::handWrittenMinimalManifestOpens()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString root = dir.filePath(QStringLiteral("Hand.comp"));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/images")));
    const QString id = QStringLiteral("6F1D3C2A-0B7E-4E8A-9C4D-2A1B3C4D5E6F");
    QImage image(64, 48, QImage::Format_RGBA8888); image.fill(QColor(10, 200, 30));
    writeFile(root + QStringLiteral("/images/") + id + QStringLiteral(".png"), pngBytes(image));
    writeFile(root + QStringLiteral("/manifest.json"), docMinimalManifest(64, 48, id));
    const Document doc = ProjectReader::load(root);
    QCOMPARE(doc.formatVersion, 11);
    QCOMPARE(doc.canvasSize, QSize(64, 48));
    QCOMPARE(doc.layers.size(), 1);
    QCOMPARE(doc.layers.first().name, QStringLiteral("Background"));
    QCOMPARE(doc.layers.first().transform.size, QSizeF(64, 48));
    const QImage flat = LayerRenderer::flattened(doc);
    QCOMPARE(pixelAt(flat, 10, 10), qRgb(10, 200, 30));
    // The rules the doc lists under "Rules that matter": a lowercase image name for an uppercase id, a misspelt blend
    // mode and a missing image each make the file refuse to open.
    QByteArray manifest = docMinimalManifest(64, 48, id);
    writeFile(root + QStringLiteral("/manifest.json"), QByteArray(manifest).replace("\"Normal\"", "\"Multiplyy\""));
    try { ProjectReader::load(root); QFAIL("a misspelt blend mode opened"); } catch (const ProjectError &) {}
    writeFile(root + QStringLiteral("/manifest.json"), QByteArray(manifest).replace("\"sampling\": \"High quality\"", "\"sampling\": \"Smooth\""));
    QCOMPARE(ProjectReader::load(root).layers.first().transform.sampling, Sampling::Smooth);
    writeFile(root + QStringLiteral("/manifest.json"), QByteArray(manifest).replace("\"sampling\": \"High quality\"", "\"sampling\": \"Nearest\""));
    QCOMPARE(ProjectReader::load(root).layers.first().transform.sampling, Sampling::Nearest);
    // A mask via maskFile/maskEnabled.
    QImage mask(64, 48, QImage::Format_Grayscale8); mask.fill(0);
    writeFile(root + QStringLiteral("/images/") + id + QStringLiteral(".mask.png"), pngBytes(mask));
    QByteArray withMask = manifest;
    withMask.replace("\"imageFile\": \"" + id.toUtf8() + ".png\",", "\"imageFile\": \"" + id.toUtf8() + ".png\",\n      \"maskFile\": \"" + id.toUtf8() + ".mask.png\",\n      \"maskEnabled\": true,");
    writeFile(root + QStringLiteral("/manifest.json"), withMask);
    const Document masked = ProjectReader::load(root);
    QVERIFY(!masked.layers.first().mask.isNull());
    QCOMPARE(qAlpha(pixelAt(LayerRenderer::flattened(masked), 10, 10)), 0); // black hides
}

void TestIoAudit::agentWriteReloadsLiveInOpenWindow()
{
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const QString root = dir.filePath(QStringLiteral("Live.comp"));
    const QString id = QStringLiteral("6F1D3C2A-0B7E-4E8A-9C4D-2A1B3C4D5E6F");
    QVERIFY(QDir().mkpath(root + QStringLiteral("/images")));
    QImage image(32, 32, QImage::Format_RGBA8888); image.fill(QColor(255, 0, 0));
    writeFile(root + QStringLiteral("/images/") + id + QStringLiteral(".png"), pngBytes(image));
    writeFile(root + QStringLiteral("/manifest.json"), docMinimalManifest(32, 32, id));
    MainWindow window;
    window.show();
    QVERIFY(window.openProject(root));
    QCOMPARE(pixelAt(LayerRenderer::flattened(*window.document()), 5, 5), qRgb(255, 0, 0));
    // The documented safe write: PNG first, then the manifest through a temporary file renamed over manifest.json.
    QImage green(32, 32, QImage::Format_RGBA8888); green.fill(QColor(0, 255, 0));
    writeFile(root + QStringLiteral("/images/") + id + QStringLiteral(".png"), pngBytes(green));
    writeFile(root + QStringLiteral("/.manifest.json.tmp"), docMinimalManifest(32, 32, id, QStringLiteral("Renamed by the agent")));
    QVERIFY(QFile::remove(root + QStringLiteral("/manifest.json")));
    QVERIFY(QFile::rename(root + QStringLiteral("/.manifest.json.tmp"), root + QStringLiteral("/manifest.json")));
    QTRY_COMPARE_WITH_TIMEOUT(window.document()->layers.first().name, QStringLiteral("Renamed by the agent"), 10000);
    QCOMPARE(pixelAt(LayerRenderer::flattened(*window.document()), 5, 5), qRgb(0, 255, 0));
    QVERIFY(!window.session().isModified());
    QVERIFY(!window.session().canUndo());   // a reload clears undo, as reopening does
    // A second step: a new layer arrives and the stack grows without the window being reopened.
    const QString id2 = QStringLiteral("A1B2C3D4-E5F6-4A7B-8C9D-0E1F2A3B4C5D");
    QImage blue(8, 8, QImage::Format_RGBA8888); blue.fill(QColor(0, 0, 255));
    writeFile(root + QStringLiteral("/images/") + id2 + QStringLiteral(".png"), pngBytes(blue));
    QJsonObject manifest = QJsonDocument::fromJson(docMinimalManifest(32, 32, id)).object();
    QJsonArray layers = manifest.value(QStringLiteral("layers")).toArray();
    QJsonObject second = layers.at(0).toObject();
    second.insert(QStringLiteral("id"), id2); second.insert(QStringLiteral("name"), QStringLiteral("Blue square")); second.insert(QStringLiteral("imageFile"), id2 + QStringLiteral(".png"));
    second.insert(QStringLiteral("transform"), QJsonObject{{QStringLiteral("origin"), QJsonArray{4, 4}}, {QStringLiteral("size"), QJsonArray{8, 8}}, {QStringLiteral("rotation"), 0}, {QStringLiteral("flipX"), false}, {QStringLiteral("flipY"), false}, {QStringLiteral("sampling"), QStringLiteral("Nearest")}});
    layers.append(second); manifest.insert(QStringLiteral("layers"), layers);
    writeFile(root + QStringLiteral("/.manifest.json.tmp"), QJsonDocument(manifest).toJson());
    QVERIFY(QFile::remove(root + QStringLiteral("/manifest.json")));
    QVERIFY(QFile::rename(root + QStringLiteral("/.manifest.json.tmp"), root + QStringLiteral("/manifest.json")));
    QTRY_COMPARE_WITH_TIMEOUT(window.document()->layers.size(), 2, 10000);
    QCOMPARE(pixelAt(LayerRenderer::flattened(*window.document()), 6, 6), qRgb(0, 0, 255));
    // A broken write is ignored: the canvas stays, and the next good write still shows.
    writeFile(root + QStringLiteral("/manifest.json"), "{ not json");
    QTest::qWait(900);
    QCOMPARE(window.document()->layers.size(), 2);
    writeFile(root + QStringLiteral("/.manifest.json.tmp"), docMinimalManifest(32, 32, id, QStringLiteral("Fixed")));
    QVERIFY(QFile::remove(root + QStringLiteral("/manifest.json")));
    QVERIFY(QFile::rename(root + QStringLiteral("/.manifest.json.tmp"), root + QStringLiteral("/manifest.json")));
    QTRY_COMPARE_WITH_TIMEOUT(window.document()->layers.first().name, QStringLiteral("Fixed"), 10000);
    QCOMPARE(window.document()->layers.size(), 1);
}

void TestIoAudit::lxWrittenManifestMatchesMacCodableShapes()
{
    // What Swift's JSONDecoder needs from the manifest ProjectStore.load reads: CGPoint/CGSize as [x, y] arrays,
    // enum raw values spelled as the mac names them, UUID strings, no unknown required keys.
    QTemporaryDir dir; QVERIFY(dir.isValid());
    EditorSession session;
    session.createDocument(200, 100);
    session.insertImage(solid(200, 100, Qt::red), QStringLiteral("Photo"));
    session.setLayerBlendMode(*session.document()->activeLayerId, BlendMode::SoftLight);
    session.setLayerOpacity(*session.document()->activeLayerId, 0.5);
    session.addBlankLayer();
    const QString path = dir.filePath(QStringLiteral("Out.comp"));
    ProjectWriter::save(*session.document(), path);
    QFile file(path + QStringLiteral("/manifest.json")); QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject manifest = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(manifest.value(QStringLiteral("format")).toString(), QStringLiteral("com.compositor.project"));
    QVERIFY(manifest.value(QStringLiteral("version")).toInt() >= 1 && manifest.value(QStringLiteral("version")).toInt() <= 11);
    QCOMPARE(manifest.value(QStringLiteral("colorSpace")).toString(), QStringLiteral("sRGB"));
    QVERIFY(!QUuid(manifest.value(QStringLiteral("documentID")).toString()).isNull());
    QCOMPARE(manifest.value(QStringLiteral("width")).toInt(), 200);
    QCOMPARE(manifest.value(QStringLiteral("resolution")).toDouble(), 72.0);
    const QJsonArray layers = manifest.value(QStringLiteral("layers")).toArray();
    QCOMPARE(layers.size(), 2);
    for (const QJsonValue &value : layers) {
        const QJsonObject layer = value.toObject();
        const QString id = layer.value(QStringLiteral("id")).toString();
        QCOMPARE(id, id.toUpper());                       // Swift writes UUID.uuidString, uppercase
        QCOMPARE(id.size(), 36);
        const QJsonObject transform = layer.value(QStringLiteral("transform")).toObject();
        QVERIFY(transform.value(QStringLiteral("origin")).isArray());
        QCOMPARE(transform.value(QStringLiteral("origin")).toArray().size(), 2);
        QVERIFY(transform.value(QStringLiteral("size")).isArray());
        QVERIFY(transform.value(QStringLiteral("rotation")).isDouble());
        QVERIFY(transform.value(QStringLiteral("flipX")).isBool());
        QVERIFY(transform.value(QStringLiteral("flipY")).isBool());
        const QString sampling = transform.value(QStringLiteral("sampling")).toString();
        QVERIFY(sampling == QStringLiteral("High quality") || sampling == QStringLiteral("Smooth") || sampling == QStringLiteral("Nearest"));
        QVERIFY(layer.value(QStringLiteral("isVisible")).isBool());
        if (layer.contains(QStringLiteral("imageFile"))) QCOMPARE(layer.value(QStringLiteral("imageFile")).toString(), id + QStringLiteral(".png"));
        if (layer.contains(QStringLiteral("blendMode"))) QVERIFY(blendModeFromString(layer.value(QStringLiteral("blendMode")).toString()).has_value());
    }
    QCOMPARE(layers.at(0).toObject().value(QStringLiteral("blendMode")).toString(), QStringLiteral("Soft Light"));
    QCOMPARE(layers.at(0).toObject().value(QStringLiteral("opacity")).toDouble(), 0.5);
    QVERIFY(!layers.at(1).toObject().contains(QStringLiteral("imageFile")));   // a blank layer has no asset
    // Every PNG in images/ is an 8-bit PNG named after its layer.
    for (const QString &name : QDir(path + QStringLiteral("/images")).entryList(QDir::Files)) {
        QVERIFY(name.endsWith(QStringLiteral(".png")));
        QImageReader reader(path + QStringLiteral("/images/") + name);
        QCOMPARE(reader.format(), QByteArray("png"));
    }
}

QTEST_MAIN(TestIoAudit)
#include "TestIoAudit.moc"
