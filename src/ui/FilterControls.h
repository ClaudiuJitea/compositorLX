#pragma once

#include <QList>
#include <QSlider>
#include <QString>

#include <functional>

class QAbstractSpinBox;
class QCheckBox;
class QDialog;
class QDoubleSpinBox;
class QFormLayout;
class QSpinBox;

namespace compositor {
class EditorSession;
class ScrubLabel;

// The rows filters' and adjustments' panels are made of (mac FilterSheet.control): a label that scrubs, a slider and a field.

// A slider whose groove takes a click as a jump to that place.
class SnapSlider final : public QSlider {
public:
    using QSlider::QSlider;
    // mac CameraRawSliderView: a double-click on the knob restores the control's default.
    std::function<void()> onReset;
protected:
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
};

void decorateSlider(SnapSlider *slider, QDoubleSpinBox *field);
void decorateSlider(SnapSlider *slider, QSpinBox *field);

struct RememberedValue { QString key; QDoubleSpinBox *spin; };
void rememberFilter(EditorSession &session, QDialog &dialog, bool live, const QString &prefix, const QList<RememberedValue> &values);
void rememberToggle(EditorSession &session, QDialog &dialog, bool live, const QString &key, QCheckBox *box);

QWidget *sliderField(QDoubleSpinBox *field, bool logarithmic = false);
QWidget *sliderField(QSpinBox *field);
ScrubLabel *addScrubRow(QFormLayout *form, const QString &text, QDoubleSpinBox *field, bool logarithmic = false, bool includeSlider = true);
ScrubLabel *addScrubRow(QFormLayout *form, const QString &text, QSpinBox *field, bool includeSlider = true);

// Shift with Up and Down steps a number field by ten.
QObject *shiftStepFilter();
void stepsWithShift(QAbstractSpinBox *box);
double arrowStep(const QDoubleSpinBox *field);
} // namespace compositor
