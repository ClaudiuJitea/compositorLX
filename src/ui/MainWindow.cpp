#include "ui/RenderingSettingsDialog.h"
#include "ui/MainWindow.h"
#include "ui/PanelDialog.h"
#include "ui/GifTimeline.h"
#include "ui/MovieTimeline.h"
#include "io/MovieDecoder.h"
#include "core/ToolDefaults.h"
#include "core/SelectionOps.h"
#include "io/AdjustmentJson.h"
#include "io/ImageExporter.h"
#include "io/CMYK.h"
#include "core/CanvasUnits.h"

#include "io/ProjectReader.h"
#include "io/ProjectWriter.h"
#include "io/ImageImporter.h"
#include "io/PSDReader.h"
#include "rendering/LayerRenderer.h"
#include "rendering/DeepImage.h"
#include "rendering/TextLayout.h"
#include "rendering/RasterOperations.h"
#include "rendering/Dither.h"
#include "ui/SliderTracks.h"
#include "ui/FilterControls.h"
#include "ui/FilterMenuSettings.h"
#include "rendering/SubjectRemoval.h"
#include "ui/CanvasWidget.h"
#include "ui/LayerListModel.h"
#include "ui/ToolOptionsLayout.h"
#include "ui/EditorIcons.h"
#include "ui/SegmentedControl.h"
#include "rendering/LensEffects.h"
#include "ui/EffectsDialog.h"
#include "ui/CameraRawDialog.h"
#include "ui/RawDevelopDialog.h"
#include "io/RawImporter.h"
#include "io/SvgImporter.h"
#include "ui/CanvasRulerWidget.h"
#include "ui/TrimDialog.h"
#include "ui/NumericScrub.h"
#include "ui/PanelUndo.h"
#include "ui/ShortcutManager.h"
#include "ui/EditorStyle.h"
#include "ui/KeyboardShortcutsDialog.h"
#include "ui/InlineTextEditor.h"

#include <QWidgetAction>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QAbstractButton>
#include <QAbstractItemDelegate>
#include <QCheckBox>
#include "ui/ColorPickerDialog.h"
#include "core/UpdateCheck.h"
#include <QColorSpace>
#include <QClipboard>
#include <QCloseEvent>
#include <QDir>
#include <QComboBox>
#include <QCompleter>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QtConcurrent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QAbstractItemView>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QListWidget>
#include <QFontComboBox>
#include <QScreen>
#include <QImageReader>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenuBar>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QMessageBox>
#include <QDrag>
#include <QActionGroup>
#include <QMimeData>
#include <QMouseEvent>
#include <QWindow>
#include <QImageWriter>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QProgressBar>
#include <QPlainTextEdit>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStatusBar>
#include <QScreen>
#include <QStandardPaths>
#include <QStandardItemModel>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QStyleOptionSlider>
#include <QStyleOptionViewItem>
#include <QToolButton>
#include <QUrl>
#include <QVersionNumber>
#include <QJsonDocument>
#include <QTabBar>
#include <QTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

static inline void initCompositorResources()
{
    Q_INIT_RESOURCE(resources);
}

namespace compositor {

// A number field in the main window keeps the keyboard after it was typed in, and would swallow the tool keys (S for
// Clone Stamp, B, [ and ] ...) as text it cannot use. Plain letters and brackets go on to the window's shortcuts
// instead; digits, arrows and editing keys stay with the field.
class NumberFieldShortcutPass final : public QObject {
public:
    explicit NumberFieldShortcutPass(QWidget *window) : QObject(window), window_(window) {}
protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() != QEvent::ShortcutOverride || !watched->isWidgetType()) return false;
        auto *widget = static_cast<QWidget *>(watched);
        const auto *spin = qobject_cast<QAbstractSpinBox *>(widget);
        if (!spin) spin = qobject_cast<QAbstractSpinBox *>(widget->parentWidget());
        const auto *key = static_cast<QKeyEvent *>(event);
        return spin && spin->window() == window_
            && !(key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
            && ((key->key() >= Qt::Key_A && key->key() <= Qt::Key_Z) || key->key() == Qt::Key_BracketLeft || key->key() == Qt::Key_BracketRight);
        // Returning true leaves the override unaccepted, so the window's shortcut takes the key.
    }
private:
    QWidget *window_;
};


static bool refusePaint(const EditorSession &session, QWidget *anchor);

namespace {
// A font size `factor` times `font`'s, in points: text that follows the system font (and the user's chosen size).
double scaledPoints(const QFont &font, double factor)
{
    const double base = font.pointSizeF() > 0 ? font.pointSizeF() : (font.pixelSize() > 0 ? font.pixelSize() * 0.75 : 10.0);
    return std::max(6.0, base * factor);
}


enum class TextEditCommand { Undo, Redo, Cut, Copy, Paste, SelectAll, Delete, DeleteWordBackward, DeleteToBeginning };

bool textEditorHasFocus()
{
    QWidget *focus = QApplication::focusWidget();
    return qobject_cast<QLineEdit *>(focus) || qobject_cast<QTextEdit *>(focus) || qobject_cast<QPlainTextEdit *>(focus);
}

bool dispatchTextEditCommand(TextEditCommand command)
{
    QWidget *focus = QApplication::focusWidget();
    if (auto *line = qobject_cast<QLineEdit *>(focus)) {
        switch (command) {
        case TextEditCommand::Undo: line->undo(); break;
        case TextEditCommand::Redo: line->redo(); break;
        case TextEditCommand::Cut: line->cut(); break;
        case TextEditCommand::Copy: line->copy(); break;
        case TextEditCommand::Paste: line->paste(); break;
        case TextEditCommand::SelectAll: line->selectAll(); break;
        case TextEditCommand::Delete: line->del(); break;
        case TextEditCommand::DeleteWordBackward: {
            int start = line->cursorPosition();
            const QString value = line->text();
            while (start > 0 && value.at(start - 1).isSpace()) --start;
            while (start > 0 && !value.at(start - 1).isSpace()) --start;
            line->setSelection(start, line->cursorPosition() - start); line->del(); break;
        }
        case TextEditCommand::DeleteToBeginning: {
            const int end = line->cursorPosition(); line->setSelection(0, end); line->del(); break;
        }
        }
        return true;
    }
    const auto dispatchDocument = [command](auto *editor) {
        switch (command) {
        case TextEditCommand::Undo: editor->undo(); break;
        case TextEditCommand::Redo: editor->redo(); break;
        case TextEditCommand::Cut: editor->cut(); break;
        case TextEditCommand::Copy: editor->copy(); break;
        case TextEditCommand::Paste: editor->paste(); break;
        case TextEditCommand::SelectAll: editor->selectAll(); break;
        case TextEditCommand::Delete: editor->textCursor().deleteChar(); break;
        case TextEditCommand::DeleteWordBackward: { auto cursor = editor->textCursor(); cursor.movePosition(QTextCursor::PreviousWord, QTextCursor::KeepAnchor); cursor.removeSelectedText(); break; }
        case TextEditCommand::DeleteToBeginning: { auto cursor = editor->textCursor(); cursor.movePosition(QTextCursor::StartOfLine, QTextCursor::KeepAnchor); cursor.removeSelectedText(); break; }
        }
    };
    if (auto *editor = qobject_cast<QTextEdit *>(focus)) { dispatchDocument(editor); return true; }
    if (auto *editor = qobject_cast<QPlainTextEdit *>(focus)) { dispatchDocument(editor); return true; }
    return false;
}

// Each face's name in that face, when the face can render its name (symbol fonts keep the menu's own so they stay
// readable). Which faces can is worked out in the background, so the menu opens at once; until then, and for faces
// that cannot, names are drawn in the menu's font.
class FontNameDelegate final : public QStyledItemDelegate {
public:
    explicit FontNameDelegate(QObject *parent) : QStyledItemDelegate(parent)
    {
        auto *watcher = new QFutureWatcher<QSet<QString>>(this);
        watcher_ = watcher;
        connect(watcher, &QFutureWatcher<QSet<QString>>::finished, this, [this, watcher] {
            styled_ = watcher->result();
            ready_ = true;
            if (auto *view = qobject_cast<QAbstractItemView *>(this->parent())) view->viewport()->update();
        });
        watcher->setFuture(QtConcurrent::run([] {
            QSet<QString> styled;
            for (const QString &family : QFontDatabase::families()) {
                const QFontMetrics metrics{QFont(family)};
                const QList<uint> name = family.toUcs4();
                if (std::all_of(name.cbegin(), name.cend(), [&metrics](uint code) { return QChar::isSpace(code) || metrics.inFontUcs4(code); })) styled.insert(family);
            }
            return styled;
        }));
    }
    ~FontNameDelegate() override { if (watcher_) watcher_->waitForFinished(); }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem styled = option;
        const QString family = index.data(Qt::DisplayRole).toString();
        if (ready_ && styled_.contains(family)) {
            QFont font(family);
            font.setPointSizeF(option.font.pointSizeF() > 0 ? option.font.pointSizeF() : 10.0);
            styled.font = font;
        }
        QStyledItemDelegate::paint(painter, styled, index);
    }

private:
    QFutureWatcher<QSet<QString>> *watcher_ = nullptr;
    QSet<QString> styled_;
    bool ready_ = false;
};

class PopupHideFilter final : public QObject {
public:
    PopupHideFilter(QObject *parent, std::function<void()> onHide) : QObject(parent), onHide_(std::move(onHide)) {}
protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Hide) onHide_();
        return false;
    }
private:
    std::function<void()> onHide_;
};

// The font menu lists each face in its own face, and while text is being edited the face under the pointer shows
// on the selected letters; closing the menu without a choice takes it back.
void installFontMenuPreviews(QFontComboBox *combo, const std::function<InlineTextEditor *()> &editor)
{
    if (!combo || !combo->view()) return;
    combo->view()->setItemDelegate(new FontNameDelegate(combo->view()));
    QObject::connect(combo, &QComboBox::highlighted, combo, [combo, editor](int index) {
        InlineTextEditor *target = editor();
        const QString family = combo->itemText(index);
        if (!target || family.isEmpty()) return;
        target->previewLetterFormat([target, family] { target->applyFace(family); });
        target->growPointText();
    });
    combo->view()->window()->installEventFilter(new PopupHideFilter(combo, [editor] {
        if (InlineTextEditor *target = editor()) { target->endPreview(false); target->growPointText(); }
    }));
}

// Search stays above the scrolling list. Every installed family/style pair is available.
class SearchFontCombo final : public QFontComboBox {
public:
    using QFontComboBox::QFontComboBox;
    std::function<InlineTextEditor *()> editor;
    void showPopup() override {
        auto *popup = new QFrame(this, Qt::Popup); popup->setObjectName("fontSearchPopup"); popup->setAttribute(Qt::WA_DeleteOnClose);
        auto *layout = new QVBoxLayout(popup); layout->setContentsMargins(6, 6, 6, 6);
        auto *search = new QLineEdit(popup); search->setObjectName("fontSearch"); search->setPlaceholderText(tr("Search fonts")); search->setClearButtonEnabled(true); search->setMinimumHeight(30);
        auto *list = new QListWidget(popup); list->setObjectName("fontSearchResults"); list->setMouseTracking(true);
        layout->addWidget(search); layout->addWidget(list);
        for (const QString &family : QFontDatabase::families()) for (const QString &style : QFontDatabase::styles(family)) {
            const QString face = family + " " + style;
            auto *item = new QListWidgetItem(face, list); item->setData(Qt::UserRole, face);
            QFont font = QFontDatabase::font(family, style, fontInfo().pointSize());
            const QFontMetrics metrics(font);
            if (std::all_of(face.begin(), face.end(), [&](QChar c) { return c.isSpace() || metrics.inFont(c); })) item->setFont(font);
        }
        const auto choose = [this, list, popup](QListWidgetItem *item) {
            if (!item) return;
            const QString face = item->data(Qt::UserRole).toString();
            { const QSignalBlocker blocker(this); setCurrentFont(textFontForFace(face, 12)); setEditText(face); setProperty("chosenFace", face); }
            if (auto *target = editor ? editor() : nullptr) { target->endPreview(false); target->applyFace(face); target->growPointText(); }
            popup->close();
            if (auto *target = editor ? editor() : nullptr) target->setFocus(Qt::OtherFocusReason);
        };
        connect(list, &QListWidget::itemClicked, popup, choose); connect(list, &QListWidget::itemActivated, popup, choose);
        connect(list, &QListWidget::itemEntered, popup, [this](QListWidgetItem *item) {
            if (auto *target = editor ? editor() : nullptr) { const auto face = item->data(Qt::UserRole).toString(); target->previewLetterFormat([target, face] { target->applyFace(face); }); target->growPointText(); }
        });
        connect(search, &QLineEdit::textChanged, popup, [list](const QString &text) {
            QListWidgetItem *first = nullptr;
            for (int i = 0; i < list->count(); ++i) { auto *item = list->item(i); item->setHidden(!item->text().contains(text, Qt::CaseInsensitive)); if (!item->isHidden() && !first) first = item; }
            list->setCurrentItem(first);
        });
        connect(search, &QLineEdit::returnPressed, popup, [list, choose] { choose(list->currentItem()); });
        popup->installEventFilter(new PopupHideFilter(popup, [this] { if (auto *target = editor ? editor() : nullptr) { target->endPreview(false); target->growPointText(); } }));
        const QRect available = screen()->availableGeometry();
        popup->resize(340, std::min(460, available.height() - 40));
        QPoint point = mapToGlobal(QPoint(0, height())); point.setX(std::clamp(point.x(), available.left(), std::max(available.left(), available.right() - popup->width())));
        if (point.y() + popup->height() > available.bottom()) point.setY(std::max(available.top(), mapToGlobal(QPoint()).y() - popup->height()));
        popup->move(point); popup->show(); search->setFocus();
    }
};

// An adjustment layer's panel has no Preview checkbox: it only put back the settings the layer opened with, and the
// layer's eye shows the picture without it (mac 2d44b8d). The preview stays on.
void hideLivePreview(QDialog &dialog, bool live)
{
    if (!live) return;
    for (QCheckBox *box : dialog.findChildren<QCheckBox *>())
        if (box->objectName() == QStringLiteral("filterPreview") || box->objectName() == QStringLiteral("levelsPreview")) { box->setChecked(true); box->hide(); }
}

int runFloatingDialog(QDialog &dialog)
{
    MainWindow *window = dynamic_cast<MainWindow *>(dialog.parentWidget());
    CanvasWidget *canvas = window ? window->findChild<CanvasWidget *>() : nullptr;
    const bool canvasWasBlocked = canvas && canvas->editorInteractionBlocked();
    if (canvas) canvas->setEditorInteractionBlocked(true);
    // Guarded: a menu may drop one of its actions while the panel is open.
    QVector<QPair<QPointer<QAction>, bool>> actionStates;
    QVector<QPair<QWidget *, bool>> widgetStates;
    if (window) {
        for (QAction *action : window->findChildren<QAction *>()) {
            if (action->property("availableWhileEditing").toBool()) continue;
            actionStates.push_back(qMakePair(QPointer<QAction>(action), action->isEnabled())); action->setEnabled(false);
        }
        for (const QString &name : {QStringLiteral("tabBar"), QStringLiteral("transformBar"), QStringLiteral("toolRail"), QStringLiteral("inspector")}) if (QWidget *widget = window->findChild<QWidget *>(name)) { widgetStates.push_back(qMakePair(widget, widget->isEnabled())); widget->setEnabled(false); }
    }
    dialog.setWindowModality(Qt::NonModal);
    // A filter's panel has its own undo of its settings (mac d220042), and so has Hue/Saturation's (d98a747): the panels
    // with a filter Preview, and those that ask. Panels macOS leaves out (Curves, Levels, Color Range, Layer Effects) say so.
    const auto children = dialog.findChildren<QCheckBox *>();
    const bool filterPanel = std::any_of(children.begin(), children.end(), [](const QCheckBox *box) { return box->objectName() == QLatin1String("filterPreview"); });
    if ((filterPanel || dialog.property("panelUndo").toBool()) && !dialog.property("noPanelUndo").toBool()) PanelUndo::attach(dialog);
    // A filter's panel says when a selection limits it (mac FilterSheet); an adjustment layer's has its own mask instead.
    const bool shownPreview = std::any_of(children.begin(), children.end(), [](const QCheckBox *box) { return box->objectName() == QLatin1String("filterPreview") && !box->isHidden(); });
    if (auto *column = qobject_cast<QVBoxLayout *>(dialog.layout()); column && shownPreview && window && window->session().document() && window->session().document()->selection
        && !dialog.findChild<QLabel *>(QStringLiteral("limitedToSelection"))) {
        auto *limited = new QLabel(MainWindow::tr("Limited to the selection"), &dialog);
        limited->setObjectName(QStringLiteral("limitedToSelection"));
        limited->setEnabled(false);
        int at = column->count();
        for (int i = 0; i < column->count(); ++i) if (qobject_cast<QDialogButtonBox *>(column->itemAt(i)->widget())) at = i;
        column->insertWidget(at, limited);
    }
    // Up and Down step every number field by 1, or a tenth or hundredth where its range is narrow (mac 76dca78, 675efd1).
    for (QDoubleSpinBox *field : dialog.findChildren<QDoubleSpinBox *>()) field->setSingleStep(arrowStep(field));
    // Edit panels share one position: each opens where the last was left, keeping its top corner on the side it was
    // moved toward, and the first opens centered on the canvas's right edge, where the layers panel begins, centered
    // top to bottom, so the picture's middle stays in view (mac a62490d, 3717575). The same width for all of them, so
    // their controls line up.
    struct SharedPosition { QPoint corner; bool right = true; };
    static std::optional<SharedPosition> remembered;
    constexpr int panelWidth = 420;   // macOS's 360, with room for the wider fonts and number fields here
    if (window) {
        // Never narrower than its rows need: a set minimum stands in for the layout's own, which would let its labels be cut
        // off. The rows are measured as they'll be drawn, in the theme's font.
        for (QWidget *child : dialog.findChildren<QWidget *>()) child->ensurePolished();
        dialog.ensurePolished();
        if (QLayout *rows = dialog.layout()) { rows->invalidate(); rows->activate(); }
        dialog.setMinimumWidth(std::max({dialog.minimumWidth(), panelWidth, dialog.minimumSizeHint().width()}));
        // A dialog that was given a size keeps it (Camera Raw); the rest take what their layout asks for.
        QSize size = dialog.testAttribute(Qt::WA_Resized) ? dialog.size() : dialog.sizeHint().expandedTo(QSize(panelWidth, 0));
        size.setHeight(std::min(size.height(), std::max(300, window->height() - 120)));
        dialog.resize(size.expandedTo(dialog.minimumSize()));
        // Wayland leaves placing windows to the compositor (a client cannot move its own), so the panel goes wherever it
        // puts it, attached to the window; where windows can be placed (X11), as above.
        if (!QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) {
            QPoint position;
            if (remembered) position = remembered->right ? remembered->corner - QPoint(dialog.frameGeometry().width(), 0) : remembered->corner;
            else if (canvas) {
                const QRect area(canvas->mapToGlobal(QPoint(0, 0)), canvas->size());
                position = QPoint(area.right() - dialog.width() / 2, area.center().y() - dialog.height() / 2);
            } else position = window->mapToGlobal(QPoint(window->width() - dialog.width() - 20, 110));
            const QRect bounds = window->frameGeometry();
            position.setX(std::clamp(position.x(), bounds.left(), std::max(bounds.left(), bounds.right() - dialog.width())));
            position.setY(std::clamp(position.y(), bounds.top(), std::max(bounds.top(), bounds.bottom() - dialog.height())));
            dialog.move(position);
        }
    }
    dialog.setProperty("compositorFloatingEditor",true);
    dialog.show();
    QEventLoop loop;
    QObject::connect(&dialog, &QDialog::finished, &loop, &QEventLoop::quit);
    loop.exec();
    dialog.setProperty("compositorFloatingEditor",false);
    if (window) {
        const QRect frame = dialog.frameGeometry(); // move() places the frame, so the frame is what's remembered
        const bool right = frame.center().x() >= window->frameGeometry().center().x();
        remembered = SharedPosition{right ? QPoint(frame.left() + frame.width(), frame.top()) : frame.topLeft(), right};
    }
    for (const auto &[widget, enabled] : widgetStates) widget->setEnabled(enabled);
    for (const auto &[action, enabled] : actionStates) if (action) action->setEnabled(enabled);
    if (canvas) canvas->setEditorInteractionBlocked(canvasWasBlocked);
    return dialog.result();
}

// "Working…" while a background job runs: the panel with an indeterminate bar, and Cancel (or Escape) when it can stop.
class BusyPanel : public PanelDialog {
public:
    BusyPanel(QWidget *parent, const QString &title, const QString &text, std::function<void()> cancel = {})
        : PanelDialog(parent, title), cancel_(std::move(cancel))
    {
        panel()->setMinimumWidth(380);
        addLabel(title, QStringLiteral("messageTitle"), 0);
        addLabel(text, QStringLiteral("messageText"), 12);
        content()->addSpacing(14);
        auto *bar = new QProgressBar(panel());
        bar->setRange(0, 0); bar->setTextVisible(false); bar->setAccessibleName(text);
        content()->addWidget(bar);
        if (cancel_) addButtons(QDialogButtonBox::Cancel, QDialogButtonBox::Cancel);
    }
    // The job is over: put the panel away. Not close(), whose closeEvent goes through reject() and would either be
    // refused (nothing to stop) or report a cancel the person never asked for.
    void finish() { done_ = true; QDialog::done(QDialog::Accepted); }
    void reject() override
    {
        if (!cancel_ || done_) return;   // nothing to stop: Escape does nothing
        done_ = true; cancel_(); QDialog::reject();
    }
    void done(int result) override
    {
        if (result == int(QDialogButtonBox::Cancel)) { reject(); return; }
        QDialog::done(result);
    }
private:
    std::function<void()> cancel_;
    bool done_ = false;
};

// An About window in the panel: the icon beside a heading and a few paragraphs with links, and Close.
void showAboutPanel(QWidget *parent, const QString &title, const QIcon &icon, const QString &heading, const QString &html)
{
    PanelDialog dialog(parent, title);
    dialog.panel()->setFixedWidth(540);   // a set width lets the wrapped paragraphs work out their height
    auto *row = new QHBoxLayout;
    row->setSpacing(18);
    if (!icon.isNull()) {
        auto *image = new QLabel(dialog.panel());
        image->setPixmap(icon.pixmap(64, 64));
        image->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
        image->setFixedWidth(68);
        row->addWidget(image, 0, Qt::AlignTop);
    }
    auto *column = new QVBoxLayout;
    column->setSpacing(10);
    column->addWidget(PanelDialog::makeLabel(dialog.panel(), heading, QStringLiteral("messageTitle")));
    column->addWidget(PanelDialog::makeLabel(dialog.panel(), html, QStringLiteral("messageText"), Qt::RichText));
    row->addLayout(column, 1);
    dialog.content()->addLayout(row);
    dialog.addButtons(QDialogButtonBox::Close, QDialogButtonBox::Close);
    dialog.layout()->setSizeConstraint(QLayout::SetFixedSize);
    dialog.exec();
}

static std::function<std::optional<QMessageBox::StandardButton>(const QString &title, const QString &text)> sMessageDialogHook = nullptr;

QMessageBox::StandardButton showMessage(QWidget *parent, const QString &title, const QString &text,
                                        const QString &detail = QString(),
                                        QMessageBox::StandardButtons buttons = QMessageBox::Ok,
                                        QMessageBox::StandardButton defaultButton = QMessageBox::NoButton,
                                        const QHash<int, QString> &labels = {})
{
    if (sMessageDialogHook) {
        auto simulated = sMessageDialogHook(title, text);
        if (simulated.has_value()) {
            return *simulated;
        }
    }

    PanelDialog dialog(parent, title);
    dialog.setAccessibleDescription(detail.isEmpty() ? text : text + QLatin1Char('\n') + detail);
    dialog.addLabel(title, QStringLiteral("messageTitle"), 0);
    dialog.addLabel(text, QStringLiteral("messageText"), 12);
    if (!detail.isEmpty()) dialog.addLabel(detail, QStringLiteral("messageDetail"), 8);
    if (defaultButton == QMessageBox::NoButton) {
        if (buttons.testFlag(QMessageBox::Save)) defaultButton = QMessageBox::Save;
        else if (buttons.testFlag(QMessageBox::Open)) defaultButton = QMessageBox::Open;
        else if (buttons.testFlag(QMessageBox::Yes)) defaultButton = QMessageBox::Yes;
        else if (buttons.testFlag(QMessageBox::Ok)) defaultButton = QMessageBox::Ok;
    }
    dialog.addButtons(QDialogButtonBox::StandardButtons(int(buttons)), QDialogButtonBox::StandardButton(int(defaultButton)), labels);
    const int result = dialog.exec();
    if (result == QDialog::Rejected || result == QMessageBox::NoButton)
        return buttons.testFlag(QMessageBox::Cancel) ? QMessageBox::Cancel : QMessageBox::NoButton;
    return QMessageBox::StandardButton(result);
}

class HueSpectrumWidget final : public QWidget {
public:
    explicit HueSpectrumWidget(QWidget *parent = nullptr) : QWidget(parent) { setFixedHeight(58); setMinimumWidth(330); }
    HueSaturationSettings *settings = nullptr;
    std::function<void()> changed;

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (!settings) return;
        QPainter painter(this); painter.setRenderHint(QPainter::Antialiasing);
        const int slices = std::max(1, width());
        for (int x = 0; x < slices; ++x) {
            const double sourceHue = (x + .5) / slices * 360.0;
            double shift = 0;
            for (size_t i = 0; i < settings->adjustments.size(); ++i)
                shift += settings->adjustments[i].hue * settings->weight(ColorRange(i), sourceHue);
            const double shownHue = std::fmod(sourceHue + shift + 720.0, 360.0);
            painter.fillRect(QRect(x, 0, 2, 15), QColor::fromHslF(sourceHue / 360.0, 1, .5));
            painter.fillRect(QRect(x, 39, 2, 15), QColor::fromHslF(shownHue / 360.0, 1, .5));
        }
        const HueBand &band = settings->bands[size_t(settings->range)];
        const std::array<double,4> handles{band.falloffStart, band.rangeStart, band.rangeEnd, band.falloffEnd};
        painter.setPen(Qt::NoPen); painter.setBrush(palette().color(QPalette::Text));
        for (int i = 0; i < 4; ++i) {
            const double x = handles[size_t(i)] / 360.0 * width();
            if (i == 1 || i == 2) painter.drawRect(QRectF(x - 1, 18, 2, 17));
            else { QPolygonF mark; mark << QPointF(x, 21) << QPointF(x - 4, 27) << QPointF(x + 4, 27); painter.drawPolygon(mark); }
        }
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (!settings || settings->range == ColorRange::Master || event->button() != Qt::LeftButton) return;
        const double degrees = std::clamp(event->position().x() / std::max(1, width()) * 360.0, 0.0, 359.999);
        const HueBand &band = settings->bands[size_t(settings->range)];
        const std::array<double,4> handles{band.falloffStart, band.rangeStart, band.rangeEnd, band.falloffEnd};
        double nearest = 361; dragging_ = 0;
        for (int i = 0; i < 4; ++i) { const double gap = std::abs(handles[size_t(i)] - degrees); const double circular = std::min(gap, 360 - gap); if (circular < nearest) { nearest = circular; dragging_ = i; } }
        moveHandle(degrees); event->accept();
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (dragging_ < 0 || !(event->buttons() & Qt::LeftButton)) return;
        moveHandle(std::clamp(event->position().x() / std::max(1, width()) * 360.0, 0.0, 359.999)); event->accept();
    }
    void mouseReleaseEvent(QMouseEvent *) override { dragging_ = -1; }
private:
    void moveHandle(double degrees) { if (settings->bands[size_t(settings->range)].setHandle(dragging_, degrees)) { update(); if (changed) changed(); } }
    int dragging_ = -1;
};

class CurveEditorWidget final : public QWidget {
public:
    explicit CurveEditorWidget(QWidget *parent = nullptr) : QWidget(parent) { setMinimumSize(260, 260); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding); }
    CurvesSettings *settings = nullptr;
    std::function<void()> changed;
    std::function<void(int)> selectionChanged;
    [[nodiscard]] int selectedIndex() const { return selected_; }
    // The untouched diagonal, from black to white.
    static bool isStraight(const QVector<CurvePoint> &points)
    {
        return points.size() == 2 && points[0].x == 0 && points[0].y == 0 && points[1].x == 255 && points[1].y == 255;
    }
    void clearSelection() { selected_ = dragging_ = -1; update(); if (selectionChanged) selectionChanged(-1); }
    void selectIndex(int index) { selected_ = index; update(); if (selectionChanged) selectionChanged(index); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const theme::PaintedColors colors = theme::paintedColors(palette());
        QPainter painter(this); painter.fillRect(rect(), colors.graph);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(colors.graphGrid, 1));
        for (int i = 0; i <= 4; ++i) { const double fraction = i / 4.0; painter.drawLine(QPointF(fraction * width(), 0), QPointF(fraction * width(), height())); painter.drawLine(QPointF(0, fraction * height()), QPointF(width(), fraction * height())); }
        if (!settings) return;
        const int channel = std::clamp(settings->channel, 0, 3);
        const bool light = !theme::isDark(palette());
        // Each channel's curve color: RGB in white (dark ink in Light), then red, green and blue, deeper in Light to
        // stand out on its paler graph (mac 37ff76d, 89b1fad).
        const std::array<QColor, 4> curveColors = light
            ? std::array<QColor, 4>{QColor::fromRgbF(.15f, .15f, .15f), QColor::fromRgbF(.84f, .16f, .13f), QColor::fromRgbF(.1f, .55f, .2f), QColor::fromRgbF(.15f, .4f, .9f)}
            : std::array<QColor, 4>{QColor(Qt::white), QColor::fromRgbF(1, .27f, .23f), QColor::fromRgbF(.2f, .85f, .3f), QColor::fromRgbF(.3f, .55f, 1)};
        if (channel > 0) {
            // A color channel's graph runs from its color, top left, to its opposite, bottom right, as in Photoshop:
            // raising the curve adds the color and lowering it adds the opposite. Dark, so the curve and grid stay
            // clear; in Light, pale tints under a darker grid.
            const auto tone = [light](const std::array<double, 3> &c) {
                return light ? QColor::fromRgbF(float(.73 + c[0] * .19), float(.73 + c[1] * .19), float(.73 + c[2] * .19))
                             : QColor::fromRgbF(float(c[0] * .32), float(c[1] * .27), float(c[2] * .36));
            };
            std::array<double, 3> color{0, 0, 0}, opposite{1, 1, 1};
            color[size_t(channel - 1)] = 1; opposite[size_t(channel - 1)] = 0;
            QLinearGradient wash(QPointF(0, 0), QPointF(width(), height()));
            wash.setColorAt(0, tone(color)); wash.setColorAt(1, tone(opposite));
            painter.fillRect(rect(), wash);
            painter.setPen(QPen(light ? QColor(0, 0, 0, 26) : QColor(255, 255, 255, 31), 1));
            for (int i = 0; i <= 4; ++i) { const double fraction = i / 4.0; painter.drawLine(QPointF(fraction * width(), 0), QPointF(fraction * width(), height())); painter.drawLine(QPointF(0, fraction * height()), QPointF(width(), fraction * height())); }
        }
        const auto curvePath = [&](int c) {
            QPainterPath path;
            for (int x = 0; x <= 255; ++x) { const QPointF point(x / 255.0 * width(), (1 - settings->value(x, c) / 255.0) * height()); if (!x) path.moveTo(point); else path.lineTo(point); }
            return path;
        };
        painter.setBrush(Qt::NoBrush);
        // On RGB, each color channel that's been changed shows behind it in its own color, as in Photoshop.
        if (channel == 0)
            for (int c = 1; c <= 3; ++c)
                if (!isStraight(settings->channels[size_t(c)])) { painter.setPen(QPen(curveColors[size_t(c)], 1.5)); painter.drawPath(curvePath(c)); }
        painter.setPen(QPen(curveColors[size_t(channel)], 2)); painter.drawPath(curvePath(channel));
        const auto &curve = settings->channels[size_t(channel)];
        painter.setPen(QPen(light ? QColor(0, 0, 0, 90) : QColor(25, 25, 25), 1));
        for (int i = 0; i < curve.size(); ++i) { const QPointF point(curve[i].x / 255.0 * width(), (1 - curve[i].y / 255.0) * height()); painter.setBrush(i == selected_ ? palette().color(QPalette::Highlight) : curveColors[size_t(channel)]); painter.drawEllipse(point, 4, 4); }
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (!settings || event->button() != Qt::LeftButton) return;
        auto &curve = settings->channels[size_t(std::clamp(settings->channel, 0, 3))];
        const QPointF at = event->position(); double nearest = 1e9; int index = -1;
        for (int i = 0; i < curve.size(); ++i) { const QPointF point(curve[i].x / 255.0 * width(), (1 - curve[i].y / 255.0) * height()); const double distance = QLineF(point, at).length(); if (distance < nearest) { nearest = distance; index = i; } }
        const double x = std::clamp(at.x() / std::max(1, width()) * 255.0, 0.0, 255.0);
        const double y = std::clamp((1 - at.y() / std::max(1, height())) * 255.0, 0.0, 255.0);
        if (nearest >= 14) {
            if (curve.size() >= 32 || x <= 1 || x >= 254 || std::any_of(curve.cbegin(), curve.cend(), [x](const CurvePoint &point) { return std::abs(point.x - x) <= 1; })) return;
            curve.push_back({x, y}); std::sort(curve.begin(), curve.end(), [](const CurvePoint &a, const CurvePoint &b) { return a.x < b.x; });
            for (int i = 0; i < curve.size(); ++i) if (qFuzzyCompare(curve[i].x + 1, x + 1)) { index = i; break; }
        }
        dragging_ = selected_ = index; moveSelected(at); if (selectionChanged) selectionChanged(selected_); event->accept();
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (dragging_ < 0 || !(event->buttons() & Qt::LeftButton)) return;
        moveSelected(event->position()); event->accept();
    }
    void mouseReleaseEvent(QMouseEvent *) override { dragging_ = -1; }
private:
    void moveSelected(const QPointF &at)
    {
        if (!settings) return;
        auto &curve = settings->channels[size_t(std::clamp(settings->channel, 0, 3))];
        if (selected_ < 0 || selected_ >= curve.size()) return;
        const double x = std::clamp(at.x() / std::max(1, width()) * 255.0, 0.0, 255.0);
        curve[selected_].y = std::clamp((1 - at.y() / std::max(1, height())) * 255.0, 0.0, 255.0);
        if (selected_ > 0 && selected_ + 1 < curve.size()) curve[selected_].x = std::clamp(x, curve[selected_ - 1].x + 1, curve[selected_ + 1].x - 1);
        update(); if (selectionChanged) selectionChanged(selected_); if (changed) changed();
    }
    int selected_ = -1;
    int dragging_ = -1;
};

class LevelsHistogramWidget final : public QWidget {
public:
    explicit LevelsHistogramWidget(QWidget *parent = nullptr) : QWidget(parent) { setMinimumSize(256, 130); }
    const LevelsHistogram *histogram = nullptr;
    std::function<int()> channel;
protected:
    void paintEvent(QPaintEvent *) override
    {
        const theme::PaintedColors palette = theme::paintedColors(this->palette());
        QPainter painter(this); painter.fillRect(rect(), palette.graph); if (!histogram || !channel) return;
        const int selected = std::clamp(channel(), 0, 3); const auto &bins = (*histogram)[size_t(selected)]; double peak = 0; for (double value : bins) peak = std::max(peak, value); if (peak <= 0) return;
        const QColor colors[] = {palette.graphLuminance, QColor(230, 70, 70), QColor(70, 210, 100), QColor(70, 130, 235)}; painter.setPen(Qt::NoPen); painter.setBrush(colors[selected]);
        for (int x = 0; x < 256; ++x) { const double height = std::clamp(bins[size_t(x)] / peak, 0.0, 1.0) * this->height(); painter.drawRect(QRectF(x * width() / 256.0, this->height() - height, width() / 256.0 + .5, height)); }
        // In Light, an edge, so the faint well doesn't fade into the panel (mac 89b1fad).
        if (!theme::isDark(this->palette())) { painter.setPen(QPen(QColor(0, 0, 0, 36), 1)); painter.setBrush(Qt::NoBrush); painter.drawRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5)); }
    }
};

class LevelsHandleWidget final : public QWidget {
public:
    explicit LevelsHandleWidget(bool output, QWidget *parent = nullptr) : QWidget(parent), output_(output) { setFixedHeight(output ? 34 : 20); setMinimumWidth(256); }
    LevelsSettings *settings = nullptr;
    std::function<int()> channel;
    std::function<void()> changed;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this); painter.setRenderHint(QPainter::Antialiasing); if (!settings || !channel) return;
        if (output_) { QLinearGradient gradient(0, 0, width(), 0); gradient.setColorAt(0, Qt::black); gradient.setColorAt(1, Qt::white); painter.fillRect(QRect(0, 0, width(), 14), gradient); }
        const LevelRange &range = settings->ranges[size_t(std::clamp(channel(), 0, 3))]; const double gammaPosition = range.black + (range.white - range.black) * std::pow(.5, range.gamma);
        const std::array<double,3> input{range.black, gammaPosition, range.white}; const std::array<double,2> output{range.outputBlack, range.outputWhite}; const int count = output_ ? 2 : 3;
        for (int i = 0; i < count; ++i) { const double value = output_ ? output[size_t(i)] : input[size_t(i)]; const double x = value / 255.0 * width(); const double top = output_ ? 17 : 2; QPolygonF triangle; triangle << QPointF(x, top) << QPointF(x - 6, top + 11) << QPointF(x + 6, top + 11); painter.setPen(QPen(!theme::isDark(palette()) && i + 1 == count ? QColor(140, 140, 140) : QColor(120, 120, 120), 1)); painter.setBrush(i == 0 ? Qt::black : i + 1 == count ? Qt::white : QColor(130, 130, 130)); painter.drawPolygon(triangle); }
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (!settings || !channel || event->button() != Qt::LeftButton) return;
        const LevelRange &range = settings->ranges[size_t(std::clamp(channel(), 0, 3))];
        const double gammaPosition = range.black + (range.white - range.black) * std::pow(.5, range.gamma); const std::array<double,3> input{range.black, gammaPosition, range.white}; const std::array<double,2> output{range.outputBlack, range.outputWhite}; const int count = output_ ? 2 : 3;
        double nearest = 1e9; dragging_ = 0; const double value = event->position().x() / std::max(1, width()) * 255.0;
        for (int i = 0; i < count; ++i) { const double distance = std::abs((output_ ? output[size_t(i)] : input[size_t(i)]) - value); if (distance < nearest) { nearest = distance; dragging_ = i; } }
        moveHandle(value); event->accept();
    }
    void mouseMoveEvent(QMouseEvent *event) override { if (dragging_ < 0 || !(event->buttons() & Qt::LeftButton)) return; moveHandle(event->position().x() / std::max(1, width()) * 255.0); event->accept(); }
    void mouseReleaseEvent(QMouseEvent *) override { dragging_ = -1; }
private:
    void moveHandle(double raw)
    {
        LevelRange &range = settings->ranges[size_t(std::clamp(channel(), 0, 3))]; const double value = std::clamp(raw, 0.0, 255.0);
        if (output_) { if (dragging_ == 0) range.outputBlack = std::round(value); else range.outputWhite = std::round(value); }
        else if (dragging_ == 0) range.black = std::min(range.white - 1, std::round(value));
        else if (dragging_ == 2) range.white = std::max(range.black + 1, std::round(value));
        else { const double fraction = std::clamp((value - range.black) / (range.white - range.black), .001, .999); range.gamma = std::log(fraction) / std::log(.5); }
        update(); if (changed) changed();
    }
    bool output_ = false;
    int dragging_ = -1;
};

// The tab's close cross, drawn when it is painted, in the theme's tones (so a theme switch carries it along).
class TabCloseIconEngine final : public QIconEngine {
public:
    QIconEngine *clone() const override { return new TabCloseIconEngine; }
    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State) override
    {
        const QPalette palette = QGuiApplication::palette();
        const QColor text = palette.color(QPalette::WindowText), window = palette.color(QPalette::Window);
        const QColor color = mode == QIcon::Disabled ? palette.color(QPalette::Disabled, QPalette::WindowText)
            : mode == QIcon::Active ? text : theme::mix(text, window, .3);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const double unit = std::min(rect.width(), rect.height()) / 12.0;
        painter->translate(QRectF(rect).center() - QPointF(6 * unit, 6 * unit));
        painter->setPen(QPen(color, 1.25 * unit, Qt::SolidLine, Qt::RoundCap));
        painter->drawLine(QPointF(3.75 * unit, 3.75 * unit), QPointF(8.25 * unit, 8.25 * unit));
        painter->drawLine(QPointF(8.25 * unit, 3.75 * unit), QPointF(3.75 * unit, 8.25 * unit));
        painter->restore();
    }
    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap result(size); result.fill(Qt::transparent);
        QPainter painter(&result); paint(&painter, QRect(QPoint(), size), mode, state);
        return result;
    }
};

QIcon tabCloseIcon() { return QIcon(new TabCloseIconEngine); }

QWidget *createTabCloseButton(QWidget *parent)
{
    auto *container = new QWidget(parent);
    container->setFixedSize(26, 20);
    auto *layout = new QHBoxLayout(container);
    layout->setContentsMargins(0, 0, 6, 0);
    layout->setSpacing(0);
    auto *closeButton = new QToolButton(container);
    closeButton->setObjectName(QStringLiteral("documentTabClose"));
    closeButton->setIcon(tabCloseIcon());
    closeButton->setIconSize(QSize(12, 12));
    closeButton->setFixedSize(20, 20);
    closeButton->setToolTip(QObject::tr("Close tab"));
    closeButton->setCursor(Qt::PointingHandCursor);
    closeButton->setAutoRaise(true);
    layout->addWidget(closeButton);
    return container;
}

// The Layers panel's row tones, from the palette, so rows read on a dark and a light scheme alike.
struct LayerRowColors {
    QColor selected, eyeOn, eyeOff, textOn, textOff, glyph, clip, thumb, frame, badge, text, maskBg, secondary, strong;
    explicit LayerRowColors(const QPalette &palette)
    {
        const QColor W = palette.color(QPalette::Window), T = palette.color(QPalette::WindowText);
        const bool dark = W.lightnessF() < .5;
        selected = theme::mix(W, T, dark ? .16 : .11);
        eyeOn = theme::mix(T, W, .2); eyeOff = theme::mix(T, W, .6);
        textOn = theme::mix(T, W, .06); textOff = theme::mix(T, W, .45);
        glyph = theme::mix(T, W, .22); secondary = theme::mix(T, W, .38);
        clip = dark ? theme::mix(palette.color(QPalette::Highlight), Qt::white, .45) : palette.color(QPalette::Highlight).darker(110);
        thumb = theme::mix(W, T, .115); frame = theme::mix(W, T, .3); maskBg = theme::mix(W, T, .095);
        badge = W; text = T; strong = dark ? QColor(Qt::white) : QColor(Qt::black);
    }
};

class LayerDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &index) const override
    {
        if (index.data(LayerListModel::IsEffectRole).toBool()) {
            return {220, 24};
        }
        return {220, 54};
    }

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        auto *editor = new QLineEdit(parent); editor->setFrame(false); return editor;
    }
    void setEditorData(QWidget *widget, const QModelIndex &index) const override
    {
        if (auto *editor = qobject_cast<QLineEdit *>(widget)) { editor->setText(index.data(Qt::DisplayRole).toString()); editor->selectAll(); }
    }
    void setModelData(QWidget *widget, QAbstractItemModel *model, const QModelIndex &index) const override
    {
        if (auto *editor = qobject_cast<QLineEdit *>(widget)) model->setData(index, editor->text(), Qt::EditRole);
    }
    void updateEditorGeometry(QWidget *widget, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const int depth = std::min(index.data(Qt::UserRole + 1).toInt(), 8);
        widget->setGeometry(option.rect.adjusted(80 + depth * 18, 7, -7, -25));
    }

    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const LayerRowColors rc(option.palette);
        if (index.data(LayerListModel::IsEffectRole).toBool()) {
            p->save();
            const QRect r = option.rect;
            if (option.state.testFlag(QStyle::State_Selected)) p->fillRect(r.adjusted(2, 1, -2, -1), rc.selected);
            const bool checked = index.data(Qt::CheckStateRole).toInt() == Qt::Checked;
            const int depth = index.data(Qt::UserRole + 1).toInt();
            const int indent = std::min(depth, 8) * 18;
            const int eyeX = r.left() + 38 + indent;

            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(QPen(checked ? rc.eyeOn : rc.eyeOff, 1.4));
            p->drawEllipse(QRectF(eyeX, r.center().y() - 4, 15, 8));
            if (checked) { p->setBrush(rc.eyeOn); p->drawEllipse(QPointF(eyeX + 7.5, r.center().y()), 2.1, 2.1); }

            const int textX = eyeX + 24;
            p->setPen(checked ? rc.textOn : rc.textOff);
            QFont font = option.font; font.setPointSizeF(scaledPoints(option.font, .92)); p->setFont(font);
            p->drawText(QRect(textX, r.top(), r.right() - textX - 8, r.height()), Qt::AlignVCenter | Qt::AlignLeft, index.data().toString());
            p->restore();
            return;
        }

        p->save();
        const QRect r = option.rect;
        if (option.state.testFlag(QStyle::State_Selected)) p->fillRect(r.adjusted(2, 1, -2, -1), rc.selected);
        const bool checked = index.data(Qt::CheckStateRole).toInt() == Qt::Checked;
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(checked ? rc.eyeOn : rc.eyeOff, 1.4));
        p->drawEllipse(QRectF(r.left() + 9, r.center().y() - 4, 15, 8));
        if (checked) { p->setBrush(rc.eyeOn); p->drawEllipse(QPointF(r.left() + 16.5, r.center().y()), 2.1, 2.1); }

        const int depth = index.data(Qt::UserRole + 1).toInt();
        const bool clipped = index.data(Qt::UserRole + 4).toBool();
        const bool group = index.data(Qt::UserRole + 2).toBool();
        const int indent = std::min(depth, 8) * 18;
        const int thumbX = r.left() + 34 + indent;
        if (group) {
            p->setPen(rc.glyph);
            p->drawText(QRect(r.left() + 27 + indent, r.top(), 16, r.height()), Qt::AlignCenter,
                        index.data(Qt::UserRole + 5).toBool() ? QStringLiteral("⌄") : QStringLiteral("›"));
        } else if (clipped) { p->setPen(rc.clip); p->drawText(QRect(r.left() + 27 + indent, r.top(), 18, r.height()), Qt::AlignCenter, QStringLiteral("↳")); }
        QRect thumb(thumbX, r.top() + 9, 36, 36);
        p->fillRect(thumb, rc.thumb);
        const bool adjustmentLayer = index.data(Qt::UserRole).toString().startsWith(QObject::tr("Adjustment"));
        if (group || adjustmentLayer) {
            // Drawn here, in the same line style as the tool icons: system icon themes are missing or foreign-looking.
            p->setPen(QPen(rc.glyph, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin)); p->setBrush(Qt::NoBrush);
            const QRectF box = QRectF(thumb).adjusted(8, 9, -8, -9);
            if (group) {
                QPainterPath folder;
                folder.moveTo(box.left(), box.top() + 3); folder.lineTo(box.left(), box.bottom()); folder.lineTo(box.right(), box.bottom());
                folder.lineTo(box.right(), box.top() + 3); folder.lineTo(box.left() + 6, box.top() + 3); folder.lineTo(box.left() + 4, box.top());
                folder.lineTo(box.left(), box.top()); folder.closeSubpath();
                p->drawPath(folder);
            } else {
                const QPointF c = QRectF(thumb).center(); const double radius = 7.5;
                p->drawEllipse(c, radius, radius);
                QPainterPath half; half.moveTo(c.x(), c.y() - radius); half.arcTo(QRectF(c.x() - radius, c.y() - radius, radius * 2, radius * 2), 90, -180); half.closeSubpath();
                p->setBrush(rc.glyph); p->drawPath(half);
            }
        } else {
            const QIcon icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
            if (!icon.isNull()) icon.paint(p, thumb.adjusted(1, 1, -1, -1), Qt::AlignCenter);
        }
        // The eye above leaves a filled brush behind: the frames are outlines only, or they paint over the picture.
        p->setBrush(Qt::NoBrush);
        p->setPen(rc.frame); p->drawRect(thumb);
        if (index.data(Qt::UserRole + 20).toBool()) {   // editable text badge
            const QRect badge(thumb.right() - 11, thumb.bottom() - 11, 11, 11);
            p->fillRect(badge, rc.badge); p->setPen(rc.text);
            QFont badgeFont = option.font; badgeFont.setPointSizeF(scaledPoints(option.font, .75)); badgeFont.setBold(true); p->setFont(badgeFont);
            p->drawText(badge, Qt::AlignCenter, QStringLiteral("T"));
        }

        const int shape = index.data(Qt::UserRole + 21).toInt();
        if (shape) {
            const QRectF badge(thumb.right()-12, thumb.bottom()-12, 12, 12);
            p->fillRect(badge, rc.badge); p->setPen(QPen(rc.text, 1)); p->setBrush(Qt::NoBrush);
            const QRectF icon = badge.adjusted(2,2,-2,-2);
            if (shape == int(ShapeKind::Ellipse)+1) p->drawEllipse(icon);
            else if (shape == int(ShapeKind::Line)+1) p->drawLine(icon.bottomLeft(), icon.topRight());
            else p->drawRect(icon);
        }

        const QImage mask = index.data(Qt::UserRole + 3).value<QImage>();
        int textStart = thumb.right() + 10;
        if (!mask.isNull()) {
            QRect maskRect(thumb.right() + 6, r.top() + 9, 36, 36);
            p->fillRect(maskRect, rc.maskBg);
            p->drawImage(maskRect, mask);
            p->setBrush(Qt::NoBrush);
            p->setPen(rc.frame); p->drawRect(maskRect);
            if (index.data(Qt::UserRole + 7).toBool()) { p->setPen(QPen(QColor(226, 80, 80), 2)); p->drawLine(maskRect.bottomLeft() + QPoint(2, -2), maskRect.topRight() + QPoint(-2, 2)); }
            if (index.data(Qt::UserRole + 8).toBool()) {
                // The chain between the thumbnails while layer and mask are linked; empty (still clickable) once unlinked.
                if (index.data(Qt::UserRole + 9).toBool()) {
                    p->setPen(QPen(rc.secondary, 1.2)); p->setBrush(Qt::NoBrush);
                    const QPointF c(thumb.right() + 3.5, thumb.center().y());
                    p->drawRoundedRect(QRectF(c.x() - 2, c.y() - 6, 4, 7), 2, 2);
                    p->drawRoundedRect(QRectF(c.x() - 2, c.y() - 1, 4, 7), 2, 2);
                }
            }
            if (index.data(Qt::UserRole + 6).toBool()) { p->setPen(QPen(rc.strong, 2)); p->setBrush(Qt::NoBrush); p->drawRect(maskRect.adjusted(1, 1, -1, -1)); }
            textStart = maskRect.right() + 8;
        }

        const int textX = textStart;
        const bool hasEffects = index.data(LayerListModel::HasEffectsRole).toBool();
        const int textRight = hasEffects ? r.right() - 36 : r.right() - 7;
        p->setPen(rc.text);
        QFont mainFont = option.font; mainFont.setPointSizeF(scaledPoints(option.font, .92)); p->setFont(mainFont);
        p->drawText(QRect(textX, r.top() + 8, textRight - textX, 21), Qt::AlignVCenter | Qt::AlignLeft, index.data().toString());
        p->setPen(rc.secondary);
        QFont smallFont = option.font; smallFont.setPointSizeF(scaledPoints(option.font, .83)); p->setFont(smallFont);
        p->drawText(QRect(textX, r.top() + 28, textRight - textX, 17), Qt::AlignVCenter | Qt::AlignLeft, index.data(Qt::UserRole).toString());

        if (hasEffects) {
            const bool expanded = index.data(LayerListModel::EffectsExpandedRole).toBool();
            p->setPen(rc.secondary);
            QFont fxFont = option.font; fxFont.setPointSizeF(scaledPoints(option.font, .83)); p->setFont(fxFont);
            p->drawText(QRect(r.right() - 34, r.top() + 18, 30, 20), Qt::AlignCenter,
                        expanded ? QStringLiteral("fx ⌄") : QStringLiteral("fx ›"));
        }

        p->restore();
    }
};

QToolButton *toolButton(QWidget *parent, int icon, const QString &tip, bool selected = false)
{
    auto *button = new QToolButton(parent);
    button->setIcon(editorIcon(icon));
    button->setIconSize(QSize(22, 22));
    button->setToolTip(tip);
    button->setAccessibleName(tip);
    button->setCheckable(true);
    button->setChecked(selected);
    button->setAutoExclusive(true);
    button->setFixedSize(34, 34);
    return button;
}

QDoubleSpinBox *numberField(QWidget *parent, const QString &label, double maximum = 1000000.0,
                            ScrubLabel **outLabel = nullptr, double sensitivity = 1.0,
                            std::optional<double> step = std::nullopt)
{
    auto *field = new QDoubleSpinBox(parent);
    if (!outLabel) {
        field->setPrefix(label + QStringLiteral("  "));
    }
    field->setRange(-maximum, maximum);
    field->setDecimals(0);
    field->setButtonSymbols(QAbstractSpinBox::NoButtons);
    field->setMinimumWidth(outLabel ? 54 : 84);
    field->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    field->setKeyboardTracking(false);
    if (outLabel) {
        field->setAccessibleName(label);
        *outLabel = new ScrubLabel(label, field, sensitivity, step, parent);
    }
    return field;
}

QJsonObject levelsAdjustment(const LevelsSettings &settings)
{
    return RasterOperations::levelsSettingsToJson(settings);
}

QJsonObject curvesAdjustment(const CurvesSettings &settings)
{
    return RasterOperations::curvesSettingsToJson(settings);
}

QJsonObject hueAdjustment(const HueSaturationSettings &settings)
{
    return RasterOperations::hueSaturationSettingsToJson(settings);
}

class PSDConversionDialog final : public QDialog {
public:
    PSDConversionDialog(const QString &fileName, const QVector<PSDConversion> &conversions, QWidget *parent = nullptr)
        : QDialog(parent)
    {
        setWindowTitle(QCoreApplication::translate("MainWindow", "Open “%1”?").arg(fileName));
        setMinimumSize(520, 360);
        auto *layout = new QVBoxLayout(this);
        layout->setSpacing(12);

        auto *title = new QLabel(QCoreApplication::translate("MainWindow", "Open “%1”?").arg(fileName), this);
        QFont f = title->font();
        f.setBold(true);
        f.setPointSize(f.pointSize() + 2);
        title->setFont(f);
        layout->addWidget(title);

        auto *subtitle = new QLabel(QCoreApplication::translate("MainWindow", "Compositor will convert these Photoshop features. Nothing is applied until you continue."), this);
        subtitle->setObjectName(QStringLiteral("dialogSubtitle"));
        subtitle->setWordWrap(true);
        layout->addWidget(subtitle);

        auto *list = new QListWidget(this);
        list->setAlternatingRowColors(true);
        for (const auto &conv : conversions) {
            auto *item = new QListWidgetItem(list);
            auto *widget = new QWidget(list);
            auto *wLayout = new QVBoxLayout(widget);
            wLayout->setContentsMargins(6, 4, 6, 4);
            wLayout->setSpacing(2);

            auto *layerLabel = new QLabel(conv.layerName, widget);
            QFont lf = layerLabel->font();
            lf.setBold(true);
            layerLabel->setFont(lf);

            auto *msgLabel = new QLabel(conv.message, widget);
            msgLabel->setWordWrap(true);

            wLayout->addWidget(layerLabel);
            wLayout->addWidget(msgLabel);
            item->setSizeHint(widget->sizeHint());
            list->setItemWidget(item, widget);
        }
        layout->addWidget(list, 1);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        auto *importBtn = buttons->addButton(QCoreApplication::translate("MainWindow", "Import"), QDialogButtonBox::AcceptRole);
        importBtn->setDefault(true);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);
    }
};

} // namespace

// The app's message panel (with its test hook) for the other MainWindow source files.
QMessageBox::StandardButton appMessage(QWidget *parent, const QString &title, const QString &text, const QString &detail,
                                       QMessageBox::StandardButtons buttons, QMessageBox::StandardButton defaultButton,
                                       const QHash<int, QString> &labels)
{
    return showMessage(parent, title, text, detail, buttons, defaultButton, labels);
}

// Counts restores of a previewed layer, so a final render can tell whether the shown preview is still in place.
static quint64 filterRestoreEpoch = 0;
void restoreLayer(Document *doc, EditorSession &session, const QUuid &target, const Layer &original)
{
    Q_UNUSED(doc);
    ++filterRestoreEpoch;
    session.rollbackLayer(target, original);
}

Layer MainWindow::previewSource(const Layer &original, int limit)
{
    const QSize size = original.image.size();
    const int longest = std::max(size.width(), size.height());
    if (limit <= 0 || longest <= limit) return original;
    if (previewCopy_.first != original.image.cacheKey() || std::max(previewCopy_.second.image.width(), previewCopy_.second.image.height()) != limit) {
        const double factor = double(limit) / longest;
        const QSize small(std::max(1, int(size.width() * factor)), std::max(1, int(size.height() * factor)));
        // An HDR layer previews from its HDR pixels, as OK makes it; a 16-bit one from 8 bits, which is all the screen shows.
        const bool hdr = DeepImage::isHDR(original.image);
        const QImage source = hdr ? DeepImage::floating(original.image) : original.image;
        Layer copy;
        copy.image = source.scaled(small, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        copy.image = hdr ? copy.image.convertToFormat(QImage::Format_RGBA16FPx4_Premultiplied) : DeepImage::dithered(copy.image);
        copy.image.setColorSpace(original.image.colorSpace());
        previewCopy_ = {original.image.cacheKey(), copy};
    }
    Layer reduced = original;
    if (previewCopy_.second.image.isNull()) return original;
    reduced.image = previewCopy_.second.image;
    return reduced;
}

MainWindow::FilterPreviewResult MainWindow::renderFilter(const FilterPreviewRequest &request)
{
    EditorSession session;
    session.setDocument(request.snapshot);
    const bool reduced = request.fullSize.isValid();
    const auto find = [&]() -> Layer & { return *std::find_if(request.snapshot->layers.begin(), request.snapshot->layers.end(), [&](const Layer &l) { return l.id == request.target; }); };
    const QSize before = find().image.size();
    if (reduced) session.setFilterScale(double(before.width()) / request.fullSize.width());
    FilterPreviewResult result;
    // Nothing changed: the layer as it is, not its smaller copy.
    if (!request.apply(session)) { result.layer = request.original; return result; }
    result.layer = find();
    result.lastFilter = session.lastFilterAction();
    // Effects are measured in the layer's pixels, of which there are fewer here.
    if (reduced && result.layer.effects) result.layer.effects = result.layer.effects->scaled(double(before.width()) / request.fullSize.width());
    return result;
}

void MainWindow::previewFilter(QWidget *dialog, const QUuid &target, const Layer &original, std::function<bool(EditorSession &)> apply, int limit)
{
    const quint64 generation = ++filterPreviewRequested_;
    // A panel asks for its first preview before it's shown, and once more after it has closed, with OK (runFloatingDialog
    // marks it open, then closed).
    const QVariant open = dialog ? dialog->property("compositorFloatingEditor") : QVariant(false);
    const bool final = open.isValid() && !open.toBool();
    // A blank layer is filled over the canvas (Vignette).
    const QSize pixels = original.image.isNull() ? document_->canvasSize : original.image.size();
    const bool large = qint64(pixels.width()) * pixels.height() >= 262144 && !qEnvironmentVariableIsSet("COMPOSITOR_SYNC_PREVIEWS");
    const auto request = [&](const Layer &source) {
        auto snapshot = std::make_shared<Document>(*document_);
        for (Layer &layer : snapshot->layers) if (layer.id == target) layer = source;
        snapshot->activeLayerId = target;
        const QSize full = source.image.size() == original.image.size() ? QSize() : original.image.size();
        return FilterPreviewRequest{dialog, target, std::move(snapshot), std::move(apply), generation, filterRestoreEpoch, full, original};
    };
    if (final || !large) {
        // The dialog closed (or the layer is small). A completed asynchronous preview of the same request that is still on
        // the layer, made from all its pixels, is the result already.
        const bool shown = final && generation == filterPreviewApplied_ + 1 && !filterPreviewRunning_ && !filterPreviewPending_ && filterPreviewAppliedEpoch_ == filterRestoreEpoch && filterPreviewApplied_ > 0 && !filterPreviewAppliedReduced_;
        filterPreviewPending_.reset();
        filterPreviewRunning_.reset(); // A running job's result is now stale.
        if (final) previewCopy_ = {};
        if (shown) { filterPreviewApplied_ = generation; return; }
        if (final && large) {
            // On a worker, the window still drawing: the preview stays up until the result replaces it (mac commitFilter).
            const bool blocked = canvas_->editorInteractionBlocked();
            canvas_->setEditorInteractionBlocked(true);
            QApplication::setOverrideCursor(Qt::BusyCursor);
            QFutureWatcher<FilterPreviewResult> watcher;
            QEventLoop wait;
            connect(&watcher, &QFutureWatcherBase::finished, &wait, &QEventLoop::quit);
            watcher.setFuture(QtConcurrent::run([job = request(original)] { return renderFilter(job); }));
            if (!watcher.isFinished()) wait.exec(QEventLoop::ExcludeUserInputEvents);
            QApplication::restoreOverrideCursor();
            canvas_->setEditorInteractionBlocked(blocked);
            const FilterPreviewResult result = watcher.result();
            session_.adoptPreviewedLayer(target, result.layer, result.lastFilter);
        } else {
            session_.rollbackLayer(target, original);
            apply(session_);
        }
        filterPreviewApplied_ = generation;
        filterPreviewAppliedEpoch_ = filterRestoreEpoch;
        filterPreviewAppliedReduced_ = false;
        return;
    }
    filterPreviewPending_ = request(previewSource(original, limit));
    if (!filterPreviewRunning_) startFilterPreview();
}

void MainWindow::startFilterPreview()
{
    if (!filterPreviewPending_) return;
    if (!filterPreviewWatcher_) {
        filterPreviewWatcher_ = new QFutureWatcher<FilterPreviewResult>(this);
        connect(filterPreviewWatcher_, &QFutureWatcherBase::finished, this, [this] {
            const auto finished = std::move(filterPreviewRunning_);
            filterPreviewRunning_.reset();
            // Changes that arrived while it rendered don't hold this one back: it shows until the newest replaces it, so
            // dragging a slider keeps the canvas moving (mac renderFilterPreview). Only while its dialog is still open, and
            // not once the layer was put back (Preview turned off while it rendered).
            if (finished && finished->epoch == filterRestoreEpoch && finished->dialog && finished->dialog->isVisible()) {
                const FilterPreviewResult result = filterPreviewWatcher_->result();
                session_.adoptPreviewedLayer(finished->target, result.layer, result.lastFilter);
                filterPreviewApplied_ = finished->generation;
                filterPreviewAppliedEpoch_ = filterRestoreEpoch;
                filterPreviewAppliedReduced_ = finished->fullSize.isValid();
                canvas_->invalidateDocument();
            }
            startFilterPreview();
        });
    }
    filterPreviewRunning_ = std::move(filterPreviewPending_);
    filterPreviewPending_.reset();
    filterPreviewWatcher_->setFuture(QtConcurrent::run([request = *filterPreviewRunning_] { return renderFilter(request); }));
}

void MainWindow::setMessageDialogHook(std::function<std::optional<QMessageBox::StandardButton>(const QString &title, const QString &text)> hook)
{
    sMessageDialogHook = std::move(hook);
}


void MainWindow::restoreFilterLayer(const QUuid &id, const Layer &original) { restoreLayer(document_.get(), session_, id, original); }
int MainWindow::runPortDialog(QDialog &dialog) { return runFloatingDialog(dialog); }

int MainWindow::runSamplingPicker(ColorPickerDialog &picker)
{
    const auto previousOverride = colorSampleOverride_;
    const auto previousPoint = canvas_->filterPoint();
    const bool previousSampling = canvas_->pickerSampling();
    // While the color is picked, a click samples it rather than moving a filter's point (mac EditorCanvas).
    canvas_->setFilterPoint(std::nullopt);
    canvas_->setPickerSampling(true);
    picker.setCanvasSamplingHint(true);
    QPointer<ColorPickerDialog> target(&picker);
    colorSampleOverride_ = [this, target](const QPoint &point) {
        if (!target || !document_) return;
        if (const auto sampled = session_.sampleCompositeColor(QPointF(point) + QPointF(.5, .5))) target->setCurrentColor(sampled->toRgb());
    };
    const int result = runFloatingDialog(picker);
    colorSampleOverride_ = previousOverride;
    canvas_->setPickerSampling(previousSampling);
    canvas_->setFilterPoint(previousPoint);
    return result;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    initCompositorResources();
    // Up and Down step every numeric field, Shift by ten (mac 76dca78): every panel's, not only those that asked.
    qApp->installEventFilter(shiftStepFilter());
    setAcceptDrops(true);
    // Small enough for a 1366 x 768 laptop at 150% (about 910 x 512 points once the panels are in); the tool rail
    // scrolls and the panels shrink below that.
    setMinimumSize(760, 480);
    resize(1440, 860);
    setObjectName(QStringLiteral("editorWindow"));

    auto *shell = new QWidget(this);
    auto *shellLayout = new QVBoxLayout(shell);
    shellLayout->setContentsMargins(0, 0, 0, 0);
    shellLayout->setSpacing(0);

    auto *tabBar = new QWidget(shell);
    tabBar->setObjectName(QStringLiteral("tabBar"));
    tabBar->setFixedHeight(40);
    auto *tabLayout = new QHBoxLayout(tabBar);
    tabLayout->setContentsMargins(10, 6, 12, 6);
    tabLayout->setSpacing(5);
    menuRestoreButton_ = new QToolButton(tabBar);
    menuRestoreButton_->setText(QStringLiteral("≡"));
    menuRestoreButton_->setObjectName(QStringLiteral("menuRestoreButton"));
    menuRestoreButton_->setFixedSize(25, 25);
    updateMenuRestoreButton();
    tabLayout->addWidget(menuRestoreButton_);
    auto *newButton = new QToolButton(tabBar);
    newButton->setText(QStringLiteral("+"));
    newButton->setToolTip(tr("New canvas tab"));
    newButton->setObjectName(QStringLiteral("newTabButton"));
    newButton->setAccessibleName(tr("New canvas"));
    newButton->setFixedSize(28, 28);
    tabLayout->addWidget(newButton);
    tabs_ = new QTabBar(tabBar); tabs_->setObjectName(QStringLiteral("documentTabs")); tabs_->setMovable(true); tabs_->setTabsClosable(false); tabs_->setExpanding(false);
    tabs_->setElideMode(Qt::ElideRight); tabs_->setUsesScrollButtons(true); tabs_->setDrawBase(false);
    tabs_->setAcceptDrops(true); tabs_->installEventFilter(this);
    newButton->setAcceptDrops(true); newButton->setProperty("newTabDropTarget", true); newButton->installEventFilter(this);
    tabs_->addTab(tr("Untitled")); installTabCloseButton(0); tabs_->setCurrentIndex(0); tabs_->setMinimumWidth(155); tabs_->setFixedHeight(28);
    workspaceTabs_.push_back(session_);
    tabRecoveryPaths_.push_back(newRecoveryPath());
    tabWatchers_.push_back(nullptr);
    tabDigests_.push_back(std::nullopt);
    tabPendingExternalChange_.push_back(false);
    tabPendingExternalDigest_.push_back(std::nullopt);
    tabPendingExternalDoc_.push_back(nullptr);
    // When the tabs don't all fit, a pill at the far left says how many are out of view and lists them all (mac 1faf7a0);
    // the selected tab is always scrolled into view. Dragging a tab reorders it (QTabBar is movable).
    tabOverflow_ = new QToolButton(tabBar); tabOverflow_->setObjectName(QStringLiteral("tabOverflow")); tabOverflow_->setPopupMode(QToolButton::InstantPopup);
    tabOverflow_->setMenu(new QMenu(tabOverflow_)); tabOverflow_->hide();
    tabLayout->insertWidget(0, tabOverflow_);
    auto *overflowTimer = new QTimer(this); overflowTimer->setInterval(400);
    connect(overflowTimer, &QTimer::timeout, this, &MainWindow::updateTabOverflow); overflowTimer->start();
    connect(tabOverflow_->menu(), &QMenu::aboutToShow, this, [this] {
        QMenu *menu = tabOverflow_->menu(); menu->clear();
        for (int i = 0; i < tabs_->count(); ++i) {
            const bool modified = i < workspaceTabs_.size() && workspaceTabs_.at(i).isModified();
            QAction *action = menu->addAction(tabs_->tabText(i) + (modified ? QStringLiteral(" •") : QString()));
            action->setCheckable(true); action->setChecked(i == tabs_->currentIndex());
            connect(action, &QAction::triggered, this, [this, i] { if (i < tabs_->count()) { tabs_->setCurrentIndex(i); tabs_->setCurrentIndex(i); } });
        }
    });
    tabLayout->addWidget(tabs_);
    tabLayout->addStretch();
    // Solid pills, 28 high, six apart: Fit, 100%, Zoom In, Zoom Out (mac 2fc7936 EditorToolbarPillStyle).
    auto *fitTop = new QPushButton(tr("Fit"), tabBar); fitTop->setObjectName(QStringLiteral("toolbarPill"));
    auto *actualTop = new QPushButton(tr("100%"), tabBar); actualTop->setObjectName(QStringLiteral("toolbarPill"));
    auto *zoomOutTop = new QToolButton(tabBar); zoomOutTop->setIcon(editorIcon(13)); zoomOutTop->setObjectName(QStringLiteral("toolbarPill")); zoomOutTop->setToolTip(tr("Zoom out"));
    auto *zoomInTop = new QToolButton(tabBar); zoomInTop->setIcon(editorIcon(14)); zoomInTop->setObjectName(QStringLiteral("toolbarPill")); zoomInTop->setToolTip(tr("Zoom in"));
    fitTop->setToolTip(tr("Fit canvas in window (Ctrl+0)")); actualTop->setToolTip(tr("Actual pixels (Ctrl+1)"));
    zoomOutTop->setAccessibleName(tr("Zoom out")); zoomInTop->setAccessibleName(tr("Zoom in"));
    fitTop->setFixedSize(46, 28); actualTop->setFixedSize(58, 28);
    zoomOutTop->setFixedSize(42, 28); zoomInTop->setFixedSize(42, 28);
    zoomOutTop->setIconSize(QSize(16, 16)); zoomInTop->setIconSize(QSize(16, 16));
    auto *zoomPills = new QHBoxLayout; zoomPills->setSpacing(6);
    zoomPills->addWidget(fitTop); zoomPills->addWidget(actualTop); zoomPills->addWidget(zoomInTop); zoomPills->addWidget(zoomOutTop);
    tabLayout->addLayout(zoomPills);
    shellLayout->addWidget(tabBar);

    auto *transformBar = new QWidget(shell);
    transformBar->setObjectName(QStringLiteral("transformBar"));
    transformBar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *transformLayout = new ToolOptionsLayout(transformBar);
    auto *transformTitle = new QLabel(tr("Transform"), transformBar); transformTitle->setObjectName(QStringLiteral("sectionTitle"));
    smearMode_ = new SegmentedControl({tr("Liquify"), tr("Blur"), tr("Smudge")}, transformBar);
    smearMode_->setObjectName(QStringLiteral("smearMode"));
    smearMode_->setToolTip(tr("Liquify pushes pixels · Blur softens · Smudge drags color along"));
    smearMode_->setVisible(false);
    auto *smearMode = smearMode_;
    connect(smearMode_, &SegmentedControl::currentIndexChanged, this, [this](int) {
        updateBlurRadiusVisibility();
        updateSmearStatusHint();
    });
    auto *cloneAligned = new QCheckBox(tr("Aligned"), transformBar); cloneAligned->setChecked(true); cloneAligned->setVisible(false);
    auto *cloneSample = new SegmentedControl({tr("This Layer"), tr("All Layers")}, transformBar); cloneSample->setVisible(false);
    // Options-bar stand-ins for the Alt gestures, for desktops that keep Alt-click and Alt-drag for moving windows.
    auto *cloneSetSource = new QPushButton(tr("Set Source"), transformBar); cloneSetSource->setObjectName(QStringLiteral("cloneSetSource"));
    cloneSetSource->setCheckable(true); cloneSetSource->setVisible(false);
    cloneSetSource->setToolTip(tr("The next click sets where Clone Stamp copies from (the same as Alt-click)"));
    auto *zoomDirection = new SegmentedControl({tr("Zoom In"), tr("Zoom Out")}, transformBar); zoomDirection->setObjectName(QStringLiteral("zoomDirection"));
    zoomDirection->setVisible(false); zoomDirection->setToolTip(tr("What a click does; Alt does the other"));
    auto *drawFromCenter = new QCheckBox(tr("From Center"), transformBar); drawFromCenter->setObjectName(QStringLiteral("drawFromCenter"));
    drawFromCenter->setVisible(false); drawFromCenter->setToolTip(tr("Draw out from the point pressed (the same as holding Alt; Alt does the other)"));
    auto *healingMode = new SegmentedControl({tr("Content-Aware"), tr("Create Texture"), tr("Proximity Match")}, transformBar); healingMode->setVisible(false);
    auto *brushMode = new SegmentedControl({tr("Paint"), tr("Erase")}, transformBar); brushMode->setVisible(false);
    // After Paint and Erase, which Tab switches: the tip serves both (mac 70d61be).
    auto *brushKind = new QComboBox(transformBar); brushKind->setObjectName(QStringLiteral("brushKind")); brushKind->setVisible(false);
    brushKind->addItem(tr("Airbrush")); brushKind->addItem(tr("Pen")); brushKind->addItem(tr("Pencil"));
    brushKind->setToolTip(tr("The Airbrush is soft, with Hardness to firm it up. The Pen lays smooth ink that tapers; the Pencil lays graphite that builds up on the paper’s grain"));
    shapeRadiusField_ = numberField(transformBar, QStringLiteral("Radius"), 5000, &shapeRadiusLabel_, 1.0); shapeRadiusField_->setObjectName(QStringLiteral("shapeRadius")); shapeRadiusField_->setRange(0, 5000); shapeRadiusField_->setVisible(false);
    shapeRadiusLabel_->setObjectName(QStringLiteral("shapeRadiusLabel")); shapeRadiusLabel_->setVisible(false); shapeRadiusLabel_->setToolTip(tr("Corner Radius"));
    auto *shapeRadius = shapeRadiusField_;
    auto *smoothCorners = new QCheckBox(tr("Smooth"), transformBar);
    smoothCorners->setObjectName(QStringLiteral("shapeSmoothing"));
    smoothCorners->setToolTip(tr("Use 60% smoothing for rectangle corners."));
    smoothCorners->setEnabled(false);
    smoothCorners->hide();
    connect(shapeRadiusField_, qOverload<double>(&QDoubleSpinBox::valueChanged), smoothCorners, [smoothCorners](double r) { smoothCorners->setEnabled(r > 0); });

    shapeLineWidthField_ = numberField(transformBar, QStringLiteral("Width"), 5000, &shapeLineWidthLabel_, 1.0); shapeLineWidthField_->setObjectName(QStringLiteral("shapeLineWidth")); shapeLineWidthField_->setRange(1, 5000); shapeLineWidthField_->setValue(4); shapeLineWidthField_->setVisible(false);
    shapeLineWidthLabel_->setObjectName(QStringLiteral("shapeLineWidthLabel")); shapeLineWidthLabel_->setVisible(false); shapeLineWidthLabel_->setToolTip(tr("Stroke Width"));
    auto *shapeLineWidth = shapeLineWidthField_;
    auto *lineStyle = new QComboBox(transformBar); lineStyle->setObjectName("shapeLineStyle"); lineStyle->addItems({"Solid", "Dotted", "Dashed", "Long Dash"}); lineStyle->hide();
    auto *lineCap = new QComboBox(transformBar); lineCap->setObjectName("shapeLineCap"); lineCap->addItems({"Square", "Round"}); lineCap->hide();
    // Fill and Stroke: a selected rectangle or ellipse takes them, a selected line its color; otherwise the next shape.
    const auto swatchButton = [transformBar](const char *name) {
        auto *button = new QToolButton(transformBar); button->setObjectName(QLatin1String(name));
        button->setFixedSize(26, 20); button->setAutoRaise(false); button->setVisible(false); return button;
    };
    shapeFillLabel_ = new QLabel(tr("Fill"), transformBar); shapeFillLabel_->setObjectName(QStringLiteral("shapeFillLabel")); shapeFillLabel_->setVisible(false);
    shapeFillSwatch_ = swatchButton("shapeFill");
    shapeStrokeLabel_ = new QLabel(tr("Stroke"), transformBar); shapeStrokeLabel_->setObjectName(QStringLiteral("shapeStrokeLabel")); shapeStrokeLabel_->setVisible(false);
    shapeStrokeSwatch_ = swatchButton("shapeStroke");
    shapeStrokeSwatch_->setToolTip(tr("Inside stroke color"));
    shapeStrokeWidthField_ = numberField(transformBar, QStringLiteral("Width"), 5000, &shapeStrokeWidthLabel_, 1.0);
    shapeStrokeWidthField_->setObjectName(QStringLiteral("shapeStrokeWidth")); shapeStrokeWidthField_->setRange(0, 5000); shapeStrokeWidthField_->setVisible(false);
    shapeStrokeWidthLabel_->setObjectName(QStringLiteral("shapeStrokeWidthLabel")); shapeStrokeWidthLabel_->setVisible(false);
    shapeStrokeWidthLabel_->setToolTip(tr("Inside stroke width; 0 for none"));
    auto *shapeKind = new SegmentedControl({tr("Rectangle"), tr("Ellipse"), tr("Line")}, transformBar); shapeKind->setObjectName(QStringLiteral("shapeKind")); shapeKind->setVisible(false);
    auto *textFont = new SearchFontCombo(transformBar); textFont->editor = [this] { return inlineTextEditor(); }; textFont->setObjectName(QStringLiteral("textFont")); textFont->setFixedWidth(170); textFont->setEditable(true); textFont->setInsertPolicy(QComboBox::NoInsert); textFont->setMaxVisibleItems(16); textFont->setToolTip(tr("Type to search or open the font list")); textFont->setVisible(false);
    if (textFont->completer()) { textFont->completer()->setCaseSensitivity(Qt::CaseInsensitive); textFont->completer()->setCompletionMode(QCompleter::PopupCompletion); }
    if (textFont->lineEdit()) { textFont->lineEdit()->setPlaceholderText(tr("Search fonts")); textFont->lineEdit()->setClearButtonEnabled(false); }
    textSizeField_ = new PlainNumberBox(transformBar); textSizeField_->setDecimals(3); textSizeField_->setObjectName(QStringLiteral("textSize")); textSizeField_->setRange(1, 2000); textSizeField_->setValue(48); textSizeField_->setSuffix(tr(" px")); textSizeField_->setFixedWidth(88); textSizeField_->setVisible(false);
    textSizeLabel_ = new ScrubLabel(tr("Size"), textSizeField_, 1.0, 1.0, transformBar); textSizeLabel_->setObjectName(QStringLiteral("textSizeLabel")); textSizeLabel_->setVisible(false); textSizeLabel_->setToolTip(tr("Font Size"));
    auto *textSize = textSizeField_;
    textTrackingField_ = new QDoubleSpinBox(transformBar); textTrackingField_->setObjectName(QStringLiteral("textTracking")); textTrackingField_->setRange(-100.0, 1000.0); textTrackingField_->setValue(0.0); textTrackingField_->setDecimals(1); textTrackingField_->setSuffix(tr(" px")); textTrackingField_->setFixedWidth(88); textTrackingField_->setKeyboardTracking(false); textTrackingField_->setVisible(false);
    textTrackingLabel_ = new ScrubLabel(tr("Tracking"), textTrackingField_, 1.0, 1.0, transformBar); textTrackingLabel_->setObjectName(QStringLiteral("textTrackingLabel")); textTrackingLabel_->setVisible(false); textTrackingLabel_->setToolTip(tr("Tracking / Letter Spacing"));
    auto *textTracking = textTrackingField_;
    textLeadingField_ = new QDoubleSpinBox(transformBar); textLeadingField_->setObjectName(QStringLiteral("textLeading")); textLeadingField_->setRange(0.0, 5000.0); textLeadingField_->setValue(0.0); textLeadingField_->setDecimals(1); textLeadingField_->setSuffix(tr(" px")); textLeadingField_->setFixedWidth(88); textLeadingField_->setKeyboardTracking(false); textLeadingField_->setVisible(false);
    textLeadingLabel_ = new ScrubLabel(tr("Leading"), textLeadingField_, 1.0, 1.0, transformBar); textLeadingLabel_->setObjectName(QStringLiteral("textLeadingLabel")); textLeadingLabel_->setVisible(false); textLeadingLabel_->setToolTip(tr("Leading / Line Spacing"));
    auto *textLeading = textLeadingField_;
    auto *textBold = new QToolButton(); textBold->setObjectName(QStringLiteral("textBold")); textBold->setText(tr("B")); textBold->setCheckable(true); textBold->setToolTip(tr("Bold")); textBold->setFixedSize(32, 28);
    auto *textItalic = new QToolButton(); textItalic->setObjectName(QStringLiteral("textItalic")); textItalic->setText(tr("I")); textItalic->setCheckable(true); textItalic->setToolTip(tr("Italic")); textItalic->setFixedSize(32, 28);
    auto *textStyleGroup = new SegmentedGroup(transformBar);
    textStyleGroup->addButton(textBold);
    textStyleGroup->addButton(textItalic);
    textStyleGroup->setVisible(false);
    auto *textAlignment = new SegmentedControl(transformBar); textAlignment->setObjectName(QStringLiteral("textAlignment"));
    textAlignment->addItem(editorIcon(24), tr("Align left"));
    textAlignment->addItem(editorIcon(25), tr("Align center"));
    textAlignment->addItem(editorIcon(26), tr("Align right"));
    textAlignment->setVisible(false);
    auto *textCancel = new QPushButton(tr("Cancel"), transformBar); textCancel->setObjectName(QStringLiteral("textCancel")); textCancel->setVisible(false);
    auto *textDone = new QPushButton(tr("Done"), transformBar); textDone->setObjectName(QStringLiteral("textDone")); textDone->setVisible(false);
    // Color: the text being edited (its selected letters, or all of it), else the color new text starts in (mac TypeControls).
    textColorLabel_ = new QLabel(tr("Color"), transformBar); textColorLabel_->setObjectName(QStringLiteral("textColorLabel")); textColorLabel_->setVisible(false);
    textColorSwatch_ = swatchButton("textColor"); textColorSwatch_->setToolTip(tr("Text color"));
    textColorSwatch_->setAccessibleName(tr("Text color"));
    // Edit Text opens the selected text layer for editing, in place of Cancel and Done while nothing is being edited.
    textEditButton_ = new QPushButton(tr("Edit Text"), transformBar); textEditButton_->setObjectName(QStringLiteral("textEdit")); textEditButton_->setVisible(false);
    textEditButton_->setToolTip(tr("Edit the selected text layer"));
    textCancelButton_ = textCancel; textDoneButton_ = textDone;
    brushMode->setObjectName(QStringLiteral("brushMode")); shapeKind->setObjectName(QStringLiteral("shapeKind"));
    auto *gradientShape = new SegmentedControl({tr("Linear"), tr("Radial")}, transformBar); gradientShape->setVisible(false);
    auto *gradientStyle = new SegmentedControl(transformBar);
    gradientStyle->addItem(tr("To Transparent"), QIcon(), tr("Foreground to Transparent"));
    gradientStyle->addItem(tr("To Background"), QIcon(), tr("Foreground to Background"));
    gradientStyle->setVisible(false);
    auto *gradientReverse = new QCheckBox(tr("Reverse"), transformBar); gradientReverse->setVisible(false);
    gradientOpacityField_ = numberField(transformBar, QStringLiteral("Opacity"), 100, &gradientOpacityLabel_, 1.0); gradientOpacityField_->setObjectName(QStringLiteral("gradientOpacity")); gradientOpacityField_->setRange(1, 100); gradientOpacityField_->setValue(100); gradientOpacityField_->setSuffix(QStringLiteral(" %")); gradientOpacityField_->setVisible(false);
    gradientOpacityLabel_->setObjectName(QStringLiteral("gradientOpacityLabel")); gradientOpacityLabel_->setVisible(false); gradientOpacityLabel_->setToolTip(tr("Gradient Opacity"));
    // The ratios grouped by shape: free and the canvas's own proportions, square, wide, tall; then any custom one and
    // Custom… (mac 36ced5d, a304465).
    auto *cropRatio = new QComboBox(transformBar);
    cropRatio->setObjectName(QStringLiteral("cropRatio"));
    cropRatio->setToolTip(tr("Ratio"));
    cropRatio->addItem(tr("Free"), QStringLiteral("Free"));
    cropRatio->addItem(tr("Canvas"), QStringLiteral("Canvas"));
    cropRatio->addItem(tr("Perspective"), QStringLiteral("Perspective"));
    cropRatio->insertSeparator(cropRatio->count());
    cropRatio->addItem(QStringLiteral("1:1"), QStringLiteral("1:1"));
    cropRatio->insertSeparator(cropRatio->count());
    for (const char *ratio : {"4:3", "16:9", "2.39:1"}) cropRatio->addItem(QLatin1String(ratio), QLatin1String(ratio));
    cropRatio->insertSeparator(cropRatio->count());
    for (const char *ratio : {"3:4", "9:16"}) cropRatio->addItem(QLatin1String(ratio), QLatin1String(ratio));
    cropRatio->insertSeparator(cropRatio->count());
    cropRatio->addItem(tr("Custom…"), QStringLiteral("Custom"));
    cropRatio->setVisible(false);
    // The size the crop will have, while there is one.
    auto *cropSize = new QLabel(transformBar); cropSize->setObjectName(QStringLiteral("cropSize")); cropSize->hide();
    const auto showCropSize = [this, cropSize] {
        std::optional<QSize> size;
        if (canvas_->cropCorners()) size = PerspectiveCrop::size(*canvas_->cropCorners());
        else if (const auto rect = canvas_->cropRect()) size = QSize(qRound(rect->width()), qRound(rect->height()));
        cropSize->setVisible(size && canvas_->tool() == CanvasWidget::Tool::Crop);
        if (size) cropSize->setText(tr("%1 × %2 px").arg(size->width()).arg(size->height()));
    };
    auto *marqueeKind = new SegmentedControl({tr("Rectangle"), tr("Ellipse")}, transformBar); marqueeKind->setVisible(false);
    auto *lassoKind = new SegmentedControl({tr("Freehand"), tr("Polygonal")}, transformBar); lassoKind->setVisible(false);
    auto *selectionMode = new SegmentedControl(transformBar);
    selectionMode->addItem(tr("New"), editorIcon(27), tr("New selection"));
    selectionMode->addItem(tr("Add"), editorIcon(28), tr("Add to selection (Shift)"));
    selectionMode->addItem(tr("Subtract"), editorIcon(29), tr("Subtract from selection (Alt)"));
    selectionMode->setVisible(false);
    auto *selectionAntialias = new QCheckBox(tr("Anti-alias"), transformBar); selectionAntialias->setChecked(true); selectionAntialias->setVisible(false);
    wandToleranceField_ = new QSpinBox(transformBar); wandToleranceField_->setRange(0, 255); wandToleranceField_->setValue(32); wandToleranceField_->setObjectName(QStringLiteral("wandTolerance")); wandToleranceField_->setVisible(false);
    wandToleranceLabel_ = new ScrubLabel(tr("Tolerance"), wandToleranceField_, 1.0, 1.0, transformBar); wandToleranceLabel_->setObjectName(QStringLiteral("wandToleranceLabel")); wandToleranceLabel_->setVisible(false); wandToleranceLabel_->setToolTip(tr("Tolerance"));
    auto *wandTolerance = wandToleranceField_;
    auto *wandSampleSize = new SegmentedControl(transformBar);
    wandSampleSize->addItem(tr("Point"), QIcon(), tr("Point Sample"));
    wandSampleSize->addItem(tr("3×3"), QIcon(), tr("3 by 3 Average"));
    wandSampleSize->addItem(tr("5×5"), QIcon(), tr("5 by 5 Average"));
    wandSampleSize->setVisible(false);
    auto *wandModeControl = new SegmentedControl({tr("Wand"), tr("Object")}, transformBar); wandModeControl->setObjectName(QStringLiteral("wandModeControl")); wandModeControl->setVisible(false);
    objectEdgeOffsetField_ = new QSpinBox(transformBar); objectEdgeOffsetField_->setRange(-10, 10); objectEdgeOffsetField_->setValue(0); objectEdgeOffsetField_->setSuffix(tr(" px")); objectEdgeOffsetField_->setObjectName(QStringLiteral("objectEdgeOffset")); objectEdgeOffsetField_->setVisible(false);
    objectEdgeOffsetLabel_ = new ScrubLabel(tr("Edge Offset"), objectEdgeOffsetField_, 1.0, 1.0, transformBar); objectEdgeOffsetLabel_->setObjectName(QStringLiteral("objectEdgeOffsetLabel")); objectEdgeOffsetLabel_->setVisible(false); objectEdgeOffsetLabel_->setToolTip(tr("Edge Offset"));
    auto *objectEdgeOffset = objectEdgeOffsetField_;
    auto *objectSmoothEdges = new QCheckBox(tr("Smooth"), transformBar); objectSmoothEdges->setChecked(true); objectSmoothEdges->setObjectName(QStringLiteral("objectSmoothEdges")); objectSmoothEdges->setVisible(false);
    auto *wandSample = new SegmentedControl({tr("This Layer"), tr("All Layers")}, transformBar); wandSample->setVisible(false);
    auto *wandContiguous = new QCheckBox(tr("Contiguous"), transformBar); wandContiguous->setChecked(true); wandContiguous->setVisible(false);
    selectionAmountField_ = new QSpinBox(transformBar); selectionAmountField_->setRange(1, 500); selectionAmountField_->setValue(session_.selectionModifyAmount()); selectionAmountField_->setToolTip(tr("How many pixels to expand, contract or feather the selection by")); selectionAmountField_->setSuffix(tr(" px")); selectionAmountField_->setObjectName(QStringLiteral("selectionAmount")); selectionAmountField_->setVisible(false);
    selectionAmountLabel_ = new ScrubLabel(tr("Amount"), selectionAmountField_, 1.0, 1.0, transformBar); selectionAmountLabel_->setObjectName(QStringLiteral("selectionAmountLabel")); selectionAmountLabel_->setVisible(false); selectionAmountLabel_->setToolTip(tr("Amount"));
    auto *selectionAmount = selectionAmountField_;
    // Expand, Contract and Feather as icons sharing one amount, 5 px by default (mac 9986d12, 70bc6d6).
    const auto modifyButton = [](const QString &name, const QString &operation, int icon) {
        auto *button = new QPushButton; button->setObjectName(name); button->setIcon(editorIcon(icon)); button->setIconSize(QSize(14, 14));
        button->setToolTip(QObject::tr("%1 the selection by this many pixels").arg(operation)); button->setAccessibleName(operation);
        return button;
    };
    auto *expandSelection = modifyButton(QStringLiteral("expandSelection"), tr("Expand"), 36);
    auto *contractSelection = modifyButton(QStringLiteral("contractSelection"), tr("Contract"), 37);
    auto *featherSelection = modifyButton(QStringLiteral("featherSelection"), tr("Feather"), 38);
    auto *selectionModifyGroup = new SegmentedGroup(transformBar);
    selectionModifyGroup->addButton(expandSelection);
    selectionModifyGroup->addButton(contractSelection);
    selectionModifyGroup->addButton(featherSelection);
    selectionModifyGroup->setVisible(false);
    marqueeKind->setObjectName(QStringLiteral("marqueeKind")); lassoKind->setObjectName(QStringLiteral("lassoKind"));
    selectionMode->setObjectName(QStringLiteral("selectionMode")); selectionAntialias->setObjectName(QStringLiteral("selectionAntialias"));
    wandTolerance->setObjectName(QStringLiteral("wandTolerance")); wandSampleSize->setObjectName(QStringLiteral("wandSampleSize"));
    wandSample->setObjectName(QStringLiteral("wandSample")); wandContiguous->setObjectName(QStringLiteral("wandContiguous"));
    brushSizeField_ = numberField(transformBar, QStringLiteral("Size"), 2000, &brushSizeLabel_, 1.0);
    brushSizeField_->setRange(1, 2000); brushSizeField_->setValue(brushDiameter_); brushSizeField_->setSuffix(QStringLiteral(" px"));
    brushSizeField_->setVisible(false); brushSizeLabel_->setVisible(false);
    brushHardnessField_ = numberField(transformBar, QStringLiteral("Hardness"), 100, &brushHardnessLabel_, 1.0);
    brushHardnessField_->setRange(0, 100); brushHardnessField_->setValue(100); brushHardnessField_->setSuffix(QStringLiteral(" %"));
    brushHardnessField_->setVisible(false); brushHardnessLabel_->setVisible(false);
    brushOpacityField_ = numberField(transformBar, QStringLiteral("Opacity"), 100, &brushOpacityLabel_, 1.0);
    brushOpacityField_->setRange(1, 100); brushOpacityField_->setValue(100); brushOpacityField_->setSuffix(QStringLiteral(" %"));
    brushOpacityField_->setVisible(false); brushOpacityLabel_->setVisible(false);
    // Off for hard pixel edges, like a pencil; Hardness has nothing to do then (mac 1f1d84c).
    auto *brushAntialias = new QCheckBox(tr("Anti-alias"), transformBar); brushAntialias->setObjectName(QStringLiteral("brushAntialias"));
    brushAntialias->setChecked(true); brushAntialias->hide();
    brushAntialias->setToolTip(tr("Smooth edges; turn off for hard pixel edges, like a pencil"));
    connect(brushAntialias, &QCheckBox::toggled, this, [this](bool on) { brushHardnessField_->setEnabled(on); brushHardnessLabel_->setEnabled(on); });
    auto *pressureSize = new QCheckBox(tr("Pen size"), transformBar); pressureSize->setObjectName("penSize"); pressureSize->setChecked(true); pressureSize->hide();
    auto *pressureOpacity = new QCheckBox(tr("Pen opacity"), transformBar); pressureOpacity->setObjectName("penOpacity"); pressureOpacity->hide();
    blurRadiusField_ = numberField(transformBar, QStringLiteral("Radius"), 50, &blurRadiusLabel_, 0.5);
    blurRadiusField_->setRange(0.5, 50); blurRadiusField_->setDecimals(1); blurRadiusField_->setValue(blurRadius_); blurRadiusField_->setSuffix(QStringLiteral(" px"));
    blurRadiusField_->setObjectName(QStringLiteral("blurRadius")); blurRadiusLabel_->setObjectName(QStringLiteral("blurRadiusLabel"));
    blurRadiusLabel_->setToolTip(tr("How far the blur softens, in pixels")); blurRadiusField_->setVisible(false); blurRadiusLabel_->setVisible(false);
    brushSmoothingField_ = numberField(transformBar, QStringLiteral("Smoothing"), 100, &brushSmoothingLabel_, 1.0);
    brushSmoothingField_->setRange(0, 100); brushSmoothingField_->setValue(0); brushSmoothingField_->setSuffix(QStringLiteral(" %"));
    brushSmoothingField_->setVisible(false); brushSmoothingLabel_->setVisible(false);
    brushSizeField_->setObjectName(QStringLiteral("brushSize")); brushHardnessField_->setObjectName(QStringLiteral("brushHardness"));
    brushOpacityField_->setObjectName(QStringLiteral("brushOpacity")); brushSmoothingField_->setObjectName(QStringLiteral("brushSmoothing"));
    brushSizeLabel_->setObjectName(QStringLiteral("brushSizeLabel")); brushHardnessLabel_->setObjectName(QStringLiteral("brushHardnessLabel"));
    brushOpacityLabel_->setObjectName(QStringLiteral("brushOpacityLabel")); brushSmoothingLabel_->setObjectName(QStringLiteral("brushSmoothingLabel"));
    brushSizeLabel_->setToolTip(tr("Brush Size")); brushHardnessLabel_->setToolTip(tr("Brush Hardness"));
    brushOpacityLabel_->setToolTip(tr("Brush Opacity")); brushSmoothingLabel_->setToolTip(tr("Brush Smoothing"));
    auto *autoSelect = new QCheckBox(tr("Auto Select"), transformBar); autoSelect->setObjectName(QStringLiteral("transformAutoSelect"));
    showTransformControls_ = new QCheckBox(tr("Show Controls"), transformBar); showTransformControls_->setObjectName(QStringLiteral("transformShowControls")); showTransformControls_->setChecked(true);
    xField_ = numberField(transformBar, QStringLiteral("X"), 1000000.0, &xLabel_, 1.0, 1.0);
    yField_ = numberField(transformBar, QStringLiteral("Y"), 1000000.0, &yLabel_, 1.0, 1.0);
    widthField_ = numberField(transformBar, QStringLiteral("W"), 1000000.0, &widthLabel_, 1.0, 1.0);
    heightField_ = numberField(transformBar, QStringLiteral("H"), 1000000.0, &heightLabel_, 1.0, 1.0);
    xField_->setObjectName(QStringLiteral("transformX")); yField_->setObjectName(QStringLiteral("transformY"));
    widthField_->setObjectName(QStringLiteral("transformWidth")); heightField_->setObjectName(QStringLiteral("transformHeight"));
    xLabel_->setObjectName(QStringLiteral("transformXLabel")); yLabel_->setObjectName(QStringLiteral("transformYLabel"));
    widthLabel_->setObjectName(QStringLiteral("transformWidthLabel")); heightLabel_->setObjectName(QStringLiteral("transformHeightLabel"));
    xLabel_->setToolTip(tr("Horizontal position in canvas pixels")); yLabel_->setToolTip(tr("Vertical position in canvas pixels"));
    widthLabel_->setToolTip(tr("Layer width in pixels")); heightLabel_->setToolTip(tr("Layer height in pixels"));
    xField_->setFixedWidth(64); yField_->setFixedWidth(64); widthField_->setFixedWidth(68); heightField_->setFixedWidth(68);
    auto *link = new QToolButton(transformBar); link->setObjectName(QStringLiteral("transformRatioLock")); link->setIcon(editorIcon(16)); link->setIconSize(QSize(18, 18)); link->setCheckable(true); link->setChecked(true); link->setToolTip(tr("Keep width and height proportional")); link->setFixedSize(29, 29);
    scaleField_ = numberField(transformBar, QStringLiteral("Scale"), 3200); scaleField_->setObjectName(QStringLiteral("transformScale")); scaleField_->setSuffix(QStringLiteral(" %")); scaleField_->setRange(0.1, 30000); scaleField_->setValue(100); scaleField_->setFixedWidth(105);
    rotationField_ = numberField(transformBar, QStringLiteral("°"), 360, &rotationLabel_, 1.0, 1.0); rotationField_->setObjectName(QStringLiteral("transformRotation")); rotationField_->setRange(-360, 360); rotationField_->setFixedWidth(64); rotationField_->setToolTip(tr("Rotation"));
    rotationLabel_->setObjectName(QStringLiteral("transformRotationLabel")); rotationLabel_->setToolTip(tr("Rotation"));
    sampling_ = new SegmentedControl({tr("High quality"), tr("Smooth"), tr("Nearest")}, transformBar); sampling_->setObjectName(QStringLiteral("transformSampling")); sampling_->setToolTip(tr("Resampling quality"));
    // Flip as icons (mac 122e585), sharing one pill (70bc6d6).
    auto *flipH = new QPushButton; flipH->setObjectName(QStringLiteral("transformFlipHorizontal")); flipH->setIcon(editorIcon(49)); flipH->setIconSize(QSize(16, 16)); flipH->setToolTip(tr("Flip Horizontal")); flipH->setAccessibleName(tr("Flip Horizontal"));
    auto *flipV = new QPushButton; flipV->setObjectName(QStringLiteral("transformFlipVertical")); flipV->setIcon(editorIcon(50)); flipV->setIconSize(QSize(16, 16)); flipV->setToolTip(tr("Flip Vertical")); flipV->setAccessibleName(tr("Flip Vertical"));
    // The Move bar's Align button: a small panel of icons, horizontal on one row and vertical on the next, each aligning
    // three ways and distributing two (mac 93a8aeb AlignButton).
    alignButton_ = new QToolButton(transformBar); alignButton_->setObjectName(QStringLiteral("alignLayers")); alignButton_->setText(tr("Align"));
    alignButton_->setToolTip(tr("Line layers up with each other, the selection, or the canvas when one is selected"));
    alignButton_->setPopupMode(QToolButton::InstantPopup);
    {
        auto *panel = new QMenu(alignButton_); panel->setObjectName(QStringLiteral("alignPanel"));
        auto *grid = new QWidget(panel); auto *rows = new QGridLayout(grid); rows->setContentsMargins(8, 8, 8, 8); rows->setHorizontalSpacing(2); rows->setVerticalSpacing(6);
        const auto icon = [this, panel, grid](int glyph, const QString &title, const std::function<void()> &action, bool distribute) {
            auto *button = new QToolButton(grid); button->setIcon(editorIcon(glyph)); button->setIconSize(QSize(18, 18)); button->setFixedSize(30, 28);
            button->setAutoRaise(true); button->setToolTip(title); button->setAccessibleName(title); button->setProperty("distributes", distribute);
            connect(button, &QToolButton::clicked, this, [panel, action] { panel->close(); action(); });
            return button;
        };
        const auto align = [this](LayerAlignment a) { return [this, a] { finishPendingCanvasEdits(); if (session_.alignLayers(a)) syncDocumentViews(); }; };
        const auto distribute = [this](LayerDistribution d) { return [this, d] { finishPendingCanvasEdits(); if (session_.distributeLayers(d)) syncDocumentViews(); }; };
        for (int i = 0; i < 6; ++i) {
            const LayerAlignment a = allLayerAlignments[size_t(i)];
            rows->addWidget(icon(39 + i, tr("Align %1").arg(layerAlignmentName(a)), align(a), false), i / 3, i % 3);
        }
        const std::array<std::pair<LayerDistribution, int>, 4> spread{{{LayerDistribution::HorizontalCenters, 45}, {LayerDistribution::HorizontalSpacing, 47},
                                                                       {LayerDistribution::VerticalCenters, 46}, {LayerDistribution::VerticalSpacing, 48}}};
        for (int i = 0; i < 4; ++i)
            rows->addWidget(icon(spread[size_t(i)].second, tr("Distribute %1 (three or more layers)").arg(layerDistributionName(spread[size_t(i)].first)),
                                 distribute(spread[size_t(i)].first), true), i / 2, 3 + i % 2);
        auto *holder = new QWidgetAction(panel); holder->setDefaultWidget(grid); panel->addAction(holder);
        connect(panel, &QMenu::aboutToShow, this, [this, grid] {
            for (auto *button : grid->findChildren<QToolButton *>())
                button->setEnabled(button->property("distributes").toBool() ? session_.canDistributeLayers() : session_.canAlignLayers());
        });
        alignButton_->setMenu(panel);
    }
    auto *flipGroup = new SegmentedGroup(transformBar);
    flipGroup->addButton(flipH);
    flipGroup->addButton(flipV);
    auto *warpGroup = new SegmentedGroup(transformBar);
    warpButton_ = new QPushButton; warpButton_->setObjectName(QStringLiteral("warpTransform")); warpButton_->setIcon(editorIcon(56)); warpButton_->setIconSize(QSize(20, 20));
    warpButton_->setToolTip(tr("Warp a single image layer with a mesh")); warpButton_->setAccessibleName(tr("Warp"));
    warpGroup->addButton(warpButton_);
    auto *warpResetGroup = new SegmentedGroup(transformBar);
    auto *warpReset = new QPushButton; warpReset->setObjectName(QStringLiteral("warpReset")); warpReset->setIcon(editorIcon(57)); warpReset->setIconSize(QSize(16, 16));
    warpReset->setToolTip(tr("Reset Warp")); warpReset->setAccessibleName(tr("Reset Warp"));
    warpResetGroup->addButton(warpReset);
    auto *warpHint = new QLabel(tr("Drag squares to reshape or circles to bend edges. Alt-click a square to pin or release it."), transformBar);
    warpHint->setObjectName(QStringLiteral("warpHint")); warpHint->setForegroundRole(QPalette::PlaceholderText);
    warpResetGroup->hide(); warpHint->hide();
    connect(warpButton_, &QPushButton::clicked, this, [this] { canvas_->setFocus(); canvas_->beginWarp(); });
    connect(warpReset, &QPushButton::clicked, this, [this] { canvas_->resetWarp(); canvas_->setFocus(); });
    transformCancel_ = new QPushButton(tr("Cancel"), transformBar); transformCancel_->setObjectName(QStringLiteral("transformCancel")); transformCancel_->setEnabled(false);
    transformApply_ = new QPushButton(tr("Apply"), transformBar); transformApply_->setObjectName(QStringLiteral("primaryButton")); transformApply_->setEnabled(false);
    transformLayout->addGroup({transformTitle});
    transformLayout->addGroup({autoSelect, showTransformControls_});
    transformLayout->addGroup({xLabel_, xField_, yLabel_, yField_});
    transformLayout->addGroup({widthLabel_, widthField_, link, heightLabel_, heightField_});
    transformLayout->addGroup({scaleField_, rotationLabel_, rotationField_});
    transformLayout->addGroup({flipGroup, alignButton_, warpGroup});
    transformLayout->addGroup({warpResetGroup, warpHint});
    transformLayout->addGroup({sampling_});
    transformLayout->addGroup({brushMode, brushKind, smearMode, healingMode, cropRatio, cropSize});
    transformLayout->addGroup({shapeKind});
    transformLayout->addGroup({shapeFillLabel_, shapeFillSwatch_, shapeStrokeLabel_, shapeStrokeSwatch_, shapeStrokeWidthLabel_, shapeStrokeWidthField_});
    transformLayout->addGroup({shapeRadiusLabel_, shapeRadiusField_, smoothCorners, shapeLineWidthLabel_, shapeLineWidthField_, lineStyle, lineCap});
    transformLayout->addGroup({brushSizeLabel_, brushSizeField_, brushHardnessLabel_, brushHardnessField_,
                               brushOpacityLabel_, brushOpacityField_, blurRadiusLabel_, blurRadiusField_, brushSmoothingLabel_, brushSmoothingField_});
    transformLayout->addGroup({cloneAligned});
    transformLayout->addGroup({cloneSample});
    transformLayout->addGroup({cloneSetSource});
    transformLayout->addGroup({zoomDirection});
    transformLayout->addGroup({drawFromCenter});
    // On a layer mask the brush paints black (hide) or white (reveal): the foreground swatch's two choices.
    auto *maskPaint = new SegmentedControl({tr("Black · Hide"), tr("White · Reveal")}, transformBar);
    maskPaint->setObjectName(QStringLiteral("maskPaintControl")); maskPaint->setVisible(false);
    maskPaint->setToolTip(tr("What the brush paints on a layer mask (X swaps)"));
    connect(maskPaint, &SegmentedControl::currentIndexChanged, this, [this](int index) { session_.setMaskPaintWhite(index == 1); refreshPaletteSwatches(); });
    transformLayout->addGroup({maskPaint});
    transformLayout->addGroup({textFont, textSizeLabel_, textSizeField_, textColorLabel_, textColorSwatch_, textTrackingLabel_, textTrackingField_, textLeadingLabel_, textLeadingField_});
    textFont->setFixedWidth(210); textSize->setFixedWidth(70); textTracking->setFixedWidth(70); textLeading->setFixedWidth(70);
    transformLayout->addGroup({textStyleGroup});
    transformLayout->addGroup({textAlignment});
    transformLayout->addGroup({brushAntialias, pressureSize, pressureOpacity});
    transformLayout->addGroup({gradientShape});
    transformLayout->addGroup({gradientStyle});
    transformLayout->addGroup({gradientOpacityLabel_, gradientOpacityField_, gradientReverse});
    transformLayout->addGroup({marqueeKind});
    transformLayout->addGroup({lassoKind});
    transformLayout->addGroup({selectionMode});
    transformLayout->addGroup({wandModeControl});
    transformLayout->addGroup({wandToleranceLabel_, wandToleranceField_, objectEdgeOffsetLabel_, objectEdgeOffsetField_});
    transformLayout->addGroup({selectionAntialias, wandContiguous, objectSmoothEdges});
    transformLayout->addGroup({wandSampleSize});
    transformLayout->addGroup({wandSample});
    transformLayout->addGroup({selectionAmountLabel_, selectionAmountField_, selectionModifyGroup});
    transformLayout->addGroup({textEditButton_, textCancel, textDone, transformCancel_, transformApply_});
    textDone->setProperty("primary", true);
    textDone->setToolTip(tr("Commit text (Ctrl+Enter)")); textCancel->setToolTip(tr("Discard text edits (Esc)"));
    textDone->setEnabled(false); textCancel->setEnabled(false);
    textSize->setKeyboardTracking(false);
    rotationField_->setPrefix(QString()); rotationField_->setSuffix(QStringLiteral("°")); rotationField_->setDecimals(1);
    scaleField_->setDecimals(1);
    widthField_->setMinimum(1); heightField_->setMinimum(1);
    xField_->setToolTip(tr("Horizontal position in canvas pixels")); yField_->setToolTip(tr("Vertical position in canvas pixels"));
    widthField_->setToolTip(tr("Layer width in pixels")); heightField_->setToolTip(tr("Layer height in pixels"));
    selectionAmount->setToolTip(tr("Amount to expand or contract the selection"));
    textAlignment->setToolTip(tr("Paragraph alignment (applies to the whole text layer)"));
    for (int i = 0; i < transformLayout->count(); ++i) {
        QWidget *control = transformLayout->itemAt(i)->widget();
        control->setFixedHeight(28);
        if (auto *field = qobject_cast<QDoubleSpinBox *>(control)) {
            field->setAccessibleName(field->prefix().trimmed());
        }
        // Fixed widths predate the themed padding and arrows. Let Qt measure
        // the complete control, including every option or the numeric range.
        if (auto *combo = qobject_cast<QComboBox *>(control)) combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        if (qobject_cast<QComboBox *>(control) || qobject_cast<QAbstractSpinBox *>(control) || qobject_cast<QPushButton *>(control) || qobject_cast<SegmentedGroup *>(control)) {
            control->setMinimumWidth(0);
            control->setMaximumWidth(QWIDGETSIZE_MAX);
            control->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        }
        if (auto *button = qobject_cast<QAbstractButton *>(control)) button->setFocusPolicy(Qt::TabFocus);
    }
    shellLayout->addWidget(transformBar);

    auto *workspace = new QWidget(shell);
    auto *workspaceLayout = new QHBoxLayout(workspace);
    workspaceLayout->setContentsMargins(0, 0, 0, 0);
    workspaceLayout->setSpacing(0);

    auto *rail = new QWidget(workspace); rail->setObjectName(QStringLiteral("toolRail")); rail->setFixedWidth(52);
    auto *railLayout = new QVBoxLayout(rail); railLayout->setContentsMargins(0, 10, 0, 9); railLayout->setSpacing(5);
    // The tools scroll when the window is too short to show them all (a large system font or display scaling on a small
    // screen); the color swatches stay at the bottom.
    auto *toolScroll = new QScrollArea(rail); toolScroll->setObjectName(QStringLiteral("toolRailScroll"));
    toolScroll->setFrameShape(QFrame::NoFrame); toolScroll->setWidgetResizable(true);
    toolScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff); toolScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto *toolHost = new QWidget(toolScroll); toolHost->setObjectName(QStringLiteral("toolRailTools"));
    auto *toolLayout = new QGridLayout(toolHost); toolLayout->setContentsMargins(0, 0, 0, 0); toolLayout->setSpacing(5);
    const std::array<const char *, 15> tips = {"Move", "Marquee", "Lasso", "Magic Wand", "Crop", "Brush", "Healing", "Clone Stamp", "Blur", "Gradient", "Shape", "Text", "Eyedropper", "Hand", "Zoom"};
    const std::array<int, 15> iconKinds = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 15, 11, 12, 23};
    QVector<QToolButton *> toolButtons;
    for (int i = 0; i < int(tips.size()); ++i) {

        auto *button = toolButton(toolHost, iconKinds[size_t(i)], tr(tips[size_t(i)]), i == 0);
        toolButtons.push_back(button);
        connect(button, &QToolButton::clicked, this, [this, i] {
            const CanvasWidget::Tool tool = i == 0 ? CanvasWidget::Tool::Move : i == 1 ? CanvasWidget::Tool::Marquee
                : i == 2 ? CanvasWidget::Tool::Lasso : i == 3 ? CanvasWidget::Tool::Wand : i == 4 ? CanvasWidget::Tool::Crop : i == 5 ? CanvasWidget::Tool::Brush
                : i == 6 ? CanvasWidget::Tool::Healing : i == 7 ? CanvasWidget::Tool::Clone : i == 8 ? CanvasWidget::Tool::Blur
                : i == 9 ? CanvasWidget::Tool::Gradient : i == 10 ? CanvasWidget::Tool::Shape : i == 11 ? CanvasWidget::Tool::Text : i == 12 ? CanvasWidget::Tool::Eyedropper : i == 13 ? CanvasWidget::Tool::Hand
                : i == 14 ? CanvasWidget::Tool::Zoom : CanvasWidget::Tool::Other;
            if (tool == CanvasWidget::Tool::Blur && canvas_->tool() == CanvasWidget::Tool::Blur) {
                cycleSmearMode();
            } else {
                canvas_->setTool(tool);
            }
        });
        toolLayout->addWidget(button, i, 0, Qt::AlignHCenter);
    }
    toolLayout->setRowStretch(15, 1);
    toolScroll->viewport()->setObjectName("toolRailViewport");
    toolScroll->viewport()->installEventFilter(this);
    toolScroll->setWidget(toolHost);
    railLayout->addWidget(toolScroll, 1);
    // Each tool's tooltip names its key, as it is set now in Keyboard Shortcuts ("Brush (B)").
    const auto refreshToolTips = [toolButtons, tips] {
        static const std::array<const char *, 15> commands = {"Move / Transform tool", "Marquee / cycle shape", "Lasso / cycle mode", "Magic",
            "Crop tool", "Brush tool", "Spot Healing", "Clone Stamp", "Blur / Smudge / Liquify", "Gradient tool", "Shape tool", "Type tool",
            "Eyedropper tool", "Hand tool", "Zoom tool"};
        for (int i = 0; i < int(toolButtons.size()); ++i) {
            const QKeySequence key = ShortcutManager::instance().shortcut(QStringLiteral("Canvas & Layers:") + QLatin1String(commands[size_t(i)]));
            const QString name = tr(tips[size_t(i)]);
            toolButtons[i]->setToolTip(key.isEmpty() ? name : tr("%1 (%2)").arg(name, key.toString(QKeySequence::NativeText)));
        }
    };
    refreshToolTips();
    connect(&ShortcutManager::instance(), &ShortcutManager::shortcutsChanged, this, refreshToolTips);
    auto *colors = new QWidget(rail); colors->setFixedSize(42, 48);
    // The background color half a swatch behind the foreground, which a gap in the rail's color sets on top of it
    // (mac ColorPaletteControls: equal swatches, offset 12 of 24, a 2-point gap around the front one).
    auto *swatchGap = new QLabel(colors); swatchGap->setObjectName(QStringLiteral("swatchGap")); swatchGap->setGeometry(2, 2, 26, 26);
    swatchGap->setAttribute(Qt::WA_TransparentForMouseEvents);
    foregroundSwatch_ = new QLabel(colors); foregroundSwatch_->setGeometry(4, 4, 22, 22); foregroundSwatch_->setStyleSheet(QStringLiteral("background:#000000;border:1px solid #8c8c8c;border-radius:4px;"));
    backgroundSwatch_ = new QLabel(colors); backgroundSwatch_->setGeometry(15, 15, 22, 22); backgroundSwatch_->setStyleSheet(QStringLiteral("background:#ffffff;border:1px solid #8c8c8c;border-radius:4px;"));
    foregroundSwatch_->setObjectName(QStringLiteral("foregroundSwatch"));
    backgroundSwatch_->setObjectName(QStringLiteral("backgroundSwatch"));
    foregroundSwatch_->installEventFilter(this); backgroundSwatch_->installEventFilter(this);
    qApp->installEventFilter(new NumberFieldShortcutPass(this));
    backgroundSwatch_->lower(); swatchGap->raise(); foregroundSwatch_->raise();
    {   // Swap (X) and default colors (D), as small glyphs at the swatches' corners, so the keys are discoverable.
        // Drawn at 2x and sized to the 16 px buttons; strokes thick enough to read at 1x.
        const auto glyph = [](bool swap) {
            QPixmap pixmap(32, 32); pixmap.setDevicePixelRatio(2); pixmap.fill(Qt::transparent);
            QPainter g(&pixmap); g.setRenderHint(QPainter::Antialiasing);
            const QColor ink(190, 194, 201);
            g.scale(1.12, 1.12);
            g.setPen(QPen(ink, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin)); g.setBrush(Qt::NoBrush);
            if (swap) {   // a bent two-headed arrow: down-left then up-right
                QPainterPath path; path.moveTo(3.5, 4.5); path.lineTo(3.5, 12.5); path.lineTo(11.5, 12.5);
                g.drawPath(path);
                g.drawLine(QPointF(1.5, 6.5), QPointF(3.5, 4.5)); g.drawLine(QPointF(5.5, 6.5), QPointF(3.5, 4.5));
                g.drawLine(QPointF(9.5, 10.5), QPointF(11.5, 12.5)); g.drawLine(QPointF(9.5, 14.5), QPointF(11.5, 12.5));
            } else {      // the default pair: a dark square in front of a light one
                g.setBrush(ink); g.drawRect(QRectF(6.5, 6.5, 7, 7));
                g.setBrush(QColor(20, 20, 22)); g.drawRect(QRectF(2.5, 2.5, 7, 7));
            }
            return QIcon(pixmap);
        };
        auto *swap = new QToolButton(colors); swap->setObjectName(QStringLiteral("swapColorsButton")); swap->setAutoRaise(true); swap->setIcon(glyph(true));
        swap->setIconSize(QSize(14, 14)); swap->setGeometry(27, 0, 14, 14); swap->setToolTip(tr("Swap foreground and background (X)")); swap->setCursor(Qt::PointingHandCursor);
        auto *reset = new QToolButton(colors); reset->setObjectName(QStringLiteral("resetColorsButton")); reset->setAutoRaise(true); reset->setIcon(glyph(false));
        reset->setIconSize(QSize(16, 16)); reset->setGeometry(0, 32, 16, 16); reset->setToolTip(tr("Default colors, black and white (D)")); reset->setCursor(Qt::PointingHandCursor);
        connect(swap, &QToolButton::clicked, this, [this] { if (textEditorHasFocus() || session_.isPainting()) return; session_.swapPaletteColors(); refreshPaletteSwatches(); });
        connect(reset, &QToolButton::clicked, this, [this] { if (textEditorHasFocus() || session_.isPainting()) return; session_.resetPaletteColors(); refreshPaletteSwatches(); });
    }
    railLayout->addWidget(colors, 0, Qt::AlignHCenter);
    workspaceLayout->addWidget(rail);

    canvas_ = new CanvasWidget(workspace);
    canvas_->setEditorSession(&session_);
    connect(canvas_, &CanvasWidget::pendingCropChanged, this, showCropSize);
    connect(canvas_, &CanvasWidget::toolChanged, this, showCropSize);
    // The pen-pressure toggles, Hardness and Anti-alias are the Airbrush's: the Pen and Pencil have edges, and ways
    // of taking a pen's pressure, of their own (mac BrushControls).
    const auto refreshPen = [this, pressureSize, pressureOpacity, brushKind, brushAntialias] {
        const bool painting = canvas_->tool() == CanvasWidget::Tool::Brush || canvas_->tool() == CanvasWidget::Tool::Eraser;
        const bool airbrush = brushKind->currentIndex() == 0;
        const bool show = canvas_->property("penSeen").toBool() && painting && airbrush;
        pressureSize->setVisible(show); pressureOpacity->setVisible(show);
        brushKind->setVisible(painting);
        brushAntialias->setVisible(painting && airbrush);
        const bool hardness = brushSizeField_->isVisible() && (!painting || airbrush);
        brushHardnessLabel_->setVisible(hardness); brushHardnessField_->setVisible(hardness);
        canvas_->setBrushTip(painting && !airbrush ? 1.0 : brushHardness_, brushOpacity_);
        canvas_->setHardnessRing(painting && !airbrush ? 1.0 : brushHardness_);
    };
    connect(canvas_, &CanvasWidget::penUsed, this, [this, refreshPen] { canvas_->setProperty("penSeen", true); refreshPen(); });
    connect(canvas_, &CanvasWidget::toolChanged, this, refreshPen);
    connect(brushKind, &QComboBox::currentIndexChanged, this, [this, refreshPen](int index) {
        const int previous = int(session_.brushKind);
        if (previous == index) { refreshPen(); return; }
        brushKindSizes_[previous] = brushDiameter_;
        session_.brushKind = EditorSession::BrushKind(index);
        if (brushKindSizes_.contains(index)) brushSizeField_->setValue(brushKindSizes_.value(index));
        refreshPen();
    });
    // Auto Select, the transform box and the pixel grid are the person's, not the project's: remembered across launches
    // (mac ToolDefaults).
    autoSelect->setChecked(ToolDefaults::boolean(QStringLiteral("autoSelect"), false));
    canvas_->setTransformAutoSelect(autoSelect->isChecked());
    showTransformControls_->setChecked(ToolDefaults::boolean(QStringLiteral("transformControls"), true));
    canvas_->setShowTransformControls(showTransformControls_->isChecked());
    connect(autoSelect, &QCheckBox::toggled, this, [](bool on) { ToolDefaults::set(QStringLiteral("autoSelect"), on); });
    connect(showTransformControls_, &QCheckBox::toggled, this, [](bool on) { ToolDefaults::set(QStringLiteral("transformControls"), on); });
    connect(autoSelect, &QCheckBox::toggled, canvas_, &CanvasWidget::setTransformAutoSelect);
    connect(link, &QToolButton::toggled, canvas_, &CanvasWidget::setLockTransformRatio);
    connect(showTransformControls_, &QCheckBox::toggled, canvas_, &CanvasWidget::setShowTransformControls);
    const auto canvasPending = [this](bool pending) { canvasPendingTransform_ = pending; updateTransformButtons(); };
    connect(canvas_, &CanvasWidget::pendingDistortionChanged, this, canvasPending);
    connect(canvas_, &CanvasWidget::pendingCropChanged, this, canvasPending);
    connect(transformCancel_, &QPushButton::clicked, this, [this] { if (transformOriginalDocument_) finishPersistentTransform(false); else { canvas_->resolvePendingDistortion(false); canvas_->resolvePendingCrop(false); } });
    connect(transformApply_, &QPushButton::clicked, this, [this] { if (transformOriginalDocument_) finishPersistentTransform(true); else { canvas_->resolvePendingDistortion(true); canvas_->resolvePendingCrop(true); } });
    connect(canvas_, &CanvasWidget::transformCancelRequested, this, [this] { finishPersistentTransform(false); });
    connect(canvas_, &CanvasWidget::transformApplyRequested, this, [this] { finishPersistentTransform(true); });
    connect(shapeRadius, qOverload<double>(&QDoubleSpinBox::valueChanged), canvas_, &CanvasWidget::setShapeCornerRadius);
    connect(smoothCorners, &QCheckBox::toggled, canvas_, &CanvasWidget::setShapeSmoothing);
    connect(lineStyle, &QComboBox::currentTextChanged, canvas_, &CanvasWidget::setShapeLineStyle);
    connect(lineCap, &QComboBox::currentTextChanged, canvas_, &CanvasWidget::setShapeLineCap);
    connect(shapeLineWidth, qOverload<double>(&QDoubleSpinBox::valueChanged), canvas_, &CanvasWidget::setShapeLineWidth);
    // The same values edit the selected shape, or set the next one (mac 3adce92, 82a9aeb).
    const auto shapeEdited = [this](bool changed) { if (changed && (session_.editingShapeLayer() || session_.editingLineLayer())) syncDocumentViews(); else updateShapeBar(); };
    connect(shapeRadius, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, shapeEdited](double v) { shapeEdited(session_.setDisplayedCornerRadius(v)); });
    connect(smoothCorners, &QCheckBox::toggled, this, [this, shapeEdited](bool on) { shapeEdited(session_.setDisplayedShapeSmoothing(on)); });
    connect(lineStyle, &QComboBox::currentTextChanged, this, [this, shapeEdited](const QString &v) { shapeEdited(session_.setDisplayedLineStyle(v)); });
    connect(lineCap, &QComboBox::currentTextChanged, this, [this, shapeEdited](const QString &v) { shapeEdited(session_.setDisplayedLineCap(v)); });
    connect(shapeLineWidth, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, shapeEdited](double v) { shapeEdited(session_.setDisplayedLineWidth(v)); });
    connect(shapeStrokeWidthField_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, shapeEdited](double v) { shapeEdited(session_.setDisplayedStrokeWidth(v)); });
    connect(shapeFillSwatch_, &QToolButton::clicked, this, [this] { pickShapeColor(true); });
    connect(textColorSwatch_, &QToolButton::clicked, this, [this] {
        const bool text = canvas_->tool() == CanvasWidget::Tool::Text;   // the picker borrows the Eyedropper
        openColorPicker(false);
        if (colorPicker_ && text) colorPicker_->setWindowTitle(tr("Color Picker (Text Color)"));
    });
    connect(textEditButton_, &QPushButton::clicked, this, [this] {
        const Layer *layer = session_.activeLayer();
        if (layer && layer->text && !layer->image.isNull() && !inlineTextEditor()) Q_EMIT canvas_->textLayerEditRequested(layer->id);
    });
    connect(shapeStrokeSwatch_, &QToolButton::clicked, this, [this] { pickShapeColor(false); });
    connect(brushSizeField_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) { brushDiameter_ = value; canvas_->setBrushDiameter(value); });
    connect(canvas_, &CanvasWidget::brushTipDragged, this, [this](double diameter, double hardness) {
        brushSizeField_->setValue(diameter); brushHardnessField_->setValue(hardness * 100.0);
    });
    connect(brushHardnessField_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        brushHardness_ = value / 100.0;
        canvas_->setBrushTip(brushHardness_, brushOpacity_);
        canvas_->setHardnessRing(brushHardness_);
        QTimer::singleShot(900, canvas_, [this] { canvas_->setHardnessRing(std::nullopt); });
    });
    connect(brushOpacityField_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) { brushOpacity_ = value / 100.0; canvas_->setBrushTip(brushHardness_, brushOpacity_); });
    connect(blurRadiusField_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) { blurRadius_ = value; });
    connect(brushSmoothingField_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        brushSmoothing_ = value;
        session_.setBrushSmoothing(value);
        canvas_->setBrushSmoothing(value);
    });
    connect(brushMode, &SegmentedControl::currentIndexChanged, canvas_, [this](int index) { canvas_->setTool(index == 1 ? CanvasWidget::Tool::Eraser : CanvasWidget::Tool::Brush); });
    connect(shapeKind, &SegmentedControl::currentIndexChanged, canvas_, [this, shapeRadius, shapeLineWidth](int index) {
        const ShapeKind kind = (index == 2 ? ShapeKind::Line : index == 1 ? ShapeKind::Ellipse : ShapeKind::Rectangle);
        canvas_->setShapeKind(kind);
        const bool isShape = canvas_->tool() == CanvasWidget::Tool::Shape;
        shapeRadius->setVisible(isShape && kind == ShapeKind::Rectangle);
        shapeRadiusLabel_->setVisible(isShape && kind == ShapeKind::Rectangle);
        findChild<QCheckBox *>(QStringLiteral("shapeSmoothing"))->setVisible(isShape && kind == ShapeKind::Rectangle);
        shapeLineWidth->setVisible(isShape && kind == ShapeKind::Line);
        findChild<QComboBox *>("shapeLineStyle")->setVisible(isShape && kind == ShapeKind::Line);
        findChild<QComboBox *>("shapeLineCap")->setVisible(isShape && kind == ShapeKind::Line);
        shapeLineWidthLabel_->setVisible(isShape && kind == ShapeKind::Line);
        updateShapeBar();
    });
    connect(canvas_, &CanvasWidget::shapeKindChanged, shapeKind, [shapeKind, shapeRadius, shapeLineWidth, this](ShapeKind kind) {
        shapeKind->setCurrentIndex(kind == ShapeKind::Line ? 2 : kind == ShapeKind::Ellipse ? 1 : 0);
        const bool isShape = canvas_->tool() == CanvasWidget::Tool::Shape;
        shapeRadius->setVisible(isShape && kind == ShapeKind::Rectangle);
        shapeRadiusLabel_->setVisible(isShape && kind == ShapeKind::Rectangle);
        findChild<QCheckBox *>(QStringLiteral("shapeSmoothing"))->setVisible(isShape && kind == ShapeKind::Rectangle);
        shapeLineWidth->setVisible(isShape && kind == ShapeKind::Line);
        findChild<QComboBox *>("shapeLineStyle")->setVisible(isShape && kind == ShapeKind::Line);
        findChild<QComboBox *>("shapeLineCap")->setVisible(isShape && kind == ShapeKind::Line);
        shapeLineWidthLabel_->setVisible(isShape && kind == ShapeKind::Line);
        updateShapeBar();
    });
    connect(marqueeKind, &SegmentedControl::currentIndexChanged, canvas_, [this](int index) { canvas_->setMarqueeElliptical(index == 1); });
    connect(cloneSetSource, &QPushButton::toggled, canvas_, &CanvasWidget::setCloneSourcePickArmed);
    connect(canvas_, &CanvasWidget::cloneSourcePickChanged, cloneSetSource, [cloneSetSource](bool armed) { const QSignalBlocker blocker(cloneSetSource); cloneSetSource->setChecked(armed); });
    connect(zoomDirection, &SegmentedControl::currentIndexChanged, canvas_, [this](int index) { canvas_->setZoomOutMode(index == 1); });
    connect(drawFromCenter, &QCheckBox::toggled, canvas_, &CanvasWidget::setDrawFromCenter);
    connect(lassoKind, &SegmentedControl::currentIndexChanged, canvas_, [this](int index) { canvas_->setPolygonalLasso(index == 1); });
    connect(canvas_, &CanvasWidget::marqueeKindChanged, marqueeKind, [marqueeKind](bool elliptical) { marqueeKind->setCurrentIndex(elliptical ? 1 : 0); });
    connect(canvas_, &CanvasWidget::marqueeDraftChanged, this, &MainWindow::updateStatusDimensions);
    connect(canvas_, &CanvasWidget::lassoKindChanged, lassoKind, [lassoKind](bool polygonal) { lassoKind->setCurrentIndex(polygonal ? 1 : 0); });
    connect(selectionMode, &SegmentedControl::currentIndexChanged, canvas_, &CanvasWidget::setSelectionMode);
    connect(selectionAntialias, &QCheckBox::toggled, canvas_, &CanvasWidget::setSelectionAntialiased);
    connect(expandSelection, &QPushButton::clicked, this, [this, selectionAmount] { if (session_.expandSelection(selectionAmount->value())) syncDocumentViews(false); });
    connect(contractSelection, &QPushButton::clicked, this, [this, selectionAmount] { if (session_.contractSelection(selectionAmount->value())) syncDocumentViews(false); });
    connect(featherSelection, &QPushButton::clicked, this, [this, selectionAmount] {
        if (session_.featherSelection(std::clamp(selectionAmount->value(), 1, 250))) syncDocumentViews(false);
    });
    connect(selectionAmount, &QSpinBox::valueChanged, this, [this](int value) { session_.setSelectionModifyAmount(value); });
    connect(wandModeControl, &SegmentedControl::currentIndexChanged, canvas_, [this](int index) {
        canvas_->setWandMode(index == 1 ? CanvasWidget::WandMode::Object : CanvasWidget::WandMode::Wand);
    });
    connect(canvas_, &CanvasWidget::wandModeChanged, wandModeControl, [wandModeControl, wandTolerance, wandSampleSize, wandContiguous, objectEdgeOffset, objectSmoothEdges, this](CanvasWidget::WandMode mode) {
        const bool isObject = (mode == CanvasWidget::WandMode::Object);
        {
            const QSignalBlocker blocker(wandModeControl);
            wandModeControl->setCurrentIndex(isObject ? 1 : 0);
        }
        const bool isWandTool = (canvas_->tool() == CanvasWidget::Tool::Wand);
        wandTolerance->setVisible(isWandTool && !isObject);
        wandToleranceLabel_->setVisible(isWandTool && !isObject);
        wandSampleSize->setVisible(isWandTool && !isObject);
        wandContiguous->setVisible(isWandTool && !isObject);
        objectEdgeOffset->setVisible(isWandTool && isObject);
        objectEdgeOffsetLabel_->setVisible(isWandTool && isObject);
        objectSmoothEdges->setVisible(isWandTool && isObject);
    });
    auto chosenRatio = std::make_shared<int>(0);
    connect(cropRatio, &QComboBox::currentIndexChanged, this, [this, cropRatio, chosenRatio](int index) {
        const QString choice = cropRatio->itemData(index).toString();
        if (choice == QStringLiteral("Custom")) {
            // A width:height of one's own, checked as it's typed (mac CropControls' Custom ratio popover).
            const QString current = cropRatio->itemData(*chosenRatio).toString();
            QDialog dialog(this); dialog.setWindowTitle(tr("Custom ratio")); dialog.setObjectName(QStringLiteral("customCropRatio"));
            auto *layout = new QVBoxLayout(&dialog);
            auto *field = new QLineEdit(DocumentLimits::cropRatioFromText(current) ? current : QStringLiteral("4:5"), &dialog); field->setPlaceholderText(tr("Width:Height"));
            auto *hint = new QLabel(tr("Width:height, such as 4:5 or 3:2"), &dialog); hint->setEnabled(false);
            auto *invalid = new QLabel(tr("Enter a positive ratio within the document size limits."), &dialog); invalid->setStyleSheet(QStringLiteral("color: #e0902c"));
            auto *buttons = new QDialogButtonBox(&dialog);
            buttons->addButton(QDialogButtonBox::Cancel);
            auto *apply = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
            layout->addWidget(field); layout->addWidget(hint); layout->addWidget(invalid); layout->addWidget(buttons);
            const auto check = [field, invalid, apply] { const bool ok = bool(DocumentLimits::cropRatioFromText(field->text())); invalid->setVisible(!ok); apply->setEnabled(ok); };
            connect(field, &QLineEdit::textChanged, &dialog, check); check();
            connect(field, &QLineEdit::returnPressed, &dialog, [&dialog, field] { if (DocumentLimits::cropRatioFromText(field->text())) dialog.accept(); });
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            const QSignalBlocker blocker(cropRatio);
            if (runFloatingDialog(dialog) == QDialog::Accepted) {
                QStringList parts = field->text().split(QLatin1Char(':'));
                for (QString &part : parts) part = part.trimmed().replace(QLatin1Char(','), QLatin1Char('.'));
                const QString typed = parts.join(QLatin1Char(':'));
                int at = cropRatio->findData(typed);
                if (at < 0) {
                    // Shown in the list while chosen, just before Custom… (mac: the choice not in the list is shown).
                    if (cropRatio->property("customAt").isValid()) cropRatio->removeItem(cropRatio->property("customAt").toInt());
                    at = cropRatio->count() - 2;
                    cropRatio->insertItem(at, typed, typed);
                    cropRatio->setProperty("customAt", at);
                }
                cropRatio->setCurrentIndex(at);
                *chosenRatio = at;
                canvas_->setCropPerspective(false); updateToolHint();
                canvas_->setCropRatio(*DocumentLimits::cropRatioFromText(typed));
            } else {
                cropRatio->setCurrentIndex(*chosenRatio);
            }
            return;
        }
        *chosenRatio = index;
        canvas_->setCropPerspective(choice == QStringLiteral("Perspective"));
        updateToolHint();
        if (choice == QStringLiteral("Free") || choice == QStringLiteral("Perspective")) canvas_->setCropRatio(0);
        else if (choice == QStringLiteral("Canvas")) canvas_->setCropRatio(document_ ? double(document_->canvasSize.width()) / document_->canvasSize.height() : 0);
        else if (const auto ratio = DocumentLimits::cropRatioFromText(choice)) canvas_->setCropRatio(*ratio);
    });
    const std::array<QWidget *, 17> moveControls{autoSelect, showTransformControls_, alignButton_,
                                                xLabel_, xField_, yLabel_, yField_,
                                                widthLabel_, widthField_, link,
                                                heightLabel_, heightField_,
                                                scaleField_, rotationLabel_, rotationField_,
                                                sampling_, flipGroup};
    updateMoveBar_ = [this, moveControls, warpGroup, warpResetGroup, warpHint] {
        const bool move = canvas_->tool() == CanvasWidget::Tool::Move, warping = canvas_->warp().has_value();
        for (QWidget *control : moveControls) control->setVisible(move && !warping);
        warpGroup->setVisible(move && !warping);
        warpResetGroup->setVisible(move && warping); warpHint->setVisible(move && warping);
    };
    connect(canvas_, &CanvasWidget::warpChanged, this, [this] { updateMoveBar_(); updateCommandStates(); });
    connect(canvas_, &CanvasWidget::toolChanged, this, [this, transformTitle, cropRatio, smearMode, cloneAligned, cloneSample,
            healingMode, brushMode, shapeKind, shapeRadius, shapeLineWidth, textFont, textSize, textTracking, textLeading, textStyleGroup, textAlignment, textCancel, textDone, gradientShape, gradientStyle, gradientReverse, marqueeKind, lassoKind,
            selectionMode, selectionAntialias, wandModeControl, wandTolerance, wandSampleSize, wandSample, wandContiguous, objectEdgeOffset, objectSmoothEdges, selectionModifyGroup,
            selectionAmount, toolButtons](CanvasWidget::Tool tool) {
        // The color picker borrows the Eyedropper to sample the canvas; text being edited stays open for it to color.
        if (tool != CanvasWidget::Tool::Text && !(tool == CanvasWidget::Tool::Eyedropper && colorPicker_))
            if (auto *editor = inlineTextEditor()) editor->finish(true);
        if (tool != CanvasWidget::Tool::Move && transformOriginalDocument_) finishPersistentTransform(true);
        const bool brush = tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser || tool == CanvasWidget::Tool::Healing
            || tool == CanvasWidget::Tool::Clone || tool == CanvasWidget::Tool::Blur;
        const bool move = tool == CanvasWidget::Tool::Move;
        const bool selection = tool == CanvasWidget::Tool::Marquee || tool == CanvasWidget::Tool::Lasso || tool == CanvasWidget::Tool::Wand;
        updateMoveBar_();
        brushSizeLabel_->setVisible(brush); brushSizeField_->setVisible(brush);
        const bool shapedTip = (tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser)
            && session_.brushKind != EditorSession::BrushKind::Airbrush;
        brushHardnessLabel_->setVisible(brush && !shapedTip); brushHardnessField_->setVisible(brush && !shapedTip);
        if (auto *kind = findChild<QComboBox *>(QStringLiteral("brushKind"))) kind->setVisible(tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser);
        if (auto *antialias = findChild<QCheckBox *>(QStringLiteral("brushAntialias"))) {
            const bool painting = tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser;
            antialias->setVisible(painting && !shapedTip);
            brushHardnessField_->setEnabled(!painting || antialias->isChecked()); brushHardnessLabel_->setEnabled(!painting || antialias->isChecked());
        }
        brushOpacityLabel_->setVisible(brush); brushOpacityField_->setVisible(brush);
        brushOpacityLabel_->setText(tool == CanvasWidget::Tool::Blur ? tr("Strength") : tr("Opacity"));
        brushOpacityLabel_->setToolTip(tool == CanvasWidget::Tool::Blur ? tr("Strength") : tr("Brush Opacity"));
        if (tool == CanvasWidget::Tool::Blur) {
            updateSmearStatusHint();
        }
        updateBlurRadiusVisibility();
        const bool smoothingVisible = (tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser);
        brushSmoothingLabel_->setVisible(smoothingVisible);
        brushSmoothingField_->setVisible(smoothingVisible);
        brushMode->setVisible(tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser);
        if (tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser) { const QSignalBlocker blocker(brushMode); brushMode->setCurrentIndex(tool == CanvasWidget::Tool::Eraser ? 1 : 0); }
        cropRatio->setVisible(tool == CanvasWidget::Tool::Crop);
        if (tool == CanvasWidget::Tool::Crop && !canvas_->cropRect().has_value()) {
            const QSignalBlocker blocker(cropRatio);
            cropRatio->setCurrentIndex(0);
            canvas_->setCropPerspective(false);
            canvas_->setCropRatio(0);
        }
        smearMode->setVisible(tool == CanvasWidget::Tool::Blur);
        cloneAligned->setVisible(tool == CanvasWidget::Tool::Clone); cloneSample->setVisible(tool == CanvasWidget::Tool::Clone);
        if (auto *control = findChild<QPushButton *>(QStringLiteral("cloneSetSource"))) control->setVisible(tool == CanvasWidget::Tool::Clone);
        if (auto *control = findChild<SegmentedControl *>(QStringLiteral("zoomDirection"))) control->setVisible(tool == CanvasWidget::Tool::Zoom);
        if (auto *control = findChild<QCheckBox *>(QStringLiteral("drawFromCenter"))) control->setVisible(tool == CanvasWidget::Tool::Shape || tool == CanvasWidget::Tool::Crop);
        if (tool != CanvasWidget::Tool::Clone) canvas_->setCloneSourcePickArmed(false);
        healingMode->setVisible(tool == CanvasWidget::Tool::Healing);
        shapeKind->setVisible(tool == CanvasWidget::Tool::Shape);
        const bool shapeRect = (tool == CanvasWidget::Tool::Shape && canvas_->shapeKind() == ShapeKind::Rectangle);
        const bool shapeLine = (tool == CanvasWidget::Tool::Shape && canvas_->shapeKind() == ShapeKind::Line);
        shapeRadius->setVisible(shapeRect);
        shapeRadiusLabel_->setVisible(shapeRect);
        findChild<QCheckBox *>(QStringLiteral("shapeSmoothing"))->setVisible(shapeRect);
        shapeLineWidth->setVisible(shapeLine);
        findChild<QComboBox *>("shapeLineStyle")->setVisible(shapeLine);
        findChild<QComboBox *>("shapeLineCap")->setVisible(shapeLine);
        shapeLineWidthLabel_->setVisible(shapeLine);
        // Opened on a selected shape, the tool takes its kind, so a line is not edited as a rectangle (mac 8997bfe).
        session_.shapeToolActive = tool == CanvasWidget::Tool::Shape;
        if (tool == CanvasWidget::Tool::Shape) if (const auto kind = session_.selectedShapeKind(); kind && *kind != canvas_->shapeKind()) canvas_->setShapeKind(*kind);
        updateShapeBar();
        const bool text = tool == CanvasWidget::Tool::Text;
        textFont->setVisible(text);
        textSizeLabel_->setVisible(text); textSize->setVisible(text);
        textTrackingLabel_->setVisible(text); textTracking->setVisible(text);
        textLeadingLabel_->setVisible(text); textLeading->setVisible(text);
        textStyleGroup->setVisible(text); textAlignment->setVisible(text);
        updateTypeBar();
        updateTransformButtons();   // visible for Move and Crop, and only while an edit waits for them
        gradientShape->setVisible(tool == CanvasWidget::Tool::Gradient); gradientStyle->setVisible(tool == CanvasWidget::Tool::Gradient);
        gradientReverse->setVisible(tool == CanvasWidget::Tool::Gradient);
        gradientOpacityLabel_->setVisible(tool == CanvasWidget::Tool::Gradient);
        gradientOpacityField_->setVisible(tool == CanvasWidget::Tool::Gradient);
        marqueeKind->setVisible(tool == CanvasWidget::Tool::Marquee); lassoKind->setVisible(tool == CanvasWidget::Tool::Lasso);
        selectionMode->setVisible(selection); selectionAntialias->setVisible(tool == CanvasWidget::Tool::Lasso || tool == CanvasWidget::Tool::Wand
                                                                             || (tool == CanvasWidget::Tool::Marquee && marqueeKind->currentIndex() == 1));
        wandModeControl->setVisible(tool == CanvasWidget::Tool::Wand);
        const bool isObject = (canvas_->wandMode() == CanvasWidget::WandMode::Object);
        const bool isWandTool = (tool == CanvasWidget::Tool::Wand);
        wandTolerance->setVisible(isWandTool && !isObject);
        wandToleranceLabel_->setVisible(isWandTool && !isObject);
        wandSampleSize->setVisible(isWandTool && !isObject);
        wandSample->setVisible(isWandTool);
        wandContiguous->setVisible(isWandTool && !isObject);
        objectEdgeOffset->setVisible(isWandTool && isObject);
        objectEdgeOffsetLabel_->setVisible(isWandTool && isObject);
        objectSmoothEdges->setVisible(isWandTool && isObject);
        selectionModifyGroup->setVisible(selection);
        selectionAmountField_->setVisible(selection);
        selectionAmountLabel_->setVisible(selection);
        if (brush) transformTitle->setText(tool == CanvasWidget::Tool::Healing ? tr("Spot Healing") : tool == CanvasWidget::Tool::Clone ? tr("Clone Stamp")
            : tool == CanvasWidget::Tool::Blur ? tr("Smear") : tool == CanvasWidget::Tool::Eraser ? tr("Eraser") : tr("Brush"));
        else if (selection) transformTitle->setText(tool == CanvasWidget::Tool::Marquee ? tr("Marquee") : tool == CanvasWidget::Tool::Lasso ? tr("Lasso") : (canvas_->wandMode() == CanvasWidget::WandMode::Object ? tr("Object Selection") : tr("Magic Wand")));
        else if (tool == CanvasWidget::Tool::Crop) transformTitle->setText(tr("Crop"));
        else if (tool == CanvasWidget::Tool::Gradient) transformTitle->setText(tr("Gradient"));
        else if (tool == CanvasWidget::Tool::Shape) transformTitle->setText(tr("Shape"));
        else if (tool == CanvasWidget::Tool::Text) transformTitle->setText(tr("Text"));
        else if (tool == CanvasWidget::Tool::Hand) transformTitle->setText(tr("Hand · Drag to pan"));
        else if (tool == CanvasWidget::Tool::Zoom) transformTitle->setText(tr("Zoom · Click to zoom in · Alt-click to zoom out"));
        else if (tool == CanvasWidget::Tool::Eyedropper) transformTitle->setText(tr("Eyedropper · Click to sample color"));
        else transformTitle->setText(tr("Transform"));
        int selected = tool == CanvasWidget::Tool::Move ? 0 : tool == CanvasWidget::Tool::Marquee ? 1 : tool == CanvasWidget::Tool::Lasso ? 2
            : tool == CanvasWidget::Tool::Wand ? 3 : tool == CanvasWidget::Tool::Crop ? 4 : (tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser) ? 5
            : tool == CanvasWidget::Tool::Healing ? 6 : tool == CanvasWidget::Tool::Clone ? 7 : tool == CanvasWidget::Tool::Blur ? 8
            : tool == CanvasWidget::Tool::Gradient ? 9 : tool == CanvasWidget::Tool::Shape ? 10 : tool == CanvasWidget::Tool::Text ? 11 : tool == CanvasWidget::Tool::Eyedropper ? 12
            : tool == CanvasWidget::Tool::Hand ? 13 : tool == CanvasWidget::Tool::Zoom ? 14 : -1;
        if (selected >= 0) toolButtons.at(selected)->setChecked(true);
    });
    connect(canvas_, &CanvasWidget::toolChanged, this, [this](CanvasWidget::Tool) { updateToolHint(); });
    connect(canvas_, &CanvasWidget::toolChanged, this, [this](CanvasWidget::Tool tool) {
        refreshPaletteSwatches();
        // Clone Stamp and Smear each keep their own size, hardness and opacity (both starting soft); Brush, Eraser and
        // Spot Healing share one (mac EditorSession.parkedBrushTips).
        const int family = tool == CanvasWidget::Tool::Clone ? 1 : tool == CanvasWidget::Tool::Blur ? 2
            : (tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser || tool == CanvasWidget::Tool::Healing) ? 0 : -1;
        if (family < 0) return;
        const int current = property("brushTipFamily").isValid() ? property("brushTipFamily").toInt() : 0;
        if (family == current) return;
        QVariantList parked = property("parkedBrushTips").toList();
        if (parked.isEmpty()) parked = {QVariantList{40.0, 1.0, 1.0}, QVariantList{40.0, 0.0, 1.0}, QVariantList{40.0, 0.0, 1.0}};
        parked[current] = QVariantList{brushSizeField_->value(), brushHardnessField_->value() / 100.0, brushOpacityField_->value() / 100.0};
        const QVariantList next = parked.at(family).toList();
        brushSizeField_->setValue(next.at(0).toDouble()); brushHardnessField_->setValue(next.at(1).toDouble() * 100.0);
        brushOpacityField_->setValue(next.at(2).toDouble() * 100.0);
        setProperty("parkedBrushTips", parked); setProperty("brushTipFamily", family);
    });
    connect(marqueeKind, &SegmentedControl::currentIndexChanged, this, [this, selectionAntialias, marqueeKind](int) {
        selectionAntialias->setVisible(canvas_->tool() == CanvasWidget::Tool::Marquee && marqueeKind->currentIndex() == 1);
    });
    canvasStack_ = new QStackedWidget(workspace);
    auto *startPage = new QWidget(canvasStack_); startPage->setObjectName(QStringLiteral("newCanvasPage"));
    auto *startOuter = new QVBoxLayout(startPage); startOuter->addStretch();
    auto *startPanel = new QWidget(startPage); startPanel->setFixedWidth(500); startPanel->setObjectName(QStringLiteral("newCanvasPanel"));
    auto *startLayout = new QVBoxLayout(startPanel); startLayout->setContentsMargins(32, 30, 32, 30); startLayout->setSpacing(14);
    auto *startTitle = new QLabel(tr("Create a new canvas"), startPanel); startTitle->setObjectName(QStringLiteral("emptyStateTitle"));
    auto *startSubtitle = new QLabel(tr("Choose a size, or start from an existing image or project."), startPanel); startSubtitle->setObjectName(QStringLiteral("emptyStateSubtitle"));
    auto *startHeader = new QHBoxLayout; startHeader->addWidget(startTitle, 1);
    // Preset sizes tucked into a "…" button; the size in use is checked (mac aaf3dc0).
    auto *presetButton = new QToolButton(startPanel); presetButton->setObjectName(QStringLiteral("newCanvasPresets")); presetButton->setText(QStringLiteral("⋯"));
    presetButton->setToolTip(tr("Preset sizes for screens and common formats")); presetButton->setPopupMode(QToolButton::InstantPopup); presetButton->setAutoRaise(true);
    presetButton->setStyleSheet(QStringLiteral("QToolButton::menu-indicator{image:none;}"));
    auto *presetMenu = new QMenu(presetButton); presetButton->setMenu(presetMenu); startHeader->addWidget(presetButton);
    // A close button in the panel's top-right corner puts the panel away, leaving the area empty; File › New Canvas (Ctrl+N)
    // or the + tab button brings it back.
    auto *closeStart = new QToolButton(startPanel); closeStart->setObjectName(QStringLiteral("newCanvasClose"));
    closeStart->setText(QStringLiteral("✕")); closeStart->setAutoRaise(true); closeStart->setToolTip(tr("Close"));
    closeStart->setAccessibleName(tr("Close"));
    startHeader->addWidget(closeStart);
    startLayout->addLayout(startHeader); startLayout->addWidget(startSubtitle);
    auto *startForm = new QFormLayout;
    startForm->setContentsMargins(0, 10, 0, 0); startForm->setHorizontalSpacing(18); startForm->setVerticalSpacing(12); startForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    newCanvasWidth_ = new QDoubleSpinBox(startPanel); newCanvasWidth_->setObjectName(QStringLiteral("newCanvasWidth")); newCanvasWidth_->setRange(1, 30000); newCanvasWidth_->setValue(ToolDefaults::number(QStringLiteral("newCanvas.width"), 1920)); newCanvasWidth_->setSuffix(tr(" px"));
    newCanvasHeight_ = new QDoubleSpinBox(startPanel); newCanvasHeight_->setObjectName(QStringLiteral("newCanvasHeight")); newCanvasHeight_->setRange(1, 30000); newCanvasHeight_->setValue(ToolDefaults::number(QStringLiteral("newCanvas.height"), 1080)); newCanvasHeight_->setSuffix(tr(" px"));
    auto *canvasUnit=new QComboBox(startPanel);canvasUnit->setObjectName(QStringLiteral("newCanvasUnit"));canvasUnit->addItems({tr("Pixels"),tr("Inches"),tr("Centimeters"),tr("Millimeters")});
    auto *canvasDpi=new QComboBox(startPanel);canvasDpi->setObjectName(QStringLiteral("newCanvasDpi"));canvasDpi->addItems({QStringLiteral("72 DPI"),QStringLiteral("300 DPI")});
    auto *canvasBackground=new QComboBox(startPanel);canvasBackground->setObjectName(QStringLiteral("newCanvasBackground"));canvasBackground->addItems({tr("Transparent"),tr("White"),tr("Black")});
    newCanvasWidth_->setDecimals(0);newCanvasHeight_->setDecimals(0);
    startForm->addRow(tr("Units"),canvasUnit);startForm->addRow(tr("Resolution"),canvasDpi);startForm->addRow(tr("Background"),canvasBackground);
    connect(canvasUnit,&QComboBox::currentIndexChanged,this,[this,canvasUnit,canvasDpi](int index){
        const int old=canvasUnit->property("previousUnit").toInt();const double dpi=canvasDpi->currentIndex()==0?72:300;
        const double scale=pixelsPerUnit(CanvasUnit(old),dpi)/pixelsPerUnit(CanvasUnit(index),dpi);canvasUnit->setProperty("previousUnit",index);
        for(auto *field:{newCanvasWidth_,newCanvasHeight_}){const double value=field->value()*scale;field->setDecimals(index==0?0:3);field->setRange(index==0?1:.001,30000/pixelsPerUnit(CanvasUnit(index),dpi));field->setSuffix(index==0?tr(" px"):QString());field->setValue(value);}
    });
    startForm->addRow(tr("Width"), newCanvasWidth_); startForm->addRow(tr("Height"), newCanvasHeight_); startLayout->addLayout(startForm);
    {
        struct Preset { const char *title; int width, height; };
        static const QVector<QVector<Preset>> groups = {
            {{"4K", 3840, 2160}, {"1440p", 2560, 1440}, {"1080p", 1920, 1080}},
            {{"iPhone 18 Pro", 1206, 2622}, {"iPhone 18 Pro Max", 1320, 2868}, {"MacBook Pro 14\"", 3024, 1964}, {"MacBook Pro 16\"", 3456, 2234}, {"Studio Display", 5120, 2880}},
            {{"Instagram Square", 1080, 1080}, {"Instagram Portrait", 1080, 1350}, {"Instagram Story", 1080, 1920}, {"YouTube Thumb", 1080, 608}},
        };
        connect(presetMenu, &QMenu::aboutToShow, this, [this, presetMenu] {
            presetMenu->clear();
            auto *custom = presetMenu->addAction(tr("Custom")); custom->setCheckable(true);
            bool matched = false;
            for (const auto &group : groups) {
                presetMenu->addSeparator();
                for (const Preset &preset : group) {
                    auto *action = presetMenu->addAction(QString::fromUtf8(preset.title)); action->setCheckable(true);
                    const bool current = newCanvasWidth_->value() == preset.width && newCanvasHeight_->value() == preset.height;
                    action->setChecked(current); matched = matched || current;
                    connect(action, &QAction::triggered, this, [this, preset] { findChild<QComboBox *>(QStringLiteral("newCanvasUnit"))->setCurrentIndex(0); newCanvasWidth_->setValue(preset.width); newCanvasHeight_->setValue(preset.height); });
                }
            }
            custom->setChecked(!matched);
        });
    }
    auto *startHint = new QLabel(tr("sRGB color space"), startPanel); startHint->setObjectName(QStringLiteral("emptyStateHint")); startLayout->addWidget(startHint);
    auto *startButtons = new QHBoxLayout;
    startButtons->setContentsMargins(0, 8, 0, 0); startButtons->setSpacing(10);
    auto *openStart = new QPushButton(tr("Open project"), startPanel); auto *importStart = new QPushButton(tr("Import image"), startPanel);
    auto *createStart = new QPushButton(tr("Create canvas"), startPanel); createStart->setObjectName(QStringLiteral("createCanvas"));
    startButtons->addWidget(openStart); startButtons->addWidget(importStart); startButtons->addStretch(); startButtons->addWidget(createStart); startLayout->addLayout(startButtons);
    // The projects opened most recently, one click away (filled in by rebuildOpenRecentMenu; hidden when there are none).
    auto *startRecent = new QWidget(startPanel); startRecent->setObjectName(QStringLiteral("startRecent"));
    auto *startRecentLayout = new QVBoxLayout(startRecent); startRecentLayout->setContentsMargins(0, 12, 0, 0); startRecentLayout->setSpacing(2);
    startLayout->addWidget(startRecent);
    startRecent->setVisible(false);
    startOuter->addWidget(startPanel, 0, Qt::AlignHCenter); startOuter->addStretch();
    connect(closeStart, &QToolButton::clicked, this, [this] { setStartPanelShown(false); });
    canvasStack_->addWidget(startPage); canvasStack_->addWidget(canvas_); canvasStack_->setCurrentWidget(startPage);
    connect(createStart, &QPushButton::clicked, this, [this,canvasUnit,canvasDpi,canvasBackground] {
        const double dpi=canvasDpi->currentIndex()==0?72:300;
        const int width=canvasPixels(newCanvasWidth_->value(),CanvasUnit(canvasUnit->currentIndex()),dpi),height=canvasPixels(newCanvasHeight_->value(),CanvasUnit(canvasUnit->currentIndex()),dpi);
        if (width<1||height<1||qint64(width)*height > DocumentLimits::maxSurfacePixels) {
            showMessage(this, tr("Canvas Too Large"), tr("A canvas may contain at most %1 megapixels.").arg(DocumentLimits::maxSurfaceMegapixels())); return;
        }
        session_.createDocument(width,height,true,dpi,canvasBackground->currentIndex()==0?std::optional<QColor>{}:std::optional<QColor>(canvasBackground->currentIndex()==1?Qt::white:Qt::black));
        // The next New Canvas starts at this size, in pixels whatever unit it was entered in (mac cee4d09).
        ToolDefaults::set(QStringLiteral("newCanvas.width"), width);
        ToolDefaults::set(QStringLiteral("newCanvas.height"), height);
        syncDocumentViews();
    });
    connect(openStart, &QPushButton::clicked, this, &MainWindow::chooseProject);
    connect(importStart, &QPushButton::clicked, this, &MainWindow::importImages);
    auto *canvasContainer = new QWidget(workspace);
    auto *canvasGrid = new QGridLayout(canvasContainer);
    canvasGrid->setContentsMargins(0, 0, 0, 0);
    canvasGrid->setSpacing(0);

    rulerCorner_ = new CanvasRulerCornerWidget(canvasContainer);
    rulerCorner_->setObjectName(QStringLiteral("rulerCorner"));
    horizontalRuler_ = new CanvasRulerWidget(CanvasGuide::Axis::Horizontal, session_, canvas_, canvasContainer);
    horizontalRuler_->setObjectName(QStringLiteral("horizontalRuler"));
    verticalRuler_ = new CanvasRulerWidget(CanvasGuide::Axis::Vertical, session_, canvas_, canvasContainer);
    verticalRuler_->setObjectName(QStringLiteral("verticalRuler"));

    canvasGrid->addWidget(rulerCorner_, 0, 0);
    canvasGrid->addWidget(horizontalRuler_, 0, 1);
    canvasGrid->addWidget(verticalRuler_, 1, 0);
    canvasGrid->addWidget(canvasStack_, 1, 1);
    // A movie layer's bar, then a GIF layer's timeline, under the canvas (mac ContentView).
    movieTimeline_ = new MovieTimeline(session_, [this] { syncDocumentViews(); },
                                       [this](const QUuid &id, const QImage &frame) { if (canvas_) canvas_->setMoviePreview(id, frame); }, canvasContainer);
    canvasGrid->addWidget(movieTimeline_, 2, 0, 1, 2);
    gifTimeline_ = new GifTimeline(session_, [this] { syncDocumentViews(); }, canvasContainer);
    canvasGrid->addWidget(gifTimeline_, 3, 0, 1, 2);
    canvasGrid->setRowStretch(1, 1);
    canvasGrid->setColumnStretch(1, 1);

    connect(horizontalRuler_, &CanvasRulerWidget::guideChanged, this, [this] { syncDocumentViews(false); });
    connect(verticalRuler_, &CanvasRulerWidget::guideChanged, this, [this] { syncDocumentViews(false); });
    connect(canvas_, &CanvasWidget::guideChanged, this, [this] { syncDocumentViews(false); });
    const auto updateRulers = [this] {
        if (horizontalRuler_ && horizontalRuler_->isVisible()) horizontalRuler_->update();
        if (verticalRuler_ && verticalRuler_->isVisible()) verticalRuler_->update();
    };
    connect(canvas_, &CanvasWidget::zoomChanged, this, updateRulers);
    connect(canvas_, &CanvasWidget::viewportChanged, this, updateRulers);

    updateRulerVisibility();
    workspaceLayout->addWidget(canvasContainer, 1);

    layerModel_ = new LayerListModel(this);
    auto *inspector = new QWidget(workspace); inspector->setObjectName(QStringLiteral("inspector")); inspector->setFixedWidth(252);
    auto *inspectorLayout = new QVBoxLayout(inspector); inspectorLayout->setContentsMargins(0, 0, 0, 0); inspectorLayout->setSpacing(0);
    auto *layerHeading = new QWidget(inspector); layerHeading->setObjectName(QStringLiteral("inspectorHeading")); layerHeading->setFixedHeight(47);
    auto *headingLayout = new QHBoxLayout(layerHeading); headingLayout->setContentsMargins(14, 0, 12, 0);
    auto *layersTitle = new QLabel(tr("Layers"), layerHeading); layersTitle->setObjectName(QStringLiteral("sectionTitle"));
    layersTitle_ = layersTitle;
    layerCount_ = new QLabel(QStringLiteral("0"), layerHeading); layerCount_->setObjectName(QStringLiteral("mutedLabel"));
    // A magnifier turns the title into a search field for layer names (and itself into a close button); the funnel
    // opens the kinds of layer to show, tinted while one is on (macOS LayersHeader).
    layerSearch_ = new QLineEdit(layerHeading); layerSearch_->setObjectName(QStringLiteral("layerSearch"));
    layerSearch_->setPlaceholderText(tr("Search Layers")); layerSearch_->setMinimumHeight(30); layerSearch_->hide();
    layerSearch_->addAction(editorIcon(23), QLineEdit::LeadingPosition);
    const auto headerButton = [layerHeading](int icon, const QString &name, const QString &tip) {
        auto *button = new QToolButton(layerHeading);
        button->setObjectName(name); button->setIcon(editorIcon(icon)); button->setIconSize(QSize(16, 16));
        button->setToolTip(tip); button->setAccessibleName(tip); button->setFixedSize(26, 26); button->setAutoRaise(true);
        return button;
    };
    layerSearchButton_ = headerButton(23, QStringLiteral("layerSearchButton"), tr("Search layers by name"));
    layerFilterButton_ = headerButton(33, QStringLiteral("layerFilterButton"), tr("Show only some kinds of layer"));
    layerFilterButton_->setAccessibleName(tr("Filter the layer list"));
    layerFilterButton_->setCheckable(true); layerFilterButton_->setPopupMode(QToolButton::InstantPopup);
    auto *filterMenu = new QMenu(layerFilterButton_); filterMenu->setObjectName(QStringLiteral("layerFilterMenu"));
    auto *allLayers = filterMenu->addAction(tr("All Layers")); allLayers->setObjectName(QStringLiteral("layerFilterAll")); allLayers->setCheckable(true);
    filterMenu->addSeparator();
    const QList<std::pair<QString, QString>> kinds{{"Images", tr("Images")}, {"Shapes", tr("Shapes")}, {"Text", tr("Text")},
                                                   {"Folders", tr("Folders")}, {"Adjustments", tr("Adjustments")}, {"Selected", tr("Selected")}};
    QList<QAction *> kindActions;
    for (const auto &[kind, title] : kinds) {
        if (kind == "Selected") filterMenu->addSeparator();
        auto *action = filterMenu->addAction(title); action->setCheckable(true); action->setData(kind);
        action->setObjectName(QStringLiteral("layerFilter") + kind);
        connect(action, &QAction::toggled, this, [this, kind](bool on) {
            if (on == layerFilterTypes_.contains(kind)) return;
            if (on) layerFilterTypes_.insert(kind); else layerFilterTypes_.remove(kind);
            applyLayerFilter();
        });
        kindActions << action;
    }
    // All Layers reads as on while no kind is, and turning it on clears them.
    connect(allLayers, &QAction::triggered, this, [this] { layerFilterTypes_.clear(); applyLayerFilter(); });
    connect(filterMenu, &QMenu::aboutToShow, this, [this, allLayers, kindActions] {
        allLayers->setChecked(layerFilterTypes_.isEmpty());
        for (auto *action : kindActions) { const QSignalBlocker block(action); action->setChecked(layerFilterTypes_.contains(action->data().toString())); }
    });
    layerFilterButton_->setMenu(filterMenu);
    headingLayout->setSpacing(2);
    headingLayout->addWidget(layersTitle); headingLayout->addWidget(layerSearch_, 1); headingLayout->addStretch();
    headingLayout->addWidget(layerCount_); headingLayout->addSpacing(4);
    headingLayout->addWidget(layerSearchButton_); headingLayout->addWidget(layerFilterButton_);
    inspectorLayout->addWidget(layerHeading);
    connect(layerSearchButton_, &QToolButton::clicked, this, [this] { setLayerSearchOpen(!layerSearch_->isVisible()); });
    connect(layerSearch_, &QLineEdit::textChanged, this, [this] { applyLayerFilter(); });
    connect(layerSearch_, &QLineEdit::editingFinished, this, [this] { if (layerSearch_->text().isEmpty()) setLayerSearchOpen(false); });
    layerSearch_->installEventFilter(this);
    auto *appearance = new QWidget(inspector); appearance->setObjectName(QStringLiteral("appearancePanel")); appearance->setFixedHeight(83);
    auto *appearanceLayout = new QVBoxLayout(appearance); appearanceLayout->setContentsMargins(12, 8, 12, 8); appearanceLayout->setSpacing(6);
    auto *blendRow = new QHBoxLayout; auto *blendLabel = new QLabel(tr("Blend"), appearance);
    blendMode_ = new QComboBox(appearance); blendMode_->addItems({
        tr("Normal"),
        tr("Darken"), tr("Multiply"), tr("Color Burn"), tr("Linear Burn"),
        tr("Lighten"), tr("Screen"), tr("Color Dodge"), tr("Linear Dodge (Add)"),
        tr("Overlay"), tr("Soft Light"), tr("Hard Light"), tr("Vivid Light"), tr("Linear Light"), tr("Pin Light"), tr("Hard Mix"),
        tr("Difference"), tr("Exclusion"), tr("Subtract"), tr("Divide"),
        tr("Hue"), tr("Saturation"), tr("Color"), tr("Luminosity")
    });
    blendMode_->setObjectName(QStringLiteral("blendMode"));
    blendMode_->view()->installEventFilter(this);
    blendRow->addWidget(blendLabel); blendRow->addWidget(blendMode_, 1); appearanceLayout->addLayout(blendRow);
    auto *opacityRow = new QHBoxLayout;
    opacitySlider_ = new SnapSlider(Qt::Horizontal, appearance); opacitySlider_->setObjectName(QStringLiteral("layerOpacity")); opacitySlider_->setRange(0, 100); opacitySlider_->setValue(100);
    layerOpacityLabel_ = new ScrubLabel(tr("Opacity"), opacitySlider_, 1.0, 1.0, appearance);
    layerOpacityLabel_->setObjectName(QStringLiteral("layerOpacityLabel"));
    layerOpacityLabel_->setToolTip(tr("Layer Opacity"));
    // Typed values apply on Return, Escape or a click elsewhere, which hand the keys back to the canvas; Up and Down step
    // by one percent, or ten with Shift (mac LayerAppearanceControls).
    layerOpacityField_ = new QSpinBox(appearance); layerOpacityField_->setObjectName(QStringLiteral("layerOpacityValue")); layerOpacityField_->setAccessibleName(tr("Opacity percent"));
    layerOpacityField_->setRange(0, 100); layerOpacityField_->setValue(100); layerOpacityField_->setSuffix(QStringLiteral(" %")); layerOpacityField_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    layerOpacityField_->setKeyboardTracking(false); layerOpacityField_->setFixedWidth(54); layerOpacityField_->installEventFilter(this);
    opacityRow->addWidget(layerOpacityLabel_); opacityRow->addWidget(opacitySlider_, 1); opacityRow->addWidget(layerOpacityField_); appearanceLayout->addLayout(opacityRow);
    inspectorLayout->addWidget(appearance);
    layerView_ = new QListView(inspector);
    layerView_->setObjectName(QStringLiteral("layerList"));
    layerView_->setModel(layerModel_);
    layerView_->setItemDelegate(new LayerDelegate(layerView_));
    layerView_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    layerView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layerView_->setDragEnabled(true); layerView_->setAcceptDrops(true); layerView_->setDropIndicatorShown(true);
    layerView_->setDragDropMode(QAbstractItemView::DragDrop); layerView_->setDefaultDropAction(Qt::MoveAction);
    layerView_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layerView_->viewport()->setMouseTracking(true);
    layerView_->installEventFilter(this);
    layerView_->viewport()->installEventFilter(this);
    inspectorLayout->addWidget(layerView_, 1);
    layerNoMatch_ = new QWidget(inspector); layerNoMatch_->setObjectName(QStringLiteral("layerNoMatch")); layerNoMatch_->hide();
    {
        auto *noMatchLayout = new QVBoxLayout(layerNoMatch_); noMatchLayout->setAlignment(Qt::AlignCenter); noMatchLayout->setSpacing(10);
        auto *message = new QLabel(tr("No layers match the filter."), layerNoMatch_); message->setObjectName(QStringLiteral("mutedLabel")); message->setAlignment(Qt::AlignCenter);
        auto *clearAll = new QPushButton(tr("Clear All"), layerNoMatch_); clearAll->setObjectName(QStringLiteral("layerFilterClearAll"));
        connect(clearAll, &QPushButton::clicked, this, [this] { layerFilterTypes_.clear(); setLayerSearchOpen(false); applyLayerFilter(); });
        noMatchLayout->addWidget(message); noMatchLayout->addWidget(clearAll, 0, Qt::AlignCenter);
    }
    inspectorLayout->addWidget(layerNoMatch_, 1);
    auto *layerFooter = new QWidget(inspector); layerFooter->setObjectName(QStringLiteral("layerFooter")); layerFooter->setFixedHeight(layersFooterHeight);
    auto *footerLayout = new QHBoxLayout(layerFooter); footerLayout->setContentsMargins(8, 4, 6, 4); footerLayout->setSpacing(4);
    const auto layerButton = [layerFooter, footerLayout](int icon, const QString &name, const QString &tip) {
        auto *button = new QToolButton(layerFooter);
        button->setObjectName(name); button->setIcon(editorIcon(icon)); button->setIconSize(QSize(16, 16));
        button->setToolTip(tip); button->setAccessibleName(tip); button->setFixedSize(28, 28);
        footerLayout->addWidget(button); return button;
    };
    auto *addLayer = layerButton(17, QStringLiteral("addLayerButton"), tr("New blank layer"));
    auto *addGroup = layerButton(18, QStringLiteral("addGroupButton"), tr("New folder"));
    auto *duplicate = layerButton(19, QStringLiteral("duplicateLayerButton"), tr("Duplicate layer"));
    auto *addMask = layerButton(20, QStringLiteral("addMaskButton"), tr("Add layer mask"));
    // Adjustment layers before layer effects, as on macOS; its menu is filled with the Layer menu's below.
    layerMenuButton_ = layerButton(31, QStringLiteral("addAdjustmentButton"), tr("New adjustment layer"));
    layerMenuButton_->setPopupMode(QToolButton::InstantPopup);
    // Filter layers in a menu of their own, as the menu bar has them apart (mac b611179).
    filterLayerMenuButton_ = layerButton(51, QStringLiteral("addFilterLayerButton"), tr("New filter layer"));
    filterLayerMenuButton_->setPopupMode(QToolButton::InstantPopup);
    auto *addEffect = layerButton(30, QStringLiteral("addEffectButton"), tr("Add layer effect"));
    addEffect->setAccessibleName(tr("Layer effects"));
    addEffect->setPopupMode(QToolButton::InstantPopup);
    auto *effectsMenu = new QMenu(addEffect);
    for (LayerEffectKind kind : {LayerEffectKind::Fill, LayerEffectKind::Stroke, LayerEffectKind::DropShadow, LayerEffectKind::ColorOverlay,
                                 LayerEffectKind::InnerShadow, LayerEffectKind::OuterGlow, LayerEffectKind::InnerGlow}) {
        auto *action = effectsMenu->addAction(layerEffectKindToString(kind) + QStringLiteral("…"));
        connect(action, &QAction::triggered, this, [this, kind]() {
            if (!document_ || !document_->activeLayerId || !session_.canEditEffects()) return;
            const QUuid target = *document_->activeLayerId;
            layerEffectsDialog(target, kind, true);
        });
    }
    addEffect->setMenu(effectsMenu);
    footerLayout->addStretch();
    auto *trash = layerButton(22, QStringLiteral("deleteLayerButton"), tr("Delete selected layers"));
    inspectorLayout->addWidget(layerFooter);
    workspaceLayout->addWidget(inspector);
    shellLayout->addWidget(workspace, 1);

    auto *status = new QWidget(shell); status->setObjectName(QStringLiteral("bottomStatus")); status->setFixedHeight(29);
    auto *statusLayout = new QHBoxLayout(status); statusLayout->setContentsMargins(16, 0, 16, 0); statusLayout->setSpacing(13);
    zoomField_ = new QDoubleSpinBox(status); zoomField_->setObjectName(QStringLiteral("zoomPercentage"));
    zoomField_->setRange(.1, 3200); zoomField_->setDecimals(1); zoomField_->setSuffix(QStringLiteral("%"));
    zoomField_->setValue(100); zoomField_->setButtonSymbols(QAbstractSpinBox::NoButtons); zoomField_->setFixedWidth(76); zoomField_->setKeyboardTracking(false);
    statusDimensions_ = new QLabel(QStringLiteral("No document"), status); statusDimensions_->setObjectName(QStringLiteral("statusDimensions"));
    auto *profile = new QLabel(QStringLiteral("sRGB · Transparent"), status); statusHint_ = new QLabel(tr("Open or drop a Compositor project to begin"), status);
    statusLayout->addWidget(zoomField_); statusLayout->addWidget(statusDimensions_); statusLayout->addWidget(profile); statusLayout->addStretch(); statusLayout->addWidget(statusHint_);
    shellLayout->addWidget(status);
    setCentralWidget(shell);

    connect(layerModel_, &QAbstractItemModel::dataChanged, canvas_, qOverload<>(&QWidget::update));
    connect(layerModel_, &LayerListModel::visibilityToggleRequested, this, [this](const QUuid &id) {
        session_.toggleLayerVisibility(id);
        syncDocumentViews();
    });
    connect(layerModel_, &LayerListModel::effectVisibilityToggleRequested, this, [this](const QUuid &id, LayerEffectKind kind) {
        session_.toggleLayerEffect(id, kind);
        syncDocumentViews();
    });
    connect(layerModel_, &LayerListModel::renameRequested, this, [this](const QUuid &id, const QString &name) {
        session_.renameLayer(id, name); syncDocumentViews(false);
    });
    connect(layerModel_, &LayerListModel::layersDropRequested, this,
            [this](const QVector<QUuid> &dragged, const QUuid &parentId, const QUuid &aboveId, bool atBottom, bool copy) {
        if (!document_ || dragged.isEmpty()) return;
        const std::optional<QUuid> parent = parentId.isNull() ? std::nullopt : std::optional<QUuid>(parentId);
        const std::optional<QUuid> above = aboveId.isNull() ? std::nullopt : std::optional<QUuid>(aboveId);
        const bool foreign = std::none_of(document_->layers.cbegin(),document_->layers.cend(),[&](const Layer &layer) { return dragged.contains(layer.id); });
        if (foreign) {
            session_.beginEdit(tr("Copy Layers from Project"));
            if (copyLayersToTab(dragged,currentTab_,false)) {
                const auto copied = session_.copiedLayerIds();
                const auto primary = document_->activeLayerId;
                for (const QUuid &id : copied) session_.placeLayer(id,parent,above,atBottom);
                session_.selectLayers(QSet<QUuid>(copied.cbegin(),copied.cend()),primary);
            }
            session_.endEdit(); syncDocumentViews(); return;
        }
        QVector<QUuid> ids = dragged;
        if (parent && !above) std::reverse(ids.begin(), ids.end());
        session_.beginEdit(copy ? (ids.size() > 1 ? tr("Duplicate Layers") : tr("Duplicate Layer"))
                                : (ids.size() > 1 ? tr("Move Layers") : tr("Move Layer")));
        bool changed = false;
        QHash<QUuid, QUuid> copiesOf;
        for (const QUuid &id : ids) {
            const bool done = copy ? session_.duplicateLayer(id, parent, above, atBottom) : session_.placeLayer(id, parent, above, atBottom);
            if (done && copy && document_->activeLayerId) copiesOf.insert(id, *document_->activeLayerId);
            changed = done || changed;
        }
        // An Option-dragged clipping stack lands as a stack of its own (mac af0dcb9).
        if (changed && copy) session_.relinkCopiedClipping(copiesOf);
        if (changed && !copy) session_.selectLayers(QSet<QUuid>(dragged.cbegin(), dragged.cend()), dragged.constFirst());
        session_.endEdit();
        if (changed) syncDocumentViews();
    });
    connect(layerModel_, &LayerListModel::maskDropRequested, this, [this](const QUuid &sourceId, const QUuid &targetId) {
        if (!document_) return;
        if (session_.copyLayerMask(sourceId, targetId)) {
            syncDocumentViews();
        }
    });
    connect(layerModel_, &LayerListModel::effectDropRequested, this, [this](const QUuid &sourceId, LayerEffectKind kind, const QUuid &targetId) {
        if (!document_) return;
        if (session_.copyLayerEffect(kind, sourceId, targetId)) {
            selectedEffect_ = EffectSelection{targetId, kind};
            syncDocumentViews();
        }
    });
    connect(layerView_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (!document_) return;
        if (transformOriginalDocument_) finishPersistentTransform(true);
        QSet<QUuid> ids;
        for (const QModelIndex &index : layerView_->selectionModel()->selectedRows()) {
            if (const auto id = layerModel_->layerId(index)) ids.insert(*id);
        }
        std::optional<QUuid> primary;
        const QModelIndex current = layerView_->currentIndex();
        if (const auto id = layerModel_->layerId(current)) primary = id;
        if (layerModel_->isEffect(current)) {
            const auto kind = layerModel_->effectKind(current);
            if (primary && kind) {
                selectedEffect_ = EffectSelection{*primary, *kind};
            }
        } else {
            selectedEffect_ = std::nullopt;
        }
        if (session_.hasFloatingSelection()) {
            session_.commitSelectionTransform();
            bool hasValid = false;
            for (const Layer &layer : document_->layers) if (ids.contains(layer.id)) { hasValid = true; break; }
            if (!hasValid && document_->activeLayerId) { ids = {*document_->activeLayerId}; primary = document_->activeLayerId; }
            session_.selectLayers(ids, primary);
            syncDocumentViews();
            return;
        }
        session_.selectLayers(ids, primary);
        canvas_->setSelectedLayerIds(ids);
        updateInspector();
        canvas_->update();
    });
    connect(layerView_, &QListView::clicked, this, [this](const QModelIndex &index) {
        if (!document_ || !index.isValid()) return;
        const auto id = layerModel_->layerId(index); if (!id) return;

        if (layerModel_->isEffect(index)) {
            const auto kind = layerModel_->effectKind(index);
            if (!kind) return;
            const int depth = index.data(Qt::UserRole + 1).toInt();
            const int indent = std::min(depth, 8) * 18;
            const int eyeX = 38 + indent;
            const int x = layerView_->viewport()->mapFromGlobal(QCursor::pos()).x();
            if (x >= eyeX - 6 && x <= eyeX + 22) {
                session_.toggleLayerEffect(*id, *kind);
                syncDocumentViews();
                return;
            }
            selectedEffect_ = EffectSelection{*id, *kind};
            session_.selectLayer(*id);
            syncDocumentViews(false);
            return;
        }

        selectedEffect_ = std::nullopt;
        const auto found = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [&](const Layer &candidate){ return candidate.id == *id; });
        if (found == document_->layers.cend()) return;
        const Layer &layer = *found;
        const int depth = index.data(Qt::UserRole + 1).toInt();
        const int thumbnail = 34 + std::min(depth, 8) * 18;
        const int x = layerView_->viewport()->mapFromGlobal(QCursor::pos()).x();
        if (layer.group && x >= thumbnail - 9 && x < thumbnail + 8) { layerModel_->toggleExpanded(layer.id); return; }

        if (layerModel_->data(index, LayerListModel::HasEffectsRole).toBool()) {
            const QRect rowRect = layerView_->visualRect(index);
            if (x >= rowRect.right() - 36 && x <= rowRect.right()) {
                layerModel_->toggleEffectsExpanded(layer.id);
                return;
            }
        }

        if (layerModel_->data(index, Qt::UserRole + 8).toBool() && x >= thumbnail + 36 && x < thumbnail + 42) {
            session_.selectLayer(layer.id);
            if (session_.toggleMaskLink()) syncDocumentViews();
            return;
        }
        const Qt::KeyboardModifiers modifiers = QApplication::keyboardModifiers();
        if (modifiers.testFlag(Qt::ControlModifier) && x >= thumbnail && x <= thumbnail + 80) {
            const SelectionMode mode = modifiers.testFlag(Qt::AltModifier) ? SelectionMode::Subtract
                : modifiers.testFlag(Qt::ShiftModifier) ? SelectionMode::Add : SelectionMode::Replace;
            const bool maskThumbnail = !layer.mask.isNull() && x >= thumbnail + 42;
            if (maskThumbnail ? session_.loadMaskAsSelection(mode, layer.id) : session_.loadLayerAsSelection(mode, layer.id)) syncDocumentViews(false);
            return;
        }
        const QPoint localPointer = layerView_->viewport()->mapFromGlobal(QCursor::pos());
        if (modifiers.testFlag(Qt::AltModifier) && localPointer.y() >= layerView_->visualRect(index).bottom() - layerView_->visualRect(index).height() / 4
            && !(x >= thumbnail && x <= thumbnail + 80)) {
            if (session_.toggleClippingMask(layer.id)) syncDocumentViews();
            return;
        }
        canvas_->resolvePendingGradient(); canvas_->resolvePendingDistortion();
        if (modifiers.testFlag(Qt::AltModifier) && !layer.mask.isNull() && x >= thumbnail + 42 && x <= thumbnail + 80) {
            session_.toggleMaskAlone(layer.id);   // Option-click on a mask thumbnail: that mask alone (Option-drag still copies it)
        } else {
            session_.selectMaskTarget(!layer.mask.isNull() && x >= thumbnail + 42 && x <= thumbnail + 80);
        }
        layerModel_->setMaskAlone(session_.maskAloneLayerId());
        canvas_->invalidateDocument();
        updateInspector(); canvas_->update();
    });
    connect(layerView_, &QListView::doubleClicked, this, [this](const QModelIndex &index) {
        if (!document_ || !index.isValid()) return;
        if (layerModel_->isEffect(index)) {
            const auto id = layerModel_->layerId(index);
            const auto kind = layerModel_->effectKind(index);
            if (id && kind) {
                layerEffectsDialog(*id, *kind);
            }
            return;
        }
        const Layer *layer = session_.activeLayer(); if (!layer) return;
        if (layer->adjustment.isEmpty()) { layerView_->edit(layerView_->currentIndex()); return; }
        const QString kind = layer->adjustment.value(QStringLiteral("kind")).toString();
        editAdjustmentLayer(kind);
    });
    layerView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(layerView_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (!document_) return;
        const QModelIndex index = layerView_->indexAt(pos);
        QMenu menu(this);
        if (index.isValid() && layerModel_->isEffect(index)) {
            const auto id = layerModel_->layerId(index);
            const auto kind = layerModel_->effectKind(index);
            if (id && kind) {
                auto *editAct = menu.addAction(tr("Edit %1…").arg(layerEffectKindToString(*kind)));
                connect(editAct, &QAction::triggered, this, [this, id, kind]() {
                    layerEffectsDialog(*id, *kind);
                });
                auto *toggleAct = menu.addAction(tr("Toggle Visibility"));
                connect(toggleAct, &QAction::triggered, this, [this, id, kind]() {
                    session_.toggleLayerEffect(*id, *kind);
                    syncDocumentViews();
                });
                auto *deleteAct = menu.addAction(tr("Delete Effect"));
                connect(deleteAct, &QAction::triggered, this, [this, id, kind]() {
                    session_.removeLayerEffect(*id, *kind);
                    selectedEffect_ = std::nullopt;
                    syncDocumentViews();
                });
            }
        } else if (index.isValid()) {
            selectRowForContextMenu(index);
            populateLayerContextMenu(menu);
        }
        if (!menu.isEmpty()) {
            menu.exec(layerView_->viewport()->mapToGlobal(pos));
        }
    });
    connect(layerOpacityField_, &QSpinBox::valueChanged, opacitySlider_, &QSlider::setValue);
    connect(opacitySlider_, &QSlider::valueChanged, this, [this](int value) {
        { const QSignalBlocker blocker(layerOpacityField_); layerOpacityField_->setValue(value); }
        if (!document_ || !document_->activeLayerId || opacitySlider_->signalsBlocked()) return;
        session_.setLayerOpacity(*document_->activeLayerId, value / 100.0);
        canvas_->invalidateDocument();
        refreshTitle();
    });
    connect(opacitySlider_, &QSlider::sliderPressed, this, [this] {
        if (document_ && document_->activeLayerId) session_.beginEdit(QStringLiteral("Layer Opacity"));
    });
    connect(opacitySlider_, &QSlider::sliderReleased, this, [this] {
        if (document_ && document_->activeLayerId) session_.endEdit();
        refreshTitle();
    });
    connect(layerOpacityLabel_, &ScrubLabel::dragStarted, this, [this] {
        if (document_ && document_->activeLayerId) session_.beginEdit(QStringLiteral("Layer Opacity"));
    });
    connect(layerOpacityLabel_, &ScrubLabel::dragEnded, this, [this] {
        if (document_ && document_->activeLayerId) session_.endEdit();
        refreshTitle();
    });
    connect(blendMode_, &QComboBox::currentIndexChanged, this, [this](int value) {
        if (!document_ || !document_->activeLayerId || blendMode_->signalsBlocked()) return;
        canvas_->setBlendModePreview(std::nullopt, std::nullopt);
        session_.setLayerBlendMode(*document_->activeLayerId, BlendMode(value));
        canvas_->invalidateDocument();
        refreshTitle();
    });
    connect(blendMode_, &QComboBox::highlighted, this, [this](int value) {
        if (!document_ || !document_->activeLayerId || value < 0 || value >= blendMode_->count()) return;
        canvas_->setBlendModePreview(document_->activeLayerId, BlendMode(value));
    });
    const auto changeTransform = [this, link] {
        if (!document_ || !document_->activeLayerId || transformFieldValues() == shownTransformFields_) return;
        const bool isWidth = (sender() == widthField_ || sender() == widthLabel_);
        const bool isHeight = (sender() == heightField_ || sender() == heightLabel_);
        if (link->isChecked() && (isWidth || isHeight)) {
            QRectF current = session_.selectedLayerIds().size() > 1 ? session_.selectedLayersBounds() : QRectF();
            if (current.isEmpty()) {
                if (const Layer *layer = session_.activeLayer()) current = QRectF(layer->transform.origin, layer->transform.size);
            }
            if (current.width() > 0 && current.height() > 0) {
                if (isWidth) {
                    const QSignalBlocker blocker(heightField_);
                    heightField_->setValue(std::max(1.0, widthField_->value() * current.height() / current.width()));
                } else {
                    const QSignalBlocker blocker(widthField_);
                    widthField_->setValue(std::max(1.0, heightField_->value() * current.width() / current.height()));
                }
            }
        }
        beginPersistentTransform(session_.isMaskSelected() ? QStringLiteral("Transform Layer Mask") : QStringLiteral("Transform Layer"));
        const std::array<double, 5> typed = transformFieldValues(), shown = shownTransformFields_;
        const auto value = [&](size_t field, double exact) { return typed[field] == shown[field] ? exact : typed[field]; };
        if (session_.selectedLayerIds().size() > 1 || (session_.activeLayer() && session_.activeLayer()->group)) {
            const QRectF exact = session_.selectedLayersBounds();
            session_.transformSelectedLayers(QRectF(value(0, exact.x()), value(1, exact.y()),
                                                     std::max(1.0, value(2, exact.width())), std::max(1.0, value(3, exact.height()))),
                                             rotationField_->value());
            updateInspector(); canvas_->invalidateDocument(); refreshTitle(); return;
        }
        session_.beginEdit(session_.isMaskSelected() ? QStringLiteral("Transform Layer Mask") : QStringLiteral("Transform Layer"));
        for (Layer &layer : document_->layers) {
            if (layer.id != *document_->activeLayerId) continue;
            const LayerTransform old=layer.transform;const std::optional<LayerTransform> oldMask=layer.maskPlacement;
            const bool maskTarget=session_.isMaskSelected()&&!layer.maskLinked;if(maskTarget&&!layer.maskPlacement)layer.maskPlacement=layer.transform;LayerTransform &edited=maskTarget?*layer.maskPlacement:layer.transform;
            edited.origin = QPointF(value(0, edited.origin.x()), value(1, edited.origin.y()));
            edited.size = QSizeF(std::max(1.0, value(2, edited.size.width())), std::max(1.0, value(3, edited.size.height())));
            edited.rotation = value(4, edited.rotation);
            if(!maskTarget&&!layer.mask.isNull()&&layer.mask.size()!=QSize(1,1)){if(layer.maskLinked){if(oldMask)layer.maskPlacement=oldMask->following(old,layer.transform);else layer.maskPlacement.reset();}else layer.maskPlacement=oldMask.value_or(old);}
            break;
        }
        session_.redrawSelectedShapes();
        session_.endEdit();
        shownTransformFields_ = typed;
        canvas_->invalidateDocument();
        refreshTitle();
    };
    connect(xField_, &QDoubleSpinBox::editingFinished, this, [this, changeTransform] { changeTransform(); if (transformOriginalDocument_) finishPersistentTransform(true); });
    connect(yField_, &QDoubleSpinBox::editingFinished, this, [this, changeTransform] { changeTransform(); if (transformOriginalDocument_) finishPersistentTransform(true); });
    connect(widthField_, &QDoubleSpinBox::editingFinished, this, [this, changeTransform] { changeTransform(); if (transformOriginalDocument_) finishPersistentTransform(true); });
    connect(heightField_, &QDoubleSpinBox::editingFinished, this, [this, changeTransform] { changeTransform(); if (transformOriginalDocument_) finishPersistentTransform(true); });
    connect(rotationField_, &QDoubleSpinBox::editingFinished, this, [this, changeTransform] { changeTransform(); if (transformOriginalDocument_) finishPersistentTransform(true); });
    connect(xLabel_, &ScrubLabel::scrubValueChanged, this, [changeTransform] { changeTransform(); });
    connect(yLabel_, &ScrubLabel::scrubValueChanged, this, [changeTransform] { changeTransform(); });
    connect(widthLabel_, &ScrubLabel::scrubValueChanged, this, [changeTransform] { changeTransform(); });
    connect(heightLabel_, &ScrubLabel::scrubValueChanged, this, [changeTransform] { changeTransform(); });
    connect(rotationLabel_, &ScrubLabel::scrubValueChanged, this, [changeTransform] { changeTransform(); });

    const auto startTransformScrub = [this] {
        beginPersistentTransform(session_.isMaskSelected() ? QStringLiteral("Transform Layer Mask") : QStringLiteral("Transform Layer"));
    };
    // Values typed or scrubbed in the Move bar show on the canvas as they change and are applied, as one undo step, once
    // the field is done with them (mac 686d8c7): a transform never resamples pixels, so nothing waits for Apply.
    for (ScrubLabel *label : {xLabel_, yLabel_, widthLabel_, heightLabel_, rotationLabel_}) {
        connect(label, &ScrubLabel::dragEnded, this, [this] { if (transformOriginalDocument_) finishPersistentTransform(true); });
        connect(label, &ScrubLabel::dragCancelled, this, [this] { if (transformOriginalDocument_) finishPersistentTransform(false); });
    }
    xLabel_->setOnStart(startTransformScrub);
    yLabel_->setOnStart(startTransformScrub);
    widthLabel_->setOnStart(startTransformScrub);
    heightLabel_->setOnStart(startTransformScrub);
    rotationLabel_->setOnStart(startTransformScrub);
    connect(scaleField_, &QDoubleSpinBox::editingFinished, this, [this] {
        // Passing through it changes nothing, or a stretched layer would lose its proportions.
        Layer *layer = session_.activeLayer(); if (!layer || session_.selectedLayerIds().size() > 1 || scaleField_->value() == shownScale_) return;
        const bool maskTarget = session_.isMaskSelected() && !layer->maskLinked;
        beginPersistentTransform(maskTarget ? QStringLiteral("Transform Layer Mask") : QStringLiteral("Scale Layer"));
        const QSize pixels = maskTarget ? layer->mask.size().expandedTo(QSize(1, 1))
            : layer->image.isNull() ? layer->transform.size.toSize().expandedTo(QSize(1, 1)) : layer->image.size();
        const LayerTransform old = layer->transform; const std::optional<LayerTransform> oldMask = layer->maskPlacement;
        session_.beginEdit(maskTarget ? QStringLiteral("Transform Layer Mask") : QStringLiteral("Scale Layer"));
        if (maskTarget && !layer->maskPlacement) layer->maskPlacement = layer->transform;
        LayerTransform &edited = maskTarget ? *layer->maskPlacement : layer->transform;
        const QPointF center = edited.center(); edited.size = QSizeF(pixels) * (scaleField_->value() / 100.0);
        edited.origin = center - QPointF(edited.size.width() / 2, edited.size.height() / 2);
        if (!maskTarget && !layer->mask.isNull() && layer->mask.size() != QSize(1, 1) && layer->maskLinked) {
            if (oldMask) layer->maskPlacement = oldMask->following(old, layer->transform); else layer->maskPlacement.reset();
        }
        session_.redrawSelectedShapes(); session_.endEdit(); updateInspector(); canvas_->invalidateDocument(); refreshTitle();
        if (transformOriginalDocument_) finishPersistentTransform(true);
    });
    connect(sampling_, &SegmentedControl::currentIndexChanged, this, [this](int index) {
        Layer *layer = session_.activeLayer(); if (!layer || sampling_->signalsBlocked()) return;
        beginPersistentTransform(QStringLiteral("Transform Layer"));
        const Sampling modes[] = {Sampling::HighQuality, Sampling::Smooth, Sampling::Nearest};
        session_.beginEdit(QStringLiteral("Change Sampling")); layer->transform.sampling = modes[std::clamp(index, 0, 2)]; session_.endEdit(); canvas_->invalidateDocument(); refreshTitle();
        if (transformOriginalDocument_) finishPersistentTransform(true);
    });
    connect(newButton, &QToolButton::clicked, this, &MainWindow::newProject);
    connect(tabs_, &QTabBar::currentChanged, this, &MainWindow::activateTab);
    connect(tabs_, &QTabBar::tabCloseRequested, this, &MainWindow::closeTab);
    connect(tabs_, &QTabBar::tabMoved, this, [this](int from, int to) {
        if (from < 0 || to < 0 || from >= workspaceTabs_.size() || to >= workspaceTabs_.size()) return;
        if((from==0||to==0)&&!workspaceTabs_.isEmpty()&&!workspaceTabs_.first().document()){const QSignalBlocker blocker(tabs_);tabs_->moveTab(to,from);return;}
        stashCurrentTab();
        workspaceTabs_.move(from, to);
        tabRecoveryPaths_.move(from, to);
        if (tabWatchers_.size() > std::max(from, to)) tabWatchers_.move(from, to);
        if (tabDigests_.size() > std::max(from, to)) tabDigests_.move(from, to);
        if (tabPendingExternalChange_.size() > std::max(from, to)) tabPendingExternalChange_.move(from, to);
        if (tabPendingExternalDigest_.size() > std::max(from, to)) tabPendingExternalDigest_.move(from, to);
        if (tabPendingExternalDoc_.size() > std::max(from, to)) tabPendingExternalDoc_.move(from, to);
        currentTab_ = tabs_->currentIndex();
        session_ = workspaceTabs_.at(currentTab_);
        syncDocumentViews();
    });
    connect(addLayer, &QToolButton::clicked, this, [this] { session_.addBlankLayer(); syncDocumentViews(); });
    connect(addGroup, &QToolButton::clicked, this, [this] { session_.addGroup(); syncDocumentViews(); });
    connect(duplicate, &QToolButton::clicked, this, [this] { session_.duplicateActiveLayer(); syncDocumentViews(); });
    // As in Photoshop: the button reveals the selection; Option-click hides it (a black mask without one).
    connect(addMask, &QToolButton::clicked, this, [this] { if (session_.addLayerMask(!(QApplication::keyboardModifiers() & Qt::AltModifier))) syncDocumentViews(); });
    connect(trash, &QToolButton::clicked, this, &MainWindow::deleteLayersWithMaskChoice);
    connect(fitTop, &QPushButton::clicked, canvas_, &CanvasWidget::fitCanvas);
    connect(actualTop, &QPushButton::clicked, canvas_, &CanvasWidget::actualPixels);
    connect(zoomOutTop, &QToolButton::clicked, canvas_, &CanvasWidget::zoomOut);
    connect(zoomInTop, &QToolButton::clicked, canvas_, &CanvasWidget::zoomIn);
    connect(flipH, &QPushButton::clicked, this, [this] { if (session_.flipLayers(true)) syncDocumentViews(); });
    connect(flipV, &QPushButton::clicked, this, [this] { if (session_.flipLayers(false)) syncDocumentViews(); });
    connect(canvas_, &CanvasWidget::zoomChanged, this, [this](double zoom) { const QSignalBlocker blocker(zoomField_); zoomField_->setValue(zoom * 100); });
    connect(zoomField_, &QDoubleSpinBox::valueChanged, this, [this](double percent) { if (canvas_) canvas_->setZoom(percent / 100.0); });
    connect(canvas_, &CanvasWidget::layerTransformStarted, this, [this](bool duplicate) { session_.beginEdit(duplicate ? QStringLiteral("Duplicate Layer") : session_.isMaskSelected() ? QStringLiteral("Transform Layer Mask") : QStringLiteral("Move Layer")); });
    connect(canvas_, &CanvasWidget::duplicateLayerForTransformRequested, this, [this] { session_.duplicateActiveLayer(); syncDocumentViews(); });
    // Return in a transform field or the Type bar's Size applies the value and hands the keys back, to the text being
    // edited or the canvas, rather than leaving the field editing (mac 6120b8e, b9d92e4).
    for (QAbstractSpinBox *box : std::initializer_list<QAbstractSpinBox *>{xField_, yField_, widthField_, heightField_, scaleField_, rotationField_, textSizeField_, layerOpacityField_}) {
        if (!box) continue;
        if (auto *line = box->findChild<QLineEdit *>()) connect(line, &QLineEdit::returnPressed, this, [this] {
            if (auto *editor = inlineTextEditor(); editor && editor->isVisible()) editor->setFocus(); else canvas_->setFocus();
        });
    }
    connect(canvas_, &CanvasWidget::duplicateNudgeRequested, this, [this](const QPointF &offset) { if (session_.duplicateAndNudgeLayers(offset)) syncDocumentViews(); });
    connect(canvas_, &CanvasWidget::layerTransformChanged, this, [this] { updateInspector(); refreshTitle(); });
    connect(canvas_, &CanvasWidget::layerTransformFinished, this, [this] { session_.redrawSelectedShapes(); session_.endEdit(); syncDocumentViews(); });
    connect(canvas_, &CanvasWidget::layerDistortionRequested, this, [this](const QPolygonF &points, bool maskOnly) {
        if (points.size() != 4) return;
        const std::array<QPointF, 4> corners{points[0], points[1], points[2], points[3]};
        if (session_.distortSelectedLayers(corners, maskOnly)) syncDocumentViews(); else canvas_->update();
    });
    connect(canvas_, &CanvasWidget::layerWarpRequested, this, [this](const WarpMesh &mesh) {
        if (session_.warpActiveLayer(mesh)) syncDocumentViews();
        else showMessage(this, tr("Warp"), tr("The warped layer would be too large. Bend it less, then try again."));
    });
    connect(canvas_, &CanvasWidget::floatingTransformCommitRequested, this, [this] { if (session_.commitSelectionTransform()) syncDocumentViews(); });
    connect(canvas_, &CanvasWidget::floatingTransformCancelRequested, this, [this] { if (session_.cancelSelectionTransform()) syncDocumentViews(); });
    connect(canvas_, &CanvasWidget::layerSelectionRequested, this, [this](const QUuid &id) {
        if (transformOriginalDocument_) finishPersistentTransform(true);
        canvas_->resolvePendingGradient(); canvas_->resolvePendingDistortion(); session_.selectLayer(id); syncDocumentViews(false);
    });
    connect(canvas_, &CanvasWidget::layerSelectionExtendRequested, this, [this](const QUuid &id) {
        if (transformOriginalDocument_) finishPersistentTransform(true);
        canvas_->resolvePendingGradient(); canvas_->resolvePendingDistortion(); session_.extendSelection(id); syncDocumentViews(false);
    });
    connect(canvas_, &CanvasWidget::rectangularSelectionRequested, this, [this](const QRect &rect, int mode) {
        session_.setRectangularSelection(rect, SelectionMode(mode)); syncDocumentViews(false);
    });
    connect(canvas_, &CanvasWidget::ellipticalSelectionRequested, this, [this](const QRect &rect, int mode, bool antialiased) {
        session_.setEllipticalSelection(rect, SelectionMode(mode), antialiased); syncDocumentViews(false);
    });
    connect(canvas_, &CanvasWidget::polygonSelectionRequested, this, [this](const QPolygonF &points, int mode, bool antialiased) {
        session_.setPolygonSelection(points, SelectionMode(mode), antialiased,
                                     canvas_->isPolygonalLasso() ? QStringLiteral("Polygonal Lasso") : QStringLiteral("Lasso")); syncDocumentViews(false);
    });
    connect(canvas_, &CanvasWidget::selectionMoveRequested, this, [this](const QPoint &offset) {
        if (session_.moveSelection(offset)) syncDocumentViews(false);
    });
    connect(canvas_, &CanvasWidget::selectedPixelsNudgeRequested, this, [this](const QPoint &offset) {
        if (session_.nudgeSelectedPixels(offset)) syncDocumentViews();
    });
    connect(canvas_, &CanvasWidget::selectedPixelsDragStarted, this, [this](bool duplicate) {
        if (session_.beginSelectionTransform(duplicate, duplicate ? tr("Duplicate Pixels") : tr("Move Pixels"))) syncDocumentViews();
    });
    connect(canvas_, &CanvasWidget::magicWandRequested, this, [this, wandTolerance, wandSampleSize, wandSample, wandContiguous, selectionAntialias](const QPoint &point, int mode) {
        session_.magicWand(point, wandTolerance->value(), wandSampleSize->currentIndex(), wandContiguous->isChecked(),
                           wandSample->currentIndex() == 1, SelectionMode(mode), selectionAntialias->isChecked()); syncDocumentViews(false);
    });
    connect(canvas_, &CanvasWidget::objectSelectionRequested, this, [this, objectEdgeOffset, objectSmoothEdges, wandSample](const QPoint &point, int mode) {
        selectObjectRequested(point, mode, objectEdgeOffset->value(), objectSmoothEdges->isChecked(), wandSample->currentIndex() == 1);
    });
    connect(canvas_, &CanvasWidget::cropRequested, this, [this](const QRect &rect) {
        if (session_.crop(rect)) { syncDocumentViews(); canvas_->fitCanvas(); }
    });
    connect(canvas_, &CanvasWidget::perspectiveCropRequested, this, [this](const PerspectiveCrop::Corners &corners) {
        QString error;
        if (session_.perspectiveCrop(corners, &error)) { syncDocumentViews(); canvas_->fitCanvas(); }
        else showMessage(this, tr("Couldn’t Crop"), error);
    });
    connect(canvas_, &CanvasWidget::zoomChanged, this, [this](double z) {
        session_.setViewportZoom(z);
    });
    // A stroke the document refuses says why, as Photoshop does, instead of silently doing nothing.
    // True (having said why) when the active layer can't take paint; the stroke then never starts.
    const auto explainRefusal = [this] { return refusePaint(session_, canvas_); };
    connect(canvas_, &CanvasWidget::brushStrokeStarted, this, [this, explainRefusal](const QPointF &point, bool erasing) {
        if (explainRefusal()) return;
        if (gifTimeline_) gifTimeline_->stop();
        if (movieTimeline_) movieTimeline_->stop();
        session_.setViewportZoom(canvas_->zoom());
        session_.setBrushSmoothing(brushSmoothing_);
        session_.setPenInput(canvas_->usingPen() ? canvas_->penPressure() : 1, canvas_->usingPen() && findChild<QCheckBox *>("penSize")->isChecked(), canvas_->usingPen() && findChild<QCheckBox *>("penOpacity")->isChecked(), canvas_->usingPen());
        session_.brushAntialiased = findChild<QCheckBox *>(QStringLiteral("brushAntialias"))->isChecked();
        session_.beginBrushStroke(point, session_.paletteColor(false), brushDiameter_, brushHardness_, brushOpacity_, erasing);
        canvas_->invalidateDocument();
    });
    connect(canvas_, &CanvasWidget::brushStrokeContinued, this, [this](const QPointF &point) {
        session_.setPenInput(canvas_->usingPen() ? canvas_->penPressure() : 1, canvas_->usingPen() && findChild<QCheckBox *>("penSize")->isChecked(), canvas_->usingPen() && findChild<QCheckBox *>("penOpacity")->isChecked(), canvas_->usingPen());
        session_.continueBrushStroke(point); canvas_->invalidateDocument();
    });
    connect(canvas_, &CanvasWidget::brushStrokeFinished, this, [this] {
        if (session_.endBrushStroke()) syncDocumentViews();
    });
    connect(canvas_, &CanvasWidget::brushStrokeCancelRequested, this, [this] {
        if (session_.cancelBrushStroke()) syncDocumentViews();
    });
    connect(canvas_, &CanvasWidget::cloneSourceRequested, this, [this](const QPointF &point) {
        session_.setCloneSource(point); canvas_->setCloneSource(point);
    });
    connect(canvas_, &CanvasWidget::cloneStrokeStarted, this, [this,cloneAligned,cloneSample,explainRefusal](const QPointF &point) {
        if (explainRefusal()) return;
        if (session_.beginCloneStroke(point, brushDiameter_, brushHardness_, brushOpacity_, cloneAligned->isChecked(), cloneSample->currentIndex() == 1)) {
            const auto offset = cloneAligned->isChecked() ? session_.cloneOffset()
                : std::optional<QPointF>(*session_.cloneSource() - point);
            canvas_->setCloneTracking(session_.cloneSource(), offset);
        }
        canvas_->invalidateDocument();
    });
    connect(cloneAligned, &QCheckBox::toggled, this, [this](bool aligned) {
        canvas_->setCloneAligned(aligned);
        canvas_->setCloneTracking(session_.cloneSource(), session_.cloneOffset());
    });
    connect(canvas_, &CanvasWidget::healingStrokeStarted, this, [this,healingMode,explainRefusal](const QPointF &point) {
        if (explainRefusal()) return;
        session_.beginHealingStroke(point, brushDiameter_, brushHardness_, brushOpacity_, healingMode->currentIndex(), QRandomGenerator::global()->generate()); canvas_->invalidateDocument();
    });
    connect(canvas_, &CanvasWidget::blurStrokeStarted, this, [this, smearMode, explainRefusal](const QPointF &point) {
        if (explainRefusal()) return;
        if (smearMode->currentIndex() == 1) session_.beginBlurStroke(point, brushDiameter_, brushHardness_, brushOpacity_, blurRadius_);
        else session_.beginWarpStroke(point, smearMode->currentIndex() == 0 ? 0 : 1, brushDiameter_, brushHardness_, brushOpacity_);
        canvas_->invalidateDocument();
    });
    connect(canvas_, &CanvasWidget::maskAloneExitRequested, this, [this] {
        if (const auto id = session_.maskAloneLayerId()) { session_.toggleMaskAlone(*id); layerModel_->setMaskAlone(session_.maskAloneLayerId()); canvas_->invalidateDocument(); canvas_->update(); }
    });
    connect(canvas_, &CanvasWidget::cycleSmearModeRequested, this, &MainWindow::cycleSmearMode);
    connect(canvas_, &CanvasWidget::cycleToolModeRequested, this, &MainWindow::cycleToolMode);
    connect(canvas_, &CanvasWidget::gradientRequested, this, [this,gradientShape,gradientStyle,gradientReverse,explainRefusal](const QPointF &start, const QPointF &end) {
        if (explainRefusal()) { canvas_->resolvePendingGradient(false); return; }
        previewGradient(start, end, gradientShape->currentIndex() == 1, gradientStyle->currentIndex() == 0,
                        gradientReverse->isChecked(), gradientOpacityField_->value() / 100.0);
    });
    connect(canvas_, &CanvasWidget::gradientCommitRequested, this, [this] { finishGradient(true); });
    connect(canvas_, &CanvasWidget::gradientCancelRequested, this, [this] { finishGradient(false); });
    connect(gradientShape, &SegmentedControl::currentIndexChanged, canvas_, &CanvasWidget::refreshPendingGradient);
    connect(gradientStyle, &SegmentedControl::currentIndexChanged, canvas_, &CanvasWidget::refreshPendingGradient);
    connect(gradientReverse, &QCheckBox::toggled, canvas_, &CanvasWidget::refreshPendingGradient);
    connect(gradientOpacityField_, &QDoubleSpinBox::valueChanged, canvas_, &CanvasWidget::refreshPendingGradient);
    connect(canvas_, &CanvasWidget::shapeCreated, this, [this](ShapeKind kind, const QRectF &rect, double strokeWidth, double cornerRadius, const std::optional<QPointF> &start, const std::optional<QPointF> &end) {
        // The next shape is the foreground, or the fill last picked in the bar until the foreground changes; a rectangle
        // or ellipse takes the bar's inside stroke, a line its width (mac a38cb04, 8f8c721).
        Q_UNUSED(strokeWidth); Q_UNUSED(cornerRadius);
        if (session_.drawShape(kind, rect, start, end)) syncDocumentViews();
    });
    const auto applyInlineTextFormat = [this, textFont, textSize, textTracking, textLeading, textAlignment] {
        auto *editor = inlineTextEditor();
        if (!editor) return;
        editor->tracking = textTracking->value();
        editor->leading = textLeading->value();
        editor->fontSize = textSize->value();
        // Size and spacing belong to the whole text; each letter keeps its own color and face (weight and slant are
        // part of the face's name).
        QFont font = textFontForFace(editor->fallbackFace.isEmpty() ? textFont->currentFont().family() : editor->fallbackFace,
                                     std::max(1.0, textSize->value() * canvas_->zoom()));
        setTextTracking(font, editor->tracking * canvas_->zoom());
        const QTextCursor originalCursor = editor->textCursor();
        layoutTextDocument(*editor->document(), font, textAlignment->currentIndex(), editor->areaText,
                           textLineHeight(editor->fontSize, editor->leading) * canvas_->zoom());
        editor->setTextCursor(originalCursor);
        editor->growPointText();
    };
    // The face applies to the selected letters (all the text when nothing is selected). The combo takes the focus,
    // but the editor keeps its selection, so the choice still lands on those letters.
    connect(textFont, &QFontComboBox::currentFontChanged, this, [this, textFont, textBold, textItalic](const QFont &font) {
        textFont->setProperty("chosenFace", QVariant());
        auto *editor = inlineTextEditor();
        if (!editor) return;
        editor->endPreview(false);
        editor->applyFace(composeTextFace(font.family(), textBold->isChecked(), textItalic->isChecked()));
        editor->growPointText();
    });
    connect(textFont, QOverload<int>::of(&QComboBox::activated), this, [this](int) { if (auto *editor = inlineTextEditor()) editor->setFocus(Qt::OtherFocusReason); });
    installFontMenuPreviews(textFont, [this] { return inlineTextEditor(); });
    connect(textSize, &QDoubleSpinBox::valueChanged, this, [applyInlineTextFormat](double) { applyInlineTextFormat(); });
    connect(textTracking, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [applyInlineTextFormat](double) { applyInlineTextFormat(); });
    connect(textLeading, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [applyInlineTextFormat](double) { applyInlineTextFormat(); });
    // Bold and Italic change the face of the selected letters (all the text when nothing is selected): a face's name
    // carries its weight and slant, so what is saved is what macOS Compositor would save.
    const auto applyTraits = [this, textFont, textBold, textItalic] {
        textFont->setProperty("chosenFace", QVariant());
        auto *editor = inlineTextEditor();
        if (!editor) return;
        const QString current = editor->faceAtSelection().isEmpty() ? editor->fallbackFace : editor->faceAtSelection();
        editor->endPreview(false);
        editor->applyFace(composeTextFace(current, textBold->isChecked(), textItalic->isChecked()));
        editor->growPointText();
    };
    connect(textBold, &QToolButton::toggled, this, [applyTraits](bool) { applyTraits(); });
    connect(textItalic, &QToolButton::toggled, this, [applyTraits](bool) { applyTraits(); });
    connect(textAlignment, &SegmentedControl::currentIndexChanged, this, [applyInlineTextFormat](int) { applyInlineTextFormat(); });
    const auto beginInlineText = [this, textFont, textSize, textTracking, textLeading, textBold, textItalic, textAlignment, textDone, textCancel, applyInlineTextFormat]
        (const QRectF &box, const TextStyle &style, bool areaText, const std::optional<QUuid> &layerId) {
        if (auto *existing = inlineTextEditor()) existing->finish(true);
        auto *editor = new InlineTextEditor(canvas_);
        inlineTextEditor_ = editor;
        editor->canvasBox = box; editor->areaText = areaText;
        editor->tracking = style.tracking;
        editor->leading = style.leading;
        editor->fontSize = style.fontSize;
        {
            const QSignalBlocker tb(textTracking), lb(textLeading);
            textTracking->setValue(style.tracking);
            textLeading->setValue(style.leading);
        }
        editor->trackingAdjusted = [editor, textTracking](double) {
            const QSignalBlocker blocker(textTracking);
            textTracking->setValue(editor->tracking);
        };
        editor->leadingAdjusted = [editor, textLeading](double) {
            const QSignalBlocker blocker(textLeading);
            textLeading->setValue(editor->leading);
        };
        editor->syncCanvasGeometry();
        editor->loadStyle(style);
        if (layerId && document_) for (const Layer &layer : document_->layers) if (layer.id == *layerId) {
            editor->setLayerPlacement(layer.transform, layer.image.size()); break;
        }
        editor->setLineWrapMode(areaText ? QTextEdit::FixedPixelWidth : QTextEdit::NoWrap);
        textDone->setEnabled(true); textCancel->setEnabled(true);
        editor->finished = [this, editor, textFont, textSize, textAlignment, textDone, textCancel, box, areaText, layerId, style](bool commit) {
            textDone->setEnabled(false); textCancel->setEnabled(false);
            canvas_->setTextEditingLayer(std::nullopt);
            editor->endPreview(false);
            if (commit && (layerId || !editor->toPlainText().trimmed().isEmpty())) {
                // Minimum editor size and rounded screen coordinates must not change layer geometry.
                const QRectF documentBox = editor->canvasBox;
                const bool fixedBox = areaText || editor->wasResized();
                // The letters carry their own colors and faces; the controls own size, alignment and spacing.
                TextStyle edited = style;
                if (std::abs(style.fontSize - textSize->value()) > .001 || layerId == std::nullopt) edited.fontSize = textSize->value();
                edited.alignment = textAlignment->currentIndex() == 1 ? TextAlignment::Center : textAlignment->currentIndex() == 2 ? TextAlignment::Right : TextAlignment::Left;
                edited.tracking = editor->tracking;
                edited.leading = editor->leading;
                edited = editor->collectStyle(edited);
                const bool changed = layerId
                    ? session_.updateText(*layerId, edited, documentBox, false, false, false, fixedBox)
                    : session_.addText(edited, documentBox, false, false, false, fixedBox);
                if (changed) { updateCommandStates(); syncDocumentViews(); return; }
            }
            updateCommandStates();
            canvas_->invalidateDocument(); syncDocumentViews(false);
        };
        // The swatch and the font menu follow the letters under the selection, or before the caret.
        const auto syncLookControls = [this, editor, textFont, textBold, textItalic] {
            const QColor color = editor->colorAtSelection();
            if (color.isValid()) {
                session_.setForegroundColor(color);
                refreshPaletteSwatches();
            }
            if (textFont->view() && textFont->view()->isVisible()) return;
            const QString face = editor->faceAtSelection();
            const QSignalBlocker blocker(textFont), boldBlocker(textBold), italicBlocker(textItalic);
            if (face.isEmpty()) {
                textFont->setCurrentIndex(-1);
                if (textFont->lineEdit()) textFont->lineEdit()->setText(tr("(Multiple)"));
            } else {
                const TextFace resolved = resolveTextFace(face);
                textFont->setCurrentFont(QFont(resolved.family));
                textBold->setChecked(resolved.bold());
                textItalic->setChecked(resolved.italic);
            }
        };
        connect(editor, &QTextEdit::cursorPositionChanged, editor, syncLookControls);
        connect(editor, &QTextEdit::selectionChanged, editor, syncLookControls);
        connect(editor, &InlineTextEditor::lookChanged, editor, syncLookControls);
        QTextCursor cursor = editor->textCursor(); cursor.movePosition(QTextCursor::End); editor->setTextCursor(cursor);
        editor->show(); editor->raise(); applyInlineTextFormat(); editor->setFocus(Qt::MouseFocusReason);
        connect(editor, &QTextEdit::textChanged, editor, [editor] { editor->growPointText(); });
        connect(canvas_, &CanvasWidget::zoomChanged, editor, [editor, applyInlineTextFormat](double) {
            editor->syncCanvasGeometry(); applyInlineTextFormat();
        });
        editor->document()->clearUndoRedoStacks();
        syncLookControls();
        updateCommandStates();
        updateTypeBar();
    };
    connect(canvas_, &CanvasWidget::textBoxRequested, this, [this, textFont, textSize, textAlignment, textBold, textItalic, textTracking, textLeading, beginInlineText](const QRectF &box, bool areaText) {
        TextStyle style;
        style.content.clear();
        // New text starts as the controls say: face (with Bold and Italic in its name), size, spacing.
        const QString chosenFace = textFont->property("chosenFace").toString();
        style.fontName = !chosenFace.isEmpty() && chosenFace == textFont->currentText() ? chosenFace
            : composeTextFace(textFont->currentFont().family(), textBold->isChecked(), textItalic->isChecked());
        style.tracking = textTracking->value();
        style.leading = textLeading->value();
        style.fontSize = textSize->value();
        style.red = session_.foregroundColor().redF(); style.green = session_.foregroundColor().greenF(); style.blue = session_.foregroundColor().blueF();
        style.alignment = textAlignment->currentIndex() == 1 ? TextAlignment::Center : textAlignment->currentIndex() == 2 ? TextAlignment::Right : TextAlignment::Left;
        QRectF placed = box;
        if (!areaText) {
            // A click puts the first baseline on the pointer, starting at it (as Photoshop's does): the box sits its padding
            // to the left and the first baseline's height above.
            const double lineHeight = textLineHeight(style.fontSize, style.leading);
            const double descent = textStyleDescent(style);
            placed.moveTopLeft(QPointF(box.left() - kTextPadding, box.top() - (kTextPadding + lineHeight - descent)));
        }
        beginInlineText(placed, style, areaText, std::nullopt);
    });
    connect(canvas_, &CanvasWidget::textLayerEditRequested, this, [this, textFont, textSize, textTracking, textLeading, textBold, textItalic, textAlignment, beginInlineText](const QUuid &id) {
        // Commit using the previous layer's controls before loading the next layer's style.
        if (auto *existing = inlineTextEditor()) existing->finish(true);
        if (!document_) return;
        auto it = std::find_if(document_->layers.begin(), document_->layers.end(), [&id](const Layer &layer) { return layer.id == id; });
        if (it == document_->layers.end()) return;
        const QSignalBlocker fontBlock(textFont), sizeBlock(textSize), trackingBlock(textTracking), leadingBlock(textLeading), boldBlock(textBold), italicBlock(textItalic), alignmentBlock(textAlignment);
        if (!it->text.has_value()) return;
        TextStyle style = *it->text;
        const QColor color = QColor::fromRgbF(style.red, style.green, style.blue);
        const int align = style.alignment == TextAlignment::Center ? 1 : style.alignment == TextAlignment::Right ? 2 : 0;
        const bool areaText = style.boxSize.has_value();
        const TextFace face = resolveTextFace(style.fontName);
        const bool bold = face.bold(), italic = face.italic;
        const double tracking = style.tracking;
        const double leading = style.leading;

        textFont->setCurrentFont(QFont(face.family));
        textSize->setValue(style.fontSize);
        textTracking->setValue(tracking);
        textLeading->setValue(leading);
        textBold->setChecked(bold); textItalic->setChecked(italic);
        textAlignment->setCurrentIndex(align);
        if (color.isValid()) {
            session_.setForegroundColor(color);
            refreshPaletteSwatches();
        }
        const QRectF box(it->transform.origin, it->transform.size);
        session_.selectLayer(id); canvas_->setTextEditingLayer(id);
        beginInlineText(box, style, areaText, id);
    });
    connect(textDone, &QPushButton::clicked, this, [this] { if (auto *editor = inlineTextEditor()) editor->finish(true); });
    connect(textCancel, &QPushButton::clicked, this, [this] { if (auto *editor = inlineTextEditor()) editor->finish(false); });
    connect(canvas_, &CanvasWidget::colorSampleRequested, this, [this](const QPoint &point) {
        if (colorSampleOverride_) { colorSampleOverride_(point); return; }
        if (!document_ || !QRect(QPoint(), document_->canvasSize).contains(point)) return;
        // Not while a stroke or the palette is busy, as on the Mac (canEditPalette).
        if (session_.isPainting()) return;
        const auto sampled = session_.sampleCompositeColor(QPointF(point) + QPointF(.5, .5));
        if (!sampled) return;
        session_.setForegroundColor(*sampled);
        refreshPaletteSwatches();
    });
    canvas_->setPaletteForeground(session_.foregroundColor());
    createActions();
    quickFileMenu_ = new QMenu(menuRestoreButton_);
    quickFileMenu_->setObjectName(QStringLiteral("quickFileMenu"));
    quickFileMenu_->setTitle(tr("Application menu"));
    if (QAction *open = findChild<QAction *>(QStringLiteral("commandOpen"))) quickFileMenu_->addAction(open);
    quickFileMenu_->addSeparator();
    if (QAction *save = findChild<QAction *>(QStringLiteral("commandSave"))) quickFileMenu_->addAction(save);
    if (QAction *saveAs = findChild<QAction *>(QStringLiteral("commandSaveAs"))) quickFileMenu_->addAction(saveAs);
    auto *quickExportMenu = quickFileMenu_->addMenu(tr("Export"));
    quickExportMenu->setObjectName(QStringLiteral("quickExportMenu"));
    if (QAction *png = findChild<QAction *>(QStringLiteral("commandExportPng"))) quickExportMenu->addAction(png);
    if (QAction *as = findChild<QAction *>(QStringLiteral("commandExportAs"))) quickExportMenu->addAction(as);
    quickFileMenu_->addSeparator();
    // Reuse the same menus and actions so shortcuts, enabled states, and dynamic
    // command labels remain identical with the menu bar shown or hidden.
    for (QAction *category : menuBar()->actions())
        if (QMenu *menu = category->menu()) quickFileMenu_->addMenu(menu);
    quickFileMenu_->addSeparator();
    if (QAction *showMenuBar = findChild<QAction *>(QStringLiteral("showMenuBar"))) {
        quickFileMenu_->addAction(showMenuBar);
        connect(menuRestoreButton_, &QToolButton::clicked, showMenuBar, [showMenuBar] { showMenuBar->toggle(); });
    }
    menuRestoreButton_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(menuRestoreButton_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        Q_UNUSED(pos);
        if (isMenuBarVisible()) return;
        if (quickFileMenu_) {
            quickFileMenu_->popup(menuRestoreButton_->mapToGlobal(QPoint(0, menuRestoreButton_->height() + 4)));
        }
    });
    qApp->installEventFilter(this);
    connect(qApp, &QApplication::focusChanged, this, [this] { updateCommandStates(); });
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] { updateCommandStates(); });
    statusBar()->hide();
    refreshTitle();
    updateInspector();
    autosaveTimer_ = new QTimer(this);
    autosaveTimer_->setInterval(60000);
    connect(autosaveTimer_, &QTimer::timeout, this, &MainWindow::autosave);
    autosaveTimer_->start();
    for (QAction *item : findChildren<QAction *>()) if (!item->objectName().isEmpty()) commandActions_.insert(item->objectName(), item);
    QTimer::singleShot(0, this, &MainWindow::offerRecovery);
}

MainWindow::~MainWindow()
{
    if (qApp) {
        qApp->removeEventFilter(this);
        QObject::disconnect(qApp, nullptr, this, nullptr);
    }
    if (auto *cb = QGuiApplication::clipboard()) {
        QObject::disconnect(cb, nullptr, this, nullptr);
    }
}

void MainWindow::beginPersistentTransform(const QString &name)
{
    if (!document_ || transformOriginalDocument_) return;
    transformOriginalDocument_ = *document_;
    session_.beginEdit(name);
    canvas_->setPersistentTransform(true);
    updateTransformButtons();
}

void MainWindow::finishPersistentTransform(bool apply)
{
    if (!transformOriginalDocument_ || !document_) return;
    // A distortion dragged out inside the transform is part of it: applied with it, dropped with it.
    canvas_->resolvePendingDistortion(apply);
    if (!apply) *document_ = *transformOriginalDocument_;
    session_.endEdit();
    transformOriginalDocument_.reset();
    canvas_->setPersistentTransform(false);
    updateTransformButtons();
    syncDocumentViews();
}

void MainWindow::updateTransformButtons()
{
    const bool enabled = canvasPendingTransform_ || transformOriginalDocument_.has_value();
    // Shown only while an edit waits for them (typed values, a distortion, a crop box), as mac does: ghosted buttons read
    // as if something were pending.
    const bool toolUsesThem = canvas_ && (canvas_->tool() == CanvasWidget::Tool::Move || canvas_->tool() == CanvasWidget::Tool::Crop);
    if (transformApply_) { transformApply_->setEnabled(enabled); transformApply_->setVisible(enabled && toolUsesThem); }
    if (transformCancel_) { transformCancel_->setEnabled(enabled); transformCancel_->setVisible(enabled && toolUsesThem); }
}

void MainWindow::previewGradient(const QPointF &start, const QPointF &end, bool radial,
                                 bool foregroundTransparent, bool reversed, double opacity)
{
    Layer *active = session_.activeLayer();
    if (!document_ || !active || active->group) return;
    const bool mask = session_.isMaskSelected();
    if (gradientTarget_ && (*gradientTarget_ != active->id || gradientMaskTarget_ != mask)) finishGradient(true);
    if (!gradientTarget_) {
        gradientTarget_ = active->id;
        gradientMaskTarget_ = mask;
        gradientOriginal_ = *active;
        session_.beginEdit(mask ? tr("Gradient Mask") : tr("Gradient"));
    }
    auto it = std::find_if(document_->layers.begin(), document_->layers.end(), [this](const Layer &layer) {
        return gradientTarget_ && layer.id == *gradientTarget_;
    });
    if (it == document_->layers.end() || !gradientOriginal_) { finishGradient(false); return; }
    *it = *gradientOriginal_;
    document_->activeLayerId = it->id;
    session_.applyGradient(start, end, session_.paletteColor(false), session_.paletteColor(true), radial,
                           foregroundTransparent, reversed, opacity);
    syncDocumentViews();
}

void MainWindow::finishGradient(bool commit)
{
    if (!gradientTarget_) return;
    if (!commit && document_ && gradientOriginal_) {
        const auto it = std::find_if(document_->layers.begin(), document_->layers.end(), [this](const Layer &layer) {
            return layer.id == *gradientTarget_;
        });
        if (it != document_->layers.end()) *it = *gradientOriginal_;
    }
    session_.endEdit();
    gradientOriginal_.reset();
    gradientTarget_.reset();
    syncDocumentViews();
}

void MainWindow::cycleSmearMode()
{
    if (!smearMode_) return;
    const int count = smearMode_->count();
    if (count > 0) {
        smearMode_->setCurrentIndex((smearMode_->currentIndex() + 1) % count);
        updateSmearStatusHint();
    }
}

void MainWindow::cycleToolMode()
{
    if (!canvas_) return;
    switch (canvas_->tool()) {
    case CanvasWidget::Tool::Marquee:
        canvas_->toggleMarqueeKind();
        break;
    case CanvasWidget::Tool::Wand:
        canvas_->toggleWandMode();
        break;
    case CanvasWidget::Tool::Lasso:
        canvas_->toggleLassoKind();
        break;
    case CanvasWidget::Tool::Shape:
        canvas_->toggleShapeKind();
        break;
    case CanvasWidget::Tool::Blur:
        cycleSmearMode();
        break;
    default:
        break;
    }
}

void MainWindow::updateBlurRadiusVisibility()
{
    // Blur has a Radius of its own, apart from Strength; Liquify and Smudge have none.
    const bool visible = canvas_ && smearMode_ && canvas_->tool() == CanvasWidget::Tool::Blur && smearMode_->currentIndex() == 1;
    blurRadiusLabel_->setVisible(visible); blurRadiusField_->setVisible(visible);
}

// What the active tool does, in the status bar: the gestures and keys that are not visible anywhere else.
void MainWindow::updateToolHint()
{
    if (!statusHint_ || !canvas_) return;
    QString hint;
    switch (canvas_->tool()) {
    case CanvasWidget::Tool::Move: hint = tr("Drag to move · Handles to resize · Circle to rotate · Ctrl-drag a handle to distort · 1–0 layer opacity"); break;
    case CanvasWidget::Tool::Marquee: hint = tr("Drag a box · Shift adds · Alt subtracts · Shift squares it · Move inside to reposition"); break;
    case CanvasWidget::Tool::Lasso: hint = tr("Drag to draw freehand · Shift adds · Alt subtracts · Esc clears the outline"); break;
    case CanvasWidget::Tool::Wand: hint = tr("Click to select by color · Shift adds · Alt subtracts · Tab switches Wand and Object"); break;
    case CanvasWidget::Tool::Crop: if (canvas_->visibleCropCorners()) { hint = tr("Drag each corner onto the edge of something square · Drag inside to move · Enter applies · Esc cancels"); break; }
        hint = tr("Drag a crop box · Alt crops from the center · Enter applies · Esc cancels"); break;
    case CanvasWidget::Tool::Brush: case CanvasWidget::Tool::Eraser:
        hint = tr("Drag to paint · [ ] size · Shift-[ ] hardness · 1–0 opacity · Shift-click draws a line · Alt-click picks a color"); break;
    case CanvasWidget::Tool::Healing: hint = tr("Drag over a blemish to heal it · [ ] size · Shift-click joins strokes"); break;
    case CanvasWidget::Tool::Clone: hint = tr("Alt-click to set the source, then paint · [ ] size · Aligned keeps the offset"); break;
    case CanvasWidget::Tool::Blur: updateSmearStatusHint(); return;
    case CanvasWidget::Tool::Gradient: hint = tr("Drag to draw a gradient · Drag its ends to adjust · Enter applies · Esc cancels"); break;
    case CanvasWidget::Tool::Shape: hint = tr("Drag to draw a shape · Shift constrains · Shift-U changes the shape · Alt draws from the center"); break;
    case CanvasWidget::Tool::Text: hint = tr("Click for point text, drag for a paragraph box · Alt-Up/Down changes leading · Esc finishes"); break;
    case CanvasWidget::Tool::Eyedropper: hint = tr("Click to pick a color · Alt-click in a painting tool does the same"); break;
    case CanvasWidget::Tool::Hand: hint = tr("Drag to pan · Space pans from any tool"); break;
    case CanvasWidget::Tool::Zoom: hint = tr("Click to zoom in · Alt-click to zoom out · Drag to zoom continuously"); break;
    default: return;
    }
    statusHint_->setText(hint);
}

void MainWindow::updateSmearStatusHint()
{
    if (!statusHint_ || !canvas_ || canvas_->tool() != CanvasWidget::Tool::Blur) return;
    const int mode = smearMode_ ? smearMode_->currentIndex() : 0;
    const QString actionHint = (mode == 1) ? tr("Drag to soften")
                             : (mode == 2) ? tr("Drag to smudge")
                             : tr("Drag to push pixels");
    statusHint_->setText(tr("%1 · [ ] size · Shift-[ ] hardness · 1–0 strength · Space to pan").arg(actionHint));
}

void MainWindow::refreshPaletteSwatches()
{
    if (!foregroundSwatch_ || !backgroundSwatch_) return;
    const QColor fg = session_.paletteColor(false), bg = session_.paletteColor(true);
    const auto paint = [](QLabel *swatch, const QColor &color) {
        swatch->setStyleSheet(QStringLiteral("background:%1;border:1px solid #8c8c8c;border-radius:4px;").arg(color.name(QColor::HexRgb)));
    };
    // Only a change of colour redraws a pending gradient: syncing the document views calls this too.
    const bool changed = foregroundSwatch_->property("shownColor").value<QColor>() != fg
                      || backgroundSwatch_->property("shownColor").value<QColor>() != bg;
    foregroundSwatch_->setProperty("shownColor", fg); backgroundSwatch_->setProperty("shownColor", bg);
    if (changed) { paint(foregroundSwatch_, fg); paint(backgroundSwatch_, bg); }
    if (changed) updateTypeBar();
    if (canvas_) {
        canvas_->setPaletteForeground(session_.foregroundColor());
        if (changed) canvas_->refreshPendingGradient();
    }
    const bool onMask = session_.isMaskSelected() && canvas_
        && (canvas_->tool() == CanvasWidget::Tool::Brush || canvas_->tool() == CanvasWidget::Tool::Eraser);
    if (auto *control = findChild<SegmentedControl *>(QStringLiteral("maskPaintControl"))) {
        control->setVisible(onMask);
        const QSignalBlocker blocker(control);
        control->setCurrentIndex(session_.maskPaintWhite() ? 1 : 0);
    }
}

void MainWindow::openColorPicker(bool background)
{
    if (session_.isPainting()) return;
    // A mask only has black and white: the swatches offer those (mac's Mask foreground/background popover).
    if (session_.isMaskSelected()) {
        QMenu menu(this);
        menu.setObjectName(QStringLiteral("maskPaletteMenu"));
        menu.addSection(background ? tr("Mask background") : tr("Mask foreground"));
        QAction *black = menu.addAction(tr("Black · Hide")), *white = menu.addAction(tr("White · Reveal"));
        QWidget *swatch = background ? static_cast<QWidget *>(backgroundSwatch_) : foregroundSwatch_;
        const QAction *chosen = menu.exec(swatch->mapToGlobal(QPoint(0, swatch->height())));
        if (chosen == black || chosen == white) {
            session_.setPaletteColor(chosen == white ? QColor(Qt::white) : QColor(Qt::black), background);
            refreshPaletteSwatches();
        }
        return;
    }
    // Captured before the picker switches the canvas to the Eyedropper, while the text is still being edited.
    const QPointer<InlineTextEditor> textEditor = background ? nullptr : inlineTextEditor();
    const QColor startingColor = textEditor ? textEditor->colorAtSelection()
        : background ? session_.backgroundColor() : session_.foregroundColor();
    if (colorPicker_) {
        // With the picker open, a click on the foreground or background swatch samples its color, as the canvas does;
        // the palette is as it was until OK (mac 60a4f9c). One picker for the app (mac 096dbe2).
        colorPicker_->setCurrentColor(startingColor);
        colorPicker_->raise();
        colorPicker_->activateWindow();
        return;
    }

    auto *picker = new ColorPickerDialog(startingColor, this);
    picker->setObjectName(QStringLiteral("paletteColorPicker"));
    picker->setWindowTitle(background ? tr("Color Picker (Background Color)") : tr("Color Picker (Foreground Color)"));
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setWindowModality(Qt::NonModal);
    colorPicker_ = picker;
    colorPickerBackground_ = background;
    colorPickerPreviousTool_ = int(canvas_->tool());
    canvas_->setTool(CanvasWidget::Tool::Eyedropper);   // the text being edited stays open: see the toolChanged handler

    // Keep edits provisional until OK. While the non-modal picker is open the
    // canvas remains clickable and feeds its composited color into the picker.
    colorSampleOverride_ = [this](const QPoint &point) {
        if (!colorPicker_ || !document_ || !QRect(QPoint(), document_->canvasSize).contains(point)) return;
        const QColor sampled = LayerRenderer::flattened(*document_, RenderPurpose::Display).pixelColor(point);
        if (sampled.isValid() && sampled.alpha() != 0) colorPicker_->setCurrentColor(sampled.toRgb());
    };
    // With text being edited, the foreground color is the color of the selected letters (all the text when nothing
    // is selected): the picker previews on them, and Cancel takes the preview back.
    if (textEditor) {
        connect(picker, &ColorPickerDialog::currentColorChanged, textEditor, [textEditor](const QColor &color) {
            textEditor->previewLetterFormat([textEditor, color] { textEditor->applyColor(color.toRgb()); });
        });
    }
    connect(picker, &QDialog::finished, this, [this, picker, textEditor](int result) {
        colorPickerPosition_ = picker->pos();
        if (textEditor) {
            textEditor->endPreview(false);
            if (result == QDialog::Accepted) textEditor->applyColor(picker->currentColor().toRgb());
            textEditor->setFocus(Qt::OtherFocusReason);   // sampling from the canvas took the keys from the text
        }
        if (result == QDialog::Accepted) {
            const QColor color = picker->currentColor().toRgb();
            if (colorPickerBackground_) session_.setBackgroundColor(color); else session_.setForegroundColor(color);
            refreshPaletteSwatches();
        }
        colorSampleOverride_ = {};
        if (colorPickerPreviousTool_ >= 0) canvas_->setTool(CanvasWidget::Tool(colorPickerPreviousTool_));
        colorPickerPreviousTool_ = -1;
        colorPicker_.clear();
    });
    picker->show();
    if (colorPickerPosition_) picker->move(*colorPickerPosition_);
}

// When the active layer can't take paint, says why beside the pointer, as Photoshop does, and reports it refused
// (mac brushError = paintRefusal).
static bool refusePaint(const EditorSession &session, QWidget *anchor)
{
    if (session.canPaint()) return false;
    const QString reason = session.paintRefusal();
    if (!reason.isEmpty()) QToolTip::showText(QCursor::pos(), reason, anchor, QRect(), 5000);
    return true;
}

void MainWindow::createActions()
{
    // Let the themed font and padding determine the bar's height.
    menuBar()->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *file = menuBar()->addMenu(tr("&File"));
    auto *newAction = file->addAction(tr("&New Canvas…"));
    newAction->setShortcut(QKeySequence::New);
    connect(newAction, &QAction::triggered, this, &MainWindow::newProject);
    auto *open = file->addAction(tr("&Open Project…"));
    open->setObjectName(QStringLiteral("commandOpen"));
    open->setShortcut(QKeySequence::Open);
    connect(open, &QAction::triggered, this, &MainWindow::chooseProject);
    openRecentMenu_ = file->addMenu(tr("Open &Recent"));
    openRecentMenu_->setObjectName(QStringLiteral("menuOpenRecent"));
    connect(openRecentMenu_, &QMenu::aboutToShow, this, &MainWindow::rebuildOpenRecentMenu);
    rebuildOpenRecentMenu();
    auto *importAction = file->addAction(tr("&Import…"));
    connect(importAction, &QAction::triggered, this, &MainWindow::importImages);
    auto *importFolder=file->addAction(tr("Import Folder as Layers…"));importFolder->setObjectName(QStringLiteral("cmdImportFolder"));
    connect(importFolder,&QAction::triggered,this,[this]{const QString folder=QFileDialog::getExistingDirectory(this,tr("Import Folder as Layers"));if(!folder.isEmpty())importImageFiles({folder});});
    auto *save = file->addAction(tr("&Save"));
    save->setObjectName(QStringLiteral("commandSave"));
    save->setShortcut(QKeySequence::Save);
    connect(save, &QAction::triggered, this, [this]() { saveProject(false); });
    auto *saveAs = file->addAction(tr("Save &As…"));
    saveAs->setObjectName(QStringLiteral("commandSaveAs"));
    saveAs->setShortcut(QKeySequence::SaveAs);
    connect(saveAs, &QAction::triggered, this, [this]() { saveProjectAs(false); });
    // As on macOS 1.7: Export PNG… goes straight to a file, Export As… (Ctrl+Alt+Shift+S, Photoshop's long-standing Save
    // for Web; its newer Ctrl+Alt+Shift+W works too) sizes and previews any format, starting on the one last used.
    auto *exportAction = file->addAction(tr("Export &PNG…"));
    exportAction->setObjectName(QStringLiteral("commandExportPng"));
    exportAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E));
    connect(exportAction, &QAction::triggered, this, [this] { exportPng(false); });
    auto *exportAsAction = file->addAction(tr("Export &As…"));
    exportAsAction->setObjectName(QStringLiteral("commandExportAs"));
    exportAsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_S));
    connect(exportAsAction, &QAction::triggered, this, [this] { exportAsDialog(false); });
    // Ctrl+Alt+Shift+W opens it too, unless the person has given the combination to another command.
    auto *exportAsAlternate = new QShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_W), this);
    exportAsAlternate->setObjectName(QStringLiteral("exportAsAlternateShortcut"));
    connect(exportAsAlternate, &QShortcut::activated, this, [this, exportAsAction] {
        const QKeySequence chord(Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_W);
        for (QAction *action : findChildren<QAction *>()) if (action->shortcuts().contains(chord)) return;
        if (exportAsAction->isEnabled()) exportAsAction->trigger();
    });
    file->addSeparator();
    auto *closeProject = file->addAction(tr("&Close Project"));
    closeProject->setShortcut(QKeySequence::Close);
    connect(closeProject, &QAction::triggered, this, [this] { closeTab(currentTab_); });
    file->addSeparator();
    auto *quit = file->addAction(tr("&Quit"));
    quit->setShortcut(QKeySequence::Quit);
    quit->setObjectName(QStringLiteral("commandQuit"));
    // QApplication::quit() sends no close events, so unsaved tabs would be dropped without asking; closing the window
    // runs closeEvent, which asks about each modified tab (mac applicationShouldTerminate -> confirmQuit).
    connect(quit, &QAction::triggered, this, &QWidget::close);

    auto *edit = menuBar()->addMenu(tr("&Edit"));
    auto *undo = edit->addAction(tr("&Undo")); undo->setShortcut(QKeySequence::Undo);
    auto *redo = edit->addAction(tr("&Redo")); redo->setShortcut(QKeySequence::Redo);
    undo->setObjectName(QStringLiteral("commandUndo")); redo->setObjectName(QStringLiteral("commandRedo"));
    connect(undo, &QAction::triggered, this, [this] {
        if (dispatchTextEditCommand(TextEditCommand::Undo)) return;
        // While text is open its own history answers, never the document's.
        if (auto *editor = inlineTextEditor()) { editor->undo(); return; }
        // Like Photoshop, the first Undo discards a pending gradient (mac EditorSession.undo).
        if (canvas_->hasPendingGradient()) { canvas_->resolvePendingGradient(false); return; }
        session_.undo(); syncDocumentViews();
    });
    connect(redo, &QAction::triggered, this, [this] {
        if (dispatchTextEditCommand(TextEditCommand::Redo)) return;
        if (auto *editor = inlineTextEditor()) { editor->redo(); return; }
        session_.redo(); syncDocumentViews();
    });
    edit->addSeparator();
    auto *cut = edit->addAction(tr("Cu&t")); cut->setShortcut(QKeySequence::Cut);
    auto *copy = edit->addAction(tr("&Copy")); copy->setShortcut(QKeySequence::Copy);
    auto *copyMerged = edit->addAction(tr("Copy Merged")); copyMerged->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C));
    auto *paste = edit->addAction(tr("&Paste")); paste->setShortcut(QKeySequence::Paste);
    cut->setObjectName(QStringLiteral("commandCut")); copy->setObjectName(QStringLiteral("commandCopy")); copyMerged->setObjectName(QStringLiteral("commandCopyMerged")); paste->setObjectName(QStringLiteral("commandPaste"));
    connect(cut, &QAction::triggered, this, [this] { if (!dispatchTextEditCommand(TextEditCommand::Cut)) cutPixels(); });
    connect(copy, &QAction::triggered, this, [this] { if (!dispatchTextEditCommand(TextEditCommand::Copy)) copyPixels(false); });
    connect(copyMerged, &QAction::triggered, this, [this] { copyPixels(true); });
    connect(paste, &QAction::triggered, this, [this] { if (!dispatchTextEditCommand(TextEditCommand::Paste)) pastePixels(); });
    edit->addSeparator();
    auto *duplicate = edit->addAction(tr("Duplicate Layer / Layer via Copy")); duplicate->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_J));
    auto *remove = edit->addAction(tr("Delete Layer")); remove->setShortcut(QKeySequence::Delete);
    duplicate->setObjectName(QStringLiteral("commandDuplicate")); remove->setObjectName(QStringLiteral("commandDelete"));
    connect(duplicate, &QAction::triggered, this, &MainWindow::layerViaCopy);
    connect(remove, &QAction::triggered, this, [this] {
        if (dispatchTextEditCommand(TextEditCommand::Delete)) return;
        if (document_ && document_->selection) session_.clearSelectedPixels();
        else if (session_.isMaskSelected()) session_.deleteLayerMask();
        else { deleteLayersWithMaskChoice(); return; }
        syncDocumentViews();
    });
    auto *fill = edit->addAction(tr("Fill…")); fill->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F5));
    connect(fill, &QAction::triggered, this, [this] {
        const QColor color = ColorPickerDialog::getColor(session_.foregroundColor(), this, tr("Color Picker (Fill)"));
        if (refusePaint(session_, canvas_)) return;
        if (color.isValid() && session_.fillSelection(color)) syncDocumentViews();
    });
    auto *fillForeground = new QAction(tr("Fill with Foreground Color"), this); fillForeground->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Backspace));
    auto *fillBackground = new QAction(tr("Fill with Background Color"), this); fillBackground->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backspace));
    connect(fillForeground, &QAction::triggered, this, [this] { if (dispatchTextEditCommand(TextEditCommand::DeleteWordBackward)) return; if (refusePaint(session_, canvas_)) return; if (session_.fillSelection(session_.paletteColor(false))) syncDocumentViews(); });
    connect(fillBackground, &QAction::triggered, this, [this] { if (dispatchTextEditCommand(TextEditCommand::DeleteToBeginning)) return; if (refusePaint(session_, canvas_)) return; if (session_.fillSelection(session_.paletteColor(true))) syncDocumentViews(); });
    edit->addAction(fillForeground);
    edit->addAction(fillBackground);
    auto *clearPixels = edit->addAction(tr("Clear Selection Pixels"));
    connect(clearPixels, &QAction::triggered, this, [this] { if (refusePaint(session_, canvas_)) return; if (session_.clearSelectedPixels()) syncDocumentViews(); });
    auto *contentFill = edit->addAction(tr("Content-Aware Fill…"));
    contentFill->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Delete));
    contentFill->setObjectName(QStringLiteral("commandContentAwareFill"));
    contentFill->setProperty("needsCommittedText", true);
    connect(contentFill, &QAction::triggered, this, &MainWindow::contentAwareFillDialog);
    auto *transformSelection = edit->addAction(tr("Free Transform"));
    transformSelection->setObjectName(QStringLiteral("commandTransform"));
    transformSelection->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    connect(transformSelection, &QAction::triggered, this, [this] {
        // Cmd-T transforms the selected pixels when there is a selection, else the layer: its box waits for Apply (Return)
        // or Cancel (Escape), with the Move tool chosen (mac EditorSession.transformCommand / beginTransform).
        if (session_.hasFloatingSelection()) { session_.commitSelectionTransform(); syncDocumentViews(); return; }
        if (transformOriginalDocument_ || !document_) return;
        if (document_->selection && session_.beginSelectionTransform()) { canvas_->setTool(CanvasWidget::Tool::Move); syncDocumentViews(); return; }
        if (!session_.activeLayer()) return;
        canvas_->resolvePendingCrop(false);
        canvas_->setTool(CanvasWidget::Tool::Move);
        beginPersistentTransform(session_.isMaskSelected() ? QStringLiteral("Transform Layer Mask") : QStringLiteral("Transform Layer"));
        canvas_->setFocus();
    });

    edit->addSeparator();
    auto *keyboardShortcuts = edit->addAction(tr("Keyboard Shortcuts…"));
    keyboardShortcuts->setObjectName(QStringLiteral("commandKeyboardShortcuts"));
    connect(keyboardShortcuts, &QAction::triggered, this, &MainWindow::keyboardShortcutsDialog);
    // Settings (mac 1.9.3): Appearance, MCP control, Shortcuts and Updates.
    auto *settingsAction = edit->addAction(tr("Settings…"));
    settingsAction->setObjectName(QStringLiteral("commandSettings"));
    settingsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    connect(settingsAction, &QAction::triggered, this, [this] { showSettings(); });

    auto *layerMenuActions = menuBar()->addMenu(tr("&Layer"));
    auto *newLayerAction = layerMenuActions->addAction(tr("New &Layer")); newLayerAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N));
    auto *newGroupAction = layerMenuActions->addAction(tr("New &Folder"));
    newLayerAction->setObjectName(QStringLiteral("commandNewLayer")); newGroupAction->setObjectName(QStringLiteral("commandNewFolder"));
    connect(newLayerAction, &QAction::triggered, this, [this] { session_.addBlankLayer(); syncDocumentViews(); });
    connect(newGroupAction, &QAction::triggered, this, [this] { session_.addGroup(); syncDocumentViews(); });
    auto *groupLayers = layerMenuActions->addAction(tr("Group Selected Layers")); groupLayers->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_G));
    auto *ungroupLayers = layerMenuActions->addAction(tr("Ungroup Layers")); ungroupLayers->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G));
    ungroupLayers->setObjectName(QStringLiteral("commandUngroupLayers"));
    connect(ungroupLayers, &QAction::triggered, this, [this] { if (transformOriginalDocument_) finishPersistentTransform(true); session_.ungroupLayers(); syncDocumentViews(); });
    auto *moveOut = layerMenuActions->addAction(tr("Move Out of Folder"));
    auto *renameLayer = layerMenuActions->addAction(tr("Rename Layer…"));
    auto *toggleVisibility = layerMenuActions->addAction(tr("Show/Hide Layer"));
    groupLayers->setObjectName(QStringLiteral("commandGroupLayers")); moveOut->setObjectName(QStringLiteral("commandMoveOut"));
    renameLayer->setObjectName(QStringLiteral("commandRenameLayer")); toggleVisibility->setObjectName(QStringLiteral("commandVisibility"));
    connect(groupLayers, &QAction::triggered, this, [this] { session_.groupSelectedLayers(); syncDocumentViews(); });
    connect(moveOut, &QAction::triggered, this, [this] { if (session_.moveActiveLayerOutOfGroup()) syncDocumentViews(); });
    connect(renameLayer, &QAction::triggered, this, [this] { if (layerView_->currentIndex().isValid()) layerView_->edit(layerView_->currentIndex()); });
    connect(toggleVisibility, &QAction::triggered, this, [this] { if (session_.activeLayer()) { session_.toggleSelectedLayersVisibility(); syncDocumentViews(); } });
    layerMenuActions->addSeparator();
    auto *merge = layerMenuActions->addAction(tr("Merge Layers")); merge->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_E));
    merge->setObjectName(QStringLiteral("commandMerge"));
    connect(merge, &QAction::triggered, this, [this] { if (session_.mergeLayers()) syncDocumentViews(); });
    auto *moveUp = layerMenuActions->addAction(tr("Move Layer Up")); moveUp->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketRight));
    auto *moveDown = layerMenuActions->addAction(tr("Move Layer Down")); moveDown->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_BracketLeft));
    moveUp->setObjectName(QStringLiteral("commandMoveUp")); moveDown->setObjectName(QStringLiteral("commandMoveDown"));
    connect(moveUp, &QAction::triggered, this, [this] { if(session_.canMoveActiveLayer(1)){session_.moveActiveLayer(1);syncDocumentViews();} });
    connect(moveDown, &QAction::triggered, this, [this] { if(session_.canMoveActiveLayer(-1)){session_.moveActiveLayer(-1);syncDocumentViews();} });
    // As in the Layers panel's menu: whichever would change a selected layer, both for a mix (mac de0a43d).
    auto *toSixteen = layerMenuActions->addAction(tr("Convert to 16-Bit")); toSixteen->setObjectName(QStringLiteral("commandConvert16"));
    auto *toEight = layerMenuActions->addAction(tr("Convert to 8-Bit")); toEight->setObjectName(QStringLiteral("commandConvert8"));
    connect(toSixteen, &QAction::triggered, this, [this] { finishPendingCanvasEdits(); if (session_.convertLayers(true)) syncDocumentViews(); });
    connect(toEight, &QAction::triggered, this, [this] { finishPendingCanvasEdits(); if (session_.convertLayers(false)) syncDocumentViews(); });
    connect(layerMenuActions, &QMenu::aboutToShow, this, [this, toSixteen, toEight] {
        const bool sixteen = session_.canConvertToSixteenBit(), eight = session_.canConvertToEightBit();
        toSixteen->setVisible(sixteen || !eight); toSixteen->setEnabled(sixteen); toEight->setVisible(eight);
    });
    layerMenuActions->addSeparator();
    auto *flipLayerH = layerMenuActions->addAction(tr("Flip Layer Horizontal")); auto *flipLayerV = layerMenuActions->addAction(tr("Flip Layer Vertical"));
    connect(flipLayerH, &QAction::triggered, this, [this] { if(session_.flipLayers(true))syncDocumentViews(); });
    connect(flipLayerV, &QAction::triggered, this, [this] { if(session_.flipLayers(false))syncDocumentViews(); });
    // Layer › Align and Distribute (mac 4ae432b), after the flips.
    auto *alignMenu = layerMenuActions->addMenu(tr("Align")); alignMenu->menuAction()->setObjectName(QStringLiteral("commandAlignMenu"));
    for (LayerAlignment a : allLayerAlignments)
        connect(alignMenu->addAction(layerAlignmentName(a)), &QAction::triggered, this, [this, a] { finishPendingCanvasEdits(); if (session_.alignLayers(a)) syncDocumentViews(); });
    auto *distributeMenu = layerMenuActions->addMenu(tr("Distribute")); distributeMenu->menuAction()->setObjectName(QStringLiteral("commandDistributeMenu"));
    for (LayerDistribution d : allLayerDistributions)
        connect(distributeMenu->addAction(layerDistributionName(d)), &QAction::triggered, this, [this, d] { finishPendingCanvasEdits(); if (session_.distributeLayers(d)) syncDocumentViews(); });
    connect(layerMenuActions, &QMenu::aboutToShow, this, [this, alignMenu, distributeMenu] {
        alignMenu->setEnabled(session_.canAlignLayers()); distributeMenu->setEnabled(session_.canDistributeLayers());
    });
    auto *clipping = layerMenuActions->addAction(tr("Create/Release Clipping Mask"));
    clipping->setObjectName(QStringLiteral("commandClipping"));
    clipping->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_G));
    connect(clipping, &QAction::triggered, this, [this] { if (session_.toggleSelectedClipping()) syncDocumentViews(); });
    auto *maskMenu = layerMenuActions->addMenu(tr("Layer Mask"));
    auto *revealMask = maskMenu->addAction(tr("Reveal All"));
    auto *hideMask = maskMenu->addAction(tr("Hide All"));
    auto *revealSelectionMask = maskMenu->addAction(tr("Reveal Selection"));
    auto *hideSelectionMask = maskMenu->addAction(tr("Hide Selection"));
    auto *toggleMask = maskMenu->addAction(tr("Enable/Disable"));
    auto *linkMask = maskMenu->addAction(tr("Link/Unlink from Layer"));
    auto *invertMask = maskMenu->addAction(tr("Invert Mask"));
    auto *loadMask = maskMenu->addAction(tr("Load as Selection"));
    // The mask by itself on the canvas, as Alt-clicking its thumbnail shows it.
    auto *viewMaskAlone = maskMenu->addAction(tr("View Mask Alone")); viewMaskAlone->setObjectName(QStringLiteral("commandViewMaskAlone"));
    auto *deleteMask = maskMenu->addAction(tr("Delete Mask"));
    connect(revealMask, &QAction::triggered, this, [this] { if (session_.addLayerMask(true, false)) syncDocumentViews(); });
    connect(hideMask, &QAction::triggered, this, [this] { if (session_.addLayerMask(false, false)) syncDocumentViews(); });
    connect(revealSelectionMask, &QAction::triggered, this, [this] { if (session_.addLayerMask(true, true)) syncDocumentViews(); });
    connect(hideSelectionMask, &QAction::triggered, this, [this] { if (session_.addLayerMask(false, true)) syncDocumentViews(); });
    connect(toggleMask, &QAction::triggered, this, [this] { if (session_.toggleLayerMask()) syncDocumentViews(); });
    connect(linkMask, &QAction::triggered, this, [this] { if (session_.toggleMaskLink()) syncDocumentViews(); });
    connect(invertMask, &QAction::triggered, this, [this] { if (session_.invertLayerMask()) syncDocumentViews(); });
    connect(loadMask, &QAction::triggered, this, [this] { if (session_.loadMaskAsSelection()) syncDocumentViews(false); });
    connect(deleteMask, &QAction::triggered, this, [this] { if (session_.deleteLayerMask()) syncDocumentViews(); });
    connect(viewMaskAlone, &QAction::triggered, this, [this] {
        const Layer *layer = session_.activeLayer();
        if (!layer || layer->mask.isNull()) return;
        session_.toggleMaskAlone(layer->id);
        layerModel_->setMaskAlone(session_.maskAloneLayerId());
        syncDocumentViews(false);
        canvas_->invalidateDocument(); canvas_->update();
    });
    auto *adjustments = new QMenu(tr("New Adjustment Layer"), this);
    adjustments->menuAction()->setObjectName(QStringLiteral("commandNewAdjustment"));
    // `part` 0 is the whole menu (the menu bar's), 1 the Image menu's adjustments only, 2 the Filter menu's filters only.
    auto fillAdjustmentsMenu = [this](QMenu *adjustments, int part) {
        adjustments->clear();
        // The Image menu's adjustments, then the Filter menu's filters (mac AdjustmentKind.imageAdjustments, .filters).
        static const QStringList allKinds{
            QStringLiteral("Curves"), QStringLiteral("Levels"), QStringLiteral("Hue/Saturation"),
            QStringLiteral("Black & White"), QStringLiteral("Color Balance"), QStringLiteral("Exposure"),
            QStringLiteral("Gradient Map"), QStringLiteral("Grain"), QStringLiteral("Invert"),
            QStringLiteral("Gaussian Blur"), QStringLiteral("Motion Blur"), QStringLiteral("Progressive Blur"),
            QStringLiteral("Sharpen"), QStringLiteral("Reduce Noise"), QStringLiteral("Add Noise"), QStringLiteral("Vignette"),
            QStringLiteral("Bloom / Glow"), QStringLiteral("RGB Split"), QStringLiteral("Lens Effects"), QStringLiteral("Tonal Contrast")
        };
        bool filters = false, divided = false;
        const QSet<QString> hidden = FilterMenuSettings::hidden();
        for (const QString &kind : allKinds) {
            if (kind == "Gaussian Blur") filters = true;
            // Settings › Filters' hidden ones are left out, but Search Commands lists them, off the menu's own actions.
            if ((part == 1 && filters) || (part == 2 && !filters) || (filters && hidden.contains(kind))) continue;
            if (filters && part == 0 && !divided) { adjustments->addSeparator(); divided = true; }
            if (!session_.canSaveAdjustment(kind)) continue;
            auto *act = adjustments->addAction(QString(kind).replace(QLatin1Char('&'), QStringLiteral("&&")) + (kind == QStringLiteral("Invert") ? QString() : QStringLiteral("…")));
            connect(act, &QAction::triggered, this, [this, kind] { addAdjustmentLayer(kind); });
        }
    };
    connect(adjustments, &QMenu::aboutToShow, this, [adjustments, fillAdjustmentsMenu] { fillAdjustmentsMenu(adjustments, 0); });
    fillAdjustmentsMenu(adjustments, 0);
    // The layers panel's footer has the two halves in two menus, as the menu bar has (mac b611179).
    auto *footerAdjustments = new QMenu(layerMenuButton_), *footerFilters = new QMenu(filterLayerMenuButton_);
    footerAdjustments->setObjectName(QStringLiteral("footerAdjustmentMenu")); footerFilters->setObjectName(QStringLiteral("footerFilterMenu"));
    connect(footerAdjustments, &QMenu::aboutToShow, this, [footerAdjustments, fillAdjustmentsMenu] { fillAdjustmentsMenu(footerAdjustments, 1); });
    connect(footerFilters, &QMenu::aboutToShow, this, [footerFilters, fillAdjustmentsMenu] { fillAdjustmentsMenu(footerFilters, 2); });
    fillAdjustmentsMenu(footerAdjustments, 1); fillAdjustmentsMenu(footerFilters, 2);
    layerMenuActions->addMenu(adjustments);
    auto *editAdjustment = layerMenuActions->addAction(tr("Edit Adjustment…"));
    editAdjustment->setObjectName(QStringLiteral("commandEditAdjustment"));
    connect(editAdjustment, &QAction::triggered, this, [this] {
        const Layer *layer = session_.activeLayer(); if (!layer || layer->adjustment.isEmpty()) return;
        const QString kind = layer->adjustment.value(QStringLiteral("kind")).toString();
        editAdjustmentLayer(kind);
    });
    layerMenuActions->addSeparator();
    auto *layerEffects = layerMenuActions->addAction(tr("Layer Effects…"));
    layerEffects->setObjectName(QStringLiteral("commandLayerEffects"));
    connect(layerEffects, &QAction::triggered, this, [this]() { layerEffectsDialog(); });
    layerMenuActions->addAction(transformSelection);
    layerMenuButton_->setMenu(footerAdjustments);
    filterLayerMenuButton_->setMenu(footerFilters);

    auto *select = menuBar()->addMenu(tr("&Select"));
    auto *selectAll = select->addAction(tr("Select &All")); selectAll->setShortcut(QKeySequence::SelectAll);
    auto *deselect = select->addAction(tr("&Deselect")); deselect->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_D));
    auto *inverse = select->addAction(tr("&Inverse")); inverse->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I));
    auto *selectSubject = select->addAction(tr("Select &Subject")); selectSubject->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_A));
    selectAll->setObjectName(QStringLiteral("commandSelectAll")); deselect->setObjectName(QStringLiteral("commandDeselect"));
    inverse->setObjectName(QStringLiteral("commandInverseSelection")); selectSubject->setObjectName(QStringLiteral("commandSelectSubject"));
    connect(selectAll, &QAction::triggered, this, [this] { if (dispatchTextEditCommand(TextEditCommand::SelectAll)) return; session_.selectAll(); syncDocumentViews(false); });
    connect(deselect, &QAction::triggered, this, [this] { session_.deselect(); syncDocumentViews(false); });
    connect(inverse, &QAction::triggered, this, [this] { session_.invertSelection(); syncDocumentViews(false); });
    connect(selectSubject, &QAction::triggered, this, [this] { selectSubjectAction(); });
    auto *layerPixels = select->addAction(tr("Layer's Pixels"));
    auto *maskPixels = select->addAction(tr("Mask's Black Areas"));
    connect(layerPixels, &QAction::triggered, this, [this] { if (session_.loadLayerAsSelection()) syncDocumentViews(false); });
    connect(maskPixels, &QAction::triggered, this, [this] { if (session_.loadMaskAsSelection()) syncDocumentViews(false); });
    select->addSeparator();
    auto *colorRange = select->addAction(tr("Color Range…")); colorRange->setObjectName(QStringLiteral("commandColorRange"));
    connect(colorRange, &QAction::triggered, this, [this] { colorRangeDialog(); });
    auto *expand = select->addAction(tr("Expand…"));
    auto *contract = select->addAction(tr("Contract…"));
    auto *feather = select->addAction(tr("Feather…")); feather->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F6));
    feather->setObjectName(QStringLiteral("commandFeatherSelection"));
    // The panels start at the amount the bar shares, and set it (mac 9986d12 SelectionAmountSheet); Feather takes up to 250.
    // They share the filter panels' floating window and layout: Amount, scrubbable, with its slider and px field.
    const auto modify = [this](const QString &title, int maximum, const std::function<bool(int)> &apply) {
        QDialog dialog(this);
        dialog.setObjectName(QStringLiteral("selectionAmountPanel"));
        dialog.setWindowTitle(title);
        auto *layout = new QVBoxLayout(&dialog);
        auto *form = new QFormLayout;
        layout->addLayout(form);
        auto *amount = new QSpinBox(&dialog);
        amount->setObjectName(QStringLiteral("selectionAmount"));
        amount->setRange(1, maximum);
        amount->setSuffix(QStringLiteral(" px"));
        amount->setValue(std::clamp(session_.selectionModifyAmount(), 1, maximum));
        addScrubRow(form, tr("Amount"), amount);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        QTimer::singleShot(0, amount, [amount] { amount->setFocus(Qt::OtherFocusReason); amount->selectAll(); });
        if (runFloatingDialog(dialog) != QDialog::Accepted) return;
        session_.setSelectionModifyAmount(amount->value());
        if (selectionAmountField_) { const QSignalBlocker blocker(selectionAmountField_); selectionAmountField_->setValue(amount->value()); }
        if (apply(amount->value())) syncDocumentViews(false);
    };
    connect(expand, &QAction::triggered, this, [this, modify] {
        modify(tr("Expand Selection"), 500, [this](int a) { return session_.expandSelection(a); });
    });
    connect(contract, &QAction::triggered, this, [this, modify] {
        modify(tr("Contract Selection"), 500, [this](int a) { return session_.contractSelection(a); });
    });
    connect(feather, &QAction::triggered, this, [this, modify] {
        modify(tr("Feather Selection"), 250, [this](int a) { return session_.featherSelection(a); });
    });

    auto *image = menuBar()->addMenu(tr("&Image"));
    // The adjustments in the Mac's order (CommandMenu "Image"), then the canvas's commands, then LX's own.
    auto *curves = image->addAction(tr("Curves…")); curves->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_M));
    auto *levels = image->addAction(tr("Levels…")); levels->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_L));
    auto *hueSaturation = image->addAction(tr("Hue/Saturation…")); hueSaturation->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_U));
    auto *blackWhite = image->addAction(tr("Black && White…"));
    auto *colorBalance = image->addAction(tr("Color Balance…"));
    auto *exposure = image->addAction(tr("Exposure…"));
    auto *gradientMap = image->addAction(tr("Gradient Map…"));
    auto *grain = image->addAction(tr("Grain…"));
    auto *invert = image->addAction(tr("&Invert")); invert->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_I));
    connect(levels, &QAction::triggered, this, &MainWindow::levelsDialog);
    connect(exposure, &QAction::triggered, this, &MainWindow::exposureDialog);
    connect(hueSaturation, &QAction::triggered, this, &MainWindow::hueSaturationDialog);
    connect(curves, &QAction::triggered, this, &MainWindow::curvesDialog);
    connect(gradientMap, &QAction::triggered, this, &MainWindow::gradientMapDialog);
    connect(grain, &QAction::triggered, this, &MainWindow::grainDialog);
    image->addSeparator();
    auto *canvasSize = image->addAction(tr("Canvas Size…"));
    canvasSize->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_C));
    auto *imageSize = image->addAction(tr("Image Size…"));
    imageSize->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_I));
    auto *trimAction = image->addAction(tr("Trim…"));
    trimAction->setObjectName(QStringLiteral("imageTrimAction"));
    auto *cropAction = image->addAction(tr("Crop…"));
    cropAction->setObjectName(QStringLiteral("imageCropAction"));
    connect(imageSize, &QAction::triggered, this, &MainWindow::resizeImageDialog);
    connect(canvasSize, &QAction::triggered, this, &MainWindow::resizeCanvasDialog);
    connect(cropAction, &QAction::triggered, this, &MainWindow::cropDialog);
    connect(trimAction, &QAction::triggered, this, &MainWindow::trimDialog);
    image->addSeparator();
    for (bool clockwise : {true,false}) {
        auto *rotate = image->addAction(clockwise ? tr("Rotate Canvas 90° Clockwise") : tr("Rotate Canvas 90° Counterclockwise"));
        rotate->setObjectName(clockwise ? QStringLiteral("cmdRotateClockwise") : QStringLiteral("cmdRotateCounterclockwise"));
        connect(rotate,&QAction::triggered,this,[this,clockwise] { finishPendingCanvasEdits(); if (session_.rotateCanvas(clockwise)) { syncDocumentViews(); canvas_->fitCanvas(); } });
    }
    auto *flipCanvasH = image->addAction(tr("Flip Canvas Horizontal"));
    auto *flipCanvasV = image->addAction(tr("Flip Canvas Vertical"));
    connect(flipCanvasH, &QAction::triggered, this, [this] { finishPendingCanvasEdits(); if (session_.flipCanvas(true)) syncDocumentViews(); });
    connect(flipCanvasV, &QAction::triggered, this, [this] { finishPendingCanvasEdits(); if (session_.flipCanvas(false)) syncDocumentViews(); });
    image->addSeparator();
    auto *flatten = image->addAction(tr("Flatten Image"));
    connect(flatten, &QAction::triggered, this, [this] { if (session_.flattenImage()) syncDocumentViews(); });
    connect(invert, &QAction::triggered, this, [this] {
        // With a mask targeted the command is "Invert Mask" (mac Image menu), limited to the selection like pixels are.
        const bool changed = session_.isMaskSelected() ? session_.invertLayerMask() : session_.invertActiveLayerPixels();
        if (changed) syncDocumentViews();
    });
    invert->setObjectName(QStringLiteral("cmdInvert"));
    connect(blackWhite, &QAction::triggered, this, &MainWindow::blackWhiteDialog);
    connect(colorBalance, &QAction::triggered, this, &MainWindow::colorBalanceDialog);
    auto *filterMenu = menuBar()->addMenu(tr("&Filter"));
    auto *lastFilter=filterMenu->addAction(tr("Last Filter"));lastFilter->setObjectName(QStringLiteral("cmdLastFilter"));
    lastFilter->setShortcut(QKeySequence(Qt::CTRL|Qt::ALT|Qt::Key_F));addAction(lastFilter);
    connect(lastFilter,&QAction::triggered,this,[this]{if(session_.applyLastFilter())syncDocumentViews();});
    connect(filterMenu,&QMenu::aboutToShow,this,[this]{updateCommandStates();});
    filterMenu->addSeparator();
    // mac 7b5ba97: those that can also be adjustment layers, in the New Adjustment Layer menu's order, then the rest in
    // FilterKind order (AdjustmentKind.filters, then Dither, Scanlines, Volumetric Light, Rim Light, Lens Correction,
    // Camera Raw Filter, Remove Background).
    auto *gaussianBlur = filterMenu->addAction(tr("Gaussian Blur…"));
    auto *motionBlur = filterMenu->addAction(tr("Motion Blur…"));
    auto *progressive=filterMenu->addAction(tr("Progressive Blur…"));progressive->setObjectName(QStringLiteral("cmdProgressiveBlur"));progressive->setProperty("needsPixelLayer",true);
    connect(progressive,&QAction::triggered,this,&MainWindow::progressiveBlurDialog);
    auto *sharpenAction = filterMenu->addAction(tr("Sharpen…"));
    sharpenAction->setObjectName(QStringLiteral("cmdSharpen"));
    connect(sharpenAction, &QAction::triggered, this, &MainWindow::sharpenDialog);
    auto *reduceNoiseAction = filterMenu->addAction(tr("Reduce Noise…"));
    reduceNoiseAction->setObjectName(QStringLiteral("cmdReduceNoise"));
    connect(reduceNoiseAction, &QAction::triggered, this, &MainWindow::reduceNoiseDialog);
    auto *noise = filterMenu->addAction(tr("Add Noise…"));
    connect(noise, &QAction::triggered, this, &MainWindow::addNoiseDialog);
    auto *vignetteAction = filterMenu->addAction(tr("Vignette…"));
    auto *bloomGlowAction = filterMenu->addAction(tr("Bloom / Glow…"));
    auto *rgbSplitAction = filterMenu->addAction(tr("RGB Split…"));
    rgbSplitAction->setObjectName("cmdRgbSplit");
    connect(rgbSplitAction, &QAction::triggered, this, [this] { filterLayerDialog("RGB Split"); });
    auto *lensEffectsAction = filterMenu->addAction(tr("Lens Effects…"));
    lensEffectsAction->setObjectName(QStringLiteral("cmdLensEffects"));
    connect(lensEffectsAction, &QAction::triggered, this, &MainWindow::lensEffectsDialog);
    auto *tonalContrastAction = filterMenu->addAction(tr("Tonal Contrast…"));
    filterMenu->addSeparator();
    // mac c3b8e51, 94f2194: Pixelate comes first of these, Retro Print after Dither.
    auto *pixelate = filterMenu->addAction(tr("Pixelate…")); pixelate->setObjectName(QStringLiteral("cmdPixelate")); pixelate->setProperty("needsPixelLayer", true);
    connect(pixelate, &QAction::triggered, this, &MainWindow::pixelateDialog);
    auto *ditherAction = filterMenu->addAction(tr("Dither…"));
    auto *retroPrint = filterMenu->addAction(tr("Retro Print…")); retroPrint->setObjectName(QStringLiteral("cmdRetroPrint")); retroPrint->setProperty("needsPixelLayer", true);
    connect(retroPrint, &QAction::triggered, this, &MainWindow::retroPrintDialog);
    auto *scanlines=filterMenu->addAction(tr("Scanlines…"));scanlines->setObjectName(QStringLiteral("cmdScanlines"));scanlines->setProperty("needsPixelLayer",true);
    connect(scanlines,&QAction::triggered,this,&MainWindow::scanlinesDialog);
    auto *volumetricAction = filterMenu->addAction(tr("Volumetric Light…")); volumetricAction->setObjectName(QStringLiteral("cmdVolumetricLight"));
    connect(volumetricAction, &QAction::triggered, this, &MainWindow::volumetricLightDialog);
    auto *rimAction = filterMenu->addAction(tr("Rim Light…")); rimAction->setObjectName(QStringLiteral("cmdRimLight"));
    connect(rimAction, &QAction::triggered, this, &MainWindow::rimLightDialog);
    for (QAction *item : {volumetricAction, rimAction}) item->setProperty("needsPixelLayer", true);
    auto *lens = filterMenu->addAction(tr("Lens Correction…"));
    connect(lens, &QAction::triggered, this, &MainWindow::lensCorrectionDialog);
    auto *cameraRaw = filterMenu->addAction(tr("Camera Raw Filter…"));
    cameraRaw->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A));
    connect(cameraRaw, &QAction::triggered, this, &MainWindow::cameraRawDialog);
    auto *removeBackground = filterMenu->addAction(tr("Remove Background…"));
    // Which of them the menus list is Settings › Filters' (applyFilterMenus).
    filterMenu_ = filterMenu;
    const QVector<QAction *> layerFilters{gaussianBlur, motionBlur, progressive, sharpenAction, reduceNoiseAction, noise, vignetteAction,
                                          bloomGlowAction, rgbSplitAction, lensEffectsAction, tonalContrastAction};
    const QVector<QAction *> otherFilters{pixelate, ditherAction, retroPrint, scanlines, volumetricAction, rimAction, lens, cameraRaw, removeBackground};
    Q_ASSERT(layerFilters.size() == FilterMenuSettings::layerFilters().size() && otherFilters.size() == FilterMenuSettings::otherFilters().size());
    filterActions_ = {layerFilters, otherFilters};
    connect(gaussianBlur, &QAction::triggered, this, &MainWindow::gaussianBlurDialog);
    connect(motionBlur, &QAction::triggered, this, &MainWindow::motionBlurDialog);
    connect(vignetteAction, &QAction::triggered, this, &MainWindow::vignetteDialog);
    connect(bloomGlowAction, &QAction::triggered, this, &MainWindow::bloomGlowDialog);
    connect(ditherAction, &QAction::triggered, this, &MainWindow::ditherDialog);
    connect(tonalContrastAction, &QAction::triggered, this, &MainWindow::tonalContrastDialog);
    connect(removeBackground, &QAction::triggered, this, &MainWindow::removeBackgroundDialog);
    for (QAction *item : filterMenu->actions()) item->setProperty("needsCommittedText", true);
    applyFilterMenus();
    for (QAction *item : {levels, exposure, hueSaturation, curves, gradientMap, grain, invert, blackWhite, colorBalance, noise, lens}) item->setProperty("needsCommittedText", true);
    // mac canAdjustColors: an unhidden pixel layer, no mask targeted, one layer selected, a selection that isn't empty.
    for (QAction *item : {levels, exposure, hueSaturation, curves, gradientMap, grain, blackWhite, colorBalance, noise, lens,
                          cameraRaw, gaussianBlur, motionBlur, bloomGlowAction, ditherAction, tonalContrastAction, lensEffectsAction,
                          sharpenAction, reduceNoiseAction})
        item->setProperty("needsPixelLayer", true);
    vignetteAction->setProperty("needsPixelLayer", true);
    vignetteAction->setProperty("allowsEmptyLayer", true);   // mac canVignette: Vignette can also start an empty layer

    auto *brushTool = new QAction(this); brushTool->setShortcut(QKeySequence(Qt::Key_B));
    auto *moveTool = new QAction(this); moveTool->setShortcut(QKeySequence(Qt::Key_V));
    auto *wandTool = new QAction(this); wandTool->setShortcut(QKeySequence(Qt::Key_W));
    auto *toggleWand = new QAction(this); toggleWand->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_W));
    auto *cropTool = new QAction(this); cropTool->setShortcut(QKeySequence(Qt::Key_C));
    auto *handTool = new QAction(this); handTool->setShortcut(QKeySequence(Qt::Key_H));
    auto *zoomTool = new QAction(this); zoomTool->setShortcut(QKeySequence(Qt::Key_Z));
    auto *idleTool = new QAction(this); idleTool->setShortcut(QKeySequence(Qt::Key_A));
    auto *eraserTool = new QAction(this); eraserTool->setShortcut(QKeySequence(Qt::Key_E));
    auto *marqueeTool = new QAction(this); marqueeTool->setShortcut(QKeySequence(Qt::Key_M));
    auto *toggleMarquee = new QAction(this); toggleMarquee->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_M));
    auto *lassoTool = new QAction(this); lassoTool->setShortcut(QKeySequence(Qt::Key_L));
    auto *toggleLasso = new QAction(this); toggleLasso->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_L));
    auto *gradientTool = new QAction(this); gradientTool->setShortcut(QKeySequence(Qt::Key_G));
    auto *shapeTool = new QAction(this); shapeTool->setShortcut(QKeySequence(Qt::Key_U));
    auto *textTool = new QAction(this); textTool->setShortcut(QKeySequence(Qt::Key_T));
    auto *toggleShape = new QAction(this); toggleShape->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_U));
    auto *cloneTool = new QAction(this); cloneTool->setShortcut(QKeySequence(Qt::Key_S));
    auto *healingTool = new QAction(this); healingTool->setShortcut(QKeySequence(Qt::Key_J));
    auto *blurToolAction = new QAction(this); blurToolAction->setShortcut(QKeySequence(Qt::Key_R));
    auto *toggleBlur = new QAction(this); toggleBlur->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_R));
    auto *eyedropperTool = new QAction(this); eyedropperTool->setShortcut(QKeySequence(Qt::Key_I));
    auto *smallerBrush = new QAction(this); smallerBrush->setShortcut(QKeySequence(Qt::Key_BracketLeft));
    auto *largerBrush = new QAction(this); largerBrush->setShortcut(QKeySequence(Qt::Key_BracketRight));
    auto *softerBrush = new QAction(this); softerBrush->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_BracketLeft));
    auto *harderBrush = new QAction(this); harderBrush->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_BracketRight));
    auto *swapColors = new QAction(this); swapColors->setShortcut(QKeySequence(Qt::Key_X));
    auto *resetColors = new QAction(this); resetColors->setShortcut(QKeySequence(Qt::Key_D));
    auto *nextBlend = new QAction(this); nextBlend->setObjectName(QStringLiteral("nextBlendMode"));
    nextBlend->setShortcuts({QKeySequence(Qt::SHIFT | Qt::Key_Plus), QKeySequence(Qt::SHIFT | Qt::Key_Equal)});
    auto *previousBlend = new QAction(this); previousBlend->setObjectName(QStringLiteral("previousBlendMode"));
    previousBlend->setShortcuts({QKeySequence(Qt::SHIFT | Qt::Key_Minus), QKeySequence(Qt::SHIFT | Qt::Key_Underscore)});
    connect(moveTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Move); });
    connect(wandTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Wand); });
    connect(toggleWand, &QAction::triggered, this, [this] { if (textEditorHasFocus()) return; canvas_->toggleWandMode(); canvas_->setTool(CanvasWidget::Tool::Wand); });
    connect(cropTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Crop); });
    connect(handTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Hand); });
    connect(zoomTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Zoom); });
    connect(idleTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Other); });
    connect(brushTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Brush); });
    connect(eraserTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Eraser); });
    connect(marqueeTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Marquee); });
    connect(toggleMarquee, &QAction::triggered, this, [this] { if (textEditorHasFocus()) return; canvas_->toggleMarqueeKind(); canvas_->setTool(CanvasWidget::Tool::Marquee); });
    connect(lassoTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Lasso); });
    connect(toggleLasso, &QAction::triggered, this, [this] { if (textEditorHasFocus()) return; canvas_->toggleLassoKind(); canvas_->setTool(CanvasWidget::Tool::Lasso); });
    connect(gradientTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Gradient); });
    connect(shapeTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Shape); });
    connect(textTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Text); });
    connect(toggleShape, &QAction::triggered, this, [this] { if (textEditorHasFocus()) return; canvas_->toggleShapeKind(); canvas_->setTool(CanvasWidget::Tool::Shape); });
    connect(cloneTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Clone); });
    connect(healingTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Healing); });
    connect(blurToolAction, &QAction::triggered, this, [this] {
        if (textEditorHasFocus()) return;
        if (canvas_->tool() == CanvasWidget::Tool::Blur) {
            cycleSmearMode();
        } else {
            canvas_->setTool(CanvasWidget::Tool::Blur);
        }
    });
    connect(toggleBlur, &QAction::triggered, this, [this] {
        if (textEditorHasFocus()) return;
        if (canvas_->tool() != CanvasWidget::Tool::Blur) {
            canvas_->setTool(CanvasWidget::Tool::Blur);
        }
        cycleSmearMode();
    });
    connect(eyedropperTool, &QAction::triggered, this, [this] { if (!textEditorHasFocus()) canvas_->setTool(CanvasWidget::Tool::Eyedropper); });
    const auto usesBrushSettings = [this] {
        if (textEditorHasFocus()) return false;
        const CanvasWidget::Tool tool = canvas_->tool();
        return tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser || tool == CanvasWidget::Tool::Healing || tool == CanvasWidget::Tool::Clone || tool == CanvasWidget::Tool::Blur;
    };
    connect(smallerBrush, &QAction::triggered, this, [this, usesBrushSettings] { if (usesBrushSettings()) brushSizeField_->setValue(std::max(1.0, std::min(brushDiameter_ - 1, std::round(brushDiameter_ / 1.2)))); });
    connect(largerBrush, &QAction::triggered, this, [this, usesBrushSettings] { if (usesBrushSettings()) brushSizeField_->setValue(std::min(2000.0, std::max(brushDiameter_ + 1, std::round(brushDiameter_ * 1.2)))); });
    connect(softerBrush, &QAction::triggered, this, [this, usesBrushSettings] { if (usesBrushSettings()) brushHardnessField_->setValue(std::max(0.0, std::ceil(brushHardness_ * 4 - .001) / 4 - .25) * 100); });
    connect(harderBrush, &QAction::triggered, this, [this, usesBrushSettings] { if (usesBrushSettings()) brushHardnessField_->setValue(std::min(1.0, std::floor(brushHardness_ * 4 + .001) / 4 + .25) * 100); });
    const auto cycleBlend = [this](bool forward) {
        if (textEditorHasFocus()) return;
        if (session_.cycleBlendMode(forward)) syncDocumentViews();
    };
    connect(nextBlend, &QAction::triggered, this, [cycleBlend] { cycleBlend(true); });
    connect(previousBlend, &QAction::triggered, this, [cycleBlend] { cycleBlend(false); });
    connect(swapColors, &QAction::triggered, this, [this] {
        if (textEditorHasFocus() || session_.isPainting()) return;
        session_.swapPaletteColors();
        refreshPaletteSwatches();
    });
    connect(resetColors, &QAction::triggered, this, [this] {
        if (textEditorHasFocus() || session_.isPainting()) return;
        session_.resetPaletteColors();
        refreshPaletteSwatches();
    });

    auto *view = menuBar()->addMenu(tr("&View"));
    auto *rendering = view->addAction(tr("Rendering…"));rendering->setObjectName(QStringLiteral("commandRenderingSettings"));
    connect(rendering,&QAction::triggered,this,[this]{if(showRenderingSettings(this)){canvas_->invalidateDocument();canvas_->update();}});
    view->addSeparator();
    // The editor's dark (default) or light scheme, or the desktop's own, followed as it changes. Remembered.
    auto *themeMenu = view->addMenu(tr("&Theme"));
    themeMenu->menuAction()->setObjectName(QStringLiteral("commandTheme"));
    auto *themeGroup = new QActionGroup(themeMenu);
    for (const auto &[mode, label, name] : {std::tuple{ThemeMode::Dark, tr("&Dark"), QStringLiteral("themeDark")},
                                            std::tuple{ThemeMode::Light, tr("&Light"), QStringLiteral("themeLight")},
                                            std::tuple{ThemeMode::Ubuntu, tr("&Ubuntu"), QStringLiteral("themeUbuntu")},
                                            std::tuple{ThemeMode::System, tr("Follow &System"), QStringLiteral("themeSystem")}}) {
        QAction *choice = themeMenu->addAction(label);
        choice->setObjectName(name);
        choice->setCheckable(true);
        choice->setChecked(currentThemeMode() == mode);
        themeGroup->addAction(choice);
        connect(choice, &QAction::triggered, this, [this, mode] { setEditorThemeMode(mode); canvas_->update(); });
    }
    view->addSeparator();
    auto *showMenuBar = view->addAction(tr("Show Menu Bar"));
    showMenuBar->setObjectName(QStringLiteral("showMenuBar"));
    showMenuBar->setCheckable(true);
    showMenuBar->setChecked(QSettings().value(QStringLiteral("ui/showMenuBar"), true).toBool());
    showMenuBar->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_M));
    showMenuBar->setShortcutContext(Qt::ApplicationShortcut);
    connect(showMenuBar, &QAction::toggled, this, [this](bool visible) {
        menuBar()->setVisible(visible);
        QSettings().setValue(QStringLiteral("ui/showMenuBar"), visible);
        updateMenuRestoreButton();
    });
    view->addSeparator();
    auto *fit = view->addAction(tr("Fit Canvas"));
    fit->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    connect(fit, &QAction::triggered, canvas_, &CanvasWidget::fitCanvas);
    auto *actual = view->addAction(tr("Actual Pixels"));
    actual->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_1));
    connect(actual, &QAction::triggered, canvas_, &CanvasWidget::actualPixels);
    auto *zoomIn = view->addAction(tr("Zoom In"));
    zoomIn->setShortcut(QKeySequence::ZoomIn);
    connect(zoomIn, &QAction::triggered, canvas_, &CanvasWidget::zoomIn);
    auto *zoomOut = view->addAction(tr("Zoom Out"));
    zoomOut->setShortcut(QKeySequence::ZoomOut);
    connect(zoomOut, &QAction::triggered, canvas_, &CanvasWidget::zoomOut);
    // Zooming stays available while an adjustment's panel is open, to look closely at what it does.
    for (QAction *viewing : {fit, actual, zoomIn, zoomOut}) viewing->setProperty("availableWhileEditing", true);
    view->addSeparator();
    auto *pixelGrid = view->addAction(tr("Pixel Grid (800% and above)"));
    pixelGrid->setCheckable(true);
    pixelGrid->setChecked(ToolDefaults::boolean(QStringLiteral("pixelGrid"), true));
    canvas_->setShowPixelGrid(pixelGrid->isChecked());
    connect(pixelGrid, &QAction::toggled, canvas_, &CanvasWidget::setShowPixelGrid);
    connect(pixelGrid, &QAction::toggled, this, [](bool on) { ToolDefaults::set(QStringLiteral("pixelGrid"), on); });
    auto *sampleRing = view->addAction(tr("Eyedropper Sample Ring")); sampleRing->setCheckable(true); sampleRing->setChecked(true);
    connect(sampleRing, &QAction::toggled, canvas_, &CanvasWidget::setShowSampleRing);
    // Ctrl+H: the Move tool's transform box there; the selection's outline and the guides everywhere else (mac 9cd704d).
    auto *transformControls = view->addAction(tr("Show Transform Controls"));
    transformControls->setObjectName(QStringLiteral("commandShowExtras"));
    transformControls->setCheckable(true);
    transformControls->setChecked(showTransformControls_->isChecked());
    transformControls->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_H));
    const auto refreshExtras = [this, transformControls] {
        const bool move = canvas_->tool() == CanvasWidget::Tool::Move;
        const QSignalBlocker blocker(transformControls);
        transformControls->setText(move ? tr("Show Transform Controls") : tr("Show Extras"));
        transformControls->setChecked(move ? showTransformControls_->isChecked() : session_.showsExtras());
        transformControls->setEnabled(bool(document_));
    };
    connect(transformControls, &QAction::triggered, this, [this, refreshExtras](bool checked) {
        if (canvas_->tool() == CanvasWidget::Tool::Move) showTransformControls_->setChecked(checked);
        else {
            session_.setShowsExtras(checked);
            if (actionShowGuides_) { const QSignalBlocker blocker(actionShowGuides_); actionShowGuides_->setChecked(session_.showsGuides()); }
            canvas_->update();
        }
        refreshExtras();
    });
    connect(showTransformControls_, &QCheckBox::toggled, this, refreshExtras);
    connect(canvas_, &CanvasWidget::toolChanged, this, refreshExtras);
    connect(view, &QMenu::aboutToShow, this, refreshExtras);

    view->addSeparator();

    auto *showSubMenu = view->addMenu(tr("Show"));
    actionShowGrid_ = showSubMenu->addAction(tr("Grid"));
    actionShowGrid_->setObjectName(QStringLiteral("commandShowGrid"));
    actionShowGrid_->setCheckable(true);
    actionShowGrid_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Apostrophe));
    actionShowGrid_->setChecked(session_.showsGrid());
    connect(actionShowGrid_, &QAction::toggled, this, [this](bool show) {
        session_.setShowsGrid(show);
        canvas_->update();
    });

    actionShowGuides_ = showSubMenu->addAction(tr("Guides"));
    actionShowGuides_->setObjectName(QStringLiteral("commandShowGuides"));
    actionShowGuides_->setCheckable(true);
    actionShowGuides_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Semicolon));
    actionShowGuides_->setChecked(session_.showsGuides());
    connect(actionShowGuides_, &QAction::toggled, this, [this](bool show) {
        session_.setShowsGuides(show);
        canvas_->update();
    });

    // Distances, off by default: the Move tool's pixel gaps while dragging and with Ctrl held (mac 8fb163e).
    auto *showDistances = showSubMenu->addAction(tr("Distances"));
    showDistances->setObjectName(QStringLiteral("commandShowDistances"));
    showDistances->setCheckable(true);
    showDistances->setChecked(ToolDefaults::boolean(QStringLiteral("distances"), false));
    canvas_->setShowsDistances(showDistances->isChecked());
    connect(showDistances, &QAction::toggled, this, [this](bool show) { ToolDefaults::set(QStringLiteral("distances"), show); canvas_->setShowsDistances(show); });

    actionShowRulers_ = view->addAction(tr("Rulers"));
    actionShowRulers_->setObjectName(QStringLiteral("commandShowRulers"));
    actionShowRulers_->setCheckable(true);
    actionShowRulers_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
    actionShowRulers_->setChecked(session_.showsRulers());
    connect(actionShowRulers_, &QAction::toggled, this, [this](bool show) {
        session_.setShowsRulers(show);
        updateRulerVisibility();
        canvas_->update();
    });

    view->addSeparator();

    actionSnap_ = view->addAction(tr("Snap"));
    actionSnap_->setObjectName(QStringLiteral("commandSnap"));
    actionSnap_->setCheckable(true);
    actionSnap_->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Semicolon));
    actionSnap_->setChecked(session_.snapEnabled());
    connect(actionSnap_, &QAction::toggled, this, [this](bool enabled) {
        session_.setSnapEnabled(enabled);
        if(enabled){session_.setSnapToGuides(true);session_.setSnapToGrid(true);session_.setSnapToLayers(true);session_.setSnapToDocumentBounds(true);}
    });

    auto *snapToSubMenu = view->addMenu(tr("Snap To"));
    actionSnapToGuides_ = snapToSubMenu->addAction(tr("Guides"));
    actionSnapToGuides_->setObjectName(QStringLiteral("commandSnapToGuides"));
    actionSnapToGuides_->setCheckable(true);
    actionSnapToGuides_->setChecked(session_.snapToGuides());
    connect(actionSnapToGuides_, &QAction::toggled, this, [this](bool enabled) {
        session_.setSnapToGuides(enabled);
    });

    actionSnapToGrid_ = snapToSubMenu->addAction(tr("Grid"));
    actionSnapToGrid_->setObjectName(QStringLiteral("commandSnapToGrid"));
    actionSnapToGrid_->setCheckable(true);
    actionSnapToGrid_->setChecked(session_.snapToGrid());
    connect(actionSnapToGrid_, &QAction::toggled, this, [this](bool enabled) {
        session_.setSnapToGrid(enabled);
    });

    actionSnapToLayers_ = snapToSubMenu->addAction(tr("Layers"));
    actionSnapToLayers_->setObjectName(QStringLiteral("commandSnapToLayers"));
    actionSnapToLayers_->setCheckable(true);
    actionSnapToLayers_->setChecked(session_.snapToLayers());
    connect(actionSnapToLayers_, &QAction::toggled, this, [this](bool enabled) {
        session_.setSnapToLayers(enabled);
    });

    actionSnapToDocumentBounds_ = snapToSubMenu->addAction(tr("Document Bounds"));
    actionSnapToDocumentBounds_->setObjectName(QStringLiteral("commandSnapToDocumentBounds"));
    actionSnapToDocumentBounds_->setCheckable(true);
    actionSnapToDocumentBounds_->setChecked(session_.snapToDocumentBounds());
    connect(actionSnapToDocumentBounds_, &QAction::toggled, this, [this](bool enabled) {
        session_.setSnapToDocumentBounds(enabled);
    });

    view->addSeparator();

    actionLockGuides_ = view->addAction(tr("Lock Guides"));
    actionLockGuides_->setObjectName(QStringLiteral("commandLockGuides"));
    actionLockGuides_->setCheckable(true);
    actionLockGuides_->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_Semicolon));
    actionLockGuides_->setChecked(session_.locksGuides());
    connect(actionLockGuides_, &QAction::toggled, this, [this](bool locked) {
        session_.setLocksGuides(locked);
    });

    {   // The grid's spacing and look are remembered between sessions.
        QSettings settings;
        session_.setLayoutGrid(LayoutGrid(settings.value(QStringLiteral("grid/spacing"), 64).toInt(), settings.value(QStringLiteral("grid/subdivisions"), 8).toInt()));
        GridAppearance look;
        look.preset = GridAppearance::Preset(std::clamp(settings.value(QStringLiteral("grid/preset"), 0).toInt(), 0, int(GridAppearance::Preset::Custom)));
        look.customColor = QColor(settings.value(QStringLiteral("grid/customColor"), QStringLiteral("#b3b3b3")).toString());
        look.style = GridAppearance::Style(std::clamp(settings.value(QStringLiteral("grid/style"), 0).toInt(), 0, int(GridAppearance::Style::Dots)));
        look.opacity = std::clamp(settings.value(QStringLiteral("grid/opacity"), 45).toInt(), GridAppearance::minOpacity, GridAppearance::maxOpacity);
        session_.setGridAppearance(look);
    }
    auto *gridSettings = view->addAction(tr("Grid Settings…")); gridSettings->setObjectName(QStringLiteral("commandGridSettings"));
    connect(gridSettings, &QAction::triggered, this, [this] { gridSettingsDialog(); });
    actionClearGuides_ = view->addAction(tr("Clear Guides"));
    actionClearGuides_->setObjectName(QStringLiteral("commandClearGuides"));
    actionClearGuides_->setEnabled(session_.canClearGuides());
    connect(actionClearGuides_, &QAction::triggered, this, [this] {
        session_.clearGuides();
        syncDocumentViews(false);
    });

    // Names the enabled-state logic in updateCommandStates() finds these by (mac CompositorApp.swift .disabled conditions).
    {
        const std::initializer_list<std::pair<QAction *, const char *>> names = {
            {layerPixels, "cmdLayerPixels"}, {maskPixels, "cmdMaskPixels"}, {expand, "cmdExpand"}, {contract, "cmdContract"},
            {selectSubject, "commandSelectSubject"},
            {levels, "cmdLevels"}, {exposure, "cmdExposure"}, {hueSaturation, "cmdHueSaturation"}, {curves, "cmdCurves"},
            {gradientMap, "cmdGradientMap"}, {grain, "cmdGrain"}, {invert, "cmdInvert"}, {blackWhite, "cmdBlackWhite"},
            {colorBalance, "cmdColorBalance"}, {noise, "cmdAddNoise"}, {lens, "cmdLens"},
            {imageSize, "cmdImageSize"}, {canvasSize, "cmdCanvasSize"}, {flipCanvasH, "cmdFlipCanvasH"}, {flipCanvasV, "cmdFlipCanvasV"},
            {flatten, "cmdFlatten"},
            {cameraRaw, "cmdCameraRaw"}, {gaussianBlur, "cmdGaussianBlur"}, {motionBlur, "cmdMotionBlur"}, {vignetteAction, "cmdVignette"},
            {bloomGlowAction, "cmdBloom"}, {ditherAction, "cmdDither"}, {tonalContrastAction, "cmdTonalContrast"},
            {removeBackground, "cmdRemoveBackground"}, 
            {fill, "cmdFill"}, {fillForeground, "cmdFillForeground"}, {fillBackground, "cmdFillBackground"}, {clearPixels, "cmdClearPixels"},
            {flipLayerH, "cmdFlipLayerH"}, {flipLayerV, "cmdFlipLayerV"},
            {revealMask, "cmdMaskRevealAll"}, {hideMask, "cmdMaskHideAll"}, {revealSelectionMask, "cmdMaskRevealSelection"},
            {hideSelectionMask, "cmdMaskHideSelection"}, {toggleMask, "cmdMaskToggle"}, {linkMask, "cmdMaskLink"},
            {invertMask, "cmdMaskInvert"}, {loadMask, "cmdMaskLoad"}, {deleteMask, "cmdMaskDelete"},
            {fit, "cmdFit"}, {actual, "cmdActual"}, {zoomIn, "cmdZoomIn"}, {zoomOut, "cmdZoomOut"},
        };
        for (const auto &entry : names) if (entry.first && entry.first->objectName().isEmpty()) entry.first->setObjectName(QLatin1String(entry.second));
    }

    setupCMYK(view);
    // Off until turned on, and remembered (mac AppStorage "navigator.visible").
    auto *navigator=view->addAction(tr("Navigator (300% and above)"));navigator->setObjectName(QStringLiteral("cmdNavigator"));navigator->setCheckable(true);
    navigator->setChecked(ToolDefaults::boolean(QStringLiteral("navigator.visible"), false));canvas_->setNavigatorVisible(navigator->isChecked());
    connect(navigator,&QAction::toggled,this,[this](bool on){canvas_->setNavigatorVisible(on);ToolDefaults::set(QStringLiteral("navigator.visible"),on);});
    auto *search=view->addAction(tr("Search Commands…"));search->setObjectName(QStringLiteral("cmdSearchCommands"));search->setShortcut(QKeySequence(Qt::CTRL|Qt::Key_F));addAction(search);
    connect(search,&QAction::triggered,this,&MainWindow::searchCommands);
    auto *fullscreen=view->addAction(tr("Toggle Fullscreen"));fullscreen->setObjectName(QStringLiteral("cmdFullscreen"));fullscreen->setShortcut(QKeySequence(Qt::Key_F));addAction(fullscreen);
    fullscreen->setCheckable(true); actionFullscreen_ = fullscreen;
    connect(fullscreen,&QAction::triggered,this,&MainWindow::toggleCanvasOnly);
    auto *depth=image->addMenu(tr("Layer Bit Depth"));
    for(bool sixteen:{false,true}) {
        auto *action=depth->addAction(sixteen?tr("16-Bit"):tr("8-Bit"));action->setObjectName(sixteen?QStringLiteral("cmdDepth16"):QStringLiteral("cmdDepth8"));
        connect(action,&QAction::triggered,this,[this,sixteen]{finishPendingCanvasEdits();if(session_.convertLayers(sixteen))syncDocumentViews();});
    }
    auto *help = menuBar()->addMenu(tr("&Help"));
    // The shortcut list (also under Edit), where to report a problem, updates, and who made what.
    connect(help->addAction(tr("&Keyboard Shortcuts…")), &QAction::triggered, this, &MainWindow::keyboardShortcutsDialog);
    connect(help->addAction(tr("&Report a Problem…")), &QAction::triggered, this, [] {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/ClaudiuJitea/compositorLX/issues")));
    });
    help->addSeparator();
    connect(help->addAction(tr("Check for &Updates…")), &QAction::triggered, this, &MainWindow::checkForUpdates);
    help->addSeparator();
    connect(help->addAction(tr("&About CompositorLX")), &QAction::triggered, this, &MainWindow::showAbout);
    connect(help->addAction(tr("About &Qt")), &QAction::triggered, this, &MainWindow::showAboutQt);

    addAction(newAction); addAction(open); addAction(importAction); addAction(save); addAction(saveAs); addAction(exportAction); addAction(exportAsAction); addAction(closeProject); addAction(undo); addAction(redo);
    addAction(cut); addAction(copy); addAction(copyMerged); addAction(paste);
    addAction(duplicate); addAction(remove); addAction(newLayerAction); addAction(selectAll); addAction(deselect); addAction(inverse); addAction(selectSubject);
    addAction(levels); addAction(hueSaturation); addAction(curves); addAction(imageSize); addAction(canvasSize); addAction(invert);
    addAction(brushTool); addAction(eraserTool); addAction(marqueeTool); addAction(toggleMarquee); addAction(lassoTool); addAction(toggleLasso);
    addAction(moveTool); addAction(wandTool); addAction(toggleWand); addAction(cropTool); addAction(handTool); addAction(zoomTool); addAction(idleTool);
    addAction(gradientTool); addAction(shapeTool); addAction(toggleShape); addAction(textTool);
    addAction(cloneTool);
    addAction(healingTool);
    addAction(blurToolAction);
    addAction(eyedropperTool);
    addAction(smallerBrush); addAction(largerBrush); addAction(softerBrush); addAction(harderBrush);
    addAction(nextBlend); addAction(previousBlend);
    addAction(swapColors); addAction(resetColors);
    addAction(showMenuBar);
    addAction(actionShowGrid_);
    addAction(actionShowGuides_);
    addAction(actionShowRulers_);
    addAction(actionSnap_);
    addAction(actionLockGuides_);
    menuBar()->setVisible(showMenuBar->isChecked());
    updateMenuRestoreButton();
    auto &sm = ShortcutManager::instance();
    for (int digit = 0; digit <= 9; ++digit) {
        auto *opacityKey = new QAction(this); opacityKey->setShortcut(QKeySequence(Qt::Key_0 + digit));
        opacityKey->setShortcutContext(Qt::WindowShortcut); addAction(opacityKey);
        connect(opacityKey, &QAction::triggered, this, [this, digit] {
            if (textEditorHasFocus()) return;
            const CanvasWidget::Tool tool = canvas_->tool();
            const bool brush = tool == CanvasWidget::Tool::Brush || tool == CanvasWidget::Tool::Eraser || tool == CanvasWidget::Tool::Healing
                || tool == CanvasWidget::Tool::Clone || tool == CanvasWidget::Tool::Blur;
            // The selection tools set the selected layers' opacity too, as Move does (mac 1ea5eab usesOpacityKeys).
            const bool layers = tool == CanvasWidget::Tool::Move || tool == CanvasWidget::Tool::Marquee || tool == CanvasWidget::Tool::Lasso
                || tool == CanvasWidget::Tool::Wand;
            if (!brush && tool != CanvasWidget::Tool::Gradient && !layers) return;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            int value = digit == 0 ? 100 : digit * 10;
            if (pendingOpacityDigit_ >= 0 && now - pendingOpacityAt_ < 600) { value = std::max(1, pendingOpacityDigit_ * 10 + digit); pendingOpacityDigit_ = -1; }
            else { pendingOpacityDigit_ = digit; pendingOpacityAt_ = now; }
            if (brush) brushOpacityField_->setValue(value);
            else if (tool == CanvasWidget::Tool::Gradient) gradientOpacityField_->setValue(value);
            else if (layers) { session_.setSelectedLayersOpacity(value / 100.0); syncDocumentViews(); }
        });
        sm.registerAction(QStringLiteral("Canvas & Layers:Opacity digit %1 (type two for exact %)").arg(digit), opacityKey);
    }

    sm.registerAction(QStringLiteral("Menus:New Canvas"), newAction);
    sm.registerAction(QStringLiteral("Menus:Open Project"), open);
    sm.registerAction(QStringLiteral("Menus:Save"), save);
    sm.registerAction(QStringLiteral("Menus:Save As"), saveAs);
    sm.registerAction(QStringLiteral("Menus:Export PNG"), exportAction);
    sm.registerAction(QStringLiteral("Menus:Export As"), exportAsAction);
    sm.registerAction(QStringLiteral("Menus:Close Project"), closeProject);
    sm.registerAction(QStringLiteral("Menus:Undo"), undo);
    sm.registerAction(QStringLiteral("Menus:Redo"), redo);
    sm.registerAction(QStringLiteral("Menus:Cut"), cut);
    sm.registerAction(QStringLiteral("Menus:Copy"), copy);
    sm.registerAction(QStringLiteral("Menus:Copy Merged"), copyMerged);
    sm.registerAction(QStringLiteral("Menus:Paste"), paste);
    sm.registerAction(QStringLiteral("Menus:Duplicate / Layer via Copy"), duplicate);
    sm.registerAction(QStringLiteral("Menus:Delete Layer"), remove);
    sm.registerAction(QStringLiteral("Menus:Fill with Foreground"), fillForeground);
    sm.registerAction(QStringLiteral("Menus:Fill with Background"), fillBackground);
    sm.registerAction(QStringLiteral("Menus:Content-Aware Fill"), contentFill);
    sm.registerAction(QStringLiteral("Menus:Transform Layer / Selection"), transformSelection);

    sm.registerAction(QStringLiteral("Menus:New Blank Layer"), newLayerAction);
    sm.registerAction(QStringLiteral("Menus:Group Layers"), groupLayers);
    sm.registerAction(QStringLiteral("Menus:Ungroup Layers"), ungroupLayers);
    sm.registerAction(QStringLiteral("Menus:Merge Layers"), merge);
    sm.registerAction(QStringLiteral("Menus:Move Layer Up"), moveUp);
    sm.registerAction(QStringLiteral("Menus:Move Layer Down"), moveDown);
    sm.registerAction(QStringLiteral("Menus:Toggle Clipping Mask"), clipping);

    sm.registerAction(QStringLiteral("Menus:Select All"), selectAll);
    sm.registerAction(QStringLiteral("Menus:Deselect"), deselect);
    sm.registerAction(QStringLiteral("Menus:Inverse Selection"), inverse);
    sm.registerAction(QStringLiteral("Menus:Select Subject"), selectSubject);
    sm.registerAction(QStringLiteral("Menus:Feather Selection"), feather);

    sm.registerAction(QStringLiteral("Menus:Levels"), levels);
    sm.registerAction(QStringLiteral("Menus:Hue/Saturation"), hueSaturation);
    sm.registerAction(QStringLiteral("Menus:Curves"), curves);
    sm.registerAction(QStringLiteral("Menus:Image Size"), imageSize);
    sm.registerAction(QStringLiteral("Menus:Canvas Size"), canvasSize);
    sm.registerAction(QStringLiteral("Menus:Invert Pixels / Mask"), invert);
    sm.registerAction(QStringLiteral("Menus:Camera Raw Filter"), cameraRaw);
    sm.registerAction(QStringLiteral("Menus:Search Commands"),search);
    sm.registerAction(QStringLiteral("Menus:Toggle Fullscreen"),fullscreen);
    sm.registerAction(QStringLiteral("Menus:Last Filter"),lastFilter);

    sm.registerAction(QStringLiteral("Menus:Show Menu Bar"), showMenuBar);
    sm.registerAction(QStringLiteral("Menus:Fit Canvas"), fit);
    sm.registerAction(QStringLiteral("Menus:Actual Pixels"), actual);
    sm.registerAction(QStringLiteral("Menus:Zoom In"), zoomIn);
    sm.registerAction(QStringLiteral("Menus:Zoom Out"), zoomOut);
    sm.registerAction(QStringLiteral("Menus:Show Transform Controls"), transformControls);
    sm.registerAction(QStringLiteral("Menus:Show Grid"), actionShowGrid_);
    sm.registerAction(QStringLiteral("Menus:Show Guides"), actionShowGuides_);
    sm.registerAction(QStringLiteral("Menus:Show Rulers"), actionShowRulers_);
    sm.registerAction(QStringLiteral("Menus:Snap"), actionSnap_);
    sm.registerAction(QStringLiteral("Menus:Lock Guides"), actionLockGuides_);

    sm.registerAction(QStringLiteral("Canvas & Layers:Select tool"), idleTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Move / Transform tool"), moveTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Hand tool"), handTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Zoom tool"), zoomTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Brush tool"), brushTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Eraser"), eraserTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Spot Healing"), healingTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Clone Stamp"), cloneTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Type tool"), textTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Gradient tool"), gradientTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Shape tool"), shapeTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Eyedropper tool"), eyedropperTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Marquee / cycle shape"), marqueeTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Cycle marquee kind"), toggleMarquee);
    sm.registerAction(QStringLiteral("Canvas & Layers:Magic"), wandTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Cycle wand mode"), toggleWand);
    sm.registerAction(QStringLiteral("Canvas & Layers:Lasso / cycle mode"), lassoTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Cycle lasso kind"), toggleLasso);
    sm.registerAction(QStringLiteral("Canvas & Layers:Blur / Smudge / Liquify"), blurToolAction);
    sm.registerAction(QStringLiteral("Canvas & Layers:Cycle smear mode"), toggleBlur);
    auto *cycleToolModeAction = new QAction(this);
    cycleToolModeAction->setShortcut(QKeySequence(Qt::Key_Tab));
    connect(cycleToolModeAction, &QAction::triggered, this, [this] {
        if (textEditorHasFocus()) return;
        cycleToolMode();
    });
    sm.registerAction(QStringLiteral("Canvas & Layers:Cycle tool mode"), cycleToolModeAction);
    sm.registerAction(QStringLiteral("Canvas & Layers:Crop tool"), cropTool);
    sm.registerAction(QStringLiteral("Canvas & Layers:Swap foreground/background"), swapColors);
    sm.registerAction(QStringLiteral("Canvas & Layers:Reset colors"), resetColors);
    sm.registerAction(QStringLiteral("Canvas & Layers:Decrease brush size"), smallerBrush);
    sm.registerAction(QStringLiteral("Canvas & Layers:Increase brush size"), largerBrush);
    sm.registerAction(QStringLiteral("Canvas & Layers:Decrease brush hardness"), softerBrush);
    sm.registerAction(QStringLiteral("Canvas & Layers:Increase brush hardness"), harderBrush);
    sm.registerAction(QStringLiteral("Canvas & Layers:Previous blend mode"), previousBlend);
    sm.registerAction(QStringLiteral("Canvas & Layers:Next blend mode"), nextBlend);
    sm.registerAction(QStringLiteral("Canvas & Layers:Cycle shape kind"), toggleShape);

    sm.apply();

    addAction(contentFill); addAction(transformSelection); addAction(fillForeground); addAction(fillBackground);
    addAction(groupLayers); addAction(ungroupLayers); addAction(moveUp); addAction(moveDown);
    addAction(fit); addAction(actual); addAction(zoomIn); addAction(zoomOut);
}

void MainWindow::copyPixels(bool merged)
{
    // With no selection and no mask targeted, Copy takes the layer itself, whole, for Paste (mac copySelection).
    if (!merged && document_ && !document_->selection && !session_.isMaskSelected() && session_.activeLayer()) { copyWholeLayers(); return; }
    const auto copied = session_.copiedPixels(merged);
    if (!copied) return;
    clipboardImage_ = copied->first; clipboardOrigin_ = copied->second;
    // The picture for other apps, and where it came from for Paste here: an image another app (or a clipboard manager)
    // puts on the clipboard carries no origin and is centered (mac PixelClipboard.changeCount).
    auto *mime = new QMimeData;
    mime->setImageData(clipboardImage_);
    mime->setData(QStringLiteral("application/x-compositor-pixel-origin"),
                  QByteArray::number(clipboardOrigin_.x()) + ',' + QByteArray::number(clipboardOrigin_.y()));
    QGuiApplication::clipboard()->setMimeData(mime);
    statusHint_->setText(merged ? tr("Copied merged pixels") : tr("Copied pixels"));
}

void MainWindow::cutPixels()
{
    if (!document_ || !document_->selection) return;
    copyPixels(false);
    if (!clipboardImage_.isNull() && session_.clearSelectedPixels()) syncDocumentViews();
}

void MainWindow::pastePixels()
{
    if (!document_) {const QImage image=QGuiApplication::clipboard()->image();if(!image.isNull()&&session_.insertImage(image,tr("Pasted Image")))syncDocumentViews();return;}
    if (pasteWholeLayers()) return;
    const QImage image = QGuiApplication::clipboard()->image();
    if (image.isNull()) return;
    QPointF origin(std::floor((document_->canvasSize.width() - image.width()) / 2.0),
                   std::floor((document_->canvasSize.height() - image.height()) / 2.0));
    if (const QMimeData *mime = QGuiApplication::clipboard()->mimeData(); mime && mime->hasFormat(QStringLiteral("application/x-compositor-pixel-origin"))) {
        const QList<QByteArray> parts = mime->data(QStringLiteral("application/x-compositor-pixel-origin")).split(',');
        bool okX = false, okY = false;
        const int x = parts.value(0).toInt(&okX), y = parts.value(1).toInt(&okY);
        if (okX && okY && std::abs(x) <= 1000000 && std::abs(y) <= 1000000) origin = QPointF(x, y);
    }
    if (session_.insertPixelLayer(image, origin, QString(), QStringLiteral("Paste"), true, true)) syncDocumentViews();
}

void MainWindow::layerViaCopy()
{
    if (!document_) return;
    if (!document_->selection) { if (!session_.duplicateLayers(session_.copiedLayerIds())) session_.duplicateActiveLayer(); syncDocumentViews(); return; }
    const auto copied = session_.copiedPixels(false);
    if (copied && session_.insertPixelLayer(copied->first, copied->second, QString(),
                                            QStringLiteral("Layer via Copy"))) syncDocumentViews();
}

void MainWindow::levelsDialog()
{
    Layer *active = session_.activeLayer(); const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Levels");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this); dialog.setWindowTitle(tr("Levels")); auto *layout = new QVBoxLayout(&dialog); auto *form = new QFormLayout;
    auto *channel = new QComboBox(&dialog); channel->addItems({tr("RGB"), tr("Red"), tr("Green"), tr("Blue")});
    auto make = [&dialog](double minimum, double maximum, double value, int decimals = 0) { auto *field = new QDoubleSpinBox(&dialog); field->setRange(minimum, maximum); field->setValue(value); field->setDecimals(decimals); return field; };
    auto *black = make(0, 254, 0); auto *gamma = make(.1, 9.99, 1, 2); auto *white = make(1, 255, 255);
    auto *outputBlack = make(0, 255, 0); auto *outputWhite = make(0, 255, 255);
    black->setObjectName(QStringLiteral("levelsInputBlack")); gamma->setObjectName(QStringLiteral("levelsGamma")); white->setObjectName(QStringLiteral("levelsInputWhite")); outputBlack->setObjectName(QStringLiteral("levelsOutputBlack")); outputWhite->setObjectName(QStringLiteral("levelsOutputWhite"));
    LevelsSettings settings; const QJsonObject originalAdjustment = active->adjustment; const Layer originalLayer = *active;
    if (live) { const QJsonArray saved = originalAdjustment.value(QStringLiteral("levels")).toObject().value(QStringLiteral("ranges")).toArray(); for (int i=0;i<std::min(4,int(saved.size()));++i) { const QJsonObject r=saved[i].toObject(); settings.ranges[size_t(i)]={r.value(QStringLiteral("black")).toDouble(),r.value(QStringLiteral("gamma")).toDouble(1),r.value(QStringLiteral("white")).toDouble(255),r.value(QStringLiteral("outputBlack")).toDouble(),r.value(QStringLiteral("outputWhite")).toDouble(255)}; } }
    const auto storeAt = [&](int index) { settings.ranges[size_t(index)] = {black->value(), gamma->value(), white->value(), outputBlack->value(), outputWhite->value()}; };
    const auto storeCurrent = [&] { storeAt(channel->currentIndex()); };
    const auto loadCurrent = [&] { const LevelRange &r=settings.ranges[size_t(channel->currentIndex())]; const QSignalBlocker a(black),b(gamma),c(white),d(outputBlack),e(outputWhite); black->setValue(r.black);gamma->setValue(r.gamma);white->setValue(r.white);outputBlack->setValue(r.outputBlack);outputWhite->setValue(r.outputWhite); };
    const LevelsHistogram histogram=session_.levelsHistogram(); auto *histogramView = new LevelsHistogramWidget(&dialog); histogramView->setObjectName(QStringLiteral("levelsHistogram")); histogramView->histogram = &histogram; histogramView->channel = [channel] { return channel->currentIndex(); }; layout->addWidget(histogramView);
    auto *inputHandles = new LevelsHandleWidget(false, &dialog); inputHandles->setObjectName(QStringLiteral("levelsInputHandles")); inputHandles->settings = &settings; inputHandles->channel = [channel] { return channel->currentIndex(); }; layout->addWidget(inputHandles);
    // Reset at the top, across from Channel (mac 2d44b8d).
    auto *channelRow = new QHBoxLayout; channelRow->addWidget(channel); channelRow->addStretch();
    form->addRow(tr("Channel"), channelRow);
    addScrubRow(form, tr("Input black"), black, false, false);
    addScrubRow(form, tr("Gamma"), gamma, false, false);
    addScrubRow(form, tr("Input white"), white, false, false);
    addScrubRow(form, tr("Output black"), outputBlack, false, false);
    addScrubRow(form, tr("Output white"), outputWhite, false, false);
    layout->addLayout(form);
    auto *outputHandles = new LevelsHandleWidget(true, &dialog); outputHandles->setObjectName(QStringLiteral("levelsOutputHandles")); outputHandles->settings = &settings; outputHandles->channel = [channel] { return channel->currentIndex(); }; layout->addWidget(outputHandles);
    auto *samples = new QHBoxLayout; samples->addWidget(new QLabel(tr("Sample"), &dialog));
    auto *sampleBlack = new QPushButton(tr("Black"), &dialog); auto *sampleGray = new QPushButton(tr("Gray"), &dialog); auto *sampleWhite = new QPushButton(tr("White"), &dialog);
    for (QPushButton *button : {sampleBlack, sampleGray, sampleWhite}) { button->setCheckable(true); samples->addWidget(button); }
    layout->addLayout(samples); auto *sampleHint = new QLabel(&dialog); sampleHint->setWordWrap(true); layout->addWidget(sampleHint);
    auto *automatic=new QHBoxLayout;auto *autoContrast=new QPushButton(tr("Auto Contrast"),&dialog);auto *autoColor=new QPushButton(tr("Auto Color"),&dialog);auto *autoNeutral=new QPushButton(tr("Auto Neutral"),&dialog);automatic->addWidget(autoContrast);automatic->addWidget(autoColor);automatic->addWidget(autoNeutral);layout->addLayout(automatic);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); previewEnabled->setObjectName(QStringLiteral("levelsPreview")); auto *reset = new QPushButton(tr("Reset"), &dialog); reset->setObjectName(QStringLiteral("levelsReset")); auto *previewRow = new QHBoxLayout; previewRow->addWidget(previewEnabled); previewRow->addStretch(); channelRow->addWidget(reset); layout->addLayout(previewRow);
    connect(black, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [white](double value) { white->setMinimum(value + 1); });
    connect(channel, &QComboBox::currentIndexChanged, &dialog, [&, storeAt, loadCurrent, previousChannel = 0](int current) mutable { storeAt(previousChannel); previousChannel=current; loadCurrent(); histogramView->update(); inputHandles->update(); outputHandles->update(); });
    const auto preview = [this, &dialog, live, target, storeCurrent, &settings, originalLayer, previewEnabled] {
        storeCurrent();
        if (!previewEnabled->isChecked()) {
            if (live) session_.previewAdjustment(target, originalLayer.adjustment);
            else restoreLayer(document_.get(), session_, target, originalLayer);
        } else if (live) session_.previewAdjustment(target, levelsAdjustment(settings));
        else previewFilter(&dialog, target, originalLayer, [settings](EditorSession &s) { return s.applyLevels(settings); }, lookupPreviewLimit);
        canvas_->invalidateDocument();
    };
    const CanvasWidget::Tool previousTool = canvas_->tool(); int sampleMode = -1;
    const auto armSample = [&, previousTool](QPushButton *chosen, int mode, bool checked) {
        sampleMode = checked ? mode : -1;
        for (QPushButton *button : {sampleBlack, sampleGray, sampleWhite}) if (button != chosen) { const QSignalBlocker blocker(button); button->setChecked(false); }
        sampleHint->setText(checked ? tr("Click the original layer to set %1. Click the eyedropper again to stop.").arg(chosen->text().toLower()) : QString());
        canvas_->setTool(checked ? CanvasWidget::Tool::Eyedropper : previousTool);
    };
    connect(sampleBlack, &QPushButton::toggled, &dialog, [&, armSample](bool checked) { armSample(sampleBlack, 0, checked); });
    connect(sampleGray, &QPushButton::toggled, &dialog, [&, armSample](bool checked) { armSample(sampleGray, 1, checked); });
    connect(sampleWhite, &QPushButton::toggled, &dialog, [&, armSample](bool checked) { armSample(sampleWhite, 2, checked); });
    colorSampleOverride_ = [&, preview](const QPoint &point) {
        if (sampleMode < 0) return;
        const auto sampled = session_.levelsSampleAt(point); if (!sampled) return;
        storeCurrent(); settings = RasterOperations::sampledLevels(settings, *sampled, sampleMode); loadCurrent(); inputHandles->update(); outputHandles->update(); preview();
    };
    const auto applyAutomatic=[&](int mode){settings=RasterOperations::automaticLevels(histogram,mode);loadCurrent();inputHandles->update();outputHandles->update();preview();};connect(autoContrast,&QPushButton::clicked,&dialog,[&]{applyAutomatic(0);});connect(autoColor,&QPushButton::clicked,&dialog,[&]{applyAutomatic(1);});connect(autoNeutral,&QPushButton::clicked,&dialog,[&]{applyAutomatic(2);});
    session_.beginEdit(live ? QStringLiteral("Edit Levels") : QStringLiteral("Levels"));
    const auto fieldChanged = [&, preview] { preview(); inputHandles->update(); outputHandles->update(); };
    connect(black,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,fieldChanged);connect(gamma,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,fieldChanged);connect(white,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,fieldChanged);connect(outputBlack,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,fieldChanged);connect(outputWhite,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,fieldChanged);
    inputHandles->changed = [&, preview] { loadCurrent(); preview(); }; outputHandles->changed = [&, preview] { loadCurrent(); preview(); };
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    connect(reset, &QPushButton::clicked, &dialog, [&] { settings = LevelsSettings(); loadCurrent(); inputHandles->update(); outputHandles->update(); preview(); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    hideLivePreview(dialog, live);
    dialog.setProperty("noPanelUndo", true);
    loadCurrent(); const int result=runFloatingDialog(dialog); colorSampleOverride_ = {}; canvas_->setTool(previousTool); storeCurrent();
    if (result == QDialog::Accepted) { previewEnabled->setChecked(true); preview(); }
    else if (live) session_.previewAdjustment(target, originalAdjustment);
    else restoreLayer(document_.get(), session_, target, originalLayer);
    session_.endEdit(); syncDocumentViews();
}

void MainWindow::exposureDialog()
{
    Layer *active = session_.activeLayer(); const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Exposure");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this); dialog.setWindowTitle(tr("Exposure")); auto *layout = new QVBoxLayout(&dialog); auto *form = new QFormLayout;
    auto make = [&dialog](double minimum, double maximum, double value) { auto *field = new QDoubleSpinBox(&dialog); field->setRange(minimum, maximum); field->setValue(value); field->setDecimals(2); field->setSingleStep(.1); return field; };
    auto *stops = make(-20, 20, 0); auto *offset = make(-.5, .5, 0); auto *gamma = make(.01, 9.99, 1);
    rememberFilter(session_, dialog, live, QStringLiteral("exposure"), {{QStringLiteral("stops"), stops}, {QStringLiteral("offset"), offset}, {QStringLiteral("gamma"), gamma}});
    stops->setObjectName(QStringLiteral("exposureStops")); offset->setObjectName(QStringLiteral("exposureOffset")); gamma->setObjectName(QStringLiteral("exposureGamma"));
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    const QJsonObject originalAdjustment = active->adjustment; const Layer originalLayer = *active;
    const auto value = [&] { return QJsonObject{{QStringLiteral("kind"), QStringLiteral("Exposure")}, {QStringLiteral("exposureSettings"), QJsonObject{{QStringLiteral("exposure"), stops->value()}, {QStringLiteral("offset"), offset->value()}, {QStringLiteral("gamma"), gamma->value()}}}}; };
    if (live) {
        const QJsonObject saved = originalAdjustment.value(QStringLiteral("exposureSettings")).toObject(); stops->setValue(saved.value(QStringLiteral("exposure")).toDouble()); offset->setValue(saved.value(QStringLiteral("offset")).toDouble()); gamma->setValue(saved.value(QStringLiteral("gamma")).toDouble(1));
    }
    session_.beginEdit(live ? QStringLiteral("Edit Exposure") : QStringLiteral("Exposure"));
    const auto preview = [this, &dialog, live, target, value, originalLayer, stops, offset, gamma, previewEnabled] { if (!previewEnabled->isChecked()) { if (live) session_.previewAdjustment(target, originalLayer.adjustment); else restoreLayer(document_.get(), session_, target, originalLayer); } else if (live) session_.previewAdjustment(target, value()); else previewFilter(&dialog, target, originalLayer, [e = stops->value(), o = offset->value(), g = gamma->value()](EditorSession &s) { return s.applyExposure(e, o, g); }); canvas_->invalidateDocument(); };
    connect(stops, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview); connect(offset, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview); connect(gamma, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    addScrubRow(form, tr("Exposure (stops)"), stops); addScrubRow(form, tr("Offset"), offset); addScrubRow(form, tr("Gamma"), gamma, true); layout->addLayout(form); layout->addWidget(previewEnabled); connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    hideLivePreview(dialog, live);
    const int result = runFloatingDialog(dialog);
    if(result==QDialog::Accepted){previewEnabled->setChecked(true);preview();}else if(live)session_.previewAdjustment(target,originalAdjustment);else restoreLayer(document_.get(), session_, target, originalLayer);
    session_.endEdit();syncDocumentViews();
}

// Select > Color Range (mac c3e360a): every pixel near the colors clicked on the canvas, anywhere in the image. The
// dialog shows the selection live; OK keeps it as one undo step, Cancel puts back the one there was.
// View > Grid Settings... (mac 1c819d0): the grid's spacing and subdivisions, and how it is drawn. Changes show as
// they are made; Cancel puts back what was there. A floating panel, as the edit panels are, and the grid shows while
// it's open whether or not View › Show Grid is on (mac a0a0ec3 gridPreview).
void MainWindow::gridSettingsDialog()
{
    const LayoutGrid originalGrid = session_.layoutGrid();
    const GridAppearance originalLook = session_.gridAppearance();
    const bool gridWasShown = session_.showsGrid();
    if (!gridWasShown) { session_.setShowsGrid(true); canvas_->update(); }
    QDialog dialog(this); dialog.setWindowTitle(tr("Grid Settings")); dialog.setObjectName(QStringLiteral("gridSettingsDialog"));
    auto *form = new QFormLayout(&dialog);
    auto *preset = new QComboBox(&dialog); preset->setObjectName(QStringLiteral("gridColorPreset"));
    for (int i = 0; i <= int(GridAppearance::Preset::Custom); ++i) preset->addItem(GridAppearance::presetName(GridAppearance::Preset(i)));
    auto *color = new QPushButton(&dialog); color->setObjectName(QStringLiteral("gridCustomColor")); color->setFixedWidth(60);
    auto *colorRow = new QHBoxLayout; colorRow->addWidget(preset, 1); colorRow->addWidget(color);
    auto *style = new QComboBox(&dialog); style->setObjectName(QStringLiteral("gridStyle"));
    for (int i = 0; i <= int(GridAppearance::Style::Dots); ++i) style->addItem(GridAppearance::styleName(GridAppearance::Style(i)));
    auto *opacity = new QSpinBox(&dialog); opacity->setRange(GridAppearance::minOpacity, GridAppearance::maxOpacity); opacity->setSuffix(QStringLiteral("%")); opacity->setObjectName(QStringLiteral("gridOpacity"));
    auto *spacing = new QSpinBox(&dialog); spacing->setRange(LayoutGrid::minSpacing, LayoutGrid::maxSpacing); spacing->setSuffix(tr(" px")); spacing->setObjectName(QStringLiteral("gridSpacing"));
    auto *subdivisions = new QSpinBox(&dialog); subdivisions->setRange(LayoutGrid::minSubdivisions, LayoutGrid::maxSubdivisions); subdivisions->setObjectName(QStringLiteral("gridSubdivisions"));
    form->addRow(tr("Color"), colorRow); form->addRow(tr("Style"), style); form->addRow(tr("Opacity"), opacity);
    form->addRow(tr("Gridline every"), spacing); form->addRow(tr("Subdivisions"), subdivisions);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);

    GridAppearance look = originalLook;
    const auto showFields = [&](const LayoutGrid &grid, const GridAppearance &appearance) {
        const QSignalBlocker b1(preset), b2(style), b3(opacity), b4(spacing), b5(subdivisions);
        preset->setCurrentIndex(int(appearance.preset)); style->setCurrentIndex(int(appearance.style)); opacity->setValue(appearance.opacity);
        spacing->setValue(grid.spacing); subdivisions->setValue(grid.subdivisions);
        color->setStyleSheet(QStringLiteral("background:%1;").arg(appearance.customColor.name())); color->setEnabled(appearance.preset == GridAppearance::Preset::Custom);
    };
    const auto apply = [&] {
        look.preset = GridAppearance::Preset(preset->currentIndex()); look.style = GridAppearance::Style(style->currentIndex()); look.opacity = opacity->value();
        // Subdivisions are never finer than a pixel: the field follows the spacing.
        subdivisions->setMaximum(std::min(LayoutGrid::maxSubdivisions, spacing->value()));
        session_.setLayoutGrid(LayoutGrid(spacing->value(), subdivisions->value())); session_.setGridAppearance(look);
        color->setEnabled(look.preset == GridAppearance::Preset::Custom); canvas_->update();
    };
    for (QComboBox *box : {preset, style}) connect(box, &QComboBox::currentIndexChanged, &dialog, [&](int) { apply(); });
    for (QSpinBox *box : {opacity, spacing, subdivisions}) connect(box, &QSpinBox::valueChanged, &dialog, [&](int) { apply(); });
    connect(color, &QPushButton::clicked, &dialog, [&] {
        const QColor chosen = ColorPickerDialog::getColor(look.customColor, &dialog, tr("Color Picker (Grid)"));
        if (!chosen.isValid()) return;
        look.customColor = chosen; color->setStyleSheet(QStringLiteral("background:%1;").arg(chosen.name())); apply();
    });
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dialog, [&] {
        look = GridAppearance(); showFields(LayoutGrid(), look); apply();
    });
    showFields(originalGrid, originalLook);
    const int result = runFloatingDialog(dialog);
    if (!gridWasShown) session_.setShowsGrid(false);
    if (result == QDialog::Accepted) {
        QSettings settings;
        settings.setValue(QStringLiteral("grid/spacing"), session_.layoutGrid().spacing); settings.setValue(QStringLiteral("grid/subdivisions"), session_.layoutGrid().subdivisions);
        settings.setValue(QStringLiteral("grid/preset"), int(look.preset)); settings.setValue(QStringLiteral("grid/customColor"), look.customColor.name());
        settings.setValue(QStringLiteral("grid/style"), int(look.style)); settings.setValue(QStringLiteral("grid/opacity"), look.opacity);
    } else { session_.setLayoutGrid(originalGrid); session_.setGridAppearance(originalLook); }
    canvas_->update();
    updateCommandStates(); // View › Show Grid's check, as it was
}

void MainWindow::colorRangeDialog()
{
    if (!document_) return;
    const QImage sample = LayerRenderer::flattened(*document_);
    const std::optional<QImage> original = document_->selection;
    QDialog dialog(this); dialog.setWindowTitle(tr("Color Range")); dialog.setObjectName(QStringLiteral("colorRangeDialog"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *tools = new QHBoxLayout;
    auto *replaceTool = new QToolButton(&dialog); replaceTool->setText(tr("Sample")); replaceTool->setToolTip(tr("Click the image to select that color"));
    auto *addTool = new QToolButton(&dialog); addTool->setText(tr("+")); addTool->setToolTip(tr("Click the image to add that color to the selection"));
    auto *removeTool = new QToolButton(&dialog); removeTool->setText(tr("−")); removeTool->setToolTip(tr("Click the image to take that color out of the selection"));
    auto *toolGroup = new QButtonGroup(&dialog);
    int toolIndex = 0;
    for (QToolButton *button : {replaceTool, addTool, removeTool}) { button->setCheckable(true); toolGroup->addButton(button, toolIndex++); tools->addWidget(button); }
    replaceTool->setChecked(true);
    replaceTool->setObjectName(QStringLiteral("colorRangeSample")); addTool->setObjectName(QStringLiteral("colorRangeAdd")); removeTool->setObjectName(QStringLiteral("colorRangeRemove"));
    tools->addStretch(); layout->addLayout(tools);
    auto *preview = new QLabel(&dialog); preview->setAlignment(Qt::AlignCenter); preview->setObjectName(QStringLiteral("imagePreview"));
    const QSizeF fit = QSizeF(sample.size()).scaled(QSizeF(292, 200), Qt::KeepAspectRatio);
    preview->setFixedSize(fit.toSize().expandedTo(QSize(1, 1)));
    layout->addWidget(preview, 0, Qt::AlignHCenter);
    auto *hint = new QLabel(tr("Click the image to pick the color to select."), &dialog); hint->setWordWrap(true); layout->addWidget(hint);
    auto *form = new QHBoxLayout;
    auto *fuzz = new QSlider(Qt::Horizontal, &dialog); fuzz->setRange(0, 200); fuzz->setValue(40); fuzz->setObjectName(QStringLiteral("colorRangeFuzziness"));
    auto *fuzzValue = new QSpinBox(&dialog); fuzzValue->setRange(0, 200); fuzzValue->setValue(40);
    form->addWidget(new QLabel(tr("Fuzziness"), &dialog)); form->addWidget(fuzz, 1); form->addWidget(fuzzValue); layout->addLayout(form);
    auto *invert = new QCheckBox(tr("Invert"), &dialog); invert->setToolTip(tr("Select everything except those colors, such as all but a green screen")); layout->addWidget(invert);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    QVector<quint8> include, exclude;
    const auto currentMask = [&] { return RasterOperations::colorRangeMask(sample, include, exclude, fuzz->value(), invert->isChecked()); };
    const auto refresh = [&] {
        if (include.isEmpty()) { session_.previewSelection(original); preview->clear(); hint->setText(tr("Click the image to pick the color to select.")); canvas_->update(); return; }
        const QImage mask = currentMask();
        bool any = false;
        for (int y = 0; y < mask.height() && !any; ++y) { const uchar *row = mask.constScanLine(y); for (int x = 0; x < mask.width(); ++x) if (row[x]) { any = true; break; } }
        session_.previewSelection(any ? std::optional<QImage>(mask) : std::nullopt);
        preview->setPixmap(QPixmap::fromImage(mask.scaled(preview->size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)));
        hint->setText(tr("Shift-click adds a color, Alt-click takes one away."));
        canvas_->update();
    };
    connect(fuzz, &QSlider::valueChanged, &dialog, [&](int value) { const QSignalBlocker b(fuzzValue); fuzzValue->setValue(value); refresh(); });
    connect(fuzzValue, &QSpinBox::valueChanged, &dialog, [&](int value) { const QSignalBlocker b(fuzz); fuzz->setValue(value); refresh(); });
    connect(invert, &QCheckBox::toggled, &dialog, [&](bool) { refresh(); });
    const CanvasWidget::Tool previousTool = canvas_->tool();
    canvas_->setTool(CanvasWidget::Tool::Eyedropper);
    colorSampleOverride_ = [&](const QPoint &point) {
        const auto color = RasterOperations::colorRangeSample(sample, point);
        if (!color) { QApplication::beep(); return; }
        const Qt::KeyboardModifiers mods = QApplication::keyboardModifiers();
        // Shift adds and Option/Alt takes away, whichever eyedropper is chosen.
        const int mode = mods.testFlag(Qt::AltModifier) ? 2 : mods.testFlag(Qt::ShiftModifier) ? 1 : toolGroup->checkedId();
        const QVector<quint8> bytes{(*color)[0], (*color)[1], (*color)[2]};
        if (mode == 0) { include = bytes; exclude.clear(); } else if (mode == 1) include += bytes; else exclude += bytes;
        refresh();
    };
    dialog.setProperty("noPanelUndo", true);
    const int result = runFloatingDialog(dialog);
    colorSampleOverride_ = {}; canvas_->setTool(previousTool);
    QImage finalMask;
    if (result == QDialog::Accepted && !include.isEmpty()) finalMask = currentMask();
    session_.previewSelection(original);
    if (!finalMask.isNull()) session_.replaceSelection(finalMask, QStringLiteral("Color Range"));
    syncDocumentViews(false);
}

void MainWindow::hueSaturationDialog()
{
    Layer *active = session_.activeLayer(); const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Hue/Saturation");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this); dialog.setWindowTitle(tr("Hue/Saturation")); dialog.setObjectName(QStringLiteral("hueSaturationDialog"));
    dialog.setProperty("panelUndo", true); // its own undo of its settings, as a filter's panel has (mac d98a747)
    auto *layout = new QVBoxLayout(&dialog); auto *top = new QHBoxLayout;
    auto *range = new QComboBox(&dialog); range->addItems({tr("Master"), tr("Reds"), tr("Yellows"), tr("Greens"), tr("Cyans"), tr("Blues"), tr("Magentas")});
    range->setObjectName(QStringLiteral("hueRange")); top->addWidget(range); top->addStretch();
    auto *sample = new QToolButton(&dialog); sample->setText(tr("Sample")); sample->setCheckable(true); sample->setToolTip(tr("Center this range on a sampled color")); sample->setObjectName(QStringLiteral("hueSample"));
    auto *addSample = new QToolButton(&dialog); addSample->setText(tr("+")); addSample->setCheckable(true); addSample->setToolTip(tr("Widen this range to include a sampled color")); addSample->setObjectName(QStringLiteral("hueSampleAdd"));
    auto *removeSample = new QToolButton(&dialog); removeSample->setText(tr("−")); removeSample->setCheckable(true); removeSample->setToolTip(tr("Narrow this range to exclude a sampled color")); removeSample->setObjectName(QStringLiteral("hueSampleRemove"));
    auto *targeted = new QToolButton(&dialog); targeted->setText(tr("Target")); targeted->setCheckable(true); targeted->setToolTip(tr("Drag on an image color to change saturation; hold Ctrl to change hue")); targeted->setObjectName(QStringLiteral("hueTargetedAdjustment"));
    for (QToolButton *button : {sample, addSample, removeSample, targeted}) top->addWidget(button);
    layout->addLayout(top); auto *form = new QFormLayout;
    auto make = [&dialog](int minimum, int maximum) { auto *field = new QSpinBox(&dialog); field->setRange(minimum, maximum); return field; };
    auto *hue = make(-180, 180); auto *saturation = make(-100, 100); auto *lightness = make(-100, 100);
    hue->setObjectName(QStringLiteral("hueValue")); saturation->setObjectName(QStringLiteral("saturationValue")); lightness->setObjectName(QStringLiteral("lightnessValue"));
    auto *colorize = new QCheckBox(tr("Colorize"), &dialog); auto *invert = new QCheckBox(tr("Apply outside this range instead"), &dialog);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true);
    auto *reset = new QPushButton(tr("Reset"), &dialog); reset->setObjectName(QStringLiteral("hueReset"));
    HueSaturationSettings settings;
    const QJsonObject originalAdjustment = active->adjustment; const Layer originalLayer = *active;
    if (live) {
        const QJsonObject hsv=originalAdjustment.value(QStringLiteral("hsvSettings")).toObject();static const QStringList names{QStringLiteral("Master"),QStringLiteral("Reds"),QStringLiteral("Yellows"),QStringLiteral("Greens"),QStringLiteral("Cyans"),QStringLiteral("Blues"),QStringLiteral("Magentas")};
        const int selected=names.indexOf(hsv.value(QStringLiteral("range")).toString());if(selected>=0)settings.range=ColorRange(selected);settings.colorize=hsv.value(QStringLiteral("colorize")).toBool(originalAdjustment.value(QStringLiteral("colorize")).toBool());settings.invertRange=hsv.value(QStringLiteral("invertRange")).toBool();
        settings.adjustments[0]={originalAdjustment.value(QStringLiteral("hue")).toDouble(),originalAdjustment.value(QStringLiteral("saturation")).toDouble(),originalAdjustment.value(QStringLiteral("lightness")).toDouble()};
        const QJsonArray values=hsv.value(QStringLiteral("adjustments")).toArray();for(int i=0;i+1<values.size();i+=2){const int r=names.indexOf(values[i].toString());const QJsonObject a=values[i+1].toObject();if(r>=0)settings.adjustments[size_t(r)]={a.value(QStringLiteral("hue")).toDouble(),a.value(QStringLiteral("saturation")).toDouble(),a.value(QStringLiteral("lightness")).toDouble()};}
        const QJsonArray savedBands=hsv.value(QStringLiteral("bands")).toArray();for(int i=0;i+1<savedBands.size();i+=2){const int r=names.indexOf(savedBands[i].toString());const QJsonObject b=savedBands[i+1].toObject();if(r>=0)settings.bands[size_t(r)]={b.value(QStringLiteral("falloffStart")).toDouble(),b.value(QStringLiteral("rangeStart")).toDouble(),b.value(QStringLiteral("rangeEnd")).toDouble(),b.value(QStringLiteral("falloffEnd")).toDouble()};}
        range->setCurrentIndex(int(settings.range));const auto &a=settings.adjustments[size_t(settings.range)];hue->setValue(qRound(a.hue));saturation->setValue(qRound(a.saturation));lightness->setValue(qRound(a.lightness));colorize->setChecked(settings.colorize);invert->setChecked(settings.invertRange);
    }
    const auto store = [&] {
        settings.range = ColorRange(range->currentIndex());
        settings.adjustments[size_t(settings.range)] = {double(hue->value()), double(saturation->value()), double(lightness->value())};
        settings.colorize = colorize->isChecked(); settings.invertRange = invert->isChecked();
    };
    auto *spectrum = new HueSpectrumWidget(&dialog); spectrum->settings = &settings; spectrum->setObjectName(QStringLiteral("hueSpectrum"));
    auto *handleText = new QLabel(&dialog); handleText->setObjectName(QStringLiteral("hueBandHandles")); handleText->setAlignment(Qt::AlignCenter);
    layout->addLayout(form); layout->addWidget(spectrum); layout->addWidget(handleText);
    const auto syncSliders = [&] {
        for (QSpinBox *field : {hue, saturation, lightness}) if (QSlider *slider = dialog.findChild<QSlider *>(field->objectName() + QStringLiteral("Slider"))) { const QSignalBlocker blocker(slider); slider->setValue(qRound((field->value() - field->minimum()) / double(field->maximum() - field->minimum()) * 1000)); }
    };
    auto refreshBand = [&] {
        const HueBand &band = settings.bands[size_t(settings.range)];
        handleText->setText(tr("%1°   %2°   %3°   %4°").arg(qRound(band.falloffStart)).arg(qRound(band.rangeStart)).arg(qRound(band.rangeEnd)).arg(qRound(band.falloffEnd)));
        const bool spectrumVisible = settings.range != ColorRange::Master && !settings.colorize;
        spectrum->setVisible(spectrumVisible); handleText->setVisible(spectrumVisible); invert->setVisible(spectrumVisible);
        for (QToolButton *button : {sample, addSample, removeSample}) button->setVisible(spectrumVisible);
        targeted->setEnabled(!settings.colorize); spectrum->update();
        // mac HueSaturationSheet: the hue track is the spectrum around the range's own hue (180 when colorizing); the
        // saturation track runs gray to that hue (neutral to red for Master).
        const double center = settings.range == ColorRange::Master ? 0.0 : std::fmod(band.rangeStart + HueBand::forward(band.rangeStart, band.rangeEnd) / 2, 360.0);
        if (auto *track = hue->parentWidget() ? hue->parentWidget()->findChild<QSlider *>() : nullptr)
            SliderTrack::apply(track, SliderTrack::spectrum(settings.colorize ? 180 : center));
        if (auto *track = saturation->parentWidget() ? saturation->parentWidget()->findChild<QSlider *>() : nullptr)
            SliderTrack::apply(track, settings.colorize ? SliderTrack::saturation(hue->value()) : settings.range == ColorRange::Master ? SliderTrack::chroma() : SliderTrack::saturation(center));
        if (auto *track = lightness->parentWidget() ? lightness->parentWidget()->findChild<QSlider *>() : nullptr)
            SliderTrack::apply(track, {Qt::black, Qt::white});
    };
    connect(range, &QComboBox::currentIndexChanged, &dialog, [&, previous = range->currentIndex()](int current) mutable {
        settings.adjustments[size_t(previous)] = {double(hue->value()), double(saturation->value()), double(lightness->value())};
        previous = current; const auto &value = settings.adjustments[size_t(current)];
        const QSignalBlocker bh(hue), bs(saturation), bl(lightness); hue->setValue(qRound(value.hue)); saturation->setValue(qRound(value.saturation)); lightness->setValue(qRound(value.lightness));
        settings.range = ColorRange(current); refreshBand();
    });
    form->addRow(tr("Range"), range); addScrubRow(form, tr("Hue"), hue); addScrubRow(form, tr("Saturation"), saturation); addScrubRow(form, tr("Lightness"), lightness);
    const auto liveValue = [&] { store(); return hueAdjustment(settings); };
    session_.beginEdit(live ? QStringLiteral("Edit Hue/Saturation") : QStringLiteral("Hue/Saturation"));
    const auto preview = [this, &dialog, live, target, liveValue, originalLayer, &settings, previewEnabled] {
        if (!previewEnabled->isChecked()) {
            if (live) session_.previewAdjustment(target, originalLayer.adjustment);
            else restoreLayer(document_.get(), session_, target, originalLayer);
        } else if(live) session_.previewAdjustment(target,liveValue());
        else { liveValue(); previewFilter(&dialog, target, originalLayer, [settings](EditorSession &s) { return s.applyHueSaturation(settings); }, lookupPreviewLimit); }
        canvas_->invalidateDocument();
    };
    connect(hue, qOverload<int>(&QSpinBox::valueChanged), &dialog, preview); connect(saturation, qOverload<int>(&QSpinBox::valueChanged), &dialog, preview); connect(lightness, qOverload<int>(&QSpinBox::valueChanged), &dialog, preview); connect(colorize, &QCheckBox::toggled, &dialog, preview); connect(invert, &QCheckBox::toggled, &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    spectrum->changed = [&, preview] { refreshBand(); preview(); };
    const CanvasWidget::Tool previousTool = canvas_->tool(); int sampleMode = -1;
    auto stopCanvasModes = [&] {
        sampleMode = -1; canvas_->setHueTargeting(false);
        for (QToolButton *button : {sample, addSample, removeSample, targeted}) { const QSignalBlocker blocker(button); button->setChecked(false); }
        canvas_->setTool(previousTool);
    };
    const auto armSample = [&](QToolButton *chosen, int mode, bool checked) {
        stopCanvasModes(); if (!checked) return; sampleMode = mode;
        { const QSignalBlocker blocker(chosen); chosen->setChecked(true); }
        canvas_->setTool(CanvasWidget::Tool::Eyedropper);
    };
    connect(sample, &QToolButton::toggled, &dialog, [&, armSample](bool checked) { armSample(sample, 0, checked); });
    connect(addSample, &QToolButton::toggled, &dialog, [&, armSample](bool checked) { armSample(addSample, 1, checked); });
    connect(removeSample, &QToolButton::toggled, &dialog, [&, armSample](bool checked) { armSample(removeSample, 2, checked); });
    connect(targeted, &QToolButton::toggled, &dialog, [&](bool checked) {
        stopCanvasModes(); if (checked) { const QSignalBlocker blocker(targeted); targeted->setChecked(true); canvas_->setHueTargeting(true); }
    });
    const auto sampledHue = [this](const QPoint &point) -> std::optional<double> {
        if (!document_ || !QRect(QPoint(), document_->canvasSize).contains(point)) return std::nullopt;
        const QColor color = LayerRenderer::flattened(*document_, RenderPurpose::Display).pixelColor(point); float h = 0, s = 0, l = 0; color.getHslF(&h, &s, &l);
        if (!color.isValid() || color.alpha() == 0 || s <= .02f || h < 0) return std::nullopt;
        return h * 360.0;
    };
    colorSampleOverride_ = [&, preview](const QPoint &point) {
        if (sampleMode < 0 || settings.range == ColorRange::Master || settings.colorize) return;
        const auto sampledHueValue = sampledHue(point); if (!sampledHueValue) { QApplication::beep(); return; }
        HueBand &band = settings.bands[size_t(settings.range)];
        if (sampleMode == 0) band = band.centered(*sampledHueValue); else if (sampleMode == 1) band.include(*sampledHueValue); else band.exclude(*sampledHueValue);
        refreshBand(); preview();
    };
    ColorRange targetRange = ColorRange::Master; RangeAdjustment targetStart; bool targetValid = false;
    connect(canvas_, &CanvasWidget::hueTargetStarted, &dialog, [&](const QPoint &point) {
        store(); const auto value = sampledHue(point); if (!value) { targetValid = false; QApplication::beep(); return; }
        double best = -1; for (int i = 1; i < int(ColorRange::Count); ++i) { const double weight = settings.weight(ColorRange(i), *value); if (weight > best) { best = weight; targetRange = ColorRange(i); } }
        targetValid = true; targetStart = settings.adjustments[size_t(targetRange)]; range->setCurrentIndex(int(targetRange)); preview();
    });
    connect(canvas_, &CanvasWidget::hueTargetDragged, &dialog, [&](double delta, bool adjustsHue) {
        if (!targetValid) return;
        RangeAdjustment &value = settings.adjustments[size_t(targetRange)];
        if (adjustsHue) value.hue = std::clamp(targetStart.hue + delta / 2, -180.0, 180.0);
        else value.saturation = std::clamp(targetStart.saturation + delta / 2, -100.0, 100.0);
        const QSignalBlocker bh(hue), bs(saturation); hue->setValue(qRound(value.hue)); saturation->setValue(qRound(value.saturation)); spectrum->update(); preview();
    });
    connect(canvas_, &CanvasWidget::hueTargetFinished, &dialog, [&] { targetValid = false; });
    connect(colorize, &QCheckBox::toggled, &dialog, [&](bool enabled) {
        stopCanvasModes(); settings = enabled ? HueSaturationSettings(0, 25, 0, true) : HueSaturationSettings();
        { const QSignalBlocker br(range), bh(hue), bs(saturation), bl(lightness), bc(colorize), bi(invert); range->setCurrentIndex(0); hue->setRange(enabled ? 0 : -180, enabled ? 360 : 180); saturation->setRange(enabled ? 0 : -100, 100); hue->setValue(0); saturation->setValue(enabled ? 25 : 0); lightness->setValue(0); colorize->setChecked(enabled); invert->setChecked(false); }
        range->setEnabled(!enabled); syncSliders(); refreshBand(); preview();
    });
    connect(reset, &QPushButton::clicked, &dialog, [&] {
        const bool enabled = colorize->isChecked(); settings = enabled ? HueSaturationSettings(0, 25, 0, true) : HueSaturationSettings();
        { const QSignalBlocker br(range), bh(hue), bs(saturation), bl(lightness), bi(invert); range->setCurrentIndex(0); hue->setValue(0); saturation->setValue(enabled ? 25 : 0); lightness->setValue(0); invert->setChecked(false); }
        refreshBand(); preview();
    });
    auto *options = new QHBoxLayout; options->addWidget(colorize); options->addWidget(previewEnabled); options->addWidget(reset); options->addStretch(); layout->addLayout(options); layout->addWidget(invert);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    range->setEnabled(!settings.colorize); hue->setRange(settings.colorize ? 0 : -180, settings.colorize ? 360 : 180); saturation->setRange(settings.colorize ? 0 : -100, 100);
    { const RangeAdjustment &selected = settings.adjustments[size_t(settings.range)]; const QSignalBlocker bh(hue), bs(saturation), bl(lightness); hue->setValue(qRound(selected.hue)); saturation->setValue(qRound(selected.saturation)); lightness->setValue(qRound(selected.lightness)); }
    syncSliders(); refreshBand();
    hideLivePreview(dialog, live);
    const int result = runFloatingDialog(dialog); stopCanvasModes(); colorSampleOverride_ = {};
    if(result==QDialog::Accepted) { previewEnabled->setChecked(true); preview(); } else if(live)session_.previewAdjustment(target,originalAdjustment);else restoreLayer(document_.get(), session_, target, originalLayer);
    session_.endEdit();syncDocumentViews();
}

void MainWindow::curvesDialog()
{
    Layer *active = session_.activeLayer(); const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Curves");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this); dialog.setWindowTitle(tr("Curves")); dialog.resize(390, 430);
    auto *layout = new QVBoxLayout(&dialog); auto *channel = new QComboBox(&dialog); channel->addItems({tr("RGB"), tr("Red"), tr("Green"), tr("Blue")});
    channel->setObjectName(QStringLiteral("curvesChannel")); auto *graph = new CurveEditorWidget(&dialog); graph->setObjectName(QStringLiteral("curvesGraph")); auto *form = new QFormLayout;
    auto *input = new QSpinBox(&dialog); input->setRange(0, 255); auto *output = new QSpinBox(&dialog); output->setRange(0, 255);
    input->setObjectName(QStringLiteral("curveInput")); output->setObjectName(QStringLiteral("curveOutput"));
    auto *inLabel = new ScrubLabel(tr("Input"), input, 1.0, 1.0, &dialog); inLabel->setObjectName(QStringLiteral("curveInputLabel"));
    auto *outLabel = new ScrubLabel(tr("Output"), output, 1.0, 1.0, &dialog); outLabel->setObjectName(QStringLiteral("curveOutputLabel"));
    form->addRow(inLabel, input); form->addRow(outLabel, output);
    auto *hint = new QLabel(tr("Click to add a point. Drag to adjust."), &dialog); auto *pointButtons = new QHBoxLayout;
    auto *status = new QLabel(&dialog); status->setObjectName(QStringLiteral("curvePointStatus")); auto *remove = new QPushButton(tr("Remove point"), &dialog); auto *reset = new QPushButton(tr("Reset curve"), &dialog);
    remove->setObjectName(QStringLiteral("removeCurvePoint")); reset->setObjectName(QStringLiteral("resetCurve")); pointButtons->addWidget(status); pointButtons->addStretch(); pointButtons->addWidget(remove);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    layout->addWidget(channel); layout->addWidget(graph, 1); layout->addWidget(hint); layout->addLayout(form); layout->addLayout(pointButtons); layout->addWidget(reset); layout->addWidget(previewEnabled);
    CurvesSettings settings; const QJsonObject originalAdjustment=active->adjustment; const Layer originalLayer=*active;
    if(live){const QJsonArray saved=originalAdjustment.value(QStringLiteral("curves")).toObject().value(QStringLiteral("channels")).toArray();for(int c=0;c<std::min(4,int(saved.size()));++c){QVector<CurvePoint> curve;for(const QJsonValue &entry:saved[c].toArray()){const QJsonObject point=entry.toObject();curve.push_back({point.value(QStringLiteral("x")).toDouble(),point.value(QStringLiteral("y")).toDouble()});}if(!curve.isEmpty())settings.channels[size_t(c)]=curve;}}
    graph->settings = &settings;
    const auto preview=[this,&dialog,live,target,&settings,originalLayer,previewEnabled]{if(!previewEnabled->isChecked()){if(live)session_.previewAdjustment(target,originalLayer.adjustment);else restoreLayer(document_.get(), session_, target, originalLayer);}else if(live)session_.previewAdjustment(target,curvesAdjustment(settings));else previewFilter(&dialog,target,originalLayer,[settings](EditorSession &s){return s.applyCurves(settings);});canvas_->invalidateDocument();};
    session_.beginEdit(live?QStringLiteral("Edit Curves"):QStringLiteral("Curves"));
    const auto refreshSelection = [&](int row) {
        const auto &curve = settings.channels[size_t(channel->currentIndex())]; const bool valid = row >= 0 && row < curve.size();
        input->setEnabled(valid && row > 0 && row + 1 < curve.size()); output->setEnabled(valid); remove->setEnabled(valid && row > 0 && row + 1 < curve.size());
        if (valid) { const QSignalBlocker bi(input), bo(output); input->setValue(qRound(curve[row].x)); output->setValue(qRound(curve[row].y)); status->setText(tr("Input %1 · Output %2").arg(qRound(curve[row].x)).arg(qRound(curve[row].y))); }
        // With no point chosen there's no value to show, as macOS shows none (CurvesControls), not the last point's.
        else { const QSignalBlocker bi(input), bo(output); input->clear(); output->clear(); status->clear(); }
    };
    graph->selectionChanged = refreshSelection; graph->changed = [&, preview] { refreshSelection(graph->selectedIndex()); preview(); };
    // On RGB, where the color channels show too, the button resets them all; on a color channel, just that one (b7153e5).
    const auto nameReset = [&] { reset->setText(channel->currentIndex() == 0 ? tr("Reset all") : tr("Reset curve")); };
    nameReset();
    connect(channel, &QComboBox::currentIndexChanged, &dialog, [&, nameReset](int value) { settings.channel = value; nameReset(); graph->clearSelection(); graph->update(); });
    connect(input, &QSpinBox::valueChanged, &dialog, [&](int value) {
        auto &curve = settings.channels[size_t(channel->currentIndex())]; const int row = graph->selectedIndex(); if (row <= 0 || row + 1 >= curve.size()) return;
        curve[row].x = std::clamp(double(value), curve[row - 1].x + 1, curve[row + 1].x - 1); graph->update(); refreshSelection(row); preview();
    });
    connect(output, &QSpinBox::valueChanged, &dialog, [&](int value) {
        auto &curve = settings.channels[size_t(channel->currentIndex())]; const int row = graph->selectedIndex(); if (row < 0 || row >= curve.size()) return;
        curve[row].y = value; graph->update(); refreshSelection(row); preview();
    });
    connect(remove, &QPushButton::clicked, &dialog, [&] { auto &curve = settings.channels[size_t(channel->currentIndex())]; const int row = graph->selectedIndex(); if (row > 0 && row + 1 < curve.size()) { curve.removeAt(row); graph->clearSelection(); graph->update(); preview(); } });
    connect(reset, &QPushButton::clicked, &dialog, [&] {
        if (channel->currentIndex() == 0) for (auto &curve : settings.channels) curve = {{0, 0}, {255, 255}};
        else settings.channels[size_t(channel->currentIndex())] = {{0, 0}, {255, 255}};
        graph->clearSelection(); graph->update(); preview();
    });
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    refreshSelection(-1);
    hideLivePreview(dialog, live);
    dialog.setProperty("noPanelUndo", true);
    const int result=runFloatingDialog(dialog);
    if(result==QDialog::Accepted){previewEnabled->setChecked(true);preview();}else if(live)session_.previewAdjustment(target,originalAdjustment);else restoreLayer(document_.get(), session_, target, originalLayer);
    session_.endEdit();syncDocumentViews();
}

void MainWindow::gradientMapDialog()
{
    Layer *active = session_.activeLayer(); const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Gradient Map");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this); dialog.setWindowTitle(tr("Gradient Map")); auto *layout = new QVBoxLayout(&dialog);
    QColor shadows = Qt::black, highlights = Qt::white;
    if (!live) {
        shadows = session_.filterMemory.value(QStringLiteral("gradientMap.shadows"), shadows).value<QColor>();
        highlights = session_.filterMemory.value(QStringLiteral("gradientMap.highlights"), highlights).value<QColor>();
    }
    const QJsonObject originalAdjustment = active->adjustment; const Layer originalLayer=*active;
    if (live) { const QJsonObject saved = originalAdjustment.value(QStringLiteral("gradientMapSettings")).toObject(); const auto read = [](const QJsonObject &c, const QColor &fallback) { return c.isEmpty() ? fallback : QColor::fromRgbF(c.value(QStringLiteral("red")).toDouble(), c.value(QStringLiteral("green")).toDouble(), c.value(QStringLiteral("blue")).toDouble()); }; shadows = read(saved.value(QStringLiteral("shadows")).toObject(), Qt::black); highlights = read(saved.value(QStringLiteral("highlights")).toObject(), Qt::white); }
    auto *shadowButton = new QPushButton(tr("Choose shadow color…"), &dialog); auto *highlightButton = new QPushButton(tr("Choose highlight color…"), &dialog);
    shadowButton->setObjectName(QStringLiteral("gradientMapShadows")); highlightButton->setObjectName(QStringLiteral("gradientMapHighlights"));
    auto *gradientView = new QLabel(&dialog); gradientView->setFixedHeight(20); gradientView->setMinimumWidth(300); gradientView->setObjectName(QStringLiteral("gradientMapPreview"));
    auto *reverse = new QCheckBox(tr("Reverse"), &dialog);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    const auto value = [&] { const auto color = [](const QColor &c) { return QJsonObject{{QStringLiteral("red"), c.redF()}, {QStringLiteral("green"), c.greenF()}, {QStringLiteral("blue"), c.blueF()}}; }; return QJsonObject{{QStringLiteral("kind"), QStringLiteral("Gradient Map")}, {QStringLiteral("gradientMapSettings"), QJsonObject{{QStringLiteral("shadows"), color(shadows)}, {QStringLiteral("highlights"), color(highlights)}, {QStringLiteral("reversed"), reverse->isChecked()}}}}; };
    if (live) reverse->setChecked(originalAdjustment.value(QStringLiteral("gradientMapSettings")).toObject().value(QStringLiteral("reversed")).toBool());
    rememberToggle(session_, dialog, live, QStringLiteral("gradientMap.reversed"), reverse);
    connect(&dialog, &QDialog::accepted, &dialog, [&] {
        session_.filterMemory.insert(QStringLiteral("gradientMap.shadows"), shadows);
        session_.filterMemory.insert(QStringLiteral("gradientMap.highlights"), highlights);
    });
    session_.beginEdit(live?QStringLiteral("Edit Gradient Map"):QStringLiteral("Gradient Map"));
    const auto preview = [this, &dialog, live, target, value, originalLayer, &shadows, &highlights, reverse, previewEnabled] { if(!previewEnabled->isChecked()){if(live)session_.previewAdjustment(target,originalLayer.adjustment);else restoreLayer(document_.get(), session_, target, originalLayer);}else if(live)session_.previewAdjustment(target,value());else previewFilter(&dialog,target,originalLayer,[shadows,highlights,r=reverse->isChecked()](EditorSession &s){return s.applyGradientMap(shadows,highlights,r);});canvas_->invalidateDocument(); };
    const auto refreshGradient = [&] {
        QImage strip(std::max(1, gradientView->width()), 20, QImage::Format_RGB32); QPainter painter(&strip); QLinearGradient gradient(0, 0, strip.width(), 0); const QColor first = reverse->isChecked() ? highlights : shadows; const QColor last = reverse->isChecked() ? shadows : highlights; gradient.setColorAt(0, first); gradient.setColorAt(1, last); painter.fillRect(strip.rect(), gradient); painter.end(); gradientView->setPixmap(QPixmap::fromImage(strip));
        shadowButton->setStyleSheet(QStringLiteral("text-align:left;padding-left:32px;background:%1;").arg(shadows.name())); highlightButton->setStyleSheet(QStringLiteral("text-align:left;padding-left:32px;background:%1;").arg(highlights.name()));
    };
    const auto pickColor = [&](QColor &color, const QString &title) {
        const QColor original = color; ColorPickerDialog picker(color, &dialog); picker.setWindowTitle(tr("Color Picker (%1)").arg(title));
        connect(&picker, &ColorPickerDialog::currentColorChanged, &dialog, [&](const QColor &next) { if (!next.isValid()) return; color = next.toRgb(); refreshGradient(); preview(); });
        if (runSamplingPicker(picker) != QDialog::Accepted) { color = original; refreshGradient(); preview(); }
    };
    connect(shadowButton, &QPushButton::clicked, &dialog, [&] { pickColor(shadows, tr("Shadow Color")); });
    connect(highlightButton, &QPushButton::clicked, &dialog, [&] { pickColor(highlights, tr("Highlight Color")); });
    connect(reverse, &QCheckBox::toggled, &dialog, preview);
    connect(reverse, &QCheckBox::toggled, &dialog, refreshGradient); layout->addWidget(gradientView); layout->addWidget(shadowButton); layout->addWidget(highlightButton); layout->addWidget(reverse); layout->addWidget(previewEnabled); connect(previewEnabled, &QCheckBox::toggled, &dialog, preview); refreshGradient();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    hideLivePreview(dialog, live);
    const int result = runFloatingDialog(dialog);
    if(result==QDialog::Accepted){previewEnabled->setChecked(true);preview();}else if(live)session_.previewAdjustment(target,originalAdjustment);else restoreLayer(document_.get(), session_, target, originalLayer);
    session_.endEdit();syncDocumentViews();
}

void MainWindow::grainDialog()
{
    Layer *active = session_.activeLayer(); const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Grain");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this); dialog.setWindowTitle(tr("Grain")); auto *layout = new QVBoxLayout(&dialog); auto *form = new QFormLayout;
    auto make = [&dialog](double minimum, double maximum, double value, int decimals = 0) { auto *field = new QDoubleSpinBox(&dialog); field->setRange(minimum, maximum); field->setValue(value); field->setDecimals(decimals); return field; };
    auto *amount = make(0, 100, 25, 0); auto *size = make(.5, 20, 1.5, 1); auto *roughness = make(0, 100, 50, 0);
    rememberFilter(session_, dialog, live, QStringLiteral("grain"), {{QStringLiteral("amount"), amount}, {QStringLiteral("size"), size}, {QStringLiteral("roughness"), roughness}});
    amount->setObjectName(QStringLiteral("grainAmount")); size->setObjectName(QStringLiteral("grainSize")); roughness->setObjectName(QStringLiteral("grainRoughness"));
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    const QJsonObject originalAdjustment = active->adjustment; const Layer originalLayer=*active; quint32 seed = QRandomGenerator::global()->generate();
    if (live) { const QJsonObject saved = originalAdjustment.value(QStringLiteral("grainSettings")).toObject(); amount->setValue(saved.value(QStringLiteral("amount")).toDouble(25)); size->setValue(saved.value(QStringLiteral("size")).toDouble(1.5)); roughness->setValue(saved.value(QStringLiteral("roughness")).toDouble(50)); seed = quint32(saved.value(QStringLiteral("seed")).toDouble(seed)); }
    const auto value = [&] { return QJsonObject{{QStringLiteral("kind"), QStringLiteral("Grain")}, {QStringLiteral("grainSettings"), QJsonObject{{QStringLiteral("amount"), amount->value()}, {QStringLiteral("size"), size->value()}, {QStringLiteral("roughness"), roughness->value()}, {QStringLiteral("seed"), double(seed)}}}}; };
    session_.beginEdit(live?QStringLiteral("Edit Grain"):QStringLiteral("Grain"));const auto preview=[this,&dialog,live,target,value,originalLayer,amount,size,roughness,seed,previewEnabled]{if(!previewEnabled->isChecked()){if(live)session_.previewAdjustment(target,originalLayer.adjustment);else restoreLayer(document_.get(), session_, target, originalLayer);}else if(live)session_.previewAdjustment(target,value());else previewFilter(&dialog,target,originalLayer,[a=amount->value(),z=size->value(),r=roughness->value(),seed](EditorSession &s){return s.applyGrain(a,z,r,seed);},fullSizePreview);canvas_->invalidateDocument();};connect(amount,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,preview);connect(size,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,preview);connect(roughness,qOverload<double>(&QDoubleSpinBox::valueChanged),&dialog,preview);
    addScrubRow(form, tr("Amount"), amount); addScrubRow(form, tr("Size"), size, true); addScrubRow(form, tr("Roughness"), roughness); layout->addLayout(form); layout->addWidget(previewEnabled); connect(previewEnabled,&QCheckBox::toggled,&dialog,preview);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    hideLivePreview(dialog, live);
    const int result = runFloatingDialog(dialog);
    if(result==QDialog::Accepted){previewEnabled->setChecked(true);preview();}else if(live)session_.previewAdjustment(target,originalAdjustment);else restoreLayer(document_.get(), session_, target, originalLayer);
    session_.endEdit();syncDocumentViews();
}

void MainWindow::blackWhiteDialog()
{
    Layer *active = session_.activeLayer();
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Black & White");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Black & White"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;

    auto make = [&dialog](double min, double max, double val) {
        auto *field = new QDoubleSpinBox(&dialog);
        field->setRange(min, max);
        field->setValue(val);
        field->setDecimals(0);
        field->setSuffix(QStringLiteral(" %"));
        return field;
    };

    auto *reds = make(-200, 300, 40);
    auto *yellows = make(-200, 300, 60);
    auto *greens = make(-200, 300, 40);
    auto *cyans = make(-200, 300, 60);
    auto *blues = make(-200, 300, 20);
    auto *magentas = make(-200, 300, 80);

    auto *tint = new QCheckBox(tr("Tint"), &dialog);
    tint->setToolTip(tr("Color the result while keeping its tones, for a sepia or a cyanotype"));

    auto *tintHue = new QDoubleSpinBox(&dialog);
    tintHue->setRange(0, 360);
    tintHue->setValue(40);
    tintHue->setDecimals(0);
    tintHue->setSuffix(QStringLiteral("°"));

    auto *tintSaturation = new QDoubleSpinBox(&dialog);
    tintSaturation->setRange(0, 100);
    tintSaturation->setValue(20);
    tintSaturation->setDecimals(0);
    tintSaturation->setSuffix(QStringLiteral(" %"));

    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));

    const QJsonObject originalAdjustment = active->adjustment;
    const Layer originalLayer = *active;

    rememberFilter(session_, dialog, live, QStringLiteral("blackWhite"), {
        {QStringLiteral("reds"), reds}, {QStringLiteral("yellows"), yellows}, {QStringLiteral("greens"), greens},
        {QStringLiteral("cyans"), cyans}, {QStringLiteral("blues"), blues}, {QStringLiteral("magentas"), magentas},
        {QStringLiteral("tintHue"), tintHue}, {QStringLiteral("tintSaturation"), tintSaturation}});
    rememberToggle(session_, dialog, live, QStringLiteral("blackWhite.tint"), tint);
    if (live) {
        const QJsonObject saved = originalAdjustment.value(QStringLiteral("blackWhiteSettings")).toObject();
        reds->setValue(saved.value(QStringLiteral("reds")).toDouble(40));
        yellows->setValue(saved.value(QStringLiteral("yellows")).toDouble(60));
        greens->setValue(saved.value(QStringLiteral("greens")).toDouble(40));
        cyans->setValue(saved.value(QStringLiteral("cyans")).toDouble(60));
        blues->setValue(saved.value(QStringLiteral("blues")).toDouble(20));
        magentas->setValue(saved.value(QStringLiteral("magentas")).toDouble(80));
        tint->setChecked(saved.value(QStringLiteral("tint")).toBool(false));
        tintHue->setValue(saved.value(QStringLiteral("tintHue")).toDouble(40));
        tintSaturation->setValue(saved.value(QStringLiteral("tintSaturation")).toDouble(20));
    }

    const auto value = [&] {
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("Black & White")},
            {QStringLiteral("blackWhiteSettings"), QJsonObject{
                {QStringLiteral("reds"), reds->value()},
                {QStringLiteral("yellows"), yellows->value()},
                {QStringLiteral("greens"), greens->value()},
                {QStringLiteral("cyans"), cyans->value()},
                {QStringLiteral("blues"), blues->value()},
                {QStringLiteral("magentas"), magentas->value()},
                {QStringLiteral("tint"), tint->isChecked()},
                {QStringLiteral("tintHue"), tintHue->value()},
                {QStringLiteral("tintSaturation"), tintSaturation->value()}
            }}
        };
    };

    session_.beginEdit(live ? QStringLiteral("Edit Black & White") : QStringLiteral("Black & White"));

    const auto preview = [this, &dialog, live, target, value, originalLayer, reds, yellows, greens, cyans, blues, magentas, tint, tintHue, tintSaturation, previewEnabled] {
        if (!previewEnabled->isChecked()) {
            if (live) session_.previewAdjustment(target, originalLayer.adjustment);
            else {
                restoreLayer(document_.get(), session_, target, originalLayer);
            }
        } else if (live) {
            session_.previewAdjustment(target, value());
        } else {
            const std::array<float, 6> weights = {
                float(reds->value() / 100.0), float(yellows->value() / 100.0), float(greens->value() / 100.0),
                float(cyans->value() / 100.0), float(blues->value() / 100.0), float(magentas->value() / 100.0)
            };
            previewFilter(&dialog, target, originalLayer, [weights, t = tint->isChecked(), h = tintHue->value(), saturation = tintSaturation->value() / 100.0](EditorSession &s) {
                return s.applyBlackWhite(weights.data(), t, h, saturation);
            });
        }
        canvas_->invalidateDocument();
    };

    connect(reds, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(yellows, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(greens, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(cyans, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(blues, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(magentas, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(tint, &QCheckBox::toggled, &dialog, preview);
    connect(tintHue, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(tintSaturation, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);

    addScrubRow(form, tr("Reds"), reds);
    addScrubRow(form, tr("Yellows"), yellows);
    addScrubRow(form, tr("Greens"), greens);
    addScrubRow(form, tr("Cyans"), cyans);
    addScrubRow(form, tr("Blues"), blues);
    addScrubRow(form, tr("Magentas"), magentas);
    form->addRow(tint);
    auto *tintHueRow = sliderField(tintHue);
    auto *tintSatRow = sliderField(tintSaturation);
    auto *tintHueLabel = new ScrubLabel(tr("Hue"), tintHue, 1.0, std::nullopt, &dialog);
    auto *tintSatLabel = new ScrubLabel(tr("Saturation"), tintSaturation, 1.0, std::nullopt, &dialog);
    form->addRow(tintHueLabel, tintHueRow);
    form->addRow(tintSatLabel, tintSatRow);
    auto updateTintVisibility = [tint, tintHueRow, tintSatRow, tintHueLabel, tintSatLabel] {
        const bool on = tint->isChecked();
        tintHueRow->setEnabled(on);
        tintSatRow->setEnabled(on);
        tintHueLabel->setEnabled(on);
        tintSatLabel->setEnabled(on);
    };
    updateTintVisibility();
    connect(tint, &QCheckBox::toggled, &dialog, updateTintVisibility);

    layout->addLayout(form);
    layout->addWidget(previewEnabled);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    hideLivePreview(dialog, live);
    const int result = runFloatingDialog(dialog);
    if (result == QDialog::Accepted) {
        previewEnabled->setChecked(true);
        preview();
    } else if (live) {
        session_.previewAdjustment(target, originalAdjustment);
    } else {
        restoreLayer(document_.get(), session_, target, originalLayer);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::colorBalanceDialog()
{
    Layer *active = session_.activeLayer();
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Color Balance");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Color Balance"));
    auto *layout = new QVBoxLayout(&dialog);

    auto make = [&dialog](double val) {
        auto *field = new QDoubleSpinBox(&dialog);
        field->setRange(-100, 100);
        field->setValue(val);
        field->setDecimals(0);
        return field;
    };

    auto *sCR = make(0); auto *sMG = make(0); auto *sYB = make(0);
    auto *mCR = make(0); auto *mMG = make(0); auto *mYB = make(0);
    auto *hCR = make(0); auto *hMG = make(0); auto *hYB = make(0);

    auto *preserveLuminosity = new QCheckBox(tr("Preserve Luminosity"), &dialog);
    preserveLuminosity->setChecked(true);

    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));

    const QJsonObject originalAdjustment = active->adjustment;
    const Layer originalLayer = *active;

    rememberFilter(session_, dialog, live, QStringLiteral("colorBalance"), {
        {QStringLiteral("shadowCR"), sCR}, {QStringLiteral("shadowMG"), sMG}, {QStringLiteral("shadowYB"), sYB},
        {QStringLiteral("midCR"), mCR}, {QStringLiteral("midMG"), mMG}, {QStringLiteral("midYB"), mYB},
        {QStringLiteral("highCR"), hCR}, {QStringLiteral("highMG"), hMG}, {QStringLiteral("highYB"), hYB}});
    rememberToggle(session_, dialog, live, QStringLiteral("colorBalance.preserve"), preserveLuminosity);
    if (live) {
        const QJsonObject saved = originalAdjustment.value(QStringLiteral("colorBalanceSettings")).toObject();
        sCR->setValue(saved.value(QStringLiteral("shadowCyanRed")).toDouble(0));
        sMG->setValue(saved.value(QStringLiteral("shadowMagentaGreen")).toDouble(0));
        sYB->setValue(saved.value(QStringLiteral("shadowYellowBlue")).toDouble(0));
        mCR->setValue(saved.value(QStringLiteral("midCyanRed")).toDouble(0));
        mMG->setValue(saved.value(QStringLiteral("midMagentaGreen")).toDouble(0));
        mYB->setValue(saved.value(QStringLiteral("midYellowBlue")).toDouble(0));
        hCR->setValue(saved.value(QStringLiteral("highlightCyanRed")).toDouble(0));
        hMG->setValue(saved.value(QStringLiteral("highlightMagentaGreen")).toDouble(0));
        hYB->setValue(saved.value(QStringLiteral("highlightYellowBlue")).toDouble(0));
        preserveLuminosity->setChecked(saved.value(QStringLiteral("preserveLuminosity")).toBool(true));
    }

    auto *tabs = new QTabWidget(&dialog);
    auto createTab = [&](QDoubleSpinBox *cr, QDoubleSpinBox *mg, QDoubleSpinBox *yb) {
        auto *tab = new QWidget(&dialog);
        auto *tabForm = new QFormLayout(tab);
        cr->setProperty("sliderTrack", QStringLiteral("cyanRed")); mg->setProperty("sliderTrack", QStringLiteral("magentaGreen")); yb->setProperty("sliderTrack", QStringLiteral("yellowBlue"));
        addScrubRow(tabForm, tr("Cyan / Red"), cr);
        addScrubRow(tabForm, tr("Magenta / Green"), mg);
        addScrubRow(tabForm, tr("Yellow / Blue"), yb);
        return tab;
    };
    tabs->addTab(createTab(sCR, sMG, sYB), tr("Shadows"));
    tabs->addTab(createTab(mCR, mMG, mYB), tr("Midtones"));
    tabs->addTab(createTab(hCR, hMG, hYB), tr("Highlights"));
    tabs->setCurrentIndex(1); // Default to Midtones

    const auto value = [&] {
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("Color Balance")},
            {QStringLiteral("colorBalanceSettings"), QJsonObject{
                {QStringLiteral("shadowCyanRed"), sCR->value()},
                {QStringLiteral("shadowMagentaGreen"), sMG->value()},
                {QStringLiteral("shadowYellowBlue"), sYB->value()},
                {QStringLiteral("midCyanRed"), mCR->value()},
                {QStringLiteral("midMagentaGreen"), mMG->value()},
                {QStringLiteral("midYellowBlue"), mYB->value()},
                {QStringLiteral("highlightCyanRed"), hCR->value()},
                {QStringLiteral("highlightMagentaGreen"), hMG->value()},
                {QStringLiteral("highlightYellowBlue"), hYB->value()},
                {QStringLiteral("preserveLuminosity"), preserveLuminosity->isChecked()}
            }}
        };
    };

    session_.beginEdit(live ? QStringLiteral("Edit Color Balance") : QStringLiteral("Color Balance"));

    const auto preview = [this, &dialog, live, target, value, originalLayer, sCR, sMG, sYB, mCR, mMG, mYB, hCR, hMG, hYB, preserveLuminosity, previewEnabled] {
        if (!previewEnabled->isChecked()) {
            if (live) session_.previewAdjustment(target, originalLayer.adjustment);
            else restoreLayer(document_.get(), session_, target, originalLayer);
        } else if (live) {
            session_.previewAdjustment(target, value());
        } else {
            const std::array<float, 3> shadows = { float(sCR->value() / 100.0), float(sMG->value() / 100.0), float(sYB->value() / 100.0) };
            const std::array<float, 3> midtones = { float(mCR->value() / 100.0), float(mMG->value() / 100.0), float(mYB->value() / 100.0) };
            const std::array<float, 3> highlights = { float(hCR->value() / 100.0), float(hMG->value() / 100.0), float(hYB->value() / 100.0) };
            previewFilter(&dialog, target, originalLayer, [shadows, midtones, highlights, preserve = preserveLuminosity->isChecked()](EditorSession &s) {
                return s.applyColorBalance(shadows.data(), midtones.data(), highlights.data(), preserve);
            });
        }
        canvas_->invalidateDocument();
    };

    for (auto *f : {sCR, sMG, sYB, mCR, mMG, mYB, hCR, hMG, hYB}) {
        connect(f, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    }
    connect(preserveLuminosity, &QCheckBox::toggled, &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);

    layout->addWidget(tabs);
    layout->addWidget(preserveLuminosity);
    layout->addWidget(previewEnabled);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    hideLivePreview(dialog, live);
    const int result = runFloatingDialog(dialog);
    if (result == QDialog::Accepted) {
        previewEnabled->setChecked(true);
        preview();
    } else if (live) {
        session_.previewAdjustment(target, originalAdjustment);
    } else {
        restoreLayer(document_.get(), session_, target, originalLayer);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::cameraRawDialog()
{
    Layer *active = session_.activeLayer();
    if (!active || active->image.isNull()) return;
    const QUuid target = active->id;

    const CanvasWidget::Tool previousTool = canvas_->tool();
    CameraRawDialog dialog(this, session_, target, [this] {
        canvas_->invalidateDocument();
        syncDocumentViews(false);
    });

    if (auto *wbBtn = dialog.whiteBalanceEyedropper()) {
        connect(wbBtn, &QPushButton::toggled, &dialog, [this, &dialog, wbBtn, previousTool](bool checked) {
            canvas_->setTool(checked ? CanvasWidget::Tool::Eyedropper : previousTool);
            if (!checked) {
                colorSampleOverride_ = {};
            } else {
                colorSampleOverride_ = [this, &dialog, wbBtn, previousTool](const QPoint &point) {
                    const auto sampled = session_.levelsSampleAt(point);
                    if (sampled) {
                        dialog.sampleWhiteBalance(*sampled);
                    }
                    wbBtn->setChecked(false);
                    colorSampleOverride_ = {};
                    canvas_->setTool(previousTool);
                };
            }
        });
    }

    runFloatingDialog(dialog);
    colorSampleOverride_ = {};
    canvas_->setTool(previousTool);
    syncDocumentViews();
}

void MainWindow::gaussianBlurDialog()
{
    Layer *active = session_.activeLayer();
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Gaussian Blur");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    const Layer original = *active;
    const QJsonObject originalAdjustment = active->adjustment;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Gaussian Blur"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *radius = new QDoubleSpinBox(&dialog);
    radius->setObjectName(QStringLiteral("gaussianBlurRadius"));
    radius->setDecimals(1);
    radius->setRange(.1, 250);
    radius->setValue(live ? originalAdjustment.value(QStringLiteral("blurRadius")).toDouble(5.0) : 5.0);   // mac FilterSettings.radius
    radius->setSuffix(tr(" px"));
    addScrubRow(form, tr("Radius"), radius, true);
    layout->addLayout(form);
    auto *preserve=new QCheckBox(tr("Preserve Transparency"),&dialog);preserve->setObjectName(QStringLiteral("gaussianPreserveTransparency"));preserve->setVisible(!live);layout->addWidget(preserve);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    layout->addWidget(previewEnabled);

    rememberFilter(session_, dialog, live, QStringLiteral("gaussianBlur"), {{QStringLiteral("radius"), radius}});
    session_.beginEdit(live ? QStringLiteral("Edit Gaussian Blur") : QStringLiteral("Gaussian Blur"));
    const auto value = [&] {
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("Gaussian Blur")},
            {QStringLiteral("blurRadius"), radius->value()}
        };
    };
    const auto preview = [this, &dialog, live, target, original, value, radius, preserve, previewEnabled] {
        if (!previewEnabled->isChecked()) {
            if (live) session_.previewAdjustment(target, original.adjustment);
            else restoreLayer(document_.get(), session_, target, original);
        } else if (live) {
            session_.previewAdjustment(target, value());
        } else {
            previewFilter(&dialog, target, original, [r = radius->value(), keep = preserve->isChecked()](EditorSession &s) { return s.applyGaussianBlur(r, keep); });
        }
        canvas_->invalidateDocument();
    };
    connect(radius, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    connect(preserve,&QCheckBox::toggled,&dialog,preview);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    preview();   // the panel opens already showing its result, as mac beginFilter does

    hideLivePreview(dialog, live);
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        previewEnabled->setChecked(true);
        preview();
    } else {
        if (live) session_.previewAdjustment(target, originalAdjustment);
        else restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::motionBlurDialog()
{
    Layer *active = session_.activeLayer();
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Motion Blur");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    const Layer original = *active;
    const QJsonObject originalAdjustment = active->adjustment;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Motion Blur"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *angle = new QDoubleSpinBox(&dialog);
    angle->setRange(-90, 90);
    angle->setValue(live ? originalAdjustment.value(QStringLiteral("motionAngle")).toDouble(0.0) : 0.0);
    angle->setSuffix(tr("°"));
    auto *distance = new QDoubleSpinBox(&dialog);
    distance->setRange(1, 2000);
    distance->setValue(live ? originalAdjustment.value(QStringLiteral("motionDistance")).toDouble(10.0) : 10.0);
    distance->setSuffix(tr(" px"));
    addScrubRow(form, tr("Angle"), angle);
    addScrubRow(form, tr("Distance"), distance, true);
    layout->addLayout(form);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    layout->addWidget(previewEnabled);

    rememberFilter(session_, dialog, live, QStringLiteral("motionBlur"), {{QStringLiteral("angle"), angle}, {QStringLiteral("distance"), distance}});
    session_.beginEdit(live ? QStringLiteral("Edit Motion Blur") : QStringLiteral("Motion Blur"));
    const auto value = [&] {
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("Motion Blur")},
            {QStringLiteral("motionAngle"), angle->value()},
            {QStringLiteral("motionDistance"), distance->value()}
        };
    };
    const auto preview = [this, &dialog, live, target, original, value, angle, distance, previewEnabled] {
        if (!previewEnabled->isChecked()) {
            if (live) session_.previewAdjustment(target, original.adjustment);
            else restoreLayer(document_.get(), session_, target, original);
        } else if (live) {
            session_.previewAdjustment(target, value());
        } else {
            previewFilter(&dialog, target, original, [a = angle->value(), d = distance->value()](EditorSession &s) { return s.applyMotionBlur(a, d); });
        }
        canvas_->invalidateDocument();
    };
    connect(angle, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(distance, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    preview();   // the panel opens already showing its result, as mac beginFilter does

    hideLivePreview(dialog, live);
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        previewEnabled->setChecked(true);
        preview();
    } else {
        if (live) session_.previewAdjustment(target, originalAdjustment);
        else restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::vignetteDialog()
{
    Layer *active = session_.activeLayer();
    // On a Vignette layer it edits the layer's own settings, live (mac 7b5ba97).
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Vignette");
    if (!active || active->group || (!live && active->image.isNull() && !active->adjustment.isEmpty())) return;
    const QUuid target = active->id;
    const Layer original = *active;
    const VignetteLayerSettings layerSettings = VignetteLayerSettings::fromJson(
        original.adjustment.value(QStringLiteral("filterLayerSettings")).toObject().value(QStringLiteral("vignette")).toObject());

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Vignette"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;

    auto *amount = new QDoubleSpinBox(&dialog);
    amount->setRange(0, 100);
    amount->setValue(35);
    amount->setSuffix(tr("%"));
    addScrubRow(form, tr("Amount"), amount);

    QColor edgeColor = live ? layerSettings.color : QColor(Qt::black);
    auto *colorBtn = new QPushButton(&dialog);
    colorBtn->setObjectName(QStringLiteral("vignetteColor"));
    const auto updateSwatch = [&] {
        colorBtn->setStyleSheet(QStringLiteral("text-align:left;padding-left:12px;background:%1;color:%2;font-weight:bold;")
                                .arg(edgeColor.name(), edgeColor.lightness() > 128 ? QStringLiteral("#000") : QStringLiteral("#fff")));
        colorBtn->setText(edgeColor.name().toUpper());
    };
    updateSwatch();
    form->addRow(tr("Color"), colorBtn);

    auto *midpoint = new QDoubleSpinBox(&dialog);
    midpoint->setRange(0, 100);
    midpoint->setValue(50);
    addScrubRow(form, tr("Midpoint"), midpoint);

    auto *roundness = new QDoubleSpinBox(&dialog);
    roundness->setRange(-100, 100);
    roundness->setValue(100);
    addScrubRow(form, tr("Roundness"), roundness);

    auto *feather = new QDoubleSpinBox(&dialog);
    feather->setRange(0, 100);
    feather->setValue(60);
    addScrubRow(form, tr("Feather"), feather);

    auto *highlights = new QDoubleSpinBox(&dialog);
    highlights->setRange(0, 100);
    highlights->setValue(25);
    addScrubRow(form, tr("Highlights"), highlights);

    layout->addLayout(form);
    if (live) {
        amount->setValue(layerSettings.amount); midpoint->setValue(layerSettings.midpoint); roundness->setValue(layerSettings.roundness);
        feather->setValue(layerSettings.feather); highlights->setValue(layerSettings.highlights); updateSwatch();
    }

    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    previewEnabled->setVisible(!live);
    layout->addWidget(previewEnabled);

    rememberFilter(session_, dialog, live, QStringLiteral("vignette"), {{QStringLiteral("amount"), amount}, {QStringLiteral("midpoint"), midpoint}, {QStringLiteral("roundness"), roundness}, {QStringLiteral("feather"), feather}, {QStringLiteral("highlights"), highlights}});
    session_.beginEdit(live ? tr("Edit Vignette") : QStringLiteral("Vignette"));
    const auto preview = [this, &dialog, target, original, amount, &edgeColor, midpoint, roundness, feather, highlights, previewEnabled, live] {
        if (live) {
            VignetteLayerSettings value;
            value.amount = amount->value(); value.color = edgeColor; value.midpoint = midpoint->value();
            value.roundness = roundness->value(); value.feather = feather->value(); value.highlights = highlights->value();
            QJsonObject adjustment = original.adjustment, filter = adjustment.value(QStringLiteral("filterLayerSettings")).toObject();
            filter.insert(QStringLiteral("vignette"), value.json());
            adjustment.insert(QStringLiteral("filterLayerSettings"), filter);
            session_.previewAdjustment(target, adjustment);
        } else if (previewEnabled->isChecked()) {
            previewFilter(&dialog, target, original, [a = amount->value(), c = edgeColor, m = midpoint->value(), r = roundness->value(), f = feather->value(), h = highlights->value()](EditorSession &s) {
                return s.applyVignette(a, c, m, r, f, h);
            });
        } else restoreLayer(document_.get(), session_, target, original);
        canvas_->invalidateDocument();
    };

    connect(colorBtn, &QPushButton::clicked, &dialog, [&] {
        const QColor originalColor = edgeColor;
        ColorPickerDialog picker(edgeColor, &dialog);
        picker.setWindowTitle(tr("Color Picker (Vignette Color)"));
        connect(&picker, &ColorPickerDialog::currentColorChanged, &dialog, [&](const QColor &next) {
            if (!next.isValid()) return;
            edgeColor = next.toRgb();
            updateSwatch();
            preview();
        });
        if (runSamplingPicker(picker) != QDialog::Accepted) {
            edgeColor = originalColor;
            updateSwatch();
            preview();
        }
    });

    connect(amount, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(midpoint, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(roundness, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(feather, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(highlights, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    preview();

    hideLivePreview(dialog, live);
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        previewEnabled->setChecked(true);
        preview();
    } else if (live) {
        session_.previewAdjustment(target, original.adjustment);
    } else {
        restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::tonalContrastDialog()
{
    Layer *active = session_.activeLayer();
    // On a Tonal Contrast layer it edits the layer's own settings, live (mac 7b5ba97).
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Tonal Contrast");
    if (!active || active->group || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    const Layer original = *active;
    const TonalLayerSettings layerSettings = TonalLayerSettings::fromJson(
        original.adjustment.value(QStringLiteral("filterLayerSettings")).toObject().value(QStringLiteral("tonal")).toObject());

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Tonal Contrast"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;

    auto *amount = new QDoubleSpinBox(&dialog);
    amount->setRange(0, 100);
    amount->setValue(50);
    amount->setSuffix(tr("%"));
    addScrubRow(form, tr("Amount"), amount);

    auto *radius = new QDoubleSpinBox(&dialog);
    radius->setRange(1, 100);
    radius->setValue(16);
    radius->setSuffix(tr(" px"));
    addScrubRow(form, tr("Radius"), radius, true);

    auto *shadows = new QDoubleSpinBox(&dialog);
    shadows->setRange(-100, 100);
    shadows->setValue(40);
    addScrubRow(form, tr("Shadows"), shadows);

    auto *midtones = new QDoubleSpinBox(&dialog);
    midtones->setRange(-100, 100);
    midtones->setValue(60);
    addScrubRow(form, tr("Midtones"), midtones);

    auto *highlights = new QDoubleSpinBox(&dialog);
    highlights->setRange(-100, 100);
    highlights->setValue(30);
    addScrubRow(form, tr("Highlights"), highlights);

    layout->addLayout(form);
    if (live) {
        amount->setValue(layerSettings.amount); radius->setValue(layerSettings.radius); shadows->setValue(layerSettings.shadows);
        midtones->setValue(layerSettings.midtones); highlights->setValue(layerSettings.highlights);
    }

    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    previewEnabled->setVisible(!live);
    layout->addWidget(previewEnabled);

    rememberFilter(session_, dialog, live, QStringLiteral("tonalContrast"), {{QStringLiteral("amount"), amount}, {QStringLiteral("radius"), radius}, {QStringLiteral("shadows"), shadows}, {QStringLiteral("midtones"), midtones}, {QStringLiteral("highlights"), highlights}});
    session_.beginEdit(live ? tr("Edit Tonal Contrast") : QStringLiteral("Tonal Contrast"));
    const auto preview = [this, &dialog, target, original, amount, radius, shadows, midtones, highlights, previewEnabled, live] {
        if (live) {
            const TonalLayerSettings value{amount->value(), radius->value(), shadows->value(), midtones->value(), highlights->value()};
            QJsonObject adjustment = original.adjustment, filter = adjustment.value(QStringLiteral("filterLayerSettings")).toObject();
            filter.insert(QStringLiteral("tonal"), value.json());
            adjustment.insert(QStringLiteral("filterLayerSettings"), filter);
            session_.previewAdjustment(target, adjustment);
        } else if (previewEnabled->isChecked()) {
            previewFilter(&dialog, target, original, [a = amount->value(), r = radius->value(), sh = shadows->value(), m = midtones->value(), h = highlights->value()](EditorSession &s) {
                return s.applyTonalContrast(a, r, sh, m, h);
            });
        } else restoreLayer(document_.get(), session_, target, original);
        canvas_->invalidateDocument();
    };

    connect(amount, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(radius, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(shadows, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(midtones, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(highlights, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    preview();

    hideLivePreview(dialog, live);
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        previewEnabled->setChecked(true);
        preview();
    } else if (live) {
        session_.previewAdjustment(target, original.adjustment);
    } else {
        restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

// The filters macOS 1.5.9–1.6.2 made adjustment layers too (Vignette, Tonal Contrast, Sharpen, Reduce Noise): one panel
// for both. As a filter it previews on the layer's pixels with a Preview checkbox and remembers what it was committed
// with; on an adjustment layer of its kind it edits the layer's own settings object (filterLayerSettings[`object`]) live,
// without a Preview checkbox (mac 2d44b8d: the layer's eye shows the picture without it).
struct NumberPanelField { QString key, label; double min, max, fallback; int decimals; QString suffix, help; bool logarithmic = false; };
static void numberPanel(MainWindow *window, EditorSession &session, CanvasWidget *canvas, const QString &kind, const QString &object,
                        const QVector<NumberPanelField> &fields, const std::function<bool(EditorSession &, const QJsonObject &)> &apply,
                        const std::function<void(QDialog &, QFormLayout *, QJsonObject &, const std::function<void()> &)> &extra,
                        const std::function<void(QWidget *, const QUuid &, const Layer &, std::function<bool(EditorSession &)>)> &previewFilter,
                        const std::function<void()> &sync)
{
    Layer *active = session.activeLayer();
    if (!active || active->group) return;
    const bool live = active->adjustment.value(QStringLiteral("kind")).toString() == kind;
    if (!live && (active->image.isNull() || session.isMaskSelected())) return;
    const QUuid target = active->id;
    const Layer original = *active;
    QJsonObject values = live ? original.adjustment.value(QStringLiteral("filterLayerSettings")).toObject().value(object).toObject()
                              : QJsonObject::fromVariantMap(session.filterMemory.value(QStringLiteral("panel.") + kind).toMap());
    QDialog dialog(window);
    dialog.setWindowTitle(kind);
    dialog.setObjectName(object + QStringLiteral("Dialog"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    QVector<QPair<QString, QDoubleSpinBox *>> boxes;
    for (const NumberPanelField &field : fields) {
        auto *box = new QDoubleSpinBox(&dialog);
        box->setObjectName(object + field.key.left(1).toUpper() + field.key.mid(1));
        box->setDecimals(field.decimals);
        box->setRange(field.min, field.max);
        box->setValue(values.value(field.key).toDouble(field.fallback));
        box->setSuffix(field.suffix);
        box->setToolTip(field.help);
        values.insert(field.key, box->value());
        addScrubRow(form, field.label, box, field.logarithmic)->setToolTip(field.help);
        boxes.append({field.key, box});
    }
    layout->addLayout(form);
    QCheckBox *previewEnabled = nullptr;
    if (!live) {
        previewEnabled = new QCheckBox(QObject::tr("Preview"), &dialog);
        previewEnabled->setChecked(true);
        previewEnabled->setObjectName(QStringLiteral("filterPreview"));
        layout->addWidget(previewEnabled);
    }
    session.beginEdit(live ? QObject::tr("Edit %1").arg(kind) : kind);
    const auto layerValue = [&] {
        QJsonObject adjustment = original.adjustment, filter = adjustment.value(QStringLiteral("filterLayerSettings")).toObject();
        filter.insert(object, values);
        adjustment.insert(QStringLiteral("filterLayerSettings"), filter);
        return adjustment;
    };
    const std::function<void()> preview = [&] {
        if (live) session.previewAdjustment(target, layerValue());
        else if (previewEnabled->isChecked()) previewFilter(&dialog, target, original, [apply, v = values](EditorSession &s) { return apply(s, v); });
        else restoreLayer(session.document().get(), session, target, original);
        canvas->invalidateDocument();
    };
    for (const auto &[key, box] : boxes)
        QObject::connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [&, key = key](double v) { values.insert(key, v); preview(); });
    if (extra) extra(dialog, form, values, preview);
    if (previewEnabled) QObject::connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    preview();
    hideLivePreview(dialog, live);
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        if (previewEnabled) previewEnabled->setChecked(true);
        preview();
        if (!live) session.filterMemory.insert(QStringLiteral("panel.") + kind, values.toVariantMap());
    } else if (live) {
        session.previewAdjustment(target, original.adjustment);
    } else {
        restoreLayer(session.document().get(), session, target, original);
    }
    session.endEdit();
    sync();
}

void MainWindow::sharpenDialog()
{
    numberPanel(this, session_, canvas_, QStringLiteral("Sharpen"), QStringLiteral("sharpen"),
        {{QStringLiteral("amount"), tr("Amount"), 0, 300, 100, 0, tr("%"), tr("How strongly edges and fine detail are brought out")},
         {QStringLiteral("radius"), tr("Radius"), .1, 20, 1, 1, tr(" px"), tr("How fine the detail it sharpens: small for crisp texture, larger for a punchier look"), true}},
        [](EditorSession &s, const QJsonObject &v) { return s.applySharpen(SharpenSettings::fromJson(v)); }, {},
        [this](QWidget *d, const QUuid &t, const Layer &o, std::function<bool(EditorSession &)> f) { previewFilter(d, t, o, std::move(f)); },
        [this] { syncDocumentViews(); });
}

void MainWindow::reduceNoiseDialog()
{
    numberPanel(this, session_, canvas_, QStringLiteral("Reduce Noise"), QStringLiteral("reduceNoise"),
        {{QStringLiteral("strength"), tr("Strength"), 0, 100, 50, 0, tr("%"), tr("How much grain is smoothed from the picture's brightness")},
         {QStringLiteral("details"), tr("Preserve Details"), 0, 100, 50, 0, tr("%"), tr("How much fine texture and edges are kept while the grain is smoothed")},
         {QStringLiteral("color"), tr("Color Noise"), 0, 100, 50, 0, tr("%"), tr("How much colored speckle is smoothed into the colors around it")}},
        [](EditorSession &s, const QJsonObject &v) { return s.applyReduceNoise(ReduceNoiseSettings::fromJson(v)); }, {},
        [this](QWidget *d, const QUuid &t, const Layer &o, std::function<bool(EditorSession &)> f) { previewFilter(d, t, o, std::move(f)); },
        [this] { syncDocumentViews(); });
}

// mac FilterSheet.rimLightControls: Glow, then each light's own section (its color, Angle, Strength, Width, Choke, and
// a button to remove it while there is more than one), then Add Light up to three.
void MainWindow::rimLightDialog()
{
    Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull() || session_.isMaskSelected()) return;
    const QUuid target = active->id;
    const Layer original = *active;
    auto settings = std::make_shared<RimLightSettings>(session_.lastRimLight.normalized());
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("rimLightDialog"));
    dialog.setWindowTitle(tr("Rim Light"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *top = new QFormLayout;
    auto *glow = new QDoubleSpinBox(&dialog); glow->setObjectName(QStringLiteral("rimGlow")); glow->setRange(0, 100); glow->setDecimals(0);
    glow->setSuffix(tr("%")); glow->setValue(settings->glow);
    addScrubRow(top, tr("Glow"), glow)->setToolTip(tr("Let the lights glow in the air around the subject, blending them into the background"));
    layout->addLayout(top);
    auto *lightsBox = new QWidget(&dialog); lightsBox->setObjectName(QStringLiteral("rimLights"));
    auto *lightsLayout = new QVBoxLayout(lightsBox); lightsLayout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(lightsBox);
    auto *add = new QPushButton(tr("Add Light"), &dialog); add->setObjectName(QStringLiteral("rimAddLight"));
    add->setToolTip(tr("Light the subject from another side as well"));
    layout->addWidget(add, 0, Qt::AlignLeft);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    layout->addWidget(previewEnabled);
    auto *status = new QLabel(&dialog); status->setEnabled(false); layout->addWidget(status);
    status->setText(RimLighting::hasSubject(previewSource(original, previewLimit).image) ? QString() : tr("Finding the subject…"));
    session_.beginEdit(QStringLiteral("Rim Light"));
    const auto preview = [this, &dialog, target, original, settings, previewEnabled, status] {
        if (previewEnabled->isChecked()) previewFilter(&dialog, target, original, [value = *settings](EditorSession &s) { return s.applyRimLight(value); });
        else restoreLayer(document_.get(), session_, target, original);
        if (RimLighting::hasSubject(previewSource(original, previewLimit).image)) status->clear();
        canvas_->invalidateDocument();
    };
    std::function<void()> rebuild;
    rebuild = [&, settings, preview] {
        while (QLayoutItem *item = lightsLayout->takeAt(0)) { if (item->widget()) item->widget()->deleteLater(); delete item; }
        for (int index = 0; index < settings->lights.size(); ++index) {
            const QUuid id = settings->lights[index].id;
            auto *section = new QWidget(lightsBox); section->setObjectName(QStringLiteral("rimLight%1").arg(index + 1));
            auto *sectionLayout = new QVBoxLayout(section); sectionLayout->setContentsMargins(0, 6, 0, 0);
            auto *line = new QFrame(section); line->setFrameShape(QFrame::HLine); sectionLayout->addWidget(line);
            auto *header = new QHBoxLayout;
            auto *title = new QLabel(tr("Light %1").arg(index + 1), section); QFont bold = title->font(); bold.setBold(true); title->setFont(bold);
            header->addWidget(title); header->addStretch();
            auto *swatch = new QPushButton(section); swatch->setObjectName(QStringLiteral("rimLightColor")); swatch->setFixedSize(28, 20);
            swatch->setToolTip(tr("Choose this light's color"));
            swatch->setStyleSheet(QStringLiteral("background:%1;border:1px solid rgba(128,128,128,.6);border-radius:4px;").arg(settings->lights[index].color.name()));
            header->addWidget(swatch);
            connect(swatch, &QPushButton::clicked, &dialog, [this, &dialog, settings, id, swatch, preview] {
                const auto light = std::find_if(settings->lights.begin(), settings->lights.end(), [id](const RimLight &l) { return l.id == id; });
                if (light == settings->lights.end()) return;
                const QColor before = light->color;
                ColorPickerDialog picker(before, &dialog);
                picker.setWindowTitle(QObject::tr("Color Picker (Rim Light)"));
                connect(&picker, &ColorPickerDialog::currentColorChanged, &dialog, [settings, id, swatch, preview](const QColor &next) {
                    for (RimLight &l : settings->lights) if (l.id == id && next.isValid()) l.color = next.toRgb();
                    swatch->setStyleSheet(QStringLiteral("background:%1;border:1px solid rgba(128,128,128,.6);border-radius:4px;").arg(next.name()));
                    preview();
                });
                if (runSamplingPicker(picker) != QDialog::Accepted) {
                    for (RimLight &l : settings->lights) if (l.id == id) l.color = before;
                    swatch->setStyleSheet(QStringLiteral("background:%1;border:1px solid rgba(128,128,128,.6);border-radius:4px;").arg(before.name()));
                    preview();
                }
            });
            if (settings->lights.size() > 1) {
                auto *remove = new QToolButton(section); remove->setObjectName(QStringLiteral("rimRemoveLight")); remove->setText(QStringLiteral("−"));
                remove->setToolTip(tr("Remove this light")); remove->setAutoRaise(true);
                header->addWidget(remove);
                connect(remove, &QToolButton::clicked, &dialog, [&rebuild, settings, id, preview] {
                    settings->lights.erase(std::remove_if(settings->lights.begin(), settings->lights.end(), [id](const RimLight &l) { return l.id == id; }),
                                           settings->lights.end());
                    QTimer::singleShot(0, [&rebuild, preview] { rebuild(); preview(); });
                });
            }
            sectionLayout->addLayout(header);
            auto *form = new QFormLayout;
            const auto field = [&](const QString &name, const QString &label, double lo, double hi, const QString &suffix, double RimLight::*member, const QString &help) {
                auto *box = new QDoubleSpinBox(section); box->setObjectName(name); box->setRange(lo, hi); box->setDecimals(0); box->setSuffix(suffix);
                box->setValue(settings->lights[index].*member); box->setToolTip(help);
                ScrubLabel *scrub = addScrubRow(form, label, box); if (!help.isEmpty()) scrub->setToolTip(help);
                connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [settings, id, member, preview](double v) {
                    for (RimLight &l : settings->lights) if (l.id == id) l.*member = v;
                    preview();
                });
            };
            field(QStringLiteral("rimAngle"), tr("Angle"), -180, 180, QString::fromUtf8("\xc2\xb0"), &RimLight::angle,
                  tr("Where the light comes from, behind the subject: 0° from the right, 90° from above"));
            field(QStringLiteral("rimStrength"), tr("Strength"), 0, 100, tr("%"), &RimLight::strength, {});
            field(QStringLiteral("rimWidth"), tr("Width"), 0, 100, tr("%"), &RimLight::width, tr("How far the light wraps around the subject's edges"));
            field(QStringLiteral("rimChoke"), tr("Choke"), 0, 100, tr("%"), &RimLight::choke,
                  tr("How the light ends on the inside: low feathers it off softly from the edge, high holds it bright and ends it crisply"));
            sectionLayout->addLayout(form);
            lightsLayout->addWidget(section);
        }
        add->setVisible(settings->lights.size() < RimLightSettings::maximumLights);
        dialog.adjustSize();
    };
    connect(add, &QPushButton::clicked, &dialog, [&rebuild, settings, preview] {
        if (settings->lights.size() >= RimLightSettings::maximumLights) return;
        settings->lights.append(settings->nextLight());
        rebuild(); preview();
    });
    connect(glow, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [settings, preview](double v) { settings->glow = v; preview(); });
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    rebuild();
    preview();
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        session_.lastRimLight = settings->normalized();
        previewEnabled->setChecked(true);
        preview();
    } else {
        restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

// mac FilterSheet.volumetricLightControls: the light's color and where to click, then Haze, Distance, Depth Contrast,
// Size, Intensity, Length and Shafts, Keep Subject Clear, and Extract Depth beside Cancel and OK.
void MainWindow::volumetricLightDialog()
{
    Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull() || session_.isMaskSelected()) return;
    const QUuid target = active->id;
    const Layer original = *active;
    auto settings = std::make_shared<VolumetricLightSettings>(session_.lastVolumetricLight.normalized());
    // The light starts on the layer's biggest bright area, in document coordinates (mac beginFilter).
    settings->center = LayerRenderer::pixelToDocument(original.transform, original.image.size()).map(VolumetricLighting::brightestPoint(original.image));
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("volumetricLightDialog"));
    dialog.setWindowTitle(tr("Volumetric Light"));
    dialog.setMinimumWidth(440);
    auto *layout = new QVBoxLayout(&dialog);
    auto *header = new QHBoxLayout;
    auto *hint = new QLabel(tr("Click or drag on the canvas to move the light"), &dialog); hint->setWordWrap(true); hint->setEnabled(false);
    header->addWidget(hint, 1);
    auto *swatch = new QPushButton(&dialog); swatch->setObjectName(QStringLiteral("volumetricColor")); swatch->setFixedSize(28, 20);
    swatch->setToolTip(tr("Choose the light's color"));
    const auto paintSwatch = [swatch](const QColor &c) { swatch->setStyleSheet(QStringLiteral("background:%1;border:1px solid rgba(128,128,128,.6);border-radius:4px;").arg(c.name())); };
    paintSwatch(settings->color);
    header->addWidget(swatch);
    layout->addLayout(header);
    auto *form = new QFormLayout;
    const auto field = [&](const QString &name, const QString &label, double VolumetricLightSettings::*member, const QString &help) {
        auto *box = new QDoubleSpinBox(&dialog); box->setObjectName(name); box->setRange(0, 100); box->setDecimals(0); box->setSuffix(tr("%"));
        box->setValue((*settings).*member); box->setToolTip(help);
        addScrubRow(form, label, box)->setToolTip(help);
        return box;
    };
    QVector<std::pair<QDoubleSpinBox *, double VolumetricLightSettings::*>> boxes{
        {field(QStringLiteral("volumetricHaze"), tr("Haze"), &VolumetricLightSettings::haze, tr("How thick the air is: haze lit by the light, thinner in front of the subject")), &VolumetricLightSettings::haze},
        {field(QStringLiteral("volumetricDistance"), tr("Distance"), &VolumetricLightSettings::distance, tr("How far into the scene the haze begins: low reaches up to the camera, high leaves all but the farthest parts clear")), &VolumetricLightSettings::distance},
        {field(QStringLiteral("volumetricDepthContrast"), tr("Depth Contrast"), &VolumetricLightSettings::depthContrast, tr("Spread out depths bunched together, such as a distant city, so the haze builds through them in steps; 0 keeps the depth as the model sees it")), &VolumetricLightSettings::depthContrast},
        {field(QStringLiteral("volumetricSize"), tr("Size"), &VolumetricLightSettings::size, tr("How big the light is")), &VolumetricLightSettings::size},
        {field(QStringLiteral("volumetricIntensity"), tr("Intensity"), &VolumetricLightSettings::intensity, tr("How bright the beams are")), &VolumetricLightSettings::intensity},
        {field(QStringLiteral("volumetricLength"), tr("Length"), &VolumetricLightSettings::length, tr("How far from the light the beams reach")), &VolumetricLightSettings::length},
        {field(QStringLiteral("volumetricShafts"), tr("Shafts"), &VolumetricLightSettings::shafts, tr("How much the beams break up into separate shafts")), &VolumetricLightSettings::shafts}};
    layout->addLayout(form);
    auto *clear = new QCheckBox(tr("Keep Subject Clear"), &dialog); clear->setObjectName(QStringLiteral("volumetricKeepSubjectClear"));
    clear->setChecked(settings->keepsSubjectClear);
    clear->setToolTip(tr("Keep the subject clear of the haze; off, it's hazed by its own distance, so a figure far off is misted"));
    layout->addWidget(clear);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    layout->addWidget(previewEnabled);
    auto *status = new QLabel(&dialog); status->setEnabled(false); layout->addWidget(status);
    if (!DepthModel::isAvailable()) status->setText(tr("The depth model isn't installed: the haze is guessed from where things sit."));
    session_.beginEdit(QStringLiteral("Volumetric Light"));
    const auto preview = [this, &dialog, target, original, settings, previewEnabled] {
        if (previewEnabled->isChecked()) previewFilter(&dialog, target, original, [value = *settings](EditorSession &s) { return s.applyVolumetricLight(value); });
        else restoreLayer(document_.get(), session_, target, original);
        canvas_->setFilterPoint(settings->center);
        canvas_->invalidateDocument();
    };
    for (const auto &[box, member] : boxes)
        connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [settings, member = member, preview](double v) { (*settings).*member = v; preview(); });
    connect(clear, &QCheckBox::toggled, &dialog, [settings, preview](bool on) { settings->keepsSubjectClear = on; preview(); });
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    const auto moved = connect(canvas_, &CanvasWidget::filterPointMoved, &dialog, [settings, preview](const QPointF &point) { settings->center = point; preview(); });
    connect(swatch, &QPushButton::clicked, &dialog, [&dialog, this, settings, paintSwatch, preview] {
        const QColor before = settings->color;
        // While the light's color is being picked, a click on the canvas samples its color rather than moving the light
        // (runSamplingPicker puts the light back on the canvas after).
        ColorPickerDialog picker(before, &dialog);
        picker.setWindowTitle(tr("Color Picker (Volumetric Light)"));
        connect(&picker, &ColorPickerDialog::currentColorChanged, &dialog, [settings, paintSwatch, preview](const QColor &next) {
            if (!next.isValid()) return;
            settings->color = next.toRgb(); paintSwatch(settings->color); preview();
        });
        if (runSamplingPicker(picker) != QDialog::Accepted) { settings->color = before; paintSwatch(before); }
        preview();
    });
    auto *buttons = new QDialogButtonBox(&dialog);
    buttons->addButton(QDialogButtonBox::Cancel);
    auto *extract = buttons->addButton(tr("Extract Depth"), QDialogButtonBox::ActionRole); extract->setObjectName(QStringLiteral("volumetricExtractDepth"));
    extract->setToolTip(tr("Close the filter and add the depth the haze goes by as a new layer: white is near, black is far"));
    extract->setEnabled(DepthModel::isAvailable());
    buttons->addButton(QDialogButtonBox::Ok);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(extract, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
    layout->addWidget(buttons);
    preview();
    const int result = runFloatingDialog(dialog);
    disconnect(moved);
    canvas_->setFilterPoint(std::nullopt);
    if (result == QDialog::Accepted) {
        session_.lastVolumetricLight = settings->normalized();
        previewEnabled->setChecked(true);
        preview();
        canvas_->setFilterPoint(std::nullopt);
    } else {
        restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    if (result == 2) {
        // Closes the filter, then adds the depth as a layer of its own.
        QString error;
        QApplication::setOverrideCursor(Qt::BusyCursor);
        const bool made = session_.extractDepth(*settings, &error);
        QApplication::restoreOverrideCursor();
        if (!made) showMessage(this, tr("Extract Depth"), error.isEmpty() ? tr("The depth couldn't be worked out for this layer.") : error);
    }
    syncDocumentViews();
}

void MainWindow::addAdjustmentLayer(const QString &kind)
{
    QJsonObject settings;
    if (kind == QStringLiteral("Gradient Map")) {
        const auto color = [](const QColor &value) {
            return QJsonObject{{QStringLiteral("red"), value.redF()},
                {QStringLiteral("green"), value.greenF()}, {QStringLiteral("blue"), value.blueF()}};
        };
        settings.insert(QStringLiteral("gradientMapSettings"), QJsonObject{
            {QStringLiteral("shadows"), color(session_.foregroundColor())},
            {QStringLiteral("highlights"), color(session_.backgroundColor())},
            {QStringLiteral("reversed"), false}
        });
    }
    if (!session_.addAdjustment(kind, settings)) return;
    syncDocumentViews();
    editAdjustmentLayer(kind);
}

// The Filter menu with the filters Settings › Filters leaves shown: Last Filter, then each group that's left after a divider
// (mac FilterMenuSettings.visibleGroups). The layers panel's filter button goes when none that can be a layer is left. A
// hidden filter's action stays the window's, for Search Commands.
void MainWindow::applyFilterMenus()
{
    if (!filterMenu_) return;
    const QSet<QString> hidden = FilterMenuSettings::hidden();
    const QList<QAction *> all = filterMenu_->actions();
    for (qsizetype i = 1; i < all.size(); ++i) { filterMenu_->removeAction(all[i]); if (all[i]->isSeparator()) delete all[i]; }
    const QStringList *names[] = {&FilterMenuSettings::layerFilters(), &FilterMenuSettings::otherFilters()};
    for (qsizetype group = 0; group < filterActions_.size(); ++group) {
        bool divided = false;
        for (qsizetype i = 0; i < filterActions_[group].size(); ++i) {
            if (hidden.contains(names[group]->at(i))) continue;
            if (!divided) { filterMenu_->addSeparator(); divided = true; }
            filterMenu_->addAction(filterActions_[group][i]);
        }
    }
    const QStringList &layers = FilterMenuSettings::layerFilters();
    if (filterLayerMenuButton_) filterLayerMenuButton_->setVisible(std::any_of(layers.begin(), layers.end(), [&](const QString &name) { return !hidden.contains(name); }));
}

void MainWindow::editAdjustmentLayer(const QString &kind)
{
    if (kind == QStringLiteral("Hue/Saturation")) hueSaturationDialog();
    else if (kind == QStringLiteral("Levels")) levelsDialog();
    else if (kind == QStringLiteral("Curves")) curvesDialog();
    else if (kind == QStringLiteral("Exposure")) exposureDialog();
    else if (kind == QStringLiteral("Gradient Map")) gradientMapDialog();
    else if (kind == QStringLiteral("Grain")) grainDialog();
    else if (kind == QStringLiteral("Black & White")) blackWhiteDialog();
    else if (kind == QStringLiteral("Color Balance")) colorBalanceDialog();
    else if (kind == QStringLiteral("Gaussian Blur")) gaussianBlurDialog();
    else if (kind == QStringLiteral("Motion Blur")) motionBlurDialog();
    else if (kind == QStringLiteral("Progressive Blur")) progressiveBlurDialog();
    else if (kind == QStringLiteral("Bloom / Glow")) bloomGlowDialog();
    else if (kind == QStringLiteral("RGB Split")) filterLayerDialog(kind);
    else if (kind == QStringLiteral("Add Noise")) addNoiseDialog();
    else if (kind == QStringLiteral("Vignette")) vignetteDialog();
    else if (kind == QStringLiteral("Lens Effects")) lensEffectsDialog();
    else if (kind == QStringLiteral("Tonal Contrast")) tonalContrastDialog();
    else if (kind == QStringLiteral("Sharpen")) sharpenDialog();
    else if (kind == QStringLiteral("Reduce Noise")) reduceNoiseDialog();
}

// mac FilterSheet.lensEffectsControls: which effect, then its own settings, each slider with its unit and help.
void MainWindow::lensEffectsDialog()
{
    Layer *active = session_.activeLayer();
    // On a Lens Effects layer it edits the layer's own settings, live (mac 7b5ba97).
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Lens Effects");
    if (!active || active->group || (!live && (active->image.isNull() || session_.isMaskSelected()))) return;
    const QUuid target = active->id;
    const Layer original = *active;

    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("lensEffectsDialog"));
    dialog.setWindowTitle(tr("Lens Effects"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto settings = std::make_shared<LensEffectSettings>(live ? lensSettingsFromJson(original.adjustment.value(QStringLiteral("filterLayerSettings")).toObject()
                                                                                      .value(QStringLiteral("lens")).toObject()).normalized()
                                                              : session_.lastLensEffects.normalized());
    std::vector<std::pair<int, std::function<bool()>>> rows;  // form row, visibility rule
    const auto showsFor = [settings](std::initializer_list<LensEffect> effects) {
        const std::vector<LensEffect> list(effects);
        return [settings, list] { return std::find(list.begin(), list.end(), settings->effect) != list.end(); };
    };
    const auto track = [&](std::function<bool()> visible) { rows.emplace_back(form->rowCount() - 1, std::move(visible)); };

    auto *effect = new QComboBox(&dialog);
    effect->setObjectName(QStringLiteral("lensEffect"));
    for (LensEffect value : LensEffectSettings::effects) effect->addItem(LensEffectSettings::effectName(value), int(value));
    effect->setCurrentIndex(std::max(0, effect->findData(int(settings->effect))));
    form->addRow(tr("Effect"), effect);

    const auto spin = [&](const QString &name, const QString &label, double min, double max, int decimals, const QString &suffix,
                          double LensEffectSettings::*field, std::function<bool()> visible, const QString &help = {}) {
        auto *box = new QDoubleSpinBox(&dialog);
        box->setObjectName(name);
        box->setDecimals(decimals);
        box->setRange(min, max);
        box->setValue((*settings).*field);
        box->setSuffix(suffix);
        box->setToolTip(help);
        box->setFixedWidth(92); // one width for every field, so every slider starts and ends in the same place (mac)
        addScrubRow(form, label, box)->setToolTip(help);
        if (!help.isEmpty()) form->itemAt(form->rowCount() - 1, QFormLayout::FieldRole)->widget()->setToolTip(help);
        track(std::move(visible));
        connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [settings, field](double v) { (*settings).*field = v; });
        return box;
    };
    const QString percent = tr("%"), degrees = QString::fromUtf8("\xc2\xb0");
    const auto flare = showsFor({LensEffect::AnamorphicFlare}), star = showsFor({LensEffect::Starburst});
    const auto mist = showsFor({LensEffect::Mist}), prism = showsFor({LensEffect::Prism}), bokeh = showsFor({LensEffect::Bokeh});
    spin(QStringLiteral("lensFlareAmount"), tr("Amount"), 0, 100, 0, percent, &LensEffectSettings::flareAmount, flare);
    spin(QStringLiteral("lensFlareLength"), tr("Length"), 1, 100, 0, percent, &LensEffectSettings::flareLength, flare,
         tr("How far the streaks reach across the picture"));
    spin(QStringLiteral("lensFlareThreshold"), tr("Threshold"), 50, 100, 0, percent, &LensEffectSettings::threshold, flare,
         tr("How bright a light has to be to flare; near 100, only the biggest, brightest spots"));
    spin(QStringLiteral("lensFlareBlue"), tr("Blue"), 0, 100, 0, percent, &LensEffectSettings::flareBlue, flare,
         tr("How far the lens's coatings turn each streak blue along its length; none keeps the light's own color"));
    spin(QStringLiteral("lensStarAmount"), tr("Amount"), 0, 100, 0, percent, &LensEffectSettings::starAmount, star);
    spin(QStringLiteral("lensStarLength"), tr("Length"), 2, 40, 0, percent, &LensEffectSettings::starLength, star,
         tr("How far the spikes reach"));
    spin(QStringLiteral("lensStarThreshold"), tr("Threshold"), 50, 100, 0, percent, &LensEffectSettings::threshold, star,
         tr("How bright a light has to be to sparkle; near 100, only the biggest, brightest spots"));
    spin(QStringLiteral("lensStarAngle"), tr("Angle"), -180, 180, 0, degrees, &LensEffectSettings::starAngle, star);
    QStringList pointNames;
    for (int points : LensEffectSettings::starPointChoices) pointNames << QString::number(points);
    auto *points = new SegmentedControl(pointNames, &dialog);
    points->setObjectName(QStringLiteral("lensStarPoints"));
    points->setToolTip(tr("How many spikes each light has, as the lens's aperture blades make them"));
    const auto *pointChoice = std::find(LensEffectSettings::starPointChoices.begin(), LensEffectSettings::starPointChoices.end(), settings->starPoints);
    points->setCurrentIndex(int(pointChoice - LensEffectSettings::starPointChoices.begin()));
    form->addRow(tr("Points"), points);
    track(star);
    spin(QStringLiteral("lensMistStrength"), tr("Strength"), 0, 100, 0, percent, &LensEffectSettings::mistStrength, mist,
         tr("How much light scatters: a soft halo around bright areas, and gently lifted shadows"));
    spin(QStringLiteral("lensMistSize"), tr("Size"), 0, 100, 0, percent, &LensEffectSettings::mistSize, mist, tr("How far the light spreads"));
    spin(QStringLiteral("lensPrismAmount"), tr("Amount"), 0, 100, 0, percent, &LensEffectSettings::prismAmount, prism);
    spin(QStringLiteral("lensPrismCopies"), tr("Copies"), 1, 8, 0, {}, &LensEffectSettings::prismCopies, prism,
         tr("How many times the picture echoes, each fainter"));
    spin(QStringLiteral("lensPrismOffset"), tr("Offset"), 0, 50, 0, percent, &LensEffectSettings::prismOffset, prism,
         tr("How far apart the copies are"));
    spin(QStringLiteral("lensPrismAngle"), tr("Angle"), -180, 180, 0, degrees, &LensEffectSettings::prismAngle, prism,
         tr("Which way the copies step"));
    spin(QStringLiteral("lensPrismBlur"), tr("Blur"), 0, 100, 0, percent, &LensEffectSettings::prismBlur, prism,
         tr("Soften the copies, more the farther they're pushed"));
    spin(QStringLiteral("lensPrismFringe"), tr("Fringe"), 0, 100, 0, percent, &LensEffectSettings::prismFringe, prism,
         tr("Split each copy's red and blue apart, as glass does; 0 keeps the copies crisp"));
    auto *direction = new SegmentedControl({tr("One Way"), tr("Both Ways")}, &dialog);
    direction->setObjectName(QStringLiteral("lensPrismDirection"));
    direction->setToolTip(tr("Copies to one side of the picture, or out to both"));
    direction->setCurrentIndex(settings->prismBothWays ? 1 : 0);
    form->addRow(tr("Direction"), direction);
    track(prism);
    spin(QStringLiteral("lensBokehSize"), tr("Size"), LensEffectSettings::bokehSizeMin, LensEffectSettings::bokehSizeMax, 1, percent,
         &LensEffectSettings::bokehRadius, bokeh, tr("How far out of focus: the size of each disc"));
    spin(QStringLiteral("lensBokehBrightness"), tr("Brightness"), 0, 100, 0, percent, &LensEffectSettings::bokehBrightness, bokeh,
         tr("How brightly lights open into discs"));
    spin(QStringLiteral("lensBokehRing"), tr("Ring"), 0, 100, 0, percent, &LensEffectSettings::bokehRing, bokeh,
         tr("Light gathered at each disc's rim, as some lenses draw it"));
    auto *shape = new QComboBox(&dialog);
    shape->setObjectName(QStringLiteral("lensBokehShape"));
    shape->setToolTip(tr("The aperture's shape: round wide open, a hexagon of blades, an anamorphic oval, or a cat's eye toward the edges"));
    for (BokehShape value : LensEffectSettings::shapes) shape->addItem(LensEffectSettings::shapeName(value), int(value));
    shape->setCurrentIndex(std::max(0, shape->findData(int(settings->bokehShape))));
    form->addRow(tr("Shape"), shape);
    track(bokeh);
    layout->addLayout(form);

    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    previewEnabled->setVisible(!live);
    layout->addWidget(previewEnabled);

    session_.beginEdit(live ? tr("Edit Lens Effects") : QStringLiteral("Lens Effects"));
    const auto layerValue = [original, settings] {
        QJsonObject adjustment = original.adjustment, filter = adjustment.value(QStringLiteral("filterLayerSettings")).toObject();
        filter.insert(QStringLiteral("lens"), lensSettingsJson(settings->normalized()));
        adjustment.insert(QStringLiteral("filterLayerSettings"), filter);
        return adjustment;
    };
    const auto updateRows = [form, rows] {
        for (const auto &[row, visible] : rows) form->setRowVisible(row, visible());
    };
    // Large layers preview off the GUI thread (previewFilter), the newest settings replacing any still waiting.
    const auto preview = [this, &dialog, target, original, settings, previewEnabled, live, layerValue] {
        if (live) session_.previewAdjustment(target, layerValue());
        else if (previewEnabled->isChecked()) previewFilter(&dialog, target, original, [value = *settings](EditorSession &s) { return s.applyLensEffects(value); });
        else restoreLayer(document_.get(), session_, target, original);
        canvas_->invalidateDocument();
    };
    const auto refresh = preview;
    for (auto *box : dialog.findChildren<QDoubleSpinBox *>()) connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, refresh);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, refresh);
    connect(effect, &QComboBox::currentIndexChanged, &dialog, [&dialog, effect, settings, updateRows, refresh] {
        settings->effect = LensEffect(effect->currentData().toInt());
        updateRows();
        dialog.adjustSize();
        refresh();
    });
    connect(points, &SegmentedControl::currentIndexChanged, &dialog, [settings, refresh](int index) {
        settings->starPoints = LensEffectSettings::starPointChoices[size_t(std::clamp(index, 0, 4))];
        refresh();
    });
    connect(direction, &SegmentedControl::currentIndexChanged, &dialog, [settings, refresh](int index) {
        settings->prismBothWays = index == 1;
        refresh();
    });
    connect(shape, &QComboBox::currentIndexChanged, &dialog, [shape, settings, refresh] {
        settings->bokehShape = BokehShape(shape->currentData().toInt());
        refresh();
    });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    updateRows();
    preview();

    hideLivePreview(dialog, live);
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        if (!live) session_.lastLensEffects = settings->normalized();
        previewEnabled->setChecked(true);
        preview();
    } else if (live) {
        session_.previewAdjustment(target, original.adjustment);
    } else {
        restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::ditherDialog()
{
    Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull()) return;
    const QUuid target = active->id;
    const Layer original = *active;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Dither"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto settings = std::make_shared<DitherSettings>(session_.lastDither.normalized());
    std::vector<std::pair<int, std::function<bool()>>> rows;  // form row, visibility rule
    const auto track = [&](std::function<bool()> visible) { rows.emplace_back(form->rowCount() - 1, std::move(visible)); };

    auto *style = new QComboBox(&dialog);
    style->setObjectName(QStringLiteral("ditherStyle"));
    const auto &groups = DitherInfo::groups();
    for (size_t group = 0; group < groups.size(); ++group) {
        if (group) style->insertSeparator(style->count());
        for (DitherStyle value : groups[group]) style->addItem(DitherInfo::styleName(value), int(value));
    }
    style->setCurrentIndex(std::max(0, style->findData(int(settings->style))));
    form->addRow(tr("Style"), style);

    const auto spin = [&](const QString &name, const QString &label, double min, double max, double value,
                          const QString &suffix, double DitherSettings::*field, std::function<bool()> visible) {
        auto *box = new QDoubleSpinBox(&dialog);
        box->setObjectName(name);
        box->setDecimals(0);
        box->setRange(min, max);
        box->setValue(value);
        box->setSuffix(suffix);
        addScrubRow(form, label, box);
        track(std::move(visible));
        connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [settings, field](double v) { (*settings).*field = v; });
        return box;
    };
    const auto style_ = [style] { return DitherStyle(style->currentData().toInt()); };
    const auto always = [] { return true; };
    const DitherSettings d = *settings;
    spin(QStringLiteral("ditherPixelSize"), tr("Pixel Size"), DitherSettings::pixelSizeMin, DitherSettings::pixelSizeMax, d.pixelSize, tr(" px"),
         &DitherSettings::pixelSize, [style_] { return DitherInfo::usesPixelSize(style_()); });
    spin(QStringLiteral("ditherTextSize"), tr("Text Size"), DitherSettings::textSizeMin, DitherSettings::textSizeMax, d.textSize, tr(" px"),
         &DitherSettings::textSize, [style_] { return style_() == DitherStyle::Ascii; });
    spin(QStringLiteral("ditherLineSpacing"), tr("Line Spacing"), DitherSettings::lineSpacingMin, DitherSettings::lineSpacingMax, d.lineSpacing, tr(" px"),
         &DitherSettings::lineSpacing, [style_] { return style_() == DitherStyle::Scanlines; });
    spin(QStringLiteral("ditherGlow"), tr("Glow"), 0, 100, d.glow, tr("%"), &DitherSettings::glow,
         [style_] { return style_() == DitherStyle::Scanlines; });
    spin(QStringLiteral("ditherDots"), tr("Dots"), 0, 100, d.dots, tr("%"), &DitherSettings::dots,
         [style_] { return style_() == DitherStyle::Scanlines; });
    spin(QStringLiteral("ditherWobble"), tr("Wobble"), DitherSettings::wobbleMin, DitherSettings::wobbleMax, d.wobble, tr(" px"),
         &DitherSettings::wobble, [style_] { return style_() == DitherStyle::Scanlines; });
    spin(QStringLiteral("ditherCellSize"), tr("Cell Size"), DitherSettings::cellSizeMin, DitherSettings::cellSizeMax, d.cellSize, tr(" px"),
         &DitherSettings::cellSize, [style_] { return DitherInfo::isHalftone(style_()); });
    spin(QStringLiteral("ditherAngle"), tr("Angle"), -90, 90, d.angle, QString::fromUtf8("\xc2\xb0"), &DitherSettings::angle,
         [style_] { return DitherInfo::isHalftone(style_()); });

    auto *characters = new QLineEdit(d.characters, &dialog);
    characters->setObjectName(QStringLiteral("ditherCharacters"));
    form->addRow(tr("Characters"), characters);
    track([style_] { return style_() == DitherStyle::Ascii; });
    connect(characters, &QLineEdit::textChanged, &dialog, [settings](const QString &text) { settings->characters = text; });

    spin(QStringLiteral("ditherLevels"), tr("Tones"), DitherSettings::levelsMin, DitherSettings::levelsMax, d.levels, {},
         &DitherSettings::levels, [style_] { return DitherInfo::hasTones(style_()); });
    spin(QStringLiteral("ditherDiffusion"), tr("Diffusion"), 0, 100, d.diffusion, tr("%"), &DitherSettings::diffusion,
         [style_] { return DitherInfo::diffuses(style_()); });
    spin(QStringLiteral("ditherDensity"), tr("Density"), -100, 100, d.density, {}, &DitherSettings::density, always);
    spin(QStringLiteral("ditherContrast"), tr("Contrast"), -100, 100, d.contrast, {}, &DitherSettings::contrast, always);

    auto *lightOnDark = new QCheckBox(tr("Light marks on dark"), &dialog);
    lightOnDark->setObjectName(QStringLiteral("ditherLightOnDark"));
    lightOnDark->setChecked(d.lightOnDark);
    form->addRow(QString(), lightOnDark);
    track([style_] { return DitherInfo::drawsMarks(style_()); });
    connect(lightOnDark, &QCheckBox::toggled, &dialog, [settings](bool on) { settings->lightOnDark = on; });

    auto *colors = new QComboBox(&dialog);
    colors->setObjectName(QStringLiteral("ditherColors"));
    colors->addItems({tr("Black & White"), tr("Two Colors"), tr("Original")});
    colors->setCurrentIndex(int(d.colors));
    form->addRow(tr("Colors"), colors);

    const auto toColor = [](const DitherColor &c) { return QColor::fromRgbF(c.red, c.green, c.blue); };
    const auto swatchStyle = [toColor](QPushButton *button, const DitherColor &c) {
        button->setStyleSheet(QStringLiteral("background-color: %1;").arg(toColor(c).name()));
    };
    auto *darkButton = new QPushButton(&dialog), *lightButton = new QPushButton(&dialog);
    darkButton->setObjectName(QStringLiteral("ditherDarkColor"));
    lightButton->setObjectName(QStringLiteral("ditherLightColor"));
    swatchStyle(darkButton, d.dark);
    swatchStyle(lightButton, d.light);
    auto *swatches = new QWidget(&dialog);
    auto *swatchLayout = new QHBoxLayout(swatches);
    swatchLayout->setContentsMargins(0, 0, 0, 0);
    swatchLayout->addWidget(new QLabel(tr("Dark"), swatches));
    swatchLayout->addWidget(darkButton);
    swatchLayout->addWidget(new QLabel(tr("Light"), swatches));
    swatchLayout->addWidget(lightButton);
    form->addRow(QString(), swatches);
    track([colors] { return colors->currentIndex() == int(DitherColors::TwoColors); });

    auto *shape = new QComboBox(&dialog);
    shape->setObjectName(QStringLiteral("ditherPixelShape"));
    shape->addItems({tr("Square"), tr("Dot")});
    shape->setCurrentIndex(d.pixelShape == DitherPixelShape::Dot ? 1 : 0);
    form->addRow(tr("Pixel Shape"), shape);
    track([settings, style_] { return settings->pixelSize > 1 && DitherInfo::usesPixelSize(style_()); });
    layout->addLayout(form);

    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    layout->addWidget(previewEnabled);

    session_.beginEdit(QStringLiteral("Dither"));
    const auto updateRows = [form, rows] {
        for (const auto &[row, visible] : rows) form->setRowVisible(row, visible());
    };
    const auto preview = [this, &dialog, target, original, settings, previewEnabled] {
        if (previewEnabled->isChecked()) previewFilter(&dialog, target, original, [value = *settings](EditorSession &s) { return s.applyDither(value); }, fullSizePreview);
        else restoreLayer(document_.get(), session_, target, original);
        canvas_->invalidateDocument();
    };
    const auto refresh = [updateRows, preview] { updateRows(); preview(); };
    for (auto *box : dialog.findChildren<QDoubleSpinBox *>()) connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, refresh);
    connect(characters, &QLineEdit::textChanged, &dialog, refresh);
    connect(lightOnDark, &QCheckBox::toggled, &dialog, refresh);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    connect(style, &QComboBox::currentIndexChanged, &dialog, [style, settings, refresh] {
        settings->style = DitherStyle(style->currentData().toInt());
        refresh();
    });
    connect(colors, &QComboBox::currentIndexChanged, &dialog, [colors, settings, refresh] {
        settings->colors = DitherColors(colors->currentIndex());
        refresh();
    });
    connect(shape, &QComboBox::currentIndexChanged, &dialog, [shape, settings, refresh] {
        settings->pixelShape = shape->currentIndex() == 1 ? DitherPixelShape::Dot : DitherPixelShape::Square;
        refresh();
    });
    const auto pickColor = [this, &dialog, settings, toColor, swatchStyle, refresh](QPushButton *button, DitherColor DitherSettings::*field) {
        const DitherColor before = (*settings).*field;
        ColorPickerDialog picker(toColor(before), &dialog);
        picker.setWindowTitle(field == &DitherSettings::dark ? tr("Color Picker (Dither Dark Color)") : tr("Color Picker (Dither Light Color)"));
        // The picture follows the color as it's picked; Cancel puts it back (mac colorPicker .dither).
        connect(&picker, &ColorPickerDialog::currentColorChanged, &dialog, [settings, field, button, swatchStyle, refresh](const QColor &next) {
            if (!next.isValid()) return;
            (*settings).*field = DitherColor{next.redF(), next.greenF(), next.blueF()};
            swatchStyle(button, (*settings).*field);
            refresh();
        });
        if (runSamplingPicker(picker) != QDialog::Accepted) (*settings).*field = before;
        swatchStyle(button, (*settings).*field);
        refresh();
    };
    connect(darkButton, &QPushButton::clicked, &dialog, [=] { pickColor(darkButton, &DitherSettings::dark); });
    connect(lightButton, &QPushButton::clicked, &dialog, [=] { pickColor(lightButton, &DitherSettings::light); });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    settings->style = style_();
    updateRows();
    preview();

    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        session_.lastDither = settings->normalized();
        previewEnabled->setChecked(true);
        preview();
    } else {
        restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::addNoiseDialog()
{
    Layer *active = session_.activeLayer();
    const bool live = active && active->adjustment.value(QStringLiteral("kind")).toString() == QStringLiteral("Add Noise");
    if (!active || (!live && active->image.isNull())) return;
    const QUuid target = active->id;
    const Layer original = *active;
    const QJsonObject originalAdjustment = active->adjustment;
    quint32 seed = live ? quint32(originalAdjustment.value(QStringLiteral("noiseSeed")).toDouble(QRandomGenerator::global()->generate()))
                        : QRandomGenerator::global()->generate();

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Add Noise"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *amount = new QDoubleSpinBox(&dialog);
    amount->setObjectName(QStringLiteral("noiseAmount"));
    amount->setDecimals(1);
    amount->setRange(.1, 400);
    amount->setValue(live ? originalAdjustment.value(QStringLiteral("noiseAmount")).toDouble(10.0) : 10.0);
    amount->setSuffix(tr(" %"));
    auto *distribution = new QComboBox(&dialog);
    distribution->addItems({tr("Uniform"), tr("Gaussian")});
    if (live && originalAdjustment.value(QStringLiteral("noiseGaussian")).toBool(false)) {
        distribution->setCurrentIndex(1);
    }
    auto *monochromatic = new QCheckBox(tr("Monochromatic"), &dialog);
    if (live) monochromatic->setChecked(originalAdjustment.value(QStringLiteral("noiseMonochromatic")).toBool(false));

    addScrubRow(form, tr("Amount"), amount, true);
    form->addRow(tr("Distribution"), distribution);
    layout->addLayout(form);
    layout->addWidget(monochromatic);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog);
    previewEnabled->setChecked(true);
    previewEnabled->setObjectName(QStringLiteral("filterPreview"));
    layout->addWidget(previewEnabled);

    rememberFilter(session_, dialog, live, QStringLiteral("addNoise"), {{QStringLiteral("amount"), amount}});
    session_.beginEdit(live ? QStringLiteral("Edit Add Noise") : QStringLiteral("Add Noise"));
    const auto value = [&] {
        return QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("Add Noise")},
            {QStringLiteral("noiseAmount"), amount->value()},
            {QStringLiteral("noiseGaussian"), distribution->currentIndex() == 1},
            {QStringLiteral("noiseMonochromatic"), monochromatic->isChecked()},
            {QStringLiteral("noiseSeed"), double(seed)}
        };
    };
    const auto preview = [this, &dialog, live, target, original, value, seed, amount, distribution, monochromatic, previewEnabled] {
        if (!previewEnabled->isChecked()) {
            if (live) session_.previewAdjustment(target, original.adjustment);
            else restoreLayer(document_.get(), session_, target, original);
        } else if (live) {
            session_.previewAdjustment(target, value());
        } else {
            previewFilter(&dialog, target, original, [a = float(amount->value()), gaussian = distribution->currentIndex() == 1, mono = monochromatic->isChecked(), seed](EditorSession &s) {
                return s.addNoiseToActiveLayer(a, gaussian, mono, seed);
            }, fullSizePreview);
        }
        canvas_->invalidateDocument();
    };
    connect(amount, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(distribution, &QComboBox::currentIndexChanged, &dialog, preview);
    connect(monochromatic, &QCheckBox::toggled, &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    hideLivePreview(dialog, live);
    if (runFloatingDialog(dialog) == QDialog::Accepted) {
        previewEnabled->setChecked(true);
        preview();
    } else {
        if (live) session_.previewAdjustment(target, originalAdjustment);
        else restoreLayer(document_.get(), session_, target, original);
    }
    session_.endEdit();
    syncDocumentViews();
}

void MainWindow::layerEffectsDialog(const std::optional<QUuid> &layerId, std::optional<LayerEffectKind> initialKind, bool adding)
{
    if (!document_ || !session_.canEditEffects()) return;
    const QUuid target = layerId.value_or(document_->activeLayerId.value_or(QUuid()));
    if (target.isNull()) return;
    EffectsDialog dialog(this, session_, target, [this]() {
        canvas_->invalidateDocument();
        canvas_->update();
    }, initialKind, adding);
    dialog.runPicker = [this](ColorPickerDialog &picker) { return runSamplingPicker(picker); };
    dialog.setProperty("noPanelUndo", true);
    runFloatingDialog(dialog);
    syncDocumentViews();
}

void MainWindow::removeBackgroundDialog()
{
    Layer *active = session_.activeLayer();
    if (!active || active->group || active->image.isNull()) return;
    const QUuid target = active->id; const Layer original = *active; const bool originalMaskSelection = session_.isMaskSelected();

    QFutureWatcher<QPair<QImage, QString>> watcher;
    QEventLoop wait;
    BusyPanel progress(this, tr("Remove Background"), tr("Detecting foreground subjects…"));
    connect(&watcher, &QFutureWatcher<QPair<QImage, QString>>::finished, &wait, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run([image = original.image] {
        QString error; QImage mask = SubjectRemoval::rawMask(image, &error); return qMakePair(mask, error);
    }));
    progress.show(); if (!watcher.isFinished()) wait.exec(); progress.finish();
    const auto detected = watcher.result();
    if (detected.first.isNull()) {
        showMessage(this, tr("Remove Background"), detected.second.isEmpty()
            ? tr("No foreground subject was detected in this layer. Try an image with a more distinct subject.") : detected.second);
        return;
    }

    QDialog dialog(this); dialog.setWindowTitle(tr("Remove Background")); auto *layout = new QVBoxLayout(&dialog);
    auto *description = new QLabel(tr("Hide the background behind a layer mask, keeping the foreground subjects. The pixels stay, so the background can be painted back at any time."), &dialog);
    description->setWordWrap(true); layout->addWidget(description);
    auto *form = new QFormLayout; auto *quality = new QComboBox(&dialog); quality->addItems({tr("Basic"), tr("Advanced")});
    auto field = [&dialog](double low, double high, double value, const QString &suffix) { auto *box = new QDoubleSpinBox(&dialog); box->setRange(low, high); box->setValue(value); box->setDecimals(0); box->setSuffix(suffix); return box; };
    // macOS FilterSettings: Refine 12 and Contrast 25 to start, then whatever the panel last committed in this document.
    auto *refine = field(0, 40, 12, tr(" px")); auto *contrast = field(0, 100, 25, tr(" %")); auto *shift = field(-10, 10, 0, tr(" px"));
    rememberFilter(session_, dialog, false, QStringLiteral("removeBackground"), {{QStringLiteral("refine"), refine}, {QStringLiteral("contrast"), contrast}, {QStringLiteral("shift"), shift}});
    quality->setCurrentIndex(session_.filterMemory.value(QStringLiteral("removeBackground.quality"), 0).toInt() == 1 ? 1 : 0);
    connect(&dialog, &QDialog::accepted, &dialog, [this, quality] { session_.filterMemory.insert(QStringLiteral("removeBackground.quality"), quality->currentIndex()); });
    form->addRow(tr("Quality"), quality); form->addRow(tr("Refine"), refine); form->addRow(tr("Contrast"), contrast); form->addRow(tr("Shift Edge"), shift); layout->addLayout(form);
    auto *previewEnabled = new QCheckBox(tr("Preview"), &dialog); previewEnabled->setChecked(true); layout->addWidget(previewEnabled);
    const auto settings = [=] { return SubjectRemovalSettings{quality->currentIndex() == 1, refine->value(), contrast->value(), shift->value()}; };
    session_.beginEdit(QStringLiteral("Remove Background"));
    const auto restore = [this, target, original, originalMaskSelection] {
        restoreLayer(document_.get(), session_, target, original);
        session_.selectMaskTarget(originalMaskSelection);
    };
    const auto preview = [this, restore, settings, previewEnabled, raw = detected.first] {
        restore();
        if (previewEnabled->isChecked()) session_.removeBackground(settings(), raw, nullptr, true);
        canvas_->invalidateDocument();
    };
    const auto qualityChanged = [=](int index) { const bool advanced = index == 1; refine->setEnabled(advanced); contrast->setEnabled(advanced); shift->setEnabled(advanced); preview(); };
    connect(quality, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, qualityChanged);
    connect(refine, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(contrast, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(shift, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, preview);
    connect(previewEnabled, &QCheckBox::toggled, &dialog, preview);
    qualityChanged(quality->currentIndex());
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    dialog.setProperty("noPanelUndo", true);
    if (runFloatingDialog(dialog) == QDialog::Accepted) { restore(); session_.removeBackground(settings(), detected.first); }
    else restore();
    session_.endEdit(); syncDocumentViews();
}

void MainWindow::cancelActiveSelectionTask()
{
    if (currentSelectionCancelToken_) {
        currentSelectionCancelToken_->store(true);
        currentSelectionCancelToken_.reset();
    }
    ++currentSelectionRequestId_;
}

void MainWindow::selectSubjectAction()
{
    if (!document_) return;

    cancelActiveSelectionTask();

    QString error;
    const auto snapshot = session_.createSelectionSnapshot(true, &error);
    if (!snapshot.valid) {
        if (!error.isEmpty()) showMessage(this, tr("Select Subject"), error);
        return;
    }

    const quint64 requestId = ++currentSelectionRequestId_;
    auto cancelToken = std::make_shared<std::atomic<bool>>(false);
    currentSelectionCancelToken_ = cancelToken;

    BusyPanel progress(this, tr("Select Subject"), tr("Selecting subject…"), [cancelToken] { cancelToken->store(true); });
    progress.show();

    QFutureWatcher<EditorSession::SelectionComputationResult> watcher;
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<EditorSession::SelectionComputationResult>::finished, &loop, &QEventLoop::quit);

    watcher.setFuture(QtConcurrent::run([snapshot, requestId, cancelToken]() {
        return EditorSession::computeSubjectSelection(snapshot, requestId, cancelToken.get());
    }));

    if (!watcher.isFinished()) loop.exec();
    progress.finish();

    if (cancelToken->load()) return;
    if (requestId != currentSelectionRequestId_) return;
    if (!session_.hasDocument() || !document_) return;

    const auto result = watcher.result();
    if (document_->id != result.documentId || session_.documentGeneration() != result.documentGeneration) {
        return;
    }

    QString applyError;
    const bool ok = session_.applySelectionResult(result, SelectionMode::Replace, QStringLiteral("Select Subject"), &applyError);
    if (!ok && !applyError.isEmpty()) {
        showMessage(this, tr("Select Subject"), applyError);
    }
    syncDocumentViews(false);
}

void MainWindow::selectObjectRequested(const QPoint &point, int mode, int edgeOffset, bool smoothEdges, bool sampleAllLayers)
{
    if (!document_) return;

    cancelActiveSelectionTask();

    QString error;
    const auto snapshot = session_.createSelectionSnapshot(sampleAllLayers, &error);
    if (!snapshot.valid) {
        if (!error.isEmpty()) showMessage(this, tr("Object Selection"), error);
        return;
    }

    const quint64 requestId = ++currentSelectionRequestId_;
    auto cancelToken = std::make_shared<std::atomic<bool>>(false);
    currentSelectionCancelToken_ = cancelToken;

    BusyPanel progress(this, tr("Object Selection"), tr("Selecting object…"), [cancelToken] { cancelToken->store(true); });
    progress.show();

    QFutureWatcher<EditorSession::SelectionComputationResult> watcher;
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<EditorSession::SelectionComputationResult>::finished, &loop, &QEventLoop::quit);

    watcher.setFuture(QtConcurrent::run([snapshot, point, edgeOffset, smoothEdges, requestId, cancelToken]() {
        return EditorSession::computeObjectSelection(snapshot, point, edgeOffset, smoothEdges, requestId, cancelToken.get());
    }));

    if (!watcher.isFinished()) loop.exec();
    progress.finish();

    if (cancelToken->load()) return;
    if (requestId != currentSelectionRequestId_) return;
    if (!session_.hasDocument() || !document_) return;

    const auto result = watcher.result();
    if (document_->id != result.documentId || session_.documentGeneration() != result.documentGeneration) {
        return;
    }

    QString applyError;
    const bool ok = session_.applySelectionResult(result, SelectionMode(mode), QStringLiteral("Object Selection"), &applyError);
    if (!ok && !applyError.isEmpty()) {
        showMessage(this, tr("Object Selection"), applyError);
    }
    syncDocumentViews(false);
}

void MainWindow::resizeImageDialog()
{
    if (!document_) return;
    finishPendingCanvasEdits();
    if (!document_) return;
    QDialog dialog(this); dialog.setWindowTitle(tr("Image Size"));
    auto *layout = new QVBoxLayout(&dialog); auto *form = new QFormLayout;
    const QSize originalSize = document_->canvasSize;
    struct Draft { double width; double height; double resolution; bool resample = true; bool locked = true; bool syncing = false; };
    auto draft = std::make_shared<Draft>(); draft->width = originalSize.width(); draft->height = originalSize.height(); draft->resolution = document_->resolution;
    auto *units = new QComboBox(&dialog); units->setObjectName(QStringLiteral("imageSizeUnits")); units->addItems({tr("Pixels"), tr("Percent"), tr("Inches"), tr("Centimeters")});
    auto *width = new QDoubleSpinBox(&dialog); width->setObjectName(QStringLiteral("imageSizeWidth")); width->setDecimals(3); width->setRange(.001, 1000000);
    auto *height = new QDoubleSpinBox(&dialog); height->setObjectName(QStringLiteral("imageSizeHeight")); height->setDecimals(3); height->setRange(.001, 1000000);
    auto *resolution = new QDoubleSpinBox(&dialog); resolution->setObjectName(QStringLiteral("imageSizeResolution")); resolution->setDecimals(3); resolution->setRange(1, 9600); resolution->setSuffix(tr(" ppi"));
    auto *sampling = new QComboBox(&dialog); sampling->setObjectName(QStringLiteral("imageSizeSampling")); sampling->addItems({tr("High quality"), tr("Smooth"), tr("Nearest neighbor")});
    auto *constrain = new QCheckBox(tr("Lock aspect ratio"), &dialog); constrain->setObjectName(QStringLiteral("imageSizeLocked")); constrain->setChecked(true);
    auto *resample = new QCheckBox(tr("Resample"), &dialog); resample->setObjectName(QStringLiteral("imageSizeResample")); resample->setChecked(true);
    auto *widthLabel = new ScrubLabel(tr("Width"), width, 1.0, std::nullopt, &dialog); widthLabel->setObjectName(QStringLiteral("imageSizeWidthLabel"));
    auto *heightLabel = new ScrubLabel(tr("Height"), height, 1.0, std::nullopt, &dialog); heightLabel->setObjectName(QStringLiteral("imageSizeHeightLabel"));
    auto *resLabel = new ScrubLabel(tr("Resolution"), resolution, 1.0, std::nullopt, &dialog); resLabel->setObjectName(QStringLiteral("imageSizeResolutionLabel"));
    form->addRow(tr("Units"), units); form->addRow(widthLabel, width); form->addRow(heightLabel, height); form->addRow(resLabel, resolution); form->addRow(tr("Sampling"), sampling);
    layout->addLayout(form); layout->addWidget(constrain); layout->addWidget(resample);
    auto *result = new QLabel(&dialog); result->setObjectName(QStringLiteral("imageSizeResult")); layout->addWidget(result);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    const auto displayed = [=](bool widthAxis) {
        const double pixels = widthAxis ? draft->width : draft->height;
        const double original = widthAxis ? originalSize.width() : originalSize.height();
        if (units->currentIndex() == 1) return pixels / original * 100;
        if (units->currentIndex() == 2) return pixels / draft->resolution;
        if (units->currentIndex() == 3) return pixels / draft->resolution * 2.54;
        return pixels;
    };
    const auto refresh = [=] {
        draft->syncing = true;
        const QString suffix = units->currentIndex() == 0 ? tr(" px") : units->currentIndex() == 1 ? tr(" %")
            : units->currentIndex() == 2 ? tr(" in") : tr(" cm");
        // Whole pixels, two places of a percent, three of an inch or centimeter.
        const int places = units->currentIndex() == 0 ? 0 : units->currentIndex() == 1 ? 2 : 3;
        width->setDecimals(places); height->setDecimals(places);
        width->setSuffix(suffix); height->setSuffix(suffix);
        // Scrubbing stays within the side and surface limits (mac 42eb9b2); typing is checked below.
        if (draft->resample && units->currentIndex() == 0) {
            const auto across = DocumentLimits::imageSizeScrubPixelRange(draft->width, draft->height, draft->locked);
            const auto down = DocumentLimits::imageSizeScrubPixelRange(draft->height, draft->width, draft->locked);
            width->setRange(across.first, across.second); height->setRange(down.first, down.second);
        } else {
            width->setRange(.001, 1000000); height->setRange(.001, 1000000);
        }
        width->setValue(displayed(true)); height->setValue(displayed(false)); resolution->setValue(draft->resolution);
        draft->syncing = false;
        const int finalWidth = qRound(draft->width), finalHeight = qRound(draft->height);
        const bool valid = finalWidth >= 1 && finalWidth <= 30000 && finalHeight >= 1 && finalHeight <= 30000
            && draft->resolution >= 1 && draft->resolution <= 9600
            && (!draft->resample || qint64(finalWidth) * finalHeight <= DocumentLimits::maxSurfacePixels);
        result->setText(valid ? tr("Result: %1 × %2 pixels").arg(finalWidth).arg(finalHeight)
                              : tr("Use 1–30,000 pixels per side, up to %1 megapixels, and 1–9,600 ppi.").arg(DocumentLimits::maxSurfaceMegapixels()));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(valid);
    };
    const auto setDimension = [=](double value, bool widthAxis) {
        if (draft->syncing || value <= 0) return;
        if (!draft->resample) {
            const double pixels = widthAxis ? originalSize.width() : originalSize.height();
            draft->resolution = pixels / value * (units->currentIndex() == 3 ? 2.54 : 1);
            refresh(); return;
        }
        const double original = widthAxis ? originalSize.width() : originalSize.height();
        double pixels = value;
        if (units->currentIndex() == 1) pixels = value / 100 * original;
        else if (units->currentIndex() == 2) pixels = value * draft->resolution;
        else if (units->currentIndex() == 3) pixels = value / 2.54 * draft->resolution;
        if (widthAxis) { draft->width = pixels; if (draft->locked) draft->height = pixels * originalSize.height() / originalSize.width(); }
        else { draft->height = pixels; if (draft->locked) draft->width = pixels * originalSize.width() / originalSize.height(); }
        refresh();
    };
    connect(width, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [=](double value) { setDimension(value, true); });
    connect(height, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [=](double value) { setDimension(value, false); });
    connect(units, &QComboBox::currentIndexChanged, &dialog, [=](int index) {
        if (!draft->resample && index < 2) { units->setCurrentIndex(2); return; } refresh();
    });
    connect(resolution, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [=](double value) {
        if (draft->syncing || value <= 0) return;
        if (draft->resample && units->currentIndex() >= 2 && draft->resolution > 0) {
            const double ratio = value / draft->resolution; draft->width *= ratio; draft->height *= ratio;
        }
        draft->resolution = value; refresh();
    });
    connect(constrain, &QCheckBox::toggled, &dialog, [=](bool value) { draft->locked = value; refresh(); });
    connect(resample, &QCheckBox::toggled, &dialog, [=](bool enabled) {
        draft->resample = enabled; constrain->setEnabled(enabled); sampling->setEnabled(enabled);
        if (auto *model = qobject_cast<QStandardItemModel *>(units->model())) { model->item(0)->setEnabled(enabled); model->item(1)->setEnabled(enabled); }
        if (!enabled) {
            draft->width = originalSize.width(); draft->height = originalSize.height(); draft->locked = true; constrain->setChecked(true);
            if (units->currentIndex() < 2) units->setCurrentIndex(2);
        }
        refresh();
    });
    refresh();
    if (dialog.exec() != QDialog::Accepted) return;
    const Sampling modes[] = {Sampling::HighQuality, Sampling::Smooth, Sampling::Nearest};
    const QSize resultSize = draft->resample ? QSize(qRound(draft->width), qRound(draft->height)) : originalSize;
    if (session_.resizeImage(resultSize, draft->resolution, modes[sampling->currentIndex()])) keepZoomRecentered();
}

void MainWindow::setLayerSearchOpen(bool open)
{
    if (!layerSearch_) return;
    if (!open && !layerSearch_->text().isEmpty()) layerSearch_->clear();
    layersTitle_->setVisible(!open); layerCount_->setVisible(!open); layerSearch_->setVisible(open);
    layerSearchButton_->setIcon(editorIcon(open ? 32 : 23));
    layerSearchButton_->setToolTip(open ? tr("Close the search") : tr("Search layers by name"));
    layerSearchButton_->setAccessibleName(open ? tr("Close search") : tr("Search layers"));
    if (open) layerSearch_->setFocus();
}

void MainWindow::applyLayerFilter()
{
    if (!layerModel_ || !layerView_) return;
    const auto selected = session_.selectedLayerIds();
    {
        const QSignalBlocker block(layerView_->selectionModel());
        layerModel_->setFilter(layerSearch_->text(), layerFilterTypes_, selected);
        for (int row = 0; row < layerModel_->rowCount(); ++row) {
            const auto index = layerModel_->index(row, 0); const auto id = layerModel_->layerId(index);
            if (id && selected.contains(*id)) layerView_->selectionModel()->select(index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
    }
    updateLayerFilterState();
}

// The funnel is tinted while a kind is on; the list gives way to "No layers match" and Clear All when nothing does.
void MainWindow::updateLayerFilterState()
{
    if (!layerFilterButton_) return;
    layerFilterButton_->setChecked(!layerFilterTypes_.isEmpty());
    const bool hasLayers = document_ && !document_->layers.isEmpty();
    layerSearchButton_->setEnabled(hasLayers || layerSearch_->isVisible());
    layerFilterButton_->setEnabled(hasLayers || !layerFilterTypes_.isEmpty());
    const bool noMatch = hasLayers && layerModel_->isFiltered() && layerModel_->rowCount() == 0;
    layerView_->setVisible(!noMatch); layerNoMatch_->setVisible(noMatch);
}

// Image Size and Canvas Size keep the zoom, so the change shows on screen, and centre the canvas again
// (macOS applyDocumentSize keepingZoom); fitting the window again made a smaller canvas look unchanged.
void MainWindow::keepZoomRecentered()
{
    auto view = canvas_->viewState(); view.pan = {};
    syncDocumentViews(); canvas_->restoreViewState(view);
}

void MainWindow::resizeCanvasDialog()
{
    if (!document_) return;
    finishPendingCanvasEdits();
    if (!document_) return;
    QDialog dialog(this); dialog.setWindowTitle(tr("Canvas Size")); dialog.setObjectName(QStringLiteral("canvasSizeDialog"));
    auto *layout = new QVBoxLayout(&dialog); auto *form = new QFormLayout;
    const int originalWidth = document_->canvasSize.width(), originalHeight = document_->canvasSize.height();
    const double resolution = document_->resolution;
    struct Draft { double width; double height; bool relative = false; bool locked = false; bool syncing = false; };
    auto draft = std::make_shared<Draft>(); draft->width = originalWidth; draft->height = originalHeight;
    auto *units = new QComboBox(&dialog); units->setObjectName(QStringLiteral("canvasSizeUnits"));
    units->addItems({tr("Pixels"), tr("Percent"), tr("Inches"), tr("Centimeters")});
    auto *width = new QDoubleSpinBox(&dialog); width->setObjectName(QStringLiteral("canvasSizeWidth")); width->setDecimals(3); width->setRange(-1000000, 1000000);
    auto *height = new QDoubleSpinBox(&dialog); height->setObjectName(QStringLiteral("canvasSizeHeight")); height->setDecimals(3); height->setRange(-1000000, 1000000);
    auto *relative = new QCheckBox(tr("Relative to current dimensions"), &dialog); relative->setObjectName(QStringLiteral("canvasSizeRelative"));
    auto *locked = new QCheckBox(tr("Lock original aspect ratio"), &dialog); locked->setObjectName(QStringLiteral("canvasSizeLocked"));
    auto *anchor = new QComboBox(&dialog); anchor->addItems({tr("Top left"), tr("Top"), tr("Top right"), tr("Left"), tr("Center"), tr("Right"), tr("Bottom left"), tr("Bottom"), tr("Bottom right")}); anchor->setCurrentIndex(4);
    auto *fill = new QComboBox(&dialog); fill->setObjectName(QStringLiteral("canvasExtension"));
    fill->addItems({tr("Transparent"), tr("Foreground"), tr("Background"), tr("Black"), tr("White"), tr("Custom")});
    auto *color = new QPushButton(tr("Choose custom color…"), &dialog); QColor extension = Qt::white; color->setEnabled(false);
    connect(fill, &QComboBox::currentIndexChanged, color, [color](int index) { color->setEnabled(index == 5); });
    const auto paintSwatch = [color, &extension] {
        QPixmap swatch(14, 14); swatch.fill(extension); color->setIcon(QIcon(swatch));
    };
    paintSwatch();
    connect(color, &QPushButton::clicked, &dialog, [&dialog, &extension, paintSwatch, this] {
        const QColor chosen = ColorPickerDialog::getColor(extension, &dialog, tr("Color Picker (Extension Color)"));
        if (chosen.isValid()) { extension = chosen; paintSwatch(); }
    });
    auto *widthLabel = new ScrubLabel(tr("Width"), width, 1.0, std::nullopt, &dialog); widthLabel->setObjectName(QStringLiteral("canvasSizeWidthLabel"));
    auto *heightLabel = new ScrubLabel(tr("Height"), height, 1.0, std::nullopt, &dialog); heightLabel->setObjectName(QStringLiteral("canvasSizeHeightLabel"));
    form->addRow(tr("Units"), units); form->addRow(widthLabel, width); form->addRow(heightLabel, height); form->addRow(tr("Anchor"), anchor);
    form->addRow(tr("Canvas extension"), fill); layout->addLayout(form); layout->addWidget(color);
    layout->insertWidget(1, relative); layout->insertWidget(2, locked);
    auto *result = new QLabel(&dialog); result->setObjectName(QStringLiteral("canvasSizeResult")); layout->addWidget(result);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    const auto displayed = [=](bool widthAxis) {
        const double original = widthAxis ? originalWidth : originalHeight;
        const double pixels = (widthAxis ? draft->width : draft->height) - (draft->relative ? original : 0);
        if (units->currentIndex() == 1) return pixels / original * 100;
        if (units->currentIndex() == 2) return pixels / resolution;
        if (units->currentIndex() == 3) return pixels / resolution * 2.54;
        return pixels;
    };
    const auto refresh = [=] {
        draft->syncing = true;
        const QString suffix = units->currentIndex() == 0 ? tr(" px") : units->currentIndex() == 1 ? tr(" %")
            : units->currentIndex() == 2 ? tr(" in") : tr(" cm");
        // Whole pixels, two places of a percent, three of an inch or centimeter.
        const int places = units->currentIndex() == 0 ? 0 : units->currentIndex() == 1 ? 2 : 3;
        width->setDecimals(places); height->setDecimals(places);
        width->setSuffix(suffix); height->setSuffix(suffix); width->setValue(displayed(true)); height->setValue(displayed(false));
        draft->syncing = false;
        const int finalWidth = qRound(draft->width), finalHeight = qRound(draft->height);
        const bool valid = finalWidth >= 1 && finalWidth <= 30000 && finalHeight >= 1 && finalHeight <= 30000;
        result->setText(valid ? tr("New: %1 × %2 pixels").arg(finalWidth).arg(finalHeight)
                              : tr("Final dimensions must be 1–30,000 pixels per side."));
        buttons->button(QDialogButtonBox::Ok)->setEnabled(valid);
    };
    const auto setDimension = [=](double value, bool widthAxis) {
        if (draft->syncing) return;
        const double original = widthAxis ? originalWidth : originalHeight;
        double pixels = value;
        if (units->currentIndex() == 1) pixels = value / 100 * original;
        else if (units->currentIndex() == 2) pixels = value * resolution;
        else if (units->currentIndex() == 3) pixels = value / 2.54 * resolution;
        const double final = pixels + (draft->relative ? original : 0);
        if (widthAxis) { draft->width = final; if (draft->locked) draft->height = final * originalHeight / originalWidth; }
        else { draft->height = final; if (draft->locked) draft->width = final * originalWidth / originalHeight; }
        refresh();
    };
    connect(width, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [=](double value) { setDimension(value, true); });
    connect(height, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [=](double value) { setDimension(value, false); });
    connect(units, &QComboBox::currentIndexChanged, &dialog, [=](int) { refresh(); });
    connect(relative, &QCheckBox::toggled, &dialog, [=](bool value) { draft->relative = value; refresh(); });
    connect(locked, &QCheckBox::toggled, &dialog, [=](bool value) {
        draft->locked = value; if (value) draft->height = draft->width * originalHeight / originalWidth; refresh();
    });
    refresh();
    if (dialog.exec() != QDialog::Accepted) return;
    std::optional<QColor> background;
    switch (fill->currentIndex()) {
    case 1: background = session_.foregroundColor(); break;
    case 2: background = session_.backgroundColor(); break;
    case 3: background = QColor(Qt::black); break;
    case 4: background = QColor(Qt::white); break;
    case 5: background = extension; break;
    default: break;
    }
    if (session_.resizeCanvas(QSize(qRound(draft->width), qRound(draft->height)), anchor->currentIndex(), background)) keepZoomRecentered();
}

void MainWindow::cropDialog()
{
    if (!document_) return;
    finishPendingCanvasEdits();
    if (!document_) return;
    QDialog dialog(this); dialog.setWindowTitle(tr("Crop"));
    auto *layout = new QVBoxLayout(&dialog); auto *form = new QFormLayout;
    auto makeField = [&dialog](int value, int maximum, const QString &name, const QString &label, ScrubLabel **outLabel) {
        auto *field = new QSpinBox(&dialog);
        field->setObjectName(name);
        field->setRange(-1000000, maximum);
        field->setValue(value);
        field->setSuffix(QObject::tr(" px"));
        if (outLabel) {
            *outLabel = new ScrubLabel(label, field, 1.0, 1.0, &dialog);
            (*outLabel)->setObjectName(name + QStringLiteral("Label"));
        }
        return field;
    };
    ScrubLabel *xLabel = nullptr;
    ScrubLabel *yLabel = nullptr;
    ScrubLabel *wLabel = nullptr;
    ScrubLabel *hLabel = nullptr;
    auto *x = makeField(0, 1000000, QStringLiteral("cropX"), tr("X"), &xLabel);
    auto *y = makeField(0, 1000000, QStringLiteral("cropY"), tr("Y"), &yLabel);
    auto *width = makeField(document_->canvasSize.width(), 30000, QStringLiteral("cropWidth"), tr("Width"), &wLabel); width->setMinimum(1);
    auto *height = makeField(document_->canvasSize.height(), 30000, QStringLiteral("cropHeight"), tr("Height"), &hLabel); height->setMinimum(1);
    form->addRow(xLabel, x); form->addRow(yLabel, y); form->addRow(wLabel, width); form->addRow(hLabel, height); layout->addLayout(form);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
    if (dialog.exec() == QDialog::Accepted && session_.crop(QRect(x->value(), y->value(), width->value(), height->value()))) { syncDocumentViews(); canvas_->fitCanvas(); }
}

void MainWindow::trimDialog()
{
    if (!document_) return;
    finishPendingCanvasEdits();
    if (!document_) return;
    TrimDialog dialog(this);
    if (dialog.exec() == QDialog::Accepted && session_.trim(dialog.options())) {
        syncDocumentViews();
        canvas_->fitCanvas();
    }
}

void MainWindow::keyboardShortcutsDialog()
{
    KeyboardShortcutsDialog dialog(this);
    dialog.exec();
}

QString MainWindow::nextUntitledTitle() const
{
    int number=1;while(true){const QString title=tr("Untitled %1").arg(number);bool used=false;for(int i=0;i<tabs_->count();++i)if((tabs_->tabText(i)==title||tabs_->tabText(i)==title+QStringLiteral(" •")))used=true;if(!used)return title;++number;}
}
void MainWindow::newProject()
{
    if(auto *unit=findChild<QComboBox *>(QStringLiteral("newCanvasUnit")))unit->setCurrentIndex(0);
    if(auto *dpi=findChild<QComboBox *>(QStringLiteral("newCanvasDpi")))dpi->setCurrentIndex(0);
    if(auto *background=findChild<QComboBox *>(QStringLiteral("newCanvasBackground")))background->setCurrentIndex(0);
    cancelActiveSelectionTask();
    suggestClipboardOnEmpty_ = true;
    installInNewTab(EditorSession(), nextUntitledTitle());
    setStartPanelShown(true);
}

void MainWindow::setStartPanelShown(bool shown)
{
    if (auto *panel = findChild<QWidget *>(QStringLiteral("newCanvasPanel"))) panel->setVisible(shown);
}

void MainWindow::removeRecentProject(const QString &path)
{
    QSettings settings;
    QStringList paths = settings.value(QStringLiteral("recentProjects")).toStringList();
    paths.removeAll(path);
    settings.setValue(QStringLiteral("recentProjects"), paths);
    rebuildOpenRecentMenu();
}

void MainWindow::importImages()
{
    const QStringList paths = QFileDialog::getOpenFileNames(this, tr("Import…"), {},
        tr("Images, Movies, PDF, SVG, Photoshop and Camera RAW Files (*.mov *.mp4 *.m4v *.qt *.pdf *.gif *.png *.jpg *.jpeg *.webp *.exr *.hdr *.hif *.heic *.heif *.tif *.tiff *.svg *.svgz *.psd *.psb *.cr2 *.cr3 *.nef *.arw *.dng *.orf *.rw2 *.pef *.raf);;Movies (*.mov *.mp4 *.m4v *.qt);;Vector Graphics (*.svg *.svgz);;Photoshop Files (*.psd *.psb);;Camera RAW Files (*.cr2 *.cr3 *.nef *.arw *.dng *.orf *.rw2 *.pef *.raf);;All Files (*)"));
    importImageFiles(paths);
}

bool MainWindow::importImageFiles(const QStringList &paths, const std::optional<QPointF> &requestedCenter, const RawOverrides &overrides, QString *error)
{
    QStringList expanded;
    for(const QString &path:paths){if(QFileInfo(path).isDir()){const QDir dir(path);for(const auto &file:dir.entryList(QDir::Files,QDir::Name|QDir::IgnoreCase)){const QString suffix=QFileInfo(file).suffix().toLower();if(QStringList{QStringLiteral("pdf"),QStringLiteral("gif"),QStringLiteral("png"),QStringLiteral("jpg"),QStringLiteral("jpeg"),QStringLiteral("webp"),QStringLiteral("tif"),QStringLiteral("tiff"),QStringLiteral("exr"),QStringLiteral("hdr"),QStringLiteral("heic"),QStringLiteral("heif"),QStringLiteral("hif"),QStringLiteral("svg"),QStringLiteral("svgz"),QStringLiteral("psd")}.contains(suffix)||RawImporter::matches(dir.filePath(file)))expanded<<dir.filePath(file);}}else expanded<<path;}

    bool imported = false;
    QStringList failures;
    // No document yet: the first successful image decides the canvas, wherever it was dropped (mac drainImports).
    const std::optional<QPointF> center = document_ ? requestedCenter : std::nullopt;
    const bool startsDocument = !document_;
    // A batch is one undo step, however many files come in; failures add nothing (mac drainImports beginEdit).
    const bool photoshopOnly = !paths.isEmpty() && std::all_of(paths.cbegin(), paths.cend(), [](const QString &path) { return PSDReader::matches(path); });
    session_.beginEdit(photoshopOnly ? QStringLiteral("Import Photoshop File") : QStringLiteral("Import"));
    for (const QString &path : expanded) {
        if (RawImporter::matches(path)) {
            // The size is checked against what the document already holds before any develop work (mac drainImports).
            int rawWidth = 0, rawHeight = 0;
            if (!RawImporter::pixelSize(path, rawWidth, rawHeight)) {
                failures << tr("%1: The image could not be read. It may be damaged or unavailable.").arg(QFileInfo(path).fileName());
                continue;
            }
            qint64 used = 0;
            if (document_) for (const Layer &l : document_->layers) used += qint64(l.image.width()) * l.image.height() + qint64(l.mask.width()) * l.mask.height();
            if (rawWidth > DocumentLimits::maxSide || rawHeight > DocumentLimits::maxSide || qint64(rawWidth) * rawHeight > DocumentLimits::documentPixelBudget() - used) {
                failures << tr("%1: This import exceeds the current %2-megapixel document budget or %3-pixel side limit.")
                    .arg(QFileInfo(path).fileName()).arg(DocumentLimits::documentBudgetMegapixels()).arg(DocumentLimits::maxSide);
                continue;
            }
            if (overrides) {
                const auto asShot = RawImporter::asShot(path);
                if (!asShot) { failures << tr("%1: The image could not be read. It may be damaged or unavailable.").arg(QFileInfo(path).fileName()); continue; }
                RawDevelopSettings settings;
                try { settings = overrides(*asShot, !RawImporter::lensProfile(path).isEmpty()); } catch (...) { session_.endEdit(); throw; }
                BusyPanel progress(this, tr("Import"), tr("Developing “%1”…").arg(QFileInfo(path).fileName()));
                progress.show();
                QFutureWatcher<QImage> watcher;
                QEventLoop loop;
                connect(&watcher, &QFutureWatcher<QImage>::finished, &loop, &QEventLoop::quit);
                watcher.setFuture(QtConcurrent::run([path, settings] { return RawImporter::develop(path, settings); }));
                if (!watcher.isFinished()) loop.exec();
                progress.finish();
                const QImage image = watcher.result();
                if (!image.isNull() && session_.insertImage(image, QFileInfo(path).completeBaseName(), center)) imported = true;
                else failures << tr("%1: The image could not be read. It may be damaged or unavailable.").arg(QFileInfo(path).fileName());
                continue;
            }
            RawDevelopDialog dialog(this, path);
            if (dialog.exec() == QDialog::Accepted) {
                QImage img = dialog.developedImage();
                if (img.isNull() || !session_.insertImage(img, QFileInfo(path).completeBaseName(), center)) {
                    failures << tr("%1: Failed to insert developed RAW image").arg(QFileInfo(path).fileName());
                    continue;
                }
                imported = true;
                if(dialog.property("openCameraRaw").toBool()){syncDocumentViews();cameraRawDialog();}
            }
            continue;
        }

        const QString suffix = QFileInfo(path).suffix().toLower();
        if (PSDReader::matches(path) || suffix == QStringLiteral("psd") || suffix == QStringLiteral("psb")) {
            qint64 usedPixels = 0;
            if (document_) {
                for (const Layer &l : document_->layers) {
                    if (!l.image.isNull()) usedPixels += (qint64(l.image.width()) * l.image.height());
                    if (!l.mask.isNull()) usedPixels += (qint64(l.mask.width()) * l.mask.height());
                }
            }
            const qint64 remaining = std::max(0LL, DocumentLimits::documentPixelBudget() - usedPixels);
            PSDImportResult result;
            QString psdError;
            if (!PSDReader::read(path, result, &psdError, remaining)) {
                failures << tr("%1: %2").arg(QFileInfo(path).fileName(), psdError);
                continue;
            }
            if (!result.conversions.isEmpty()) {
                bool confirmed = true;
                if (session_.confirmConversionsCallback()) {
                    confirmed = session_.confirmConversionsCallback()(result.conversions);
                } else {
                    PSDConversionDialog dialog(QFileInfo(path).fileName(), result.conversions, this);
                    confirmed = (dialog.exec() == QDialog::Accepted);
                }
                if (!confirmed) continue;
            }
            const auto boards = result.artboards();
            // A CMYK file making a new document: its profile is kept and chosen, for proofing and for CMYK export when
            // it's asked for (mac 896d5c8). One brought into an open document changes nothing.
            if (const auto profile = CMYKProfile::fromData(result.cmykProfile); profile && (!session_.document() || !boards.isEmpty())) adoptCMYK(*profile);
            if (!boards.isEmpty()) {
                session_.endEdit();
                for (const auto &[name, doc] : boards) { EditorSession opened; opened.setDocument(std::make_shared<Document>(doc), false); installInNewTab(std::move(opened), name); }
                session_.beginEdit(QStringLiteral("Import")); imported = true; continue;
            }
            if (!session_.insertPhotoshop(result, QFileInfo(path).completeBaseName(), center, &psdError)) {
                failures << tr("%1: %2").arg(QFileInfo(path).fileName(), psdError);
                continue;
            }
            imported = true;
            continue;
        }

        // A QuickTime or MPEG-4 movie comes in as a movie layer (mac b469ec1).
        if (MovieDecoder::isMovieFile(path)) {
            QString error;
            if (session_.insertMovie(path, center, &error)) imported = true;
            else failures << tr("%1: %2").arg(QFileInfo(path).fileName(), error);
            continue;
        }
        if (suffix == QStringLiteral("gif")) {
            QString error;
            if (session_.insertGif(path, center, &error)) imported = true;
            else failures << tr("%1: %2").arg(QFileInfo(path).fileName(), error);
            continue;
        }
        if (suffix == QStringLiteral("pdf")) {
            QString error;
            if (session_.insertPdf(path, center, &error)) imported = true;
            else failures << tr("%1: %2").arg(QFileInfo(path).fileName(), error);
            continue;
        }
        if (SvgImporter::matches(path)) {
            QString svgError;
            if (!session_.insertSvg(path, center, &svgError)) {
                failures << tr("%1: %2").arg(QFileInfo(path).fileName(), svgError.isEmpty() ? tr("Failed to insert SVG") : svgError);
                continue;
            }
            imported = true;
            continue;
        }

        QByteArray inkProfile;
        const bool startsWithThis = !session_.document();
        QString readError; QImage image = ImageImporter::read(path, &readError, &inkProfile);
        if (image.isNull() || !session_.insertImage(image, QFileInfo(path).completeBaseName(), center)) {
            failures << tr("%1: %2").arg(QFileInfo(path).fileName(), readError);
            continue;
        }
        if (const auto profile = CMYKProfile::fromData(inkProfile); profile && startsWithThis) adoptCMYK(*profile);
        imported = true;
    }
    session_.endEdit();
    // A document begun from an image remembers it, for Export and Save As, and is named after it until it's saved.
    if (imported && startsDocument && session_.document() && session_.document()->projectPath.isEmpty()) {
        for (const QString &path : std::as_const(expanded)) if (QFileInfo::exists(path)) { session_.sourceImagePath = QFileInfo(path).absoluteFilePath(); break; }
        if (!session_.sourceImagePath.isEmpty() && tabs_ && currentTab_ >= 0 && currentTab_ < tabs_->count())
            tabs_->setTabText(currentTab_, QFileInfo(session_.sourceImagePath).completeBaseName());
    }
    if (imported) syncDocumentViews();
    if (error) *error = failures.join(QLatin1Char('\n'));
    else if (!failures.isEmpty()) showMessage(this, tr("Some Images Could Not Be Imported"), failures.join(QLatin1Char('\n')));
    return imported;
}

void MainWindow::finishInlineText()
{
    if (auto *editor = inlineTextEditor()) editor->finish(true);
}

void MainWindow::noteRecentProject(const QString &path)
{
    if (path.isEmpty()) return;
    QSettings settings;
    QStringList recents = settings.value(QStringLiteral("recentProjects")).toStringList();
    recents.removeAll(path);
    recents.prepend(path);
    while (recents.size() > 20) recents.removeLast();
    settings.setValue(QStringLiteral("recentProjects"), recents);
    rebuildOpenRecentMenu();
}

QStringList MainWindow::existingRecentProjects() const
{
    QStringList result;
    for (const QString &path : recentProjects()) if (QFileInfo(path).isDir()) result << path;
    return result;
}

void MainWindow::clearRecentProjects()
{
    QSettings settings;
    settings.remove(QStringLiteral("recentProjects"));
    rebuildOpenRecentMenu();
}

void MainWindow::rebuildOpenRecentMenu()
{
    const QStringList paths = existingRecentProjects();
    if (openRecentMenu_) {
        openRecentMenu_->clear();
        for (const QString &path : paths) {
            QAction *item = openRecentMenu_->addAction(QFileInfo(path).completeBaseName());
            item->setToolTip(path);
            connect(item, &QAction::triggered, this, [this, path] { openProject(path); });
        }
        openRecentMenu_->addSeparator();
        QAction *clear = openRecentMenu_->addAction(tr("Clear Menu"));
        clear->setObjectName(QStringLiteral("commandClearRecent"));
        clear->setEnabled(!paths.isEmpty());
        connect(clear, &QAction::triggered, this, &MainWindow::clearRecentProjects);
    }
    if (auto *area = findChild<QWidget *>(QStringLiteral("startRecent"))) {
        auto *layout = static_cast<QVBoxLayout *>(area->layout());
        while (QLayoutItem *item = layout->takeAt(0)) { delete item->widget(); delete item; }
        auto *heading = new QLabel(tr("Recent projects"), area); heading->setObjectName(QStringLiteral("emptyStateHint"));
        layout->addWidget(heading);
        // The three most recent, each with a button that takes it off the list (the project itself is left alone).
        for (const QString &path : paths.mid(0, 3)) {
            auto *row = new QWidget(area); row->setObjectName(QStringLiteral("recentProjectRow"));
            auto *rowLayout = new QHBoxLayout(row); rowLayout->setContentsMargins(0, 0, 0, 0); rowLayout->setSpacing(4);
            auto *entry = new QPushButton(QFileInfo(path).completeBaseName(), row);
            entry->setObjectName(QStringLiteral("recentProjectEntry")); entry->setFlat(true); entry->setToolTip(path);
            entry->setAccessibleDescription(path);
            connect(entry, &QPushButton::clicked, this, [this, path] { openProject(path); });
            auto *remove = new QToolButton(row); remove->setObjectName(QStringLiteral("recentProjectRemove"));
            remove->setText(QStringLiteral("✕")); remove->setAutoRaise(true);
            remove->setToolTip(tr("Remove from recent projects")); remove->setAccessibleName(tr("Remove %1 from recent projects").arg(QFileInfo(path).completeBaseName()));
            connect(remove, &QToolButton::clicked, this, [this, path] { QTimer::singleShot(0, this, [this, path] { removeRecentProject(path); }); });
            rowLayout->addWidget(entry, 1); rowLayout->addWidget(remove);
            layout->addWidget(row);
        }
        area->setVisible(!paths.isEmpty());
    }
}

QStringList MainWindow::recentProjects() const
{
    QSettings settings;
    return settings.value(QStringLiteral("recentProjects")).toStringList();
}

void MainWindow::finishWriting(const QString &destination)
{
    if (destination.isEmpty()) {
        const auto keys = inFlightSaves_.keys();
        for (const QString &key : keys) {
            if (inFlightSaves_.contains(key)) {
                auto entry = inFlightSaves_.value(key);
                entry.future.waitForFinished();
                if (!entry.completed) {
                    if (entry.completion) entry.completion(entry.future.result());
                }
            }
        }
    } else {
        if (inFlightSaves_.contains(destination)) {
            auto entry = inFlightSaves_.value(destination);
            entry.future.waitForFinished();
            if (!entry.completed) {
                if (entry.completion) entry.completion(entry.future.result());
            }
        }
    }
}

bool MainWindow::hasInFlightSave(int tabIndex) const
{
    if (tabIndex < 0) return !inFlightSaves_.isEmpty();
    for (auto it = inFlightSaves_.cbegin(); it != inFlightSaves_.cend(); ++it) {
        if (it.value().tabIndex == tabIndex) return true;
    }
    if (tabIndex < workspaceTabs_.size() && workspaceTabs_[tabIndex].hasDocument()) {
        const QString path = workspaceTabs_[tabIndex].document()->projectPath;
        if (!path.isEmpty() && inFlightSaves_.contains(path)) return true;
    }
    return false;
}

QFuture<ProjectWriter::SaveResult> MainWindow::saveProjectAsync(int tabIndex, bool asNew, const QString &explicitDestination, bool isAutosave)
{
    if (tabIndex < 0) tabIndex = currentTab_;
    if (tabIndex < 0 || tabIndex >= workspaceTabs_.size()) return {};
    if (tabIndex == currentTab_) {
        workspaceTabs_[tabIndex] = session_;
    }
    EditorSession &tabSession = workspaceTabs_[tabIndex];
    if (!tabSession.hasDocument()) return {};

    const QString originalPath = tabSession.document()->projectPath;
    QString destination = explicitDestination;
    if (destination.isEmpty()) {
        if (!asNew && !originalPath.isEmpty()) {
            destination = originalPath;
        } else {
            // A document that began as an image is saved, by default, beside it and under its name (mac 2facf90).
            const QString source = originalPath.isEmpty() ? tabSession.sourceImagePath : QString();
            QString suggested = !originalPath.isEmpty() ? originalPath : source.isEmpty() ? QStringLiteral("Untitled.comp")
                : QDir(QFileInfo(source).absolutePath()).filePath(QFileInfo(source).completeBaseName() + QStringLiteral(".comp"));
            destination = QFileDialog::getSaveFileName(this, tr("Save Compositor Project"), suggested, tr("Compositor projects (*.comp)"));
            if (destination.isEmpty()) return {};
            if (!destination.endsWith(QStringLiteral(".comp"), Qt::CaseInsensitive)) destination += QStringLiteral(".comp");
        }
    }

    const bool isSaveAs = (asNew || (!originalPath.isEmpty() && destination != originalPath));

    // Serialize saves to the same destination
    finishWriting(destination);

    if (tabIndex == currentTab_) {
        finishInlineText();
        if (transformOriginalDocument_) finishPersistentTransform(true);
        canvas_->resolvePendingGradient();
        canvas_->resolvePendingDistortion();
        if (session_.hasFloatingSelection()) session_.commitSelectionTransform();
        workspaceTabs_[tabIndex] = session_;
    }

    // Derive the expected disk state from the actual destination path, never from the tab's previous project path.
    // Represent "destination must be absent" separately from "destination must match this digest."
    ProjectWriter::ExpectedDestinationState expectedState;
    if (!isSaveAs && !originalPath.isEmpty() && destination == originalPath) {
        // Ordinary save to existing project path
        if (tabDigests_.size() > tabIndex && tabDigests_[tabIndex].has_value() && tabDigests_[tabIndex]->isValid()) {
            expectedState = ProjectWriter::ExpectedDestinationState::mustMatch(*tabDigests_[tabIndex]);
        } else if (QFileInfo::exists(destination)) {
            const auto d = ProjectDigest::compute(destination);
            if (d && d->isValid()) {
                expectedState = ProjectWriter::ExpectedDestinationState::mustMatch(*d);
            } else {
                const QString msg = tr("Cannot save to “%1”: destination exists but cannot be fingerprinted (unreadable or malformed).").arg(QFileInfo(destination).fileName());
                if (!isAutosave) {
                    showMessage(this, tr("Could Not Save Project"), msg);
                    statusHint_->setText(tr("Save failed"));
                } else {
                    statusHint_->setText(tr("Autosave failed: %1").arg(msg));
                }
                QPromise<ProjectWriter::SaveResult> promise;
                promise.start();
                promise.addResult(ProjectWriter::SaveResult{ProjectWriter::SaveResult::Status::IoError, msg, std::nullopt});
                promise.finish();
                return promise.future();
            }
        } else {
            expectedState = ProjectWriter::ExpectedDestinationState::mustBeAbsent();
        }
    } else {
        // Save As to a new or chosen path (or first save of untitled)
        const bool destExists = QFileInfo::exists(destination);
        if (!destExists) {
            // For Save As to a new path, verify it remains absent immediately before installation.
            expectedState = ProjectWriter::ExpectedDestinationState::mustBeAbsent();
        } else {
            // For Save As to an existing path, capture that destination's fingerprint after the user chooses it.
            const auto destDigest = ProjectDigest::compute(destination);
            if (destDigest.has_value() && destDigest->isValid()) {
                expectedState = ProjectWriter::ExpectedDestinationState::mustMatch(*destDigest);
            } else {
                const QString msg = tr("Cannot save to “%1”: destination exists but cannot be fingerprinted (unreadable or malformed).").arg(QFileInfo(destination).fileName());
                if (!isAutosave) {
                    showMessage(this, tr("Could Not Save Project"), msg);
                    statusHint_->setText(tr("Save failed"));
                } else {
                    statusHint_->setText(tr("Autosave failed: %1").arg(msg));
                }
                QPromise<ProjectWriter::SaveResult> promise;
                promise.start();
                promise.addResult(ProjectWriter::SaveResult{ProjectWriter::SaveResult::Status::IoError, msg, std::nullopt});
                promise.finish();
                return promise.future();
            }
        }
    }

    // Capture immutable snapshot, tab identity, revision, and destination state on GUI thread
    Document snapshot = *tabSession.document();
    snapshot.projectPath = destination;
    const int capturedTabIndex = tabIndex;
    const QUuid capturedDocId = snapshot.id;
    const QString capturedOriginalPath = originalPath;
    const QString capturedDestination = destination;
    const QUuid capturedRevision = tabSession.currentRevision();

    if (tabWatchers_.size() > tabIndex && tabWatchers_[tabIndex]) {
        tabWatchers_[tabIndex]->setSaving(true);
    }

    auto future = QtConcurrent::run([snapshot, capturedDestination, expectedState]() -> ProjectWriter::SaveResult {
        return ProjectWriter::saveAtomicChecked(snapshot, capturedDestination, expectedState);
    });

    auto *watcher = new QFutureWatcher<ProjectWriter::SaveResult>(this);

    InFlightSave inFlight;
    inFlight.tabIndex = capturedTabIndex;
    inFlight.future = future;
    inFlight.watcher = watcher;
    inFlight.completed = false;
    inFlight.completion = [this, watcher, capturedTabIndex, capturedDocId, capturedOriginalPath, capturedDestination, capturedRevision, isSaveAs, isAutosave](const ProjectWriter::SaveResult &result) {
        if (!inFlightSaves_.contains(capturedDestination)) return;
        if (inFlightSaves_[capturedDestination].watcher != watcher) return;
        auto entry = inFlightSaves_.take(capturedDestination);
        if (entry.watcher) {
            entry.watcher->disconnect();
            entry.watcher->deleteLater();
        }
        onSaveCompleted(capturedTabIndex, capturedDocId, capturedOriginalPath, capturedDestination, capturedRevision, isSaveAs, result, isAutosave);
    };

    inFlightSaves_.insert(capturedDestination, inFlight);

    connect(watcher, &QFutureWatcher<ProjectWriter::SaveResult>::finished, this, [this, watcher, capturedDestination]() {
        if (inFlightSaves_.contains(capturedDestination)) {
            auto &entry = inFlightSaves_[capturedDestination];
            if (entry.watcher == watcher && !entry.completed) {
                entry.completed = true;
                const ProjectWriter::SaveResult result = watcher->result();
                if (entry.completion) entry.completion(result);
            }
        }
    });
    watcher->setFuture(future);

    return future;
}

void MainWindow::onSaveCompleted(int capturedTabIndexHint, const QUuid &capturedDocId, const QString &capturedOriginalPath, const QString &capturedDestination, const QUuid &capturedRevision, bool isSaveAs, const ProjectWriter::SaveResult &result, bool isAutosave)
{
    Q_UNUSED(isSaveAs);
    // The tab may have been dragged to another place (or another closed) while the save ran: find it by its document.
    int capturedTabIndex = capturedTabIndexHint;
    for (int i = 0; i < workspaceTabs_.size(); ++i)
        if (workspaceTabs_[i].hasDocument() && workspaceTabs_[i].document()->id == capturedDocId) { capturedTabIndex = i; break; }
    const bool tabMatches = (capturedTabIndex >= 0 && capturedTabIndex < workspaceTabs_.size()
        && workspaceTabs_[capturedTabIndex].hasDocument()
        && workspaceTabs_[capturedTabIndex].document()->id == capturedDocId
        && (workspaceTabs_[capturedTabIndex].document()->projectPath == capturedOriginalPath
            || workspaceTabs_[capturedTabIndex].document()->projectPath == capturedDestination));

    if (result.status == ProjectWriter::SaveResult::Status::Success) {
        if (capturedTabIndex >= 0 && capturedTabIndex < tabPendingExternalChange_.size()) {
            tabPendingExternalChange_[capturedTabIndex] = false;
            tabPendingExternalDigest_[capturedTabIndex] = std::nullopt;
            if (tabPendingExternalDoc_.size() > capturedTabIndex) tabPendingExternalDoc_[capturedTabIndex] = nullptr;
        }

        if (tabMatches) {
            workspaceTabs_[capturedTabIndex].document()->projectPath = capturedDestination;
            setupWatcherForTab(capturedTabIndex, capturedDestination);
            if (tabDigests_.size() > capturedTabIndex) tabDigests_[capturedTabIndex] = result.installedDigest;
            if (tabWatchers_.size() > capturedTabIndex && tabWatchers_[capturedTabIndex]) {
                if (result.installedDigest) tabWatchers_[capturedTabIndex]->setKnownDigest(*result.installedDigest);
                tabWatchers_[capturedTabIndex]->setSaving(false);
            }

            noteRecentProject(capturedDestination);

            if (capturedTabIndex == currentTab_) {
                if (document_) document_->projectPath = capturedDestination;
                if (session_.hasDocument()) session_.document()->projectPath = capturedDestination;
                session_.markSaved(capturedRevision);
                workspaceTabs_[capturedTabIndex] = session_;
                removeRecovery(capturedTabIndex);
                refreshTitle();
                if (!isAutosave) {
                    statusHint_->setText(tr("Saved %1").arg(QFileInfo(capturedDestination).fileName()));
                } else {
                    statusHint_->setText(tr("Autosaved %1").arg(QFileInfo(capturedDestination).fileName()));
                }
            } else {
                workspaceTabs_[capturedTabIndex].markSaved(capturedRevision);
                tabs_->setTabText(capturedTabIndex, QFileInfo(capturedDestination).fileName());
                removeRecovery(capturedTabIndex);
            }
        }
    } else if (result.status == ProjectWriter::SaveResult::Status::Conflict) {
        if (tabWatchers_.size() > capturedTabIndex && tabWatchers_[capturedTabIndex]) {
            tabWatchers_[capturedTabIndex]->setSaving(false);
        }
        if (!isAutosave) {
            showMessage(this, tr("Save Conflict"),
                tr("Conflict detected: “%1” was created or modified externally while saving. Save was cancelled to avoid overwriting changes.").arg(QFileInfo(capturedDestination).fileName()));
            statusHint_->setText(tr("Save conflict detected"));
        } else {
            statusHint_->setText(tr("Autosave conflict detected"));
        }

        // Report any genuine external change that arrived during save and survived the save attempt
        if (tabPendingExternalChange_.value(capturedTabIndex, false) && tabPendingExternalDigest_.value(capturedTabIndex).has_value()) {
            const QString path = (workspaceTabs_.size() > capturedTabIndex && workspaceTabs_[capturedTabIndex].hasDocument())
                                 ? workspaceTabs_[capturedTabIndex].document()->projectPath : capturedDestination;
            const ProjectDigest survivingDigest = *tabPendingExternalDigest_[capturedTabIndex];
            const bool isDirty = (capturedTabIndex == currentTab_) ? session_.isModified() : workspaceTabs_[capturedTabIndex].isModified();
            if (isDirty) {
                if (capturedTabIndex == currentTab_ && !isAutosave) {
                    promptExternalChange(capturedTabIndex, path, survivingDigest);
                }
            } else {
                std::shared_ptr<Document> candidateDoc = (tabPendingExternalDoc_.size() > capturedTabIndex)
                                                        ? tabPendingExternalDoc_[capturedTabIndex] : nullptr;
                tabPendingExternalChange_[capturedTabIndex] = false;
                tabPendingExternalDigest_[capturedTabIndex] = std::nullopt;
                if (tabPendingExternalDoc_.size() > capturedTabIndex) tabPendingExternalDoc_[capturedTabIndex] = nullptr;
                if (!candidateDoc) {
                    try {
                        candidateDoc = std::make_shared<Document>(ProjectReader::load(path));
                        candidateDoc->projectPath = path;
                    } catch (...) {}
                }
                if (candidateDoc) {
                    if (capturedTabIndex == currentTab_) {
                        session_.setDocument(std::make_shared<Document>(*candidateDoc), false);
                        session_.markSaved();
                        workspaceTabs_[capturedTabIndex] = session_;
                        if (tabWatchers_.size() > capturedTabIndex && tabWatchers_[capturedTabIndex]) {
                            tabWatchers_[capturedTabIndex]->setKnownDigest(survivingDigest);
                        }
                        tabDigests_[capturedTabIndex] = survivingDigest;
                        syncDocumentViews();
                        refreshTitle();
                    } else {
                        workspaceTabs_[capturedTabIndex].setDocument(std::make_shared<Document>(*candidateDoc), false);
                        workspaceTabs_[capturedTabIndex].markSaved();
                        if (tabWatchers_.size() > capturedTabIndex && tabWatchers_[capturedTabIndex]) {
                            tabWatchers_[capturedTabIndex]->setKnownDigest(survivingDigest);
                        }
                        tabDigests_[capturedTabIndex] = survivingDigest;
                    }
                }
            }
        }
    } else {
        if (tabWatchers_.size() > capturedTabIndex && tabWatchers_[capturedTabIndex]) {
            tabWatchers_[capturedTabIndex]->setSaving(false);
        }
        if (!isAutosave) {
            showMessage(this, tr("Could Not Save Project"), result.errorMessage);
            statusHint_->setText(tr("Save failed"));

            if (tabPendingExternalChange_.value(capturedTabIndex, false) && tabPendingExternalDigest_.value(capturedTabIndex).has_value()) {
                const QString path = (workspaceTabs_.size() > capturedTabIndex && workspaceTabs_[capturedTabIndex].hasDocument())
                                     ? workspaceTabs_[capturedTabIndex].document()->projectPath : capturedDestination;
                const ProjectDigest survivingDigest = *tabPendingExternalDigest_[capturedTabIndex];
                if (capturedTabIndex == currentTab_) {
                    promptExternalChange(capturedTabIndex, path, survivingDigest);
                }
            }
        } else {
            statusHint_->setText(tr("Autosave failed: %1").arg(result.errorMessage));
        }
    }
}

bool MainWindow::saveProject(bool wait, const QString &explicitDestination)
{
    if (!session_.hasDocument()) return true;
    if (session_.document()->projectPath.isEmpty()) return saveProjectAs(explicitDestination, wait);
    const QString dest = explicitDestination.isEmpty() ? session_.document()->projectPath : explicitDestination;
    auto future = saveProjectAsync(currentTab_, false, dest);
    if (wait) {
        finishWriting(dest);
        return future.result().status == ProjectWriter::SaveResult::Status::Success;
    }
    return true;
}

bool MainWindow::saveProjectAs(const QString &explicitDestination, bool wait)
{
    if (!session_.hasDocument()) return true;
    QString path = explicitDestination;
    if (path.isEmpty()) {
        path = QFileDialog::getSaveFileName(this, tr("Save Compositor Project"),
            !session_.document()->projectPath.isEmpty() ? session_.document()->projectPath : session_.sourceImagePath.isEmpty() ? QStringLiteral("Untitled.comp")
                : QDir(QFileInfo(session_.sourceImagePath).absolutePath()).filePath(QFileInfo(session_.sourceImagePath).completeBaseName() + QStringLiteral(".comp")),
            tr("Compositor projects (*.comp)"));
        if (path.isEmpty()) return false;
    }
    if (!path.endsWith(QStringLiteral(".comp"), Qt::CaseInsensitive)) path += QStringLiteral(".comp");
    auto future = saveProjectAsync(currentTab_, true, path);
    if (wait) {
        finishWriting(path);
        return future.result().status == ProjectWriter::SaveResult::Status::Success;
    }
    return true;
}

bool MainWindow::saveProjectAs(bool wait)
{
    return saveProjectAs(QString(), wait);
}

bool MainWindow::confirmReplacement()
{
    finishWriting();
    if (!document_ || !session_.isModified()) return true;
    // The saved project, or before that the name its tab shows (the image it was opened from, an artboard's, or
    // Untitled), so it never asks about an Untitled the tab doesn't show (mac bf3ff57 savePromptName).
    QString name = QFileInfo(document_->projectPath).fileName();
    if (name.isEmpty() && tabs_ && currentTab_ >= 0 && currentTab_ < tabs_->count()) {
        name = tabs_->tabText(currentTab_);
        name.remove(QStringLiteral(" •"));
    }
    if (name.isEmpty()) name = tr("Untitled");
    const auto choice = showMessage(this, tr("Unsaved Changes"), tr("Save changes to %1?").arg(name),
        tr("Your changes will be lost if you don’t save them."),
        QMessageBox::Save | QMessageBox::Cancel | QMessageBox::Discard, QMessageBox::Save);
    if (choice == QMessageBox::Save) return saveProject(true);
    return choice == QMessageBox::Discard;
}

void MainWindow::setupWatcherForTab(int tabIndex, const QString &path)
{
    if (tabIndex < 0 || tabIndex >= workspaceTabs_.size()) return;

    while (tabWatchers_.size() <= tabIndex) tabWatchers_.push_back(nullptr);
    while (tabDigests_.size() <= tabIndex) tabDigests_.push_back(std::nullopt);
    while (tabPendingExternalChange_.size() <= tabIndex) tabPendingExternalChange_.push_back(false);
    while (tabPendingExternalDigest_.size() <= tabIndex) tabPendingExternalDigest_.push_back(std::nullopt);
    while (tabPendingExternalDoc_.size() <= tabIndex) tabPendingExternalDoc_.push_back(nullptr);

    if (tabWatchers_[tabIndex]) {
        tabWatchers_[tabIndex]->stop();
        tabWatchers_[tabIndex]->deleteLater();
        tabWatchers_[tabIndex] = nullptr;
    }

    if (path.isEmpty() || !QFileInfo::exists(path)) {
        tabDigests_[tabIndex] = std::nullopt;
        return;
    }

    auto *watcher = new ProjectWatcher(path, this);
    const auto initialDigest = ProjectDigest::compute(path);
    tabDigests_[tabIndex] = initialDigest;
    if (initialDigest) {
        watcher->setKnownDigest(*initialDigest);
    }

    const QUuid capturedDocId = (workspaceTabs_.size() > tabIndex && workspaceTabs_[tabIndex].hasDocument())
                                ? workspaceTabs_[tabIndex].document()->id : QUuid();

    // The tab is found from the watcher each time: reordering the strip or closing an earlier tab moves it, and a
    // stale index would make every later external change look like it belonged to another document.
    connect(watcher, &ProjectWatcher::packageValidatedExternally, this,
        [this, watcher, capturedDocId](uint64_t reqId, const QString &changedPath, const std::optional<ProjectDigest> &expectedDigest, const ProjectDigest &newDigest, const std::shared_ptr<Document> &loadedDoc) {
            const int current = int(tabWatchers_.indexOf(watcher));
            if (current < 0) return;
            handleExternalChangeValidated(current, capturedDocId, reqId, changedPath, expectedDigest, newDigest, loadedDoc);
    });
    connect(watcher, &ProjectWatcher::packageRemovedExternally, this, [this, watcher](const QString &removedPath) {
        const int current = int(tabWatchers_.indexOf(watcher));
        if (current >= 0) handleExternalRemoval(current, removedPath);
    });

    tabWatchers_[tabIndex] = watcher;
}

ProjectWatcher *MainWindow::tabWatcher(int tabIndex) const
{
    if (tabIndex >= 0 && tabIndex < tabWatchers_.size()) return tabWatchers_.at(tabIndex);
    return nullptr;
}

void MainWindow::handleExternalRemoval(int tabIndex, const QString &path)
{
    if (tabIndex < 0 || tabIndex >= workspaceTabs_.size()) return;
    if (tabIndex == currentTab_) {
        statusHint_->setText(tr("“%1” was removed from disk").arg(QFileInfo(path).fileName()));
        refreshTitle();
    }
}

void MainWindow::handleExternalChange(int tabIndex, const QString &path, const ProjectDigest &newDigest)
{
    if (tabIndex < 0 || tabIndex >= workspaceTabs_.size()) return;
    if (!workspaceTabs_[tabIndex].hasDocument()) return;
    const QUuid docId = workspaceTabs_[tabIndex].document()->id;
    const uint64_t reqId = (tabWatchers_.size() > tabIndex && tabWatchers_[tabIndex]) ? tabWatchers_[tabIndex]->currentRequestId() : 0;
    const auto expDigest = (tabDigests_.size() > tabIndex) ? tabDigests_[tabIndex] : std::nullopt;
    handleExternalChangeValidated(tabIndex, docId, reqId, path, expDigest, newDigest, nullptr);
}

void MainWindow::handleExternalChangeValidated(int tabIndex, const QUuid &capturedDocId, uint64_t requestId, const QString &path, const std::optional<ProjectDigest> &expectedDigest, const ProjectDigest &newDigest, const std::shared_ptr<Document> &loadedDoc)
{
    // Apply results only if the tab, path, request identity, and current known digest still match.
    if (tabIndex < 0 || tabIndex >= workspaceTabs_.size()) return;
    if (!workspaceTabs_[tabIndex].hasDocument()) return;
    if (workspaceTabs_[tabIndex].document()->id != capturedDocId) return;
    if (workspaceTabs_[tabIndex].document()->projectPath != path) return;
    if (tabWatchers_.size() <= tabIndex || !tabWatchers_[tabIndex] || tabWatchers_[tabIndex]->currentRequestId() != requestId) return;
    if (tabDigests_.size() <= tabIndex || tabDigests_[tabIndex] != expectedDigest) return;

    std::shared_ptr<Document> candidateDoc = loadedDoc;
    if (!candidateDoc) {
        try {
            candidateDoc = std::make_shared<Document>(ProjectReader::load(path));
            candidateDoc->projectPath = path;
        } catch (...) {
            return;
        }
    }

    const bool hasSaveInFlight = hasInFlightSave(tabIndex);
    if (hasSaveInFlight) {
        // While a save is active on this tab, inspection cannot reload the document,
        // open a conflict prompt, or change the save’s captured revision or disk baseline.
        // Record it as pending for this tab so it is not lost.
        while (tabPendingExternalChange_.size() <= tabIndex) tabPendingExternalChange_.push_back(false);
        while (tabPendingExternalDigest_.size() <= tabIndex) tabPendingExternalDigest_.push_back(std::nullopt);
        while (tabPendingExternalDoc_.size() <= tabIndex) tabPendingExternalDoc_.push_back(nullptr);

        tabPendingExternalChange_[tabIndex] = true;
        tabPendingExternalDigest_[tabIndex] = newDigest;
        tabPendingExternalDoc_[tabIndex] = candidateDoc;
        return;
    }

    const bool isDirty = (tabIndex == currentTab_) ? session_.isModified() : workspaceTabs_[tabIndex].isModified();
    if (isDirty && tabIndex == currentTab_) {
        workspaceTabs_[tabIndex] = session_;
    }
    if (!isDirty) {
        // Clean tab: reload in place preserving viewport, selection, and active layer
        if (tabIndex == currentTab_) {
            const double zoom = canvas_->zoom();
            const QPointF pan = canvas_->panOffset();
            const std::optional<QUuid> activeId = document_ ? document_->activeLayerId : std::nullopt;
            const std::optional<QImage> sel = document_ ? document_->selection : std::nullopt;

            auto docPtr = std::make_shared<Document>(*candidateDoc);
            if (sel.has_value()) {
                docPtr->selection = *sel;
            }
            session_.setDocument(docPtr, false);
            workspaceTabs_[tabIndex] = session_;

            if (activeId) {
                for (const auto &l : docPtr->layers) {
                    if (l.id == *activeId) {
                        session_.selectLayer(*activeId);
                        break;
                    }
                }
            }
            session_.markSaved();
            if (tabWatchers_.size() > tabIndex && tabWatchers_[tabIndex]) {
                tabWatchers_[tabIndex]->setKnownDigest(newDigest);
            }
            tabDigests_[tabIndex] = newDigest;
            tabPendingExternalChange_[tabIndex] = false;
            tabPendingExternalDigest_[tabIndex] = std::nullopt;
            if (tabPendingExternalDoc_.size() > tabIndex) tabPendingExternalDoc_[tabIndex] = nullptr;

            syncDocumentViews();
            canvas_->setZoom(zoom);
            canvas_->setPanOffset(pan);
            refreshTitle();
            statusHint_->setText(tr("Reloaded %1 (external change)").arg(QFileInfo(path).fileName()));
        } else {
            auto docPtr = std::make_shared<Document>(*candidateDoc);
            workspaceTabs_[tabIndex].setDocument(docPtr, false);
            workspaceTabs_[tabIndex].markSaved();
            if (tabWatchers_.size() > tabIndex && tabWatchers_[tabIndex]) {
                tabWatchers_[tabIndex]->setKnownDigest(newDigest);
            }
            tabDigests_[tabIndex] = newDigest;
            tabPendingExternalChange_[tabIndex] = false;
            tabPendingExternalDigest_[tabIndex] = std::nullopt;
            if (tabPendingExternalDoc_.size() > tabIndex) tabPendingExternalDoc_[tabIndex] = nullptr;
            tabs_->setTabText(tabIndex, QFileInfo(path).fileName());
        }
    } else {
        // Dirty tab: defer prompt if inactive tab or in-progress edits
        tabPendingExternalChange_[tabIndex] = true;
        tabPendingExternalDigest_[tabIndex] = newDigest;
        if (tabPendingExternalDoc_.size() > tabIndex) tabPendingExternalDoc_[tabIndex] = candidateDoc;

        const bool isFrontmost = (tabIndex == currentTab_);
        const bool isBusy = transformOriginalDocument_.has_value() || session_.isPainting() || canvas_->editorInteractionBlocked();
        if (!isFrontmost || isBusy) {
            return;
        }
        promptExternalChange(tabIndex, path, newDigest);
    }
}

void MainWindow::promptExternalChange(int tabIndex, const QString &path, const ProjectDigest &newDigest)
{
    if (tabIndex < 0 || tabIndex >= workspaceTabs_.size()) return;
    if (tabIndex != currentTab_) return;

    const QString fileName = QFileInfo(path).fileName();
    const auto choice = showMessage(this,
        tr("“%1” was changed on disk.").arg(fileName),
        tr("Another app changed this project. You can revert to the version on disk, losing your unsaved changes, or keep what you have."),
        QString(),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);

    tabPendingExternalChange_[tabIndex] = false;
    tabPendingExternalDigest_[tabIndex] = std::nullopt;

    if (choice == QMessageBox::Yes) {
        // Revert: reload candidate from disk or use pre-loaded candidateDoc
        std::shared_ptr<Document> candidateDoc = (tabPendingExternalDoc_.size() > tabIndex) ? tabPendingExternalDoc_[tabIndex] : nullptr;
        if (!candidateDoc) {
            try {
                candidateDoc = std::make_shared<Document>(ProjectReader::load(path));
                candidateDoc->projectPath = path;
            } catch (...) {
                return;
            }
        }
        if (tabPendingExternalDoc_.size() > tabIndex) tabPendingExternalDoc_[tabIndex] = nullptr;

        const double zoom = canvas_->zoom();
        const QPointF pan = canvas_->panOffset();
        const std::optional<QUuid> activeId = document_ ? document_->activeLayerId : std::nullopt;
        const std::optional<QImage> sel = document_ ? document_->selection : std::nullopt;

        auto docPtr = std::make_shared<Document>(*candidateDoc);
        if (sel.has_value()) {
            docPtr->selection = *sel;
        }
        session_.setDocument(docPtr, false);
        workspaceTabs_[tabIndex] = session_;

        if (activeId) {
            for (const auto &l : docPtr->layers) {
                if (l.id == *activeId) {
                    session_.selectLayer(*activeId);
                    break;
                }
            }
        }
        session_.markSaved();
        if (tabWatchers_.size() > tabIndex && tabWatchers_[tabIndex]) {
            tabWatchers_[tabIndex]->setKnownDigest(newDigest);
        }
        tabDigests_[tabIndex] = newDigest;
        syncDocumentViews();
        canvas_->setZoom(zoom);
        canvas_->setPanOffset(pan);
        refreshTitle();
        statusHint_->setText(tr("Reverted to %1 from disk").arg(fileName));
    } else {
        // Keep Mine: retain local document and dirty state, update knownDigest to candidate so we don't prompt again for same change
        if (tabWatchers_.size() > tabIndex && tabWatchers_[tabIndex]) {
            tabWatchers_[tabIndex]->setKnownDigest(newDigest);
        }
        tabDigests_[tabIndex] = newDigest;
        if (tabPendingExternalDoc_.size() > tabIndex) tabPendingExternalDoc_[tabIndex] = nullptr;
    }
}

QString MainWindow::recoveryPath(int tabIndex) const
{
    if (tabIndex < 0) tabIndex = currentTab_;
    if (tabIndex >= 0 && tabIndex < tabRecoveryPaths_.size()) return tabRecoveryPaths_.at(tabIndex);
    return {};
}

QString MainWindow::recoveryDirectory() const
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("recovery"));
}

QString MainWindow::newRecoveryPath() const
{
    return QDir(recoveryDirectory()).filePath(QStringLiteral("Untitled-%1.comp").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
}

void MainWindow::removeRecovery(int tabIndex)
{
    const QString path = recoveryPath(tabIndex);
    if (!path.isEmpty()) finishWriting(path);
    const QString root = QDir(recoveryDirectory()).absolutePath() + QLatin1Char('/');
    if (!path.isEmpty() && QFileInfo(path).isDir() && QFileInfo(path).absoluteFilePath().startsWith(root)) QDir(path).removeRecursively();
}

QFuture<ProjectWriter::SaveResult> MainWindow::saveRecoveryAsync(int tabIndex)
{
    if (tabIndex < 0) tabIndex = currentTab_;
    if (tabIndex < 0 || tabIndex >= workspaceTabs_.size()) return {};
    if (tabIndex == currentTab_) {
        workspaceTabs_[tabIndex] = session_;
    }
    EditorSession &tabSession = workspaceTabs_[tabIndex];
    if (!tabSession.hasDocument()) return {};
    const QString recoveryDest = tabRecoveryPaths_.value(tabIndex);
    if (recoveryDest.isEmpty()) return {};
    if (inFlightSaves_.contains(recoveryDest)) return {};

    if (tabIndex == currentTab_) {
        finishInlineText();
        if (transformOriginalDocument_) finishPersistentTransform(true);
        canvas_->resolvePendingGradient();
        canvas_->resolvePendingDistortion();
        if (session_.hasFloatingSelection()) session_.commitSelectionTransform();
        workspaceTabs_[tabIndex] = session_;
    }

    QDir().mkpath(recoveryDirectory());

    Document snapshot = *tabSession.document();
    snapshot.projectPath = recoveryDest;

    auto future = QtConcurrent::run([snapshot, recoveryDest]() -> ProjectWriter::SaveResult {
        return ProjectWriter::saveAtomicChecked(snapshot, recoveryDest, ProjectWriter::ExpectedDestinationState::any());
    });

    auto *watcher = new QFutureWatcher<ProjectWriter::SaveResult>(this);

    InFlightSave inFlight;
    inFlight.tabIndex = tabIndex;
    inFlight.future = future;
    inFlight.watcher = watcher;
    inFlight.completed = false;
    inFlight.completion = [this, watcher, recoveryDest](const ProjectWriter::SaveResult &result) {
        if (!inFlightSaves_.contains(recoveryDest)) return;
        if (inFlightSaves_[recoveryDest].watcher != watcher) return;
        auto entry = inFlightSaves_.take(recoveryDest);
        if (entry.watcher) {
            entry.watcher->disconnect();
            entry.watcher->deleteLater();
        }
        if (result.status != ProjectWriter::SaveResult::Status::Success) {
            statusHint_->setText(tr("Autosave failed: %1").arg(result.errorMessage));
        }
    };

    inFlightSaves_.insert(recoveryDest, inFlight);

    connect(watcher, &QFutureWatcher<ProjectWriter::SaveResult>::finished, this, [this, watcher, recoveryDest]() {
        if (inFlightSaves_.contains(recoveryDest)) {
            auto &entry = inFlightSaves_[recoveryDest];
            if (entry.watcher == watcher && !entry.completed) {
                entry.completed = true;
                const ProjectWriter::SaveResult result = watcher->result();
                if (entry.completion) entry.completion(result);
            }
        }
    });
    watcher->setFuture(future);
    return future;
}

void MainWindow::autosave()
{
    stashCurrentTab();
    for (int i = 0; i < workspaceTabs_.size(); ++i) {
        EditorSession &candidate = workspaceTabs_[i];
        const auto &doc = candidate.document();
        // A panel's preview is on the document until it closes: saved then, never what is only being tried out.
        if (!doc || !candidate.isModified() || candidate.isPainting() || candidate.isEditing()) continue;
        if (doc->projectPath.isEmpty()) {
            saveRecoveryAsync(i);
        } else {
            const QString dest = doc->projectPath;
            if (inFlightSaves_.contains(dest)) continue;
            saveProjectAsync(i, false, dest, /*isAutosave=*/true);
        }
    }
}

void MainWindow::offerRecovery()
{
    if (document_) return;
    QDir root(recoveryDirectory());
    const QStringList recoveries = root.entryList({QStringLiteral("*.comp")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
    if (recoveries.isEmpty()) return;
    const auto choice = showMessage(this, tr("Recover Unsaved Project"),
        tr("CompositorLX found %n unsaved recovery copy/copies. Restore them?", nullptr, recoveries.size()),
        QString(), QMessageBox::Yes | QMessageBox::Discard, QMessageBox::Yes);
    if (choice != QMessageBox::Yes) {
        for (const QString &entry : recoveries) QDir(root.filePath(entry)).removeRecursively();
        return;
    }
    int restored = 0;
    QStringList failures;
    for (const QString &entry : recoveries) {
        const QString path = root.filePath(entry);
        try {
            auto recovered = std::make_shared<Document>(ProjectReader::load(path)); recovered->projectPath.clear();
            EditorSession recoveredSession; recoveredSession.setDocument(std::move(recovered), false);
            if (restored == 0 && workspaceTabs_.size() == 1 && !document_) {
                session_ = std::move(recoveredSession); workspaceTabs_[0] = session_; tabRecoveryPaths_[0] = path; syncDocumentViews();
            } else {
                installInNewTab(std::move(recoveredSession), tr("Untitled")); tabRecoveryPaths_[currentTab_] = path;
            }
            ++restored;
        } catch (const ProjectError &error) {
            failures << tr("%1: %2").arg(entry, error.message());
        }
    }
    if (!failures.isEmpty()) showMessage(this, tr("Some Projects Could Not Be Recovered"), failures.join(QLatin1Char('\n')));
    if (restored > 0) statusHint_->setText(tr("Recovered %n unsaved project(s)", nullptr, restored));
}

void MainWindow::chooseProject()
{
    // A project is a folder ending in .comp: the dialog picks that folder (or, navigated into it, the folder itself).
    const QString path = QFileDialog::getExistingDirectory(this, tr("Open Project — Choose a .comp Folder"),
                                                            existingRecentProjects().isEmpty() ? QString() : QFileInfo(existingRecentProjects().constFirst()).absolutePath(),
                                                            QFileDialog::ShowDirsOnly);
    if (!path.isEmpty()) openProject(path);
}

void MainWindow::exportPng(bool jpegDefault)
{
    finishInlineText();
    if (!document_) {
        showMessage(this, tr("Export Image"), tr("Open a project before exporting."));
        return;
    }
    QImage image = LayerRenderer::flattened(*document_);
    if (image.isNull()) {
        showMessage(this, tr("Export Failed"), tr("The canvas is too large to allocate for export."));
        return;
    }
    QByteArray jpegData;
    if (jpegDefault) {
        QSettings settings; const int quality = std::clamp(settings.value(QStringLiteral("jpegExportQuality"), 85).toInt(), 0, 100);
        QDialog dialog(this); dialog.setObjectName(QStringLiteral("jpegExportDialog")); dialog.setWindowTitle(tr("Export JPEG"));
        auto *layout = new QVBoxLayout(&dialog);
        // The encoded JPEG, fitted or zoomed (100% is one image pixel per screen pixel), dragged or scrolled around;
        // double-click switches between Fit and 100% (mac ac6f309).
        auto *zoomRow = new QHBoxLayout;
        auto *zoomTitle = new QLabel(tr("Export JPEG"), &dialog); QFont titleFont = zoomTitle->font(); titleFont.setBold(true); titleFont.setPointSizeF(titleFont.pointSizeF() * 1.3); zoomTitle->setFont(titleFont);
        auto *fitButton = new QPushButton(tr("Fit"), &dialog); fitButton->setObjectName(QStringLiteral("jpegZoomFit"));
        auto *zoomInButton = new QPushButton(QStringLiteral("+"), &dialog); zoomInButton->setObjectName(QStringLiteral("jpegZoomIn")); zoomInButton->setFixedWidth(34);
        auto *zoomOutButton = new QPushButton(QStringLiteral("−"), &dialog); zoomOutButton->setObjectName(QStringLiteral("jpegZoomOut")); zoomOutButton->setFixedWidth(34);
        zoomRow->addWidget(zoomTitle); zoomRow->addStretch(); zoomRow->addWidget(fitButton); zoomRow->addWidget(zoomInButton); zoomRow->addWidget(zoomOutButton);
        layout->addLayout(zoomRow);
        auto *preview = new QScrollArea(&dialog); preview->setObjectName(QStringLiteral("jpegPreview")); preview->setFixedSize(560, 330);
        preview->setAlignment(Qt::AlignCenter);  layout->addWidget(preview);
        auto *picture = new QLabel; picture->setScaledContents(true); picture->setStyleSheet(QStringLiteral("background:transparent;")); preview->setWidget(picture);
        std::optional<double> zoom;   // nullopt fits the whole image
        QImage previewImage; QPoint dragFrom; bool dragging = false;
        static const double zoomSteps[] = {0.25, 0.5, 1, 2, 4, 8};
        const auto shownZoom = [&] {
            if (zoom) return *zoom;
            return previewImage.isNull() ? 1.0 : std::min(double(preview->width() - 2) / image.width(), double(preview->height() - 2) / image.height());
        };
        // A zoomed copy of the whole image has to fit in memory and in a widget (about 32,000 px): past 16,384 px a side or
        // 64 megapixels the steps stop, however far the image could be zoomed.
        const double maxZoom = std::max(1.0, std::min({8.0, 16384.0 / std::max(1, std::max(image.width(), image.height())),
                                                        std::sqrt(64e6 / (double(std::max(1, image.width())) * std::max(1, image.height())))}));
        const auto stepFrom = [&](int direction) -> std::optional<double> {
            const double now = shownZoom();
            if (direction > 0) { for (double s : zoomSteps) if (s > now * 1.001 && s <= maxZoom * 1.001) return s; }
            else { for (int i = 5; i >= 0; --i) if (zoomSteps[i] < now * 0.999) return zoomSteps[i]; }
            return std::nullopt;
        };
        const auto layoutPreview = [&] {
            if (previewImage.isNull()) { picture->clear(); return; }
            const double z = shownZoom();
            const QSize size(std::max(1, qRound(image.width() * z)), std::max(1, qRound(image.height() * z)));
            QImage shown = z >= 1.0 ? previewImage.scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                                    : previewImage.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            picture->setPixmap(QPixmap::fromImage(shown)); picture->resize(size);
            fitButton->setEnabled(zoom.has_value());
            zoomInButton->setEnabled(stepFrom(1).has_value()); zoomOutButton->setEnabled(stepFrom(-1).has_value());
            zoomInButton->setToolTip(tr("Zoom in, now %1%").arg(qRound(z * 100))); zoomOutButton->setToolTip(tr("Zoom out, now %1%").arg(qRound(z * 100)));
        };
        connect(fitButton, &QPushButton::clicked, &dialog, [&] { zoom.reset(); layoutPreview(); });
        connect(zoomInButton, &QPushButton::clicked, &dialog, [&] { if (const auto next = stepFrom(1)) { zoom = next; layoutPreview(); } });
        connect(zoomOutButton, &QPushButton::clicked, &dialog, [&] { if (const auto next = stepFrom(-1)) { zoom = next; layoutPreview(); } });
        struct PanFilter : QObject {
            std::function<bool(QEvent *)> handler;
            bool eventFilter(QObject *, QEvent *event) override { return handler && handler(event); }
        } panFilter;
        panFilter.handler = [&](QEvent *event) {
            if (event->type() == QEvent::MouseButtonDblClick) { if (zoom) zoom.reset(); else zoom = 1.0; layoutPreview(); return true; }
            if (event->type() == QEvent::MouseButtonPress) { dragging = true; dragFrom = static_cast<QMouseEvent *>(event)->globalPosition().toPoint(); return true; }
            if (event->type() == QEvent::MouseMove && dragging) {
                const QPoint now = static_cast<QMouseEvent *>(event)->globalPosition().toPoint();
                preview->horizontalScrollBar()->setValue(preview->horizontalScrollBar()->value() - (now.x() - dragFrom.x()));
                preview->verticalScrollBar()->setValue(preview->verticalScrollBar()->value() - (now.y() - dragFrom.y()));
                dragFrom = now; return true;
            }
            if (event->type() == QEvent::MouseButtonRelease) { dragging = false; return true; }
            return false;
        };
        preview->viewport()->installEventFilter(&panFilter);
        auto *form = new QFormLayout;
        auto *qualityField = new SnapSlider(Qt::Horizontal, &dialog); qualityField->setObjectName(QStringLiteral("jpegQuality")); qualityField->setRange(0, 100); qualityField->setValue(quality);
        auto *qualityValue = new QLabel(QStringLiteral("%1%").arg(quality), &dialog); auto *qualityRow = new QHBoxLayout; qualityRow->addWidget(qualityField, 1); qualityRow->addWidget(qualityValue);
        auto *background = new QPushButton(tr("Choose…"), &dialog); background->setObjectName(QStringLiteral("jpegMatte")); QColor matte = Qt::white;
        form->addRow(tr("Quality"), qualityRow); form->addRow(tr("Background for transparency"), background); layout->addLayout(form);
        layout->addWidget(new QLabel(QStringLiteral("%1 × %2 px · sRGB").arg(image.width()).arg(image.height()), &dialog));
        auto *resultText = new QLabel(&dialog); resultText->setObjectName(QStringLiteral("jpegResult")); layout->addWidget(resultText);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, &dialog); buttons->button(QDialogButtonBox::Ok)->setText(tr("Export…"));
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons);
        std::optional<JpegResult> encoded;
        const auto updatePreview = [&] {
            QString error; encoded = ImageExporter::jpeg(image, qualityField->value(), matte, document_->resolution, &error);
            buttons->button(QDialogButtonBox::Ok)->setEnabled(encoded.has_value());
            if (!encoded) { previewImage = QImage(); layoutPreview(); resultText->setText(error); return; }
            // The preview may have been decoded smaller than the image (very large exports): it is shown at the image's size.
            previewImage = encoded->preview; layoutPreview();
            resultText->setText(tr("%1 · encoded preview, %2% (drag to move, double-click: Fit/100%)").arg(QLocale().formattedDataSize(encoded->data.size())).arg(qRound(shownZoom() * 100)));
        };
        QTimer previewTimer(&dialog); previewTimer.setSingleShot(true); previewTimer.setInterval(200);
        connect(&previewTimer, &QTimer::timeout, &dialog, updatePreview);
        connect(qualityField, &QSlider::valueChanged, &dialog, [=, &previewTimer](int value) { qualityValue->setText(QStringLiteral("%1%").arg(value)); previewTimer.start(); });
        connect(background, &QPushButton::clicked, &dialog, [this, &matte, &previewTimer] { const QColor chosen = ColorPickerDialog::getColor(matte, this, tr("Color Picker (Background for Transparency)")); if (chosen.isValid()) { matte = chosen; previewTimer.start(); } });
        updatePreview();
        if (dialog.exec() != QDialog::Accepted || !encoded) return;
        settings.setValue(QStringLiteral("jpegExportQuality"), qualityField->value()); jpegData = std::move(encoded->data);
    }

    const QString folder = ImageExporter::exportFolder(document_->projectPath, session_.sourceImagePath);
    const QString named = ImageExporter::exportName(document_->projectPath, session_.sourceImagePath, jpegDefault ? QStringLiteral("jpg") : QStringLiteral("png"));
    const QString suggested = folder.isEmpty() ? named : QDir(folder).filePath(named);
    const QString path = QFileDialog::getSaveFileName(this, jpegDefault ? tr("Export JPEG") : tr("Export PNG"), suggested,
                                                       jpegDefault ? tr("JPEG images (*.jpg *.jpeg)") : tr("PNG images (*.png)"));
    if (path.isEmpty()) return;
    // Export As then starts on PNG too (mac 2facf90).
    if (!jpegDefault) { session_.exportedFormat = QStringLiteral("png"); QSettings().setValue(QStringLiteral("lastExportFormat"), QStringLiteral("png")); }
    QString exportError;
    if (!jpegDefault) {
        // At 8 bits, dithered from a 16-bit or HDR canvas, as macOS's Export PNG; Export As offers 16 bits.
        const auto png = ImageExporter::png(DeepImage::isDeep(image) ? DeepImage::dithered(image) : image, document_->resolution, &exportError);
        if (!png) { showMessage(this, tr("Export Failed"), exportError); return; }
        jpegData = *png;
    }
    if (!ImageExporter::writeAtomically(jpegData, path, &exportError)) { showMessage(this, tr("Export Failed"), exportError); return; }
    statusBar()->showMessage(tr("Exported %1").arg(QFileInfo(path).fileName()), 6000);
}

bool MainWindow::openProject(const QString &requestedPath)
{
    // A project's manifest.json (from a file manager's Open With, a drop or the command line) opens its project: a .comp
    // is a folder, which file managers browse into rather than open.
    const QString path = QFileInfo(requestedPath).fileName() == QLatin1String("manifest.json") && QFileInfo(requestedPath).isFile()
        ? QFileInfo(requestedPath).absolutePath() : requestedPath;
    cancelActiveSelectionTask();
    // A recent project deleted since: name the project, not the manifest inside it that the load would miss (mac
    // ProjectController.open).
    if (!QFileInfo::exists(path)) {
        rebuildOpenRecentMenu();
        showMessage(this, tr("Could Not Open Project"), tr("The project “%1” could not be found.").arg(QFileInfo(path).fileName()));
        return false;
    }
    // A project already open in a tab is brought forward, not opened twice (mac ProjectWorkspace.loadProject).
    if (QFileInfo(path).isDir()) {
        stashCurrentTab();
        const QString canonical = QFileInfo(path).canonicalFilePath();
        for (int i = 0; i < workspaceTabs_.size(); ++i) {
            const auto &doc = workspaceTabs_.at(i).document();
            if (doc && !doc->projectPath.isEmpty() && QFileInfo(doc->projectPath).canonicalFilePath() == canonical) {
                tabs_->setCurrentIndex(i); activateTab(i);
                return true;
            }
        }
    }
    if (RawImporter::matches(path)) {
        RawDevelopDialog dialog(this, path);
        if (dialog.exec() != QDialog::Accepted) return false;
        QImage image = dialog.developedImage();
        if (image.isNull()) {
            showMessage(this, tr("Could Not Open RAW File"), tr("Failed to develop RAW image."));
            return false;
        }
        EditorSession opened;
        if (!opened.insertImage(image, QFileInfo(path).completeBaseName(), std::nullopt)) {
            showMessage(this, tr("Could Not Open RAW File"), tr("Failed to create document from RAW image."));
            return false;
        }
        if (workspaceTabs_.size() == 1 && !document_) {
            session_ = std::move(opened); workspaceTabs_[0] = session_; syncDocumentViews();
        } else {
            installInNewTab(std::move(opened), QFileInfo(path).completeBaseName());
        }
        statusBar()->showMessage(tr("Opened %1 · %2 × %3 · %4 layers")
                                     .arg(QFileInfo(path).fileName())
                                     .arg(document_->canvasSize.width())
                                     .arg(document_->canvasSize.height())
                                     .arg(document_->layers.size()), 6000);
        return true;
    }

    const QString suffix = QFileInfo(path).suffix().toLower();
    if (PSDReader::matches(path) || suffix == QStringLiteral("psd") || suffix == QStringLiteral("psb")) {
        PSDImportResult result;
        QString psdError;
        if (!PSDReader::read(path, result, &psdError)) {
            showMessage(this, tr("Could Not Open Photoshop File"), psdError);
            return false;
        }
        if (!result.conversions.isEmpty()) {
            bool confirmed = true;
            if (session_.confirmConversionsCallback()) {
                confirmed = session_.confirmConversionsCallback()(result.conversions);
            } else {
                PSDConversionDialog dialog(QFileInfo(path).fileName(), result.conversions, this);
                confirmed = (dialog.exec() == QDialog::Accepted);
            }
            if (!confirmed) return false;
        }
        if (const auto profile = CMYKProfile::fromData(result.cmykProfile)) adoptCMYK(*profile);
        const auto boards = result.artboards();
        if (!boards.isEmpty()) {
            for (const auto &[name, doc] : boards) { EditorSession opened; opened.setDocument(std::make_shared<Document>(doc), false); installInNewTab(std::move(opened), name); }
            return true;
        }
        EditorSession opened;
        if (!opened.insertPhotoshop(result, QFileInfo(path).completeBaseName(), std::nullopt, &psdError)) {
            showMessage(this, tr("Could Not Open Photoshop File"), psdError);
            return false;
        }
        if (workspaceTabs_.size() == 1 && !document_) {
            session_ = std::move(opened); workspaceTabs_[0] = session_; syncDocumentViews();
        } else {
            installInNewTab(std::move(opened), QFileInfo(path).completeBaseName());
        }
        statusBar()->showMessage(tr("Opened %1 · %2 × %3 · %4 layers")
                                     .arg(QFileInfo(path).fileName())
                                     .arg(document_->canvasSize.width())
                                     .arg(document_->canvasSize.height())
                                     .arg(document_->layers.size()), 6000);
        return true;
    }

    if (MovieDecoder::isMovieFile(path)) {
        EditorSession opened; QString error;
        if (!opened.insertMovie(path, std::nullopt, &error)) { showMessage(this, tr("Could Not Open Movie"), error); return false; }
        // Export and Save start from the movie's name and folder (mac sourceImageURL for a file that starts a document).
        opened.sourceImagePath = QFileInfo(path).absoluteFilePath();
        installInNewTab(std::move(opened), QFileInfo(path).completeBaseName()); return true;
    }
    if (suffix == QStringLiteral("gif")) {
        EditorSession opened; QString error;
        if (!opened.insertGif(path, std::nullopt, &error)) { showMessage(this, tr("Could Not Open GIF"), error); return false; }
        installInNewTab(std::move(opened), QFileInfo(path).completeBaseName()); return true;
    }
    if (suffix == QStringLiteral("pdf")) {
        EditorSession opened;
        QString error;
        if (!opened.insertPdf(path, std::nullopt, &error)) { showMessage(this, tr("Could Not Open PDF"), error); return false; }
        installInNewTab(std::move(opened), QFileInfo(path).completeBaseName());
        return true;
    }
    if (SvgImporter::matches(path)) {
        EditorSession opened;
        QString svgError;
        if (!opened.insertSvg(path, std::nullopt, &svgError)) {
            showMessage(this, tr("Could Not Open SVG File"), svgError.isEmpty() ? tr("Failed to read SVG file.") : svgError);
            return false;
        }
        if (workspaceTabs_.size() == 1 && !document_) {
            session_ = std::move(opened); workspaceTabs_[0] = session_; syncDocumentViews();
        } else {
            installInNewTab(std::move(opened), QFileInfo(path).completeBaseName());
        }
        statusBar()->showMessage(tr("Opened %1 · %2 × %3 · %4 layers")
                                     .arg(QFileInfo(path).fileName())
                                     .arg(document_->canvasSize.width())
                                     .arg(document_->canvasSize.height())
                                     .arg(document_->layers.size()), 6000);
        return true;
    }

    try {
        ProjectWriter::recoverInterruptedPackage(path);
        auto loaded = std::make_shared<Document>(ProjectReader::load(path));
        EditorSession opened; opened.setDocument(std::move(loaded));
        if (workspaceTabs_.size() == 1 && !document_) {
            session_ = std::move(opened); workspaceTabs_[0] = session_; syncDocumentViews();
        } else {
            installInNewTab(std::move(opened), QFileInfo(path).completeBaseName());
        }
        setupWatcherForTab(currentTab_, path);
        noteRecentProject(path);
        statusBar()->showMessage(tr("Opened %1 · %2 × %3 · %4 layers")
                                     .arg(QFileInfo(path).fileName())
                                     .arg(document_->canvasSize.width())
                                     .arg(document_->canvasSize.height())
                                     .arg(document_->layers.size()), 6000);
        return true;
    } catch (const ProjectError &error) {
        showMessage(this, tr("Could Not Open Project"), error.message());
        return false;
    } catch (const std::exception &error) {
        showMessage(this, tr("Could Not Open Project"), QString::fromUtf8(error.what()));
        return false;
    }
}

void MainWindow::refreshTitle()
{
    QString fallback = tabs_ && currentTab_ >= 0 && currentTab_ < tabs_->count() ? tabs_->tabText(currentTab_) : tr("Untitled");
    fallback.remove(QStringLiteral(" •"));
    QString name = document_ && !document_->projectPath.isEmpty() ? QFileInfo(document_->projectPath).completeBaseName() : fallback;
    if (name.isEmpty()) name = tr("Untitled");
    const QString displayed = document_ && session_.isModified() ? name + QStringLiteral(" •") : name;
    if (tabs_ && currentTab_ >= 0 && currentTab_ < tabs_->count()) tabs_->setTabText(currentTab_, displayed);
    if (!document_ && statusDimensions_) {
        statusDimensions_->setText(tr("No document"));
        if (layerCount_) layerCount_->setText(QStringLiteral("0"));
        if (statusHint_) statusHint_->setText(tr("Open or drop a Compositor project to begin"));
    }
    setWindowTitle(QStringLiteral("%1 — CompositorLX").arg(displayed));
}

// A transform, distortion, crop frame or floating selection still waiting for Apply is settled before an operation that
// changes the canvas itself, as the mac editor refuses to start one while it is open.
void MainWindow::finishPendingCanvasEdits()
{
    if (transformOriginalDocument_) finishPersistentTransform(true);
    canvas_->resolvePendingDistortion(true);
    canvas_->resolvePendingCrop(false);
    if (session_.hasFloatingSelection()) session_.commitSelectionTransform();
}

void MainWindow::stashCurrentTab()
{
    if (currentTab_ >= 0 && currentTab_ < workspaceTabs_.size()) {
        if (session_.document()) session_.setViewState(canvas_->viewState());
        workspaceTabs_[currentTab_] = session_;
    }
}

void MainWindow::activateTab(int index)
{
    cancelActiveSelectionTask();
    if (index < 0 || index >= workspaceTabs_.size() || index == currentTab_) return;
    finishInlineText();
    if (transformOriginalDocument_) finishPersistentTransform(true);
    canvas_->resolvePendingGradient(); canvas_->resolvePendingDistortion(); canvas_->resolvePendingCrop(false);
    if (session_.hasFloatingSelection()) session_.commitSelectionTransform();
    stashCurrentTab(); currentTab_ = index; session_ = workspaceTabs_.at(index); syncDocumentViews();
    canvas_->restoreViewState(session_.viewState());
    if (tabPendingExternalChange_.value(index, false) && tabPendingExternalDigest_.value(index).has_value() && session_.document()) {
        promptExternalChange(index, session_.document()->projectPath, *tabPendingExternalDigest_[index]);
    }
}

void MainWindow::installTabCloseButton(int index)
{
    QWidget *container = createTabCloseButton(tabs_);
    auto *button = container->findChild<QToolButton *>(QStringLiteral("documentTabClose"));
    tabs_->setTabButton(index, QTabBar::RightSide, container);
    connect(button, &QToolButton::clicked, this, [this, container] {
        for (int candidate = 0; candidate < tabs_->count(); ++candidate) {
            if (tabs_->tabButton(candidate, QTabBar::RightSide) == container) {
                closeTab(candidate);
                return;
            }
        }
    });
}

void MainWindow::installInNewTab(EditorSession session, const QString &title)
{
    finishInlineText();
    if (transformOriginalDocument_) finishPersistentTransform(true);
    canvas_->resolvePendingGradient(); canvas_->resolvePendingDistortion(); canvas_->resolvePendingCrop(false);
    if (session_.hasFloatingSelection()) session_.commitSelectionTransform();
    stashCurrentTab(); workspaceTabs_.push_back(std::move(session));
    tabRecoveryPaths_.push_back(newRecoveryPath());
    tabWatchers_.push_back(nullptr);
    tabDigests_.push_back(std::nullopt);
    tabPendingExternalChange_.push_back(false);
    tabPendingExternalDigest_.push_back(std::nullopt);
    tabPendingExternalDoc_.push_back(nullptr);
    currentTab_ = workspaceTabs_.size() - 1;
    tabs_->blockSignals(true); tabs_->addTab(title); installTabCloseButton(currentTab_); tabs_->setCurrentIndex(currentTab_); tabs_->blockSignals(false);
    session_ = workspaceTabs_.at(currentTab_); syncDocumentViews();
}

// Copies layers (folders with all they hold) into another project, or a new one, as one undo step there. They keep their
// position, measured from the canvas's center: on a canvas of the same size that's the very same place; on a larger one, as
// far from the middle, not up in its corner. Only when none of them would show there are they centered on it, together
// (mac 7ac2622, 36e99fe).
bool MainWindow::copyLayersToTab(const QVector<QUuid> &ids, int targetIndex, bool newTab, const QString &historyName)
{
    if (ids.isEmpty()) return false;
    stashCurrentTab();
    const Document *source = nullptr; int sourceIndex = -1;
    for (int candidateIndex = 0; candidateIndex < workspaceTabs_.size(); ++candidateIndex) {
        const EditorSession &candidate = workspaceTabs_.at(candidateIndex);
        if (!candidate.document()) continue;
        const bool found = std::any_of(candidate.document()->layers.cbegin(), candidate.document()->layers.cend(),
            [&ids](const Layer &layer) { return ids.contains(layer.id); });
        if (found) { source = candidate.document().get(); sourceIndex = candidateIndex; break; }
    }
    if (!source) return false;
    if (!newTab && sourceIndex == targetIndex) return false;
    const Document sourceSnapshot = *source;
    QSet<QUuid> included(ids.cbegin(), ids.cend());
    bool grew = true;
    while (grew) {
        grew = false;
        for (const Layer &layer : sourceSnapshot.layers) if (layer.parentId && included.contains(*layer.parentId) && !included.contains(layer.id)) {
            included.insert(layer.id); grew = true;
        }
    }
    QVector<Layer> copied;
    qint64 addedPixels = 0;
    for (const Layer &layer : sourceSnapshot.layers) if (included.contains(layer.id)) {
        copied.push_back(layer);
        addedPixels += qint64(layer.image.width()) * layer.image.height();
        addedPixels += qint64(layer.mask.width()) * layer.mask.height();
    }
    if (copied.isEmpty()) return false;
    // A layer clipped to or masked by a layer that stays behind keeps its masked look as plain pixels (mac LiveMaskBaker);
    // an adjustment simply loses the link.
    for (Layer &layer : copied) {
        if (!layer.maskSourceId || included.contains(*layer.maskSourceId)) continue;
        if (layer.image.isNull() || !layer.adjustment.isEmpty()) { layer.maskSourceId.reset(); continue; }
        // Baked in the layer's own grid: its transform, raster mask and effects come along unchanged.
        const QImage baked = LayerRenderer::bakeLiveMask(sourceSnapshot, layer);
        // A GIF's or movie's frame the same: played, it would be shown whole.
        if (!baked.isNull()) { layer.image = baked; layer.text.reset(); layer.shape = {}; layer.shapeStyle.reset(); layer.gif.reset(); layer.movie.reset(); }
        layer.maskSourceId.reset();
    }

    if (newTab) {
        installInNewTab(EditorSession(), nextUntitledTitle());
        targetIndex = currentTab_;
    } else {
        if (targetIndex < 0 || targetIndex >= workspaceTabs_.size()) return false;
        activateTab(targetIndex);
    }
    std::optional<QRectF> fitted;
    if(!session_.document()) {
        QRectF bounds;for(const Layer &layer:copied)if(!layer.group&&layer.adjustment.isEmpty()&&!layer.image.isNull())bounds|=layer.transform.unitToDocument().mapRect(QRectF(0,0,1,1));
        if(!bounds.isEmpty())fitted=bounds.toAlignedRect();
        const QSize size=fitted?QSize(std::min(DocumentLimits::maxSide,int(fitted->width())),std::min(DocumentLimits::maxSide,int(fitted->height()))):sourceSnapshot.canvasSize;
        session_.createDocument(size.width(),size.height());
    }
    if (!session_.document()) return false;
    qint64 usedPixels = 0;
    for (const Layer &layer : session_.document()->layers) {
        usedPixels += qint64(layer.image.width()) * layer.image.height();
        usedPixels += qint64(layer.mask.width()) * layer.mask.height();
    }
    if (usedPixels + addedPixels > DocumentLimits::documentPixelBudget()) {
        showMessage(this, tr("Layers Too Large"), tr("The copied layers exceed this project's %1-megapixel limit.").arg(DocumentLimits::documentBudgetMegapixels()));
        return false;
    }
    QVector<QRectF> drawn;
    QRectF whole;
    for (const Layer &layer : std::as_const(copied)) if (!layer.group && layer.adjustment.isEmpty() && (!layer.image.isNull() || layer.text)) {
        drawn.append(layer.transform.unitToDocument().mapRect(QRectF(0, 0, 1, 1)));
        whole |= drawn.constLast();
    }
    const QSizeF size = session_.document()->canvasSize;
    // Whole pixels, so the layers aren't resampled.
    QPointF offset(std::round((size.width() - sourceSnapshot.canvasSize.width()) / 2), std::round((size.height() - sourceSnapshot.canvasSize.height()) / 2));
    if (fitted) offset = QPointF(size.width() / 2, size.height() / 2) - fitted->center();   // a new project is fitted around the layers
    else if (!drawn.isEmpty() && std::none_of(drawn.cbegin(), drawn.cend(), [&](const QRectF &each) { return each.translated(offset).intersects(QRectF(QPointF(), size)); }))
        offset = QPointF(std::round(size.width() / 2 - whole.center().x()), std::round(size.height() / 2 - whole.center().y()));
    QHash<QUuid, QUuid> mapping;
    for (const Layer &layer : copied) mapping.insert(layer.id, QUuid::createUuid());
    for (Layer &layer : copied) {
        const QUuid old = layer.id; layer.id = mapping.value(old);
        layer.parentId = layer.parentId && mapping.contains(*layer.parentId) ? std::optional<QUuid>(mapping.value(*layer.parentId)) : std::nullopt;
        layer.maskSourceId = layer.maskSourceId && mapping.contains(*layer.maskSourceId) ? std::optional<QUuid>(mapping.value(*layer.maskSourceId)) : std::nullopt;
        layer.transform.origin += offset;
        if (layer.maskPlacement) layer.maskPlacement->origin += offset;
    }
    session_.beginEdit(!historyName.isEmpty() ? historyName : copied.size() > 1 ? tr("Copy Layers from Project") : tr("Copy Layer from Project"));
    session_.document()->layers += copied;
    // Copied layers may need a newer format than this project was saved as (text runs, folders, masks, adjustments).
    if (session_.document()->formatVersion != 0)   // 0 means "work it out from the content"
        session_.document()->formatVersion = std::max(session_.document()->formatVersion, ProjectWriter::minimumRequiredVersion(*session_.document()));
    const QUuid primary = mapping.value(ids.constFirst(), copied.constLast().id);
    QSet<QUuid> selection;
    for (const QUuid &id : ids) if (mapping.contains(id)) selection.insert(mapping.value(id));
    session_.selectLayers(selection,primary);
    session_.endEdit();
    syncDocumentViews();
    return true;
}

void MainWindow::closeTab(int index)
{
    cancelActiveSelectionTask();
    if (index < 0 || index >= workspaceTabs_.size()) return;
    finishInlineText();
    activateTab(index);
    for (const auto &key : inFlightSaves_.keys()) {
        if (inFlightSaves_.contains(key) && inFlightSaves_[key].tabIndex == index) {
            finishWriting(key);
        }
    }
    if (workspaceTabs_[index].hasDocument()) {
        const QString path = workspaceTabs_[index].document()->projectPath;
        if (!path.isEmpty()) finishWriting(path);
    }
    if (!confirmReplacement()) return;
    if (workspaceTabs_.size() == 1) {
        removeRecovery(index); session_ = EditorSession(); workspaceTabs_[0] = session_; tabRecoveryPaths_[0] = newRecoveryPath();
        if (tabWatchers_.size() > 0 && tabWatchers_[0]) {
            tabWatchers_[0]->stop();
            tabWatchers_[0]->deleteLater();
            tabWatchers_[0] = nullptr;
        }
        tabDigests_[0] = std::nullopt;
        tabPendingExternalChange_[0] = false;
        tabPendingExternalDigest_[0] = std::nullopt;
        tabPendingExternalDoc_[0] = nullptr;
        tabs_->setTabText(0, tr("Untitled")); syncDocumentViews(); return;
    }
    removeRecovery(index);
    stashCurrentTab(); workspaceTabs_.removeAt(index);
    tabRecoveryPaths_.removeAt(index);
    if (tabWatchers_.size() > index) {
        if (tabWatchers_[index]) {
            tabWatchers_[index]->stop();
            tabWatchers_[index]->deleteLater();
        }
        tabWatchers_.removeAt(index);
    }
    if (tabDigests_.size() > index) tabDigests_.removeAt(index);
    if (tabPendingExternalChange_.size() > index) tabPendingExternalChange_.removeAt(index);
    if (tabPendingExternalDigest_.size() > index) tabPendingExternalDigest_.removeAt(index);
    if (tabPendingExternalDoc_.size() > index) tabPendingExternalDoc_.removeAt(index);

    tabs_->blockSignals(true); tabs_->removeTab(index); tabs_->blockSignals(false);
    currentTab_ = -1; const int next = std::min(index, int(workspaceTabs_.size()) - 1);
    tabs_->setCurrentIndex(next); activateTab(next);
}

void MainWindow::selectLayer(const QModelIndex &index)
{
    if (!document_ || !index.isValid()) return;
    const auto id = layerModel_->layerId(index); if (!id) return;
    canvas_->resolvePendingGradient(); canvas_->resolvePendingDistortion();
    session_.selectLayer(*id);
    updateInspector();
    canvas_->update();
}

std::array<double, 5> MainWindow::transformFieldValues() const
{
    return {xField_->value(), yField_->value(), widthField_->value(), heightField_->value(), rotationField_->value()};
}

void MainWindow::updateInspector()
{
    if (gifTimeline_) gifTimeline_->refresh(canvasOnly_);
    if (movieTimeline_) movieTimeline_->refresh(canvasOnly_);
    if (!document_ || !document_->activeLayerId) {
        const std::array<QWidget *, 15> fields = {xLabel_, xField_, yLabel_, yField_, widthLabel_, widthField_, heightLabel_, heightField_, scaleField_, rotationLabel_, rotationField_, sampling_, blendMode_, opacitySlider_, layerOpacityField_};
        for (QWidget *field : fields) {
            if (field) field->setEnabled(false);
        }
        updateCommandStates();
        return;
    }
    const auto it = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [this](const Layer &layer) {
        return layer.id == *document_->activeLayerId;
    });
    if (it == document_->layers.cend()) return;
    const std::array<QWidget *, 15> fields = {xLabel_, xField_, yLabel_, yField_, widthLabel_, widthField_, heightLabel_, heightField_, scaleField_, rotationLabel_, rotationField_, sampling_, blendMode_, opacitySlider_, layerOpacityField_};
    for (QWidget *field : fields) if (field) field->setEnabled(true);
    const QSignalBlocker bx(xField_), by(yField_), bw(widthField_), bh(heightField_), bs(scaleField_), br(rotationField_), bo(opacitySlider_), bb(blendMode_), bsample(sampling_);
    const QRectF groupBounds = session_.selectedLayerIds().size() > 1 ? session_.selectedLayersBounds() : QRectF();
    if (!groupBounds.isEmpty()) {
        xField_->setValue(groupBounds.x()); yField_->setValue(groupBounds.y()); widthField_->setValue(groupBounds.width()); heightField_->setValue(groupBounds.height());
        scaleField_->setValue(100); rotationField_->setValue(0);
        scaleField_->setEnabled(false); sampling_->setEnabled(false);
    } else {
        const LayerTransform shown=session_.isMaskSelected()&&!it->maskLinked?it->maskPlacement.value_or(it->transform):it->transform;
        xField_->setValue(shown.origin.x()); yField_->setValue(shown.origin.y()); widthField_->setValue(shown.size.width()); heightField_->setValue(shown.size.height());
        const QSize pixels=session_.isMaskSelected()&&!it->mask.isNull()?it->mask.size().expandedTo(QSize(1,1)):it->image.isNull()?shown.size.toSize().expandedTo(QSize(1,1)):it->image.size();
        scaleField_->setValue(shown.size.width()/std::max(1,pixels.width())*100); rotationField_->setValue(shown.rotation);
        scaleField_->setEnabled(true); sampling_->setEnabled(true);
    }
    shownTransformFields_ = transformFieldValues();
    shownScale_ = scaleField_->value();
    sampling_->setCurrentIndex(2-int(it->transform.sampling));
    // mac canEditOpacity / canEditAppearance: opacity needs one layer or folder selected; blending also not a folder.
    const bool single = session_.selectedLayerIds().size() <= 1;
    if (opacitySlider_) opacitySlider_->setEnabled(single);
    if (layerOpacityLabel_) layerOpacityLabel_->setEnabled(single);
    if (layerOpacityField_) layerOpacityField_->setEnabled(single);
    if (blendMode_) blendMode_->setEnabled(single && !it->group);
    const int shownOpacity = qRound(it->opacity * 100);
    opacitySlider_->setValue(shownOpacity);
    // What's being typed for this layer is kept; for another one it's dropped, never applied to the wrong layer.
    if (!layerOpacityField_->hasFocus() || opacityFieldLayer_ != it->id || layerOpacityField_->value() != shownOpacity) {
        const QSignalBlocker blocker(layerOpacityField_);
        layerOpacityField_->setValue(shownOpacity);
    }
    opacityFieldLayer_ = it->id;
    const int blendIndex = std::clamp(int(it->blendMode), 0, blendMode_->count() - 1);
    blendMode_->setCurrentIndex(blendIndex);
    updateCommandStates();
}

void MainWindow::updateCommandStates()
{
    // Looked up in a table built once the window is complete: a recursive findChild per command is slow, and runs
    // while dialogs' widgets are being destroyed (a focus change fires mid-teardown), which crashed.
    const auto action = [this](const char *name) -> QAction * {
        if (commandActions_.isEmpty()) return findChild<QAction *>(QString::fromLatin1(name));
        return commandActions_.value(QString::fromLatin1(name)).data();
    };
    const auto enabled = [&action](const char *name, bool value) { if (QAction *item = action(name)) item->setEnabled(value); };
    const bool text = textEditorHasFocus();
    const bool hasDocument = bool(document_);
    const Layer *active = session_.activeLayer();
    const bool hasActive = active != nullptr;
    const bool pixelTarget = active && !active->group && (session_.isMaskSelected() ? !active->mask.isNull() : !active->image.isNull());
    const bool hasSelection = document_ && document_->selection.has_value();
    const bool canCopy = pixelTarget;
    bool canTransformLayer = false;
    if (document_) for (const Layer &layer : document_->layers) {
        if (!session_.selectedLayerIds().contains(layer.id)) continue;
        if (!layer.group && !layer.image.isNull()) { canTransformLayer = true; break; }
        if (layer.group) {
            const QSet<QUuid> descendants = session_.descendantIds(layer.id);
            if (std::any_of(document_->layers.cbegin(), document_->layers.cend(), [&descendants](const Layer &child) { return descendants.contains(child.id) && !child.group && !child.image.isNull(); })) { canTransformLayer = true; break; }
        }
    }
    const bool editingText = inlineTextEditor() != nullptr;
    enabled("commandUndo", text || editingText || session_.canUndo()); enabled("commandRedo", text || editingText || session_.canRedo());
    // The editor draws the text being edited, not its layer, so a filter's preview of it would be wrong: commit first.
    if (menuBar()) for (QAction *menuAction : menuBar()->actions()) if (QMenu *menu = menuAction->menu())
        for (QAction *item : menu->actions()) if (item->property("needsCommittedText").toBool()) item->setEnabled(!editingText);
    // (Which filters and adjustments are enabled is decided once, in the named block below.)
    if (QAction *item = action("cmdInvert")) item->setText(session_.isMaskSelected() ? tr("Invert Mask") : tr("&Invert"));   // enabled state below
    if (QAction *last = action("cmdLastFilter")) last->setText(session_.hasLastFilter() ? tr("Last Filter: %1").arg(session_.lastFilterName()) : tr("Last Filter"));
    enabled("commandSave", hasDocument); enabled("commandSaveAs", hasDocument); enabled("commandExportPng", hasDocument); enabled("commandExportAs", hasDocument);
    enabled("cmdProofColors", hasDocument); enabled("cmdGamutWarning", hasDocument);
    enabled("imageTrimAction", hasDocument); enabled("imageCropAction", hasDocument);
    enabled("commandCut", text || (hasSelection && canCopy)); enabled("commandCopy", text || canCopy || (hasActive && !hasSelection && !session_.isMaskSelected())); enabled("commandCopyMerged", hasDocument && hasSelection);
    enabled("commandPaste", text || !clipboardImage_.isNull() || (QGuiApplication::clipboard()->mimeData() && QGuiApplication::clipboard()->mimeData()->hasFormat(QStringLiteral("application/x-compositor-copied-layer"))) || (QGuiApplication::clipboard()->mimeData() && QGuiApplication::clipboard()->mimeData()->hasImage()));
    enabled("commandDuplicate", hasActive && (hasSelection ? canCopy : true)); enabled("commandDelete", text || hasActive || selectedEffect_.has_value());
    enabled("commandTransform", hasSelection ? canCopy : canTransformLayer);
    enabled("commandNewLayer", hasDocument); enabled("commandNewFolder", hasDocument); enabled("commandGroupLayers", hasDocument); enabled("commandUngroupLayers", hasDocument && session_.canUngroupLayers());
    enabled("commandMoveOut", active && active->parentId.has_value()); enabled("commandRenameLayer", hasActive); enabled("commandVisibility", hasActive);
    enabled("commandMerge", session_.canMergeLayers()); enabled("commandMoveUp", session_.canMoveActiveLayer(1)); enabled("commandMoveDown", session_.canMoveActiveLayer(-1));
    enabled("commandNewAdjustment", hasDocument && !editingText); enabled("commandEditAdjustment", !editingText && active && !active->adjustment.isEmpty() && active->adjustment.value(QStringLiteral("kind")).toString() != QStringLiteral("Invert"));
    enabled("commandLayerEffects", session_.canEditEffects());
    enabled("commandSelectAll", text || hasDocument); enabled("commandDeselect", hasSelection); enabled("commandInverseSelection", hasSelection);

    // The menu names the step it would undo or redo, as the mac menu does; in a text field it is the field's own undo.
    if (QAction *item = action("commandUndo")) item->setText(!text && !editingText && session_.canUndo() ? tr("&Undo %1").arg(session_.history().undoName()) : tr("&Undo"));
    if (QAction *item = action("commandRedo")) item->setText(!text && !editingText && session_.canRedo() ? tr("&Redo %1").arg(session_.history().redoName()) : tr("&Redo"));
    // Enabled states of the Select, Image, Filter, Edit-fill, Layer-mask and View items, from mac EditorSession's
    // canAdjustColors / canInvert / canCopyMerged / canSelectSubject / canModifySelection / canEditPixels / ...
    {
        const auto effectivelyVisible = [this](const Layer *layer) {
            while (layer) {
                if (!layer->visible) return false;
                if (!layer->parentId) return true;
                const auto parent = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [layer](const Layer &l) { return l.id == *layer->parentId; });
                layer = parent == document_->layers.cend() ? nullptr : &*parent;
            }
            return true;
        };
        const bool maskTarget = session_.isMaskSelected();
        const bool single = session_.selectedLayerIds().size() <= 1;
        const bool visible = active && effectivelyVisible(active);
        // A selection that is empty (nothing selected inside it) leaves nothing to adjust, as mac canAdjustColors.
        const bool selectionUsable = !hasSelection || session_.selectionBounds().has_value();
        const bool adjustable = hasDocument && active && !editingText && !active->group && !maskTarget && !active->image.isNull() && single && visible && selectionUsable;
        const bool adjustableOrLive = adjustable || (hasDocument && active && !editingText && !active->adjustment.isEmpty());
        const bool vignetteOk = adjustable || (hasDocument && active && !editingText && !active->group && active->adjustment.isEmpty() && active->image.isNull() && !maskTarget && single && visible);
        const bool invertOk = hasDocument && active && !editingText && single && visible && selectionUsable && (!active->group || maskTarget)
            && (maskTarget ? (!active->mask.isNull() && active->maskEnabled) : !active->image.isNull());
        const bool paintOk = hasDocument && active && !active->group && active->adjustment.isEmpty() && visible && !editingText;
        const bool anyPixels = hasDocument && std::any_of(document_->layers.cbegin(), document_->layers.cend(), [](const Layer &l) { return l.visible && !l.group && !l.image.isNull(); });
        enabled("commandCopyMerged", anyPixels);
        enabled("commandSelectSubject", hasDocument);
        enabled("commandColorRange", hasDocument);
        enabled("cmdLayerPixels", hasDocument && active && !active->image.isNull());
        enabled("cmdMaskPixels", hasDocument && active && !active->mask.isNull());
        for (const char *name : {"cmdExpand", "cmdContract", "commandFeatherSelection"}) enabled(name, hasSelection);
        for (const char *name : {"cmdLevels", "cmdHueSaturation", "cmdCurves"}) enabled(name, adjustableOrLive);
        for (const char *name : {"cmdExposure", "cmdGradientMap", "cmdGrain", "cmdBlackWhite", "cmdColorBalance", "cmdAddNoise", "cmdLens", "cmdCameraRaw",
                                 "cmdRgbSplit", "cmdLensEffects", "cmdGaussianBlur", "cmdMotionBlur", "cmdProgressiveBlur", "cmdScanlines", "cmdBloom", "cmdDither", "cmdTonalContrast", "cmdRemoveBackground"}) enabled(name, adjustable);
        enabled("cmdVignette", vignetteOk);
        enabled("cmdLastFilter", session_.hasLastFilter() && (adjustable || (vignetteOk && session_.lastFilterName() == QStringLiteral("Vignette"))));
        const bool depthOk = paintOk && single && !maskTarget && !editingText && active && !active->text;
        enabled("cmdDepth16", depthOk && (active->image.isNull() || !DeepImage::isDeep(active->image) || DeepImage::isHDR(active->image)));
        enabled("cmdDepth8", depthOk && !active->image.isNull() && DeepImage::isDeep(active->image));
        enabled("cmdInvert", invertOk);
        enabled("commandContentAwareFill", session_.canContentAwareFill());
        for (const char *name : {"cmdImageSize", "cmdCanvasSize", "cmdFlipCanvasH", "cmdFlipCanvasV", "cmdFlatten", "cmdFit", "cmdActual", "cmdZoomIn", "cmdZoomOut", "commandGridSettings"}) enabled(name, hasDocument);
        for (const char *name : {"cmdFill", "cmdFillForeground", "cmdFillBackground"}) enabled(name, text || paintOk);
        enabled("cmdClearPixels", paintOk && hasSelection);
        for (const char *name : {"cmdFlipLayerH", "cmdFlipLayerV"}) enabled(name, canTransformLayer);
        for (const char *name : {"cmdMaskRevealAll", "cmdMaskHideAll", "cmdMaskRevealSelection", "cmdMaskHideSelection"}) enabled(name, hasActive && !active->group);
        for (const char *name : {"cmdMaskToggle", "cmdMaskLink", "cmdMaskInvert", "cmdMaskLoad", "cmdMaskDelete"}) enabled(name, hasActive && !active->mask.isNull());
        for (QAction *view : {actionShowGrid_, actionShowGuides_, actionShowRulers_, actionSnap_, actionSnapToGuides_, actionSnapToGrid_, actionSnapToLayers_, actionSnapToDocumentBounds_, actionLockGuides_})
            if (view) view->setEnabled(hasDocument);
    }

    if (QAction *item = action("commandTransform")) item->setText(hasSelection ? tr("Transform Selection") : tr("Transform Layer"));
    if (QAction *item = action("commandDuplicate")) item->setText(hasSelection ? tr("Layer via Copy") : tr("Duplicate Layer"));
    if (QAction *item = action("commandDelete")) item->setText(selectedEffect_ ? tr("Delete Effect")
        : session_.isMaskSelected() && active && !active->mask.isNull() ? tr("Delete Layer Mask")
        : session_.selectedLayerIds().size() > 1 ? tr("Delete Layers") : tr("Delete Layer"));
    if (QAction *item = action("commandVisibility")) item->setText(session_.visibilityTitle());
    if (QAction *item = action("commandClipping")) {
        item->setText(session_.selectedClippingTitle());
        item->setEnabled(session_.canToggleSelectedClipping());
    }
    if (QAction *item = action("commandMerge")) item->setText(session_.mergeTitle());

    if (auto *btn = findChild<QToolButton *>(QStringLiteral("addEffectButton"))) {
        btn->setEnabled(session_.canEditEffects());
    }
    if (layerMenuButton_) layerMenuButton_->setEnabled(session_.canEditLayers());
    if (filterLayerMenuButton_) filterLayerMenuButton_->setEnabled(session_.canEditLayers());
    if (alignButton_) alignButton_->setEnabled(session_.canAlignLayers());
    if (warpButton_) warpButton_->setEnabled(canvas_ && canvas_->canBeginWarp());
    if (canvasOnly_ && !session_.hasDocument()) toggleCanvasOnly();
    if (actionFullscreen_) actionFullscreen_->setEnabled(canvasOnly_ || session_.hasDocument());
    if (auto *btn = findChild<QToolButton *>(QStringLiteral("deleteLayerButton"))) {
        btn->setEnabled(hasActive || selectedEffect_.has_value());
        btn->setToolTip(selectedEffect_ ? tr("Delete selected effect")
                        : session_.isMaskSelected() && active && !active->mask.isNull() ? tr("Delete layer mask")
                        : session_.selectedLayerIds().size() > 1 ? tr("Delete selected layers") : tr("Delete selected layer"));
    }

    const auto setActionChecked = [](QAction *action, bool checked) {
        if (!action) return;
        const QSignalBlocker blocker(action);
        action->setChecked(checked);
    };
    setActionChecked(actionShowGrid_, session_.showsGrid());
    setActionChecked(actionShowGuides_, session_.showsGuides());
    setActionChecked(actionShowRulers_, session_.showsRulers());
    setActionChecked(actionSnap_, session_.snapEnabled());
    setActionChecked(actionSnapToGuides_, session_.snapToGuides());
    setActionChecked(actionSnapToGrid_, session_.snapToGrid());
    setActionChecked(actionSnapToLayers_, session_.snapToLayers());
    setActionChecked(actionSnapToDocumentBounds_, session_.snapToDocumentBounds());
    setActionChecked(actionLockGuides_, session_.locksGuides());
    if (actionClearGuides_) actionClearGuides_->setEnabled(session_.canClearGuides());
}

void MainWindow::toggleCanvasOnly()
{
    // Toggle Fullscreen (F): every panel and bar hidden, the canvas alone on black over the whole screen (mac canvasOnly).
    const bool entering = !canvasOnly_;
    if (entering && (!session_.hasDocument() || QApplication::activeModalWidget())) {
        if (actionFullscreen_) { const QSignalBlocker blocker(actionFullscreen_); actionFullscreen_->setChecked(false); }
        return;
    }
    canvasOnly_ = entering;
    if (gifTimeline_) gifTimeline_->refresh(canvasOnly_);
    if (movieTimeline_) movieTimeline_->refresh(canvasOnly_);
    for (const char *name : {"tabBar", "transformBar", "toolRail", "inspector", "bottomStatus"})
        if (auto *widget = findChild<QWidget *>(QLatin1String(name))) widget->setVisible(!entering);
    // Collapsed rather than hidden, so the menus' shortcuts keep working.
    menuBar()->setMaximumHeight(entering ? 0 : QWIDGETSIZE_MAX);
    canvas_->setCanvasOnly(entering);
    updateRulerVisibility();
    if (entering) { stateBeforeCanvasOnly_ = windowState(); showFullScreen(); }
    else if (stateBeforeCanvasOnly_.testFlag(Qt::WindowFullScreen)) showFullScreen();
    else if (stateBeforeCanvasOnly_.testFlag(Qt::WindowMaximized)) showMaximized();
    else showNormal();
    if (actionFullscreen_) { const QSignalBlocker blocker(actionFullscreen_); actionFullscreen_->setChecked(entering); }
}

void MainWindow::updateRulerVisibility()
{
    const bool show = session_.showsRulers() && session_.hasDocument() && !canvasOnly_;
    if (rulerCorner_) rulerCorner_->setVisible(show);
    if (horizontalRuler_) {
        horizontalRuler_->setVisible(show);
        if (show) horizontalRuler_->update();
    }
    if (verticalRuler_) {
        verticalRuler_->setVisible(show);
        if (show) verticalRuler_->update();
    }
}

InlineTextEditor *MainWindow::inlineTextEditor() const
{
    return inlineTextEditor_ && !inlineTextEditor_->objectName().isEmpty() ? inlineTextEditor_.data() : nullptr;
}

bool MainWindow::isMenuBarVisible() const
{
    if (!menuBar() || menuBar()->isHidden()) {
        return false;
    }
    if (const auto *act = findChild<QAction *>(QStringLiteral("showMenuBar"))) {
        return act->isChecked();
    }
    return true;
}

void MainWindow::updateMenuRestoreButton()
{
    if (!menuRestoreButton_) return;
    const bool visible = isMenuBarVisible();
    if (visible) {
        menuRestoreButton_->setToolTip(tr("Hide menu bar (Ctrl+Shift+M)"));
        menuRestoreButton_->setAccessibleName(tr("Hide menu bar"));
        if (quickFileMenu_ && quickFileMenu_->isVisible()) {
            quickFileMenu_->close();
        }
    } else {
        menuRestoreButton_->setToolTip(tr("Show menu bar (Ctrl+Shift+M) · Right-click for menu bar"));
        menuRestoreButton_->setAccessibleName(tr("Show menu bar"));
    }
}

void MainWindow::updateTypeBar()
{
    if (!textColorSwatch_ || !canvas_) return;
    const bool active = canvas_->tool() == CanvasWidget::Tool::Text;
    const bool editing = inlineTextEditor() != nullptr;
    textColorLabel_->setVisible(active); textColorSwatch_->setVisible(active);
    // The foreground color is the text's: it follows the letters under the caret while text is edited.
    const QColor color = session_.paletteColor(false);
    QPixmap chip(22, 14); chip.fill(color);
    { QPainter p(&chip); p.setPen(QColor(0, 0, 0, 90)); p.drawRect(chip.rect().adjusted(0, 0, -1, -1)); }
    textColorSwatch_->setIcon(QIcon(chip)); textColorSwatch_->setIconSize(chip.size());
    textColorSwatch_->setProperty("shownColor", color);
    textColorSwatch_->setToolTip(editing ? tr("Color of the selected letters, or all the text") : tr("Color of the next text"));
    textCancelButton_->setVisible(active && editing); textDoneButton_->setVisible(active && editing);
    const Layer *layer = session_.activeLayer();
    textEditButton_->setVisible(active && !editing);
    textEditButton_->setEnabled(layer && layer->text && !layer->image.isNull());
}

void MainWindow::updateShapeBar()
{
    if (!shapeFillSwatch_ || !canvas_) return;
    const bool active = canvas_->tool() == CanvasWidget::Tool::Shape;
    session_.shapeToolActive = active;
    const Layer *shape = session_.editingShapeLayer();
    const Layer *line = session_.editingLineLayer();
    const ShapeKind kind = shape ? shape->shapeStyle->kind : line ? ShapeKind::Line : canvas_->shapeKind();
    const bool showsStroke = active && !line && (shape || kind != ShapeKind::Line);
    const bool showsRadius = active && !line && kind == ShapeKind::Rectangle;
    const bool showsLine = active && (line || (!shape && kind == ShapeKind::Line));
    const auto paintSwatch = [](QToolButton *button, const QColor &color) {
        QPixmap chip(22, 14); chip.fill(color);
        { QPainter p(&chip); p.setPen(QColor(0, 0, 0, 90)); p.drawRect(chip.rect().adjusted(0, 0, -1, -1)); }
        button->setIcon(QIcon(chip)); button->setIconSize(chip.size());
    };
    shapeFillLabel_->setText(showsStroke ? tr("Fill") : tr("Color"));
    shapeFillLabel_->setVisible(active); shapeFillSwatch_->setVisible(active);
    shapeFillSwatch_->setToolTip(line ? tr("Color of the selected line") : shape ? tr("Fill color of the selected shape") : tr("Color of the next shape"));
    paintSwatch(shapeFillSwatch_, session_.displayedShapeFill());
    for (QWidget *w : std::initializer_list<QWidget *>{shapeStrokeLabel_, shapeStrokeSwatch_, shapeStrokeWidthLabel_, shapeStrokeWidthField_}) w->setVisible(showsStroke);
    paintSwatch(shapeStrokeSwatch_, session_.displayedShapeStroke());
    shapeRadiusField_->setVisible(showsRadius); shapeRadiusLabel_->setVisible(showsRadius);
    auto *smooth = findChild<QCheckBox *>(QStringLiteral("shapeSmoothing"));
    auto *lineStyle = findChild<QComboBox *>(QStringLiteral("shapeLineStyle"));
    auto *lineCap = findChild<QComboBox *>(QStringLiteral("shapeLineCap"));
    if (smooth) smooth->setVisible(showsRadius);
    shapeLineWidthField_->setVisible(showsLine); shapeLineWidthLabel_->setVisible(showsLine);
    if (lineStyle) lineStyle->setVisible(showsLine);
    if (lineCap) lineCap->setVisible(showsLine);
    if (!active) return;
    {
        const QSignalBlocker a(shapeStrokeWidthField_), b(shapeRadiusField_), c(shapeLineWidthField_);
        shapeStrokeWidthField_->setValue(session_.displayedStrokeWidth());
        shapeRadiusField_->setValue(session_.displayedCornerRadius());
        shapeLineWidthField_->setValue(session_.displayedLineWidth());
    }
    if (smooth) { const QSignalBlocker d(smooth); smooth->setChecked(session_.displayedShapeSmoothing()); smooth->setEnabled(session_.displayedCornerRadius() > 0); }
    if (lineStyle) { const QSignalBlocker e(lineStyle); lineStyle->setCurrentText(session_.displayedLineStyle()); }
    if (lineCap) { const QSignalBlocker f(lineCap); lineCap->setCurrentText(session_.displayedLineCap()); }
    // The canvas drags out what the bar shows.
    canvas_->setShapeCornerRadius(session_.displayedCornerRadius());
    canvas_->setShapeSmoothing(session_.displayedShapeSmoothing());
    canvas_->setShapeLineWidth(session_.displayedLineWidth());
    canvas_->setShapeLineStyle(session_.displayedLineStyle());
    canvas_->setShapeLineCap(session_.displayedLineCap());
    canvas_->setShapeDraftStyle(session_.nextShapeFill(), session_.displayedShapeStroke(), shape ? shape->shapeStyle->strokeWidth.value_or(0) : session_.displayedStrokeWidth());
}

void MainWindow::pickShapeColor(bool fill)
{
    finishInlineText();
    const bool editing = fill ? (session_.editingShapeLayer() || session_.editingLineLayer())
                              : (session_.editingShapeLayer() && session_.editingShapeLayer()->shapeStyle->strokeWidth);
    // Editing a shape, the picker starts from its own color; otherwise from what the swatch shows (mac openShapeFillPicker).
    const Layer *edited = session_.editingShapeLayer() ? session_.editingShapeLayer() : session_.editingLineLayer();
    const QColor start = fill ? (edited ? edited->shapeStyle->color() : session_.displayedShapeFill()) : session_.displayedShapeStroke();
    ColorPickerDialog picker(start, this);
    picker.setWindowTitle(fill ? tr("Color Picker (Fill Color)") : tr("Color Picker (Stroke Color)"));
    if (editing) connect(&picker, &ColorPickerDialog::currentColorChanged, this, [this, fill](const QColor &color) {
        session_.previewShapeColor(color, fill); canvas_->invalidateDocument(); canvas_->update();
    });
    const bool accepted = runSamplingPicker(picker) == QDialog::Accepted;
    session_.cancelShapeColorPreview();
    if (accepted) { if (fill) session_.pickShapeFill(picker.selectedColor()); else session_.pickShapeStroke(picker.selectedColor()); }
    syncDocumentViews();
}

void MainWindow::syncDocumentViews(bool compositeChanged)
{
    const bool enteringCanvas = session_.document() && canvasStack_->currentWidget() != canvas_;
    const QPointer<QWidget> focusBeforeEntry = enteringCanvas ? QApplication::focusWidget() : nullptr;
    document_ = session_.document();
    canvasStack_->setCurrentWidget(document_ ? static_cast<QWidget *>(canvas_) : canvasStack_->widget(0));
    // Selecting a live shape with the Shape tool in use switches the tool to its kind (mac 8997bfe); the bar then shows
    // that shape's values.
    if (canvas_->tool() == CanvasWidget::Tool::Shape && document_ && document_->activeLayerId != shapeKindAdoptedFor_) {
        shapeKindAdoptedFor_ = document_->activeLayerId;
        if (const auto kind = session_.selectedShapeKind(); kind && *kind != canvas_->shapeKind()) canvas_->setShapeKind(*kind);
    }
    updateShapeBar();
    updateTypeBar();
    if (enteringCanvas) QTimer::singleShot(0, canvas_, [this, focusBeforeEntry] {
        QWidget *current = QApplication::focusWidget();
        if (canvas_->isVisible() && (!current || current == focusBeforeEntry || !current->isVisible())) canvas_->setFocus(Qt::OtherFocusReason);
    });
    if (!document_ && suggestClipboardOnEmpty_) {
        suggestClipboardOnEmpty_ = false;
        const QImage clipboard = QGuiApplication::clipboard()->image();
        if (!clipboard.isNull() && clipboard.width() <= 30000 && clipboard.height() <= 30000
            && qint64(clipboard.width()) * clipboard.height() <= DocumentLimits::maxSurfacePixels) {
            newCanvasWidth_->setValue(clipboard.width()); newCanvasHeight_->setValue(clipboard.height());
        } else { newCanvasWidth_->setValue(1920); newCanvasHeight_->setValue(1080); }
        newCanvasWidth_->setFocus(); newCanvasWidth_->selectAll();
    }
    canvas_->setDocument(document_, compositeChanged);
    canvas_->setCloneTracking(session_.cloneSource(), session_.cloneOffset());
    canvas_->setSelectedLayerIds(session_.selectedLayerIds());
    canvas_->setTransformMask(session_.isMaskSelected() && session_.activeLayer() && !session_.activeLayer()->maskLinked);
    canvas_->setMaskTarget(session_.isMaskSelected());
    canvas_->setFloatingTransform(session_.hasFloatingSelection());
    refreshPaletteSwatches();
    layerModel_->setDocument(document_, compositeChanged);
    if (selectedEffect_) {
        bool stillExists = false;
        if (document_) {
            for (const Layer &l : document_->layers) {
                if (l.id == selectedEffect_->layerId && l.effects.has_value() && l.effects->contains(selectedEffect_->kind)) {
                    stillExists = true;
                    break;
                }
            }
        }
        if (!stillExists) selectedEffect_ = std::nullopt;
    }
    {
        const QSignalBlocker blocker(layerView_->selectionModel());
        if (layerFilterTypes_.contains(QStringLiteral("Selected")))
            layerModel_->setFilter(layerSearch_->text(), layerFilterTypes_, session_.selectedLayerIds());
        layerView_->selectionModel()->clearSelection();
        QModelIndex primaryIndex;
        if (document_) {
            for (int row = 0; row < layerModel_->rowCount(); ++row) {
                const QModelIndex index = layerModel_->index(row, 0);
                const auto id = layerModel_->layerId(index); if (!id) continue;
                if (selectedEffect_ && layerModel_->isEffect(index)) {
                    if (*id == selectedEffect_->layerId && layerModel_->effectKind(index) == selectedEffect_->kind) {
                        layerView_->selectionModel()->select(index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
                        primaryIndex = index;
                    }
                } else if (!selectedEffect_ && !layerModel_->isEffect(index)) {
                    if (session_.selectedLayerIds().contains(*id)) {
                        layerView_->selectionModel()->select(index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
                    }
                    if (document_->activeLayerId && *id == *document_->activeLayerId) primaryIndex = index;
                }
            }
        }
        layerView_->selectionModel()->setCurrentIndex(primaryIndex, QItemSelectionModel::NoUpdate);
        const auto active=document_?document_->activeLayerId:std::optional<QUuid>{};
        if(active!=revealedLayer_){revealedLayer_=active;if(primaryIndex.isValid())layerView_->scrollTo(primaryIndex,QAbstractItemView::EnsureVisible);}
    }
    layerCount_->setText(document_ ? QString::number(document_->layers.size()) : QStringLiteral("0"));
    updateLayerFilterState();
    if (document_) {
        updateStatusDimensions();
        updateToolHint();
    }
    updateInspector();
    updateRulerVisibility();
    refreshTitle();
}

void MainWindow::updateStatusDimensions()
{
    if (!statusDimensions_ || !document_) return;
    // The canvas's size, then the selection's: the Marquee as it's drawn, then the box around any selection, cut to the
    // canvas, with its feather beside it since the ants look the same at any feather (mac 63f1013, 820b8fa).
    QString text = QStringLiteral("%1 × %2 px").arg(document_->canvasSize.width()).arg(document_->canvasSize.height());
    if (const auto shape = canvas_ ? canvas_->dragOutSize() : std::nullopt; shape && shape->shape) {
        // A shape's or line's size as it's dragged out (mac de6837b).
        text += (shape->line ? tr("   Line %1") : tr("   Shape %1")).arg(shape->text);
    } else if (const auto draft = canvas_ ? canvas_->marqueeDraft() : std::nullopt) {
        text += tr("   Selection %1 × %2 px").arg(draft->width()).arg(draft->height());
    } else if (const auto size = session_.selectionSize()) {
        text += tr("   Selection %1 × %2 px").arg(size->width()).arg(size->height());
        if (const auto feather = session_.selectionFeather()) text += tr(" · Feather %1 px").arg(*feather);
    }
    statusDimensions_->setText(text);
}

void MainWindow::showAbout()
{
    // Version, license, and the work it builds on, with links (the parts that ship under licenses of their own).
    showAboutPanel(this, tr("About CompositorLX"), QApplication::windowIcon().isNull() ? QIcon(QStringLiteral(":/icons/compositor-lx.svg")) : QApplication::windowIcon(), tr("CompositorLX %1").arg(QCoreApplication::applicationVersion()), tr(
        "<p>A layer-based image editor for Linux: the Qt port of "
        "<a href=\"https://github.com/robbietilton/Compositor\">Compositor</a> by Robbie Tilton.</p>"
        "<p>Released under the MIT License. "
        "<a href=\"https://github.com/ClaudiuJitea/compositorLX\">Source code and releases</a></p>"
        "<p><b>Built with</b><br>"
        "Qt %1 (LGPL-3.0)<br>"
        "ONNX Runtime (MIT) and the U²-Net model (Apache-2.0) for Remove Background and Select Subject<br>"
        "LibRaw (LGPL-2.1 / CDDL-1.0) for camera RAW files</p>").arg(QString::fromLatin1(qVersion())));
}

void MainWindow::showAboutQt()
{
    // Qt's own About text (QMessageBox::aboutQt) in the editor's panel.
    QIcon logo(QStringLiteral(":/qt-project.org/qmessagebox/images/qtlogo-64.png"));
    showAboutPanel(this, tr("About Qt"), logo, tr("Qt %1").arg(QString::fromLatin1(qVersion())), tr(
        "<p>This program uses Qt version %1, under the GNU Lesser General Public License version 3.</p>"
        "<p>Qt is a C++ toolkit for cross-platform application development. It provides single-source portability across "
        "all major desktop operating systems, as well as embedded and mobile platforms.</p>"
        "<p>Qt is a product of The Qt Company, developed as an open source project. "
        "See <a href=\"https://www.qt.io/\">qt.io</a> and "
        "<a href=\"https://www.qt.io/licensing/\">qt.io/licensing</a> for more information.</p>"
        "<p>Copyright © The Qt Company Ltd and other contributors.</p>").arg(QString::fromLatin1(qVersion())));
}

void MainWindow::checkForUpdates() { runUpdateCheck(true); }

void MainWindow::startAutomaticUpdateChecks()
{
    const auto checkIfDue = [this] {
        QSettings settings;
        if (!settings.value(QLatin1String(UpdateCheck::automaticKey), true).toBool()) return;
        if (UpdateCheck::isDue(settings.value(QLatin1String(UpdateCheck::lastCheckedKey)).toDateTime(), QDateTime::currentDateTimeUtc()))
            runUpdateCheck(false);
    };
    // A second after the window is up, as macOS starts Sparkle; then hourly, to catch the day passing in a long session.
    QTimer::singleShot(1000, this, checkIfDue);
    auto *timer = new QTimer(this);
    timer->setInterval(60 * 60 * 1000);
    connect(timer, &QTimer::timeout, this, checkIfDue);
    timer->start();
}

void MainWindow::runUpdateCheck(bool userInitiated)
{
    if (updateCheckRunning_) return;
    updateCheckRunning_ = true;
    auto *network = new QNetworkAccessManager(this);
    QNetworkRequest request(QUrl(QStringLiteral("https://api.github.com/repos/ClaudiuJitea/compositorLX/releases/latest")));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("CompositorLX/%1").arg(QCoreApplication::applicationVersion()));
    request.setTransferTimeout(30000);
    QNetworkReply *reply = network->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, network, userInitiated] {
        updateCheckRunning_ = false;
        const QByteArray payload = reply->readAll(); const QString error = reply->errorString(); const bool ok = reply->error() == QNetworkReply::NoError;
        reply->deleteLater(); network->deleteLater();
        // A check nobody asked for keeps quiet when it fails, as Sparkle's scheduled checks do.
        if (!ok) { if (userInitiated) showMessage(this, tr("Could Not Check for Updates"), tr("The release service could not be reached."), error); return; }
        const QJsonObject release = QJsonDocument::fromJson(payload).object();
        const QString tag = release.value(QStringLiteral("tag_name")).toString(); const QUrl page(release.value(QStringLiteral("html_url")).toString());
        if (tag.isEmpty()) { if (userInitiated) showMessage(this, tr("Could Not Check for Updates"), tr("The release response was not recognized.")); return; }
        const QString running = QCoreApplication::applicationVersion();
        QSettings settings;
        if (!UpdateCheck::offers(tag, running, settings.value(QLatin1String(UpdateCheck::skippedKey)).toString(), userInitiated)) {
            settings.setValue(QLatin1String(UpdateCheck::lastCheckedKey), QDateTime::currentDateTimeUtc());
            if (updateChecked_) updateChecked_();
            if (userInitiated) showMessage(this, tr("CompositorLX Is Up to Date"), tr("You are using the latest available version (%1).").arg(running));
            return;
        }
        // An offer found in the background waits for the person to finish with an open panel, and is asked again later.
        const auto busy = [] {
            if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) return true;
            for (QWidget *top : QApplication::topLevelWidgets()) if (top->isVisible() && top->property("compositorFloatingEditor").toBool()) return true;
            return false;
        };
        if (!userInitiated && busy()) { QTimer::singleShot(10 * 60 * 1000, this, [this] { runUpdateCheck(false); }); return; }
        settings.setValue(QLatin1String(UpdateCheck::lastCheckedKey), QDateTime::currentDateTimeUtc());
        if (updateChecked_) updateChecked_();
        // macOS's update alert (UpdateDriver.showUpdateFound): the versions, what's new a line a change, and Install,
        // Remind Me Later or Skip This Version. LX can't install itself, so its first button opens the release's downloads.
        const QString available = UpdateCheck::version(tag).toString();
        QStringList lines;
        for (const QString &change : UpdateCheck::changes(release.value(QStringLiteral("body")).toString()))
            lines.append(change == QStringLiteral("…") ? change : QStringLiteral("•  ") + change);
        const auto choice = showMessage(this, tr("A new version of CompositorLX is available!"),
                                        tr("CompositorLX %1 is now available — you have %2. Would you like to download it now?").arg(available, running),
                                        lines.join(QLatin1Char('\n')), QMessageBox::Open | QMessageBox::Cancel | QMessageBox::Ignore, QMessageBox::Open,
                                        {{QMessageBox::Open, tr("Download Update")}, {QMessageBox::Cancel, tr("Remind Me Later")}, {QMessageBox::Ignore, tr("Skip This Version")}});
        if (choice == QMessageBox::Open) QDesktopServices::openUrl(page);
        else if (choice == QMessageBox::Ignore) settings.setValue(QLatin1String(UpdateCheck::skippedKey), tag);
    });
}

void MainWindow::deleteLayersWithMaskChoice()
{
    if (selectedEffect_) {
        const auto sel = *selectedEffect_;
        selectedEffect_ = std::nullopt;
        session_.removeLayerEffect(sel.layerId, sel.kind);
        syncDocumentViews();
        return;
    }
    // With one layer's mask thumbnail targeted only the mask goes (mac deleteLayerOrMask).
    if (const Layer *active = session_.activeLayer(); active && session_.isMaskSelected() && !active->mask.isNull() && session_.selectedLayerIds().size() <= 1) {
        session_.deleteLayerMask(); syncDocumentViews(); return;
    }
    if (session_.selectedDeletionLiveMaskDependents().isEmpty()) { session_.deleteSelectedLayers(); syncDocumentViews(); return; }
    const QMessageBox::StandardButton choice = showMessage(this, tr("This layer supplies a live mask"),
        tr("Bake keeps the current masked appearance. Remove Links reveals the dependent layers' pixels."), QString(),
        QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::Yes,
        {{QMessageBox::Yes, tr("Bake and Delete")}, {QMessageBox::No, tr("Remove Links and Delete")}});
    if (choice != QMessageBox::Yes && choice != QMessageBox::No) return;
    session_.deleteSelectedLayers(choice == QMessageBox::Yes); syncDocumentViews();
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls() || event->mimeData()->hasImage() || event->mimeData()->hasFormat(QStringLiteral("application/x-compositor-layers"))) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event)
{
    if (event->mimeData()->hasFormat(QStringLiteral("application/x-compositor-layers"))) {
        QVector<QUuid> ids;
        for (const auto &part : event->mimeData()->data(QStringLiteral("application/x-compositor-layers")).split('\n')) {
            const QUuid id(QString::fromUtf8(part)); if (!id.isNull() && !ids.contains(id)) ids.push_back(id);
        }
        if (copyLayersToTab(ids, currentTab_, false)) {
            event->setDropAction(Qt::CopyAction); event->accept();
        }
        return;
    }
    if (event->mimeData()->hasImage()) {
        const QImage image = qvariant_cast<QImage>(event->mimeData()->imageData());
        // Centered on the canvas, as File › Import places it, wherever it was let go (mac d56906e).
        if (!image.isNull() && session_.insertImage(image, tr("Dropped Image"))) { syncDocumentViews(); event->acceptProposedAction(); }
        return;
    }
    if (!event->mimeData()->hasUrls()) return;
    QStringList paths;
    for (const QUrl &url : event->mimeData()->urls()) if (url.isLocalFile()) paths << url.toLocalFile();
    if (receiveFiles(paths)) event->acceptProposedAction();
}

// Files handed to the window (drop, command line): at most one project, opened first, then whatever images came with
// it (mac ProjectController.receive).
bool MainWindow::receiveFiles(const QStringList &paths)
{
    QStringList projects, others;
    for (const QString &path : paths) {
        if (!QFileInfo::exists(path)) {
            showMessage(this, tr("Could Not Open File"), tr("“%1” could not be found.").arg(QFileInfo(path).fileName()));
            continue;
        }
        if (QFileInfo(path).fileName() == QLatin1String("manifest.json") && QFileInfo(path).absolutePath().endsWith(QStringLiteral(".comp"), Qt::CaseInsensitive)) projects << QFileInfo(path).absolutePath();
        else if (path.endsWith(QStringLiteral(".comp"), Qt::CaseInsensitive) || (QFileInfo(path).isDir() && QFileInfo(path).fileName().endsWith(QStringLiteral(".comp"), Qt::CaseInsensitive))) projects << path;
        else if (QFileInfo(path).isFile()) others << path;
        else if (QFileInfo(path).isDir()) projects << path;
    }
    if (projects.size() > 1) {
        showMessage(this, tr("Open one project at a time"), tr("Several projects were given. Open them one after another; each opens in its own tab."));
        return false;
    }
    bool handled = false;
    if (!projects.isEmpty()) {
        if (!openProject(projects.constFirst())) return false;
        handled = true;
    }
    if (!others.isEmpty()) handled = importImageFiles(others) || handled;
    return handled;
}

void MainWindow::restoreWindowState()
{
    if (ToolDefaults::enabled() && restoreGeometry(QSettings().value(QStringLiteral("ui/windowGeometry")).toByteArray())) return;
    if (const QScreen *screen = this->screen()) {
        const QRect available = screen->availableGeometry();
        resize(QSize(1440, 860).boundedTo(available.size() * 0.9).expandedTo(minimumSize()));
        move(available.center() - rect().center());
    }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // Let the panel finish its transaction before asking which document edits to save. Closing
    // while its nested event loop still owns the edit used to miss the pending filter revision.
    bool finishingPanel = false;
    for (QDialog *dialog : findChildren<QDialog *>())
        if (dialog->isVisible() && dialog->property("compositorFloatingEditor").toBool()) {
            dialog->accept(); finishingPanel = true;
        }
    if (finishingPanel) {
        event->ignore(); QTimer::singleShot(0,this,[this] { close(); }); return;
    }
    cancelActiveSelectionTask();
    finishInlineText();
    if (transformOriginalDocument_) finishPersistentTransform(true);
    canvas_->resolvePendingGradient(); canvas_->resolvePendingDistortion(); canvas_->resolvePendingCrop(false);
    if (session_.hasFloatingSelection()) session_.commitSelectionTransform();
    finishWriting();
    stashCurrentTab();
    const int initiallyActive = currentTab_;
    QVector<int> order; order.push_back(initiallyActive);
    for (int i = 0; i < workspaceTabs_.size(); ++i) if (i != initiallyActive) order.push_back(i);
    for (int index : order) {
        if (index < 0 || index >= workspaceTabs_.size() || !workspaceTabs_.at(index).isModified()) continue;
        tabs_->setCurrentIndex(index);
        activateTab(index);
        if (!confirmReplacement()) { event->ignore(); return; }
        stashCurrentTab();
    }
    for (const QString &path : std::as_const(tabRecoveryPaths_)) {
        const QString root = QDir(recoveryDirectory()).absolutePath() + QLatin1Char('/');
        if (QFileInfo(path).isDir() && QFileInfo(path).absoluteFilePath().startsWith(root)) QDir(path).removeRecursively();
    }
    if (ToolDefaults::enabled()) QSettings().setValue(QStringLiteral("ui/windowGeometry"), saveGeometry());
    event->accept();
}

void MainWindow::updateTabOverflow()
{
    if (!tabs_ || !tabOverflow_) return;
    int hidden = 0;
    for (int i = 0; i < tabs_->count(); ++i) {
        const QRect rect = tabs_->tabRect(i);
        if (rect.left() < 0 || rect.right() > tabs_->width()) ++hidden;
    }
    tabOverflow_->setVisible(hidden > 0);
    if (hidden > 0) tabOverflow_->setText(hidden == 1 ? tr("1 more tab") : tr("%1 more tabs").arg(hidden));
}

// While Control is held the Auto Select box shows flipped, and while Shift is held the aspect lock does, as what a
// press will do (mac bca8f13). Keys held while typing in a field don't count, so shortcuts there don't flicker the bar.
void MainWindow::syncHeldModifiers()
{
    auto *autoSelect = findChild<QCheckBox *>(QStringLiteral("transformAutoSelect"));
    auto *lock = findChild<QToolButton *>(QStringLiteral("transformRatioLock"));
    // Held Shift (add) and Option (subtract) show on the Marquee/Lasso/Magic mode control and cursor as they are held.
    if (auto *modeControl = findChild<SegmentedControl *>(QStringLiteral("selectionMode")); modeControl && canvas_) {
        const QWidget *editing = QApplication::focusWidget();
        const bool field = editing && (qobject_cast<const QLineEdit *>(editing) || qobject_cast<const QAbstractSpinBox *>(editing));
        const Qt::KeyboardModifiers keys = field ? Qt::KeyboardModifiers() : QApplication::queryKeyboardModifiers();
        const int shown = SelectionOps::modeForModifiers(keys.testFlag(Qt::ShiftModifier), keys.testFlag(Qt::AltModifier), canvas_->chosenSelectionMode());
        if (modeControl->currentIndex() != shown) { const QSignalBlocker blocker(modeControl); modeControl->setCurrentIndex(shown); }
        canvas_->refreshSelectionCursor();
    }
    if (!autoSelect || !lock) return;
    const QWidget *focus = QApplication::focusWidget();
    const bool typing = focus && (qobject_cast<const QLineEdit *>(focus) || qobject_cast<const QAbstractSpinBox *>(focus) || qobject_cast<const QTextEdit *>(focus) || qobject_cast<const QPlainTextEdit *>(focus));
    const Qt::KeyboardModifiers held = typing ? Qt::KeyboardModifiers() : QApplication::queryKeyboardModifiers();
    const bool ctrl = held.testFlag(Qt::ControlModifier), shift = held.testFlag(Qt::ShiftModifier);
    if (autoSelectFlipped_ != ctrl) {
        autoSelectFlipped_ = ctrl;
        const QSignalBlocker blocker(autoSelect);
        autoSelect->setChecked(canvas_->transformAutoSelects() != ctrl);
    }
    if (ratioLockFlipped_ != shift) {
        ratioLockFlipped_ = shift;
        const QSignalBlocker blocker(lock);
        lock->setChecked(canvas_->locksTransformRatio() != shift);
    }
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    // Escape in the layer search clears it, then on an empty one closes it and gives the canvas back the keyboard;
    // it is taken before any window shortcut can be.
    if (watched == layerSearch_ && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)
        && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        if (event->type() == QEvent::KeyPress) {
            if (!layerSearch_->text().isEmpty()) layerSearch_->clear();
            else { setLayerSearchOpen(false); if (canvas_) canvas_->setFocus(); }
        }
        event->accept(); return true;
    }
    if (watched == layerOpacityField_ && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)
        && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        if (event->type() == QEvent::KeyPress && canvas_) canvas_->setFocus();
        event->accept(); return true;
    }
    if (watched->objectName() == "toolRailViewport" && event->type() == QEvent::Resize) {
        auto *host = findChild<QWidget *>("toolRailTools"); auto *rail = findChild<QWidget *>("toolRail");
        auto *grid = host ? qobject_cast<QGridLayout *>(host->layout()) : nullptr;
        if (grid) {
            auto buttons = host->findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly);
            const int cellHeight = buttons.isEmpty() ? 32 : buttons.first()->height();
            const int columns = static_cast<QWidget *>(watched)->height() < buttons.size() * (cellHeight + grid->spacing()) ? 2 : 1;
            if (host->property("columns").toInt() != columns) {
                host->setProperty("columns", columns);
                for (int row = 0; row <= 15; ++row) grid->setRowStretch(row, 0);
                for (int i = 0; i < buttons.size(); ++i) { grid->removeWidget(buttons[i]); grid->addWidget(buttons[i], i / columns, i % columns, Qt::AlignHCenter); }
                grid->setRowStretch((buttons.size() + columns - 1) / columns, 1); rail->setFixedWidth(columns == 2 ? 94 : 52);
            }
        }
    }
    // Escape leaves fullscreen once there's nothing in progress for it to cancel first, and isn't meant for a text field.
    if (event->type() == QEvent::KeyPress && canvasOnly_ && !QApplication::activeModalWidget() && QApplication::activeWindow() == this) {
        const auto *key = static_cast<QKeyEvent *>(event);
        QWidget *focus = QApplication::focusWidget();
        const bool typing = focus && (qobject_cast<QLineEdit *>(focus) || qobject_cast<QAbstractSpinBox *>(focus)
                                      || qobject_cast<QTextEdit *>(focus) || qobject_cast<QPlainTextEdit *>(focus));
        if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier && !typing && canvas_->escapeHasNothingToCancel()) {
            toggleCanvasOnly(); return true;
        }
    }
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease || event->type() == QEvent::ApplicationStateChange
        || event->type() == QEvent::WindowActivate || event->type() == QEvent::MouseButtonPress)
        QTimer::singleShot(0, this, &MainWindow::syncHeldModifiers);
    if (event->type() == QEvent::Show) {
        if (auto *dialog = qobject_cast<QDialog *>(watched)) {
            dialog->setWindowIcon(QIcon());
            if (auto *message = qobject_cast<QMessageBox *>(dialog)) message->setIcon(QMessageBox::NoIcon);
            const auto clearButtonIcons = [dialog] {
                for (QAbstractButton *button : dialog->findChildren<QAbstractButton *>()) button->setIcon(QIcon());
            };
            clearButtonIcons();
            QTimer::singleShot(0, dialog, clearButtonIcons);
        }
    }
    if (layerView_ && (watched == layerView_ || watched == layerView_->viewport())) {
        // Alt-dragging a layer always duplicates it, as Option-dragging does on macOS: Alt held as the drag begins counts
        // as well as at the drop, and a drag from low on the row copies rather than clipping, since only an Alt-click
        // (no drag) clips (mac 8e2659d). Ctrl, Qt's own copy key on Linux, copies too.
        if (event->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton)
            layerDragAltAtPress_ = static_cast<QMouseEvent *>(event)->modifiers().testFlag(Qt::AltModifier);
        if (watched == layerView_->viewport() && event->type() == QEvent::DragEnter) layerModel_->setDropCopies(false);
        if (watched == layerView_->viewport() && (event->type() == QEvent::DragMove || event->type() == QEvent::Drop)) {
            auto *drop = static_cast<QDropEvent *>(event);
            if (drop->source() == layerView_ && (layerDragAltAtPress_ || drop->modifiers().testFlag(Qt::AltModifier)
                                                 || QGuiApplication::queryKeyboardModifiers().testFlag(Qt::AltModifier))
                && drop->possibleActions().testFlag(Qt::CopyAction)) {
                drop->setDropAction(Qt::CopyAction);
                if (event->type() == QEvent::Drop) layerModel_->setDropCopies(true);
            }
        }
        if(event->type()==QEvent::MouseButtonPress&&static_cast<QMouseEvent *>(event)->button()==Qt::MiddleButton) {
            layerPanStart_=static_cast<QMouseEvent *>(event)->position().toPoint();layerPanScroll_=layerView_->verticalScrollBar()->value();layerView_->viewport()->setCursor(Qt::ClosedHandCursor);return true;
        }
        if(event->type()==QEvent::MouseMove&&layerPanStart_) {
            const int delta=static_cast<QMouseEvent *>(event)->position().toPoint().y()-layerPanStart_->y();layerView_->verticalScrollBar()->setValue(layerPanScroll_-delta);return true;
        }
        if(event->type()==QEvent::MouseButtonRelease&&static_cast<QMouseEvent *>(event)->button()==Qt::MiddleButton&&layerPanStart_) {
            layerPanStart_.reset();layerView_->viewport()->unsetCursor();return true;
        }
        // Select > All offers Select All to the focused view first; with the Layers panel just clicked, its list took it
        // and selected every layer. The canvas gets it instead (mac 451281e); a layer's name being edited still gets it first.
        if (event->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent *>(event)->matches(QKeySequence::SelectAll)) {   // a name being edited has the focus itself, not the list
            event->ignore();
            return true;
        }
        if (event->type() == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) {
                deleteLayersWithMaskChoice();
                return true;
            }
            // Letters are the tools' and menus' keys here as on the canvas, never typing to jump to a layer's name: F,
            // Toggle Fullscreen, used to select a folder called "Folder 1" (mac 2872eb1).
            if ((key->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier)) == Qt::NoModifier && !key->text().isEmpty() && key->text().at(0).isLetterOrNumber()) {
                if (key->key() == Qt::Key_F && key->modifiers() == Qt::NoModifier)
                    if (auto *fullscreen = findChild<QAction *>(QStringLiteral("cmdFullscreen"))) fullscreen->trigger();
                return true;
            }
        }
        const auto toggleSwipeRow = [this](const QPoint &point) {
            const QModelIndex index = layerView_->indexAt(point); const auto id = layerModel_->layerId(index);
            if (!id || visibilitySwipeVisited_.contains(*id)) return;
            const auto it = std::find_if(document_->layers.cbegin(), document_->layers.cend(), [&](const Layer &layer){return layer.id==*id;});
            if (it == document_->layers.cend()) return;
            if (it->visible != visibilitySwipeValue_) session_.toggleLayerVisibility(*id);
            visibilitySwipeVisited_.insert(*id); syncDocumentViews();
        };
        if (event->type() == QEvent::MouseButtonDblClick) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            const QModelIndex index = layerView_->indexAt(mouse->position().toPoint());
            if (layerModel_->isEffect(index)) {
                const auto id = layerModel_->layerId(index);
                const auto kind = layerModel_->effectKind(index);
                if (id && kind) {
                    layerEffectsDialog(*id, *kind);
                    return true;
                }
            }
        }
        if (event->type() == QEvent::MouseButtonPress) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            const QModelIndex index = layerView_->indexAt(mouse->position().toPoint()); const auto id = layerModel_->layerId(index);
            if (mouse->button() == Qt::LeftButton && id) {
                if (layerModel_->isEffect(index)) {
                    const auto kind = layerModel_->effectKind(index);
                    const int depth = index.data(Qt::UserRole + 1).toInt();
                    const int indent = std::min(depth, 8) * 18;
                    const int eyeX = 38 + indent;
                    if (kind && mouse->position().x() >= eyeX - 6 && mouse->position().x() <= eyeX + 22) {
                        session_.toggleLayerEffect(*id, *kind);
                        syncDocumentViews();
                        return true;
                    }
                    selectedEffect_ = EffectSelection{*id, *kind};
                    session_.selectLayer(*id);
                    syncDocumentViews(false);
                    return false;
                } else {
                    const int depth = index.data(Qt::UserRole + 1).toInt();
                    const int indent = std::min(depth, 8) * 18;
                    const int thumbX = 34 + indent;
                    const QImage maskImg = index.data(Qt::UserRole + 3).value<QImage>();
                    if (!maskImg.isNull() && mouse->position().x() >= thumbX + 41 && mouse->position().x() <= thumbX + 78) {
                        pendingMaskDrag_ = true;
                        maskDragStartPos_ = mouse->position().toPoint();
                        maskDragLayerId_ = *id;
                    }
                    if (layerModel_->data(index, LayerListModel::HasEffectsRole).toBool()) {
                        const QRect rowRect = layerView_->visualRect(index);
                        if (mouse->position().x() >= rowRect.right() - 36 && mouse->position().x() <= rowRect.right()) {
                            layerModel_->toggleEffectsExpanded(*id);
                            syncDocumentViews();
                            return true;
                        }
                    }
                    if (mouse->position().x() < 29) {
                        const auto it=std::find_if(document_->layers.cbegin(),document_->layers.cend(),[&](const Layer&l){return l.id==*id;});
                        // A clipped layer's eye, with its base hidden, shows the whole stack again (mac 3990a25).
                        if(it!=document_->layers.cend()&&session_.hiddenClippingStack(*id)){session_.toggleLayerVisibility(*id);syncDocumentViews();return true;}
                        if(it!=document_->layers.cend()){visibilitySwipeActive_=true;visibilitySwipeValue_=!it->visible;visibilitySwipeVisited_.clear();session_.beginEdit(tr("Layer Visibility"));toggleSwipeRow(mouse->position().toPoint());return true;}
                    }
                }
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            pendingMaskDrag_ = false;
            if (visibilitySwipeActive_) {
                visibilitySwipeActive_=false; session_.endEdit(); visibilitySwipeVisited_.clear(); refreshTitle(); return true;
            }
        } else if (event->type() == QEvent::Leave) layerView_->viewport()->setCursor(Qt::ArrowCursor);
        else if (event->type() == QEvent::MouseMove) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            if (pendingMaskDrag_ && (mouse->buttons() & Qt::LeftButton)) {
                if ((mouse->position().toPoint() - maskDragStartPos_).manhattanLength() >= QApplication::startDragDistance()) {
                    pendingMaskDrag_ = false;
                    const QModelIndex dragIndex = layerView_->indexAt(maskDragStartPos_);
                    const QImage maskThumb = dragIndex.data(Qt::UserRole + 3).value<QImage>();
                    auto *drag = new QDrag(layerView_);
                    auto *mime = new QMimeData;
                    const QByteArray data = maskDragLayerId_.toString(QUuid::WithoutBraces).toUtf8();
                    mime->setData(QStringLiteral("application/x-compositor-layer-mask"), data);
                    mime->setData(QStringLiteral("com.compositor.layer-mask"), data);
                    drag->setMimeData(mime);
                    if (!maskThumb.isNull()) {
                        drag->setPixmap(QPixmap::fromImage(maskThumb));
                        drag->setHotSpot(QPoint(maskThumb.width() / 2, maskThumb.height() / 2));
                    }
                    drag->exec(Qt::CopyAction);
                    return true;
                }
            }
            if (visibilitySwipeActive_ && (mouse->buttons() & Qt::LeftButton)) { toggleSwipeRow(mouse->position().toPoint()); return true; }
            const QModelIndex index = layerView_->indexAt(mouse->position().toPoint());
            Qt::CursorShape shape = Qt::ArrowCursor;
            if (index.isValid()) {
                if (layerModel_->isEffect(index)) {
                    const int depth = index.data(Qt::UserRole + 1).toInt();
                    const int indent = std::min(depth, 8) * 18;
                    const int eyeX = 38 + indent;
                    if (mouse->position().x() >= eyeX - 6 && mouse->position().x() <= eyeX + 22) {
                        shape = Qt::PointingHandCursor;
                    } else if (mouse->modifiers().testFlag(Qt::AltModifier)) {
                        shape = Qt::DragCopyCursor;
                    }
                } else {
                    const int depth = index.data(Qt::UserRole + 1).toInt();
                    const int indent = std::min(depth, 8) * 18;
                    const int thumbnail = 34 + indent;
                    const bool overMask = !index.data(Qt::UserRole + 3).value<QImage>().isNull()
                        && mouse->position().x() >= thumbnail + 41 && mouse->position().x() <= thumbnail + 78;
                    const bool overThumb = mouse->position().x() >= thumbnail && mouse->position().x() < thumbnail + 36;
                    if (mouse->modifiers().testFlag(Qt::AltModifier)) {
                        shape = Qt::DragCopyCursor;
                    } else if ((overThumb || overMask) && mouse->modifiers().testFlag(Qt::ControlModifier)) {
                        shape = Qt::PointingHandCursor;
                    }
                }
            }
            layerView_->viewport()->setCursor(shape);
        }
    }
    if ((watched == tabs_ || watched->property("newTabDropTarget").toBool())
        && (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop)) {
        auto *drop = static_cast<QDropEvent *>(event);
        const bool layerDrop = drop->mimeData()->hasFormat(QStringLiteral("application/x-compositor-layers"));
        const bool fileDrop = drop->mimeData()->hasUrls();
        const bool imageDrop = drop->mimeData()->hasImage();
        if (!layerDrop && !fileDrop && !imageDrop) return false;
        if (layerDrop && event->type() == QEvent::DragMove && watched == tabs_) {
            const int hovered = tabs_->tabAt(drop->position().toPoint());
            if (hovered >= 0 && hovered != currentTab_) tabs_->setCurrentIndex(hovered);
        }
        if (event->type() == QEvent::Drop) {
            const bool newTab = watched != tabs_ || tabs_->tabAt(drop->position().toPoint())<0;
            const int target = newTab ? -1 : tabs_->tabAt(drop->position().toPoint());
            if (layerDrop) {
                QVector<QUuid> ids;
                for (const QByteArray &part : drop->mimeData()->data(QStringLiteral("application/x-compositor-layers")).split('\n')) {
                    const QUuid id(QString::fromUtf8(part)); if (!id.isNull() && !ids.contains(id)) ids.push_back(id);
                }
                if (!ids.isEmpty() && (newTab || target >= 0)) copyLayersToTab(ids, target, newTab);
            } else if (imageDrop) {
                const QImage image = qvariant_cast<QImage>(drop->mimeData()->imageData());
                if (!image.isNull()) {
                    if (newTab) installInNewTab(EditorSession(), nextUntitledTitle());
                    else if (target >= 0) activateTab(target);
                    if (session_.insertImage(image, tr("Dropped Image"))) syncDocumentViews();
                }
            } else {
                QStringList paths; for (const QUrl &url : drop->mimeData()->urls()) if (url.isLocalFile()) paths << url.toLocalFile();
                if (newTab) {
                    for (const QString &path : paths) {
                        if (path.endsWith(QStringLiteral(".comp"), Qt::CaseInsensitive)) { openProject(path); continue; }
                        if (!(workspaceTabs_.size() == 1 && !document_)) installInNewTab(EditorSession(), nextUntitledTitle());
                        importImageFiles({path});
                    }
                } else if (target >= 0) {
                    activateTab(target);
                    QStringList images;
                    for (const QString &path : paths) {
                        if (path.endsWith(QStringLiteral(".comp"), Qt::CaseInsensitive)) openProject(path); else images << path;
                    }
                    if (!images.isEmpty()) importImageFiles(images);
                }
            }
        }
        drop->setDropAction(Qt::CopyAction); drop->accept(); return true;
    }
    if (blendMode_ && watched == blendMode_->view()
        && (event->type() == QEvent::Hide || event->type() == QEvent::Close)) {
        canvas_->setBlendModePreview(std::nullopt, std::nullopt);
    }
    if ((watched == foregroundSwatch_ || watched == backgroundSwatch_) && event->type() == QEvent::MouseButtonPress) {
        openColorPicker(watched == backgroundSwatch_);
        return true;
    }
    return QMainWindow::eventFilter(watched, event);
}

} // namespace compositor
