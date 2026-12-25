#pragma once

#include <QSet>
#include <QStringList>

namespace compositor::FilterMenuSettings {
// Settings › Filters (mac FilterMenuSettings): which filters the menus list. A menu preference only: a hidden filter still
// runs from Search Commands, Last Filter and MCP. The exceptions are what's stored, so new filters appear by default.

// By their English names (mac FilterKind): those that can also be adjustment layers, then the rest, in the menus' order.
[[nodiscard]] const QStringList &layerFilters();
[[nodiscard]] const QStringList &otherFilters();
[[nodiscard]] QSet<QString> hidden();
void setVisible(bool visible, const QString &filter);
void showAll();
} // namespace compositor::FilterMenuSettings
