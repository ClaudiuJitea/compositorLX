#pragma once

#include <QObject>
#include <QPointer>
#include <QVariant>
#include <QVector>

#include <optional>

class QDialog;
class QWidget;

namespace compositor {

// A filter's panel has its own undo (mac d220042, d98a747): Ctrl+Z and Ctrl+Shift+Z step its settings back and on
// again, a drag or a typed value at a time, apart from the document's history, which waits until the panel closes.
// The settings are the panel's fields (spin boxes, sliders, check boxes, menus); each change made while one press of
// the mouse is held joins the one before it, so a dragged slider is one step. Putting settings back sets the fields,
// whose own handlers redraw the preview.
class PanelUndo final : public QObject {
    Q_OBJECT
public:
    // Attaches to `dialog` (and is deleted with it). Its "Preview" box (object name filterPreview) is not a setting.
    static PanelUndo *attach(QDialog &dialog);

    [[nodiscard]] bool canUndo() const { return !past_.isEmpty(); }
    [[nodiscard]] bool canRedo() const { return !future_.isEmpty(); }
    void undo();
    void redo();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    explicit PanelUndo(QDialog &dialog);
    using Snapshot = QVector<QVariant>;
    [[nodiscard]] Snapshot capture() const;
    void restore(const Snapshot &snapshot);
    void changed();
    void settle();
    [[nodiscard]] bool owns(QWidget *widget) const;

    QDialog &dialog_;
    QVector<QPointer<QWidget>> fields_;
    Snapshot current_;
    QVector<Snapshot> past_, future_;
    std::optional<int> changePress_;
    bool restoring_ = false;
    bool pending_ = false;
};

} // namespace compositor
