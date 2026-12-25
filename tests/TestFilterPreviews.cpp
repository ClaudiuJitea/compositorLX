// A filter previews on a copy of the layer no larger than 2048 pixels a side, its lengths scaled with it, and is made at full
// size on OK (mac FilterEdit.previewLimit, FilterJob.scale). The numbers here are what the two look like next to each other.

#include "core/EditorSession.h"
#include "rendering/DeepImage.h"
#include "rendering/LayerRenderer.h"
#include "rendering/RgbSplit.h"
#include "rendering/RimLight.h"
#include "ui/CanvasWidget.h"
#include "ui/MainWindow.h"

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QPainter>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QtTest>
#include <cmath>

using namespace compositor;

class TestFilterPreviews : public QObject {
    Q_OBJECT

    // Soft shapes with some edges and light in them: what a filter does shows, and halving it loses little.
    static QImage picture(int width, int height)
    {
        QImage image(width, height, QImage::Format_RGBA8888_Premultiplied);
        QLinearGradient sky(0, 0, width * .3, height);
        sky.setColorAt(0, QColor(40, 70, 120)); sky.setColorAt(.6, QColor(190, 150, 110)); sky.setColorAt(1, QColor(60, 50, 45));
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(image.rect(), sky);
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 40; ++i) {
            p.setBrush(QColor::fromHsv(i * 47 % 360, 90 + i * 31 % 160, 60 + i * 53 % 195));
            p.drawEllipse(QPointF((i * 137) % 100 * width / 100.0, (i * 71) % 100 * height / 100.0), width * (.02 + i % 5 * .012), height * (.03 + i % 4 * .015));
        }
        return image;
    }
    static EditorSession session(const QImage &image, double shown = 1, QPointF at = {})
    {
        EditorSession s;
        s.createDocument(int(image.width() * shown + at.x() * 2), int(image.height() * shown + at.y() * 2));
        s.insertImage(image, QStringLiteral("Picture"));
        Layer &layer = s.document()->layers[s.document()->layers.size() - 1];
        layer.transform.origin = at;
        layer.transform.size = QSizeF(image.size()) * shown;
        return s;
    }
    static QImage drawn(const EditorSession &s, QSize size)
    {
        return LayerRenderer::flattened(*s.document()).scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
            .convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    }
    static double difference(const QImage &a, const QImage &b)
    {
        double sum = 0;
        for (int y = 0; y < a.height(); ++y) for (int x = 0; x < a.width() * 4; ++x) sum += std::abs(int(a.constScanLine(y)[x]) - int(b.constScanLine(y)[x]));
        return sum / (a.width() * 4.0 * a.height());
    }
    static std::unique_ptr<MainWindow> window(const QImage &image)
    {
        auto made = std::make_unique<MainWindow>();
        made->resize(1300, 850);
        made->show();
        if (!QTest::qWaitForWindowExposed(made.get())) qWarning("the window isn't shown");
        made->session().createDocument(image.width(), image.height());
        made->session().insertImage(image, QStringLiteral("Picture"));
        made->syncDocumentViews();
        return made;
    }
    static QDialog *panel(MainWindow &window)
    {
        for (QDialog *dialog : window.findChildren<QDialog *>()) if (dialog->isVisible() && dialog->property("compositorFloatingEditor").toBool()) return dialog;
        return nullptr;
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("compositor-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("filter-previews"));
        QSettings().clear();
        MainWindow::setMessageDialogHook([](const QString &title, const QString &text) -> std::optional<QMessageBox::StandardButton> {
            qWarning("message: %s | %s", qPrintable(title), qPrintable(text));
            return QMessageBox::Discard;
        });
    }
    void cleanupTestCase() { MainWindow::setMessageDialogHook(nullptr); }

    // Each filter on a third-size copy, its lengths taken at that scale, looks as it does at full size.
    void aReducedPreviewLooksLikeTheResult_data()
    {
        QTest::addColumn<int>("filter");
        int i = 0;
        for (const char *name : {"Gaussian Blur", "Gaussian Blur, transparency kept", "Motion Blur", "Progressive Blur", "RGB Split", "RGB Split, radial",
                                 "RGB Split, blurred", "Bloom", "Bloom, threshold", "Tonal Contrast", "Sharpen", "Reduce Noise", "Vignette", "Lens Correction", "Lens Effects"})
            QTest::newRow(name) << i++;
    }
    void aReducedPreviewLooksLikeTheResult()
    {
        QFETCH(int, filter);
        constexpr double share = 1 / 3.0;
        const QImage whole = picture(1500, 1050), small = whole.scaled(500, 350, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const auto apply = [&](EditorSession &s) {
            switch (filter) {
            case 0: return s.applyGaussianBlur(18, false);
            case 1: return s.applyGaussianBlur(18, true);
            case 2: return s.applyMotionBlur(30, 90);
            case 3: { ProgressiveBlurSettings b; b.to = 30; b.start = {600, 100}; b.end = {600, 1100}; return s.applyProgressiveBlur(b); }
            case 4: { RgbSplitSettings r; r.distance = 60; r.angle = 25; return s.applyRgbSplit(r); }
            case 5: { RgbSplitSettings r; r.distance = 60; r.radial = true; r.center = {800, 600}; r.reach = 900; return s.applyRgbSplit(r); }
            case 6: { RgbSplitSettings r; r.distance = 60; r.blur = 80; r.angle = -40; return s.applyRgbSplit(r); }
            case 7: return s.applyBloomGlow(60, 30, 0);
            case 8: return s.applyBloomGlow(80, 30, 55);
            case 9: return s.applyTonalContrast(80, 24, 50, 60, 40);
            case 10: return s.applySharpen({150, 9});
            case 11: return s.applyReduceNoise({50, 50, 50});
            case 12: return s.applyVignette(70, Qt::black, 40, 60, 60, 20);
            case 13: return s.distortActiveLayer(45);
            default: { LensEffectSettings l; l.effect = LensEffect::AnamorphicFlare; return s.applyLensEffects(l); }
            }
        };
        EditorSession full = session(whole, 1, {60, 40}), reduced = session(small, 3, {60, 40});
        const QSize look(405, 283);
        const QImage before = drawn(full, look);
        reduced.setFilterScale(share);
        QVERIFY(apply(full));
        QVERIFY(apply(reduced));
        const QImage made = drawn(full, look), preview = drawn(reduced, look);
        const double off = difference(made, preview), changed = difference(made, before);
        qInfo("differs by %.2f levels; the filter changes %.2f", off, changed);
        QVERIFY2(off < 1.6, qPrintable(QString::number(off)));
        // Noise reduction and a flare change little here; the rest far more than the copy does.
        if (filter != 11 && filter != 14) QVERIFY(changed > off * 2);
        // Placed where the full result is, room for a blur included.
        const LayerTransform a = full.activeLayer()->transform, b = reduced.activeLayer()->transform;
        QVERIFY(std::abs(a.origin.x() - b.origin.x()) <= 12 && std::abs(a.size.width() - b.size.width()) <= 24);
    }

    // Angles turn counterclockwise: at 90° red lands above and blue below; at 0° red to the right.
    void rgbSplitTurnsCounterclockwise()
    {
        QImage dot(121, 121, QImage::Format_RGBA8888_Premultiplied);
        dot.fill(Qt::black);
        for (int y = 57; y < 64; ++y) for (int x = 57; x < 64; ++x) dot.setPixelColor(x, y, Qt::white);
        const auto balance = [](const QImage &image, QPoint by) {
            const QColor c = image.pixelColor(QPoint(60, 60) + by);
            return c.red() - c.blue();
        };
        for (const auto backend : {RgbSplitBackend::Cpu, RgbSplitBackend::Auto}) {
            for (const double blur : {0.0, 6.0}) {
                RgbSplitSettings s; s.distance = 30; s.blur = blur; s.angle = 90;
                const QImage up = s.apply(dot, 0, backend);
                QVERIFY(balance(up, {0, -20}) > 10 && balance(up, {0, 20}) < -10);
                s.angle = 0;
                const QImage right = s.apply(dot, 0, backend);
                QVERIFY(balance(right, {20, 0}) > 10 && balance(right, {-20, 0}) < -10);
            }
        }
    }
    // Rim Light too: 90° comes from above, 0° from the right.
    void rimLightsComeFromTheirAngle()
    {
        QImage image(240, 240, QImage::Format_RGBA8888_Premultiplied), mask(240, 240, QImage::Format_Grayscale8);
        image.fill(QColor(70, 70, 70)); mask.fill(0);
        for (int y = 0; y < 240; ++y) for (int x = 0; x < 240; ++x) if (std::hypot(x - 119.5, y - 119.5) < 70) mask.scanLine(y)[x] = 255;
        RimLightSettings s;
        s.lights = {RimLight{}};
        s.lights[0].strength = 100; s.lights[0].color = Qt::white; s.lights[0].width = 60;
        const auto side = [&](const QImage &lit, QPoint middle) {
            int sum = 0;
            for (int y = -8; y <= 8; ++y) for (int x = -8; x <= 8; ++x) sum += lit.pixelColor(middle + QPoint(x, y)).green();
            return sum;
        };
        s.lights[0].angle = 90;
        const QImage above = RimLighting::applyWithSubject(image, mask, s, RenderBackend::Cpu, nullptr);
        QVERIFY(side(above, {120, 60}) > side(above, {120, 180}) * 1.1);
        s.lights[0].angle = 0;
        const QImage right = RimLighting::applyWithSubject(image, mask, s, RenderBackend::Cpu, nullptr);
        QVERIFY(side(right, {180, 120}) > side(right, {60, 120}) * 1.1);
    }
    // Radial's reach and center are the document's: a layer shown at another size splits as far as one that isn't.
    void radialSplitReachesInTheDocument()
    {
        const QImage whole = picture(600, 420), twice = whole.scaled(1200, 840, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        RgbSplitSettings s; s.distance = 40; s.radial = true; s.center = {300, 210}; s.reach = 250;
        EditorSession plain = session(whole), shrunk = session(twice, .5);
        QVERIFY(plain.applyRgbSplit(s));
        s.distance = 80;   // in the layer's own pixels
        QVERIFY(shrunk.applyRgbSplit(s));
        const double off = difference(drawn(plain, {300, 210}), drawn(shrunk, {300, 210}));
        QVERIFY2(off < 1.6, qPrintable(QString::number(off)));
    }

    // In the window: the layer shown while a slider moves is a copy within 2048 pixels, in the layer's own place; OK makes the
    // filter from every pixel, as one step; Cancel puts the layer back as it was.
    void thePanelPreviewsACopyAndOkMakesTheWhole()
    {
        const QImage image = picture(4200, 2800);
        const auto made = window(image);
        EditorSession &s = made->session();
        const QUuid id = s.activeLayer()->id;
        const auto layer = [&]() -> const Layer & { return *std::find_if(s.document()->layers.begin(), s.document()->layers.end(), [&](const Layer &l) { return l.id == id; }); };
        const int steps = s.history().undoCount();
        QSize shown; QRectF place; bool editing = false; double took = 0, over = 0;
        const auto run = [&](bool accept) {
            QAction *action = made->findChild<QAction *>(QStringLiteral("cmdGaussianBlur"));
            QVERIFY(action);
            QTRY_VERIFY(action->isEnabled());
            QTimer::singleShot(0, made.get(), [&, accept] {
                QTRY_VERIFY(panel(*made));
                QDialog *dialog = panel(*made);
                auto *radius = dialog->findChild<QDoubleSpinBox *>(QStringLiteral("gaussianBlurRadius"));
                QVERIFY(radius);
                QElapsedTimer clock; clock.start();
                radius->setValue(24);
                QTRY_VERIFY_WITH_TIMEOUT(layer().image.cacheKey() != image.cacheKey() && std::max(layer().image.width(), layer().image.height()) <= 2048, 20000);
                took = clock.elapsed();
                QTest::qWait(300);
                shown = layer().image.size(); place = QRectF(layer().transform.origin, layer().transform.size); editing = s.isEditing();
                clock.restart();
                if (accept) dialog->accept(); else dialog->reject();
                over = clock.elapsed();
            });
            action->trigger();
        };
        run(false);
        QVERIFY(shown.width() <= 2048 && shown.width() > 1900);
        QVERIFY(editing);   // so autosave leaves the document alone
        QCOMPARE(layer().image.size(), image.size());
        QCOMPARE(layer().image, s.activeLayer()->image);
        QCOMPARE(s.history().undoCount(), steps);
        QVERIFY(!s.isEditing());

        run(true);
        qInfo("first preview after %.0f ms", took);
        Q_UNUSED(over);
        QCOMPARE(s.history().undoCount(), steps + 1);
        EditorSession direct = session(image);
        QVERIFY(direct.applyGaussianBlur(24, false));
        QCOMPARE(layer().image.size(), direct.activeLayer()->image.size());
        QVERIFY(difference(layer().image, direct.activeLayer()->image) < .01);
        QVERIFY(std::abs(place.width() - layer().transform.size.width()) < 6 && std::abs(place.x() - layer().transform.origin.x()) < 6);
        s.undo();
        QCOMPARE(layer().image.size(), image.size());
        s.markSaved();
    }

    // Grain's spacing would change with the size, so it previews every pixel (mac FilterEdit.prepared).
    void patternsPreviewAtFullSize()
    {
        const QImage image = picture(2600, 1000);
        const auto made = window(image);
        EditorSession &s = made->session();
        QSize shown;
        QTimer::singleShot(0, made.get(), [&] {
            QTRY_VERIFY(panel(*made));
            QDialog *dialog = panel(*made);
            for (auto *box : dialog->findChildren<QDoubleSpinBox *>()) box->setValue(box->value() + 3);
            QTRY_VERIFY_WITH_TIMEOUT(s.activeLayer()->image.cacheKey() != image.cacheKey(), 20000);
            shown = s.activeLayer()->image.size();
            dialog->reject();
        });
        made->findChild<QAction *>(QStringLiteral("cmdAddNoise"))->trigger();
        QCOMPARE(shown, image.size());
        s.markSaved();
    }

    // Light past white stays in an HDR layer's preview copy, and effects keep their size over one.
    void copiesKeepHdrLightAndEffectSizes()
    {
        const auto made = window(picture(320, 200));
        Layer layer;
        layer.id = QUuid::createUuid();
        QImage hdr(3000, 1500, QImage::Format_RGBA32FPx4_Premultiplied);
        for (int y = 0; y < hdr.height(); ++y) { auto *p = reinterpret_cast<float *>(hdr.scanLine(y)); for (int x = 0; x < hdr.width(); ++x) { p[x * 4] = 4; p[x * 4 + 1] = 2; p[x * 4 + 2] = .5f; p[x * 4 + 3] = 1; } }
        layer.image = hdr.convertToFormat(QImage::Format_RGBA16FPx4_Premultiplied);
        layer.transform.size = layer.image.size();
        const Layer copy = made->previewSource(layer, MainWindow::previewLimit);
        QCOMPARE(copy.image.size(), QSize(2048, 1024));
        QVERIFY(DeepImage::isHDR(copy.image));
        const QImage back = DeepImage::floating(copy.image);
        const auto *p = reinterpret_cast<const float *>(back.constScanLine(500)) + 1000 * 4;
        QVERIFY(std::abs(p[0] - 4) < .02 && std::abs(p[1] - 2) < .02 && std::abs(p[2] - .5) < .02);
        QCOMPARE(made->previewSource(layer, MainWindow::fullSizePreview).image.size(), layer.image.size());
        QCOMPARE(made->previewSource(layer, MainWindow::lookupPreviewLimit).image.size(), layer.image.size());
        // Kept while the same layer is previewed, so a subject or depth found in it is found once.
        QCOMPARE(made->previewSource(layer, MainWindow::previewLimit).image.cacheKey(), copy.image.cacheKey());
        made->session().markSaved();
    }
};

QTEST_MAIN(TestFilterPreviews)
#include "TestFilterPreviews.moc"
