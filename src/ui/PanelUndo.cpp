#include "ui/PanelUndo.h"
#include "ui/SegmentedControl.h"

#include <QAbstractButton>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QRadioButton>
#include <QSpinBox>
#include <QTextEdit>
#include <QTimer>

namespace compositor {

namespace {
// Which press of the mouse is going on, if one is: each change made while it's held is part of one gesture.
int &presses()
{
    static int count = 0;
    return count;
}
std::optional<int> currentPress()
{
    if (QGuiApplication::mouseButtons() == Qt::NoButton) return std::nullopt;
    return presses();
}
bool isSetting(QWidget *widget)
{
    if (widget->objectName() == QLatin1String("filterPreview")) return false;
    if (qobject_cast<SegmentedControl *>(widget) || qobject_cast<QAbstractSpinBox *>(widget) || qobject_cast<QAbstractSlider *>(widget) || qobject_cast<QComboBox *>(widget)) return true;
    return qobject_cast<QCheckBox *>(widget) || qobject_cast<QRadioButton *>(widget);
}
} // namespace

PanelUndo *PanelUndo::attach(QDialog &dialog)
{
    return new PanelUndo(dialog);
}

PanelUndo::PanelUndo(QDialog &dialog) : QObject(&dialog), dialog_(dialog)
{
    for (QWidget *widget : dialog.findChildren<QWidget *>()) {
        if (!isSetting(widget)) continue;
        fields_.push_back(widget);
        if (auto *box = qobject_cast<QSpinBox *>(widget)) connect(box, &QSpinBox::valueChanged, this, &PanelUndo::changed);
        else if (auto *box = qobject_cast<QDoubleSpinBox *>(widget)) connect(box, &QDoubleSpinBox::valueChanged, this, &PanelUndo::changed);
        else if (auto *slider = qobject_cast<QAbstractSlider *>(widget)) connect(slider, &QAbstractSlider::valueChanged, this, &PanelUndo::changed);
        else if (auto *combo = qobject_cast<QComboBox *>(widget)) connect(combo, &QComboBox::currentIndexChanged, this, &PanelUndo::changed);
        else if (auto *segments = qobject_cast<SegmentedControl *>(widget)) connect(segments, &SegmentedControl::currentIndexChanged, this, &PanelUndo::changed);
        else if (auto *button = qobject_cast<QAbstractButton *>(widget)) connect(button, &QAbstractButton::toggled, this, &PanelUndo::changed);
    }
    current_ = capture();
    qApp->installEventFilter(this);
}

PanelUndo *PanelUndo::attach(QDialog &dialog, std::function<QVariant()> capture, std::function<void(const QVariant &)> restore)
{
    return new PanelUndo(dialog, std::move(capture), std::move(restore));
}

PanelUndo::PanelUndo(QDialog &dialog, std::function<QVariant()> capture, std::function<void(const QVariant &)> restore)
    : QObject(&dialog), dialog_(dialog), captures_(std::move(capture)), restores_(std::move(restore))
{
    current_ = PanelUndo::capture();
    qApp->installEventFilter(this);
}

PanelUndo::Snapshot PanelUndo::capture() const
{
    if (captures_) return {captures_()};
    Snapshot snapshot;
    snapshot.reserve(fields_.size());
    for (const QPointer<QWidget> &field : fields_) {
        if (!field) { snapshot.push_back({}); continue; }
        if (auto *box = qobject_cast<QSpinBox *>(field)) snapshot.push_back(box->value());
        else if (auto *box = qobject_cast<QDoubleSpinBox *>(field)) snapshot.push_back(box->value());
        else if (auto *slider = qobject_cast<QAbstractSlider *>(field)) snapshot.push_back(slider->value());
        else if (auto *combo = qobject_cast<QComboBox *>(field)) snapshot.push_back(combo->currentIndex());
        else if (auto *segments = qobject_cast<SegmentedControl *>(field)) snapshot.push_back(segments->currentIndex());
        else if (auto *button = qobject_cast<QAbstractButton *>(field)) snapshot.push_back(button->isChecked());
        else snapshot.push_back({});
    }
    return snapshot;
}

void PanelUndo::restore(const Snapshot &snapshot)
{
    restoring_ = true;
    if (restores_ && !snapshot.isEmpty()) restores_(snapshot.first());
    // Sliders first: a field beside one is what the settings hold, and a slider's steps can be coarser than it.
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < fields_.size() && i < snapshot.size(); ++i) {
            QWidget *field = fields_[i];
            if (!field || !snapshot[i].isValid() || (qobject_cast<QAbstractSlider *>(field) != nullptr) != (pass == 0)) continue;
            if (auto *box = qobject_cast<QSpinBox *>(field)) box->setValue(snapshot[i].toInt());
            else if (auto *box = qobject_cast<QDoubleSpinBox *>(field)) box->setValue(snapshot[i].toDouble());
            else if (auto *slider = qobject_cast<QAbstractSlider *>(field)) slider->setValue(snapshot[i].toInt());
            else if (auto *combo = qobject_cast<QComboBox *>(field)) combo->setCurrentIndex(snapshot[i].toInt());
            else if (auto *segments = qobject_cast<SegmentedControl *>(field)) segments->setCurrentIndex(snapshot[i].toInt());
            else if (auto *button = qobject_cast<QAbstractButton *>(field)) button->setChecked(snapshot[i].toBool());
        }
    restoring_ = false;
    current_ = capture();
    changePress_.reset();
}

void PanelUndo::changed()
{
    if (restoring_ || pending_) return;
    // A field and the slider beside it both report one change: they are taken together once both have it.
    pending_ = true;
    QTimer::singleShot(0, this, &PanelUndo::settle);
}

void PanelUndo::settle()
{
    pending_ = false;
    if (restoring_) return;
    const Snapshot now = capture();
    if (now == current_) return;
    const std::optional<int> press = currentPress();
    if (!press || press != changePress_) {
        past_.push_back(current_);
        future_.clear();
    }
    changePress_ = press;
    current_ = now;
}

void PanelUndo::undo()
{
    if (pending_) settle();
    if (past_.isEmpty()) return;
    future_.push_back(current_);
    restore(past_.takeLast());
}

void PanelUndo::redo()
{
    if (pending_) settle();
    if (future_.isEmpty()) return;
    past_.push_back(current_);
    restore(future_.takeLast());
}

bool PanelUndo::owns(QWidget *widget) const
{
    return widget && (widget == &dialog_ || dialog_.isAncestorOf(widget));
}

bool PanelUndo::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::MouseButtonPress) ++presses();
    if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress) return false;
    auto *key = static_cast<QKeyEvent *>(event);
    const bool undoKey = key->matches(QKeySequence::Undo), redoKey = key->matches(QKeySequence::Redo);
    if (!undoKey && !redoKey) return false;
    QWidget *focus = QApplication::focusWidget();
    if (!owns(focus) && QApplication::activeWindow() != &dialog_) return false;
    // A text field that isn't a number's keeps its own typing undo.
    if (qobject_cast<QTextEdit *>(focus) || qobject_cast<QPlainTextEdit *>(focus)
        || (qobject_cast<QLineEdit *>(focus) && !qobject_cast<QAbstractSpinBox *>(focus->parentWidget()))) return false;
    if (watched != focus && !(focus == nullptr && watched == &dialog_)) return false;
    // The key is the panel's, not a field's own typing undo nor the (disabled) document's.
    event->accept();
    if (event->type() == QEvent::ShortcutOverride) return true;
    // A field being typed in gives up its typing first, so it shows the settings undone.
    for (QWidget *at = focus; at && at != &dialog_; at = at->parentWidget())
        if (auto *box = qobject_cast<QAbstractSpinBox *>(at)) { box->interpretText(); break; }
    if (undoKey) undo(); else redo();
    return true;
}

} // namespace compositor
