// Settings (mac 1.9.3 CompositorSettingsView): General (Appearance, Allow MCP control and the AI apps to add Compositor
// to), Shortcuts, Filters and Updates, in one window opened from Edit › Settings… (Ctrl+,).

#include "ui/MainWindow.h"
#include "core/UpdateCheck.h"

#include "ui/CanvasWidget.h"
#include "ui/EditorIcons.h"
#include "ui/EditorStyle.h"
#include "ui/FilterMenuSettings.h"
#include "ui/KeyboardShortcutsDialog.h"
#include "ui/McpCompanion.h"
#include "ui/McpConnect.h"
#include "ui/SegmentedControl.h"
#include "ui/ShortcutManager.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QSettings>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

namespace compositor {

namespace {

QFrame *card(QWidget *parent)
{
    auto *frame = new QFrame(parent);
    frame->setObjectName(QStringLiteral("settingsCard"));
    frame->setStyleSheet(QStringLiteral("QFrame#settingsCard { background: rgba(%1, 0.05); border-radius: 12px; }")
                             .arg(theme::isDark(QApplication::palette()) ? QStringLiteral("255, 255, 255") : QStringLiteral("0, 0, 0")));
    auto *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    return frame;
}

QLabel *note(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    QFont font = label->font(); font.setPointSizeF(font.pointSizeF() * .85); label->setFont(font);
    label->setWordWrap(true);
    label->setForegroundRole(QPalette::PlaceholderText);
    return label;
}

QLabel *heading(const QString &text, QWidget *parent, double scale = 1.0)
{
    auto *label = new QLabel(text, parent);
    QFont font = label->font(); font.setBold(true); font.setPointSizeF(font.pointSizeF() * scale); label->setFont(font);
    return label;
}

QWidget *scrolled(QWidget *page)
{
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(page);
    return scroll;
}

// A filter's row in Settings › Filters: an eye, its name, dimmed while it's hidden (mac FilterVisibilityRow).
class FilterRow final : public QAbstractButton {
public:
    FilterRow(const QString &name, QWidget *parent) : QAbstractButton(parent)
    {
        setText(name);
        setObjectName(QStringLiteral("settingsFilter ") + name);
        setAccessibleName(tr("Show %1 in menus").arg(name));
        setCheckable(true);
        setMinimumHeight(30);
        setAttribute(Qt::WA_Hover);
    }
    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(text()) + 42, 30}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor ink = palette().color(QPalette::WindowText);
        if (underMouse() || hasFocus()) {
            QColor under = ink; under.setAlphaF(.07f);
            painter.setPen(Qt::NoPen); painter.setBrush(under);
            painter.drawRoundedRect(rect(), 6, 6);
        }
        painter.setOpacity(isChecked() ? 1 : .35);
        editorIcon(isChecked() ? 54 : 55).paint(&painter, QRect(7, (height() - 18) / 2, 18, 18));
        painter.setPen(ink);
        painter.drawText(rect().adjusted(34, 0, -7, 0), Qt::AlignVCenter | Qt::AlignLeft, text());
    }
};

// One AI app's row: its name (a green dot when connected), what Connect does or did, and its button.
struct ClientRow {
    QLabel *name = nullptr, *dot = nullptr, *note = nullptr;
    QPushButton *button = nullptr;
};

} // namespace

void MainWindow::showSettings(int initialPage)
{
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("settingsWindow"));
    dialog.setWindowTitle(tr("Settings"));
    dialog.resize(560, 580);
    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(0, 6, 0, 0);
    outer->setSpacing(0);

    // The pages, as one segmented control.
    auto *tabsRow = new QHBoxLayout; tabsRow->addStretch();
    auto *group = new SegmentedControl({tr("General"), tr("Shortcuts"), tr("Filters"), tr("Updates")}, &dialog);
    group->setObjectName(QStringLiteral("settingsPages"));
    tabsRow->addWidget(group);
    tabsRow->addStretch();
    outer->addLayout(tabsRow);
    auto *rule = new QFrame(&dialog); rule->setFrameShape(QFrame::HLine); rule->setFrameShadow(QFrame::Plain);
    outer->addSpacing(6); outer->addWidget(rule);
    auto *pages = new QStackedWidget(&dialog);
    outer->addWidget(pages, 1);

    // General.
    auto *general = new QWidget;
    auto *generalLayout = new QVBoxLayout(general);
    generalLayout->setContentsMargins(24, 24, 24, 24);
    generalLayout->setSpacing(16);
    generalLayout->addWidget(heading(tr("General"), general, 1.4));
    auto *appearanceCard = card(general);
    auto *appearanceRow = new QHBoxLayout;
    appearanceRow->addWidget(heading(tr("Appearance"), appearanceCard));
    appearanceRow->addStretch();
    // Dark, Light, Ubuntu or the desktop's own scheme, as View › Theme has them.
    const QVector<ThemeMode> themes = {ThemeMode::Dark, ThemeMode::Light, ThemeMode::Ubuntu, ThemeMode::System};
    auto *appearance = new SegmentedControl({tr("Dark"), tr("Light"), tr("Ubuntu"), tr("System")}, appearanceCard);
    appearance->setObjectName(QStringLiteral("settingsAppearance"));
    appearance->setCurrentIndex(int(themes.indexOf(currentThemeMode())));
    appearanceRow->addWidget(appearance);
    connect(appearance, &SegmentedControl::currentIndexChanged, this, [this, themes](int index) {
        if (index < 0 || index >= themes.size()) return;
        const ThemeMode mode = themes[index];
        setEditorThemeMode(mode);
        const QString names[] = {QStringLiteral("themeDark"), QStringLiteral("themeLight"), QStringLiteral("themeSystem"), QStringLiteral("themeUbuntu")};
        if (QAction *choice = findChild<QAction *>(names[int(mode)])) choice->setChecked(true);
        canvas()->update();
    });
    appearanceCard->layout()->addItem(appearanceRow);
    generalLayout->addWidget(appearanceCard);

    auto *mcpCard = card(general);
    auto *mcpLayout = static_cast<QVBoxLayout *>(mcpCard->layout());
    auto *allowRow = new QHBoxLayout;
    auto *allowText = new QVBoxLayout; allowText->setSpacing(3);
    allowText->addWidget(heading(tr("Allow MCP control"), mcpCard));
    allowText->addWidget(note(tr("Lets AI apps view and edit your open projects."), mcpCard));
    allowRow->addLayout(allowText, 1);
    auto *allow = new QCheckBox(mcpCard);
    allow->setObjectName(QStringLiteral("settingsAllowMcp"));
    allow->setAccessibleName(tr("Allow MCP control"));
    allow->setChecked(mcp::access() == mcp::Access::Allowed);
    allowRow->addWidget(allow, 0, Qt::AlignVCenter);
    mcpLayout->addLayout(allowRow);
    auto *divider = new QFrame(mcpCard); divider->setFrameShape(QFrame::HLine); divider->setFrameShadow(QFrame::Plain);
    mcpLayout->addWidget(divider);
    mcpLayout->addWidget(note(tr("Add Compositor to your AI app"), mcpCard));

    enum Client { ChatGPT, Claude, ClaudeCode };
    QVector<ClientRow> rows(3);
    auto *problem = new QLabel(mcpCard);
    problem->setObjectName(QStringLiteral("settingsMcpProblem"));
    problem->setStyleSheet(QStringLiteral("color: #e5534b;"));
    problem->setWordWrap(true);
    problem->hide();
    auto *off = note(tr("Turn on Allow MCP control to connect AI apps."), mcpCard);
    const auto copied = std::make_shared<bool>(false);
    std::function<void()> refresh;
    for (int i = 0; i < 3; ++i) {
        ClientRow &row = rows[i];
        auto *line = new QHBoxLayout;
        auto *text = new QVBoxLayout; text->setSpacing(2);
        auto *title = new QHBoxLayout; title->setSpacing(5);
        row.name = new QLabel(i == ChatGPT ? tr("ChatGPT") : i == Claude ? tr("Claude") : tr("Claude Code"), mcpCard);
        row.dot = new QLabel(mcpCard);
        row.dot->setFixedSize(6, 6);
        row.dot->setStyleSheet(QStringLiteral("background: #3fb950; border-radius: 3px;"));
        row.dot->setAccessibleName(tr("Connected"));
        title->addWidget(row.name); title->addWidget(row.dot, 0, Qt::AlignVCenter); title->addStretch();
        text->addLayout(title);
        row.note = note(QString(), mcpCard);
        text->addWidget(row.note);
        line->addLayout(text, 1);
        row.button = new QPushButton(mcpCard);
        row.button->setObjectName(QStringLiteral("settingsMcpClient%1").arg(i));
        line->addWidget(row.button, 0, Qt::AlignVCenter);
        mcpLayout->addLayout(line);
    }
    mcpLayout->addWidget(off);
    mcpLayout->addWidget(problem);
    refresh = [rows, allow, off, copied] {
        const bool allowed = allow->isChecked();
        const bool codex = mcp::connect::codexInstalled(), codexOn = mcp::connect::codexConnected();
        const bool claude = mcp::connect::claudeInstalled(), claudeOn = mcp::connect::claudeConnected();
        // With MCP control off no AI app can use Compositor: the rows are dimmed and show no connection, though what's
        // connected is kept for when it's on again.
        rows[ChatGPT].dot->setVisible(allowed && codexOn);
        rows[Claude].dot->setVisible(allowed && claudeOn);
        rows[ClaudeCode].dot->hide();
        rows[ChatGPT].note->setText(!allowed || (codex && !codexOn) ? tr("Adds Compositor to ChatGPT's Codex.")
                                    : !codex ? tr("Codex isn't set up for this account.") : tr("Connected. Restart Codex, then ask it in a new chat."));
        rows[Claude].note->setText(!allowed || (claude && !claudeOn) ? tr("Adds Compositor to Claude's settings.")
                                   : !claude ? tr("Claude isn't set up for this account.") : tr("Connected. Restart Claude, then ask it in a new chat."));
        rows[ClaudeCode].note->setText(tr("Paste into a terminal."));
        rows[ChatGPT].button->setText(codexOn ? tr("Disconnect") : tr("Connect"));
        rows[ChatGPT].button->setEnabled(allowed && codex);
        rows[Claude].button->setText(claudeOn ? tr("Disconnect") : tr("Connect"));
        rows[Claude].button->setEnabled(allowed && claude);
        rows[ClaudeCode].button->setText(*copied ? tr("Copied") : tr("Copy Setup"));
        rows[ClaudeCode].button->setToolTip(mcp::connect::claudeCodeSetup());
        rows[ClaudeCode].button->setEnabled(allowed);
        for (const ClientRow &row : rows) { row.name->setEnabled(allowed); row.note->setEnabled(allowed); }
        off->setVisible(!allowed);
    };
    const auto report = [problem, refresh](const QString &error) {
        problem->setText(error);
        problem->setVisible(!error.isEmpty());
        refresh();
    };
    connect(rows[ChatGPT].button, &QPushButton::clicked, &dialog, [report] {
        report(mcp::connect::codexConnected() ? mcp::connect::disconnectCodex() : mcp::connect::connectCodex());
    });
    connect(rows[Claude].button, &QPushButton::clicked, &dialog, [report] {
        report(mcp::connect::claudeConnected() ? mcp::connect::disconnectClaude() : mcp::connect::connectClaude());
    });
    connect(rows[ClaudeCode].button, &QPushButton::clicked, &dialog, [refresh, copied, &dialog] {
        QApplication::clipboard()->setText(mcp::connect::claudeCodeSetup());
        *copied = true; refresh();
        QTimer::singleShot(1500, &dialog, [refresh, copied] { *copied = false; refresh(); });
    });
    connect(allow, &QCheckBox::toggled, &dialog, [refresh](bool on) {
        mcp::setAccess(on ? mcp::Access::Allowed : mcp::Access::Denied);
        refresh();
    });
    refresh();
    generalLayout->addWidget(mcpCard);
    generalLayout->addStretch();
    pages->addWidget(scrolled(general));

    // Shortcuts: the Keyboard Shortcuts editor, in the window.
    auto *shortcuts = new KeyboardShortcutsDialog;
    shortcuts->setWindowFlags(Qt::Widget);
    // Its Save and Cancel finish with Settings, as they finished the Keyboard Shortcuts window.
    connect(shortcuts, &QDialog::finished, &dialog, &QDialog::accept);
    auto *shortcutsPage = new QWidget;
    auto *shortcutsLayout = new QVBoxLayout(shortcutsPage);
    shortcutsLayout->setContentsMargins(0, 0, 0, 0);
    shortcutsLayout->setSpacing(0);
    auto *shortcutsTitle = heading(tr("Shortcuts"), shortcutsPage, 1.4);
    shortcutsTitle->setContentsMargins(24, 24, 24, 0);
    shortcutsLayout->addWidget(shortcutsTitle);
    shortcutsLayout->addWidget(shortcuts, 1);
    pages->addWidget(shortcutsPage);

    // Filters: which of them the menus list (mac FilterSettingsPage).
    auto *filters = new QWidget;
    auto *filtersLayout = new QVBoxLayout(filters);
    filtersLayout->setContentsMargins(24, 24, 24, 24);
    filtersLayout->setSpacing(11);
    auto *filtersTitle = new QHBoxLayout;
    filtersTitle->addWidget(heading(tr("Filters"), filters, 1.4));
    filtersTitle->addStretch();
    auto *showAll = new QPushButton(tr("Show All"), filters);
    showAll->setObjectName(QStringLiteral("settingsShowAllFilters"));
    filtersTitle->addWidget(showAll);
    filtersLayout->addLayout(filtersTitle);
    const QKeySequence find = ShortcutManager::instance().shortcut(QStringLiteral("Search Commands"));
    filtersLayout->addWidget(note(find.isEmpty() ? tr("Hidden filters are still available in Search Commands.")
                                                 : tr("Hidden filters are still available in Search Commands (%1).").arg(find.toString(QKeySequence::NativeText)), filters));
    auto *columns = new QHBoxLayout;
    columns->setSpacing(14);
    QVector<QPair<QString, FilterRow *>> filterRows;
    const auto column = [&](const QString &title, const QStringList &names) {
        auto *box = card(filters);
        auto *list = static_cast<QVBoxLayout *>(box->layout());
        list->setContentsMargins(8, 15, 8, 10);
        list->setSpacing(0);
        auto *head = heading(title, box);
        head->setContentsMargins(7, 0, 7, 0);
        list->addWidget(head);
        auto *under = new QFrame(box); under->setFrameShape(QFrame::HLine); under->setFrameShadow(QFrame::Plain);
        list->addSpacing(11); list->addWidget(under); list->addSpacing(6);
        for (const QString &name : names) {
            auto *row = new FilterRow(name, box);
            list->addWidget(row);
            filterRows.append({name, row});
        }
        list->addStretch();
        columns->addWidget(box, 1);
    };
    column(tr("Filter & Adjustment Layer"), FilterMenuSettings::layerFilters());
    column(tr("Filter Only"), FilterMenuSettings::otherFilters());
    filtersLayout->addSpacing(6);
    filtersLayout->addLayout(columns);
    filtersLayout->addStretch();
    const auto showHidden = [filterRows, showAll] {
        const QSet<QString> hidden = FilterMenuSettings::hidden();
        for (const auto &[name, row] : filterRows) row->setChecked(!hidden.contains(name));
        showAll->setEnabled(!hidden.isEmpty());
    };
    showHidden();
    const auto changeFilters = [this, showHidden] {
        showHidden();
        for (QWidget *top : QApplication::topLevelWidgets()) if (auto *window = dynamic_cast<MainWindow *>(top)) window->applyFilterMenus();
    };
    for (const auto &[name, row] : filterRows)
        connect(row, &QAbstractButton::clicked, &dialog, [name, changeFilters](bool on) { FilterMenuSettings::setVisible(on, name); changeFilters(); });
    connect(showAll, &QPushButton::clicked, &dialog, [changeFilters] { FilterMenuSettings::showAll(); changeFilters(); });
    pages->addWidget(scrolled(filters));

    // Updates.
    auto *updates = new QWidget;
    auto *updatesLayout = new QVBoxLayout(updates);
    updatesLayout->setContentsMargins(24, 24, 24, 24);
    updatesLayout->setSpacing(16);
    updatesLayout->addWidget(heading(tr("Updates"), updates, 1.4));
    auto *updateCard = card(updates);
    updateCard->layout()->addWidget(heading(tr("Software Update"), updateCard));
    auto *installed = new QLabel(tr("Installed version  %1").arg(QCoreApplication::applicationVersion()), updateCard);
    installed->setObjectName(QStringLiteral("settingsInstalledVersion"));
    updateCard->layout()->addWidget(installed);
    // Last checked, and whether LX checks by itself (mac CompositorSettingsView's Updates: Sparkle's
    // lastUpdateCheckDate and automaticallyChecksForUpdates).
    auto *lastChecked = new QLabel(updateCard);
    lastChecked->setObjectName(QStringLiteral("settingsLastChecked"));
    const auto showLastChecked = [lastChecked] {
        const QDateTime when = QSettings().value(QLatin1String(UpdateCheck::lastCheckedKey)).toDateTime();
        lastChecked->setText(tr("Last checked  %1").arg(when.isValid() ? QLocale().toString(when.toLocalTime(), QLocale::ShortFormat) : tr("Never")));
    };
    showLastChecked();
    updateCard->layout()->addWidget(lastChecked);
    updateChecked_ = showLastChecked;
    auto *line = new QFrame(updateCard); line->setFrameShape(QFrame::HLine); line->setFrameShadow(QFrame::Plain);
    updateCard->layout()->addWidget(line);
    auto *automatic = new QCheckBox(tr("Check for updates automatically"), updateCard);
    automatic->setObjectName(QStringLiteral("settingsAutomaticUpdates"));
    automatic->setChecked(QSettings().value(QLatin1String(UpdateCheck::automaticKey), true).toBool());
    connect(automatic, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue(QLatin1String(UpdateCheck::automaticKey), on); });
    updateCard->layout()->addWidget(automatic);
    auto *check = new QPushButton(tr("Check for Updates…"), updateCard);
    check->setObjectName(QStringLiteral("settingsCheckForUpdates"));
    connect(check, &QPushButton::clicked, this, &MainWindow::checkForUpdates);
    updateCard->layout()->addWidget(check);
    updatesLayout->addWidget(updateCard);
    auto *notesCard = card(updates);
    notesCard->layout()->addWidget(heading(tr("Release Notes"), notesCard));
    notesCard->layout()->addWidget(note(tr("Read what changed in each version on GitHub."), notesCard));
    auto *releases = new QPushButton(tr("View GitHub Releases"), notesCard);
    connect(releases, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/ClaudiuJitea/compositorLX/releases"))); });
    notesCard->layout()->addWidget(releases);
    updatesLayout->addWidget(notesCard);
    updatesLayout->addStretch();
    pages->addWidget(scrolled(updates));

    connect(group, &SegmentedControl::currentIndexChanged, pages, &QStackedWidget::setCurrentIndex);
    const int start = std::clamp(initialPage, 0, 3);
    group->setCurrentIndex(start);
    pages->setCurrentIndex(start);
    dialog.exec();
    updateChecked_ = {};
}

} // namespace compositor
