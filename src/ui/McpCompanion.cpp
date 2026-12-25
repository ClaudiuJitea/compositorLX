#include "ui/McpCompanion.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

namespace compositor::mcp {

namespace {

constexpr qsizetype limit = 256 * 1024;
const QStringList protocols = {QStringLiteral("2025-11-25"), QStringLiteral("2025-06-18"), QStringLiteral("2025-03-26"),
                               QStringLiteral("2024-11-05")};

QJsonObject type(const char *name) { return {{QStringLiteral("type"), QString::fromLatin1(name)}}; }
QJsonObject with(QJsonObject object, const QString &key, const QJsonValue &value) { object.insert(key, value); return object; }

const QJsonObject string = with(type("string"), QStringLiteral("minLength"), 1);
const QJsonObject uuid = with(type("string"), QStringLiteral("format"), QStringLiteral("uuid"));
const QJsonObject number = type("number");
const QJsonObject boolean = type("boolean");
const QJsonObject dimension = with(with(type("integer"), QStringLiteral("minimum"), 1), QStringLiteral("maximum"), 30000);
QJsonObject oneOf(const QStringList &options) { return {{QStringLiteral("enum"), QJsonArray::fromStringList(options)}}; }
QJsonObject range(const char *kind, double low, double high)
{
    return with(with(type(kind), QStringLiteral("minimum"), low), QStringLiteral("maximum"), high);
}

using Fields = QVector<QPair<QString, QJsonObject>>;

QJsonArray makeTools()
{
    QJsonArray list;
    // A tool: `required` and `optional` arguments in order; the editing ones take the active project's ID first.
    const auto tool = [&list](const char *name, const QString &description, const Fields &required = {}, const Fields &optional = {},
                              bool active = true, bool readOnly = false) {
        QJsonArray names; QJsonObject properties;
        if (active) { names.append(QStringLiteral("project_id")); properties.insert(QStringLiteral("project_id"), uuid); }
        for (const auto &[key, schema] : required) { names.append(key); properties.insert(key, schema); }
        for (const auto &[key, schema] : optional) properties.insert(key, schema);
        list.append(QJsonObject{
            {QStringLiteral("name"), QString::fromLatin1(name)}, {QStringLiteral("description"), description},
            {QStringLiteral("inputSchema"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}, {QStringLiteral("properties"), properties},
                                                        {QStringLiteral("required"), names}, {QStringLiteral("additionalProperties"), false}}},
            {QStringLiteral("annotations"), QJsonObject{{QStringLiteral("readOnlyHint"), readOnly}, {QStringLiteral("openWorldHint"), false}}}});
    };
    const QJsonObject transform{{QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), QJsonObject{{QStringLiteral("x"), number}, {QStringLiteral("y"), number}, {QStringLiteral("width"), number},
                                                   {QStringLiteral("height"), number}, {QStringLiteral("rotation"), number},
                                                   {QStringLiteral("flip_x"), boolean}, {QStringLiteral("flip_y"), boolean}}},
        {QStringLiteral("additionalProperties"), false}};
    const QJsonObject raw{{QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), QJsonObject{{QStringLiteral("exposure"), range("number", -3, 3)}, {QStringLiteral("temperature"), range("number", 2000, 12000)},
                                                   {QStringLiteral("tint"), range("number", -150, 150)}, {QStringLiteral("boost"), range("number", 0, 1)},
                                                   {QStringLiteral("noise_reduction"), range("number", 0, 1)}, {QStringLiteral("lens_correction"), boolean},
                                                   {QStringLiteral("highlight_recovery"), boolean}}},
        {QStringLiteral("additionalProperties"), false}};
    const QJsonObject point{{QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"), QJsonObject{{QStringLiteral("x"), number}, {QStringLiteral("y"), number}}},
        {QStringLiteral("required"), QJsonArray{QStringLiteral("x"), QStringLiteral("y")}}, {QStringLiteral("additionalProperties"), false}};

    tool("list_projects", QStringLiteral("List live Compositor tabs and identify the active one."), {}, {}, false, true);
    tool("new_project", QStringLiteral("Create a blank canvas in a new tab. Returns its project ID and layer IDs."),
         {{QStringLiteral("width"), dimension}, {QStringLiteral("height"), dimension}}, {}, false);
    tool("open_project", QStringLiteral("Open a local .comp project in its own tab."), {{QStringLiteral("path"), string}}, {}, false);
    tool("select_project", QStringLiteral("Switch to an existing tab from list_projects."), {{QStringLiteral("project_id"), uuid}}, {}, false);
    tool("get_project", QStringLiteral("Inspect the active project. Layer order is bottom to top. Returns IDs, layer metadata, "
                                       "current adjustment settings and the supported blend and adjustment names."), {}, {}, true, true);
    tool("list_commands", QStringLiteral("Discover the editor’s available menus and tool commands with their current enabled state."),
         {}, {}, true, true);
    tool("run_command", QStringLiteral("Invoke a native editor command by its ID from list_commands. A command that opens a panel or "
                                       "dialog brings Compositor forward for the person to finish it."), {{QStringLiteral("command_id"), string}});
    tool("preview", QStringLiteral("Render a flattened PNG preview of the active project, up to 960 pixels on its longer side."), {}, {}, true, true);
    tool("import_media", QStringLiteral("Import a local image, GIF, or movie into the active project as a layer. Movie layers link to "
                                        "the original file. For RAW files, pass raw to develop without a dialog using as-shot settings plus any overrides "
                                        "(exposure in EV, temperature in Kelvin). Use {} for as-shot. Otherwise RAW and Photoshop imports may need "
                                        "interaction in the app."), {{QStringLiteral("path"), string}}, {{QStringLiteral("raw"), raw}});
    tool("save_project", QStringLiteral("Save an already named project to its current .comp file."));
    tool("save_project_copy", QStringLiteral("Write a .comp copy to a new local path, leaving the open tab attached to its current file."),
         {{QStringLiteral("path"), string}});
    tool("export_png", QStringLiteral("Export the full canvas as a flattened PNG to a new local path."), {{QStringLiteral("path"), string}});
    tool("add_layer", QStringLiteral("Add a blank pixel layer or group above the selection."), {},
         {{QStringLiteral("kind"), oneOf({QStringLiteral("pixel"), QStringLiteral("group")})}, {QStringLiteral("name"), string}});
    tool("add_text", QStringLiteral("Create an editable text layer. Position is the layer’s top-left corner in canvas pixels."),
         {{QStringLiteral("text"), string}, {QStringLiteral("x"), number}, {QStringLiteral("y"), number},
          {QStringLiteral("font_size"), range("number", 1, 2000)}, {QStringLiteral("color"), string}},
         {{QStringLiteral("font"), string}});
    tool("add_shape", QStringLiteral("Create an editable rectangle or ellipse in canvas pixels."),
         {{QStringLiteral("kind"), oneOf({QStringLiteral("rectangle"), QStringLiteral("ellipse")})}, {QStringLiteral("x"), number},
          {QStringLiteral("y"), number}, {QStringLiteral("width"), dimension}, {QStringLiteral("height"), dimension}, {QStringLiteral("color"), string}});
    tool("select_layer", QStringLiteral("Select a layer by its ID."), {{QStringLiteral("layer_id"), uuid}});
    tool("edit_layer", QStringLiteral("Edit layer appearance and placement in one undo step. Transform coordinates and unrotated "
                                      "dimensions use canvas pixels, with a top-left origin. Rotation is clockwise in degrees."),
         {{QStringLiteral("layer_id"), uuid}},
         {{QStringLiteral("name"), string}, {QStringLiteral("visible"), boolean}, {QStringLiteral("opacity"), range("number", 0, 1)},
          {QStringLiteral("blend_mode"), string}, {QStringLiteral("transform"), transform}});
    tool("duplicate_layer", QStringLiteral("Duplicate a layer using the editor's native duplication rules."), {{QStringLiteral("layer_id"), uuid}});
    tool("move_layer", QStringLiteral("Move a layer one position up or down among its siblings."),
         {{QStringLiteral("layer_id"), uuid}, {QStringLiteral("direction"), oneOf({QStringLiteral("up"), QStringLiteral("down")})}});
    tool("delete_layer", QStringLiteral("Delete a layer as an undoable edit. Groups and live mask sources are handled in the editor."),
         {{QStringLiteral("layer_id"), uuid}});
    tool("add_adjustment", QStringLiteral("Add a non-destructive adjustment or filter layer, using a kind from get_project."),
         {{QStringLiteral("kind"), string}});
    tool("set_adjustment", QStringLiteral("Update fields on a native adjustment layer. Read the existing settings with get_project."),
         {{QStringLiteral("layer_id"), uuid}, {QStringLiteral("settings"), type("object")}});
    tool("add_mask", QStringLiteral("Add a layer mask using the current selection, or fill it to reveal or hide the whole layer."), {},
         {{QStringLiteral("reveal"), boolean}});
    tool("set_selection", QStringLiteral("Select all, deselect, or select a rectangle using canvas pixel coordinates."),
         {{QStringLiteral("mode"), oneOf({QStringLiteral("all"), QStringLiteral("none"), QStringLiteral("rectangle")})}},
         {{QStringLiteral("x"), number}, {QStringLiteral("y"), number}, {QStringLiteral("width"), number}, {QStringLiteral("height"), number}});
    tool("invert_pixels", QStringLiteral("Invert the active layer's pixels within the current selection."));
    tool("brush_stroke", QStringLiteral("Paint an undoable stroke using canvas pixel coordinates. The points are in drawing order. The brush is the "
                                        "soft airbrush (hardness firms it up), a pen that lays tapered ink, or a pencil with paper grain; hardness is "
                                        "for the airbrush only."),
         {{QStringLiteral("points"), QJsonObject{{QStringLiteral("type"), QStringLiteral("array")}, {QStringLiteral("minItems"), 1},
                                                 {QStringLiteral("maxItems"), 256}, {QStringLiteral("items"), point}}},
          {QStringLiteral("diameter"), range("number", 1, 2000)}, {QStringLiteral("hardness"), range("number", 0, 1)},
          {QStringLiteral("opacity"), range("number", 0.01, 1)}, {QStringLiteral("color"), string}},
         {{QStringLiteral("brush"), oneOf({QStringLiteral("airbrush"), QStringLiteral("pen"), QStringLiteral("pencil")})}});
    tool("select_gif_frame", QStringLiteral("Show a GIF frame by one-based position in the filmstrip."),
         {{QStringLiteral("frame"), with(type("integer"), QStringLiteral("minimum"), 1)}});
    tool("set_gif_delay", QStringLiteral("Set a uniform GIF frame delay in milliseconds, or pass null to restore original timing."),
         {{QStringLiteral("milliseconds"), QJsonObject{{QStringLiteral("type"), QJsonArray{QStringLiteral("number"), QStringLiteral("null")}},
                                                       {QStringLiteral("minimum"), 20}, {QStringLiteral("maximum"), 655350}}}});
    tool("undo", QStringLiteral("Undo the last edit in the active project."));
    tool("redo", QStringLiteral("Redo the last undone edit in the active project."));
    return list;
}

std::optional<QJsonObject> schemaOf(const QString &name)
{
    for (const QJsonValue &entry : tools())
        if (entry[QStringLiteral("name")].toString() == name) return entry[QStringLiteral("inputSchema")].toObject();
    return std::nullopt;
}

QString displayPath(const QString &path) { return QDir::toNativeSeparators(path); }

QString expandedTilde(const QString &path)
{
    if (path == QStringLiteral("~")) return QDir::homePath();
    if (path.startsWith(QStringLiteral("~/"))) return QDir::homePath() + path.mid(1);
    return path;
}

} // namespace

QString socketPath()
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    QFileInfo folder(runtime);
    if (!runtime.isEmpty() && folder.isDir() && folder.ownerId() == ::getuid()) return runtime + QStringLiteral("/compositor-lx-mcp.sock");
    const QString fallback = QStringLiteral("/tmp/compositor-lx-mcp-%1").arg(::getuid());
    const QByteArray folderName = QFile::encodeName(fallback);
    ::mkdir(folderName.constData(), 0700);
    // Only a folder this user made and no one else can enter: one made by anyone else could catch the requests.
    struct stat info {};
    if (::lstat(folderName.constData(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != ::getuid() || (info.st_mode & 077) != 0) return {};
    return fallback + QStringLiteral("/compositor-lx-mcp.sock");
}

QString helperProgram()
{
    // An AppImage runs from a folder that's gone when it quits: the AppImage file is what stays.
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    if (!appImage.isEmpty() && QFileInfo(appImage).isFile()) return appImage;
    return QCoreApplication::applicationFilePath();
}

QStringList helperArguments() { return {QStringLiteral("--mcp")}; }

const QJsonArray &tools()
{
    static const QJsonArray list = makeTools();
    return list;
}

QString validate(const QJsonValue &value, const QJsonObject &schema, const QString &label)
{
    QStringList kinds;
    const QJsonValue declared = schema.value(QStringLiteral("type"));
    if (declared.isString()) kinds << declared.toString();
    for (const QJsonValue &kind : declared.toArray()) kinds << kind.toString();
    const auto matches = [&value](const QString &kind) {
        if (kind == QLatin1String("object")) return value.isObject();
        if (kind == QLatin1String("string")) return value.isString();
        if (kind == QLatin1String("number")) return value.isDouble() && std::isfinite(value.toDouble());
        if (kind == QLatin1String("integer")) return value.isDouble() && std::isfinite(value.toDouble()) && value.toDouble() == std::round(value.toDouble());
        if (kind == QLatin1String("boolean")) return value.isBool();
        if (kind == QLatin1String("null")) return value.isNull();
        if (kind == QLatin1String("array")) return value.isArray();
        return false;
    };
    const QString invalid = QStringLiteral("Invalid %1.").arg(label);
    if (!kinds.isEmpty() && std::none_of(kinds.begin(), kinds.end(), matches)) return invalid;
    if (schema.contains(QStringLiteral("enum"))
        && (!value.isString() || !schema.value(QStringLiteral("enum")).toArray().contains(value))) return invalid;
    if (value.isObject()) {
        const QJsonObject object = value.toObject(), properties = schema.value(QStringLiteral("properties")).toObject();
        for (const QJsonValue &required : schema.value(QStringLiteral("required")).toArray())
            if (!object.contains(required.toString())) return QStringLiteral("Missing required fields in %1.").arg(label);
        if (schema.value(QStringLiteral("additionalProperties")) == QJsonValue(false))
            for (auto it = object.begin(); it != object.end(); ++it)
                if (!properties.contains(it.key())) return QStringLiteral("Unexpected field %1.%2.").arg(label, it.key());
        for (auto it = object.begin(); it != object.end(); ++it)
            if (properties.value(it.key()).isObject())
                if (QString problem = validate(it.value(), properties.value(it.key()).toObject(), label + QLatin1Char('.') + it.key()); !problem.isEmpty()) return problem;
    }
    if (value.isArray() && schema.value(QStringLiteral("items")).isObject()) {
        const QJsonArray array = value.toArray();
        if (array.size() < schema.value(QStringLiteral("minItems")).toInt(0) || array.size() > schema.value(QStringLiteral("maxItems")).toInt(int(limit)))
            return invalid;
        for (const QJsonValue &item : array)
            if (QString problem = validate(item, schema.value(QStringLiteral("items")).toObject(), label); !problem.isEmpty()) return problem;
    }
    if (value.isString() && value.toString().size() < schema.value(QStringLiteral("minLength")).toInt(0)) return invalid;
    if (value.isDouble()) {
        const double amount = value.toDouble();
        const double low = schema.value(QStringLiteral("minimum")).toDouble(-1e12), high = schema.value(QStringLiteral("maximum")).toDouble(1e12);
        if (std::abs(amount) > 1e12 || amount < low || amount > high) return invalid;
    }
    return {};
}

Prepared prepare(const QString &name, const QJsonObject &given, const QString &client)
{
    const std::optional<QJsonObject> schema = schemaOf(name);
    if (!schema) return {{}, QStringLiteral("Unknown Compositor tool.")};
    if (QString problem = validate(given, *schema, QStringLiteral("arguments")); !problem.isEmpty()) return {{}, problem};
    QJsonObject arguments = given, request{{QStringLiteral("action"), name}};
    if (name == QLatin1String("open_project") || name == QLatin1String("import_media")) {
        const QString expanded = expandedTilde(arguments.take(QStringLiteral("path")).toString());
        const QFileInfo info(expanded);
        const QString real = info.canonicalFilePath();
        if (real.isEmpty() || !QFileInfo::exists(real)) return {{}, QStringLiteral("No file at %1.").arg(displayPath(QFileInfo(expanded).absoluteFilePath()))};
        if (name == QLatin1String("import_media") && QFileInfo(real).isDir()) return {{}, QStringLiteral("Import requires one regular file.")};
        request.insert(QStringLiteral("input"), real);
    }
    if (name == QLatin1String("save_project_copy") || name == QLatin1String("export_png")) {
        const QString path = QDir::cleanPath(QFileInfo(expandedTilde(arguments.take(QStringLiteral("path")).toString())).absoluteFilePath());
        const QString suffix = name == QLatin1String("save_project_copy") ? QStringLiteral("comp") : QStringLiteral("png");
        const QFileInfo destination(path);
        if (destination.suffix().compare(suffix, Qt::CaseInsensitive) != 0 || !QFileInfo(destination.absolutePath()).isDir())
            return {{}, QStringLiteral("Choose a .%1 path inside an existing directory.").arg(suffix)};
        if (destination.exists() || destination.isSymLink()) return {{}, QStringLiteral("The destination already exists. Choose a new path.")};
        request.insert(QStringLiteral("output"), path);
    }
    request.insert(QStringLiteral("arguments"), arguments);
    if (!client.isEmpty()) request.insert(QStringLiteral("client"), client);
    if (QJsonDocument(request).toJson(QJsonDocument::Compact).size() > limit) return {{}, QStringLiteral("Compositor request is too large.")};
    return {request, {}};
}

std::optional<QJsonObject> handle(const QJsonValue &message, const Editor &editor, QString &client)
{
    const auto failure = [](const QJsonValue &id, int code, const QString &text) {
        return QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), code}, {QStringLiteral("message"), text}}}};
    };
    const QJsonObject request = message.toObject();
    if (!message.isObject() || request.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0") || !request.value(QStringLiteral("method")).isString())
        return failure(QJsonValue::Null, -32600, QStringLiteral("Invalid request"));
    // A notification gets no answer.
    if (!request.contains(QStringLiteral("id"))) return std::nullopt;
    const QJsonValue id = request.value(QStringLiteral("id"));
    const QJsonValue paramsValue = request.value(QStringLiteral("params"));
    if (!paramsValue.isUndefined() && !paramsValue.isObject()) return failure(id, -32602, QStringLiteral("Invalid params"));
    const QJsonObject params = paramsValue.toObject();
    const QString method = request.value(QStringLiteral("method")).toString();
    QJsonObject result;
    if (method == QLatin1String("initialize")) {
        client = params.value(QStringLiteral("clientInfo")).toObject().value(QStringLiteral("name")).toString();
        const QString asked = params.value(QStringLiteral("protocolVersion")).toString();
        result = {{QStringLiteral("protocolVersion"), protocols.contains(asked) ? asked : protocols.first()},
                  {QStringLiteral("capabilities"), QJsonObject{{QStringLiteral("tools"), QJsonObject{}}}},
                  {QStringLiteral("serverInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("compositor")}, {QStringLiteral("version"), QStringLiteral("1.0.0")}}},
                  {QStringLiteral("instructions"), QStringLiteral("Start with list_projects. Tools that edit require the active project ID. "
                                                                  "Use preview to inspect the canvas and undo to reverse edits.")}};
    } else if (method == QLatin1String("ping")) {
    } else if (method == QLatin1String("tools/list")) {
        result = {{QStringLiteral("tools"), tools()}};
    } else if (method == QLatin1String("tools/call")) {
        const auto error = [](const QString &text) {
            return QJsonObject{{QStringLiteral("isError"), true},
                               {QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}}}}};
        };
        const QString name = params.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) result = error(QStringLiteral("Missing tool name."));
        else if (Prepared prepared = prepare(name, params.value(QStringLiteral("arguments")).toObject(), client); !prepared.error.isEmpty()) result = error(prepared.error);
        else {
            const QJsonObject reply = editor(prepared.request);
            if (reply.contains(QStringLiteral("error"))) result = error(reply.value(QStringLiteral("error")).toString());
            else if (reply.contains(QStringLiteral("image")))
                result = {{QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("image")}, {QStringLiteral("mimeType"), QStringLiteral("image/png")},
                                                                             {QStringLiteral("data"), reply.value(QStringLiteral("image"))}}}}};
            else {
                const QJsonObject value = reply.value(QStringLiteral("result")).toObject();
                result = {{QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                                             {QStringLiteral("text"), QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact))}}}},
                          {QStringLiteral("structuredContent"), value}};
            }
        }
    } else {
        return failure(id, -32601, QStringLiteral("Method not found"));
    }
    return QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("result"), result}};
}

QJsonObject sendToEditor(const QJsonObject &request, double timeout, const QString &program)
{
    const auto error = [](const QString &text) { return QJsonObject{{QStringLiteral("error"), text}}; };
    const QString path = socketPath();
    if (path.isEmpty()) return error(QStringLiteral("The MCP folder in /tmp must be a private directory owned by the current user."));
    QLocalSocket socket;
    QElapsedTimer clock; clock.start();
    const qint64 budget = qint64(timeout * 1000);
    socket.connectToServer(path);
    if (!socket.waitForConnected(1000)) {
        // Not running: start it, quietly, its output kept off this program's (which is the AI app's channel).
        QProcess editor;
        editor.setProgram(program.isEmpty() ? helperProgram() : program);
        editor.setStandardInputFile(QProcess::nullDevice());
        editor.setStandardOutputFile(QProcess::nullDevice());
        editor.setStandardErrorFile(QProcess::nullDevice());
        if (!editor.startDetached()) return error(QStringLiteral("Couldn’t start Compositor."));
        while (true) {
            socket.abort();
            socket.connectToServer(path);
            if (socket.waitForConnected(500)) break;
            if (clock.elapsed() > std::min<qint64>(budget, 60000)) return error(QStringLiteral("Compositor didn’t start. Open it, then try again."));
            QThread::msleep(250);
        }
    }
    // The editor says when it takes the request, then answers it.
    QJsonObject asked = request;
    asked.insert(QStringLiteral("acknowledge"), true);
    socket.write(QJsonDocument(asked).toJson(QJsonDocument::Compact) + '\n');
    socket.flush();
    static const QByteArray acknowledgement = QByteArrayLiteral("{\"taken\":true}\n");
    bool taken = false;
    QByteArray reply;
    while (true) {
        if (!taken && reply.startsWith(acknowledgement)) { taken = true; reply.remove(0, acknowledgement.size()); }
        if (reply.endsWith('\n')) break;
        const qint64 left = budget - clock.elapsed();
        if (left <= 0) break;
        if (socket.bytesAvailable() == 0 && !socket.waitForReadyRead(int(std::min<qint64>(left, 1000)))) {
            if (socket.state() != QLocalSocket::ConnectedState) break;
            continue;
        }
        reply += socket.readAll();
    }
    if (!reply.endsWith('\n'))
        return error(taken ? QStringLiteral("Compositor took the request but didn’t answer in time. Check for an open dialog, and inspect the "
                                            "project before retrying an edit.")
                           : QStringLiteral("Compositor didn’t pick up the request, so nothing was changed. Check that it’s running and up to "
                                            "date, then try again."));
    const QJsonDocument parsed = QJsonDocument::fromJson(reply);
    if (!parsed.isObject()) return error(QStringLiteral("Compositor's reply couldn't be read."));
    return parsed.object();
}

int runCompanion(const QStringList &arguments)
{
    QString program;
    double timeout = 90;
    for (int i = 0; i < arguments.size(); ++i) {
        if (arguments[i] == QLatin1String("--app") && i + 1 < arguments.size()) program = arguments[++i];
        else if (arguments[i] == QLatin1String("--timeout") && i + 1 < arguments.size()) {
            bool ok = false; const double seconds = arguments[++i].toDouble(&ok);
            if (ok && seconds >= 5 && seconds <= 300) timeout = seconds;
        }
    }
    QString client;
    const Editor editor = [&](const QJsonObject &request) { return sendToEditor(request, timeout, program); };
    std::string line;
    while (std::getline(std::cin, line)) {
        const QByteArray text = QByteArray::fromStdString(line).trimmed();
        if (text.isEmpty()) continue;
        std::optional<QJsonObject> response;
        if (text.size() > limit) {
            response = QJsonObject{{QStringLiteral("id"), QJsonValue::Null},
                                   {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), -32600}, {QStringLiteral("message"), QStringLiteral("Request too large")}}}};
        } else {
            QJsonParseError error;
            const QJsonDocument parsed = QJsonDocument::fromJson(text, &error);
            if (error.error != QJsonParseError::NoError)
                response = QJsonObject{{QStringLiteral("id"), QJsonValue::Null},
                                       {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), -32700}, {QStringLiteral("message"), QStringLiteral("Parse error")}}}};
            else response = handle(parsed.isObject() ? QJsonValue(parsed.object()) : QJsonValue(parsed.array()), editor, client);
        }
        if (!response) continue;
        response->insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
        const QByteArray out = QJsonDocument(*response).toJson(QJsonDocument::Compact) + '\n';
        std::fwrite(out.constData(), 1, size_t(out.size()), stdout);
        std::fflush(stdout);
    }
    return 0;
}

} // namespace compositor::mcp
