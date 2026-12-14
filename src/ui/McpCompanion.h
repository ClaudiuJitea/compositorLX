#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace compositor::mcp {

// Compositor's MCP server (mac 1.9.3 CompositorMCP): `compositor-lx --mcp`, which an AI app starts and talks to over
// stdin and stdout (JSON-RPC, one message a line). Each tool call it checks against the tool's schema, then hands to the
// running editor over a socket only this user can open, starting the editor if it isn't running; the editor does the
// work in the window the person sees, in its undo history (MainWindowMcp.cpp).

// The editor's socket: in the user's runtime folder, else in a private folder in /tmp (empty if that folder isn't this
// user's alone).
[[nodiscard]] QString socketPath();
// What an AI app is set up to start: this program (the AppImage itself when run from one) with `--mcp`.
[[nodiscard]] QString helperProgram();
[[nodiscard]] QStringList helperArguments();

// The tools, as tools/list gives them, in order.
[[nodiscard]] const QJsonArray &tools();
// Why `value` doesn't fit `schema` (empty when it does); `label` names it in the message.
[[nodiscard]] QString validate(const QJsonValue &value, const QJsonObject &schema, const QString &label);

// Sends one request to the editor and waits for its answer: {"result": …}, {"image": base64 PNG} or {"error": text}.
using Editor = std::function<QJsonObject(const QJsonObject &request)>;
// Prepares a tool call for the editor: checks its arguments and paths. The request, or an error.
struct Prepared { QJsonObject request; QString error; };
[[nodiscard]] Prepared prepare(const QString &tool, const QJsonObject &arguments, const QString &client);
// One JSON-RPC message, answered (nothing for a notification). `client` holds the AI app's name from its hello.
[[nodiscard]] std::optional<QJsonObject> handle(const QJsonValue &message, const Editor &editor, QString &client);

// The editor over its socket, started if it isn't running; `timeout` in seconds.
[[nodiscard]] QJsonObject sendToEditor(const QJsonObject &request, double timeout, const QString &program = {});

// `compositor-lx --mcp [--app PATH] [--timeout SECONDS]`: serves stdin and stdout until stdin closes.
int runCompanion(const QStringList &arguments);

} // namespace compositor::mcp
