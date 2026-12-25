// What a full audit against macOS Compositor 1.9.3 found missing from CompositorLX 0.9.3, each tested as macOS has it.
#include "core/EditorSession.h"
#include "core/UpdateCheck.h"
#include "io/GifIO.h"
#include "ui/CanvasWidget.h"
#include "ui/ColorPickerDialog.h"
#include "ui/MainWindow.h"
#include "ui/SegmentedControl.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QMenu>
#include <QGraphicsPixmapItem>
#include <QGraphicsView>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

using namespace compositor;

namespace {
// Three 8 × 8 frames, red, green and blue, held 40, 80 and 120 ms.
QByteArray gifBytes()
{
    return QByteArray::fromBase64("R0lGODlhCAAIAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQIBAAAACwAAAAACAAIAAAIDwABCBxIsKDBgwgTKkwYEAAh+QQICAAAACwAAAAACAAIAIEAgAAAAAAAAAAAAAAIDwABCBxIsKDBgwgTKkwYEAAh+QQIDAAAACwAAAAACAAIAIEAAP8AAAAAAAAAAAAIDwABCBxIsKDBgwgTKkwYEAA7");
}
QString writeFixture(const QTemporaryDir &dir, const QString &name = QStringLiteral("Colors.gif"))
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (file.open(QIODevice::WriteOnly)) file.write(gifBytes());
    return path;
}
// Runs `check` on the first dialog shown after `open` is called, then closes it.
bool withDialog(QWidget &window, const std::function<void()> &open, const std::function<void(QDialog &)> &check, int delay = 300)
{
    bool seen = false;
    QTimer::singleShot(delay, &window, [&] {
        for (QWidget *top : QApplication::topLevelWidgets())
            if (auto *dialog = qobject_cast<QDialog *>(top); dialog && dialog->isVisible() && static_cast<QWidget *>(dialog) != &window) {
                seen = true; check(*dialog); dialog->reject(); return;
            }
    });
    open();
    QCoreApplication::processEvents();
    return seen;
}
} // namespace

class TestParityAudit : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("CompositorTests"));
        QCoreApplication::setApplicationName(QStringLiteral("ParityAuditTests"));
        QSettings().clear();
    }

    // ---- Export As › GIF plays the file it will write (mac ExportAsSheet, GIFPreviewPlayback) -----------------------
    void aGifIsEncodedInMemoryAsItIsWritten()
    {
        QTemporaryDir dir;
        EditorSession session;
        QVERIFY(session.insertGif(writeFixture(dir)));
        QString error;
        QVector<QPair<int, int>> heard;
        const auto encoded = GifIO::encode(*session.document(), {16, 16}, true, true, &error, [&](int done, int total) { heard.append({done, total}); return true; });
        QVERIFY2(encoded, qPrintable(error));
        const QString path = dir.filePath(QStringLiteral("out.gif"));
        QVERIFY(GifIO::write(*session.document(), path, {16, 16}, true, true, &error));
        QFile written(path);
        QVERIFY(written.open(QIODevice::ReadOnly));
        QCOMPARE(written.readAll(), *encoded);
        // Each frame is reported as it starts, then the end.
        QCOMPARE(heard.size(), 4);
        QCOMPARE(heard.first(), qMakePair(0, 3));
        QCOMPARE(heard.last(), qMakePair(3, 3));
        // Refusing a frame stops it, with nothing returned.
        QVERIFY(!GifIO::encode(*session.document(), {16, 16}, true, true, &error, [](int done, int) { return done < 1; }));
    }

    void exportAsPlaysTheGifItWillWrite()
    {
        MainWindow window;
        window.resize(1200, 800);
        window.show();
        QTemporaryDir dir;
        QVERIFY(window.receiveFiles({writeFixture(dir)}));
        window.syncDocumentViews();
        QAction *exportAs = window.findChild<QAction *>(QStringLiteral("commandExportAs"));
        QVERIFY(exportAs && exportAs->isEnabled());
        const bool seen = withDialog(window, [&] { exportAs->trigger(); }, [](QDialog &dialog) {
            auto *format = dialog.findChild<QComboBox *>(QStringLiteral("exportFormat"));
            QVERIFY(format);
            format->setCurrentIndex(format->findText(QStringLiteral("GIF")));
            auto *play = dialog.findChild<QPushButton *>(QStringLiteral("exportGifPlay"));
            QVERIFY(play);
            QTRY_VERIFY_WITH_TIMEOUT(play->isVisible(), 5000);
            auto *summary = dialog.findChild<QLabel *>(QStringLiteral("exportSummary"));
            QVERIFY(summary->text().startsWith(QStringLiteral("Up to 256 colors · sRGB")));
            QVERIFY2(summary->text().contains(QRegularExpression(QStringLiteral("\\d+ (bytes|KB|KiB)"))), qPrintable(summary->text()));
            QVERIFY(dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->isEnabled());
            QCOMPARE(play->toolTip(), QStringLiteral("Pause the animation preview."));
            // The preview moves through the frames: red, green, blue.
            auto *view = dialog.findChild<QGraphicsView *>(QStringLiteral("exportPreview"));
            const auto shownColor = [view] {
                for (QGraphicsItem *item : view->scene()->items())
                    if (auto *pixmap = dynamic_cast<QGraphicsPixmapItem *>(item)) return pixmap->pixmap().toImage().pixelColor(4, 4);
                return QColor();
            };
            QSet<QRgb> colors;
            QElapsedTimer clock; clock.start();
            while (clock.elapsed() < 700 && colors.size() < 3) { colors.insert(shownColor().rgb()); QTest::qWait(10); }
            QVERIFY2(colors.size() >= 2, "the preview animates");
            // Pausing holds the frame.
            play->click();
            QCOMPARE(play->toolTip(), QStringLiteral("Play the animation preview."));
            const QRgb held = shownColor().rgb();
            QTest::qWait(300);
            QCOMPARE(shownColor().rgb(), held);
        }, 400);
        QVERIFY(seen);
    }
    // ---- Updates: checked automatically once a day unless turned off, a version can be skipped (mac Sparkle) ----------
    void updatesAreCheckedOnMacOSsSchedule()
    {
        const QDateTime now = QDateTime::currentDateTimeUtc();
        QVERIFY(UpdateCheck::isDue({}, now));
        QVERIFY(!UpdateCheck::isDue(now.addSecs(-3600), now));
        QVERIFY(UpdateCheck::isDue(now.addSecs(-24 * 3600), now));
        QVERIFY(UpdateCheck::isDue(now.addSecs(3600), now));   // a clock set back
        QVERIFY(UpdateCheck::offers(QStringLiteral("v0.9.4"), QStringLiteral("0.9.3"), {}, false));
        QVERIFY(UpdateCheck::offers(QStringLiteral("v0.9.3.1"), QStringLiteral("0.9.3"), {}, false));
        QVERIFY(!UpdateCheck::offers(QStringLiteral("v0.9.3"), QStringLiteral("0.9.3"), {}, true));
        QVERIFY(!UpdateCheck::offers(QStringLiteral("v0.9.2"), QStringLiteral("0.9.3"), {}, true));
        // Skipped: not offered by itself, offered again when asked, and a later version is offered.
        QVERIFY(!UpdateCheck::offers(QStringLiteral("v0.9.4"), QStringLiteral("0.9.3"), QStringLiteral("v0.9.4"), false));
        QVERIFY(UpdateCheck::offers(QStringLiteral("v0.9.4"), QStringLiteral("0.9.3"), QStringLiteral("v0.9.4"), true));
        QVERIFY(UpdateCheck::offers(QStringLiteral("v0.9.5"), QStringLiteral("0.9.3"), QStringLiteral("v0.9.4"), false));
        // What's new: the notes' list items, plain.
        const QStringList changes = UpdateCheck::changes(QStringLiteral(
            "## What's new\n\nSome intro.\n\n- **MCP control** for [Claude](https://claude.ai)\n* `Export As` plays GIFs\n  - nested\nNot an item"));
        QCOMPARE(changes, (QStringList{QStringLiteral("MCP control for Claude"), QStringLiteral("Export As plays GIFs"), QStringLiteral("nested")}));
        QStringList many; for (int i = 0; i < 20; ++i) many << QStringLiteral("- change %1").arg(i);
        const QStringList limited = UpdateCheck::changes(many.join(QLatin1Char('\n')));
        QCOMPARE(limited.size(), 13);
        QCOMPARE(limited.last(), QStringLiteral("…"));
    }

    void settingsShowLastCheckedAndTheAutomaticSwitch()
    {
        QSettings().remove(QLatin1String(UpdateCheck::automaticKey));
        QSettings().remove(QLatin1String(UpdateCheck::lastCheckedKey));
        MainWindow window;
        window.show();
        const bool seen = withDialog(window, [&] { window.showSettings(3); }, [](QDialog &dialog) {
            auto *last = dialog.findChild<QLabel *>(QStringLiteral("settingsLastChecked"));
            QVERIFY(last);
            QCOMPARE(last->text(), QStringLiteral("Last checked  Never"));
            auto *automatic = dialog.findChild<QCheckBox *>(QStringLiteral("settingsAutomaticUpdates"));
            QVERIFY(automatic);
            QVERIFY(automatic->isChecked());   // on by default, as macOS's Info.plist has it
            automatic->setChecked(false);
            QCOMPARE(QSettings().value(QLatin1String(UpdateCheck::automaticKey)).toBool(), false);
            QVERIFY(dialog.findChild<QPushButton *>(QStringLiteral("settingsCheckForUpdates")));
        });
        QVERIFY(seen);
        QSettings().remove(QLatin1String(UpdateCheck::automaticKey));
    }
    // ---- Filter layers place their points on the canvas (mac EditorCanvas, TransformOverlay) ------------------------
    void filterLayerPointsArePlacedOnTheCanvas()
    {
        MainWindow window;
        window.resize(1200, 800);
        window.show();
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("Points.png"));
        QImage picture(200, 120, QImage::Format_ARGB32); picture.fill(QColor(90, 140, 200)); QVERIFY(picture.save(path));
        QVERIFY(window.receiveFiles({path}));
        window.syncDocumentViews();
        auto *canvas = window.findChild<CanvasWidget *>();
        QVERIFY(canvas);
        const auto addFilterLayer = [&](const QString &kind, const std::function<void(QDialog &)> &check) {
            QAction *menuAction = window.findChild<QAction *>(QStringLiteral("commandNewAdjustment"));
            QVERIFY(menuAction && menuAction->menu());
            emit menuAction->menu()->aboutToShow();
            QAction *add = nullptr;
            for (QAction *candidate : menuAction->menu()->actions()) if (candidate->text() == kind + QStringLiteral("…")) add = candidate;
            QVERIFY2(add, qPrintable(kind));
            QVERIFY(withDialog(window, [&] { add->trigger(); }, check));
        };
        addFilterLayer(QStringLiteral("RGB Split"), [canvas](QDialog &dialog) {
            QVERIFY(!canvas->filterPoint());   // along an angle, nothing to place
            // Shape is a segmented control, and the center has no fields: it is placed on the canvas (mac FilterSheet).
            auto *shape = dialog.findChild<SegmentedControl *>(QStringLiteral("rgbSplitRadial"));
            QVERIFY(shape);
            QVERIFY(dialog.findChild<QDoubleSpinBox *>(QStringLiteral("rgbSplitAngle"))->isVisibleTo(&dialog));
            shape->setCurrentIndex(1);
            QVERIFY(!dialog.findChild<QDoubleSpinBox *>(QStringLiteral("rgbSplitAngle"))->isVisibleTo(&dialog));
            QVERIFY(canvas->filterPoint());
            QCOMPARE(*canvas->filterPoint(), QPointF(100, 60));   // the layer's center
            emit canvas->filterPointMoved(QPointF(30, 40));
            QCOMPARE(*canvas->filterPoint(), QPointF(30, 40));
            shape->setCurrentIndex(0);
            QVERIFY(!canvas->filterPoint());
            shape->setCurrentIndex(1);
            QCOMPARE(*canvas->filterPoint(), QPointF(30, 40));
            shape->setCurrentIndex(0);
        });
        QVERIFY(!canvas->filterPoint());
        addFilterLayer(QStringLiteral("Progressive Blur"), [canvas, &window](QDialog &) {
            QVERIFY(canvas->probeOverlay);
            const auto point = [&](const char *name) {
                const auto p = window.session().activeLayer()->adjustment.value(QStringLiteral("filterLayerSettings")).toObject().value(QLatin1String(name)).toArray();
                return QPointF(p[0].toDouble(), p[1].toDouble());
            };
            // A press away from both ends starts a new line, sharp there; the drag places its blurred end.
            emit canvas->probePressed(QPointF(20, 10));
            emit canvas->probeMoved(QPointF(150, 100), true);
            QCOMPARE(point("progressiveStart"), QPointF(20, 10));
            QCOMPARE(point("progressiveEnd"), QPointF(150, 100));
            // Grabbing near the sharp end moves only it.
            emit canvas->probePressed(QPointF(21, 11));
            emit canvas->probeMoved(QPointF(60, 5), true);
            QCOMPARE(point("progressiveStart"), QPointF(60, 5));
            QCOMPARE(point("progressiveEnd"), QPointF(150, 100));
        });
        QVERIFY(!canvas->probeOverlay);
    }
    // ---- Color pickers over edit panels sample the canvas (mac sampleIntoColorPicker) ---------------------------------
    void anEditPanelsColorPickerSamplesTheCanvas()
    {
        MainWindow window;
        window.resize(1200, 800);
        window.show();
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("Halves.png"));
        QImage picture(200, 120, QImage::Format_ARGB32);
        picture.fill(QColor(30, 60, 220));
        { QPainter painter(&picture); painter.fillRect(0, 0, 100, 120, QColor(220, 40, 30)); }
        QVERIFY(picture.save(path));
        QVERIFY(window.receiveFiles({path}));
        window.syncDocumentViews();
        auto *canvas = window.findChild<CanvasWidget *>();
        QAction *vignette = window.findChild<QAction *>(QStringLiteral("cmdVignette"));
        QVERIFY(vignette && vignette->isEnabled());
        const auto viewPoint = [canvas](QPointF document) { return (canvas->canvasRect().topLeft() + document * canvas->zoom()).toPoint(); };
        QVERIFY(withDialog(window, [&] { vignette->trigger(); }, [&](QDialog &panel) {
            auto *color = panel.findChild<QPushButton *>(QStringLiteral("vignetteColor"));
            QVERIFY(color);
            QColor sampledLeft, sampledRight;
            bool hinted = false, sampling = false;
            QTimer::singleShot(250, &panel, [&] {
                ColorPickerDialog *picker = nullptr;
                for (QWidget *top : QApplication::topLevelWidgets()) if (auto *candidate = qobject_cast<ColorPickerDialog *>(top); candidate && candidate->isVisible()) picker = candidate;
                if (!picker) return;
                hinted = picker->findChild<QLabel *>(QStringLiteral("colorPickerHint"))->isVisibleTo(picker);
                sampling = canvas->pickerSampling();
                QTest::mouseClick(canvas, Qt::LeftButton, {}, viewPoint({20, 60}));
                sampledLeft = picker->currentColor();
                QTest::mouseClick(canvas, Qt::LeftButton, {}, viewPoint({180, 60}));
                sampledRight = picker->currentColor();
                picker->reject();
            });
            color->click();
            QVERIFY(hinted);
            QVERIFY(sampling);
            QVERIFY(!canvas->pickerSampling());
            // The vignette's preview darkens the corners, not the middle row sampled here.
            QVERIFY2(sampledLeft.red() > 180 && sampledLeft.blue() < 80, qPrintable(sampledLeft.name()));
            QVERIFY2(sampledRight.blue() > 180 && sampledRight.red() < 80, qPrintable(sampledRight.name()));
        }));
    }
    // ---- Curves shows a point's values only while one is chosen (mac CurvesControls) ---------------------------------
    void curvesShowNoValuesWithoutAPoint()
    {
        MainWindow window;
        window.resize(1200, 800);
        window.show();
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("Curves.png"));
        QImage picture(120, 80, QImage::Format_ARGB32); picture.fill(QColor(120, 120, 120)); QVERIFY(picture.save(path));
        QVERIFY(window.receiveFiles({path}));
        window.syncDocumentViews();
        QAction *curves = window.findChild<QAction *>(QStringLiteral("cmdCurves"));
        QVERIFY(curves && curves->isEnabled());
        QVERIFY(withDialog(window, [&] { curves->trigger(); }, [](QDialog &dialog) {
            auto *input = dialog.findChild<QSpinBox *>(QStringLiteral("curveInput"));
            auto *output = dialog.findChild<QSpinBox *>(QStringLiteral("curveOutput"));
            auto *graph = dialog.findChild<QWidget *>(QStringLiteral("curvesGraph"));
            QVERIFY(input && output && graph);
            QVERIFY(input->text().isEmpty() && output->text().isEmpty());
            QTest::mouseClick(graph, Qt::LeftButton, {}, graph->rect().center());
            QVERIFY2(!output->text().isEmpty(), "a new point shows its values");
            auto *channel = dialog.findChild<QComboBox *>(QStringLiteral("curvesChannel"));
            channel->setCurrentIndex(1);
            QVERIFY(input->text().isEmpty() && output->text().isEmpty());
        }));
    }
};

QTEST_MAIN(TestParityAudit)
#include "TestParityAudit.moc"
