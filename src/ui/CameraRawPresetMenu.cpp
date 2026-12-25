#include "ui/CameraRawPresetMenu.h"

#include "ui/EditorIcons.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace compositor {
namespace {
constexpr int rowHeight = 28;

// A row that shows its buttons only while it's pointed at, or one of them has the keyboard.
class PresetRow final : public QWidget {
public:
    using QWidget::QWidget;
    QVector<QWidget *> shownWhenPointedAt;
    void showButtons(bool on) { for (QWidget *each : shownWhenPointedAt) each->setVisible(on); setProperty("pointedAt", on); update(); }

protected:
    void enterEvent(QEnterEvent *) override { showButtons(true); }
    void leaveEvent(QEvent *) override { showButtons(false); }
    void paintEvent(QPaintEvent *) override
    {
        if (!property("pointedAt").toBool()) return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor under = palette().color(QPalette::WindowText);
        under.setAlphaF(.1f);
        painter.setPen(Qt::NoPen);
        painter.setBrush(under);
        painter.drawRoundedRect(rect(), 5, 5);
    }
};

// Escape puts a name being typed back, and leaves the list open.
class NameField final : public QLineEdit {
public:
    using QLineEdit::QLineEdit;
    std::function<void()> onEscape = [] {};

protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape) { onEscape(); return; }
        QLineEdit::keyPressEvent(event);
    }
};
} // namespace

CameraRawPresetMenu::CameraRawPresetMenu(CameraRawPresetStore &store, std::function<CameraRawSettings()> settings,
                                         std::function<void(const CameraRawSettings &)> apply, QWidget *parent)
    : QPushButton(parent), store_(store), settings_(std::move(settings)), apply_(std::move(apply))
{
    setObjectName(QStringLiteral("cameraRawPresets"));
    setIcon(editorIcon(58));
    setAutoDefault(false);
    setFlat(true);
    setToolTip(tr("Save these settings under a name, or apply a saved look"));
    setAccessibleName(tr("Presets"));
    connect(this, &QPushButton::clicked, this, &CameraRawPresetMenu::openList);
    refresh();
}

QString CameraRawPresetMenu::current() const
{
    const CameraRawPreset *preset = store_.matching(settings_(), picked_);
    return preset ? preset->name : QString();
}

void CameraRawPresetMenu::refresh()
{
    const QString name = current();
    // A long name is cut, so it can't widen the panel.
    const QString title = name.isEmpty() ? tr("Presets") : name.size() > 32 ? name.left(31).trimmed() + QStringLiteral("…") : name;
    setText(QString(title).replace(QLatin1Char('&'), QStringLiteral("&&")) + QStringLiteral("  ▾"));
    setAccessibleDescription(name.isEmpty() ? tr("None") : name);
    if (list_ && !list_->property("name").isNull() && list_->property("name").toString() != name && renaming_.isEmpty()) rebuild();
}

void CameraRawPresetMenu::openList()
{
    if (list_) { list_->close(); return; }
    renaming_.clear(); deleting_.clear(); failure_.clear();
    store_.reload();
    list_ = new QFrame(this, Qt::Popup);
    list_->setObjectName(QStringLiteral("cameraRawPresetList"));
    list_->setAttribute(Qt::WA_DeleteOnClose);
    list_->setFixedWidth(250);
    // Clicking away keeps a name as typed, if it can be used.
    connect(list_, &QObject::destroyed, this, [this] { refresh(); });
    auto *column = new QVBoxLayout(list_);
    column->setContentsMargins(6, 6, 6, 6);
    column->setSpacing(0);
    auto *rows = new QWidget(list_);
    rows->setObjectName(QStringLiteral("cameraRawPresetRows"));
    new QVBoxLayout(rows);
    rows->layout()->setContentsMargins(0, 0, 0, 0);
    rows->layout()->setSpacing(0);
    auto *scroll = new QScrollArea(list_);
    scroll->setObjectName(QStringLiteral("cameraRawPresetScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidgetResizable(true);
    scroll->setWidget(rows);
    column->addWidget(scroll);
    auto *failure = new QLabel(list_);
    failure->setObjectName(QStringLiteral("cameraRawPresetError"));
    failure->setWordWrap(true);
    failure->setStyleSheet(QStringLiteral("color: #e5484d; padding: 4px 8px;"));
    column->addWidget(failure);
    auto *divider = new QFrame(list_);
    divider->setFrameShape(QFrame::HLine);
    divider->setFrameShadow(QFrame::Plain);
    column->addSpacing(5);
    column->addWidget(divider);
    column->addSpacing(5);
    auto *naming = new QHBoxLayout;
    naming->setContentsMargins(4, 0, 4, 2);
    naming->setSpacing(6);
    auto *name = new QLineEdit(list_);
    name->setObjectName(QStringLiteral("cameraRawPresetName"));
    name->setPlaceholderText(tr("New preset name"));
    auto *saveButton = new QPushButton(tr("Save"), list_);
    saveButton->setObjectName(QStringLiteral("cameraRawPresetSave"));
    saveButton->setToolTip(tr("Save these settings as a preset"));
    saveButton->setAutoDefault(false);
    saveButton->setEnabled(false);
    naming->addWidget(name, 1);
    naming->addWidget(saveButton);
    column->addLayout(naming);
    connect(name, &QLineEdit::textChanged, list_, [this, saveButton, failure](const QString &text) {
        saveButton->setEnabled(!CameraRawPresetStore::validName(text).isEmpty());
        failure_.clear();
        failure->hide();
    });
    connect(name, &QLineEdit::returnPressed, this, &CameraRawPresetMenu::save);
    connect(saveButton, &QPushButton::clicked, this, &CameraRawPresetMenu::save);
    rebuild();
    list_->move(mapToGlobal(QPoint(0, height() + 4)));
    list_->show();
    // Most openings are to pick a look, not to type.
    list_->setFocus();
}

void CameraRawPresetMenu::rebuild()
{
    if (!list_) return;
    const QString used = current();
    list_->setProperty("name", used.isNull() ? QStringLiteral("") : used);
    auto *scroll = list_->findChild<QScrollArea *>(QStringLiteral("cameraRawPresetScroll"));
    const int at = scroll->verticalScrollBar()->value();
    auto *rows = scroll->widget();
    while (QLayoutItem *item = rows->layout()->takeAt(0)) { if (item->widget()) { item->widget()->hide(); item->widget()->deleteLater(); } delete item; }
    // What a row does may replace the row itself: it's done once its own click is over.
    const auto later = [this](auto action) { return [this, action] { QTimer::singleShot(0, this, action); }; };
    const auto button = [&](const QString &text, QWidget *parent, const QString &object) {
        auto *made = new QToolButton(parent);
        made->setText(text);
        made->setObjectName(object);
        made->setAutoRaise(true);
        return made;
    };
    for (const CameraRawPreset &preset : store_.presets()) {
        const QString name = preset.name;
        auto *row = new PresetRow(rows);
        row->setFixedHeight(rowHeight);
        auto *line = new QHBoxLayout(row);
        line->setContentsMargins(6, 0, 6, 0);
        line->setSpacing(6);
        if (renaming_ == name) {
            auto *field = new NameField(name, row);
            field->setObjectName(QStringLiteral("cameraRawPresetRename"));
            line->addWidget(field);
            field->onEscape = [later, this] { later([this] { renaming_.clear(); failure_.clear(); rebuild(); })(); };
            connect(field, &QLineEdit::returnPressed, this, later([this] { finishRenaming(); }));
            connect(list_, &QObject::destroyed, field, [] {});
            field->selectAll();
            QTimer::singleShot(0, field, qOverload<>(&QWidget::setFocus));
        } else if (deleting_ == name) {
            auto *question = new QLabel(row);
            question->setText(question->fontMetrics().elidedText(tr("Delete “%1”?").arg(name), Qt::ElideMiddle, 120));
            line->addWidget(question, 1);
            auto *cancel = button(tr("Cancel"), row, QStringLiteral("cameraRawPresetKeep"));
            auto *remove = button(tr("Delete"), row, QStringLiteral("cameraRawPresetDelete"));
            remove->setStyleSheet(QStringLiteral("color: #e5484d;"));
            line->addWidget(cancel);
            line->addWidget(remove);
            connect(cancel, &QToolButton::clicked, this, later([this] { deleting_.clear(); rebuild(); }));
            connect(remove, &QToolButton::clicked, this, later([this, name] { deleting_.clear(); failure_ = store_.remove(name); rebuild(); refresh(); }));
        } else {
            auto *check = new QLabel(name == used ? QStringLiteral("✓") : QString(), row);
            check->setFixedWidth(14);
            line->addWidget(check);
            auto *choose = new QPushButton(row);
            choose->setObjectName(QStringLiteral("cameraRawPreset ") + name);
            choose->setFlat(true);
            choose->setAutoDefault(false);
            choose->setStyleSheet(QStringLiteral("QPushButton { text-align: left; border: none; background: transparent; padding: 0; }"));
            choose->setText(choose->fontMetrics().elidedText(name, Qt::ElideRight, 150).replace(QLatin1Char('&'), QStringLiteral("&&")));
            choose->setAccessibleName(name);
            choose->setCheckable(false);
            line->addWidget(choose, 1);
            connect(choose, &QPushButton::clicked, this, later([this, name] {
                if (!finishRenaming()) return;
                const CameraRawPreset *chosen = store_.preset(name);
                if (!chosen) return;
                deleting_.clear();
                picked_ = chosen->name;
                apply_(CameraRawSettings(chosen->settings));
                rebuild();
                refresh();
            }));
            for (const auto &[glyph, tip, object, rename] : {std::tuple{59, tr("Rename"), QStringLiteral("cameraRawPresetRenames "), true},
                                                             std::tuple{22, tr("Delete"), QStringLiteral("cameraRawPresetDeletes "), false}}) {
                auto *act = button({}, row, object + name);
                act->setIcon(editorIcon(glyph));
                act->setFixedSize(20, 20);
                act->setToolTip(tip);
                act->setAccessibleName(QStringLiteral("%1 %2").arg(tip, name));
                QSizePolicy keeps = act->sizePolicy();
                keeps.setRetainSizeWhenHidden(true);
                act->setSizePolicy(keeps);
                act->hide();
                row->shownWhenPointedAt.append(act);
                line->addWidget(act);
                connect(act, &QToolButton::clicked, this, later([this, name, rename = rename] {
                    if (!finishRenaming()) return;
                    deleting_ = rename ? QString() : name;
                    renaming_ = rename ? name : QString();
                    rebuild();
                }));
            }
        }
        rows->layout()->addWidget(row);
    }
    if (store_.presets().isEmpty()) {
        auto *none = new QLabel(tr("No presets yet"), rows);
        none->setEnabled(false);
        none->setFixedHeight(rowHeight);
        none->setContentsMargins(8, 0, 8, 0);
        rows->layout()->addWidget(none);
    }
    scroll->setFixedHeight(std::clamp(int(store_.presets().size()), 1, 10) * rowHeight);
    auto *failure = list_->findChild<QLabel *>(QStringLiteral("cameraRawPresetError"));
    failure->setText(failure_);
    failure->setVisible(!failure_.isEmpty());
    list_->adjustSize();
    QTimer::singleShot(0, scroll, [scroll, at] { scroll->verticalScrollBar()->setValue(at); });
}

bool CameraRawPresetMenu::finishRenaming()
{
    if (renaming_.isEmpty()) { failure_.clear(); return true; }
    auto *field = list_ ? list_->findChild<QLineEdit *>(QStringLiteral("cameraRawPresetRename")) : nullptr;
    if (!field) { renaming_.clear(); return true; }
    const QString typed = field->text(), old = renaming_;
    if (failure_ = store_.rename(old, typed); !failure_.isEmpty()) {
        auto *failure = list_->findChild<QLabel *>(QStringLiteral("cameraRawPresetError"));
        failure->setText(failure_);
        failure->show();
        list_->adjustSize();
        field->setFocus();
        return false;
    }
    if (picked_ == old) picked_ = CameraRawPresetStore::validName(typed);
    renaming_.clear();
    rebuild();
    refresh();
    return true;
}

void CameraRawPresetMenu::save()
{
    auto *field = list_ ? list_->findChild<QLineEdit *>(QStringLiteral("cameraRawPresetName")) : nullptr;
    if (!field || CameraRawPresetStore::validName(field->text()).isEmpty() || !finishRenaming()) return;
    deleting_.clear();
    const QString name = CameraRawPresetStore::validName(field->text());
    if (failure_ = store_.save(settings_(), name); failure_.isEmpty()) {
        picked_ = name;
        field->clear();
        list_->setFocus();
    }
    rebuild();
    refresh();
    if (!failure_.isEmpty()) field->setFocus();
}

} // namespace compositor
