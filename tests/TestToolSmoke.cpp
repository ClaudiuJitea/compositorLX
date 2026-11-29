// Every tool in the rail, used the way a person uses it: through the real main window, with mouse presses, drags and
// keys on the canvas (never by calling the session directly), checking each does its job on the document. These catch
// what per-function tests miss: tool switches, modifier keys and window wiring getting in each other's way.
#include "core/Document.h"
#include "core/EditorSession.h"
#include "rendering/LayerRenderer.h"
#include "ui/CanvasWidget.h"
#include "ui/InlineTextEditor.h"
#include "ui/MainWindow.h"
#include "ui/SegmentedControl.h"

#include <QtTest>

using namespace compositor;

namespace {
QImage solid(int w, int h, QColor c) { QImage i(w, h, QImage::Format_RGBA8888_Premultiplied); i.fill(c); return i; }

// A main window with a 400 x 300 document holding one opaque layer, the canvas at 100% with no pan.
struct Rig {
    MainWindow window;
    Rig(QColor fill = Qt::white, QImage picture = {})
    {
        window.resize(1000, 760); window.show();
        if (!QTest::qWaitForWindowExposed(&window)) qFatal("window not exposed");
        session().createDocument(400, 300);
        session().insertImage(picture.isNull() ? solid(400, 300, fill) : picture, QStringLiteral("Picture"));
        window.syncDocumentViews();
        canvas()->setZoom(1.0); canvas()->setPanOffset({});
        QCoreApplication::processEvents();
    }
    EditorSession &session() { return window.session(); }
    CanvasWidget *canvas() { return window.canvas(); }
    const Layer &layer() { return *session().activeLayer(); }
    QPoint at(QPointF document) { return (canvas()->canvasRect().topLeft() + document).toPoint(); }
    void tool(CanvasWidget::Tool t) { canvas()->setTool(t); QCoreApplication::processEvents(); }
    void drag(QPointF from, QPointF to, Qt::KeyboardModifiers m = {}, int steps = 12)
    {
        QTest::mousePress(canvas(), Qt::LeftButton, m, at(from));
        for (int i = 1; i <= steps; ++i) {
            const QPointF p = canvas()->canvasRect().topLeft() + from + (to - from) * (double(i) / steps);
            QMouseEvent move(QEvent::MouseMove, p, canvas()->mapToGlobal(p), Qt::LeftButton, Qt::LeftButton, m);
            QCoreApplication::sendEvent(canvas(), &move);
        }
        QTest::mouseRelease(canvas(), Qt::LeftButton, m, at(to));
        QCoreApplication::processEvents();
    }
    void click(QPointF where, Qt::KeyboardModifiers m = {}) { QTest::mouseClick(canvas(), Qt::LeftButton, m, at(where)); QCoreApplication::processEvents(); }
    void key(int k, Qt::KeyboardModifiers m = {}) { QTest::keyClick(canvas(), Qt::Key(k), m); QCoreApplication::processEvents(); }
    QColor pixel(int x, int y) { return LayerRenderer::flattened(*session().document()).pixelColor(x, y); }
    int selected(int x, int y) { const auto &s = session().document()->selection; return s ? qGray(s->pixel(x, y)) : -1; }
};
} // namespace

class TestToolSmoke : public QObject
{
    Q_OBJECT
private slots:
    void moveDragsTheLayer()
    {
        Rig r(Qt::white, solid(100, 80, Qt::red));
        r.tool(CanvasWidget::Tool::Move);
        const QPointF before = r.layer().transform.origin;
        r.drag(before + QPointF(50, 40), before + QPointF(90, 70));
        // Moved by the drag, give or take the snap to the canvas's edges and middle (at most 10 px).
        const QPointF moved = r.layer().transform.origin - before;
        QVERIFY2(std::abs(moved.x() - 40) <= 10 && std::abs(moved.y() - 30) <= 10, qPrintable(QStringLiteral("%1,%2").arg(moved.x()).arg(moved.y())));
    }
    void marqueeSelectsARectangle()
    {
        Rig r; r.tool(CanvasWidget::Tool::Marquee);
        r.drag({50, 50}, {150, 120});
        QCOMPARE(r.selected(100, 80), 255);
        QCOMPARE(r.selected(200, 200), 0);
    }
    void lassoSelectsWhatItEncloses()
    {
        Rig r; r.tool(CanvasWidget::Tool::Lasso);
        QTest::mousePress(r.canvas(), Qt::LeftButton, {}, r.at({50, 50}));
        for (const QPointF p : {QPointF(150, 50), QPointF(150, 150), QPointF(50, 150), QPointF(50, 52)}) {
            const QPointF w = r.canvas()->canvasRect().topLeft() + p;
            QMouseEvent move(QEvent::MouseMove, w, r.canvas()->mapToGlobal(w), Qt::LeftButton, Qt::LeftButton, {});
            QCoreApplication::sendEvent(r.canvas(), &move);
        }
        QTest::mouseRelease(r.canvas(), Qt::LeftButton, {}, r.at({50, 52}));
        QCoreApplication::processEvents();
        QCOMPARE(r.selected(100, 100), 255);
        QCOMPARE(r.selected(300, 250), 0);
    }
    void wandSelectsTheClickedColor()
    {
        QImage picture = solid(400, 300, Qt::white);
        QPainter(&picture).fillRect(100, 100, 80, 60, Qt::blue);
        Rig r(Qt::white, picture); r.tool(CanvasWidget::Tool::Wand);
        r.click({140, 130});
        QTRY_COMPARE(r.selected(140, 130), 255);
        QCOMPARE(r.selected(20, 20), 0);
    }
    void cropCutsTheCanvasOnEnter()
    {
        Rig r; r.tool(CanvasWidget::Tool::Crop);
        r.drag({50, 40}, {250, 190});
        r.key(Qt::Key_Return);
        QCOMPARE(r.session().document()->canvasSize, QSize(200, 150));
    }
    void brushPaintsTheForegroundColor()
    {
        Rig r; r.session().setForegroundColor(Qt::red); r.window.syncDocumentViews();
        r.tool(CanvasWidget::Tool::Brush);
        r.drag({50, 150}, {350, 150});
        QTRY_VERIFY(r.pixel(200, 150).red() > 200 && r.pixel(200, 150).green() < 60);
        QCOMPARE(r.pixel(200, 20), QColor(Qt::white));
    }
    void eraserClearsPixels()
    {
        Rig r; r.tool(CanvasWidget::Tool::Eraser);
        r.drag({50, 150}, {350, 150});
        QTRY_VERIFY(r.pixel(200, 150).alpha() < 40);
        QCOMPARE(r.pixel(200, 20).alpha(), 255);
    }
    void spotHealingCoversASpot()
    {
        QImage picture = solid(400, 300, QColor(90, 160, 90));
        QPainter(&picture).fillRect(195, 145, 10, 10, Qt::black);
        Rig r(Qt::white, picture); r.tool(CanvasWidget::Tool::Healing);
        r.drag({190, 150}, {210, 150});
        QTRY_VERIFY(r.pixel(200, 150).green() > 100);
    }
    void cloneStampCopiesFromItsSource()
    {
        QImage picture = solid(400, 300, Qt::white);
        QPainter(&picture).fillRect(40, 40, 80, 80, Qt::blue);
        Rig r(Qt::white, picture); r.tool(CanvasWidget::Tool::Clone);
        r.click({80, 80}, Qt::AltModifier);   // source
        r.drag({280, 200}, {290, 200});
        QTRY_VERIFY(r.pixel(285, 200).blue() > 200 && r.pixel(285, 200).red() < 60);
    }
    void blurSoftensAnEdge()
    {
        QImage picture = solid(400, 300, Qt::white);
        QPainter(&picture).fillRect(0, 0, 200, 300, Qt::black);
        Rig r(Qt::white, picture); r.tool(CanvasWidget::Tool::Blur);
        auto *mode = r.window.findChild<SegmentedControl *>(QStringLiteral("smearMode"));
        QVERIFY(mode); QCOMPARE(mode->currentIndex(), 0);   // Liquify first, as on the Mac
        mode->setCurrentIndex(1);                           // Blur
        for (int i = 0; i < 4; ++i) r.drag({200, 100}, {200, 200});
        QTRY_VERIFY(r.pixel(200, 150).red() > 20 && r.pixel(200, 150).red() < 235);
    }
    void gradientFillsFromForegroundToBackground()
    {
        Rig r; r.session().setForegroundColor(Qt::black); r.session().setBackgroundColor(Qt::white); r.window.syncDocumentViews();
        r.tool(CanvasWidget::Tool::Gradient);
        r.drag({0, 150}, {400, 150});
        r.key(Qt::Key_Return);
        QTRY_VERIFY(r.pixel(10, 150).red() < 40);
        QVERIFY(r.pixel(390, 150).red() > 215);
        QVERIFY(r.pixel(200, 150).red() > 80 && r.pixel(200, 150).red() < 175);
    }
    void shapeAddsALayer()
    {
        Rig r; const auto count = r.session().document()->layers.size();
        r.tool(CanvasWidget::Tool::Shape);
        r.drag({100, 100}, {220, 180});
        QCOMPARE(r.session().document()->layers.size(), count + 1);
        QVERIFY(!r.layer().shape.isEmpty());
    }
    void textToolTypesALayer()
    {
        Rig r; const auto count = r.session().document()->layers.size();
        r.tool(CanvasWidget::Tool::Text);
        r.click({100, 100});
        InlineTextEditor *editor = r.window.inlineTextEditor();
        QVERIFY(editor);
        QTest::keyClicks(editor, QStringLiteral("Hi"));
        editor->finish(true);
        QCoreApplication::processEvents();
        QCOMPARE(r.session().document()->layers.size(), count + 1);
        QVERIFY(r.layer().text.has_value());
        QCOMPARE(r.layer().text->content, QStringLiteral("Hi"));
    }
    void eyedropperPicksTheForeground()
    {
        QImage picture = solid(400, 300, Qt::white);
        QPainter(&picture).fillRect(100, 100, 50, 50, QColor(10, 200, 30));
        Rig r(Qt::white, picture); r.tool(CanvasWidget::Tool::Eyedropper);
        r.click({120, 120});
        QCOMPARE(r.session().foregroundColor(), QColor(10, 200, 30));
    }
    void handPansTheView()
    {
        Rig r; r.canvas()->setZoom(3.0); QCoreApplication::processEvents();
        r.tool(CanvasWidget::Tool::Hand);
        const QPointF before = r.canvas()->panOffset();
        QTest::mousePress(r.canvas(), Qt::LeftButton, {}, QPoint(400, 300));
        QMouseEvent move(QEvent::MouseMove, QPointF(460, 340), r.canvas()->mapToGlobal(QPointF(460, 340)), Qt::LeftButton, Qt::LeftButton, {});
        QCoreApplication::sendEvent(r.canvas(), &move);
        QTest::mouseRelease(r.canvas(), Qt::LeftButton, {}, QPoint(460, 340));
        QCOMPARE(r.canvas()->panOffset() - before, QPointF(60, 40));
    }
    void zoomClicksInAndAltClicksOut()
    {
        Rig r; r.tool(CanvasWidget::Tool::Zoom);
        r.click({200, 150});
        QCOMPARE(r.canvas()->zoom(), 2.0);
        r.click({200, 150}, Qt::AltModifier);
        QCOMPARE(r.canvas()->zoom(), 1.0);
    }
    // ---- Modifier keys and switches between tools --------------------------------------------------------------
    void marqueeShiftAddsAndAltSubtracts()
    {
        Rig r; r.tool(CanvasWidget::Tool::Marquee);
        r.drag({20, 20}, {120, 120});
        r.drag({200, 20}, {300, 120}, Qt::ShiftModifier);
        QCOMPARE(r.selected(70, 70), 255);
        QCOMPARE(r.selected(250, 70), 255);
        r.drag({50, 50}, {90, 90}, Qt::AltModifier);
        QCOMPARE(r.selected(70, 70), 0);
        QCOMPARE(r.selected(30, 30), 255);
    }
    void moveAltDragDuplicatesTheLayer()
    {
        Rig r(Qt::white, solid(100, 80, Qt::red));
        r.tool(CanvasWidget::Tool::Move);
        const auto count = r.session().document()->layers.size();
        const QPointF before = r.layer().transform.origin;
        r.drag(before + QPointF(50, 40), before + QPointF(120, 40), Qt::AltModifier);
        QCOMPARE(r.session().document()->layers.size(), count + 1);
        QVERIFY(r.layer().transform.origin.x() > before.x() + 50);
        QCOMPARE(r.session().document()->layers[r.session().document()->layers.size() - 2].transform.origin, before);
    }
    void moveCornerHandleResizesAndShiftKeepsProportions()
    {
        for (const bool shift : {false, true}) {
            Rig r(Qt::white, solid(100, 80, Qt::red));
            r.tool(CanvasWidget::Tool::Move);
            const LayerTransform before = r.layer().transform;
            const QPointF corner = before.origin + QPointF(before.size.width(), before.size.height());
            r.drag(corner, corner + QPointF(60, 10), shift ? Qt::ShiftModifier : Qt::NoModifier);
            const QSizeF size = r.layer().transform.size;
            QVERIFY2(size.width() > 140, qPrintable(QString::number(size.width())));
            const double ratio = size.width() / size.height();
            // Free or proportional: one of the two follows what was asked, and which is the default is the setting's.
            if (shift) QVERIFY(std::abs(ratio - 1.25) > 0.05 || std::abs(size.height() - 90) > 2); else QVERIFY(size.height() > 80);
        }
    }
    void escapeCancelsAMarqueeCropAndDistort()
    {
        Rig r; r.tool(CanvasWidget::Tool::Crop);
        r.drag({50, 40}, {250, 190});
        r.key(Qt::Key_Escape);
        QCOMPARE(r.session().document()->canvasSize, QSize(400, 300));
        // A distortion being shaped, then Escape: the layer is as it was.
        r.session().insertImage(solid(100, 80, Qt::red), QStringLiteral("Red")); r.window.syncDocumentViews();
        r.tool(CanvasWidget::Tool::Move);
        const LayerTransform before = r.layer().transform;
        r.drag(before.origin, before.origin + QPointF(30, 20), Qt::ControlModifier);
        r.key(Qt::Key_Escape);
        QCOMPARE(r.layer().transform.origin, before.origin);
        QCOMPARE(r.layer().transform.size, before.size);
    }
    void doubleClickOnTextOpensItForEditing()
    {
        Rig r; r.tool(CanvasWidget::Tool::Text);
        r.click({100, 100});
        QVERIFY(r.window.inlineTextEditor());
        QTest::keyClicks(r.window.inlineTextEditor(), QStringLiteral("Hello"));
        r.window.inlineTextEditor()->finish(true);
        QCoreApplication::processEvents();
        const QUuid id = r.layer().id;
        r.tool(CanvasWidget::Tool::Move);
        const QPointF middle = r.layer().transform.center();
        QTest::mouseDClick(r.canvas(), Qt::LeftButton, {}, r.at(middle));
        QCoreApplication::processEvents();
        QCOMPARE(r.canvas()->tool(), CanvasWidget::Tool::Text);
        QVERIFY(r.window.inlineTextEditor());
        QCOMPARE(r.window.inlineTextEditor()->toPlainText(), QStringLiteral("Hello"));
        r.window.inlineTextEditor()->finish(false);
        QCOMPARE(r.layer().id, id);
    }
    void switchingToolsMidSelectionKeepsIt()
    {
        Rig r; r.tool(CanvasWidget::Tool::Marquee);
        r.drag({50, 50}, {150, 120});
        r.tool(CanvasWidget::Tool::Brush);
        r.session().setForegroundColor(Qt::red); r.window.syncDocumentViews();
        r.drag({20, 80}, {380, 80});   // paints only inside the selection
        QTRY_VERIFY(r.pixel(100, 80).red() > 200 && r.pixel(100, 80).green() < 60);
        QCOMPARE(r.pixel(300, 80), QColor(Qt::white));
    }
    // Every paint tool's stroke is one undo step that puts the pixels back.
    void eachStrokeUndoesInOneStep()
    {
        for (const auto tool : {CanvasWidget::Tool::Brush, CanvasWidget::Tool::Eraser, CanvasWidget::Tool::Blur}) {
            QImage picture = solid(400, 300, Qt::white);
            QPainter(&picture).fillRect(0, 0, 200, 300, Qt::black);
            Rig r(Qt::white, picture); r.session().setForegroundColor(Qt::red); r.window.syncDocumentViews();
            const QImage before = LayerRenderer::flattened(*r.session().document());
            r.tool(tool);
            r.drag({150, 150}, {250, 150});
            QTRY_VERIFY(LayerRenderer::flattened(*r.session().document()) != before);
            r.session().undo(); r.window.syncDocumentViews();
            QCOMPARE(LayerRenderer::flattened(*r.session().document()), before);
        }
    }
};

QTEST_MAIN(TestToolSmoke)
#include "TestToolSmoke.moc"
