// MCP control (mac 1.9.3 EditorAutomation): the editor's side of `compositor-lx --mcp`. Requests come over a socket only
// this user can open, one at a time, and are done in the window the person sees, each an ordinary undo step.

#include "ui/MainWindow.h"

#include "io/RawImporter.h"
#include "io/AdjustmentJson.h"
#include "io/ProjectReader.h"
#include "io/ProjectWriter.h"
#include "rendering/LayerRenderer.h"
#include "rendering/RasterOperations.h"
#include "ui/CanvasWidget.h"
#include "ui/GifTimeline.h"
#include "ui/MovieTimeline.h"
#include "ui/McpCompanion.h"
#include "ui/McpConnect.h"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSet>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>

#include <cmath>
#include <limits>
#include <functional>

#include <sys/socket.h>
#include <unistd.h>

namespace compositor {

namespace {

struct Failure { QString message; };
[[noreturn]] void fail(const QString &message) { throw Failure{message}; }
Failure busy() { return Failure{QObject::tr("Finish the current editor operation and make sure a project is open.")}; }

double number(const QJsonObject &args, const QString &key)
{
    const QJsonValue value = args.value(key);
    if (!value.isDouble() || !std::isfinite(value.toDouble()) || std::abs(value.toDouble()) > 1'000'000) fail(QObject::tr("Invalid %1.").arg(key));
    return value.toDouble();
}

int dimension(const QJsonObject &args, const QString &key)
{
    const double value = number(args, key);
    if (value != std::round(value) || value < 1 || value > 30000) fail(QObject::tr("Invalid canvas %1.").arg(key));
    return int(value);
}

QUuid identifier(const QJsonObject &args, const QString &key)
{
    const QUuid id = QUuid::fromString(args.value(key).toString());
    if (id.isNull()) fail(QObject::tr("Invalid %1.").arg(key));
    return id;
}

QColor color(const QJsonObject &args)
{
    const QString hex = args.value(QStringLiteral("color")).toString();
    bool ok = false;
    const uint value = hex.mid(1).toUInt(&ok, 16);
    if (hex.size() != 7 || !hex.startsWith(QLatin1Char('#')) || !ok) fail(QObject::tr("Use #RRGGBB for color."));
    return QColor((value >> 16) & 255, (value >> 8) & 255, value & 255);
}

void validateName(const QString &name)
{
    if (name.trimmed().isEmpty() || name.toUtf8().size() > 1024) fail(QObject::tr("Layer name must contain between 1 and 1024 bytes."));
}

// The adjustment kinds in macOS's order (AdjustmentKind.allCases), as get_project lists them.
const QStringList macAdjustmentKinds = {
    QStringLiteral("Hue/Saturation"), QStringLiteral("Levels"), QStringLiteral("Curves"), QStringLiteral("Exposure"),
    QStringLiteral("Gradient Map"), QStringLiteral("Grain"), QStringLiteral("Add Noise"), QStringLiteral("Gaussian Blur"),
    QStringLiteral("Motion Blur"), QStringLiteral("Invert"), QStringLiteral("Black & White"), QStringLiteral("Color Balance"),
    QStringLiteral("Progressive Blur"), QStringLiteral("Bloom / Glow"), QStringLiteral("RGB Split"), QStringLiteral("Vignette"),
    QStringLiteral("Lens Effects"), QStringLiteral("Tonal Contrast"), QStringLiteral("Sharpen"), QStringLiteral("Reduce Noise")};

// An adjustment's settings with its kind's own filled in, as macOS shows them (EditorAutomation.populated): the
// parameters get_project exposes and set_adjustment merges into. What the project file stores is left as it is.
QJsonObject populated(const QJsonObject &adjustment)
{
    QJsonObject a = adjustment;
    const QString kind = a.value(QStringLiteral("kind")).toString();
    const auto slot = [&a](const char *key) { if (!a.value(QLatin1String(key)).isObject()) a.insert(QLatin1String(key), QJsonObject{}); };
    const auto number = [&a](const char *key, double fallback) { if (!a.value(QLatin1String(key)).isDouble()) a.insert(QLatin1String(key), fallback); };
    const auto flag = [&a](const char *key) { if (!a.value(QLatin1String(key)).isBool()) a.insert(QLatin1String(key), false); };
    static const QStringList filterKinds = {QStringLiteral("Progressive Blur"), QStringLiteral("Bloom / Glow"), QStringLiteral("RGB Split"),
        QStringLiteral("Vignette"), QStringLiteral("Tonal Contrast"), QStringLiteral("Lens Effects"), QStringLiteral("Sharpen"), QStringLiteral("Reduce Noise")};
    if (kind == QLatin1String("Exposure")) slot("exposureSettings");
    else if (kind == QLatin1String("Gradient Map")) slot("gradientMapSettings");
    else if (kind == QLatin1String("Grain")) slot("grainSettings");
    else if (kind == QLatin1String("Black & White")) slot("blackWhiteSettings");
    else if (kind == QLatin1String("Color Balance")) slot("colorBalanceSettings");
    else if (kind == QLatin1String("Gaussian Blur")) number("blurRadius", 10);
    else if (kind == QLatin1String("Motion Blur")) { number("motionAngle", 0); number("motionDistance", 10); }
    else if (kind == QLatin1String("Add Noise")) { number("noiseAmount", 10); flag("noiseGaussian"); flag("noiseMonochromatic"); number("noiseSeed", 0); }
    else if (filterKinds.contains(kind)) {
        // macOS's FilterLayerSettings encodes all of its own members for every filter layer.
        QJsonObject f = a.value(QStringLiteral("filterLayerSettings")).toObject();
        const auto fill = [&f](const char *key, const QJsonValue &value) { if (!f.contains(QLatin1String(key))) f.insert(QLatin1String(key), value); };
        fill("progressiveFrom", 0.0); fill("progressiveTo", 20.0); fill("progressiveRadial", false); fill("progressiveInverted", false);
        fill("bloomAmount", 40.0); fill("bloomRadius", 24.0); fill("rgbSplitDistance", 10.0); fill("rgbSplitBlur", 0.0);
        fill("rgbSplitAngle", 0.0); fill("rgbSplitRadial", false); fill("rgbSplitReach", 1000.0);
        const char *own = kind == QLatin1String("Vignette") ? "vignette" : kind == QLatin1String("Tonal Contrast") ? "tonal"
            : kind == QLatin1String("Lens Effects") ? "lens" : kind == QLatin1String("Sharpen") ? "sharpen"
            : kind == QLatin1String("Reduce Noise") ? "reduceNoise" : nullptr;
        if (own && !f.value(QLatin1String(own)).isObject()) f.insert(QLatin1String(own), QJsonObject{});
        a.insert(QStringLiteral("filterLayerSettings"), f);
    }
    QJsonObject result = completedAdjustmentJson(a);
    if (kind == QLatin1String("Hue/Saturation") && !result.value(QStringLiteral("hsvSettings")).isObject())
        result.insert(QStringLiteral("hsvSettings"),
                      RasterOperations::hueSaturationSettingsToJson(RasterOperations::hueSaturationFromJson(result)).value(QStringLiteral("hsvSettings")));
    return result;
}

QString joined(const QString &path, const QString &key) { return path.isEmpty() ? key : path + QLatin1Char('.') + key; }

// Where `update` isn't what macOS's decoder takes in place of `base` (a number for a number, and so on), the path to
// the first such value, as macOS's DecodingError names it ("curves.channels.Index 0.Index 1.x"); empty if it fits.
QString typeProblem(const QJsonValue &base, const QJsonValue &update, const QString &path)
{
    // Left out of the settings while it's 0, so there's nothing there to go by.
    if (path == QLatin1String("filterLayerSettings.bloomThreshold")) return update.isDouble() ? QString() : path;
    if (base.isUndefined() || base.isNull()) return {};
    if (base.isDouble()) {
        if (!update.isDouble()) return path;
        // macOS reads these as whole numbers (UInt32 seeds, Int counts).
        static const QStringList whole = {QStringLiteral("noiseSeed"), QStringLiteral("grainSettings.seed"),
            QStringLiteral("filterLayerSettings.lens.starPoints"), QStringLiteral("filterLayerSettings.lens.prismCopies")};
        const double value = update.toDouble();
        if (whole.contains(path) && (value != std::round(value) || (path.endsWith(QLatin1String("eed")) && (value < 0 || value > 4294967295.0)))) return path;
        return {};
    }
    if (base.isBool()) return update.isBool() ? QString() : path;
    if (base.isString()) return update.isString() ? QString() : path;
    if (base.isArray()) {
        if (!update.isArray()) return path;
        const QJsonArray reference = base.toArray(), values = update.toArray();
        for (qsizetype i = 0; i < values.size(); ++i) {
            // Past the base's own items, the one in the same place of its pattern (Hue/Saturation's name, settings pairs).
            const QJsonValue like = reference.isEmpty() ? QJsonValue(QJsonValue::Undefined) : reference.at(i % reference.size());
            if (QString problem = typeProblem(like, values.at(i), path + QStringLiteral(".Index %1").arg(i)); !problem.isEmpty()) return problem;
        }
        return {};
    }
    if (base.isObject()) {
        if (!update.isObject()) return path;
        const QJsonObject reference = base.toObject(), values = update.toObject();
        for (auto it = values.begin(); it != values.end(); ++it)
            if (QString problem = typeProblem(reference.value(it.key()), it.value(), joined(path, it.key())); !problem.isEmpty()) return problem;
    }
    return {};
}

// `updates` merged into `base` as macOS merges and then decodes them: objects deep-merged, a value of the wrong type
// refused (its path in `problem`), null clearing a setting macOS keeps optional, and keys macOS doesn't know dropped.
QJsonObject mergedSettings(const QJsonObject &base, const QJsonObject &updates, const QString &path, QString &problem)
{
    static const QSet<QString> known = {QStringLiteral("kind"), QStringLiteral("hue"), QStringLiteral("saturation"), QStringLiteral("lightness"),
        QStringLiteral("colorize"), QStringLiteral("hsvSettings"), QStringLiteral("levels"), QStringLiteral("curves"), QStringLiteral("exposureSettings"),
        QStringLiteral("gradientMapSettings"), QStringLiteral("grainSettings"), QStringLiteral("blackWhiteSettings"), QStringLiteral("colorBalanceSettings"),
        QStringLiteral("blurRadius"), QStringLiteral("motionAngle"), QStringLiteral("motionDistance"), QStringLiteral("noiseAmount"),
        QStringLiteral("noiseGaussian"), QStringLiteral("noiseMonochromatic"), QStringLiteral("noiseSeed"), QStringLiteral("filterLayerSettings")};
    static const QSet<QString> optional = {QStringLiteral("hsvSettings"), QStringLiteral("exposureSettings"), QStringLiteral("gradientMapSettings"),
        QStringLiteral("grainSettings"), QStringLiteral("blackWhiteSettings"), QStringLiteral("colorBalanceSettings"), QStringLiteral("blurRadius"),
        QStringLiteral("motionAngle"), QStringLiteral("motionDistance"), QStringLiteral("noiseAmount"), QStringLiteral("noiseGaussian"),
        QStringLiteral("noiseMonochromatic"), QStringLiteral("noiseSeed"), QStringLiteral("filterLayerSettings"),
        QStringLiteral("filterLayerSettings.progressiveStart"), QStringLiteral("filterLayerSettings.progressiveEnd"),
        QStringLiteral("filterLayerSettings.bloomThreshold"), QStringLiteral("filterLayerSettings.rgbSplitCenter"), QStringLiteral("filterLayerSettings.vignette"), QStringLiteral("filterLayerSettings.tonal"),
        QStringLiteral("filterLayerSettings.lens"), QStringLiteral("filterLayerSettings.sharpen"), QStringLiteral("filterLayerSettings.reduceNoise")};
    QJsonObject result = base;
    for (auto it = updates.begin(); it != updates.end() && problem.isEmpty(); ++it) {
        const QString at = joined(path, it.key());
        if (path.isEmpty() && !known.contains(it.key())) continue;
        const QJsonValue old = base.value(it.key());
        if (it.value().isNull()) {
            if (optional.contains(at)) result.remove(it.key()); else problem = at;
            continue;
        }
        if (old.isObject() && it.value().isObject()) { result.insert(it.key(), mergedSettings(old.toObject(), it.value().toObject(), at, problem)); continue; }
        if (QString wrong = typeProblem(old, it.value(), at); !wrong.isEmpty()) { problem = wrong; continue; }
        result.insert(it.key(), it.value());
    }
    return result;
}

// Why the project reader or macOS (LayerAdjustment.isValid) would refuse `adjustment`, or empty.
QString settingsProblem(const QJsonObject &adjustment)
{
    if (QString problem = ProjectReader::adjustmentProblem(adjustment, ProjectWriter::currentVersion); !problem.isEmpty()) return problem;
    return adjustmentJsonError(adjustment);
}

// The first setting out of range, by macOS's name for it and in its order (LayerAdjustment.invalidField): each one is
// tried alone over the kind's defaults, so the reader's own rules decide.
QString invalidField(const QJsonObject &value)
{
    const QJsonObject defaults = populated({{QStringLiteral("kind"), value.value(QStringLiteral("kind"))}});
    if (!settingsProblem(defaults).isEmpty()) return {};
    const auto tryAlone = [&](const QString &key) {
        QJsonObject candidate = defaults;
        if (value.contains(key)) candidate.insert(key, value.value(key)); else candidate.remove(key);
        return !settingsProblem(candidate).isEmpty();
    };
    for (const char *key : {"hue", "saturation", "lightness", "hsvSettings", "levels", "curves", "exposureSettings", "gradientMapSettings",
                            "grainSettings", "blackWhiteSettings", "colorBalanceSettings", "blurRadius", "motionAngle", "motionDistance", "noiseAmount"})
        if (tryAlone(QLatin1String(key))) return QLatin1String(key);
    const QJsonObject filter = value.value(QStringLiteral("filterLayerSettings")).toObject(), baseFilter = defaults.value(QStringLiteral("filterLayerSettings")).toObject();
    static const QStringList parts = {QStringLiteral("vignette"), QStringLiteral("tonal"), QStringLiteral("lens"), QStringLiteral("sharpen"), QStringLiteral("reduceNoise")};
    const auto tryFilter = [&](const std::function<void(QJsonObject &)> &take) {
        QJsonObject candidateFilter = baseFilter; take(candidateFilter);
        QJsonObject candidate = defaults; candidate.insert(QStringLiteral("filterLayerSettings"), candidateFilter);
        return !settingsProblem(candidate).isEmpty();
    };
    // The shared members (positions, Progressive Blur's, Bloom's and RGB Split's numbers) are macOS's "filter".
    if (tryFilter([&](QJsonObject &f) { for (auto it = filter.begin(); it != filter.end(); ++it) if (!parts.contains(it.key())) f.insert(it.key(), it.value()); }))
        return QStringLiteral("filterLayerSettings.filter");
    for (const QString &part : parts)
        if (tryFilter([&](QJsonObject &f) { if (filter.contains(part)) f.insert(part, filter.value(part)); else f.remove(part); }))
            return QStringLiteral("filterLayerSettings.") + part;
    return {};
}

QString kindOf(const Layer &layer)
{
    if (layer.group) return QStringLiteral("group");
    if (!layer.adjustment.isEmpty()) return QStringLiteral("adjustment");
    if (layer.movie) return QStringLiteral("video");
    if (layer.gif) return QStringLiteral("gif");
    if (layer.text) return QStringLiteral("text");
    if (layer.shapeStyle || !layer.shape.isEmpty()) return QStringLiteral("shape");
    return QStringLiteral("pixel");
}

QJsonObject layerJson(const Layer &layer)
{
    const LayerTransform &t = layer.transform;
    // The whole style, as the project file has it (box size, color and font runs included).
    const QJsonValue textStyle = layer.text ? QJsonValue(ProjectWriter::textStyleJson(*layer.text)) : QJsonValue(QJsonValue::Null);
    return {{QStringLiteral("id"), layer.id.toString(QUuid::WithoutBraces).toUpper()}, {QStringLiteral("name"), layer.name},
            {QStringLiteral("parent_id"), layer.parentId ? QJsonValue(layer.parentId->toString(QUuid::WithoutBraces).toUpper()) : QJsonValue::Null},
            {QStringLiteral("visible"), layer.visible}, {QStringLiteral("kind"), kindOf(layer)}, {QStringLiteral("opacity"), layer.opacity},
            {QStringLiteral("blend_mode"), blendModeToString(layer.blendMode)}, {QStringLiteral("has_mask"), !layer.mask.isNull()},
            {QStringLiteral("transform"), QJsonObject{{QStringLiteral("x"), t.origin.x()}, {QStringLiteral("y"), t.origin.y()},
                                                      {QStringLiteral("width"), t.size.width()}, {QStringLiteral("height"), t.size.height()},
                                                      {QStringLiteral("rotation"), t.rotation}, {QStringLiteral("flip_x"), t.flipX},
                                                      {QStringLiteral("flip_y"), t.flipY}}},
            // Every setting, its kind's own filled in (mac EditorAutomation.populated).
            {QStringLiteral("adjustment"), layer.adjustment.isEmpty() ? QJsonValue::Null : QJsonValue(populated(layer.adjustment))},
            {QStringLiteral("text_style"), textStyle},
            {QStringLiteral("shape_style"), layer.shape.isEmpty() ? QJsonValue::Null : QJsonValue(layer.shape)}};
}

// A file written next to `destination` and linked into place, which fails if anything is there by then: never over a file.
void writeNew(const QString &destination, const std::function<bool(const QString &)> &write)
{
    const QString partial = destination + QStringLiteral(".partial-") + QString::number(QCoreApplication::applicationPid());
    QFile::remove(partial);
    if (!write(partial)) { QFile::remove(partial); fail(QObject::tr("Compositor couldn’t write %1.").arg(QFileInfo(destination).fileName())); }
    const bool linked = ::link(QFile::encodeName(partial).constData(), QFile::encodeName(destination).constData()) == 0;
    QFile::remove(partial);
    if (!linked) fail(QObject::tr("The destination already exists. Choose a new path."));
}

// import_media's `raw`: the file's as-shot settings with the fields given (mac EditorAutomation.rawSettings).
RawDevelopSettings rawSettings(RawDevelopSettings settings, bool supportsLensCorrection, const QJsonObject &fields)
{
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const QString key = it.key();
        const auto number = [&](double low, double high) {
            const double value = it.value().toDouble(std::numeric_limits<double>::quiet_NaN());
            if (!(value >= low && value <= high)) fail(QObject::tr("Invalid raw.%1. Expected a number from %2 to %3.").arg(key).arg(low).arg(high));
            return float(value);
        };
        const auto flag = [&] {
            if (!it.value().isBool()) fail(QObject::tr("Invalid raw.%1. Expected true or false.").arg(key));
            return it.value().toBool();
        };
        if (key == QLatin1String("exposure")) settings.exposure = number(-3, 3);
        else if (key == QLatin1String("temperature")) settings.temperature = number(2000, 12000);
        else if (key == QLatin1String("tint")) settings.tint = number(-150, 150);
        else if (key == QLatin1String("boost")) settings.boost = number(0, 1);
        else if (key == QLatin1String("noise_reduction")) settings.noiseReduction = number(0, 1);
        else if (key == QLatin1String("lens_correction")) {
            // macOS asks the camera's RAW support; here it's whether a lens profile matches.
            if (!supportsLensCorrection) fail(QObject::tr("This RAW file does not support raw.%1.").arg(key));
            settings.lensCorrection = flag();
        } else if (key == QLatin1String("highlight_recovery")) settings.highlightRecovery = flag();
        else fail(QObject::tr("Unknown field raw.%1.").arg(key));
    }
    return settings;
}

// Whether the program at the other end has gone (it stopped waiting for an answer, and said nothing was changed).
bool hungUp(const QLocalSocket &socket)
{
    char next;
    return ::recv(int(socket.socketDescriptor()), &next, 1, MSG_PEEK | MSG_DONTWAIT) == 0;
}

void answer(QLocalSocket *socket, const QJsonObject &reply)
{
    socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
    socket->flush();
}

// Said rather than dropped, which the companion could only report as no response (mac EditorAutomation.take).
void refuse(QLocalSocket *socket, const QString &reason)
{
    socket->setProperty("answered", true);
    answer(socket, {{QStringLiteral("error"), QObject::tr("Compositor refused the request: %1").arg(reason)}});
    socket->disconnectFromServer();
}

} // namespace

void MainWindow::startMcpServer()
{
    if (mcpServer_) return;
    const QString path = mcp::socketPath();
    if (path.isEmpty()) return;
    // Another CompositorLX already answers there: it keeps the AI apps.
    QLocalSocket probe;
    probe.connectToServer(path);
    if (probe.waitForConnected(200)) { probe.abort(); return; }
    QLocalServer::removeServer(path);
    auto *server = new QLocalServer(this);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server->listen(path)) { delete server; return; }
    mcpServer_ = server;
    connect(server, &QLocalServer::newConnection, this, [this, server] {
        while (QLocalSocket *socket = server->nextPendingConnection()) {
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            // Only this user's programs: the socket's permissions say so, and so must the peer.
            ucred peer{}; socklen_t size = sizeof peer;
            if (::getsockopt(int(socket->socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || peer.uid != ::getuid()) {
                refuse(socket, tr("it belongs to another user."));
                continue;
            }
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                if (socket->property("answered").toBool() || !socket->canReadLine()) {
                    if (!socket->property("answered").toBool() && socket->bytesAvailable() > 256 * 1024) refuse(socket, tr("it’s too large."));
                    return;
                }
                socket->setProperty("answered", true);
                const QJsonDocument parsed = QJsonDocument::fromJson(socket->readLine());
                const QPointer<QLocalSocket> guard(socket);
                if (!parsed.isObject()) { refuse(socket, tr("it couldn’t be understood.")); return; }
                // Carried out only for a companion that's still there, and it's told so: a timeout can then say whether
                // anything may have changed.
                if (hungUp(*socket)) { socket->abort(); return; }
                if (parsed.object().value(QStringLiteral("acknowledge")).toBool()) answer(socket, {{QStringLiteral("taken"), true}});
                const QJsonObject reply = mcpPerform(parsed.object());
                if (!guard) return;
                answer(socket, reply);
                socket->disconnectFromServer();
            });
        }
    });
}

QUuid MainWindow::mcpTabId(int index)
{
    QUuid id = tabs_->tabData(index).toUuid();
    if (id.isNull()) { id = QUuid::createUuid(); tabs_->setTabData(index, id); }
    return id;
}

QJsonObject MainWindow::mcpProject(int index)
{
    const EditorSession &session = index == currentTab_ ? session_ : workspaceTabs_.at(index);
    const std::shared_ptr<Document> &document = session.document();
    QJsonArray layers, adjustments, blends;
    if (document) for (const Layer &layer : document->layers) layers.append(layerJson(layer));
    for (const QString &kind : macAdjustmentKinds) if (adjustmentKindFromString(kind)) adjustments.append(kind);
    for (int mode = 0; mode <= int(BlendMode::Luminosity); ++mode) blends.append(blendModeToString(BlendMode(mode)));
    int frames = 0;
    if (document && document->activeLayerId)
        for (const Layer &layer : document->layers) if (layer.id == *document->activeLayerId && layer.gif) frames = int(layer.gif->frames.size());
    QString title = tabs_->tabText(index);
    title.remove(QStringLiteral(" •"));
    return {{QStringLiteral("id"), mcpTabId(index).toString(QUuid::WithoutBraces).toUpper()}, {QStringLiteral("title"), title},
            {QStringLiteral("modified"), session.isModified()},
            {QStringLiteral("canvas"), document ? QJsonValue(QJsonObject{{QStringLiteral("width"), document->canvasSize.width()},
                                                                          {QStringLiteral("height"), document->canvasSize.height()},
                                                                          {QStringLiteral("resolution"), document->resolution}}) : QJsonValue::Null},
            {QStringLiteral("active_layer_id"), document && document->activeLayerId
                 ? QJsonValue(document->activeLayerId->toString(QUuid::WithoutBraces).toUpper()) : QJsonValue::Null},
            {QStringLiteral("layers"), layers}, {QStringLiteral("adjustment_kinds"), adjustments}, {QStringLiteral("blend_modes"), blends},
            {QStringLiteral("gif_frame_count"), frames}};
}

QVector<MainWindow::McpCommand> MainWindow::mcpCommands()
{
    updateCommandStates();
    QVector<McpCommand> commands;
    const QStringList menus = {tr("Image"), tr("Layer"), tr("Select"), tr("Filter"), tr("View")};
    const auto clean = [](QString text) { return text.remove(QLatin1Char('&')).trimmed(); };
    std::function<void(QMenu *, const QString &, bool)> walk = [&](QMenu *menu, const QString &path, bool enabled) {
        for (QAction *action : menu->actions()) {
            if (action->isSeparator() || !action->isVisible() || action->text().isEmpty()) continue;
            const QString title = path + QStringLiteral(" › ") + clean(action->text());
            if (action->menu()) walk(action->menu(), title, enabled && action->isEnabled());
            else commands.push_back({title, QPointer<QAction>(action), {}, enabled && action->isEnabled()});
        }
    };
    for (QAction *top : menuBar()->actions())
        if (top->menu() && menus.contains(clean(top->text()))) walk(top->menu(), clean(top->text()), top->isEnabled());
    // The tools, as the rail has them (mac CommandPaletteEntry.tools).
    if (QWidget *rail = findChild<QWidget *>(QStringLiteral("toolRailTools")))
        for (QToolButton *button : rail->findChildren<QToolButton *>()) {
            const QString name = button->toolTip().section(QStringLiteral(" ("), 0, 0);
            if (!name.isEmpty()) commands.push_back({tr("Tools › %1").arg(name), {}, QPointer<QToolButton>(button), button->isEnabled()});
        }
    return commands;
}

QJsonObject MainWindow::mcpPerform(const QJsonObject &request)
{
    if (mcpHandling_) return {{QStringLiteral("error"), tr("Compositor is handling another request. Try again when it finishes.")}};
    mcpHandling_ = true;
    QJsonObject reply;
    try {
        const QString action = request.value(QStringLiteral("action")).toString();
        if (action.isEmpty() || !request.value(QStringLiteral("arguments")).isObject()) fail(tr("Invalid request."));
        mcpAuthorize();
        reply = mcpRun(action, request.value(QStringLiteral("arguments")).toObject(), request.value(QStringLiteral("input")).toString(),
                       request.value(QStringLiteral("output")).toString());
    } catch (const Failure &failure) {
        reply = {{QStringLiteral("error"), failure.message}};
    }
    mcpHandling_ = false;
    return reply;
}

void MainWindow::mcpAuthorize()
{
    if (mcp::access() == mcp::Access::Undecided) {
        if (QApplication::activeModalWidget() || canvas_->editorInteractionBlocked()) fail(tr("Close the current dialog and try the MCP request again."));
        QMessageBox box(QMessageBox::Question, tr("Allow MCP control?"),
                        tr("Local MCP clients can view and edit open projects, import media, and save or export your work. "
                           "You can change this in Settings › General."), QMessageBox::NoButton, this);
        box.setObjectName(QStringLiteral("mcpAccessPrompt"));
        QPushButton *deny = box.addButton(tr("Don’t Allow"), QMessageBox::RejectRole);
        QPushButton *allow = box.addButton(tr("Allow"), QMessageBox::AcceptRole);
        box.setEscapeButton(deny);
        raise(); activateWindow();
        box.exec();
        if (mcp::access() == mcp::Access::Undecided) {
            if (box.clickedButton() == allow) mcp::setAccess(mcp::Access::Allowed);
            else if (box.clickedButton() == deny) mcp::setAccess(mcp::Access::Denied);
        }
    }
    if (mcp::access() != mcp::Access::Allowed) fail(tr("MCP control is off. Enable Allow MCP control in Compositor › Settings › General."));
}

QJsonObject MainWindow::mcpRun(const QString &action, const QJsonObject &args, const QString &input, const QString &output)
{
    const bool canSwitch = !QApplication::activeModalWidget() && !canvas_->editorInteractionBlocked();
    const auto result = [](const QJsonObject &value) { return QJsonObject{{QStringLiteral("result"), value}}; };
    const auto tabIndexOf = [this](const QUuid &id) {
        for (int i = 0; i < tabs_->count(); ++i) if (mcpTabId(i) == id) return i;
        return -1;
    };

    if (action == QLatin1String("list_projects")) {
        stashCurrentTab();
        QJsonArray projects;
        for (int i = 0; i < tabs_->count(); ++i) {
            const QJsonObject project = mcpProject(i);
            projects.append(QJsonObject{{QStringLiteral("id"), project.value(QStringLiteral("id"))}, {QStringLiteral("title"), project.value(QStringLiteral("title"))},
                                        {QStringLiteral("active"), i == currentTab_}, {QStringLiteral("modified"), project.value(QStringLiteral("modified"))},
                                        {QStringLiteral("has_document"), !project.value(QStringLiteral("canvas")).isNull()}});
        }
        return result({{QStringLiteral("projects"), projects}});
    }
    if (action == QLatin1String("new_project")) {
        if (!canSwitch) throw busy();
        const int width = dimension(args, QStringLiteral("width")), height = dimension(args, QStringLiteral("height"));
        // The window's one empty tab takes it, as an opened project does; otherwise a tab of its own.
        if (!(workspaceTabs_.size() == 1 && !document_)) installInNewTab(EditorSession(), nextUntitledTitle());
        session_.createDocument(width, height, true);
        setStartPanelShown(false);
        updateCommandStates(); syncDocumentViews();
        return result(mcpProject(currentTab_));
    }
    if (action == QLatin1String("open_project")) {
        if (!canSwitch) throw busy();
        if (input.isEmpty() || QFileInfo(input).suffix().toLower() != QLatin1String("comp")) fail(tr("Attach a .comp project to open."));
        if (!openProject(input)) fail(tr("Compositor couldn’t open the project."));
        return result(mcpProject(currentTab_));
    }
    if (action == QLatin1String("select_project")) {
        if (!canSwitch) throw busy();
        const int index = tabIndexOf(identifier(args, QStringLiteral("project_id")));
        if (index < 0) fail(tr("Project tab was not found."));
        if (index != currentTab_) { tabs_->setCurrentIndex(index); activateTab(index); }
        return result(mcpProject(currentTab_));
    }

    const int target = tabIndexOf(identifier(args, QStringLiteral("project_id")));
    if (target < 0) fail(tr("No project has that ID. Call list_projects for the open ones."));
    if (target != currentTab_) fail(tr("That project isn't the active tab. Call select_project before editing."));
    if (action == QLatin1String("get_project")) return result(mcpProject(currentTab_));
    if (action == QLatin1String("list_commands")) {
        QJsonArray list;
        for (const McpCommand &command : mcpCommands())
            list.append(QJsonObject{{QStringLiteral("id"), command.title}, {QStringLiteral("title"), command.title}, {QStringLiteral("enabled"), command.enabled}});
        return result({{QStringLiteral("commands"), list}});
    }
    if (!canSwitch || !document_) throw busy();
    finishInlineText();
    const std::shared_ptr<Document> document = document_;
    const auto layerCount = document->layers.size();
    const auto finish = [&] { updateCommandStates(); syncDocumentViews(); return result(mcpProject(currentTab_)); };

    if (action == QLatin1String("import_media")) {
        if (input.isEmpty()) fail(tr("Attach a file to import."));
        QSet<QUuid> before;
        for (const Layer &layer : document_->layers) before.insert(layer.id);
        MainWindow::RawOverrides overrides;
        if (args.contains(QStringLiteral("raw"))) {
            const QJsonValue raw = args.value(QStringLiteral("raw"));
            if (!raw.isObject()) fail(tr("Expected an object for raw."));
            if (!RawImporter::matches(input)) fail(tr("The raw option requires a RAW image."));
            overrides = [fields = raw.toObject()](const RawDevelopSettings &asShot, bool lens) { return rawSettings(asShot, lens, fields); };
        }
        QString problem;
        importImageFiles({input}, std::nullopt, overrides, &problem);
        QJsonArray inserted;
        if (document_) for (const Layer &layer : document_->layers) if (!before.contains(layer.id)) inserted.append(layerJson(layer));
        if (inserted.isEmpty()) fail(problem.isEmpty() ? tr("No layer was imported into this tab.") : problem);
        return result({{QStringLiteral("layers"), inserted}});
    }
    if (action == QLatin1String("save_project")) {
        if (document_->projectPath.isEmpty()) fail(tr("Use save_project_copy to write an untitled project."));
        if (!saveProject(true)) fail(tr("The project wasn’t saved."));
        return result(mcpProject(currentTab_));
    }
    if (action == QLatin1String("save_project_copy")) {
        if (output.isEmpty() || QFileInfo::exists(output)) fail(tr("The destination already exists. Choose a new path."));
        // Never over anything: the writer refuses if something appears there while it saves, as macOS's copy does.
        const Document copy = *document_;
        const SaveResult saved = ProjectWriter::saveAtomicChecked(copy, output, ExpectedDestinationState::mustBeAbsent());
        if (saved.status == SaveResult::Status::Conflict) fail(tr("The destination already exists. Choose a new path."));
        if (saved.status != SaveResult::Status::Success) fail(saved.errorMessage.isEmpty() ? tr("Compositor couldn’t write %1.").arg(QFileInfo(output).fileName()) : saved.errorMessage);
        return result({{QStringLiteral("completed"), true}, {QStringLiteral("path"), output}});
    }
    if (action == QLatin1String("export_png") || action == QLatin1String("preview")) {
        const QImage image = LayerRenderer::flattened(*document_);
        if (image.isNull()) fail(tr("The canvas is too large to allocate for export."));
        if (action == QLatin1String("export_png")) {
            if (output.isEmpty()) fail(tr("Choose a .png path inside an existing directory."));
            writeNew(output, [&image](const QString &path) { return image.convertToFormat(QImage::Format_ARGB32).save(path, "PNG"); });
            return result({{QStringLiteral("completed"), true}, {QStringLiteral("path"), output}});
        }
        const QImage preview = std::max(image.width(), image.height()) > 960
            ? image.scaled(960, 960, Qt::KeepAspectRatio, Qt::SmoothTransformation) : image;
        QByteArray png; QBuffer buffer(&png); buffer.open(QIODevice::WriteOnly);
        preview.convertToFormat(QImage::Format_ARGB32).save(&buffer, "PNG");
        return {{QStringLiteral("image"), QString::fromLatin1(png.toBase64())}};
    }
    if (action == QLatin1String("add_layer")) {
        if (layerCount >= 10000) fail(tr("The document has reached its layer limit."));
        const QString name = args.value(QStringLiteral("name")).toString();
        if (args.contains(QStringLiteral("name"))) validateName(name);
        const QString kind = args.value(QStringLiteral("kind")).toString(QStringLiteral("pixel"));
        if (kind != QLatin1String("pixel") && kind != QLatin1String("group")) fail(tr("Use pixel or group for kind."));
        session_.beginEdit(kind == QLatin1String("pixel") ? tr("New Blank Layer") : tr("New Group"));
        if (kind == QLatin1String("pixel")) session_.addBlankLayer(); else session_.addGroup();
        if (!name.isEmpty() && document_->activeLayerId) session_.renameLayer(*document_->activeLayerId, name.trimmed());
        session_.endEdit();
        return finish();
    }
    if (action == QLatin1String("add_text")) {
        const QString content = args.value(QStringLiteral("text")).toString();
        if (layerCount >= 10000 || content.trimmed().isEmpty()) fail(tr("Provide non-empty text and a canvas with room for a layer."));
        const QColor fill = color(args);
        TextStyle style;
        style.content = content;
        style.fontName = QApplication::font().family();
        if (args.contains(QStringLiteral("font"))) {
            const QString font = args.value(QStringLiteral("font")).toString();
            if (font.toUtf8().size() > 200) fail(tr("Font name is too long."));
            style.fontName = font;
        }
        style.fontSize = number(args, QStringLiteral("font_size"));
        style.red = fill.redF(); style.green = fill.greenF(); style.blue = fill.blueF();
        const QPointF origin(number(args, QStringLiteral("x")), number(args, QStringLiteral("y")));
        if (!session_.addText(style, QRectF(origin, QSizeF(0, 0)), false, false, false, false) || document_->layers.size() != layerCount + 1)
            fail(tr("Compositor couldn’t create the text layer."));
        return finish();
    }
    if (action == QLatin1String("add_shape")) {
        if (layerCount >= 10000) fail(tr("The document has reached its layer limit."));
        const QString kind = args.value(QStringLiteral("kind")).toString();
        if (kind != QLatin1String("rectangle") && kind != QLatin1String("ellipse")) fail(tr("Use rectangle or ellipse for kind."));
        const QRectF rect(number(args, QStringLiteral("x")), number(args, QStringLiteral("y")), dimension(args, QStringLiteral("width")), dimension(args, QStringLiteral("height")));
        if (rect.width() * rect.height() > 30000.0 * 30000.0) fail(tr("The shape is too large."));
        if (!session_.addShape(kind == QLatin1String("ellipse") ? ShapeKind::Ellipse : ShapeKind::Rectangle, rect, color(args))
            || document_->layers.size() != layerCount + 1) fail(tr("Compositor couldn’t create the shape layer."));
        return finish();
    }
    if (action == QLatin1String("run_command")) {
        const QString id = args.value(QStringLiteral("command_id")).toString();
        for (const McpCommand &command : mcpCommands()) {
            if (command.title != id || !command.enabled) continue;
            // Run once this request is answered: a panel it opens waits for the person, and the answer mustn't.
            const bool waiting = command.action && command.action->text().contains(QChar(0x2026));
            if (command.action) QTimer::singleShot(0, command.action, &QAction::trigger);
            else if (command.button) QTimer::singleShot(0, command.button, &QToolButton::click);
            if (waiting) { raise(); activateWindow(); }
            return result({{QStringLiteral("started"), true}, {QStringLiteral("command"), command.title}, {QStringLiteral("waiting_for_person"), waiting}});
        }
        fail(tr("That editor command is unavailable. Call list_commands to get the current IDs."));
    }
    if (action == QLatin1String("select_layer") || action == QLatin1String("edit_layer") || action == QLatin1String("delete_layer")
        || action == QLatin1String("duplicate_layer") || action == QLatin1String("move_layer")) {
        const QUuid id = identifier(args, QStringLiteral("layer_id"));
        int index = -1;
        for (int i = 0; i < document_->layers.size(); ++i) if (document_->layers.at(i).id == id) index = i;
        if (index < 0) fail(tr("Layer was not found."));
        const Layer layer = document_->layers.at(index);
        if (action == QLatin1String("select_layer")) session_.selectLayer(id);
        else if (action == QLatin1String("edit_layer")) {
            Layer updated = layer;
            if (args.contains(QStringLiteral("name"))) { validateName(args.value(QStringLiteral("name")).toString()); updated.name = args.value(QStringLiteral("name")).toString().trimmed(); }
            if (args.value(QStringLiteral("visible")).isBool()) updated.visible = args.value(QStringLiteral("visible")).toBool();
            if (args.contains(QStringLiteral("opacity"))) {
                const double amount = number(args, QStringLiteral("opacity"));
                if (amount < 0 || amount > 1) fail(tr("Opacity must be between 0 and 1."));
                updated.opacity = amount;
            }
            if (args.contains(QStringLiteral("blend_mode"))) {
                const std::optional<BlendMode> mode = blendModeFromString(args.value(QStringLiteral("blend_mode")).toString());
                if (layer.group || !mode) fail(tr("Blend mode must be listed in get_project and applies to non-group layers."));
                updated.blendMode = *mode;
            }
            if (args.value(QStringLiteral("transform")).isObject()) {
                const QJsonObject fields = args.value(QStringLiteral("transform")).toObject();
                if (layer.group || !layer.adjustment.isEmpty() || layer.maskPlacement)
                    fail(tr("Use the editor to transform groups, adjustment layers, or layers with independently placed masks."));
                LayerTransform t = layer.transform;
                if (fields.contains(QStringLiteral("x"))) t.origin.setX(number(fields, QStringLiteral("x")));
                if (fields.contains(QStringLiteral("y"))) t.origin.setY(number(fields, QStringLiteral("y")));
                if (fields.contains(QStringLiteral("width"))) t.size.setWidth(number(fields, QStringLiteral("width")));
                if (fields.contains(QStringLiteral("height"))) t.size.setHeight(number(fields, QStringLiteral("height")));
                if (fields.contains(QStringLiteral("rotation"))) t.rotation = number(fields, QStringLiteral("rotation"));
                if (fields.value(QStringLiteral("flip_x")).isBool()) t.flipX = fields.value(QStringLiteral("flip_x")).toBool();
                if (fields.value(QStringLiteral("flip_y")).isBool()) t.flipY = fields.value(QStringLiteral("flip_y")).toBool();
                if (!t.isValid()) fail(tr("Invalid layer transform."));
                updated.transform = t;
            }
            session_.beginEdit(tr("Edit Layer"));
            document_->layers[index] = updated;
            session_.endEdit();
        } else if (action == QLatin1String("delete_layer")) {
            const bool source = std::any_of(document_->layers.begin(), document_->layers.end(), [&](const Layer &other) { return other.maskSourceId == id; });
            if (layer.group || source) fail(tr("Delete groups and live mask sources in the editor to review their dependent layers."));
            session_.selectLayer(id);
            session_.deleteActiveLayer();
        } else if (action == QLatin1String("duplicate_layer")) {
            session_.duplicateLayers({id});
        } else {
            const QString direction = args.value(QStringLiteral("direction")).toString();
            if (direction != QLatin1String("up") && direction != QLatin1String("down")) fail(tr("Use up or down for direction."));
            session_.selectLayer(id);
            session_.moveActiveLayer(direction == QLatin1String("up") ? 1 : -1);
        }
        return finish();
    }
    if (action == QLatin1String("add_adjustment")) {
        const QString kind = args.value(QStringLiteral("kind")).toString();
        if (!adjustmentKindFromString(kind)) fail(tr("Unknown adjustment. See adjustment_kinds in get_project."));
        if (layerCount >= 10000) fail(tr("The document has reached its layer limit."));
        session_.addAdjustment(kind);
        return finish();
    }
    if (action == QLatin1String("set_adjustment")) {
        const QUuid id = identifier(args, QStringLiteral("layer_id"));
        const Layer *layer = nullptr;
        for (const Layer &candidate : document_->layers) if (candidate.id == id) layer = &candidate;
        if (!layer || layer->adjustment.isEmpty() || !args.value(QStringLiteral("settings")).isObject())
            fail(tr("Select an adjustment layer and provide a settings object."));
        const QJsonObject old = layer->adjustment;
        // As macOS merges, decodes and checks them (EditorAutomation.mergedAdjustment), naming the setting at fault.
        QString wrong;
        QJsonObject value = mergedSettings(populated(old), args.value(QStringLiteral("settings")).toObject(), QString(), wrong);
        if (!wrong.isEmpty()) fail(tr("Invalid setting for \"%1\".").arg(wrong));
        // No threshold is no entry, so the project stays readable by versions from before there was one (mac bloomThreshold nil).
        if (QJsonObject filter = value.value(QStringLiteral("filterLayerSettings")).toObject(); filter.value(QStringLiteral("bloomThreshold")) == QJsonValue(0.0)) {
            filter.remove(QStringLiteral("bloomThreshold")); value.insert(QStringLiteral("filterLayerSettings"), filter);
        }
        if (value.value(QStringLiteral("kind")) != old.value(QStringLiteral("kind"))) fail(tr("Invalid setting for \"kind\"."));
        if (!settingsProblem(value).isEmpty()) {
            const QString field = invalidField(value);
            fail(field.isEmpty() ? tr("Invalid settings for this adjustment.") : tr("Invalid setting for \"%1\".").arg(field));
        }
        session_.updateAdjustment(id, value, tr("Edit %1").arg(old.value(QStringLiteral("kind")).toString()));
        return finish();
    }
    if (action == QLatin1String("set_selection")) {
        const QString mode = args.value(QStringLiteral("mode")).toString();
        if (mode == QLatin1String("all")) session_.selectAll();
        else if (mode == QLatin1String("none")) session_.deselect();
        else if (mode == QLatin1String("rectangle")) {
            const QRectF bounds(number(args, QStringLiteral("x")), number(args, QStringLiteral("y")), number(args, QStringLiteral("width")), number(args, QStringLiteral("height")));
            if (bounds.width() <= 0 || bounds.height() <= 0 || !QRectF(QPointF(0, 0), QSizeF(document_->canvasSize)).intersects(bounds))
                fail(tr("The rectangle must overlap the canvas and have positive dimensions."));
            QImage mask(document_->canvasSize, QImage::Format_Grayscale8);
            mask.fill(0);
            QPainter painter(&mask); painter.setRenderHint(QPainter::Antialiasing); painter.fillRect(bounds, Qt::white); painter.end();
            session_.replaceSelection(mask, tr("Select Rectangle"));
        } else fail(tr("Use all, none, or rectangle for mode."));
        return finish();
    }
    if (action == QLatin1String("invert_pixels")) {
        if (!session_.activeLayer()) fail(tr("Select a pixel layer first."));
        session_.invertActiveLayerPixels();
        return finish();
    }
    if (action == QLatin1String("brush_stroke")) {
        const QJsonArray samples = args.value(QStringLiteral("points")).toArray();
        const Layer *active = session_.activeLayer();
        if (!session_.canPaint() || !active || active->movie || samples.isEmpty() || samples.size() > 256)
            fail(tr("Select a paintable layer or mask and provide between 1 and 256 brush points."));
        QVector<QPointF> points;
        for (const QJsonValue &sample : samples) points.push_back(QPointF(number(sample.toObject(), QStringLiteral("x")), number(sample.toObject(), QStringLiteral("y"))));
        const double diameter = number(args, QStringLiteral("diameter")), hardness = number(args, QStringLiteral("hardness")), opacity = number(args, QStringLiteral("opacity"));
        const QRectF reach = QRectF(QPointF(0, 0), QSizeF(document_->canvasSize)).adjusted(-diameter, -diameter, diameter, diameter);
        if (diameter < 1 || diameter > 2000 || hardness < 0 || hardness > 1 || opacity < 0.01 || opacity > 1
            || !std::all_of(points.begin(), points.end(), [&](const QPointF &p) { return reach.contains(p); }))
            fail(tr("Brush settings are out of range or a point is too far outside the canvas."));
        const QColor fill = color(args);
        const QString brush = args.value(QStringLiteral("brush")).toString(QStringLiteral("airbrush"));
        const EditorSession::BrushKind kind = brush == QLatin1String("pen") ? EditorSession::BrushKind::Pen
            : brush == QLatin1String("pencil") ? EditorSession::BrushKind::Pencil : EditorSession::BrushKind::Airbrush;
        if (brush != QLatin1String("airbrush") && brush != QLatin1String("pen") && brush != QLatin1String("pencil")) fail(tr("Use airbrush, pen, or pencil for brush."));
        // As a stroke on the canvas does, it stops a GIF or movie playing first.
        if (gifTimeline_) gifTimeline_->stop();
        if (movieTimeline_) movieTimeline_->stop();
        const EditorSession::BrushKind previous = session_.brushKind;
        session_.brushKind = kind;
        session_.setPenInput(1.0, false, false, false);
        const bool began = session_.beginBrushStroke(points.first(), fill, diameter, hardness, opacity);
        if (began) {
            for (qsizetype i = 1; i < points.size(); ++i) session_.continueBrushStroke(points.at(i));
            session_.endBrushStroke();
        }
        session_.brushKind = previous;
        if (!began) fail(session_.paintRefusal().isEmpty() ? tr("The brush couldn’t paint here.") : session_.paintRefusal());
        canvas_->invalidateDocument();
        return finish();
    }
    if (action == QLatin1String("add_mask")) {
        session_.addLayerMask(args.value(QStringLiteral("reveal")).toBool(true));
        return finish();
    }
    if (action == QLatin1String("undo")) {
        if (!session_.canUndo()) fail(tr("There is nothing to undo."));
        session_.undo();
        canvas_->invalidateDocument();
        return finish();
    }
    if (action == QLatin1String("redo")) {
        if (!session_.canRedo()) fail(tr("There is nothing to redo."));
        session_.redo();
        canvas_->invalidateDocument();
        return finish();
    }
    if (action == QLatin1String("select_gif_frame")) {
        const Layer *active = session_.activeLayer();
        const int frame = args.value(QStringLiteral("frame")).toInt();
        if (!active || !active->gif || frame < 1 || frame > active->gif->frames.size())
            fail(tr("Select a GIF layer and supply a valid one-based frame number."));
        if (gifTimeline_) gifTimeline_->stop();
        session_.selectGifFrame(active->gif->frames.at(frame - 1).index);
        canvas_->invalidateDocument();
        return finish();
    }
    if (action == QLatin1String("set_gif_delay")) {
        const Layer *active = session_.activeLayer();
        if (!active || !active->gif) fail(tr("Select a GIF layer first."));
        const QJsonValue milliseconds = args.value(QStringLiteral("milliseconds"));
        std::optional<int> uniform;
        if (!milliseconds.isNull()) {
            const double delay = number(args, QStringLiteral("milliseconds"));
            if (delay < 20 || delay > 655350) fail(tr("The delay must be between 20 and 655350 milliseconds."));
            uniform = int(std::lround(delay));
        }
        if (!session_.setGifTiming(uniform)) fail(tr("The delay must be between 20 and 655350 milliseconds."));
        return finish();
    }
    fail(tr("Unknown Compositor operation."));
}

} // namespace compositor
