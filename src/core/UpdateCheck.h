#pragma once
#include <QDateTime>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVersionNumber>

namespace compositor::UpdateCheck {
// macOS checks with Sparkle: automatically unless turned off in Settings › Updates (Info.plist SUEnableAutomaticChecks),
// once a day (Sparkle's default interval), and a version skipped from the alert isn't offered again by itself. LX asks
// GitHub's releases, as Help › Check for Updates does, on the same schedule.
inline constexpr const char *automaticKey = "updates/automatic";
inline constexpr const char *lastCheckedKey = "updates/lastChecked";
inline constexpr const char *skippedKey = "updates/skippedVersion";
inline constexpr qint64 intervalSeconds = 24 * 60 * 60;

// Never checked, or a day or more since the last check (a clock set back counts as due).
inline bool isDue(const QDateTime &lastChecked, const QDateTime &now)
{
    if (!lastChecked.isValid()) return true;
    const qint64 since = lastChecked.secsTo(now);
    return since < 0 || since >= intervalSeconds;
}

inline QVersionNumber version(const QString &tag)
{
    return QVersionNumber::fromString(tag.startsWith(QLatin1Char('v')) ? tag.mid(1) : tag);
}

// Whether the release named `tag` is offered: newer than what's running, and, for a check nobody asked for, not the one
// skipped (Sparkle shows a skipped version again only when the person checks).
inline bool offers(const QString &tag, const QString &running, const QString &skipped, bool userInitiated)
{
    const QVersionNumber available = version(tag);
    if (available.isNull() || QVersionNumber::compare(available, version(running)) <= 0) return false;
    return userInitiated || skipped.isEmpty() || version(skipped) != available;
}

// What's new, a line a change, as macOS's update alert lists it (UpdateDriver.changes): the release notes' list items,
// their bullet or dash taken off, with Markdown's emphasis, code marks and link targets dropped.
inline QStringList changes(const QString &notes, int limit = 12)
{
    QStringList lines;
    static const QRegularExpression item(QStringLiteral("^\\s*[-*•]\\s+(.+)$"));
    static const QRegularExpression link(QStringLiteral("\\[([^\\]]+)\\]\\([^)]*\\)"));
    for (const QString &line : notes.split(QLatin1Char('\n'))) {
        const auto match = item.match(line.trimmed().isEmpty() ? QString() : line);
        if (!match.hasMatch()) continue;
        QString text = match.captured(1);
        text.replace(link, QStringLiteral("\\1"));
        text.remove(QStringLiteral("**")).remove(QLatin1Char('`'));
        text = text.trimmed();
        if (text.isEmpty()) continue;
        if (lines.size() == limit) { lines.append(QStringLiteral("…")); break; }
        lines.append(text);
    }
    return lines;
}
} // namespace compositor::UpdateCheck
