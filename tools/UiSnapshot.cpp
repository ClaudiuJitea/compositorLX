// Developer tool: renders the main window offscreen under several tools and writes PNGs, so UI polish is judged on
// what is actually drawn.   QT_QPA_PLATFORM=offscreen ui_snapshot <output-dir> [device-pixel-ratio]
#include "core/EditorSession.h"
#include "ui/EditorStyle.h"
#include "ui/CanvasWidget.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QAbstractItemView>
#include <QPainter>
#include <QTest>
#include <QToolButton>

using namespace compositor;

static QImage gradientLayer(int w, int h, QColor a, QColor b)
{
    QImage image(w, h, QImage::Format_RGBA8888_Premultiplied);
    QPainter p(&image);
    QLinearGradient g(0, 0, w, h); g.setColorAt(0, a); g.setColorAt(1, b);
    p.fillRect(image.rect(), g);
    return image;
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    if (argc > 2) qputenv("QT_SCALE_FACTOR", argv[2]);
    Q_INIT_RESOURCE(resources);
    QApplication app(argc, argv);
    // Third argument: dark (default), light or system.
    compositor::applyEditorTheme(app, compositor::themeModeFromKey(argc > 3 ? QString::fromLocal8Bit(argv[3]) : QString()));
    QApplication::setOrganizationName(QStringLiteral("ui-snapshot"));
    const QString out = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral(".");
    QDir().mkpath(out);

    MainWindow window;
    window.resize(1600, 900);
    window.show();
    EditorSession &s = window.session();
    s.createDocument(1600, 900, false);
    s.insertImage(gradientLayer(1600, 900, QColor(60, 30, 120), QColor(230, 120, 60)), QStringLiteral("Sky"));
    s.insertImage(gradientLayer(800, 400, QColor(30, 110, 190), QColor(20, 40, 90)), QStringLiteral("Mountains"));
    s.addLayerMask(true, false);
    s.insertImage(gradientLayer(300, 300, QColor(240, 220, 200), QColor(200, 120, 100)), QStringLiteral("Sun"));
    s.addGroup();
    s.addBlankLayer();
    window.syncDocumentViews();
    if (auto *rulers = window.findChild<QAction *>(QStringLiteral("commandShowRulers")); rulers && rulers->isCheckable() && !rulers->isChecked()) rulers->trigger();
    QApplication::processEvents();

    const auto grab = [&](const QString &name) {
        QTest::qWait(400);   // thumbnails and the canvas render in the background
        window.grab().save(QDir(out).filePath(name + QStringLiteral(".png")));
    };
    QAbstractItemView *layerList = nullptr;
    for (auto *candidate : window.findChildren<QAbstractItemView *>()) if (candidate->objectName() == QLatin1String("layerList") || candidate->model()->metaObject()->className() == QLatin1String("compositor::LayerListModel")) { layerList = candidate; break; }
    if (auto *view = layerList; view && view->model()) {
        for (int row = 0; row < view->model()->rowCount(); ++row) {
            const QIcon icon = qvariant_cast<QIcon>(view->model()->index(row, 0).data(Qt::DecorationRole));
            qInfo() << "row" << row << view->model()->index(row, 0).data().toString() << "icon null:" << icon.isNull()
                    << "sizes:" << icon.availableSizes();
            if (!icon.isNull()) icon.pixmap(36, 36).save(QDir(out).filePath(QStringLiteral("thumb-%1.png").arg(row)));
        }
    }
    const auto rail = window.findChild<QWidget *>(QStringLiteral("toolRail"));
    const auto buttons = rail ? rail->findChildren<QToolButton *>() : QList<QToolButton *>();
    const std::pair<int, const char *> tools[] = {{0, "move"}, {1, "marquee"}, {4, "crop"}, {5, "brush"}, {8, "blur"}, {9, "gradient"}, {10, "shape"}, {11, "type"}, {14, "zoom"}};
    for (const auto &[index, name] : tools) {
        if (index < buttons.size()) buttons.at(index)->click();
        grab(QStringLiteral("tool-") + QLatin1String(name));
    }
    // A mask targeted with the Brush: the black/white mask palette control.
    for (const Layer &layer : s.document()->layers)
        if (layer.name == QLatin1String("Mountains")) { s.selectLayer(layer.id); s.selectMaskTarget(true); break; }
    window.syncDocumentViews();
    if (5 < buttons.size()) buttons.at(5)->click();
    grab(QStringLiteral("brush-on-mask"));
    // Effects and live text on other layers.
    for (const Layer &layer : s.document()->layers)
        if (layer.name == QLatin1String("Sun")) { s.selectLayer(layer.id); s.selectMaskTarget(false); s.addLayerEffect(layer.id, LayerEffectKind::DropShadow); s.addLayerEffect(layer.id, LayerEffectKind::Stroke); break; }
    TextStyle text; text.content = QStringLiteral("CompositorLX"); text.fontName = QStringLiteral("Helvetica"); text.fontSize = 96; text.red = text.green = text.blue = 1;
    s.addText(text, QRectF(120, 120, 900, 200), false, false, false, false);
    window.syncDocumentViews();
    if (0 < buttons.size()) buttons.at(0)->click();
    grab(QStringLiteral("layers-effects-text"));
    // The Layers panel's search, open on a name, and its kind menu.
    if (auto *search = window.findChild<QToolButton *>(QStringLiteral("layerSearchButton"))) search->click();
    if (auto *field = window.findChild<QLineEdit *>(QStringLiteral("layerSearch"))) field->setText(QStringLiteral("s"));
    grab(QStringLiteral("layers-search"));
    if (auto *field = window.findChild<QLineEdit *>(QStringLiteral("layerSearch"))) field->clear();
    if (auto *search = window.findChild<QToolButton *>(QStringLiteral("layerSearchButton"))) search->click();
    // A GIF layer and its timeline under the canvas: three 8 × 8 frames, red, green and blue.
    {
        QTemporaryDir dir; const QString path = dir.filePath(QStringLiteral("Colors.gif")); QFile file(path);
        if (file.open(QIODevice::WriteOnly)) { file.write(QByteArray::fromBase64("R0lGODlhCAAIAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQIBAAAACwAAAAACAAIAAAIDwABCBxIsKDBgwgTKkwYEAAh+QQICAAAACwAAAAACAAIAIEAgAAAAAAAAAAAAAAIDwABCBxIsKDBgwgTKkwYEAAh+QQIDAAAACwAAAAACAAIAIEAAP8AAAAAAAAAAAAIDwABCBxIsKDBgwgTKkwYEAA7")); file.close(); }
        if (s.insertGif(path, QPointF(800, 450))) { s.duplicateGifFrame(); window.syncDocumentViews(); grab(QStringLiteral("gif-timeline")); s.undo(); s.undo(); window.syncDocumentViews(); }
    }
    // A movie layer and its bar under the canvas (the test fixture with sound, when the source tree is at hand).
    {
        const QString clip = QStringLiteral(COMPOSITOR_SOURCE_DIR "/tests/fixtures/movies/sound.mp4");
        if (QFile::exists(clip) && s.insertMovie(clip, QPointF(800, 450))) {
            Layer *movie = s.activeLayer(); movie->transform.size = QSizeF(640, 480); movie->transform.origin = QPointF(480, 210);
            window.syncDocumentViews(); grab(QStringLiteral("movie-timeline")); s.undo(); window.syncDocumentViews();
        }
    }
    // Dialogs: open each through its menu action, grab it while it runs, close it.
    for (const Layer &layer : s.document()->layers) if (layer.name == QLatin1String("Sky")) { s.selectLayer(layer.id); s.selectMaskTarget(false); break; }
    s.deselect();
    window.syncDocumentViews();
    const char *dialogs[] = {"commandGridSettings", "commandColorRange", "cmdDither", "cmdLensEffects", "cmdLevels", "cmdCurves", "cmdHueSaturation", "cmdGaussianBlur", "cmdCameraRaw", "cmdBlackWhite", "cmdCanvasSize", "cmdImageSize",
                             "commandExportAs", "cmdBloom"};
    for (const char *name : dialogs) {
        QAction *action = window.findChild<QAction *>(QLatin1String(name));
        if (!action) { qWarning() << "no action" << name; continue; }
        QTimer::singleShot(1200, [&, name] {
            QWidget *dialog = nullptr;
            for (QWidget *top : QApplication::topLevelWidgets()) if (top->isVisible() && top != &window && qobject_cast<QDialog *>(top)) dialog = top;
            if (dialog) {
                QTest::qWait(300);
                dialog->grab().save(QDir(out).filePath(QStringLiteral("dialog-") + QLatin1String(name) + QStringLiteral(".png")));
                dialog->close();
            } else qWarning() << "no dialog for" << name;
        });
        action->trigger();
        QApplication::processEvents();
    }
    // Panels found by their menu item's words: the filters of Compositor 1.9.4 to 2.2, and Content-Aware Fill over a selection.
    for (const auto &[text, name] : {std::pair{"Pixelate…", "pixelate"}, {"Retro Print…", "retro-print"}, {"Content-Aware Fill…", "content-aware-fill"}}) {
        QAction *action = nullptr;
        for (QAction *candidate : window.findChildren<QAction *>()) if (candidate->text() == QString::fromUtf8(text)) { action = candidate; break; }
        if (!action) { qWarning() << "no action" << text; continue; }
        if (qstrcmp(name, "content-aware-fill") == 0) { s.setRectangularSelection(QRect(500, 300, 200, 150)); window.syncDocumentViews(); }
        QTimer::singleShot(1200, [&, name] {
            for (QWidget *top : QApplication::topLevelWidgets())
                if (auto *dialog = qobject_cast<QDialog *>(top); dialog && dialog->isVisible()) {
                    QTest::qWait(400);
                    dialog->grab().save(QDir(out).filePath(QStringLiteral("dialog-") + QLatin1String(name) + QStringLiteral(".png")));
                    window.grab().save(QDir(out).filePath(QStringLiteral("canvas-") + QLatin1String(name) + QStringLiteral(".png")));
                    dialog->reject();
                }
        });
        action->trigger();
        QApplication::processEvents();
    }
    s.deselect(); window.syncDocumentViews();
    // Settings › Filters, and the Camera Raw panel's presets.
    QTimer::singleShot(600, [&] {
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
            dialog->grab().save(QDir(out).filePath(QStringLiteral("settings-filters.png")));
            dialog->reject();
        }
    });
    window.showSettings(2);
    // The Move tool's Warp, one point dragged, and the Crop tool's perspective corners.
    if (auto *canvas = window.findChild<CanvasWidget *>()) {
        if (0 < buttons.size()) buttons.at(0)->click();
        canvas->beginWarp();
        QApplication::processEvents();
        const QPoint middle = canvas->canvasRect().center().toPoint(), third(int(canvas->canvasRect().width() / 6), int(canvas->canvasRect().height() / 6));
        QTest::mousePress(canvas, Qt::LeftButton, {}, middle - third);
        QTest::mouseMove(canvas, middle - third + QPoint(-20, -20));
        QTest::mouseMove(canvas, middle - third + QPoint(-60, -50));
        QTest::mouseRelease(canvas, Qt::LeftButton, {}, middle - third + QPoint(-60, -50));
        grab(QStringLiteral("canvas-warp"));
        canvas->resetWarp();
        QTest::keyClick(canvas, Qt::Key_Escape);
        if (4 < buttons.size()) buttons.at(4)->click();
        if (auto *ratio = window.findChild<QComboBox *>(QStringLiteral("cropRatio"))) {
            const int perspective = ratio->findText(QStringLiteral("Perspective"), Qt::MatchStartsWith);
            if (perspective < 0) qWarning() << "no Perspective ratio";
            else { ratio->setCurrentIndex(perspective); emit ratio->activated(perspective); }
        }
        const QRectF full = canvas->canvasRect();
        QTest::mousePress(canvas, Qt::LeftButton, {}, full.center().toPoint() - QPoint(200, 120));
        QTest::mouseMove(canvas, full.center().toPoint());
        QTest::mouseMove(canvas, full.center().toPoint() + QPoint(200, 120));
        QTest::mouseRelease(canvas, Qt::LeftButton, {}, full.center().toPoint() + QPoint(200, 120));
        grab(QStringLiteral("canvas-perspective-crop"));
        QTest::keyClick(canvas, Qt::Key_Escape);
        if (0 < buttons.size()) buttons.at(0)->click();
    }
    // Curves' color channels (mac 37ff76d): Red with its curve bent, then RGB showing the changed red curve behind.
    if (QAction *curves = window.findChild<QAction *>(QStringLiteral("cmdCurves"))) {
        QTimer::singleShot(1200, [&] {
            for (QWidget *top : QApplication::topLevelWidgets()) {
                auto *dialog = qobject_cast<QDialog *>(top);
                auto *channel = dialog && dialog->isVisible() ? dialog->findChild<QComboBox *>(QStringLiteral("curvesChannel")) : nullptr;
                QWidget *graph = channel ? dialog->findChild<QWidget *>(QStringLiteral("curvesGraph")) : nullptr;
                if (!graph) continue;
                channel->setCurrentIndex(1);
                QTest::qWait(200);
                const QPoint from(graph->width() / 2, graph->height() / 2), to(graph->width() / 2 - 10, graph->height() / 4);
                QTest::mousePress(graph, Qt::LeftButton, {}, from);
                QTest::mouseMove(graph, (from + to) / 2);
                QTest::mouseMove(graph, to);
                QTest::mouseRelease(graph, Qt::LeftButton, {}, to);
                QTest::qWait(300);
                dialog->grab().save(QDir(out).filePath(QStringLiteral("dialog-curves-red.png")));
                channel->setCurrentIndex(0);
                QTest::qWait(300);
                dialog->grab().save(QDir(out).filePath(QStringLiteral("dialog-curves-rgb-behind.png")));
                dialog->reject();
            }
        });
        curves->trigger();
        QApplication::processEvents();
    }
    // Progressive Blur's line on the canvas while its panel is open (mac TransformOverlay.drawProgressiveLine).
    if (QAction *progressive = window.findChild<QAction *>(QStringLiteral("cmdProgressiveBlur")); progressive && progressive->isEnabled()) {
        QTimer::singleShot(1200, [&] {
            for (QWidget *top : QApplication::topLevelWidgets())
                if (auto *dialog = qobject_cast<QDialog *>(top); dialog && dialog->isVisible() && dialog->objectName() == QLatin1String("filterLayerDialog")) {
                    QTest::qWait(300);
                    window.grab().save(QDir(out).filePath(QStringLiteral("canvas-progressive-line.png")));
                    dialog->reject();
                }
        });
        progressive->trigger();
        QApplication::processEvents();
    }
    // Panels opened from the menus: the About windows and the selection amount panel (Feather needs a selection).
    s.selectAll(); window.syncDocumentViews();
    const std::pair<const char *, const char *> panels[] = {{"&About CompositorLX", "about"}, {"About &Qt", "aboutQt"}, {"Feather…", "feather"}, {"Rendering…", "rendering"}};
    for (const auto &[text, name] : panels) {
        QAction *action = nullptr;
        for (QAction *candidate : window.findChildren<QAction *>()) if (candidate->text() == QString::fromUtf8(text)) { action = candidate; break; }
        if (!action) { qWarning() << "no action" << text; continue; }
        QTimer::singleShot(800, [&, name] {
            for (QWidget *top : QApplication::topLevelWidgets())
                if (top->isVisible() && (top->objectName() == QLatin1String("messageDialog") || top->objectName() == QLatin1String("selectionAmountPanel"))) {
                    top->grab().save(QDir(out).filePath(QStringLiteral("panel-") + QLatin1String(name) + QStringLiteral(".png")));
                    if (auto *dialog = qobject_cast<QDialog *>(top)) dialog->reject();
                }
        });
        action->trigger();
        QApplication::processEvents();
    }
    // An open menu: the File menu, its first item hovered.
    if (QMenu *file = window.menuBar()->actions().isEmpty() ? nullptr : window.menuBar()->actions().first()->menu()) {
        file->popup(window.mapToGlobal(QPoint(10, 30)));
        QTest::qWait(300);
        for (QAction *action : file->actions()) if (action->isEnabled() && !action->isSeparator()) { file->setActiveAction(action); break; }
        QTest::qWait(100);
        file->grab().save(QDir(out).filePath(QStringLiteral("menu-file.png")));
        file->close();
    }
    // Menu item states side by side: enabled, disabled, checked, hovered, a disabled one with a shortcut.
    {
        QMenu states(&window);
        states.addAction(QStringLiteral("Enabled item"))->setShortcut(QKeySequence(QStringLiteral("Ctrl+L")));
        QAction *disabled = states.addAction(QStringLiteral("Disabled item")); disabled->setShortcut(QKeySequence(QStringLiteral("Ctrl+M"))); disabled->setEnabled(false);
        QAction *checked = states.addAction(QStringLiteral("Checked item")); checked->setCheckable(true); checked->setChecked(true);
        QAction *unchecked = states.addAction(QStringLiteral("Unchecked item")); unchecked->setCheckable(true);
        QAction *hovered = states.addAction(QStringLiteral("Hovered item"));
        states.addAction(QStringLiteral("Disabled again"))->setEnabled(false);
        states.popup(window.mapToGlobal(QPoint(200, 200)));
        QTest::qWait(300); states.setActiveAction(hovered); QTest::qWait(100);
        states.grab().save(QDir(out).filePath(QStringLiteral("menu-states.png")));
        states.close();
    }
    // The unsaved-changes prompt: closing the window with an edited document asks; grab it, then cancel.
    QTimer::singleShot(800, [&] {
        for (QWidget *top : QApplication::topLevelWidgets())
            if (top->isVisible() && top->objectName() == QLatin1String("messageDialog")) {
                top->grab().save(QDir(out).filePath(QStringLiteral("dialog-unsavedChanges.png")));
                if (auto *dialog = qobject_cast<QDialog *>(top)) dialog->reject();
            }
    });
    window.close();
    return 0;
}
