// macOS Compositor 2.0 – 2.2.1 (4ffa040..bc83bd5) in the window: each case names the macOS test it mirrors.
// Rendering and session are in TestUpstream221.cpp, movie export in TestMovieExport.cpp.

#include "core/CameraRawPresets.h"
#include "core/EditorSession.h"
#include "io/CMYK.h"
#include "io/PrintExporter.h"
#include "io/ProjectWriter.h"
#include "ui/CameraRawDialog.h"
#include "ui/CameraRawPresetMenu.h"
#include "ui/CanvasWidget.h"
#include "ui/FilterMenuSettings.h"
#include "ui/MainWindow.h"
#include "ui/PanelUndo.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGraphicsView>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <cmath>

using namespace compositor;

class TestUpstream221Ui : public QObject {
    Q_OBJECT

    static QImage solid(int width, int height, const QColor &color)
    {
        QImage image(width, height, QImage::Format_RGBA8888_Premultiplied);
        image.fill(color);
        return image;
    }
    static bool near(const QPointF &a, const QPointF &b, double by = .6) { return std::abs(a.x() - b.x()) < by && std::abs(a.y() - b.y()) < by; }
    static QString plain(QString text) { return text.remove(QLatin1Char('&')).remove(QStringLiteral("…")); }

    static std::unique_ptr<MainWindow> window(int width, int height)
    {
        auto made = std::make_unique<MainWindow>();
        made->resize(1300, 850);
        made->show();
        if (!QTest::qWaitForWindowActive(made.get())) qWarning("the window isn't active");
        made->session().createDocument(width, height);
        made->syncDocumentViews();
        return made;
    }
    static void drag(CanvasWidget *canvas, const QPointF &from, const QPointF &to, Qt::KeyboardModifiers modifiers = {})
    {
        const QPointF origin = canvas->canvasRect().topLeft();
        const auto at = [&](const QPointF &p) { return origin + p * canvas->zoom(); };
        const auto send = [&](QEvent::Type type, const QPointF &p, Qt::MouseButton button, Qt::MouseButtons buttons) {
            QMouseEvent event(type, p, canvas->mapToGlobal(p), button, buttons, modifiers);
            QCoreApplication::sendEvent(canvas, &event);
        };
        send(QEvent::MouseButtonPress, at(from), Qt::LeftButton, Qt::LeftButton);
        if (from != to) send(QEvent::MouseMove, at(to), Qt::NoButton, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, at(to), Qt::LeftButton, {});
    }
    static QMenu *menu(MainWindow &window, const QString &title)
    {
        for (QAction *action : window.menuBar()->actions()) if (plain(action->text()) == title) return action->menu();
        return nullptr;
    }
    // The titles of a menu, a divider as "-", as it's shown.
    static QStringList titles(QMenu *menu)
    {
        emit menu->aboutToShow();
        QStringList list;
        for (QAction *action : menu->actions()) if (action->isVisible()) list << (action->isSeparator() ? QStringLiteral("-") : plain(action->text()));
        return list;
    }
    // What the command palette lists for `query`: title and whether it can run.
    static QVector<QPair<QString, bool>> search(MainWindow &window, const QString &query, bool run = false)
    {
        QVector<QPair<QString, bool>> found;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            auto *field = dialog->findChild<QLineEdit *>(QStringLiteral("commandSearch"));
            auto *list = dialog->findChild<QListWidget *>(QStringLiteral("commandResults"));
            field->setText(query);
            for (int i = 0; i < list->count(); ++i) found << qMakePair(plain(list->item(i)->text().trimmed()), list->item(i)->flags().testFlag(Qt::ItemIsEnabled));
            if (run) QTest::keyClick(field, Qt::Key_Return); else dialog->reject();
        });
        window.findChild<QAction *>(QStringLiteral("cmdSearchCommands"))->trigger();
        return found;
    }

private slots:
    // Nothing here should ask or complain: a message that does is answered, and says what it was.
    void init()
    {
        MainWindow::setMessageDialogHook([](const QString &title, const QString &text) -> std::optional<QMessageBox::StandardButton> {
            qWarning("message: %s | %s", qPrintable(title), qPrintable(text));
            return QMessageBox::Ok;
        });
    }
    void cleanup() { MainWindow::setMessageDialogHook(nullptr); }

    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("compositor-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("upstream221-ui"));
        QSettings().clear();
        QSettings().setValue(QStringLiteral("moviePlaybackMuted"), true);
    }

    // ---- Warp (TransformPressTests) -----------------------------------------------------------------------------------

    void warpDragsStayPendingAndAltPinsInsteadOfDuplicating()
    {
        const auto made = window(400, 300);
        made->session().insertImage(solid(200, 150, Qt::red), QStringLiteral("Red"));
        made->syncDocumentViews();
        auto *canvas = made->canvas();
        canvas->setZoom(1);
        auto *button = made->findChild<QPushButton *>(QStringLiteral("warpTransform"));
        QVERIFY(button && button->isEnabled());
        button->click();
        QVERIFY(canvas->warp());
        const LayerTransform transform = made->session().activeLayer()->transform;
        const auto points = WarpMesh().controls(transform);
        drag(canvas, points[5], points[5], Qt::AltModifier);
        QCOMPARE(canvas->warp()->pins, QSet<int>{5});
        QCOMPARE(made->session().document()->layers.size(), 1);
        const QPointF end = points[16] + QPointF(20, -30);
        drag(canvas, points[16], end);
        QVERIFY(near(canvas->warp()->controls(transform)[16], end));
        QVERIFY(near(canvas->warp()->controls(transform)[5], points[5]));
        // A pinned one stays where it is until it's let go.
        drag(canvas, points[5], points[5] + QPointF(30, 30));
        QVERIFY(near(canvas->warp()->controls(transform)[5], points[5]));
        drag(canvas, points[5], points[5], Qt::AltModifier);
        drag(canvas, points[5], points[5] + QPointF(12, 9));
        QVERIFY(near(canvas->warp()->controls(transform)[5], points[5] + QPointF(12, 9)));
        // Pending until applied, then one step; Reset gives the flat mesh back.
        QCOMPARE(made->session().activeLayer()->transform, transform);
        const int steps = made->session().history().undoCount();
        auto *apply = made->findChild<QPushButton *>(QStringLiteral("primaryButton"));
        QVERIFY(apply && apply->isVisible());
        apply->click();
        QVERIFY(!canvas->warp());
        QCOMPARE(made->session().history().undoCount(), steps + 1);
        QVERIFY(made->session().activeLayer()->transform.origin.y() < transform.origin.y());
        made->session().undo();
        button->click();
        drag(canvas, points[16], end);
        made->findChild<QPushButton *>(QStringLiteral("warpReset"))->click();
        QVERIFY(canvas->warp() && !canvas->warp()->changed());
        made->findChild<QPushButton *>(QStringLiteral("transformCancel"))->click();
        QVERIFY(!canvas->warp());
        QCOMPARE(made->session().activeLayer()->transform, transform);
        made->session().markSaved();
    }

    void draggingInsideWarpMovesNearbyUnpinnedPoints()
    {
        const auto made = window(400, 300);
        made->session().insertImage(solid(180, 180, Qt::red), QStringLiteral("Red"));
        made->syncDocumentViews();
        auto *canvas = made->canvas();
        canvas->setZoom(1);
        canvas->beginWarp();
        const LayerTransform transform = made->session().activeLayer()->transform;
        const auto original = WarpMesh().controls(transform);
        drag(canvas, original[5], original[5], Qt::AltModifier);
        const QPointF center = transform.center();
        drag(canvas, center, center - QPointF(0, 20));
        const WarpMesh mesh = *canvas->warp();
        const auto moved = mesh.controls(transform);
        for (int i = 0; i < 16; ++i)
            QVERIFY2(near(moved[size_t(i)], original[size_t(i)] + QPointF(0, i == 6 || i == 9 || i == 10 ? -20.0 * 64 / 81 : 0)), qPrintable(QString::number(i)));
        // The center cell has shifted above its original position. Hit its current shape.
        const QPointF now = mesh.grid(transform, 12)[6 * 13 + 6];
        const auto unit = mesh.surfacePoint(now, transform);
        QVERIFY(unit && near(*unit, {.5, .5}, .01));
        QVERIFY(mesh.surfacePoint(transform.origin, transform));
        QVERIFY(!mesh.surfacePoint(QPointF(transform.origin.x() - 15, center.y()), transform));
        made->session().markSaved();
    }

    // ---- Perspective Crop (PerspectiveCropTests) -------------------------------------------------------------------------

    void switchingFromPerspectiveToAnotherRatio()
    {
        const auto made = window(400, 300);
        auto *canvas = made->canvas();
        canvas->setTool(CanvasWidget::Tool::Crop);
        auto *ratio = made->findChild<QComboBox *>(QStringLiteral("cropRatio"));
        QVERIFY(ratio);
        const auto choose = [&](const char *choice) { ratio->setCurrentIndex(ratio->findData(QLatin1String(choice))); };
        for (const auto &[choice, expected] : {std::pair{"1:1", 1.0}, {"4:3", 4.0 / 3}, {"Canvas", 4.0 / 3}}) {
            choose("Perspective");
            QVERIFY(canvas->visibleCropCorners());
            canvas->setCropCorners({QPointF(10, 20), QPointF(250, 5), QPointF(230, 200), QPointF(20, 180)});
            choose(choice);
            QVERIFY(!canvas->visibleCropCorners() && !canvas->cropCorners());
            QVERIFY(canvas->cropRect());
            QVERIFY2(std::abs(canvas->cropRect()->width() / canvas->cropRect()->height() - expected) < .02, choice);
        }
        made->session().markSaved();
    }

    void turningPerspectiveOffKeepsTheCornersBoundsAsTheFrame()
    {
        const auto made = window(200, 100);
        auto *canvas = made->canvas();
        canvas->setTool(CanvasWidget::Tool::Crop);
        auto *ratio = made->findChild<QComboBox *>(QStringLiteral("cropRatio"));
        ratio->setCurrentIndex(ratio->findData(QStringLiteral("Perspective")));
        canvas->setCropCorners({QPointF(20, 10), QPointF(150, 5), QPointF(180, 90), QPointF(10.5, 80)});
        QCOMPARE(*canvas->cropRect(), QRectF(10.5, 5, 169.5, 85));
        // A mirrored shape is ignored.
        canvas->setCropCorners({QPointF(150, 5), QPointF(20, 10), QPointF(10, 80), QPointF(180, 90)});
        QCOMPARE((*canvas->cropCorners())[0], QPointF(20, 10));
        ratio->setCurrentIndex(ratio->findData(QStringLiteral("Free")));
        QVERIFY(!canvas->cropCorners() && !canvas->visibleCropCorners());
        QCOMPARE(*canvas->cropRect(), QRectF(11, 5, 169, 85));
        made->session().markSaved();
    }

    // Corners dragged on the canvas, then Return: the picture comes out upright, in one step.
    void draggedCornersAreCroppedTo()
    {
        const auto made = window(400, 300);
        made->session().insertImage(solid(400, 300, Qt::red), QStringLiteral("Red"));
        made->syncDocumentViews();
        auto *canvas = made->canvas();
        canvas->setZoom(1);
        canvas->setTool(CanvasWidget::Tool::Crop);
        auto *ratio = made->findChild<QComboBox *>(QStringLiteral("cropRatio"));
        ratio->setCurrentIndex(ratio->findData(QStringLiteral("Perspective")));
        drag(canvas, {0, 0}, {80, 40});
        QVERIFY(canvas->cropCorners() && near((*canvas->cropCorners())[0], {80, 40}));
        QCOMPARE((*canvas->cropCorners())[2], QPointF(400, 300));
        // Dragged inside, all four move together.
        drag(canvas, {200, 150}, {190, 145});
        const PerspectiveCrop::Corners corners = *canvas->cropCorners();
        QVERIFY(near(corners[0], {70, 35}, 1.1) || near(corners[0], {80, 40}, 1.1));
        const QSize size = *PerspectiveCrop::size(corners);
        const int steps = made->session().history().undoCount();
        QTest::keyClick(canvas, Qt::Key_Return);
        QCOMPARE(made->session().document()->canvasSize, size);
        QCOMPARE(made->session().history().undoCount(), steps + 1);
        made->session().undo();
        QCOMPARE(made->session().document()->canvasSize, QSize(400, 300));
        made->session().markSaved();
    }

    // ---- Settings › Filters (FilterMenuTests) ------------------------------------------------------------------------------

    void bothMenusRememberTheSameChoices()
    {
        FilterMenuSettings::showAll();
        const auto made = window(24, 24);
        QMenu *filters = menu(*made, QStringLiteral("Filter"));
        QVERIFY(filters);
        const QStringList before = titles(filters);
        for (const QString &name : FilterMenuSettings::layerFilters() + FilterMenuSettings::otherFilters()) QVERIFY2(before.contains(name), qPrintable(name));
        FilterMenuSettings::setVisible(false, QStringLiteral("Bloom / Glow"));
        FilterMenuSettings::setVisible(false, QStringLiteral("Retro Print"));
        made->applyFilterMenus();
        QStringList expected = before;
        expected.removeAll(QStringLiteral("Bloom / Glow"));
        expected.removeAll(QStringLiteral("Retro Print"));
        QCOMPARE(titles(filters), expected);
        // A window opened later lists the same.
        const auto another = window(24, 24);
        QCOMPARE(titles(menu(*another, QStringLiteral("Filter"))), expected);
        // The other half of the setting: New Adjustment Layer.
        QMenu *adjustments = nullptr;
        for (QAction *action : menu(*another, QStringLiteral("Layer"))->actions()) if (action->menu() && plain(action->text()).contains(QStringLiteral("Adjustment"))) adjustments = action->menu();
        QVERIFY(adjustments);
        QVERIFY(!titles(adjustments).contains(QStringLiteral("Bloom / Glow")));
        QVERIFY(titles(adjustments).contains(QStringLiteral("Gaussian Blur")));
        FilterMenuSettings::showAll();
        made->applyFilterMenus();
        QCOMPARE(titles(filters), before);
        made->session().markSaved(); another->session().markSaved();
    }

    void emptyGroupsLeaveNoDivider()
    {
        FilterMenuSettings::showAll();
        const auto made = window(24, 24);
        QMenu *filters = menu(*made, QStringLiteral("Filter"));
        const auto tidy = [&] {
            const QStringList list = titles(filters);
            for (int i = 0; i < list.size(); ++i) if (list[i] == QLatin1String("-") && (i == 0 || i + 1 == list.size() || list[i + 1] == QLatin1String("-"))) return false;
            return true;
        };
        QVERIFY(tidy());
        for (const QString &name : FilterMenuSettings::layerFilters()) FilterMenuSettings::setVisible(false, name);
        made->applyFilterMenus();
        QVERIFY(tidy() && titles(filters).contains(QStringLiteral("Pixelate")));
        for (const QString &name : FilterMenuSettings::otherFilters()) FilterMenuSettings::setVisible(false, name);
        made->applyFilterMenus();
        QVERIFY2(tidy(), qPrintable(titles(filters).join(QLatin1Char('|'))));
        FilterMenuSettings::showAll();
        made->session().markSaved();
    }

    void searchStillRunsHiddenFiltersAndCreatesEditableLayers()
    {
        FilterMenuSettings::showAll();
        FilterMenuSettings::setVisible(false, QStringLiteral("Gaussian Blur"));
        FilterMenuSettings::setVisible(false, QStringLiteral("Retro Print"));
        const auto made = window(24, 24);
        made->session().addBlankLayer();
        made->syncDocumentViews();
        // A blank layer has no pixels to blur. New adjustment layers are still allowed.
        auto found = search(*made, QStringLiteral("gaussian blur"));
        QVERIFY(found.contains(qMakePair(QStringLiteral("Filter › Gaussian Blur"), false)));
        QVERIFY(found.contains(qMakePair(QStringLiteral("Layer › New Adjustment Layer › Gaussian Blur"), true)));
        made->session().insertImage(solid(24, 24, Qt::gray), QStringLiteral("Gray"));
        made->syncDocumentViews();
        found = search(*made, QStringLiteral("gaussian blur"));
        QCOMPARE(found.first(), qMakePair(QStringLiteral("Filter › Gaussian Blur"), true));
        QCOMPARE(std::count_if(found.cbegin(), found.cend(), [](const auto &entry) { return entry.first == QStringLiteral("Filter › Gaussian Blur"); }), 1);
        // One that's still in the menu is listed once, by the menu.
        found = search(*made, QStringLiteral("pixelate"));
        QCOMPARE(std::count_if(found.cbegin(), found.cend(), [](const auto &entry) { return entry.first.contains(QStringLiteral("Pixelate")); }), 1);
        FilterMenuSettings::showAll();
        made->session().markSaved();
    }

    // ---- Camera Raw presets (CameraRawPresetTests) --------------------------------------------------------------------------

    void thePresetListSavesAppliesRenamesAndDeletes()
    {
        QTemporaryDir dir;
        CameraRawPresetStore store(dir.filePath(QStringLiteral("p.json")));
        CameraRawSettings settings;
        settings.exposure = 1;
        QWidget panel;
        panel.resize(300, 200);
        int applied = 0;
        CameraRawPresetMenu *presets = nullptr;
        presets = new CameraRawPresetMenu(store, [&] { return settings; }, [&](const CameraRawSettings &look) { settings = look; ++applied; presets->refresh(); }, &panel);
        panel.show();
        QVERIFY(presets->text().startsWith(QStringLiteral("Presets")));
        const auto part = [&](const QString &name) { auto *list = presets->findChild<QFrame *>(QStringLiteral("cameraRawPresetList")); return list ? list->findChild<QWidget *>(name) : nullptr; };
        const auto save = [&](const QString &name) {
            static_cast<QLineEdit *>(part(QStringLiteral("cameraRawPresetName")))->setText(name);
            static_cast<QPushButton *>(part(QStringLiteral("cameraRawPresetSave")))->click();
        };
        presets->click();
        QVERIFY(part(QStringLiteral("cameraRawPresetName")));
        QVERIFY(!static_cast<QPushButton *>(part(QStringLiteral("cameraRawPresetSave")))->isEnabled());
        save(QStringLiteral("Bright"));
        QCOMPARE(store.presets().size(), 1);
        QVERIFY(presets->text().startsWith(QStringLiteral("Bright")));
        // The same name again is refused, and says so.
        settings.exposure = 2;
        presets->refresh();
        QVERIFY(presets->text().startsWith(QStringLiteral("Presets")));
        if (!part(QStringLiteral("cameraRawPresetName"))) presets->click();
        save(QStringLiteral("bright"));
        QCOMPARE(store.presets().size(), 1);
        QVERIFY(!static_cast<QLabel *>(part(QStringLiteral("cameraRawPresetError")))->text().isEmpty());
        save(QStringLiteral("Brighter"));
        QCOMPARE(store.presets().size(), 2);
        // Picking one applies it and leaves the list open to try another.
        if (!part(QStringLiteral("cameraRawPresetName"))) presets->click();
        auto *bright = qobject_cast<QAbstractButton *>(part(QStringLiteral("cameraRawPreset Bright")));
        QVERIFY(bright);
        bright->click();
        QTRY_COMPARE(applied, 1);
        QCOMPARE(settings.exposure, 1.0);
        QVERIFY(part(QStringLiteral("cameraRawPresetName")));
        QVERIFY(presets->text().startsWith(QStringLiteral("Bright ")));
        // Rename and Delete happen on the row.
        qobject_cast<QAbstractButton *>(part(QStringLiteral("cameraRawPresetRenames Bright")))->click();
        QTRY_VERIFY(part(QStringLiteral("cameraRawPresetRename")));
        auto *field = static_cast<QLineEdit *>(part(QStringLiteral("cameraRawPresetRename")));
        QCOMPARE(field->text(), QStringLiteral("Bright"));
        field->setText(QStringLiteral("Sunny"));
        QTest::keyClick(field, Qt::Key_Return);
        QTRY_VERIFY(store.preset(QStringLiteral("Sunny")) && !store.preset(QStringLiteral("Bright")));
        QVERIFY(presets->text().startsWith(QStringLiteral("Sunny")));
        qobject_cast<QAbstractButton *>(part(QStringLiteral("cameraRawPresetDeletes Sunny")))->click();
        QTRY_VERIFY(part(QStringLiteral("cameraRawPresetDelete")));
        QVERIFY(store.preset(QStringLiteral("Sunny")));   // asked first
        qobject_cast<QAbstractButton *>(part(QStringLiteral("cameraRawPresetDelete")))->click();
        QTRY_VERIFY(!store.preset(QStringLiteral("Sunny")));
        QCOMPARE(settings.exposure, 1.0);
    }

    void applyingAPresetIsOneStepAndSetsEverySlider()
    {
        EditorSession session;
        session.createDocument(40, 30);
        session.insertImage(solid(40, 30, Qt::gray), QStringLiteral("Gray"));
        CameraRawDialog dialog(nullptr, session, session.activeLayer()->id);
        dialog.show();
        CameraRawSettings look;
        look.exposure = 1.5; look.clarity = 20; look.curve.highlights = 10; look.grading.balance = 5;
        dialog.applyPreset(look);
        QVERIFY(dialog.settings() == look.normalized());
        QTRY_VERIFY(dialog.undoSteps()->canUndo());
        dialog.undoSteps()->undo();
        QVERIFY(dialog.settings() == CameraRawSettings());
        QVERIFY(!dialog.undoSteps()->canUndo());
        dialog.undoSteps()->redo();
        QVERIFY(dialog.settings() == look.normalized());
        dialog.reject();
    }

    // ---- Controls kept between layers (PerformanceBehaviorTests) ---------------------------------------------------------------

    void aPercentageTypedForOneLayerNeverReachesAnother()
    {
        const auto made = window(100, 80);
        auto &session = made->session();
        session.insertImage(solid(40, 30, Qt::red), QStringLiteral("One"));
        session.insertImage(solid(40, 30, Qt::blue), QStringLiteral("Two"));
        const QUuid one = session.document()->layers[0].id, two = session.document()->layers[1].id;
        session.document()->layers[0].opacity = .333;
        session.document()->layers[1].opacity = .8;
        session.selectLayer(two);
        made->syncDocumentViews();
        auto *field = made->findChild<QSpinBox *>(QStringLiteral("layerOpacityValue"));
        QVERIFY(field);
        QCOMPARE(field->value(), 80);
        field->setFocus();
        field->selectAll();
        QTest::keyClicks(field, QStringLiteral("25"));
        session.selectLayer(one);
        made->syncDocumentViews();
        QCOMPARE(field->value(), 33);
        made->canvas()->setFocus();
        QCOMPARE(session.document()->layers[0].opacity, .333);
        // And one typed for the layer selected still applies.
        field->setFocus();
        field->selectAll();
        QTest::keyClicks(field, QStringLiteral("50"));
        QTest::keyClick(field, Qt::Key_Return);
        QCOMPARE(session.document()->layers[0].opacity, .5);
        session.markSaved();
    }

    void theTransformBarAppliesOnlyWhatWasTyped()
    {
        const auto made = window(400, 300);
        auto &session = made->session();
        session.insertImage(solid(40, 30, Qt::red), QStringLiteral("One"));
        session.insertImage(solid(40, 30, Qt::blue), QStringLiteral("Two"));
        const LayerTransform exact{QPointF(111.23456, 20.98765), QSizeF(33.33333, 71.77777), 12.345678};
        session.document()->layers[0].transform = exact;
        session.document()->layers[1].transform.origin.setX(222);
        session.selectLayer(session.document()->layers[0].id);
        made->syncDocumentViews();
        const int steps = session.history().undoCount();
        // Passing through the fields changes nothing: no rounding, no proportions lost, no undo step.
        for (const char *name : {"transformX", "transformY", "transformWidth", "transformHeight", "transformScale", "transformRotation"}) {
            auto *field = made->findChild<QDoubleSpinBox *>(QLatin1String(name));
            QVERIFY(field);
            field->setFocus();
            QTest::keyClick(field, Qt::Key_Return);
        }
        made->canvas()->setFocus();
        QCOMPARE(session.document()->layers[0].transform, exact);
        QCOMPARE(session.history().undoCount(), steps);
        // Typed in one, only that one changes.
        auto *x = made->findChild<QDoubleSpinBox *>(QStringLiteral("transformX"));
        x->setFocus();
        x->selectAll();
        QTest::keyClicks(x, QStringLiteral("240"));
        QTest::keyClick(x, Qt::Key_Return);
        LayerTransform moved = exact;
        moved.origin.setX(240);
        QCOMPARE(session.document()->layers[0].transform, moved);
        QCOMPARE(session.history().undoCount(), steps + 1);
        // Clicking another layer in the list applies what was typed to its own layer.
        x->setFocus();
        x->selectAll();
        QTest::keyClicks(x, QStringLiteral("260"));
        auto *list = made->findChild<QListView *>(QStringLiteral("layerList"));
        QVERIFY(list);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualRect(list->model()->index(0, 0)).center());
        QCOMPARE(session.document()->layers[0].transform.origin.x(), 260.0);
        QCOMPARE(session.document()->layers[1].transform.origin.x(), 222.0);
        session.markSaved();
    }

    // ---- Canvas and CMYK (CanvasFirstFrameTests, mac 896d5c8) --------------------------------------------------------------

    void aProjectJustOpenedIsCenteredInItsFirstFrame()
    {
        CanvasWidget canvas;
        EditorSession session;
        session.createDocument(1600, 1000);
        canvas.setEditorSession(&session);
        canvas.setDocument(session.document());
        canvas.resize(500, 400);
        canvas.show();
        (void)canvas.grab();
        const QRectF rect = canvas.canvasRect();
        QVERIFY(near(rect.center(), QRectF(canvas.rect()).center(), 1));
        QVERIFY(QRectF(canvas.rect()).contains(rect));
        canvas.resize(300, 260);
        (void)canvas.grab();
        QVERIFY(near(canvas.canvasRect().center(), QRectF(canvas.rect()).center(), 1));
    }

    // Opened as a document, a CMYK image brings its profile along; brought into one that's open, it doesn't.
    void exportAsShowsEveryFormatsSizeAndItsOwnSettings()
    {
        auto made = window(300, 150);
        made->session().document()->resolution = 100;
        QAction *exportAs = made->findChild<QAction *>(QStringLiteral("commandExportAs"));
        QVERIFY(exportAs);
        bool seen = false;
        QTimer::singleShot(0, made.get(), [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { dialog->reject(); });
            auto *format = dialog->findChild<QComboBox *>(QStringLiteral("exportFormat"));
            auto *summary = dialog->findChild<QLabel *>(QStringLiteral("exportSummary"));
            const auto shown = [&](const char *name) { auto *w = dialog->findChild<QWidget *>(QLatin1String(name)); return w && w->isVisibleTo(dialog); };
            const QRegularExpression bytes(QStringLiteral("\\d (bytes|kB|KB|KiB|MB|MiB)$"));
            for (const QString &name : {QStringLiteral("JPEG"), QStringLiteral("PNG"), QStringLiteral("WebP"), QStringLiteral("TIFF"), QStringLiteral("PDF"),
                                        QStringLiteral("Channel Pack (PNG)"), QStringLiteral("PSD"), QStringLiteral("GIF")}) {
                format->setCurrentIndex(format->findText(name));
                QTest::qWait(120);
                QTRY_VERIFY2(bytes.match(summary->text()).hasMatch(), qPrintable(name + QStringLiteral(": ") + summary->text()));
                QCOMPARE(shown("exportColor"), name == QLatin1String("JPEG") || name == QLatin1String("TIFF") || name == QLatin1String("PDF"));
                QCOMPARE(shown("exportPage"), name == QLatin1String("PDF"));
                QCOMPARE(shown("exportGifFrames"), name == QLatin1String("GIF"));
                QCOMPARE(shown("exportBackground"), name == QLatin1String("JPEG") || name == QLatin1String("PDF"));
                QCOMPARE(shown("exportWidth"), name != QLatin1String("PSD"));
                QVERIFY(dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->isEnabled());
                if (name == QLatin1String("PDF")) QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("exportPage"))->text(), QStringLiteral("3 × 1.5 in at 100 DPI"));
            }
            // A still GIF: nothing to loop, and its own background once clear areas aren't kept.
            QCOMPARE(dialog->findChild<QLabel *>(QStringLiteral("exportGifFrames"))->text(), QStringLiteral("1 frame · Still canvas"));
            QVERIFY(!dialog->findChild<QCheckBox *>(QStringLiteral("exportGifLoop"))->isEnabled());
            dialog->findChild<QCheckBox *>(QStringLiteral("exportGifTransparent"))->setChecked(false);
            QTRY_VERIFY(shown("exportBackground"));
            // CMYK shows the profile and Load Profile, and stays chosen over a format without it.
            format->setCurrentIndex(format->findText(QStringLiteral("TIFF")));
            dialog->findChild<QComboBox *>(QStringLiteral("exportColor"))->setCurrentIndex(1);
            QTRY_VERIFY(shown("exportLoadProfile") && shown("exportBackground"));
            format->setCurrentIndex(format->findText(QStringLiteral("PNG")));
            QTRY_VERIFY(!shown("exportLoadProfile"));
            format->setCurrentIndex(format->findText(QStringLiteral("TIFF")));
            QTRY_VERIFY(shown("exportLoadProfile"));
            // The size: one side follows the other, and the menu names what it comes to.
            auto *scale = dialog->findChild<QComboBox *>(QStringLiteral("exportScale"));
            QCOMPARE(scale->currentText(), QStringLiteral("100%"));
            dialog->findChild<QSpinBox *>(QStringLiteral("exportWidth"))->setValue(150);
            QCOMPARE(dialog->findChild<QSpinBox *>(QStringLiteral("exportHeight"))->value(), 75);
            QTRY_COMPARE(scale->currentText(), QStringLiteral("50%"));
            seen = true;
        });
        exportAs->trigger();
        QVERIFY(seen);
    }

    void exportAsPreviewZoomsInSteps()
    {
        auto made = window(4000, 2000);
        QAction *exportAs = made->findChild<QAction *>(QStringLiteral("commandExportAs"));
        bool seen = false;
        QTimer::singleShot(0, made.get(), [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { dialog->reject(); });
            auto *view = dialog->findChild<QGraphicsView *>(QStringLiteral("exportPreview"));
            const auto press = [&](const char *name) { dialog->findChild<QPushButton *>(QLatin1String(name))->click(); };
            const auto enabled = [&](const char *name) { return dialog->findChild<QPushButton *>(QLatin1String(name))->isEnabled(); };
            QTest::qWait(50);
            QVERIFY(!enabled("exportFit") && view->transform().m11() < 0.25 && !enabled("exportZoomOut"));
            press("exportZoomIn"); QCOMPARE(view->transform().m11(), 0.25);
            press("exportZoomIn"); QCOMPARE(view->transform().m11(), 0.5);
            QVERIFY(enabled("exportFit") && enabled("exportZoomOut"));
            // The middle stays put, and double-click goes back to Fit, then to 100%.
            QVERIFY(QLineF(view->viewportTransform().inverted().map(QRectF(view->viewport()->rect()).center()), QPointF(2000, 1000)).length() < 4);
            QTest::mouseDClick(view->viewport(), Qt::LeftButton, {}, view->viewport()->rect().center());
            QVERIFY(!enabled("exportFit"));
            QTest::mouseDClick(view->viewport(), Qt::LeftButton, {}, view->viewport()->rect().center());
            QCOMPARE(view->transform().m11(), 1.0);
            for (int i = 0; i < 3; ++i) press("exportZoomIn");
            QCOMPARE(view->transform().m11(), 8.0);
            QVERIFY(!enabled("exportZoomIn"));
            seen = true;
        });
        exportAs->trigger();
        QVERIFY(seen);
    }

    // ---- Copying layers to another project (ProjectWorkspaceTests) ------------------------------------------------------

    void layersCopiedToAnotherProjectKeepTheirPlace_data()
    {
        QTest::addColumn<QVector<QPointF>>("from");
        QTest::addColumn<QSize>("canvas");
        QTest::addColumn<QVector<QPointF>>("to");
        using P = QVector<QPointF>;
        QTest::newRow("the same canvas") << P{{100, 120}} << QSize(1000, 800) << P{{100, 120}};
        QTest::newRow("a larger one") << P{{100, 120}} << QSize(3000, 2000) << P{{1100, 720}};
        QTest::newRow("a smaller one, partly showing") << P{{100, 120}} << QSize(780, 540) << P{{-10, -10}};
        QTest::newRow("together") << P{{400, 100}, {300, 260}, {500, 260}} << QSize(1000, 800) << P{{400, 100}, {300, 260}, {500, 260}};
        QTest::newRow("in the middle") << P{{480, 280}, {380, 480}, {580, 480}} << QSize(5000, 4000) << P{{2480, 1880}, {2380, 2080}, {2580, 2080}};
        QTest::newRow("none would show") << P{{700, 600}, {760, 620}} << QSize(200, 300) << P{{50, 120}, {110, 140}};
        QTest::newRow("one shows") << P{{480, 380}, {700, 600}} << QSize(200, 300) << P{{80, 130}, {300, 350}};
        QTest::newRow("a new project") << P{{400, 100}, {300, 260}, {500, 260}} << QSize() << P{{100, 0}, {0, 160}, {200, 160}};
    }
    void layersCopiedToAnotherProjectKeepTheirPlace()
    {
        QFETCH(QVector<QPointF>, from);
        QFETCH(QSize, canvas);
        QFETCH(QVector<QPointF>, to);
        QTemporaryDir dir;
        EditorSession source;
        source.createDocument(1000, 800);
        QImage square(40, 40, QImage::Format_RGBA8888_Premultiplied);
        square.fill(Qt::red);
        for (const QPointF &origin : from) QVERIFY(source.insertImage(square, QStringLiteral("Square"), origin + QPointF(20, 20)));
        ProjectWriter::save(*source.document(), dir.filePath(QStringLiteral("source.comp")));
        MainWindow made;
        made.resize(1200, 800);
        made.show();
        const bool fresh = canvas.isEmpty();
        if (!fresh) {
            EditorSession target;
            target.createDocument(canvas.width(), canvas.height());
            ProjectWriter::save(*target.document(), dir.filePath(QStringLiteral("target.comp")));
            QVERIFY(made.openProject(dir.filePath(QStringLiteral("target.comp"))));
        }
        QVERIFY(made.openProject(dir.filePath(QStringLiteral("source.comp"))));
        QVector<QUuid> ids;
        for (const Layer &layer : made.document()->layers) ids << layer.id;
        QCOMPARE(ids.size(), from.size());
        QVERIFY(made.copyLayersToTab(ids, 0, fresh));
        if (fresh) QCOMPARE(made.document()->canvasSize, QSize(240, 200));
        else QCOMPARE(made.document()->canvasSize, canvas);
        QVector<QPointF> places;
        for (const Layer &layer : made.document()->layers) places << layer.transform.origin;
        QCOMPARE(places, to);
        QCOMPARE(made.session().selectedLayerIds().size(), from.size());
        // They arrive in one step.
        if (!fresh) { made.session().undo(); QVERIFY(made.session().document()->layers.isEmpty()); }
    }

    // ---- Camera Raw's R, G and B (CursorTests) --------------------------------------------------------------------------

    void theCameraRawReadoutFollowsThePointerWhateverTheTool()
    {
        auto made = window(400, 300);
        QImage picture(200, 300, QImage::Format_RGBA8888_Premultiplied);
        picture.fill(QColor(200, 100, 50));
        made->session().insertImage(picture, QStringLiteral("Photo"), QPointF(100, 150));
        made->syncDocumentViews();
        made->session().lastCameraRaw = {};
        CanvasWidget *canvas = made->canvas();
        for (const CanvasWidget::Tool tool : {CanvasWidget::Tool::Move, CanvasWidget::Tool::Brush, CanvasWidget::Tool::Crop}) {
            canvas->setTool(tool);
            CameraRawDialog dialog(made.get(), made->session(), *made->session().document()->activeLayerId);
            dialog.show();
            auto *readout = dialog.findChild<QLabel *>(QStringLiteral("cameraRawReadout"));
            QVERIFY(readout && readout->text().isEmpty());
            const auto move = [&](const QPointF &p) {
                const QPointF at = canvas->canvasRect().topLeft() + p * canvas->zoom();
                QMouseEvent event(QEvent::MouseMove, at, canvas->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(canvas, &event);
            };
            move({100, 150});
            const QRegularExpressionMatch rgb = QRegularExpression(QStringLiteral("R (\\d+)   G (\\d+)   B (\\d+)")).match(readout->text());
            QVERIFY2(rgb.hasMatch(), qPrintable(readout->text()));
            QVERIFY(std::abs(rgb.captured(1).toInt() - 200) <= 1 && std::abs(rgb.captured(2).toInt() - 100) <= 1 && std::abs(rgb.captured(3).toInt() - 50) <= 1);
            move({300, 150});   // off the photo: blank rather than dashes
            QVERIFY(readout->text().isEmpty());
            move({100, 150});
            QVERIFY(!readout->text().isEmpty());
            QEvent leave(QEvent::Leave);
            QCoreApplication::sendEvent(canvas, &leave);
            QVERIFY(readout->text().isEmpty());
            dialog.reject();
        }
    }

    // Panels take the width their rows need: Color Balance once showed no labels at all, and others cut theirs off.
    void noPanelCutsItsLabelsOff()
    {
        auto made = window(400, 300);
        QImage picture(400, 300, QImage::Format_RGBA8888_Premultiplied);
        picture.fill(QColor(120, 90, 60));
        made->session().insertImage(picture, QStringLiteral("Picture"));
        made->syncDocumentViews();
        int opened = 0;
        for (const char *name : {"Retro Print…", "Pixelate…", "Scanlines…", "Volumetric Light…", "Rim Light…", "Bloom / Glow…", "Tonal Contrast…", "RGB Split…", "Lens Effects…",
                                 "Vignette…", "Dither…", "Motion Blur…", "Progressive Blur…", "Sharpen…", "Reduce Noise…", "Add Noise…", "Color Balance…", "Exposure…", "Lens Correction…"}) {
            QAction *action = nullptr;
            for (QAction *candidate : made->findChildren<QAction *>())
                if (candidate->text() == QString::fromUtf8(name) && candidate->isEnabled()) { action = candidate; break; }
            QVERIFY2(action, name);
            QString cut;
            QTimer::singleShot(120, made.get(), [&] {
                for (QWidget *top : QApplication::topLevelWidgets()) {
                    auto *dialog = qobject_cast<QDialog *>(top);
                    if (!dialog || !dialog->isVisible()) continue;
                    ++opened;
                    for (const QLabel *label : dialog->findChildren<QLabel *>())
                        if (label->isVisible() && !label->wordWrap() && !label->text().isEmpty() && label->width() < label->sizeHint().width())
                            cut += QStringLiteral("%1 (%2 of %3) ").arg(label->text()).arg(label->width()).arg(label->sizeHint().width());
                    dialog->reject();
                }
            });
            action->trigger();
            QVERIFY2(cut.isEmpty(), qPrintable(QString::fromUtf8(name) + QStringLiteral(" cuts off ") + cut));
        }
        QCOMPARE(opened, 19);
    }

    void openingACmykImageAdoptsItsProfile()
    {
        const auto profiles = CMYK::installed();
        if (profiles.size() < 2) QSKIP("needs two CMYK profiles");
        QTemporaryDir dir;
        const auto write = [&](const QString &name, const CMYKProfile &profile) {
            const auto data = PrintExporter::jpeg(solid(32, 24, QColor(200, 40, 40)), 72, 95, profile);
            QFile f(dir.filePath(name));
            return data && f.open(QIODevice::WriteOnly) && f.write(*data) == data->size();
        };
        int second = 1;
        while (second < profiles.size() && profiles[second].data == profiles[0].data) ++second;
        if (second == profiles.size()) QSKIP("needs two different CMYK profiles");
        QVERIFY(write(QStringLiteral("a.jpg"), profiles[0]) && write(QStringLiteral("b.jpg"), profiles[second]));
        MainWindow made;
        made.resize(1000, 700);
        made.show();
        QVERIFY(made.receiveFiles({dir.filePath(QStringLiteral("a.jpg"))}));
        QTRY_VERIFY(made.session().hasDocument());
        QCOMPARE(CMYK::chosen()->data, profiles[0].data);
        QVERIFY(made.receiveFiles({dir.filePath(QStringLiteral("b.jpg"))}));
        QTRY_COMPARE(made.session().document()->layers.size(), 2);
        QCOMPARE(CMYK::chosen()->data, profiles[0].data);
        made.session().markSaved();
    }
};

QTEST_MAIN(TestUpstream221Ui)
#include "TestUpstream221Ui.moc"
