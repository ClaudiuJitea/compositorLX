#pragma once

#include "core/ToolDefaults.h"
#include "ui/SliderJumpStyle.h"

#include <QApplication>
#include <QColor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QAbstractButton>
#include <QStyle>
#include <QFontMetrics>
#include <QEvent>
#include <QFont>
#include <QHash>
#include <QPalette>
#include <QRegularExpression>
#include <QSettings>
#include <QString>
#include <QStyleHints>

#include <optional>

namespace compositor {

// How the editor looks. Dark is the editor's own neutral dark (the default, as image editors are, so colors are judged
// against a quiet surround); Light is its light counterpart; System takes the desktop's palette (Breeze, Adwaita, a high-
// contrast scheme...) and follows it as it changes. Ubuntu is a dark scheme in the look of Ubuntu's own apps: Yaru's
// grays, rounded popover menus with a gray hover, and orange pill-shaped suggested buttons. All build the same stylesheet
// from palette roles; Ubuntu adds its shapes on top (ubuntuStyleSheet).
enum class ThemeMode { Dark, Light, System, Ubuntu };

inline QString themeModeKey(ThemeMode mode)
{
    return mode == ThemeMode::Light ? QStringLiteral("light") : mode == ThemeMode::System ? QStringLiteral("system")
        : mode == ThemeMode::Ubuntu ? QStringLiteral("ubuntu") : QStringLiteral("dark");
}

inline ThemeMode themeModeFromKey(const QString &key)
{
    return key == QLatin1String("light") ? ThemeMode::Light : key == QLatin1String("system") ? ThemeMode::System
        : key == QLatin1String("ubuntu") ? ThemeMode::Ubuntu : ThemeMode::Dark;
}

inline ThemeMode savedThemeMode()
{
    if (!ToolDefaults::enabled()) return ThemeMode::Dark;
    return themeModeFromKey(QSettings().value(QStringLiteral("ui/theme"), QStringLiteral("dark")).toString());
}

namespace theme {

inline QColor mix(const QColor &a, const QColor &b, double t)
{
    const QColor x = a.toRgb(), y = b.toRgb();
    return QColor::fromRgbF(float(x.redF() + (y.redF() - x.redF()) * t), float(x.greenF() + (y.greenF() - x.greenF()) * t),
                            float(x.blueF() + (y.blueF() - x.blueF()) * t), float(x.alphaF() + (y.alphaF() - x.alphaF()) * t));
}

inline bool isDark(const QPalette &palette) { return palette.color(QPalette::Window).lightnessF() < 0.5; }

// Colors for the painted widgets that the stylesheet cannot reach: the canvas rulers, the graph wells of Levels,
// Curves and Camera Raw, and the checkerboard behind layer thumbnails. The dark values are the original ones.
struct PaintedColors {
    QColor ruler, rulerTick, rulerLabel, rulerHairline, rulerCornerMark;
    QColor graph, graphGrid, graphLine, graphLuminance, graphDots;
    QColor checkerDark, checkerLight;
};
inline PaintedColors paintedColors(const QPalette &palette)
{
    if (isDark(palette))
        return {QColor(51, 51, 51), QColor(158, 158, 158), QColor(199, 199, 199), QColor(20, 20, 20), QColor(255, 255, 255, 71),
                QColor(18, 19, 22), QColor(255, 255, 255, 30), Qt::white, QColor(180, 184, 190), Qt::white,
                QColor(56, 56, 56), QColor(82, 82, 82)};
    const QColor W = palette.color(QPalette::Window), T = palette.color(QPalette::WindowText);
    // Light (mac 89b1fad, 2a01d05): graphs on a faint gray (black at 6% over the panel) with dark marks, Levels' luminance
    // histogram a 40% gray, and the transparency checkerboard 85% and 92% white.
    const QColor graph = mix(W, Qt::black, .06);
    return {mix(W, T, .05), mix(W, T, .45), mix(W, T, .7), mix(W, T, .2), mix(W, T, .3),
            graph, QColor(0, 0, 0, 26), QColor(38, 38, 38), QColor(102, 102, 102), QColor(20, 20, 24),
            QColor(235, 235, 235), QColor(217, 217, 217)};
}

// The selection color the desktop asks for (KDE's and GNOME's accent), else the palette's highlight.
inline QColor accentOf(const QPalette &palette)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    return palette.color(QPalette::Accent);
#else
    return palette.color(QPalette::Highlight);
#endif
}

// The accent the desktop had when the app started, which the Dark and Light schemes use too.
inline QColor &systemAccent() { static QColor value; return value; }

inline QPalette darkPalette(const QColor &accent)
{
    QPalette p;
    const QColor window(31, 31, 31), text(232, 232, 232), disabled(105, 105, 105);
    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, QColor(34, 34, 34));
    p.setColor(QPalette::AlternateBase, QColor(42, 42, 42));
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, QColor(51, 51, 53));
    p.setColor(QPalette::ButtonText, QColor(234, 234, 234));
    p.setColor(QPalette::BrightText, Qt::white);
    p.setColor(QPalette::Light, QColor(72, 72, 75));
    p.setColor(QPalette::Midlight, QColor(60, 60, 63));
    p.setColor(QPalette::Mid, QColor(44, 44, 46));
    p.setColor(QPalette::Dark, QColor(22, 22, 23));
    p.setColor(QPalette::Shadow, Qt::black);
    p.setColor(QPalette::Highlight, accent);
    p.setColor(QPalette::HighlightedText, Qt::white);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    p.setColor(QPalette::Accent, accent);
#endif
    p.setColor(QPalette::Link, mix(accent, Qt::white, .35));
    p.setColor(QPalette::ToolTipBase, QColor(48, 48, 51));
    p.setColor(QPalette::ToolTipText, QColor(237, 237, 237));
    p.setColor(QPalette::PlaceholderText, QColor(130, 132, 137));
    for (const auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText}) p.setColor(QPalette::Disabled, role, disabled);
    return p;
}

// Ubuntu's dark look (Yaru): a 44 gray window, 62 gray popovers, 65 gray buttons and its orange.
inline QColor ubuntuOrange() { return QColor(203, 67, 20); }
inline QPalette ubuntuPalette()
{
    QPalette p = darkPalette(ubuntuOrange());
    const QColor window(44, 44, 44), text(229, 229, 229);
    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, QColor(36, 36, 36));
    p.setColor(QPalette::AlternateBase, QColor(50, 50, 50));
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, QColor(65, 65, 65));
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::Light, QColor(85, 85, 85));
    p.setColor(QPalette::Midlight, QColor(72, 72, 72));
    p.setColor(QPalette::Mid, QColor(56, 56, 56));
    p.setColor(QPalette::Dark, QColor(30, 30, 30));
    p.setColor(QPalette::ToolTipBase, QColor(62, 62, 62));
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::Link, QColor(242, 130, 90));
    p.setColor(QPalette::PlaceholderText, QColor(151, 151, 151));
    return p;
}

inline QPalette lightPalette(const QColor &accent)
{
    QPalette p;
    const QColor window(242, 242, 243), text(29, 29, 31), disabled(154, 154, 160);
    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, Qt::white);
    p.setColor(QPalette::AlternateBase, QColor(246, 246, 247));
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, QColor(228, 228, 231));
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::BrightText, Qt::black);
    p.setColor(QPalette::Light, Qt::white);
    p.setColor(QPalette::Midlight, QColor(236, 236, 238));
    p.setColor(QPalette::Mid, QColor(196, 196, 200));
    p.setColor(QPalette::Dark, QColor(160, 160, 165));
    p.setColor(QPalette::Shadow, QColor(112, 112, 117));
    p.setColor(QPalette::Highlight, accent);
    p.setColor(QPalette::HighlightedText, Qt::white);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    p.setColor(QPalette::Accent, accent);
#endif
    p.setColor(QPalette::Link, accent.darker(115));
    p.setColor(QPalette::ToolTipBase, Qt::white);
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::PlaceholderText, QColor(140, 140, 146));
    for (const auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText}) p.setColor(QPalette::Disabled, role, disabled);
    return p;
}

// The stylesheet's colors, worked out from the palette's roles, so one stylesheet serves every scheme.
inline QHash<QString, QString> tokens(const QPalette &p, bool ubuntu = false)
{
    const bool dark = isDark(p);
    const QColor W = p.color(QPalette::Window), T = p.color(QPalette::WindowText), B = p.color(QPalette::Button);
    const QColor base = p.color(QPalette::Base), A = accentOf(p), onA = p.color(QPalette::HighlightedText);
    const QColor black(0, 0, 0), white(255, 255, 255), red(208, 74, 85);
    QHash<QString, QColor> c;
    c[QStringLiteral("chrome")] = dark ? mix(W, black, .14) : mix(W, T, .05);
    c[QStringLiteral("surface")] = W;
    c[QStringLiteral("panel")] = dark ? mix(W, T, .025) : mix(W, white, .55);
    c[QStringLiteral("panelAlt")] = dark ? mix(W, T, .05) : mix(W, T, .03);
    c[QStringLiteral("rail")] = dark ? mix(W, T, .01) : mix(W, T, .02);
    c[QStringLiteral("menu")] = dark ? mix(W, T, .055) : base;
    // Controls are flat fills a step off the panel, with no outline (a focused one gets the focus ring).
    c[QStringLiteral("control")] = dark ? mix(W, T, .085) : mix(W, T, .075);
    c[QStringLiteral("controlHover")] = dark ? mix(W, T, .13) : mix(W, T, .11);
    c[QStringLiteral("controlPressed")] = dark ? mix(W, T, .055) : mix(W, T, .14);
    c[QStringLiteral("controlDisabled")] = dark ? mix(W, T, .045) : mix(W, T, .04);
    c[QStringLiteral("field")] = dark ? mix(W, T, .06) : mix(W, T, .055);
    c[QStringLiteral("fieldDeep")] = dark ? mix(W, black, .05) : base;
    c[QStringLiteral("border")] = mix(B, T, dark ? .12 : .22);
    c[QStringLiteral("borderSoft")] = mix(W, T, dark ? .13 : .14);
    c[QStringLiteral("borderDisabled")] = mix(W, T, dark ? .08 : .1);
    c[QStringLiteral("separator")] = dark ? mix(W, black, .45) : mix(W, T, .16);
    c[QStringLiteral("text")] = T;
    c[QStringLiteral("textStrong")] = dark ? mix(T, white, .7) : mix(T, black, .5);
    c[QStringLiteral("textMuted")] = mix(T, W, .33);
    c[QStringLiteral("textFaint")] = mix(T, W, .48);
    c[QStringLiteral("textDisabled")] = p.color(QPalette::Disabled, QPalette::WindowText);
    c[QStringLiteral("accent")] = A;
    c[QStringLiteral("accentHover")] = dark ? A.lighter(112) : A.darker(108);
    c[QStringLiteral("accentPressed")] = A.darker(120);
    c[QStringLiteral("accentBorder")] = mix(W, A, dark ? .58 : .7);
    c[QStringLiteral("onAccent")] = onA;
    c[QStringLiteral("accentStrong")] = dark ? mix(W, A, .68) : A;
    c[QStringLiteral("accentStrongHover")] = dark ? mix(W, A, .78) : A.darker(108);
    c[QStringLiteral("accentSoft")] = mix(W, A, dark ? .3 : .18);
    c[QStringLiteral("accentSoftHover")] = mix(W, A, dark ? .38 : .26);
    c[QStringLiteral("accentSoftPressed")] = mix(W, A, dark ? .22 : .32);
    c[QStringLiteral("accentText")] = dark ? mix(A, white, .55) : A.darker(115);
    c[QStringLiteral("accentDisabled")] = mix(W, A, dark ? .22 : .2);
    c[QStringLiteral("focus")] = dark ? mix(A, white, .45) : A;
    c[QStringLiteral("danger")] = dark ? QColor(240, 128, 128) : QColor(198, 40, 40);
    c[QStringLiteral("warning")] = dark ? QColor(255, 176, 64) : QColor(166, 98, 0);
    c[QStringLiteral("dangerSoft")] = mix(W, red, dark ? .22 : .14);
    c[QStringLiteral("dangerBorder")] = mix(W, red, dark ? .45 : .5);
    // The editor toolbar's solid pills and project tabs (mac 2fc7936, 475acdd EditorToolbarPillStyle): the active tab and
    // every button white 0.19, pressed 0.25; an inactive tab a step darker, 45/255, with its text dimmed.
    c[QStringLiteral("pill")] = dark ? QColor(48, 48, 48) : mix(W, T, .075);
    c[QStringLiteral("pillHover")] = dark ? QColor(56, 56, 56) : mix(W, T, .11);
    c[QStringLiteral("pillPressed")] = dark ? QColor(64, 64, 64) : mix(W, T, .15);
    c[QStringLiteral("tabInactive")] = dark ? QColor(45, 45, 45) : mix(W, T, .04);
    c[QStringLiteral("tabInactiveText")] = mix(T, W, dark ? .4 : .38);
    if (ubuntu) {   // sampled from Ubuntu's own apps
        c[QStringLiteral("chrome")] = W;
        c[QStringLiteral("panel")] = QColor(48, 48, 48);
        c[QStringLiteral("panelAlt")] = QColor(52, 52, 52);
        c[QStringLiteral("rail")] = QColor(48, 48, 48);
        c[QStringLiteral("menu")] = QColor(62, 62, 62);
        c[QStringLiteral("menuHover")] = QColor(81, 81, 81);
        c[QStringLiteral("menuDisabled")] = QColor(128, 128, 128);   // GNOME's insensitive label: half way to the popover
        c[QStringLiteral("control")] = QColor(65, 65, 65);
        c[QStringLiteral("controlHover")] = QColor(75, 75, 75);
        c[QStringLiteral("controlPressed")] = QColor(88, 88, 88);
        c[QStringLiteral("controlDisabled")] = QColor(54, 54, 54);
        c[QStringLiteral("field")] = QColor(58, 58, 58);
        c[QStringLiteral("pill")] = QColor(65, 65, 65);
        c[QStringLiteral("pillHover")] = QColor(75, 75, 75);
        c[QStringLiteral("pillPressed")] = QColor(88, 88, 88);
        c[QStringLiteral("tabInactive")] = W;
        c[QStringLiteral("textMuted")] = QColor(151, 151, 151);
        c[QStringLiteral("accentHover")] = QColor(222, 80, 31);
        c[QStringLiteral("accentPressed")] = QColor(176, 57, 16);
        c[QStringLiteral("accentStrong")] = A;
        c[QStringLiteral("accentStrongHover")] = QColor(222, 80, 31);
        c[QStringLiteral("accentText")] = QColor(242, 130, 90);
        c[QStringLiteral("focus")] = QColor(233, 110, 66);
    }
    c[QStringLiteral("tooltip")] = p.color(QPalette::ToolTipBase);
    c[QStringLiteral("tooltipText")] = p.color(QPalette::ToolTipText);
    QHash<QString, QString> result;
    for (auto it = c.cbegin(); it != c.cend(); ++it) result.insert(it.key(), it.value().name(QColor::HexRgb));
    // Arrows drawn in the text's tone: light ones on a dark scheme, dark ones on a light one.
    result.insert(QStringLiteral("chevronDown"), dark ? QStringLiteral(":/icons/chevron-down.svg") : QStringLiteral(":/icons/chevron-down-dark.svg"));
    result.insert(QStringLiteral("chevronUp"), dark ? QStringLiteral(":/icons/chevron-up.svg") : QStringLiteral(":/icons/chevron-up-dark.svg"));
    return result;
}

} // namespace theme

// The stylesheet as designed: colors are @tokens@ (see theme::tokens), sizes are pixels against a 12 px body text, turned
// into points relative to the system font by `editorStyleSheet`.
inline QString editorStyleTemplate()
{
    return QStringLiteral(R"css(
        QMainWindow#editorWindow { background: @surface@; }
        QMenuBar { background: @chrome@; color: @text@; font-size: 12px; font-weight: 400; border-bottom: 1px solid @borderSoft@; padding: 3px 8px; spacing: 2px; }
        QMenuBar::item { background: transparent; padding: 4px 9px; border-radius: 5px; }
        QMenuBar::item:selected { background: @controlHover@; color: @textStrong@; }
        QMenuBar::item:pressed { background: @accentSoft@; color: @accentText@; }
        QMenu { background: @menu@; color: @text@; font-size: 12px; border: 1px solid @border@; border-radius: 8px; padding: 5px; }
        QMenu::item { min-width: 180px; min-height: 24px; padding: 3px 28px 3px 10px; border-radius: 5px; }
        QMenu::item:selected { background: @accentStrong@; color: @onAccent@; }
        QMenu::item:disabled { color: @textDisabled@; background: transparent; }
        QMenu::separator { height: 1px; background: @border@; margin: 5px 7px; }
        QMenu::right-arrow { width: 8px; height: 8px; margin-right: 8px; }
        QDialog, QMessageBox { background: @surface@; color: @text@; }
        QMessageBox QLabel#qt_msgbox_label { color: @text@; font-size: 13px; min-width: 300px; }
        QMessageBox QLabel#qt_msgbox_informativelabel { color: @textMuted@; }
        QMessageBox QPushButton, QDialogButtonBox QPushButton { min-width: 80px; min-height: 28px; border-radius: 6px; }
        QDialogButtonBox[roundedControls="true"] QPushButton { min-height: 28px; max-height: 28px; border-radius: 14px; padding: 0 14px; }
        QWidget#tabBar { background: @chrome@; border-bottom: 1px solid @separator@; }
        QWidget#documentTab { background: @control@; border: 1px solid @border@; border-radius: 15px; }
        QTabBar#documentTabs { background: transparent; border: 0; }
        QTabBar#documentTabs::tab { background: @tabInactive@; color: @tabInactiveText@; border: 0; border-radius: 14px; min-width: 122px; max-width: 190px; height: 28px; padding: 0 5px 0 12px; margin-right: 6px; }
        QTabBar#documentTabs::tab:selected { background: @pill@; color: @textStrong@; }
        QTabBar#documentTabs::tab:hover:!selected { background: @pillHover@; color: @text@; }
        QToolButton#documentTabClose { background: transparent; border: 0; border-radius: 4px; min-width: 20px; max-width: 20px; min-height: 20px; max-height: 20px; padding: 0; }
        QToolButton#documentTabClose:hover { background: @controlHover@; }
        QToolButton#documentTabClose:pressed { background: @controlPressed@; }
        QToolButton#tabOverflow { border: 0; border-radius: 14px; min-height: 28px; max-height: 28px; padding: 0 11px; color: @tabInactiveText@; background: @tabInactive@; }
        QToolButton#tabOverflow:hover { background: @pillHover@; color: @text@; }
        QToolButton#tabOverflow::menu-indicator { image: none; }
        QLabel#tabDot { color: @textStrong@; font-size: 15px; }
        QToolButton#tabClose { border: 0; background: transparent; color: @textMuted@; font-size: 16px; }
        QToolButton#newTabButton, QToolButton#menuRestoreButton, QToolButton#roundTool { background: transparent; border: 1px solid transparent; border-radius: 13px; }
        QToolButton#menuRestoreButton::menu-indicator { image: none; }
        QToolButton#newTabButton { color: @text@; background: @pill@; border: 0; border-radius: 14px; font-size: 18px; font-weight: 400; min-width: 28px; max-width: 28px; min-height: 26px; max-height: 26px; padding: 0 0 2px 0; }
        QToolButton#newTabButton:hover { background: @pillHover@; border: 0; }
        QToolButton#newTabButton:pressed { background: @pillPressed@; }
        QToolButton#newTabButton:disabled { color: @textDisabled@; background: @pill@; }
        QToolButton#menuRestoreButton { color: @text@; font-size: 16px; min-width: 25px; max-width: 25px; min-height: 25px; max-height: 25px; padding: 0 0 2px 0; }
        QToolButton#roundTool { min-width: 25px; max-width: 25px; min-height: 25px; max-height: 25px; }
        QToolButton#newTabButton:hover, QToolButton#menuRestoreButton:hover, QToolButton#roundTool:hover { background: @controlHover@; border-color: @border@; }
        QToolButton#newTabButton:pressed, QToolButton#menuRestoreButton:pressed, QToolButton#roundTool:pressed { background: @controlPressed@; }
        QPushButton#toolbarPill, QToolButton#toolbarPill { background: @pill@; color: @textStrong@; border: 0; font-size: 13px; font-weight: 500; min-width: 42px; min-height: 28px; max-height: 28px; padding: 0 8px; border-radius: 14px; }
        QPushButton#toolbarPill:hover, QToolButton#toolbarPill:hover { background: @pillHover@; }
        QPushButton#toolbarPill:pressed, QToolButton#toolbarPill:pressed { background: @pillPressed@; }
        QPushButton#toolbarPill:disabled, QToolButton#toolbarPill:disabled { background: @pill@; color: @textDisabled@; }
        QWidget#transformBar QWidget, QWidget#inspector QWidget { font-size: 11px; }
        QWidget#transformBar { background: @panel@; border-bottom: 1px solid @borderSoft@; }
        QWidget#transformBar QPushButton, QWidget#transformBar QToolButton, QWidget#transformBar QComboBox, QWidget#transformBar QDoubleSpinBox, QWidget#transformBar QSpinBox { min-height: 24px; max-height: 24px; height: 24px; }
        QWidget#transformBar QLabel#sectionTitle { color: @textStrong@; padding-right: 8px; }
        QWidget#transformBar QLabel[scrubbable="true"] { color: @textMuted@; font-size: 11px; padding: 0 2px; }
        QWidget#transformBar QLabel[scrubbable="true"]:hover { color: @textStrong@; }
        QWidget#transformBar QAbstractSpinBox:focus, QWidget#transformBar QComboBox:focus { border: 1px solid @focus@; }
        QWidget#transformBar QToolButton:checked { background: @accentSoft@; border-color: @focus@; }
        QWidget#segmentedControl,
        QWidget[segmented="true"] { background: @control@; border: 1px solid transparent; border-radius: 5px; }
        QWidget#segmentedControl QToolButton,
        QWidget[segmented="true"] QToolButton,
        QWidget#segmentedControl QPushButton,
        QWidget[segmented="true"] QPushButton {
            background: transparent;
            border: 0;
            border-right: 1px solid @borderSoft@;
            border-radius: 0;
            color: @textMuted@;
            padding: 0 10px;
            font-size: 11px;
            font-weight: 500;
            min-height: 22px;
            max-height: 22px;
            height: 22px;
        }
        QWidget#segmentedControl QToolButton[segmentIconOnly="true"],
        QWidget[segmented="true"] QToolButton[segmentIconOnly="true"] {
            padding: 0;
            min-width: 32px;
            max-width: 32px;
        }
        QWidget#segmentedControl QToolButton#textBold,
        QWidget[segmented="true"] QToolButton#textBold,
        QWidget#segmentedControl QToolButton#textItalic,
        QWidget[segmented="true"] QToolButton#textItalic,
        QWidget#segmentedControl QToolButton#textUnderline,
        QWidget[segmented="true"] QToolButton#textUnderline {
            padding: 0;
            min-width: 32px;
            max-width: 32px;
            font-size: 13px;
        }
        QWidget#segmentedControl QToolButton#textBold,
        QWidget[segmented="true"] QToolButton#textBold { font-weight: bold; }
        QWidget#segmentedControl QToolButton#textItalic,
        QWidget[segmented="true"] QToolButton#textItalic { font-style: italic; font-family: serif; font-size: 14px; }
        QWidget#segmentedControl QToolButton#textUnderline,
        QWidget[segmented="true"] QToolButton#textUnderline { text-decoration: underline; }
        QWidget#segmentedControl QToolButton:hover,
        QWidget[segmented="true"] QToolButton:hover,
        QWidget#segmentedControl QPushButton:hover,
        QWidget[segmented="true"] QPushButton:hover {
            background: @controlHover@;
            color: @textStrong@;
        }
        QWidget#segmentedControl QToolButton:pressed,
        QWidget[segmented="true"] QToolButton:pressed,
        QWidget#segmentedControl QPushButton:pressed,
        QWidget[segmented="true"] QPushButton:pressed {
            background: @controlPressed@;
        }
        QWidget#segmentedControl QToolButton:checked,
        QWidget[segmented="true"] QToolButton:checked,
        QWidget#transformBar QWidget#segmentedControl QToolButton:checked,
        QWidget#transformBar QWidget[segmented="true"] QToolButton:checked {
            background: @accentStrong@;
            border: 0;
            border-right: 1px solid @accentPressed@;
            color: @onAccent@;
            font-weight: 600;
        }
        QWidget#segmentedControl QToolButton:checked:hover,
        QWidget[segmented="true"] QToolButton:checked:hover,
        QWidget#transformBar QWidget#segmentedControl QToolButton:checked:hover,
        QWidget#transformBar QWidget[segmented="true"] QToolButton:checked:hover {
            background: @accentStrongHover@;
            color: @onAccent@;
        }
        QWidget#segmentedControl QToolButton[segmentPos="first"],
        QWidget[segmented="true"] QToolButton[segmentPos="first"],
        QWidget#segmentedControl QPushButton[segmentPos="first"],
        QWidget[segmented="true"] QPushButton[segmentPos="first"] {
            border-top-left-radius: 5px;
            border-bottom-left-radius: 5px;
        }
        QWidget#segmentedControl QToolButton[segmentPos="last"],
        QWidget[segmented="true"] QToolButton[segmentPos="last"],
        QWidget#segmentedControl QPushButton[segmentPos="last"],
        QWidget[segmented="true"] QPushButton[segmentPos="last"] {
            border-top-right-radius: 5px;
            border-bottom-right-radius: 5px;
            border-right: 0;
        }
        QWidget#segmentedControl QToolButton[segmentPos="only"],
        QWidget[segmented="true"] QToolButton[segmentPos="only"],
        QWidget#segmentedControl QPushButton[segmentPos="only"],
        QWidget[segmented="true"] QPushButton[segmentPos="only"] {
            border-radius: 5px;
            border-right: 0;
        }
        QWidget#segmentedControl QToolButton:checked[segmentPos="last"],
        QWidget[segmented="true"] QToolButton:checked[segmentPos="last"],
        QWidget#segmentedControl QToolButton:checked[segmentPos="only"],
        QWidget[segmented="true"] QToolButton:checked[segmentPos="only"],
        QWidget#segmentedControl QPushButton:checked[segmentPos="last"],
        QWidget[segmented="true"] QPushButton:checked[segmentPos="last"],
        QWidget#segmentedControl QPushButton:checked[segmentPos="only"],
        QWidget[segmented="true"] QPushButton:checked[segmentPos="only"] {
            border-right: 0;
        }
        QWidget#segmentedControl:disabled,
        QWidget[segmented="true"]:disabled {
            background: @controlDisabled@;
            border-color: @borderDisabled@;
        }
        QWidget#segmentedControl QToolButton:disabled,
        QWidget[segmented="true"] QToolButton:disabled,
        QWidget#segmentedControl QPushButton:disabled,
        QWidget[segmented="true"] QPushButton:disabled {
            color: @textDisabled@;
            background: transparent;
        }
        QWidget#segmentedControl QToolButton:checked:disabled,
        QWidget[segmented="true"] QToolButton:checked:disabled {
            background: @accentDisabled@;
            color: @textDisabled@;
        }
        QPushButton[primary="true"]:enabled { background: @accent@; border-color: @accentHover@; color: @onAccent@; }
        QDialog#messageDialog { background: transparent; }
        QWidget#messagePanel { background: @panel@; border: 1px solid @border@; border-radius: 12px; }
        QLabel#messageTitle { color: @textStrong@; font-size: 14px; font-weight: 600; background: transparent; }
        QLabel#messageText { color: @text@; font-size: 13px; background: transparent; }
        QLabel#messageDetail { color: @textMuted@; font-size: 12px; background: transparent; }
        QWidget#messagePanel QPushButton { min-height: 30px; border-radius: 7px; padding: 0 16px; }
        QWidget#messagePanel QPushButton[dialogRole="primary"] { background: @accent@; border-color: @accentHover@; color: @onAccent@; font-weight: 600; }
        QWidget#messagePanel QPushButton[dialogRole="primary"]:hover { background: @accentHover@; }
        QWidget#messagePanel QPushButton[dialogRole="primary"]:focus { border-color: @focus@; }
        QWidget#messagePanel QPushButton[dialogRole="destructive"] { color: @danger@; border-color: @dangerBorder@; }
        QWidget#messagePanel QPushButton[dialogRole="destructive"]:hover { background: @dangerSoft@; }
        QWidget#transformBar QCheckBox { spacing: 5px; color: @text@; }
        QWidget#transformBar QCheckBox::indicator { width: 14px; height: 14px; }
        QToolButton#transformRatioLock { padding: 0; border-radius: 6px; }
        QToolButton#transformRatioLock:checked { background: @accentSoft@; border-color: @accentBorder@; }
        QToolButton#transformRatioLock:checked:hover { background: @accentSoftHover@; }
        QLabel#sectionTitle { font-weight: 600; color: @textStrong@; }
        QLabel#mutedLabel { color: @textFaint@; }
        QLabel#dialogSubtitle { color: @textMuted@; }
        QLabel#warningLabel { color: @warning@; font-weight: 500; }
        QScrollArea#shortcutList, QWidget#shortcutListContents { background: transparent; }
        QPushButton#shortcutRecorder { font-family: monospace; font-size: 11px; padding: 2px 8px; min-height: 24px; }
        QPushButton#shortcutRecorder[recording="true"] { background: @accent@; border-color: @accentHover@; color: @onAccent@; font-weight: 600; }
        QTabWidget#cameraRawTabs::pane { border: 0; background: transparent; }
        QListWidget#cameraRawSections { background: @fieldDeep@; border: 1px solid @borderSoft@; border-radius: 8px; padding: 4px; outline: 0; }
        QListWidget#cameraRawSections::item { color: @textMuted@; padding: 7px 10px; border-radius: 5px; }
        QListWidget#cameraRawSections::item:hover { background: @panelAlt@; color: @text@; }
        QListWidget#cameraRawSections::item:selected { background: @accentSoft@; color: @textStrong@; }
        QWidget#cameraRawHistogram, QLabel#imagePreview, QScrollArea#jpegPreview { background: @fieldDeep@; border-radius: 4px; }
        QPushButton#clippingShadows, QPushButton#clippingHighlights { color: @textFaint@; background: transparent; border: none; font-size: 10px; min-height: 0; padding: 0; }
        QPushButton#clippingShadows:checked { color: #3388ff; }
        QPushButton#clippingHighlights:checked { color: #ff3333; }
        QCheckBox { spacing: 6px; }
        QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid @border@; border-radius: 3px; background: @field@; }
        QCheckBox::indicator:checked { background: @accent@; border-color: @accentHover@; image: url(:/icons/check.svg); }
        QCheckBox::indicator:checked:disabled { background: @accentDisabled@; border-color: @accentDisabled@; }
        QCheckBox::indicator:hover:!checked { border-color: @textFaint@; }
        QCheckBox::indicator:focus { border-color: @focus@; }
        QPushButton, QToolButton, QComboBox, QDoubleSpinBox, QSpinBox { background: @control@; border: 1px solid transparent; border-radius: 5px; min-height: 24px; color: @text@; }
        QPushButton { padding: 0 11px; }
        QPushButton:hover, QToolButton:hover, QComboBox:hover { background: @controlHover@; }
        QPushButton:pressed, QToolButton:pressed { background: @controlPressed@; }
        QPushButton:focus, QComboBox:focus, QAbstractSpinBox:focus { border-color: @focus@; }
        QPushButton:disabled, QToolButton:disabled, QComboBox:disabled, QDoubleSpinBox:disabled, QSpinBox:disabled { color: @textDisabled@; background: @controlDisabled@; border-color: transparent; }
        QPushButton#primaryButton:enabled, QPushButton#textDone:enabled { background: @accent@; border-color: @accentHover@; color: @onAccent@; }
        QPushButton#primaryButton:enabled:hover, QPushButton#textDone:enabled:hover { background: @accentHover@; }
        QFontComboBox#textFont { padding-right: 28px; }
        QLineEdit { background: @field@; color: @text@; border: 1px solid transparent; border-radius: 5px; padding: 3px 7px; selection-background-color: @accent@; selection-color: @onAccent@; }
        QLineEdit:focus { border-color: @focus@; }
        QDoubleSpinBox, QSpinBox { padding: 0 7px; background: @field@; selection-background-color: @accent@; selection-color: @onAccent@; }
        QAbstractSpinBox::up-button, QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-origin: border; subcontrol-position: top right; width: 16px; border: 0; border-top-right-radius: 4px; background: transparent; }
        QAbstractSpinBox::down-button, QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-origin: border; subcontrol-position: bottom right; width: 16px; border: 0; border-bottom-right-radius: 4px; background: transparent; }
        QAbstractSpinBox::up-button:hover, QAbstractSpinBox::down-button:hover, QSpinBox::up-button:hover, QSpinBox::down-button:hover, QDoubleSpinBox::up-button:hover, QDoubleSpinBox::down-button:hover { background: @accentSoftHover@; }
        QAbstractSpinBox::up-button:pressed, QAbstractSpinBox::down-button:pressed, QSpinBox::up-button:pressed, QSpinBox::down-button:pressed, QDoubleSpinBox::up-button:pressed, QDoubleSpinBox::down-button:pressed { background: @accentSoftPressed@; }
        QAbstractSpinBox::up-arrow, QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(@chevronUp@); width: 9px; height: 9px; }
        QAbstractSpinBox::down-arrow, QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url(@chevronDown@); width: 9px; height: 9px; }
        QComboBox { padding: 0 28px 0 8px; font-weight: 400; }
        QComboBox::drop-down { subcontrol-origin: border; subcontrol-position: top right; border: 0; width: 24px; }
        QComboBox::down-arrow { image: url(@chevronDown@); width: 10px; height: 10px; }
        QComboBox::drop-down:hover { background: transparent; }
        QComboBox QAbstractItemView { background: @menu@; color: @text@; border: 1px solid @border@; selection-background-color: @accentStrong@; selection-color: @onAccent@; }
        QWidget#toolRail { background: @rail@; border-right: 1px solid @separator@; }
        QLabel#swatchGap { background: @rail@; border: 0; border-radius: 6px; }
        QScrollArea#toolRailScroll, QScrollArea#toolRailScroll > QWidget, QWidget#toolRailTools { background: transparent; border: 0; }
        QScrollArea#toolRailScroll QScrollBar:vertical { width: 6px; }
        QWidget#toolRail QToolButton { border: 1px solid transparent; background: transparent; border-radius: 8px; padding: 0; }
        QWidget#toolRail QToolButton:hover { background: @controlHover@; border-color: @borderSoft@; }
        QWidget#toolRail QToolButton:checked { background: @accentSoft@; border-color: @accentBorder@; }
        QWidget#toolRail QToolButton:pressed { background: @accentSoftPressed@; }
        QWidget#toolRail QToolButton:focus { border-color: @focus@; }
        QWidget#layerFooter QToolButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 0; }
        QWidget#layerFooter QToolButton:hover { background: @accentSoft@; border-color: @accentBorder@; }
        QWidget#layerFooter QToolButton:pressed { background: @accentSoftPressed@; }
        QWidget#layerFooter QToolButton:focus { border-color: @focus@; }
        QWidget#layerFooter QToolButton::menu-indicator { image: none; }
        QWidget#layerFooter QToolButton#deleteLayerButton:hover { background: @dangerSoft@; border-color: @dangerBorder@; }
        QWidget#inspectorHeading QToolButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 0; min-height: 0; }
        QWidget#inspectorHeading QToolButton:hover { background: @controlHover@; }
        QWidget#inspectorHeading QToolButton:checked { background: transparent; }
        QWidget#inspectorHeading QToolButton::menu-indicator { image: none; width: 0; }
        QWidget#inspectorHeading QLineEdit#layerSearch { border: 1px solid @focus@; border-radius: 6px; }
        QWidget#gifTimeline, QWidget#movieTimeline { border-top: 1px solid @separator@; }
        QFrame#gifDivider { color: @separator@; background: @separator@; border: none; max-height: 1px; }
        QToolButton#gifPlay, QToolButton#moviePlay, QToolButton#movieMute { border: 0; border-radius: 6px; background: transparent; min-height: 0; padding: 0; }
        QToolButton#gifPlay:hover, QToolButton#moviePlay:hover, QToolButton#movieMute:hover { background: @controlHover@; }
        QToolButton#gifPlay:pressed, QToolButton#moviePlay:pressed, QToolButton#movieMute:pressed { background: @controlPressed@; }
        QToolButton#gifDelay { min-height: 24px; max-height: 24px; padding: 0 9px; border-radius: 6px; }
        QToolButton#gifDelay::menu-indicator { image: none; width: 0; }
        QLabel#gifFrameCounter, QLabel#movieTime { color: @text@; padding-left: 2px; }
        QLabel#movieFailure { color: @warning@; font-size: 11px; }
        QListWidget#gifFrames { background: transparent; border: none; padding: 2px 8px 0 8px; }
        QListWidget#gifFrames::item { color: @textMuted@; background: transparent; border: none; }
        QListWidget#gifFrames::item:selected { color: @text@; background: transparent; }
        QTextEdit#inlineTextEditor { background: transparent; border: 0; border-radius: 0; padding: 0; selection-background-color: @accent@; }
        QTextEdit#inlineTextEditor QWidget { background: transparent; }
        QLabel#inlineTextGrip { color: @accentText@; background: transparent; border: 0; font-size: 13px; }
        QWidget#inspector { background: @panel@; border-left: 1px solid @separator@; }
        QWidget#inspectorHeading { background: @panel@; border-bottom: 1px solid @separator@; }
        QWidget#appearancePanel { background: @panelAlt@; border-bottom: 1px solid @separator@; }
        QListView { background: @panel@; color: @text@; border: 0; outline: 0; }
        QListView::item { border: 0; }
        QScrollBar:vertical { width: 9px; background: transparent; }
        QScrollBar::handle:vertical { background: @border@; border-radius: 4px; min-height: 30px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QWidget#layerFooter { border-top: 1px solid @separator@; }
        QWidget#bottomStatus { background: @panel@; border-top: 1px solid @separator@; }
        QWidget#bottomStatus QLabel { color: @textMuted@; font-size: 11px; }
        QWidget#newCanvasPage { background: @chrome@; }
        QWidget#newCanvasPanel { background: @panel@; border: 1px solid @borderSoft@; border-radius: 14px; }
        QLabel#emptyStateTitle { color: @textStrong@; font-size: 20px; font-weight: 600; }
        QLabel#emptyStateSubtitle { color: @textMuted@; font-size: 12px; }
        QLabel#emptyStateHint { color: @textFaint@; font-size: 11px; }
        QWidget#newCanvasPanel QSpinBox { min-height: 32px; background: @field@; border: 1px solid transparent; border-radius: 7px; padding: 0 10px; font-size: 13px; selection-background-color: @accent@; }
        QWidget#newCanvasPanel QSpinBox:focus { border-color: @focus@; }
        QWidget#newCanvasPanel QSpinBox::up-button { border-top-right-radius: 6px; }
        QWidget#newCanvasPanel QSpinBox::down-button { border-bottom-right-radius: 6px; }
        QWidget#newCanvasPanel QPushButton { min-height: 33px; border-radius: 7px; padding: 0 14px; }
        QPushButton#createCanvas { background: @accent@; border-color: @accentHover@; color: @onAccent@; font-weight: 600; }
        QPushButton#createCanvas:hover { background: @accentHover@; }
        QPushButton#recentProjectEntry { background: transparent; border: 1px solid transparent; text-align: left; padding: 0 8px; min-height: 28px; color: @text@; }
        QPushButton#recentProjectEntry:hover { background: @controlHover@; border-color: @borderSoft@; }
        QPushButton#recentProjectEntry:focus { border-color: @focus@; }
        QToolButton#newCanvasClose, QToolButton#recentProjectRemove { min-width: 26px; min-height: 26px; border: 1px solid transparent; border-radius: 6px; color: @textMuted@; background: transparent; }
        QToolButton#newCanvasClose:hover, QToolButton#recentProjectRemove:hover { background: @controlHover@; border-color: @borderSoft@; color: @text@; }
        QToolTip { color: @tooltipText@; background: @tooltip@; border: 1px solid @border@; padding: 5px; }
    )css");
}

// Ubuntu's shapes on top of the editor's stylesheet: popover menus (12 px corners, a gray hover with 6 px corners, no
// accent), checked segments and tool buttons in gray like GNOME's toggle buttons, and orange pill-shaped suggested
// buttons (OK, Save, Create, Done).
inline QString ubuntuStyleTemplate()
{
    return QStringLiteral(R"css(
        QMenuBar::item { border-radius: 6px; }
        QMenuBar::item:pressed { background: @menuHover@; color: @textStrong@; }
        QMenu { background: @menu@; border: 1px solid @menu@; border-radius: 12px; padding: 6px; }
        QMenu::item { min-height: 24px; padding: 4px 28px 4px 10px; border-radius: 6px; }
        QMenu::item:selected { background: @menuHover@; color: @textStrong@; }
        QMenu::item:disabled, QMenu::item:disabled:selected { color: @menuDisabled@; background: transparent; }
        QMenu::separator { background: @menuHover@; margin: 5px 4px; }
        QComboBox QAbstractItemView { background: @menu@; border: 1px solid @menu@; border-radius: 8px; padding: 4px; selection-background-color: @menuHover@; selection-color: @textStrong@; }
        QPushButton, QToolButton, QComboBox, QDoubleSpinBox, QSpinBox, QLineEdit { border-radius: 6px; }
        QWidget#segmentedControl, QWidget[segmented="true"] { border-radius: 6px; }
        QWidget#segmentedControl QToolButton:checked,
        QWidget[segmented="true"] QToolButton:checked,
        QWidget#transformBar QWidget#segmentedControl QToolButton:checked,
        QWidget#transformBar QWidget[segmented="true"] QToolButton:checked { background: @controlPressed@; border-right: 1px solid @borderSoft@; color: @textStrong@; }
        QWidget#segmentedControl QToolButton:checked:hover,
        QWidget[segmented="true"] QToolButton:checked:hover,
        QWidget#transformBar QWidget#segmentedControl QToolButton:checked:hover,
        QWidget#transformBar QWidget[segmented="true"] QToolButton:checked:hover { background: @menuHover@; color: @textStrong@; }
        QWidget#toolRail QToolButton { border-radius: 8px; }
        QWidget#toolRail QToolButton:checked { background: @controlPressed@; border-color: transparent; }
        QWidget#transformBar QToolButton:checked, QToolButton#transformRatioLock:checked { background: @controlPressed@; border-color: transparent; }
        QListWidget#cameraRawSections::item:selected { background: @controlPressed@; }
        QTabBar#documentTabs::tab { border-radius: 8px; }
        QTabBar#documentTabs::tab:selected { background: @pill@; }
        QDialogButtonBox QPushButton { min-height: 30px; max-height: 30px; border-radius: 15px; padding: 0 16px; }
        QDialogButtonBox QPushButton[suggested="true"]:enabled,
        QWidget#messagePanel QPushButton[dialogRole="primary"],
        QPushButton[primary="true"]:enabled, QPushButton#primaryButton:enabled, QPushButton#textDone:enabled, QPushButton#createCanvas {
            background: @accent@; border-color: @accent@; color: @onAccent@; font-weight: 600; }
        QDialogButtonBox QPushButton[suggested="true"]:enabled:hover,
        QWidget#messagePanel QPushButton[dialogRole="primary"]:hover,
        QPushButton[primary="true"]:enabled:hover, QPushButton#primaryButton:enabled:hover, QPushButton#textDone:enabled:hover, QPushButton#createCanvas:hover {
            background: @accentHover@; border-color: @accentHover@; }
        QDialogButtonBox QPushButton[suggested="true"]:enabled:pressed, QPushButton#createCanvas:pressed { background: @accentPressed@; }
        QWidget#messagePanel { background: @menu@; border-color: @menu@; border-radius: 14px; }
        QWidget#messagePanel QPushButton { min-height: 30px; border-radius: 15px; }
        QPushButton#textDone, QPushButton#textCancel, QPushButton#textEdit { border-radius: 12px; }
        QWidget#newCanvasPanel QPushButton { border-radius: 16px; }
        QCheckBox::indicator { border-radius: 4px; }
        QToolTip { border-radius: 6px; border: 1px solid @menu@; }
    )css");
}

// The stylesheet for `palette` and `systemFont`: colors from the palette's roles, every "font-size: Npx" as N/12 of the
// system font's size in points, the family the system's.
inline QString editorStyleSheet(const QPalette &palette, const QFont &systemFont)
{
    const double base = systemFont.pointSizeF() > 0 ? systemFont.pointSizeF() : (systemFont.pixelSize() > 0 ? systemFont.pixelSize() * 0.75 : 10.0);
    const bool ubuntu = qApp && qApp->property("editorThemeMode").toString() == QLatin1String("ubuntu");
    const QString sheet = editorStyleTemplate() + (ubuntu ? ubuntuStyleTemplate() : QString());
    const QHash<QString, QString> colors = theme::tokens(palette, ubuntu);
    static const QRegularExpression token(QStringLiteral("@([A-Za-z]+)@"));
    static const QRegularExpression size(QStringLiteral("font-size:\\s*(\\d+(?:\\.\\d+)?)px"));
    QString colored;
    qsizetype last = 0;
    for (auto it = token.globalMatch(sheet); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        colored += QStringView(sheet).mid(last, match.capturedStart() - last);
        colored += colors.value(match.captured(1), QStringLiteral("magenta"));
        last = match.capturedEnd();
    }
    colored += QStringView(sheet).mid(last);
    QString result;
    last = 0;
    for (auto it = size.globalMatch(colored); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        result += QStringView(colored).mid(last, match.capturedStart() - last);
        result += QStringLiteral("font-size: %1pt").arg(base * match.captured(1).toDouble() / 12.0, 0, 'f', 1);
        last = match.capturedEnd();
    }
    result += QStringView(colored).mid(last);
    return result;
}

inline QString editorStyleSheet(const QFont &systemFont) { return editorStyleSheet(QApplication::palette(), systemFont); }
inline QString editorStyleSheet() { return editorStyleSheet(QApplication::palette(), QApplication::font()); }

inline ThemeMode currentThemeMode()
{
    return themeModeFromKey(qApp ? qApp->property("editorThemeMode").toString() : QString());
}

// Applies `mode`: the palette, the stylesheet built from it, and, from Qt 6.8, the scheme window frames should follow.
inline void applyThemeMode(QApplication &application, ThemeMode mode)
{
    static bool applying = false;
    if (applying) return;
    applying = true;
    application.setProperty("editorThemeMode", themeModeKey(mode));
    const QColor accent = theme::systemAccent().isValid() ? theme::systemAccent() : QColor(45, 112, 202);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QGuiApplication::styleHints()->setColorScheme(mode == ThemeMode::Dark || mode == ThemeMode::Ubuntu ? Qt::ColorScheme::Dark
        : mode == ThemeMode::Light ? Qt::ColorScheme::Light : Qt::ColorScheme::Unknown);
#endif
    // System: an empty palette resolves to the desktop's own, and keeps following it; otherwise the editor's.
    if (mode == ThemeMode::System) application.setPalette(QPalette());
    else if (mode == ThemeMode::Ubuntu) application.setPalette(theme::ubuntuPalette());
    else application.setPalette(mode == ThemeMode::Light ? theme::lightPalette(accent) : theme::darkPalette(accent));
    application.setStyleSheet(editorStyleSheet(application.palette(), application.font()));
    applying = false;
}

// Rebuilds the stylesheet when the desktop's palette, color scheme or font change underneath a scheme that follows them.
class EditorThemeWatcher final : public QObject {
public:
    explicit EditorThemeWatcher(QApplication &application) : QObject(&application), application_(application)
    {
        application.installEventFilter(this);
        QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
            if (currentThemeMode() == ThemeMode::System) applyThemeMode(application_, ThemeMode::System);
        });
    }
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == &application_ && !pending_
            && ((event->type() == QEvent::ApplicationPaletteChange && currentThemeMode() == ThemeMode::System)
                || event->type() == QEvent::ApplicationFontChange)) {
            pending_ = true;
            QMetaObject::invokeMethod(this, [this] {
                pending_ = false;
                const QString sheet = editorStyleSheet(application_.palette(), application_.font());
                if (sheet != application_.styleSheet()) application_.setStyleSheet(sheet);
            }, Qt::QueuedConnection);
        }
        return QObject::eventFilter(watched, event);
    }
private:
    QApplication &application_;
    bool pending_ = false;
};

// Every dialog opens wide enough to read its title: a window title is centered between the title bar's buttons, so a
// dialog sized only to its fields ("Canvas Si…") cut it off. Frameless panels and popups have no title bar to fit.
class DialogTitleFit final : public QObject {
public:
    using QObject::QObject;
    static constexpr int titleBarButtons = 120;   // close, maximize and minimize, and their margins, on either side
    static constexpr int minimumWidth = 340;
    static void markSuggested(QWidget *dialog)
    {
        for (auto *box : dialog->findChildren<QDialogButtonBox *>()) {
            bool marked = false;
            for (QAbstractButton *button : box->buttons()) {
                const QDialogButtonBox::ButtonRole role = box->buttonRole(button);
                const bool suggested = !marked && (role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::YesRole);
                marked = marked || suggested;
                if (button->property("suggested").toBool() == suggested) continue;
                button->setProperty("suggested", suggested);
                button->style()->unpolish(button); button->style()->polish(button);
            }
        }
    }
    static int widthFor(const QString &title)
    {
        QFont font = QApplication::font(); font.setBold(true);
        return std::max(minimumWidth, QFontMetrics(font).horizontalAdvance(title) + 2 * titleBarButtons);
    }
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Show) {
            auto *dialog = qobject_cast<QDialog *>(watched);
            // The button that accepts a dialog (OK, Save, Apply...) is its suggested action, which the Ubuntu look
            // paints orange; the first one per box, so a dialog has a single suggested button.
            if (dialog) markSuggested(dialog);
            // Popup and ToolTip are window types, not single bits: they are compared, not masked.
            const Qt::WindowType type = dialog ? dialog->windowType() : Qt::Widget;
            if (dialog && dialog->isWindow() && type != Qt::Popup && type != Qt::ToolTip && type != Qt::SplashScreen
                && !(dialog->windowFlags() & Qt::FramelessWindowHint) && !dialog->windowTitle().isEmpty()) {
                const int wanted = widthFor(dialog->windowTitle());
                if (dialog->minimumWidth() < wanted && dialog->maximumWidth() >= wanted) dialog->setMinimumWidth(wanted);
                if (dialog->width() < wanted) dialog->resize(wanted, dialog->height());
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

// The application's look: Fusion with the slim click-to-position sliders (SliderJumpStyle), the editor's palette (or the desktop's) and the
// stylesheet built from it. One place, so the app and the UI snapshot tool cannot drift apart.
inline void applyEditorTheme(QApplication &application, std::optional<ThemeMode> mode = std::nullopt)
{
    if (!theme::systemAccent().isValid()) theme::systemAccent() = theme::accentOf(QGuiApplication::palette());
    application.setStyle(new SliderJumpStyle(QStringLiteral("Fusion")));
    applyThemeMode(application, mode.value_or(savedThemeMode()));
    static EditorThemeWatcher *watcher = nullptr;
    if (!watcher) watcher = new EditorThemeWatcher(application);
    static DialogTitleFit *titles = nullptr;
    if (!titles) { titles = new DialogTitleFit(&application); application.installEventFilter(titles); }
}

// Chooses and remembers the scheme (View > Theme).
inline void setEditorThemeMode(ThemeMode mode)
{
    if (!qApp) return;
    if (ToolDefaults::enabled()) QSettings().setValue(QStringLiteral("ui/theme"), themeModeKey(mode));
    applyThemeMode(*qApp, mode);
}

} // namespace compositor
