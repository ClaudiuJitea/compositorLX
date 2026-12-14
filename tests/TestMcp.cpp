// MCP control (mac 1.9.3): CompositorMCP's protocol and schema checks, EditorAutomation's tools in the window, and
// MCPConnect's settings edits (mac EditorAutomationTests, MCPConnectTests).

#include "core/EditorSession.h"
#include "ui/CanvasWidget.h"
#include "ui/MainWindow.h"
#include "ui/McpCompanion.h"
#include "ui/McpConnect.h"

#include <QAction>
#include <QAbstractButton>
#include <QMessageBox>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QStandardPaths>
#include <QTabBar>
#include <QTemporaryDir>
#include <QtTest>

using namespace compositor;

class TestMcp : public QObject {
    Q_OBJECT

    QJsonObject call(MainWindow &window, const QString &action, QJsonObject arguments = {}, const QString &input = {}, const QString &output = {})
    {
        QJsonObject request{{QStringLiteral("action"), action}, {QStringLiteral("arguments"), arguments}};
        if (!input.isEmpty()) request.insert(QStringLiteral("input"), input);
        if (!output.isEmpty()) request.insert(QStringLiteral("output"), output);
        return window.mcpPerform(request);
    }
    static QString error(const QJsonObject &reply) { return reply.value(QStringLiteral("error")).toString(); }
    static QJsonObject result(const QJsonObject &reply) { return reply.value(QStringLiteral("result")).toObject(); }

    const QString theirs = QStringLiteral("model = \"gpt-5\"\n\n[mcp_servers.other]\ncommand = \"other\"");

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("CompositorTests"));
        QCoreApplication::setApplicationName(QStringLiteral("McpTests"));
        QSettings().clear();
    }

    // ---- The companion (mac CompositorMCP main.swift) ---------------------------------------------------------------
    void theCompanionOffersThirtyTools()
    {
        QCOMPARE(mcp::tools().size(), 30);
        QString client;
        const auto reply = mcp::handle(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), 1},
                                                   {QStringLiteral("method"), QStringLiteral("initialize")},
                                                   {QStringLiteral("params"), QJsonObject{{QStringLiteral("protocolVersion"), QStringLiteral("2025-06-18")},
                                                                                          {QStringLiteral("clientInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("claude-ai")}}}}}},
                                       [](const QJsonObject &) { return QJsonObject(); }, client);
        QVERIFY(reply);
        QCOMPARE(client, QStringLiteral("claude-ai"));
        QCOMPARE(reply->value(QStringLiteral("result")).toObject().value(QStringLiteral("protocolVersion")).toString(), QStringLiteral("2025-06-18"));
        // A notification gets no answer; an unknown method is named.
        QVERIFY(!mcp::handle(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("method"), QStringLiteral("notifications/initialized")}},
                             [](const QJsonObject &) { return QJsonObject(); }, client));
        const auto unknown = mcp::handle(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), 2}, {QStringLiteral("method"), QStringLiteral("nope")}},
                                         [](const QJsonObject &) { return QJsonObject(); }, client);
        QCOMPARE(unknown->value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32601);
    }

    void argumentsAreCheckedBeforeTheEditorSeesThem()
    {
        bool reached = false;
        const mcp::Editor editor = [&reached](const QJsonObject &) { reached = true; return QJsonObject{{QStringLiteral("result"), QJsonObject()}}; };
        QString client;
        const auto callTool = [&](const QString &name, const QJsonObject &arguments) {
            return mcp::handle(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), 3}, {QStringLiteral("method"), QStringLiteral("tools/call")},
                                           {QStringLiteral("params"), QJsonObject{{QStringLiteral("name"), name}, {QStringLiteral("arguments"), arguments}}}},
                               editor, client)->value(QStringLiteral("result")).toObject();
        };
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(callTool(QStringLiteral("add_layer"), {{QStringLiteral("project_id"), id}, {QStringLiteral("color"), QStringLiteral("#ff0000")}}).value(QStringLiteral("isError")).toBool());
        QVERIFY(callTool(QStringLiteral("new_project"), {{QStringLiteral("width"), 0}, {QStringLiteral("height"), 10}}).value(QStringLiteral("isError")).toBool());
        QVERIFY(callTool(QStringLiteral("new_project"), {{QStringLiteral("width"), 1.5}, {QStringLiteral("height"), 10}}).value(QStringLiteral("isError")).toBool());
        QVERIFY(callTool(QStringLiteral("move_layer"), {{QStringLiteral("project_id"), id}, {QStringLiteral("layer_id"), id}, {QStringLiteral("direction"), QStringLiteral("left")}})
                    .value(QStringLiteral("isError")).toBool());
        QVERIFY(!reached);
        QVERIFY(!callTool(QStringLiteral("new_project"), {{QStringLiteral("width"), 10}, {QStringLiteral("height"), 10}}).value(QStringLiteral("isError")).toBool());
        QVERIFY(reached);
        // An export never goes over a file, and needs a folder that's there.
        QTemporaryDir dir;
        QFile existing(dir.filePath(QStringLiteral("taken.png"))); QVERIFY(existing.open(QIODevice::WriteOnly)); existing.close();
        QCOMPARE(mcp::prepare(QStringLiteral("export_png"), {{QStringLiteral("project_id"), id}, {QStringLiteral("path"), existing.fileName()}}, {}).error,
                 QStringLiteral("The destination already exists. Choose a new path."));
        QVERIFY(mcp::prepare(QStringLiteral("export_png"), {{QStringLiteral("project_id"), id}, {QStringLiteral("path"), dir.filePath(QStringLiteral("no/such.png"))}}, {}).error.contains(QStringLiteral("existing directory")));
        QVERIFY(mcp::prepare(QStringLiteral("save_project_copy"), {{QStringLiteral("project_id"), id}, {QStringLiteral("path"), dir.filePath(QStringLiteral("copy.png"))}}, {}).error.contains(QStringLiteral(".comp")));
        QCOMPARE(mcp::prepare(QStringLiteral("export_png"), {{QStringLiteral("project_id"), id}, {QStringLiteral("path"), dir.filePath(QStringLiteral("new.png"))}}, {})
                     .request.value(QStringLiteral("output")).toString(), dir.filePath(QStringLiteral("new.png")));
        QVERIFY(mcp::prepare(QStringLiteral("import_media"), {{QStringLiteral("project_id"), id}, {QStringLiteral("path"), dir.filePath(QStringLiteral("missing.png"))}}, {}).error.startsWith(QStringLiteral("No file at")));
    }

    // ---- The editor's side (mac EditorAutomation) ------------------------------------------------------------------
    void theEditorAsksFirstAndRemembers()
    {
        QSettings().clear();
        MainWindow window;
        QTimer::singleShot(0, &window, [&window] {
            auto *prompt = window.findChild<QMessageBox *>(QStringLiteral("mcpAccessPrompt"));
            QVERIFY(prompt);
            for (QAbstractButton *button : prompt->buttons()) if (button->text() == QStringLiteral("Don’t Allow")) button->click();
        });
        QVERIFY(error(call(window, QStringLiteral("list_projects"))).contains(QStringLiteral("MCP control is off")));
        QCOMPARE(mcp::access(), mcp::Access::Denied);
        // Asked once: now it just says no.
        QVERIFY(error(call(window, QStringLiteral("list_projects"))).contains(QStringLiteral("MCP control is off")));
    }

    void toolsEditTheProjectInTheWindow()
    {
        mcp::setAccess(mcp::Access::Allowed);
        MainWindow window;
        const QJsonObject created = result(call(window, QStringLiteral("new_project"), {{QStringLiteral("width"), 200}, {QStringLiteral("height"), 100}}));
        const QString project = created.value(QStringLiteral("id")).toString();
        QVERIFY(!project.isEmpty());
        QCOMPARE(created.value(QStringLiteral("canvas")).toObject().value(QStringLiteral("width")).toInt(), 200);
        const QJsonArray projects = result(call(window, QStringLiteral("list_projects"))).value(QStringLiteral("projects")).toArray();
        QVERIFY(std::any_of(projects.begin(), projects.end(), [&](const QJsonValue &p) { return p[QStringLiteral("id")].toString() == project && p[QStringLiteral("active")].toBool(); }));
        const QJsonObject id{{QStringLiteral("project_id"), project}};
        const auto with = [&id](QJsonObject more) { for (auto it = id.begin(); it != id.end(); ++it) more.insert(it.key(), it.value()); return more; };

        QJsonObject state = result(call(window, QStringLiteral("add_layer"), with({{QStringLiteral("name"), QStringLiteral("Ink")}})));
        const int layers = state.value(QStringLiteral("layers")).toArray().size();
        QCOMPARE(state.value(QStringLiteral("layers")).toArray().last()[QStringLiteral("name")].toString(), QStringLiteral("Ink"));
        QCOMPARE(window.session().history().undoName(), QStringLiteral("New Blank Layer"));

        state = result(call(window, QStringLiteral("brush_stroke"), with({{QStringLiteral("points"), QJsonArray{QJsonObject{{QStringLiteral("x"), 20}, {QStringLiteral("y"), 50}},
                                                                                                             QJsonObject{{QStringLiteral("x"), 180}, {QStringLiteral("y"), 50}}}},
                                                                     {QStringLiteral("diameter"), 12}, {QStringLiteral("hardness"), 1}, {QStringLiteral("opacity"), 1},
                                                                     {QStringLiteral("color"), QStringLiteral("#ff0000")}, {QStringLiteral("brush"), QStringLiteral("pen")}})));
        QVERIFY2(!state.isEmpty(), "the stroke painted");
        QCOMPARE(window.session().brushKind, EditorSession::BrushKind::Airbrush); // the person's brush is put back
        const Layer *ink = window.session().activeLayer();
        QVERIFY(ink && !ink->image.isNull());
        QVERIFY(qRed(ink->image.pixel(ink->image.width() / 2, ink->image.height() / 2)) > 200);

        state = result(call(window, QStringLiteral("add_text"), with({{QStringLiteral("text"), QStringLiteral("Hello")}, {QStringLiteral("x"), 10}, {QStringLiteral("y"), 10},
                                                                   {QStringLiteral("font_size"), 24}, {QStringLiteral("color"), QStringLiteral("#00ff00")}})));
        QCOMPARE(state.value(QStringLiteral("layers")).toArray().last()[QStringLiteral("kind")].toString(), QStringLiteral("text"));
        state = result(call(window, QStringLiteral("add_shape"), with({{QStringLiteral("kind"), QStringLiteral("ellipse")}, {QStringLiteral("x"), 5}, {QStringLiteral("y"), 5},
                                                                    {QStringLiteral("width"), 40}, {QStringLiteral("height"), 30}, {QStringLiteral("color"), QStringLiteral("#0000ff")}})));
        const QJsonObject shape = state.value(QStringLiteral("layers")).toArray().last().toObject();
        QCOMPARE(shape.value(QStringLiteral("kind")).toString(), QStringLiteral("shape"));
        QCOMPARE(state.value(QStringLiteral("layers")).toArray().size(), layers + 2);

        // One step to edit a layer's look and place.
        state = result(call(window, QStringLiteral("edit_layer"), with({{QStringLiteral("layer_id"), shape.value(QStringLiteral("id"))}, {QStringLiteral("opacity"), 0.5},
                                                                     {QStringLiteral("blend_mode"), QStringLiteral("Multiply")},
                                                                     {QStringLiteral("transform"), QJsonObject{{QStringLiteral("x"), 100}}}})));
        const QJsonObject edited = state.value(QStringLiteral("layers")).toArray().last().toObject();
        QCOMPARE(edited.value(QStringLiteral("opacity")).toDouble(), 0.5);
        QCOMPARE(edited.value(QStringLiteral("blend_mode")).toString(), QStringLiteral("Multiply"));
        QCOMPARE(edited.value(QStringLiteral("transform")).toObject().value(QStringLiteral("x")).toDouble(), 100.0);
        QCOMPARE(window.session().history().undoName(), QStringLiteral("Edit Layer"));
        QVERIFY(error(call(window, QStringLiteral("edit_layer"), with({{QStringLiteral("layer_id"), shape.value(QStringLiteral("id"))}, {QStringLiteral("blend_mode"), QStringLiteral("Loud")}})))
                    .contains(QStringLiteral("Blend mode")));

        // Adjustments: every setting shown, a few changed, a bad one named (mac mergedAdjustment tests).
        state = result(call(window, QStringLiteral("add_adjustment"), with({{QStringLiteral("kind"), QStringLiteral("Sharpen")}})));
        const QJsonObject sharpen = state.value(QStringLiteral("layers")).toArray().last().toObject();
        QVERIFY(sharpen.value(QStringLiteral("adjustment")).toObject().value(QStringLiteral("filterLayerSettings")).toObject().contains(QStringLiteral("sharpen")));
        state = result(call(window, QStringLiteral("set_adjustment"), with({{QStringLiteral("layer_id"), sharpen.value(QStringLiteral("id"))},
            {QStringLiteral("settings"), QJsonObject{{QStringLiteral("filterLayerSettings"), QJsonObject{{QStringLiteral("sharpen"), QJsonObject{{QStringLiteral("amount"), 200}, {QStringLiteral("radius"), 2.5}}}}}}}})));
        const QJsonObject sharpened = state.value(QStringLiteral("layers")).toArray().last()[QStringLiteral("adjustment")][QStringLiteral("filterLayerSettings")][QStringLiteral("sharpen")].toObject();
        QCOMPARE(sharpened.value(QStringLiteral("amount")).toDouble(), 200.0);
        QCOMPARE(sharpened.value(QStringLiteral("radius")).toDouble(), 2.5);
        QVERIFY(!error(call(window, QStringLiteral("set_adjustment"), with({{QStringLiteral("layer_id"), sharpen.value(QStringLiteral("id"))},
            {QStringLiteral("settings"), QJsonObject{{QStringLiteral("filterLayerSettings"), QJsonObject{{QStringLiteral("sharpen"), QJsonObject{{QStringLiteral("amount"), -50}}}}}}}}))).isEmpty());

        // Selections, preview and undo.
        QVERIFY(error(call(window, QStringLiteral("set_selection"), with({{QStringLiteral("mode"), QStringLiteral("rectangle")}, {QStringLiteral("x"), 10}, {QStringLiteral("y"), 10},
                                                                       {QStringLiteral("width"), 50}, {QStringLiteral("height"), 20}}))).isEmpty());
        QVERIFY(window.document()->selection.has_value());
        const QJsonObject preview = call(window, QStringLiteral("preview"), id);
        QImage image; QVERIFY(image.loadFromData(QByteArray::fromBase64(preview.value(QStringLiteral("image")).toString().toLatin1()), "PNG"));
        QCOMPARE(image.size(), QSize(200, 100));
        QCOMPARE(window.session().history().undoName(), QStringLiteral("Select Rectangle"));
        QVERIFY(error(call(window, QStringLiteral("undo"), id)).isEmpty());
        QVERIFY(!window.document()->selection.has_value());

        // Exports never go over a file.
        QTemporaryDir dir;
        const QString png = dir.filePath(QStringLiteral("out.png"));
        QVERIFY(error(call(window, QStringLiteral("export_png"), id, {}, png)).isEmpty());
        QVERIFY(QImage(png).size() == QSize(200, 100));
        QVERIFY(error(call(window, QStringLiteral("export_png"), id, {}, png)).contains(QStringLiteral("already exists")));
        const QString copy = dir.filePath(QStringLiteral("copy.comp"));
        QVERIFY(error(call(window, QStringLiteral("save_project_copy"), id, {}, copy)).isEmpty());
        QVERIFY(QFileInfo(copy + QStringLiteral("/manifest.json")).exists() || QFileInfo(copy).exists());
        QVERIFY(window.document()->projectPath.isEmpty()); // the tab stays as it was

        // Another tab: the first can't be edited until it's selected again.
        const QString other = result(call(window, QStringLiteral("new_project"), {{QStringLiteral("width"), 50}, {QStringLiteral("height"), 50}})).value(QStringLiteral("id")).toString();
        QVERIFY(other != project);
        QVERIFY(error(call(window, QStringLiteral("add_layer"), id)).contains(QStringLiteral("select_project")));
        QCOMPARE(result(call(window, QStringLiteral("select_project"), id)).value(QStringLiteral("id")).toString(), project);
        QVERIFY(error(call(window, QStringLiteral("add_layer"), id)).isEmpty());

        // Menu commands are there by name, and run once the request is answered.
        const QJsonArray commands = result(call(window, QStringLiteral("list_commands"), id)).value(QStringLiteral("commands")).toArray();
        QVERIFY(std::any_of(commands.begin(), commands.end(), [](const QJsonValue &c) { return c[QStringLiteral("id")].toString() == QStringLiteral("Layer › New Group"); })
                || std::any_of(commands.begin(), commands.end(), [](const QJsonValue &c) { return c[QStringLiteral("id")].toString().startsWith(QStringLiteral("Layer › ")); }));
        QVERIFY(std::any_of(commands.begin(), commands.end(), [](const QJsonValue &c) { return c[QStringLiteral("id")].toString() == QStringLiteral("Tools › Brush"); }));
        QVERIFY(error(call(window, QStringLiteral("run_command"), with({{QStringLiteral("command_id"), QStringLiteral("Tools › Brush")}}))).isEmpty());
        QCoreApplication::processEvents();
        QCOMPARE(window.canvas()->tool(), CanvasWidget::Tool::Brush);
        QVERIFY(error(call(window, QStringLiteral("run_command"), with({{QStringLiteral("command_id"), QStringLiteral("Nope › Nothing")}}))).contains(QStringLiteral("unavailable")));
    }

    // ---- Connecting AI apps (mac MCPConnectTests) -------------------------------------------------------------------
    void connectingAddsOnlyCompositorsSectionAndDisconnectingTakesItBackOut()
    {
        const QString helper = QStringLiteral("/opt/Compositor LX/compositor-lx");
        const QString connected = mcp::connect::addingCompositor(theirs, helper, {QStringLiteral("--mcp")});
        QVERIFY2(connected.startsWith(theirs), "their settings are untouched");
        QVERIFY(connected.contains(QStringLiteral("[mcp_servers.compositor]\ncommand = \"%1\"\nargs = [\"--mcp\"]").arg(helper)));
        QVERIFY(mcp::connect::tomlHasCompositor(connected) && !mcp::connect::tomlHasCompositor(theirs));
        const QString again = mcp::connect::addingCompositor(connected, QStringLiteral("/elsewhere"), {QStringLiteral("--mcp")});
        QCOMPARE(again.split(QStringLiteral("[mcp_servers.compositor]")).size(), 2);
        QVERIFY(!again.contains(helper));
        QCOMPARE(mcp::connect::removingCompositor(again), theirs);
        QVERIFY(mcp::connect::addingCompositor(QString(), helper, {}).startsWith(QStringLiteral("[mcp_servers.compositor]")));
    }

    void removingLeavesOtherServersAlone()
    {
        const QString text = theirs + QStringLiteral("\n\n[mcp_servers.compositor]\ncommand = \"x\"\n\n[mcp_servers.compositor.env]\nA = \"1\"\n\n[mcp_servers.compositorx]\ncommand = \"y\"");
        const QString removed = mcp::connect::removingCompositor(text);
        QVERIFY(!removed.contains(QStringLiteral("[mcp_servers.compositor]")) && !removed.contains(QStringLiteral("[mcp_servers.compositor.env]")));
        QVERIFY(removed.contains(QStringLiteral("[mcp_servers.compositorx]")) && removed.contains(QStringLiteral("[mcp_servers.other]")));
    }

    void connectingWritesTheSettingsAndKeepsABackup()
    {
        QTemporaryDir home;
        qputenv("HOME", home.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", (home.path() + QStringLiteral("/.config")).toUtf8());
        QVERIFY(!mcp::connect::connectCodex().isEmpty()); // no Codex settings yet
        QVERIFY(QDir(home.path()).mkpath(QStringLiteral(".codex")));
        QFile config(home.path() + QStringLiteral("/.codex/config.toml"));
        QVERIFY(config.open(QIODevice::WriteOnly)); config.write(theirs.toUtf8()); config.close();
        QVERIFY(mcp::connect::connectCodex().isEmpty());
        QVERIFY(mcp::connect::codexConnected());
        QFile backup(config.fileName() + QStringLiteral(".before-compositor"));
        QVERIFY(backup.open(QIODevice::ReadOnly)); QCOMPARE(QString::fromUtf8(backup.readAll()), theirs);
        QVERIFY(mcp::connect::disconnectCodex().isEmpty());
        QVERIFY(config.open(QIODevice::ReadOnly)); QCOMPARE(QString::fromUtf8(config.readAll()), theirs + QLatin1Char('\n')); config.close();

        // Claude's settings: Compositor among its servers, the others kept.
        QVERIFY(QDir(home.path()).mkpath(QStringLiteral(".config/Claude")));
        QFile claude(home.path() + QStringLiteral("/.config/Claude/claude_desktop_config.json"));
        QVERIFY(claude.open(QIODevice::WriteOnly));
        claude.write(R"({"mcpServers":{"other":{"command":"x"}},"theme":"dark"})"); claude.close();
        QVERIFY(mcp::connect::connectClaude().isEmpty());
        QVERIFY(mcp::connect::claudeConnected());
        QVERIFY(claude.open(QIODevice::ReadOnly));
        QJsonObject written = QJsonDocument::fromJson(claude.readAll()).object(); claude.close();
        QVERIFY(written.value(QStringLiteral("mcpServers")).toObject().contains(QStringLiteral("other")));
        QCOMPARE(written.value(QStringLiteral("mcpServers"))[QStringLiteral("compositor")][QStringLiteral("args")].toArray().first().toString(), QStringLiteral("--mcp"));
        QVERIFY(mcp::connect::disconnectClaude().isEmpty());
        QVERIFY(!mcp::connect::claudeConnected());
        QVERIFY(claude.open(QIODevice::ReadOnly));
        written = QJsonDocument::fromJson(claude.readAll()).object(); claude.close();
        QCOMPARE(written.value(QStringLiteral("theme")).toString(), QStringLiteral("dark"));
        QVERIFY(written.value(QStringLiteral("mcpServers")).toObject().contains(QStringLiteral("other")));
    }

    void claudeCodeTakesOneQuotedLine()
    {
        const QString line = mcp::connect::claudeCodeSetup();
        QVERIFY(line.startsWith(QStringLiteral("claude mcp add --scope user compositor -- '")));
        QVERIFY(line.endsWith(QStringLiteral("' --mcp")));
    }

    void onlyTheClaudeAppIsClaude()
    {
        QVERIFY(mcp::connect::isClaude(QStringLiteral("claude-ai")) && mcp::connect::isClaude(QStringLiteral("Claude")));
        QVERIFY(!mcp::connect::isClaude(QStringLiteral("claude-code")) && !mcp::connect::isClaude(QStringLiteral("codex-mcp-client")) && !mcp::connect::isClaude(QString()));
    }
};

QTEST_MAIN(TestMcp)
#include "TestMcp.moc"
