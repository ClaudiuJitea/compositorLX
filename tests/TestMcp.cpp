// MCP control (mac 1.9.3): CompositorMCP's protocol and schema checks, EditorAutomation's tools in the window, and
// MCPConnect's settings edits (mac EditorAutomationTests, MCPConnectTests).

#include "core/EditorSession.h"
#include "rendering/DeepImage.h"
#include "ui/CanvasWidget.h"
#include "ui/MainWindow.h"
#include "ui/McpCompanion.h"
#include "ui/McpConnect.h"
#include "ui/RawDevelopDialog.h"

#include <QAction>
#include <QAbstractButton>
#include <QMessageBox>
#include <QDialog>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QStandardPaths>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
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

    // RAW files without the Develop dialog (mac 5aa5fd5, EditorAutomationTests).
    void rawFilesAreDevelopedUnattended()
    {
        mcp::setAccess(mcp::Access::Allowed);
        const QString photo = QStringLiteral(FIXTURES_DIR "/raw/sample.kdc");
        MainWindow window;
        QTemporaryDir dir;
        const QString png = dir.filePath(QStringLiteral("plain.png"));
        QImage plain(8, 8, QImage::Format_ARGB32); plain.fill(Qt::red);
        QVERIFY(plain.save(png));
        const QString project = result(call(window, QStringLiteral("new_project"), {{QStringLiteral("width"), 256}, {QStringLiteral("height"), 256}})).value(QStringLiteral("id")).toString();
        const auto import = [&](const QString &file, const QJsonValue &raw) {
            return call(window, QStringLiteral("import_media"), {{QStringLiteral("project_id"), project}, {QStringLiteral("raw"), raw}}, file);
        };
        // The Develop dialog would wait for an answer: it may not open.
        int dialogs = 0;
        QTimer watch;
        connect(&watch, &QTimer::timeout, &window, [&] { if (auto *open = dynamic_cast<RawDevelopDialog *>(QApplication::activeModalWidget())) { ++dialogs; open->reject(); } });
        watch.start(50);
        const int before = window.session().history().undoCount();
        QJsonObject reply = import(photo, QJsonObject());
        QVERIFY2(error(reply).isEmpty(), qPrintable(error(reply)));
        QCOMPARE(result(reply).value(QStringLiteral("layers")).toArray().size(), 1);
        const QImage asShot = window.session().activeLayer()->image;
        QVERIFY(DeepImage::isDeep(asShot) && !DeepImage::isHDR(asShot));
        reply = import(photo, QJsonObject{{QStringLiteral("exposure"), 1}});
        QVERIFY2(error(reply).isEmpty(), qPrintable(error(reply)));
        const QImage brighter = window.session().activeLayer()->image;
        QCOMPARE(brighter.size(), asShot.size());
        QVERIFY(brighter != asShot);
        QCOMPARE(window.session().history().undoCount(), before + 2);
        // Each wrong field is named, and nothing is added.
        const QPair<QString, QJsonValue> wrong[] = {{QStringLiteral("unknown"), 1}, {QStringLiteral("exposure"), true}, {QStringLiteral("temperature"), 1999}, {QStringLiteral("boost"), 1.1},
                                                    {QStringLiteral("tint"), QStringLiteral("5")}, {QStringLiteral("lens_correction"), 1}, {QStringLiteral("highlight_recovery"), 1}};
        for (const auto &[key, value] : wrong) {
            const QString said = error(import(photo, QJsonObject{{key, value}}));
            QVERIFY2(said.contains(QStringLiteral("raw.") + key), qPrintable(key + QStringLiteral(": ") + said));
        }
        QVERIFY(!error(import(photo, QJsonValue::Null)).isEmpty());
        QVERIFY(!error(import(png, QJsonObject())).isEmpty());
        QCOMPARE(window.session().history().undoCount(), before + 2);
        QCOMPARE(dialogs, 0);
        // Without `raw`, the dialog opens for the person at the app.
        call(window, QStringLiteral("import_media"), {{QStringLiteral("project_id"), project}}, photo);
        QCOMPARE(dialogs, 1);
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

    // mac b869f87 EditorAutomationTests: every kind's own settings shown, partial nested updates, the bad field named;
    // and what macOS's decoder refuses or drops (a wrong type, an unknown key) isn't stored for the file to carry.
    void adjustmentSettingsAreShownMergedAndCheckedAsMacOSDoes()
    {
        mcp::setAccess(mcp::Access::Allowed);
        MainWindow window;
        const QString project = result(call(window, QStringLiteral("new_project"), {{QStringLiteral("width"), 120}, {QStringLiteral("height"), 80}})).value(QStringLiteral("id")).toString();
        const auto with = [&project](QJsonObject more) { more.insert(QStringLiteral("project_id"), project); return more; };
        const auto add = [&](const QString &kind) {
            const QJsonObject state = result(call(window, QStringLiteral("add_adjustment"), with({{QStringLiteral("kind"), kind}})));
            return state.value(QStringLiteral("layers")).toArray().last().toObject();
        };
        const auto set = [&](const QJsonObject &layer, const QJsonObject &settings) {
            return call(window, QStringLiteral("set_adjustment"), with({{QStringLiteral("layer_id"), layer.value(QStringLiteral("id"))}, {QStringLiteral("settings"), settings}}));
        };

        // populatedAdjustmentExposesKindSpecificSettings, and the kinds macOS fills that LX had left out.
        const QJsonObject exposure = add(QStringLiteral("Exposure"));
        QVERIFY(exposure[QStringLiteral("adjustment")][QStringLiteral("exposureSettings")].isObject());
        for (const auto &[kind, nested] : {std::pair{QStringLiteral("Sharpen"), QStringLiteral("sharpen")}, std::pair{QStringLiteral("Vignette"), QStringLiteral("vignette")},
                                           std::pair{QStringLiteral("Reduce Noise"), QStringLiteral("reduceNoise")}})
            QVERIFY2(add(kind)[QStringLiteral("adjustment")][QStringLiteral("filterLayerSettings")][nested].isObject(), qPrintable(kind));
        const QJsonObject hsv = add(QStringLiteral("Hue/Saturation"));
        QVERIFY(hsv[QStringLiteral("adjustment")][QStringLiteral("hsvSettings")][QStringLiteral("adjustments")].isArray());
        const QJsonObject bloom = add(QStringLiteral("Bloom / Glow"));
        QCOMPARE(bloom[QStringLiteral("adjustment")][QStringLiteral("filterLayerSettings")][QStringLiteral("bloomAmount")].toDouble(), 40.0);
        QCOMPARE(bloom[QStringLiteral("adjustment")][QStringLiteral("filterLayerSettings")][QStringLiteral("bloomRadius")].toDouble(), 24.0);
        const QJsonArray kinds = result(call(window, QStringLiteral("get_project"), with({}))).value(QStringLiteral("adjustment_kinds")).toArray();
        QCOMPARE(kinds.size(), 20);
        QCOMPARE(kinds.at(6).toString(), QStringLiteral("Add Noise")); // macOS's order: Grain, Add Noise, Gaussian Blur…

        // mergedAdjustmentSupportsPartialNestedUpdates.
        QVERIFY(error(set(exposure, {{QStringLiteral("exposureSettings"), QJsonObject{{QStringLiteral("exposure"), 1.25}}}})).isEmpty());
        QCOMPARE(window.session().history().undoName(), QStringLiteral("Edit Exposure"));
        QVERIFY(error(set(bloom, {{QStringLiteral("filterLayerSettings"), QJsonObject{{QStringLiteral("bloomAmount"), 70}}}})).isEmpty());

        // mergedAdjustmentNamesInvalidField.
        QCOMPARE(error(set(exposure, {{QStringLiteral("exposureSettings"), QJsonObject{{QStringLiteral("exposure"), 999}}}})),
                 QStringLiteral("Invalid setting for \"exposureSettings\"."));
        const QJsonObject sharpen = add(QStringLiteral("Sharpen"));
        QCOMPARE(error(set(sharpen, {{QStringLiteral("filterLayerSettings"), QJsonObject{{QStringLiteral("sharpen"), QJsonObject{{QStringLiteral("amount"), QStringLiteral("loud")}}}}}})),
                 QStringLiteral("Invalid setting for \"filterLayerSettings.sharpen.amount\"."));
        QCOMPARE(error(set(sharpen, {{QStringLiteral("filterLayerSettings"), QJsonObject{{QStringLiteral("sharpen"), QJsonObject{{QStringLiteral("amount"), -50}}}}}})),
                 QStringLiteral("Invalid setting for \"filterLayerSettings.sharpen\"."));
        QCOMPARE(error(set(exposure, {{QStringLiteral("hue"), QStringLiteral("red")}})), QStringLiteral("Invalid setting for \"hue\"."));
        QCOMPARE(error(set(exposure, {{QStringLiteral("curves"), QJsonObject{{QStringLiteral("channels"), QJsonArray{QJsonArray{QJsonObject{{QStringLiteral("x"), true}}}}}}}})),
                 QStringLiteral("Invalid setting for \"curves.channels.Index 0.Index 0.x\"."));
        QCOMPARE(error(set(exposure, {{QStringLiteral("levels"), QJsonValue::Null}})), QStringLiteral("Invalid setting for \"levels\"."));
        QCOMPARE(error(set(exposure, {{QStringLiteral("kind"), QStringLiteral("Sharpen")}})), QStringLiteral("Invalid setting for \"kind\"."));

        // Nothing refused was stored, a key macOS doesn't know is dropped, and null puts an optional setting back.
        QVERIFY(error(set(exposure, {{QStringLiteral("bogus"), 1}, {QStringLiteral("exposureSettings"), QJsonObject{{QStringLiteral("gamma"), 2}}}})).isEmpty());
        const auto stored = [&](const QJsonObject &layer) {
            for (const Layer &candidate : window.document()->layers) if (candidate.id.toString(QUuid::WithoutBraces).compare(layer.value(QStringLiteral("id")).toString(), Qt::CaseInsensitive) == 0) return candidate.adjustment;
            return QJsonObject();
        };
        QVERIFY(!stored(exposure).contains(QStringLiteral("bogus")));
        QCOMPARE(stored(exposure)[QStringLiteral("exposureSettings")][QStringLiteral("exposure")].toDouble(), 1.25);
        QCOMPARE(stored(exposure)[QStringLiteral("exposureSettings")][QStringLiteral("gamma")].toDouble(), 2.0);
        QCOMPARE(stored(sharpen)[QStringLiteral("filterLayerSettings")][QStringLiteral("sharpen")][QStringLiteral("amount")].toDouble(), 100.0);
        QVERIFY(error(set(exposure, {{QStringLiteral("exposureSettings"), QJsonValue::Null}})).isEmpty());
        QCOMPARE(result(call(window, QStringLiteral("get_project"), with({}))).value(QStringLiteral("layers")).toArray().at(1)
                     [QStringLiteral("adjustment")][QStringLiteral("exposureSettings")][QStringLiteral("exposure")].toDouble(), 0.0);
    }

    // get_project's text_style is the whole style, as the file has it; save_project_copy never replaces a project.
    void textStylesAreWholeAndCopiesNeverReplace()
    {
        mcp::setAccess(mcp::Access::Allowed);
        MainWindow window;
        const QString project = result(call(window, QStringLiteral("new_project"), {{QStringLiteral("width"), 300}, {QStringLiteral("height"), 100}})).value(QStringLiteral("id")).toString();
        const QJsonObject id{{QStringLiteral("project_id"), project}};
        QJsonObject text = id;
        text.insert(QStringLiteral("text"), QStringLiteral("Hello")); text.insert(QStringLiteral("x"), 10); text.insert(QStringLiteral("y"), 10);
        text.insert(QStringLiteral("font_size"), 24); text.insert(QStringLiteral("color"), QStringLiteral("#336699"));
        const QJsonObject style = result(call(window, QStringLiteral("add_text"), text)).value(QStringLiteral("layers")).toArray().last()[QStringLiteral("text_style")].toObject();
        QCOMPARE(style.value(QStringLiteral("content")).toString(), QStringLiteral("Hello"));
        QCOMPARE(style.value(QStringLiteral("fontSize")).toDouble(), 24.0);
        QVERIFY(style.contains(QStringLiteral("alignment")) && style.contains(QStringLiteral("tracking")) && style.contains(QStringLiteral("leading")));

        QTemporaryDir dir;
        const QString copy = dir.filePath(QStringLiteral("there.comp"));
        QVERIFY(QDir().mkpath(copy + QStringLiteral("/keep")));
        QVERIFY(error(call(window, QStringLiteral("save_project_copy"), id, {}, copy)).contains(QStringLiteral("already exists")));
        QVERIFY(QFileInfo(copy + QStringLiteral("/keep")).isDir());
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
