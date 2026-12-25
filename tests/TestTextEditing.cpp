// Per-letter text colors and faces in the editor and renderer (mirrors macOS TypeToolTests).
#include "core/Document.h"
#include "core/EditorSession.h"
#include "io/ProjectReader.h"
#include "io/ProjectWriter.h"
#include "rendering/TextLayout.h"
#include "ui/ColorPickerDialog.h"
#include "ui/CanvasWidget.h"
#include "ui/InlineTextEditor.h"
#include "ui/MainWindow.h"

#include <QDir>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QToolButton>
#include <QMenu>
#include <QMenuBar>
#include <QTemporaryDir>
#include <QtTest>

using namespace compositor;

namespace {
TextStyle plainStyle(const QString &content)
{
    TextStyle style;
    style.content = content;
    style.fontName = QStringLiteral("DejaVu Sans");
    style.fontSize = 40.0;
    return style;
}

// Counts opaque-ish pixels dominated by red / blue within a column range.
struct Tally { int red = 0; int blue = 0; };
Tally tally(const QImage &image, int fromX, int toX)
{
    Tally out;
    const QImage rgba = image.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < rgba.height(); ++y)
        for (int x = std::max(0, fromX); x < std::min(rgba.width(), toX); ++x) {
            const QColor c = rgba.pixelColor(x, y);
            if (c.alpha() < 200) continue;
            if (c.red() > 200 && c.blue() < 60) ++out.red;
            if (c.blue() > 200 && c.red() < 60) ++out.blue;
        }
    return out;
}
}

class TestTextEditing : public QObject
{
    Q_OBJECT
    static QString fixture(const QString &sub) { return QDir(QStringLiteral(FIXTURES_DIR)).filePath(sub); }

private slots:
    void lettersAreSetAsOnTheMac();
    void sizeFieldKeepsFractions();
    void setColorSemantics();
    void setFontSemantics();
    void runsSurviveEdits();
    void renderingColorsLettersIndividually();
    void editorReadsBackUntouchedRuns();
    void editorColorsSelectionOnly();
    void editorTypedLettersInherit();
    void editorFaceAtSelectionReportsMixed();
    void editorPreviewIsTakenBack();
    void editorUndoIsOwnHistory();
    void sessionPromotesVersionAndUndoRestoresIt();
    void sessionEditKeepsRuns();
    void flatUpdateKeepsRunsUnlessBaseChanged();
    void packageRoundTripAfterEditing();
    void filtersWaitForTextEditing();
    void colorPickerColorsTextBeingEdited();
    void typedLettersShowInTheTextsColor();
    void typeBarColorSwatchAndEditTextButton();
};

void TestTextEditing::lettersAreSetAsOnTheMac()
{
    // The font's own widths, unhinted, at a size nothing rounds.
    const auto width = [](const QString &text, double size, double tracking) {
        TextStyle style = plainStyle(text); style.fontSize = size; style.tracking = tracking;
        return QFontMetricsF(textStyleFont(style)).horizontalAdvance(text) / textLayoutUnit(size);
    };
    const QString word = QStringLiteral("nominal");
    const double unit = width(word, 1000, 0) / 1000;
    for (const double size : {9.0, 12.0, 13.5, 18.25, 48.0, 72.5}) {
        const double measured = width(word, size, 0);
        QVERIFY2(std::abs(measured / (unit * size) - 1) < .004, qPrintable(QStringLiteral("%1 px set %2 wide, not %3").arg(size).arg(measured).arg(unit * size)));
    }
    // A layer's box grows with the fraction too.
    TextStyle whole = plainStyle(QStringLiteral("Fractions of a pixel add up over a line")), half = whole;
    whole.fontSize = 13; half.fontSize = 13.5;
    TextStyle next = whole; next.fontSize = 14;
    QVERIFY(styledTextBoxSize(whole).width() < styledTextBoxSize(half).width());
    QVERIFY(styledTextBoxSize(half).width() < styledTextBoxSize(next).width());

    // The letters are drawn at the size they are measured at: ink fills the same share of the box.
    const auto ink = [](const TextStyle &style) {
        const QImage image = renderStyledText(style);
        int left = image.width(), right = 0, top = image.height(), bottom = 0;
        for (int y = 0; y < image.height(); ++y) for (int x = 0; x < image.width(); ++x) if (qAlpha(image.pixel(x, y)) > 60) {
            left = std::min(left, x); right = std::max(right, x); top = std::min(top, y); bottom = std::max(bottom, y);
        }
        return QSizeF(right - left + 1, bottom - top + 1);
    };
    TextStyle large = plainStyle(QStringLiteral("Hamburg")), fraction = large;
    large.fontSize = 405; fraction.fontSize = 40.5;
    QVERIFY(std::abs(ink(large).width() / 10 - ink(fraction).width()) < 1.6);
    QVERIFY(std::abs(ink(large).height() / 10 - ink(fraction).height()) < 1.6);

    // Every letter carries AppKit's `.kern`: at 0 the font's pairs aren't drawn together…
    const auto apart = [&](double tracking) { return width(QStringLiteral("AV"), 200, tracking) - width(QStringLiteral("A"), 200, tracking) - width(QStringLiteral("V"), 200, tracking); };
    QVERIFY(std::abs(apart(0)) < .05);
    // …and with spacing they are, by what the font says.
    QVERIFY(apart(2) < -5);
    // Spaced-out letters keep their ligatures, so a pair takes one space, not two.
    QFont plain = textFontForFace(QStringLiteral("DejaVu Sans"), 100), spaced = plain;
    setTextTracking(plain, 0); setTextTracking(spaced, 10);
    const auto glyphs = [](const QFont &font) {
        QTextLayout layout(QStringLiteral("fi"), font);
        layout.beginLayout(); layout.createLine(); layout.endLayout();
        int count = 0;
        for (const QGlyphRun &run : layout.glyphRuns()) count += int(run.glyphIndexes().size());
        return count;
    };
    QCOMPARE(glyphs(plain), glyphs(spaced));
}

void TestTextEditing::sizeFieldKeepsFractions()
{
    MainWindow window;
    auto *field = window.textSizeField();
    field->setValue(48);
    QCOMPARE(field->cleanText(), QStringLiteral("48"));
    field->setValue(13.5);
    QCOMPARE(field->cleanText(), QLocale().toString(13.5));
    QCOMPARE(field->value(), 13.5);
    QCOMPARE(field->maximum(), 2000.0);
}

void TestTextEditing::setColorSemantics()
{
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setColor({1, 0, 0}, 0, 5);
    QVERIFY(style.colorRuns);
    QCOMPARE(style.colorAt(0).r, 1.0);
    QCOMPARE(style.colorAt(5).r, 0.0);
    // Empty selection recolors everything and drops the runs.
    style.setColor({0, 0, 1}, 3, 0);
    QVERIFY(!style.colorRuns);
    QCOMPARE(style.colorAt(9).b, 1.0);
    // A range covering the whole text does too.
    style.setColor({0, 1, 0}, 2, 3);
    QVERIFY(style.colorRuns);
    style.setColor({0, 1, 0}, 0, 11);
    QVERIFY(!style.colorRuns);
    QCOMPARE(style.green, 1.0);
}

void TestTextEditing::setFontSemantics()
{
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setFont(QStringLiteral("Courier"), 6, 5);
    QVERIFY(style.fontRuns);
    QCOMPARE(style.requiredFormatVersion(), 11);
    QCOMPARE(style.fontNameAt(0), QStringLiteral("DejaVu Sans"));
    QCOMPARE(style.uniformFontName(6, 5), QStringLiteral("Courier"));
    QVERIFY(style.uniformFontName(0, 11).isEmpty());
    style.setFont(QStringLiteral("Courier"), 0, 0);
    QVERIFY(!style.fontRuns);
    QCOMPARE(style.fontName, QStringLiteral("Courier"));
    QCOMPARE(style.requiredFormatVersion(), 1);
}

void TestTextEditing::runsSurviveEdits()
{
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setColor({1, 0, 0}, 0, 5);
    style.replaceCharacters(5, 0, 3);   // typing after "Hello" inherits red
    style.content.insert(5, QStringLiteral("!!!"));
    QCOMPARE(style.colorAt(7).r, 1.0);
    QCOMPARE(style.colorAt(9).r, 0.0);
    style.replaceCharacters(0, 8, 0);   // delete "Hello!!!"
    style.content.remove(0, 8);
    QVERIFY(!style.colorRuns);
    QVERIFY(style.colorRunsAreValid());
}

void TestTextEditing::renderingColorsLettersIndividually()
{
    TextStyle style = plainStyle(QStringLiteral("MMMM  WWWW"));
    style.setColor({1, 0, 0}, 0, 4);
    style.setColor({0, 0, 1}, 6, 4);
    QFont font(style.fontName); font.setPixelSize(40);
    const QImage image = renderText(style, QSize(), font, 0, false);
    QVERIFY(!image.isNull());
    const int half = image.width() / 2;
    const Tally left = tally(image, 0, half);
    const Tally right = tally(image, half, image.width());
    QVERIFY(left.red > 50);
    QCOMPARE(left.blue, 0);
    QVERIFY(right.blue > 50);
    QCOMPARE(right.red, 0);

    // Uniform text renders as it always did.
    TextStyle uniform = plainStyle(QStringLiteral("MMMM  WWWW"));
    uniform.red = 1.0;
    const QImage flat = renderText(uniform.content, QSize(), font, QColor::fromRgbF(1, 0, 0), 0, false);
    QCOMPARE(renderText(uniform, QSize(), font, 0, false), flat);
}

void TestTextEditing::editorReadsBackUntouchedRuns()
{
    const Document doc = ProjectReader::load(fixture(QStringLiteral("valid/v11_text_font_runs.comp")));
    const TextStyle original = *doc.layers.at(0).text;
    InlineTextEditor editor;
    editor.loadStyle(original);
    QCOMPARE(editor.toPlainText(), original.content);
    const TextStyle back = editor.collectStyle(original);
    QCOMPARE(back, original);
}

void TestTextEditing::editorColorsSelectionOnly()
{
    InlineTextEditor editor;
    editor.loadStyle(plainStyle(QStringLiteral("Hello World")));
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(0); cursor.setPosition(5, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);
    editor.applyColor(QColor(255, 0, 0));
    QCOMPARE(editor.colorAtSelection(), QColor(255, 0, 0));
    const TextStyle edited = editor.collectStyle(plainStyle(QStringLiteral("Hello World")));
    QVERIFY(edited.colorRuns);
    QCOMPARE(edited.colorAt(0).r, 1.0);
    QCOMPARE(edited.colorAt(6).r, 0.0);
    QCOMPARE(edited.requiredFormatVersion(), 10);

    // Nothing selected: the whole text changes and the runs go.
    cursor.setPosition(3);
    editor.setTextCursor(cursor);
    editor.applyColor(QColor(0, 0, 255));
    const TextStyle all = editor.collectStyle(edited);
    QVERIFY(!all.colorRuns);
    QCOMPARE(all.blue, 1.0);
}

void TestTextEditing::editorTypedLettersInherit()
{
    InlineTextEditor editor;
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setColor({1, 0, 0}, 0, 5);
    editor.loadStyle(style);
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(5);
    editor.setTextCursor(cursor);
    editor.insertPlainText(QStringLiteral("!!"));
    const TextStyle edited = editor.collectStyle(style);
    QCOMPARE(edited.content, QStringLiteral("Hello!! World"));
    QCOMPARE(edited.colorAt(5).r, 1.0);
    QCOMPARE(edited.colorAt(6).r, 1.0);
    QCOMPARE(edited.colorAt(7).r, 0.0);
    QVERIFY(edited.colorRunsAreValid());
}

void TestTextEditing::editorFaceAtSelectionReportsMixed()
{
    InlineTextEditor editor;
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setFont(QStringLiteral("Courier"), 6, 5);
    editor.loadStyle(style);
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(0); cursor.setPosition(11, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);
    QVERIFY(editor.faceAtSelection().isEmpty());   // "(Multiple)"
    cursor.setPosition(6); cursor.setPosition(11, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);
    QCOMPARE(editor.faceAtSelection(), QStringLiteral("Courier"));
    // Choosing a face keeps the selection.
    editor.applyFace(QStringLiteral("Times"));
    QCOMPARE(editor.textCursor().selectionStart(), 6);
    QCOMPARE(editor.textCursor().selectionEnd(), 11);
    const TextStyle edited = editor.collectStyle(style);
    QCOMPARE(edited.fontNameAt(8), QStringLiteral("Times"));
    QCOMPARE(edited.fontNameAt(0), QStringLiteral("DejaVu Sans"));
}

void TestTextEditing::editorPreviewIsTakenBack()
{
    InlineTextEditor editor;
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    editor.loadStyle(style);
    editor.document()->clearUndoRedoStacks();
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(0); cursor.setPosition(5, QTextCursor::KeepAnchor);
    editor.setTextCursor(cursor);
    editor.previewLetterFormat([&] { editor.applyFace(QStringLiteral("Courier")); });
    editor.previewLetterFormat([&] { editor.applyColor(QColor(255, 0, 0)); });
    QVERIFY(editor.hasPreview());
    editor.endPreview(false);
    QCOMPARE(editor.collectStyle(style), style);
    QCOMPARE(editor.textCursor().selectionEnd(), 5);
    QVERIFY(!editor.document()->isUndoAvailable());
}

void TestTextEditing::editorUndoIsOwnHistory()
{
    InlineTextEditor editor;
    editor.show();
    editor.loadStyle(plainStyle(QString()));
    editor.document()->clearUndoRedoStacks();
    QTest::keyClicks(&editor, QStringLiteral("typed text"));
    QCOMPARE(editor.toPlainText(), QStringLiteral("typed text"));
    editor.undo();
    QVERIFY(editor.toPlainText().isEmpty());   // one step takes back the typing
    editor.redo();
    QCOMPARE(editor.toPlainText(), QStringLiteral("typed text"));
}

void TestTextEditing::sessionPromotesVersionAndUndoRestoresIt()
{
    EditorSession session;
    session.createDocument(400, 200);
    const int before = session.document()->formatVersion;
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setColor({1, 0, 0}, 0, 5);
    QVERIFY(session.addText(style, QRectF(10, 10, 300, 100), false, false, false, false));
    QVERIFY(session.document()->formatVersion >= 10);
    QVERIFY(session.activeLayer()->text->colorRuns);
    const QUuid id = session.activeLayer()->id;

    // Fonts need version 11; undoing the edit brings the older version back.
    const int afterColor = session.document()->formatVersion;
    style.setFont(QStringLiteral("Courier"), 6, 5);
    QVERIFY(session.updateText(id, style, QRectF(10, 10, 300, 100), false, false, false, false));
    QVERIFY(session.document()->formatVersion >= 11);
    session.undo();
    QCOMPARE(session.document()->formatVersion, afterColor);
    QVERIFY(!session.activeLayer()->text->fontRuns);
    session.undo();
    QCOMPARE(session.document()->formatVersion, before);
}

void TestTextEditing::sessionEditKeepsRuns()
{
    EditorSession session;
    session.createDocument(400, 200);
    TextStyle style = plainStyle(QStringLiteral("MMMM WWWW"));
    style.setColor({1, 0, 0}, 0, 4);
    style.setColor({0, 0, 1}, 5, 4);
    QVERIFY(session.addText(style, QRectF(0, 0, 0, 0), false, false, false, false));
    const QUuid id = session.activeLayer()->id;
    const Layer &layer = *session.activeLayer();
    QFont font(style.fontName); font.setPixelSize(40);
    QVERIFY(tally(layer.image, 0, layer.image.width() / 2).red > 50);
    QVERIFY(tally(layer.image, layer.image.width() / 2, layer.image.width()).blue > 50);

    // Edit through an editor, as the Type tool does.
    InlineTextEditor editor;
    editor.loadStyle(style);
    QTextCursor cursor = editor.textCursor();
    cursor.setPosition(4); editor.setTextCursor(cursor);
    editor.insertPlainText(QStringLiteral("M"));
    const TextStyle edited = editor.collectStyle(style);
    QVERIFY(session.updateText(id, edited, QRectF(0, 0, 200, 60), false, false, false, false));
    const TextStyle &saved = *session.activeLayer()->text;
    QCOMPARE(saved.content, QStringLiteral("MMMMM WWWW"));
    QVERIFY(saved.colorRuns);
    QCOMPARE(saved.colorAt(4).r, 1.0);
    QCOMPARE(saved.colorAt(7).b, 1.0);
    QVERIFY(tally(session.activeLayer()->image, session.activeLayer()->image.width() / 2, session.activeLayer()->image.width()).blue > 50);
}

void TestTextEditing::flatUpdateKeepsRunsUnlessBaseChanged()
{
    EditorSession session;
    session.createDocument(400, 200);
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setColor({1, 0, 0}, 0, 5);
    QVERIFY(session.addText(style, QRectF(0, 0, 300, 100), false, false, false, true));
    const QUuid id = session.activeLayer()->id;
    const QColor base = QColor::fromRgbF(style.red, style.green, style.blue);
    QVERIFY(session.updateText(id, QStringLiteral("Hello, World"), QRectF(0, 0, 300, 100), style.fontName, 40, false, false, false, 0, base, true));
    QVERIFY(session.activeLayer()->text->colorRuns);
    QCOMPARE(session.activeLayer()->text->colorAt(0).r, 1.0);
    QCOMPARE(session.activeLayer()->text->colorAt(8).r, 0.0);
    // A different flat color restyles the whole text.
    QVERIFY(session.updateText(id, QStringLiteral("Hello, World"), QRectF(0, 0, 300, 100), style.fontName, 40, false, false, false, 0, QColor(0, 255, 0), true));
    QVERIFY(!session.activeLayer()->text->colorRuns);
    QCOMPARE(session.activeLayer()->text->green, 1.0);
}

void TestTextEditing::packageRoundTripAfterEditing()
{
    EditorSession session;
    session.createDocument(400, 200);
    TextStyle style = plainStyle(QStringLiteral("Hello World"));
    style.setColor({1, 0, 0}, 0, 5);
    style.setFont(QStringLiteral("Courier"), 6, 5);
    QVERIFY(session.addText(style, QRectF(0, 0, 300, 100), true, false, false, true));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("edited.comp"));
    ProjectWriter::save(*session.document(), out);
    const Document reloaded = ProjectReader::load(out);
    QCOMPARE(reloaded.formatVersion, 11);
    const TextStyle &text = *reloaded.layers.at(0).text;
    QCOMPARE(text.colorAt(0).r, 1.0);
    QCOMPARE(text.fontNameAt(8), QStringLiteral("Courier"));
    // Bold is part of the face name, as on macOS: it survives the save instead of living in unsaved metadata.
    QCOMPARE(text.uniformFontName(0, 5), QStringLiteral("DejaVuSans-Bold"));
}

void TestTextEditing::filtersWaitForTextEditing()
{
    MainWindow window;
    window.session().createDocument(400, 300);
    // Filters need a pixel layer to act on (mac canAdjustColors), so the document gets one.
    QImage pixels(400, 300, QImage::Format_RGBA8888_Premultiplied); pixels.fill(Qt::gray);
    window.session().insertImage(pixels, QStringLiteral("Pixels"));
    window.syncDocumentViews();
    window.show();
    QAction *invert = nullptr, *blur = nullptr;
    for (QAction *top : window.menuBar()->actions()) if (QMenu *menu = top->menu())
        for (QAction *item : menu->actions()) {
            if (item->text() == QStringLiteral("&Invert")) invert = item;
            if (item->text() == QStringLiteral("Gaussian Blur…")) blur = item;
        }
    QVERIFY(invert && blur);
    QVERIFY(invert->isEnabled() && blur->isEnabled());
    Q_EMIT window.canvas()->textBoxRequested(QRectF(20, 20, 200, 80), true);
    QVERIFY(window.inlineTextEditor() != nullptr);
    QVERIFY(!invert->isEnabled());
    QVERIFY(!blur->isEnabled());
    // Undo while typing answers from the text box, not the document.
    QTest::keyClicks(window.inlineTextEditor(), QStringLiteral("abc"));
    const bool documentCouldUndo = window.session().canUndo();
    QAction *undo = window.findChild<QAction *>(QStringLiteral("commandUndo"));
    QVERIFY(undo && undo->isEnabled());
    undo->trigger();
    QVERIFY(window.inlineTextEditor() != nullptr);
    QVERIFY(window.inlineTextEditor()->toPlainText().isEmpty());
    QCOMPARE(window.session().canUndo(), documentCouldUndo);
    window.inlineTextEditor()->finish(false);
    QVERIFY(window.inlineTextEditor() == nullptr);
    QVERIFY(invert->isEnabled() && blur->isEnabled());
}

// The foreground swatch's picker borrows the Eyedropper to sample the canvas; that must not end the text editing it is
// meant to color, and it starts from the letters' own color.
void TestTextEditing::colorPickerColorsTextBeingEdited()
{
    MainWindow window;
    window.session().createDocument(400, 300);
    window.syncDocumentViews();
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.session().setForegroundColor(Qt::blue);
    window.canvas()->setTool(CanvasWidget::Tool::Text);   // as a double-click on the text does
    Q_EMIT window.canvas()->textBoxRequested(QRectF(20, 20, 200, 80), true);
    InlineTextEditor *editor = window.inlineTextEditor();
    QVERIFY(editor != nullptr);
    QTest::keyClicks(editor, QStringLiteral("abc"));
    editor->selectAll();
    const QColor letters = editor->colorAtSelection();
    window.openColorPicker(false);
    QCoreApplication::processEvents();
    auto *picker = window.findChild<ColorPickerDialog *>(QStringLiteral("paletteColorPicker"));
    QVERIFY(picker != nullptr);
    QCOMPARE(window.canvas()->tool(), CanvasWidget::Tool::Eyedropper);
    QCOMPARE(window.inlineTextEditor(), editor);
    QCOMPARE(picker->currentColor(), letters);
    picker->setCurrentColor(QColor(255, 0, 0));
    picker->accept();
    QCoreApplication::processEvents();
    QCOMPARE(window.inlineTextEditor(), editor);
    QCOMPARE(window.canvas()->tool(), CanvasWidget::Tool::Text);
    QCOMPARE(editor->colorAtSelection(), QColor(255, 0, 0));
    editor->finish(false);
}

// Letters typed into a new box have no color of their own; they show in the text's color (as the finished layer draws
// them), not in the app theme's text color.
void TestTextEditing::typedLettersShowInTheTextsColor()
{
    MainWindow window;
    window.session().createDocument(400, 300);
    window.syncDocumentViews();
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.session().setForegroundColor(QColor(200, 0, 0));
    window.canvas()->setTool(CanvasWidget::Tool::Text);
    Q_EMIT window.canvas()->textBoxRequested(QRectF(20, 20, 300, 120), false);
    InlineTextEditor *editor = window.inlineTextEditor();
    QVERIFY(editor != nullptr);
    QTest::keyClicks(editor, QStringLiteral("hello"));
    QCOMPARE(editor->fallbackColor, QColor(200, 0, 0));
    for (const QPalette::ColorGroup group : {QPalette::Active, QPalette::Inactive}) {
        QCOMPARE(editor->palette().color(group, QPalette::Text), QColor(200, 0, 0));
        QCOMPARE(editor->viewport()->palette().color(group, QPalette::Text), QColor(200, 0, 0));
    }
    editor->finish(false);
}

// The Type bar has the text's color swatch, and Edit Text in place of Cancel and Done while nothing is being edited
// (mac TypeControls): Edit Text opens the selected text layer, and the swatch colors the text being edited.
void TestTextEditing::typeBarColorSwatchAndEditTextButton()
{
    MainWindow window; window.resize(1000, 700);
    window.session().createDocument(400, 300);
    QImage pixels(400, 300, QImage::Format_RGBA8888_Premultiplied); pixels.fill(Qt::white);
    window.session().insertImage(pixels, QStringLiteral("Pixels"));
    window.syncDocumentViews();
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.canvas()->setTool(CanvasWidget::Tool::Text);
    QCoreApplication::processEvents();
    auto *swatch = window.findChild<QToolButton *>(QStringLiteral("textColor"));
    auto *edit = window.findChild<QPushButton *>(QStringLiteral("textEdit"));
    auto *done = window.findChild<QPushButton *>(QStringLiteral("textDone"));
    auto *cancel = window.findChild<QPushButton *>(QStringLiteral("textCancel"));
    QVERIFY(swatch && edit && done && cancel);
    QVERIFY(swatch->isVisible());
    QVERIFY(edit->isVisible() && !done->isVisible() && !cancel->isVisible());
    QVERIFY(!edit->isEnabled());   // a pixel layer is selected
    // Type some text: Cancel and Done while it is edited, then Edit Text for the new text layer.
    Q_EMIT window.canvas()->textBoxRequested(QRectF(20, 20, 200, 80), false);
    QVERIFY(window.inlineTextEditor());
    QVERIFY(!edit->isVisible() && done->isVisible() && cancel->isVisible());
    QTest::keyClicks(window.inlineTextEditor(), QStringLiteral("abc"));
    done->click();
    QCoreApplication::processEvents();
    QVERIFY(!window.inlineTextEditor());
    QVERIFY(window.session().activeLayer()->text.has_value());
    QVERIFY(edit->isVisible() && edit->isEnabled() && !done->isVisible());
    edit->click();
    InlineTextEditor *editor = window.inlineTextEditor();
    QVERIFY(editor);
    QCOMPARE(editor->toPlainText(), QStringLiteral("abc"));
    // The swatch opens the picker on the text, which colors it.
    editor->selectAll();
    swatch->click();
    QCoreApplication::processEvents();
    auto *picker = window.findChild<ColorPickerDialog *>(QStringLiteral("paletteColorPicker"));
    QVERIFY(picker);
    QCOMPARE(picker->windowTitle(), QStringLiteral("Color Picker (Text Color)"));
    picker->setCurrentColor(QColor(0, 0, 255));
    picker->accept();
    QCoreApplication::processEvents();
    QCOMPARE(editor->colorAtSelection(), QColor(0, 0, 255));
    QCOMPARE(swatch->property("shownColor").value<QColor>(), QColor(0, 0, 255));
    done->click();
    QCoreApplication::processEvents();
    QCOMPARE(window.session().activeLayer()->text->red, 0.0);
    QCOMPARE(window.session().activeLayer()->text->blue, 1.0);
}

QTEST_MAIN(TestTextEditing)
#include "TestTextEditing.moc"
