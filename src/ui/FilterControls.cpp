#include "ui/FilterControls.h"

#include "core/EditorSession.h"
#include "ui/NumericScrub.h"
#include "ui/SliderTracks.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionSlider>

#include <algorithm>
#include <cmath>

namespace compositor {

void SnapSlider::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (onReset && event->button() == Qt::LeftButton) {
        QStyleOptionSlider option; initStyleOption(&option);
        if (style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this).contains(event->position().toPoint())) { onReset(); event->accept(); return; }
    }
    QSlider::mouseDoubleClickEvent(event);
}

void SnapSlider::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && orientation() == Qt::Horizontal && isEnabled()) {
        QStyleOptionSlider option; initStyleOption(&option);
        const QRect handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        if (!handle.contains(event->position().toPoint())) {
            const QRect groove = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
            const int travel = std::max(1, groove.width() - handle.width());
            const int position = std::clamp(qRound(event->position().x() - groove.left() - handle.width() / 2.0), 0, travel);
            setValue(QStyle::sliderValueFromPosition(minimum(), maximum(), position, travel, option.upsideDown));
        }
    }
    QSlider::mousePressEvent(event);
}

// A named colored track (property "sliderTrack" on the field, e.g. "cyanRed", "spectrum:120") and the double-click reset
// value (property "resetValue", else 0 when the range has a zero, else the value the control starts with).
void decorateSlider(SnapSlider *slider, QDoubleSpinBox *field)
{
    const QVariant resetProperty = field->property("resetValue");
    const double reset = resetProperty.isValid() ? resetProperty.toDouble()
        : (field->minimum() <= 0 && field->maximum() >= 0 ? 0.0 : field->value());
    slider->onReset = [field, reset] { field->setValue(reset); };
    const QString track = field->property("sliderTrack").toString();
    const QString name = track.section(QLatin1Char(':'), 0, 0);
    const double degrees = track.section(QLatin1Char(':'), 1, 1).toDouble();
    if (name == QLatin1String("cyanRed")) SliderTrack::apply(slider, SliderTrack::cyanRed());
    else if (name == QLatin1String("magentaGreen")) SliderTrack::apply(slider, SliderTrack::magentaGreen());
    else if (name == QLatin1String("yellowBlue")) SliderTrack::apply(slider, SliderTrack::yellowBlue());
    else if (name == QLatin1String("chroma")) SliderTrack::apply(slider, SliderTrack::chroma());
    else if (name == QLatin1String("spectrum")) SliderTrack::apply(slider, SliderTrack::spectrum(degrees));
    else if (name == QLatin1String("saturation")) SliderTrack::apply(slider, SliderTrack::saturation(degrees));
    else if (name == QLatin1String("blackWhite")) SliderTrack::apply(slider, {Qt::black, Qt::white});
}

// mac FilterSettings: a filter's panel reopens with the values it was last committed with in this document.
void rememberFilter(EditorSession &session, QDialog &dialog, bool live, const QString &prefix, const QList<RememberedValue> &values)
{
    if (!live) for (const RememberedValue &value : values) {
        const QString key = prefix + QLatin1Char('.') + value.key;
        if (session.filterMemory.contains(key)) value.spin->setValue(session.filterMemory.value(key).toDouble());
    }
    QObject::connect(&dialog, &QDialog::accepted, &dialog, [&session, values, prefix] {
        for (const RememberedValue &value : values) session.filterMemory.insert(prefix + QLatin1Char('.') + value.key, value.spin->value());
    });
}

void rememberToggle(EditorSession &session, QDialog &dialog, bool live, const QString &key, QCheckBox *box)
{
    if (!live && session.filterMemory.contains(key)) box->setChecked(session.filterMemory.value(key).toBool());
    QObject::connect(&dialog, &QDialog::accepted, &dialog, [&session, key, box] { session.filterMemory.insert(key, box->isChecked()); });
}

QWidget *sliderField(QDoubleSpinBox *field, bool logarithmic)
{
    auto *container = new QWidget(field->parentWidget()); auto *layout = new QHBoxLayout(container); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(8);
    auto *slider = new SnapSlider(Qt::Horizontal, container); slider->setRange(0, 1000); slider->setMinimumWidth(180); field->setMinimumWidth(86); field->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    if (!field->objectName().isEmpty()) slider->setObjectName(field->objectName() + QStringLiteral("Slider"));
    const auto positionFor = [field, logarithmic](double value) {
        const double minimum = field->minimum(), maximum = field->maximum();
        if (logarithmic && minimum > 0) return qRound((std::log(value) - std::log(minimum)) / (std::log(maximum) - std::log(minimum)) * 1000);
        return qRound((value - minimum) / (maximum - minimum) * 1000);
    };
    const auto valueFor = [field, logarithmic](int position) {
        const double fraction = position / 1000.0, minimum = field->minimum(), maximum = field->maximum();
        return logarithmic && minimum > 0 ? std::exp(std::log(minimum) + fraction * (std::log(maximum) - std::log(minimum))) : minimum + fraction * (maximum - minimum);
    };
    slider->setValue(positionFor(field->value()));
    decorateSlider(slider, field);
    QObject::connect(slider, &QSlider::valueChanged, field, [field, valueFor](int position) { field->setValue(valueFor(position)); });
    QObject::connect(field, qOverload<double>(&QDoubleSpinBox::valueChanged), slider, [slider, positionFor](double value) { const QSignalBlocker blocker(slider); slider->setValue(positionFor(value)); });
    layout->addWidget(slider, 1); layout->addWidget(field); return container;
}

void decorateSlider(SnapSlider *slider, QSpinBox *field)
{
    const QVariant resetProperty = field->property("resetValue");
    const int reset = resetProperty.isValid() ? resetProperty.toInt() : (field->minimum() <= 0 && field->maximum() >= 0 ? 0 : field->value());
    slider->onReset = [field, reset] { field->setValue(reset); };
}

QWidget *sliderField(QSpinBox *field)
{
    auto *container = new QWidget(field->parentWidget()); auto *layout = new QHBoxLayout(container); layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(8);
    auto *slider = new SnapSlider(Qt::Horizontal, container); slider->setRange(0, 1000); slider->setMinimumWidth(180); field->setMinimumWidth(76); field->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    if (!field->objectName().isEmpty()) slider->setObjectName(field->objectName() + QStringLiteral("Slider"));
    const auto positionFor = [field](int value) { return qRound((value - field->minimum()) / double(field->maximum() - field->minimum()) * 1000); };
    slider->setValue(positionFor(field->value()));
    decorateSlider(slider, field);
    QObject::connect(slider, &QSlider::valueChanged, field, [field](int position) { field->setValue(qRound(field->minimum() + position / 1000.0 * (field->maximum() - field->minimum()))); });
    QObject::connect(field, &QSpinBox::valueChanged, slider, [slider, positionFor](int value) { const QSignalBlocker blocker(slider); slider->setValue(positionFor(value)); });
    layout->addWidget(slider, 1); layout->addWidget(field); return container;
}

// Up and Down step a panel's number field by its last digit, Shift for ten, within the slider's range (mac f7ae463).
// Qt steps with the arrows already; it takes Ctrl for ten, the Mac Shift.
class ShiftStepFilter final : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() != QEvent::KeyPress) return false;
        auto *key = static_cast<QKeyEvent *>(event);
        auto *box = qobject_cast<QAbstractSpinBox *>(watched);
        // Installed on the application, it sees the key on the box's own line edit first.
        if (!box && watched && qobject_cast<QLineEdit *>(watched)) box = qobject_cast<QAbstractSpinBox *>(watched->parent());
        if (!box || key->modifiers() != Qt::ShiftModifier || (key->key() != Qt::Key_Up && key->key() != Qt::Key_Down)) return false;
        box->stepBy(key->key() == Qt::Key_Up ? 10 : -10);
        return true;
    }
};
QObject *shiftStepFilter()
{
    static ShiftStepFilter *filter = new ShiftStepFilter(qApp);
    return filter;
}
void stepsWithShift(QAbstractSpinBox *box)
{
    box->installEventFilter(shiftStepFilter());
}

// What Up and Down add in a field over a range: 1, unless that would cross a narrow range in a few presses (Gamma, an
// offset), then a tenth or a hundredth (mac 675efd1 ArrowStep), and never finer than the field shows.
double arrowStep(const QDoubleSpinBox *field)
{
    const double span = field->maximum() - field->minimum();
    const double step = span >= 10 ? 1 : span > 1 ? .1 : .01;
    return std::max(step, field->decimals() > 0 ? std::pow(10.0, -field->decimals()) : 1.0);
}

ScrubLabel *addScrubRow(QFormLayout *form, const QString &text, QDoubleSpinBox *field, bool logarithmic, bool includeSlider)
{
    stepsWithShift(field);
    const double sens = field->decimals() > 0 ? std::pow(10.0, -field->decimals()) : 1.0;
    const double stepVal = sens;
    // Up and Down step it by 1, or less where the range is narrow, Shift by ten of those (mac 675efd1); a drag on the
    // label still moves it by its last digit.
    field->setSingleStep(arrowStep(field));
    auto *label = new ScrubLabel(text, field, sens, stepVal, form->parentWidget());
    if (!field->objectName().isEmpty()) {
        label->setObjectName(field->objectName() + QStringLiteral("Label"));
    }
    if (includeSlider) {
        form->addRow(label, sliderField(field, logarithmic));
    } else {
        form->addRow(label, field);
    }
    return label;
}

ScrubLabel *addScrubRow(QFormLayout *form, const QString &text, QSpinBox *field, bool includeSlider)
{
    stepsWithShift(field);
    auto *label = new ScrubLabel(text, field, 1.0, 1.0, form->parentWidget());
    if (!field->objectName().isEmpty()) {
        label->setObjectName(field->objectName() + QStringLiteral("Label"));
    }
    if (includeSlider) {
        form->addRow(label, sliderField(field));
    } else {
        form->addRow(label, field);
    }
    return label;
}

} // namespace compositor
