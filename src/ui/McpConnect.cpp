#include "ui/McpConnect.h"

#include "ui/McpCompanion.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSettings>

namespace compositor::mcp {

namespace {
const QString accessKey = QStringLiteral("mcp/access");
const QString header = QStringLiteral("[mcp_servers.compositor]");

QByteArray readAll(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeAll(const QString &path, const QByteArray &data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

QString shellQuoted(const QString &text)
{
    QString quoted = text;
    return QLatin1Char('\'') + quoted.replace(QLatin1Char('\''), QStringLiteral("'\\''")) + QLatin1Char('\'');
}

QString tomlString(const QString &text)
{
    QString escaped = text;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}
} // namespace

Access access()
{
    const QString value = QSettings().value(accessKey).toString();
    return value == QLatin1String("allowed") ? Access::Allowed : value == QLatin1String("denied") ? Access::Denied : Access::Undecided;
}

void setAccess(Access value)
{
    QSettings().setValue(accessKey, value == Access::Allowed ? QStringLiteral("allowed") : value == Access::Denied ? QStringLiteral("denied") : QStringLiteral("undecided"));
}

namespace connect {

QString codexFolder() { return QDir::homePath() + QStringLiteral("/.codex"); }

QString claudeFolder()
{
    const QString config = qEnvironmentVariable("XDG_CONFIG_HOME");
    return (config.isEmpty() ? QDir::homePath() + QStringLiteral("/.config") : config) + QStringLiteral("/Claude");
}

bool tomlHasCompositor(const QString &toml)
{
    const QStringList lines = toml.split(QLatin1Char('\n'));
    return std::any_of(lines.begin(), lines.end(), [](const QString &line) { return line.trimmed() == header; });
}

QString removingCompositor(const QString &toml)
{
    QStringList kept;
    bool skipping = false;
    for (const QString &line : toml.split(QLatin1Char('\n'))) {
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(QLatin1Char('['))) skipping = trimmed == header || trimmed.startsWith(QStringLiteral("[mcp_servers.compositor."));
        if (!skipping) kept << line;
    }
    while (!kept.isEmpty() && kept.last().trimmed().isEmpty()) kept.removeLast();
    return kept.join(QLatin1Char('\n'));
}

QString addingCompositor(const QString &toml, const QString &program, const QStringList &arguments)
{
    QString result = removingCompositor(toml);
    if (!result.isEmpty()) result += QStringLiteral("\n\n");
    QStringList quoted;
    for (const QString &argument : arguments) quoted << tomlString(argument);
    return result + header + QStringLiteral("\ncommand = ") + tomlString(program) + QStringLiteral("\nargs = [") + quoted.join(QStringLiteral(", "))
        + QStringLiteral("]\nstartup_timeout_sec = 30\ntool_timeout_sec = 300\n");
}

QByteArray claudeConfigAdding(const QByteArray &json, const QString &program, const QStringList &arguments)
{
    QJsonObject config;
    if (!json.trimmed().isEmpty()) {
        const QJsonDocument parsed = QJsonDocument::fromJson(json);
        if (!parsed.isObject()) return {};
        config = parsed.object();
    }
    QJsonObject servers = config.value(QStringLiteral("mcpServers")).toObject();
    servers.insert(QStringLiteral("compositor"), QJsonObject{{QStringLiteral("command"), program}, {QStringLiteral("args"), QJsonArray::fromStringList(arguments)}});
    config.insert(QStringLiteral("mcpServers"), servers);
    return QJsonDocument(config).toJson(QJsonDocument::Indented);
}

QByteArray claudeConfigRemoving(const QByteArray &json)
{
    const QJsonDocument parsed = QJsonDocument::fromJson(json);
    if (!parsed.isObject()) return {};
    QJsonObject config = parsed.object();
    QJsonObject servers = config.value(QStringLiteral("mcpServers")).toObject();
    servers.remove(QStringLiteral("compositor"));
    if (servers.isEmpty()) config.remove(QStringLiteral("mcpServers"));
    else config.insert(QStringLiteral("mcpServers"), servers);
    return QJsonDocument(config).toJson(QJsonDocument::Indented);
}

bool claudeConfigHasCompositor(const QByteArray &json)
{
    return QJsonDocument::fromJson(json).object().value(QStringLiteral("mcpServers")).toObject().contains(QStringLiteral("compositor"));
}

bool codexInstalled() { return QFileInfo(codexFolder()).isDir(); }
bool codexConnected() { return tomlHasCompositor(QString::fromUtf8(readAll(codexFolder() + QStringLiteral("/config.toml")))); }

QString connectCodex()
{
    if (!codexInstalled()) return QObject::tr("Open ChatGPT's Codex once first, so it makes its settings, then connect.");
    const QString config = codexFolder() + QStringLiteral("/config.toml");
    const QString existing = QString::fromUtf8(readAll(config));
    const QString backup = config + QStringLiteral(".before-compositor");
    if (!existing.isEmpty() && !QFileInfo::exists(backup) && !writeAll(backup, existing.toUtf8()))
        return QObject::tr("Couldn't add Compositor to ChatGPT's settings.");
    if (!writeAll(config, addingCompositor(existing, helperProgram(), helperArguments()).toUtf8()))
        return QObject::tr("Couldn't add Compositor to ChatGPT's settings.");
    return {};
}

QString disconnectCodex()
{
    const QString config = codexFolder() + QStringLiteral("/config.toml");
    if (!QFileInfo::exists(config)) return {};
    if (!writeAll(config, (removingCompositor(QString::fromUtf8(readAll(config))) + QLatin1Char('\n')).toUtf8()))
        return QObject::tr("Couldn't take Compositor out of ChatGPT's settings.");
    return {};
}

bool claudeInstalled() { return QFileInfo(claudeFolder()).isDir(); }
bool claudeConnected() { return claudeConfigHasCompositor(readAll(claudeFolder() + QStringLiteral("/claude_desktop_config.json"))); }

QString connectClaude()
{
    if (!claudeInstalled()) return QObject::tr("Open Claude once first, so it makes its settings, then connect.");
    const QString config = claudeFolder() + QStringLiteral("/claude_desktop_config.json");
    const QByteArray updated = claudeConfigAdding(readAll(config), helperProgram(), helperArguments());
    if (updated.isEmpty() || !writeAll(config, updated)) return QObject::tr("Couldn't add Compositor to Claude's settings.");
    return {};
}

QString disconnectClaude()
{
    const QString config = claudeFolder() + QStringLiteral("/claude_desktop_config.json");
    if (!QFileInfo::exists(config)) return {};
    const QByteArray updated = claudeConfigRemoving(readAll(config));
    if (updated.isEmpty() || !writeAll(config, updated)) return QObject::tr("Couldn't take Compositor out of Claude's settings.");
    return {};
}

QString claudeCodeSetup()
{
    QStringList parts{QStringLiteral("claude mcp add --scope user compositor --"), shellQuoted(helperProgram())};
    for (const QString &argument : helperArguments()) parts << argument;
    return parts.join(QLatin1Char(' '));
}

bool isClaude(const QString &client)
{
    const QString name = client.toLower();
    return name.contains(QStringLiteral("claude")) && !name.contains(QStringLiteral("code"));
}

} // namespace connect
} // namespace compositor::mcp
