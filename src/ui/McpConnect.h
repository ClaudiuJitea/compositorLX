#pragma once

#include <QString>
#include <QStringList>

namespace compositor::mcp {

// Whether AI apps may use the editor (mac MCPAccess): asked the first time one tries, and then as Settings › General
// says.
enum class Access { Undecided, Allowed, Denied };
[[nodiscard]] Access access();
void setAccess(Access value);

// Settings' Connect buttons (mac MCPConnect, docs/mcp.md). On Linux nothing is sandboxed, so each one writes the AI
// app's own settings file directly:
// - ChatGPT (the Codex app and CLI): Compositor's section in ~/.codex/config.toml, a copy kept of it as it was.
// - Claude (the desktop app): Compositor among the MCP servers in ~/.config/Claude/claude_desktop_config.json.
// - Claude Code: a line to paste into a terminal.
namespace connect {

[[nodiscard]] QString codexFolder();
[[nodiscard]] QString claudeFolder();

// config.toml's text with Compositor's section (and any [mcp_servers.compositor.*] under it) taken out, every other line
// as it was; and with it put back at the end, starting `program` with `arguments`.
[[nodiscard]] QString removingCompositor(const QString &toml);
[[nodiscard]] QString addingCompositor(const QString &toml, const QString &program, const QStringList &arguments);
[[nodiscard]] bool tomlHasCompositor(const QString &toml);

// The JSON of Claude's settings with Compositor in (or out of) its mcpServers; empty if the text isn't a JSON object.
[[nodiscard]] QByteArray claudeConfigAdding(const QByteArray &json, const QString &program, const QStringList &arguments);
[[nodiscard]] QByteArray claudeConfigRemoving(const QByteArray &json);
[[nodiscard]] bool claudeConfigHasCompositor(const QByteArray &json);

// Each returns an error for the person, empty when it worked. Claude's and ChatGPT's folders are theirs to make: a
// missing one means the app was never opened here.
[[nodiscard]] bool codexInstalled();
[[nodiscard]] bool codexConnected();
QString connectCodex();
QString disconnectCodex();
[[nodiscard]] bool claudeInstalled();
[[nodiscard]] bool claudeConnected();
QString connectClaude();
QString disconnectClaude();
// The line Claude Code takes, quoted for a POSIX shell.
[[nodiscard]] QString claudeCodeSetup();

// Whether an AI app's name for itself is Claude's (the Claude app, not Claude Code).
[[nodiscard]] bool isClaude(const QString &client);

} // namespace connect
} // namespace compositor::mcp
