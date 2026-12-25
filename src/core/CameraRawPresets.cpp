#include "core/CameraRawPresets.h"

#include <QCollator>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <cmath>
#include <type_traits>

namespace compositor {
namespace {
QString message(const char *text) { return QCoreApplication::translate("CameraRawPresets", text); }

// The choices' names in the file, in the enums' order.
QStringList choices(CameraRawWhiteBalance) { return {QStringLiteral("Custom"), QStringLiteral("Auto")}; }
QStringList choices(CameraRawGlowStyle) { return {QStringLiteral("Diffusion"), QStringLiteral("Bloom"), QStringLiteral("Halation")}; }
QStringList choices(CameraRawVignetteStyle) { return {QStringLiteral("Highlight Priority"), QStringLiteral("Color Priority"), QStringLiteral("Paint Overlay")}; }
QStringList choices(CameraRawUprightMode) { return {QStringLiteral("Off"), QStringLiteral("Guided")}; }
QStringList choices(CameraRawProjection) { return {QStringLiteral("Perspective"), QStringLiteral("Rectilinear")}; }
QStringList choices(CameraRawProcessVersion)
{
    QStringList names;
    for (int i = 1; i <= 6; ++i) names << QStringLiteral("Version %1").arg(i);
    return names;
}
template <typename Choice> constexpr int firstChoice = std::is_same_v<Choice, CameraRawProcessVersion> ? 1 : 0;

template <typename Fields> void visit(Fields &f, CurvePoint &v) { f("x", v.x); f("y", v.y); }
template <typename Fields> void visit(Fields &f, CameraRawCurveSettings &v)
{
    f("shadows", v.shadows); f("darks", v.darks); f("lights", v.lights); f("highlights", v.highlights);
    f("shadowSplit", v.shadowSplit); f("darkSplit", v.darkSplit); f("lightSplit", v.lightSplit);
    f("rgb", v.rgb); f("red", v.red); f("green", v.green); f("blue", v.blue); f("refineSaturation", v.refineSaturation);
}
template <typename Fields> void visit(Fields &f, CameraRawPointColor &v)
{
    f("hue", v.hue); f("saturation", v.saturation); f("luminance", v.luminance);
    f("hueShift", v.hueShift); f("saturationShift", v.saturationShift); f("luminanceShift", v.luminanceShift);
    f("hueRange", v.hueRange); f("saturationRange", v.saturationRange); f("luminanceRange", v.luminanceRange); f("visualize", v.visualize);
}
template <typename Fields> void visit(Fields &f, CameraRawMixerSettings &v)
{
    f("hue", v.hue); f("saturation", v.saturation); f("luminance", v.luminance); f("points", v.points);
}
template <typename Fields> void visit(Fields &f, CameraRawGradeWheel &v) { f("hue", v.hue); f("saturation", v.saturation); f("luminance", v.luminance); }
template <typename Fields> void visit(Fields &f, CameraRawGradingSettings &v)
{
    f("shadows", v.shadows); f("midtones", v.midtones); f("highlights", v.highlights); f("global", v.global);
    f("blending", v.blending); f("balance", v.balance);
}
template <typename Fields> void visit(Fields &f, CameraRawDetailSettings &v)
{
    f("sharpenAmount", v.sharpenAmount); f("sharpenRadius", v.sharpenRadius); f("sharpenDetail", v.sharpenDetail); f("sharpenMasking", v.sharpenMasking);
    f("noiseLuminance", v.noiseLuminance); f("noiseLuminanceDetail", v.noiseLuminanceDetail); f("noiseLuminanceContrast", v.noiseLuminanceContrast);
    f("noiseColor", v.noiseColor); f("noiseColorDetail", v.noiseColorDetail); f("noiseColorSmoothness", v.noiseColorSmoothness);
}
template <typename Fields> void visit(Fields &f, CameraRawOpticsSettings &v)
{
    f("removeChromaticAberration", v.removeChromaticAberration); f("enableLensProfile", v.enableLensProfile);
    f("profileDistortion", v.profileDistortion); f("profileVignetting", v.profileVignetting); f("distortion", v.distortion);
    f("purpleAmount", v.purpleAmount); f("purpleHueLow", v.purpleHueLow); f("purpleHueHigh", v.purpleHueHigh);
    f("greenAmount", v.greenAmount); f("greenHueLow", v.greenHueLow); f("greenHueHigh", v.greenHueHigh);
    f("vignetteAmount", v.vignetteAmount); f("vignetteMidpoint", v.vignetteMidpoint);
}
template <typename Fields> void visit(Fields &f, CameraRawGeometryGuide &v) { f("startX", v.startX); f("startY", v.startY); f("endX", v.endX); f("endY", v.endY); }
template <typename Fields> void visit(Fields &f, CameraRawGeometrySettings &v)
{
    f("upright", v.upright); f("projection", v.projection); f("vertical", v.vertical); f("horizontal", v.horizontal); f("rotate", v.rotate);
    f("aspect", v.aspect); f("scale", v.scale); f("offsetX", v.offsetX); f("offsetY", v.offsetY); f("constrainCrop", v.constrainCrop); f("guides", v.guides);
}
template <typename Fields> void visit(Fields &f, CameraRawCalibrationSettings &v)
{
    f("process", v.process); f("shadowTint", v.shadowTint); f("redHue", v.redHue); f("redSaturation", v.redSaturation);
    f("greenHue", v.greenHue); f("greenSaturation", v.greenSaturation); f("blueHue", v.blueHue); f("blueSaturation", v.blueSaturation);
}
template <typename Fields> void visit(Fields &f, CameraRawSettings &v)
{
    f("whiteBalance", v.whiteBalance); f("temperature", v.temperature); f("tint", v.tint); f("exposure", v.exposure); f("contrast", v.contrast);
    f("highlights", v.highlights); f("shadows", v.shadows); f("whites", v.whites); f("blacks", v.blacks);
    f("vibrance", v.vibrance); f("saturation", v.saturation); f("texture", v.texture); f("clarity", v.clarity); f("dehaze", v.dehaze);
    f("glow", v.glow); f("glowStyle", v.glowStyle); f("glowRange", v.glowRange); f("glowSpread", v.glowSpread); f("glowWarmth", v.glowWarmth);
    f("vignetteAmount", v.vignetteAmount); f("vignetteStyle", v.vignetteStyle); f("vignetteMidpoint", v.vignetteMidpoint);
    f("vignetteRoundness", v.vignetteRoundness); f("vignetteFeather", v.vignetteFeather); f("vignetteHighlights", v.vignetteHighlights);
    f("grainAmount", v.grainAmount); f("grainSize", v.grainSize); f("grainRoughness", v.grainRoughness);
    f("curve", v.curve); f("mixer", v.mixer); f("grading", v.grading); f("detail", v.detail); f("optics", v.optics);
    f("geometry", v.geometry); f("calibration", v.calibration);
}

struct Writer {
    QJsonObject object;
    static QJsonValue value(double v) { return v; }
    static QJsonValue value(bool v) { return v; }
    static QJsonValue value(std::array<double, 8> &v) { QJsonArray list; for (double each : v) list.append(each); return list; }
    template <typename T> static QJsonValue value(QVector<T> &v) { QJsonArray list; for (T &each : v) list.append(value(each)); return list; }
    template <typename T> static QJsonValue value(T &v)
    {
        if constexpr (std::is_enum_v<T>) return choices(v).at(int(v) - firstChoice<T>);
        else { Writer inner; visit(inner, v); return inner.object; }
    }
    template <typename T> void operator()(const char *key, T &v) { object.insert(QLatin1String(key), value(v)); }
};

struct Reader {
    QJsonObject object;
    bool ok = true;
    // A curve's point has no defaults to fall back on.
    bool everyField = false;

    static bool read(const QJsonValue &from, double &v) { if (!from.isDouble() || !std::isfinite(from.toDouble())) return false; v = from.toDouble(); return true; }
    static bool read(const QJsonValue &from, bool &v) { if (!from.isBool()) return false; v = from.toBool(); return true; }
    // The mixer reads exactly eight families from each list.
    static bool read(const QJsonValue &from, std::array<double, 8> &v)
    {
        if (!from.isArray()) return false;
        const QJsonArray list = from.toArray();
        v.fill(0);
        for (qsizetype i = 0; i < list.size(); ++i) { double each; if (!read(list.at(i), each)) return false; if (i < 8) v[size_t(i)] = each; }
        return true;
    }
    template <typename T> static bool read(const QJsonValue &from, QVector<T> &v)
    {
        if (!from.isArray()) return false;
        v.clear();
        for (const QJsonValue &item : from.toArray()) { T each{}; if (!read(item, each)) return false; v.append(each); }
        return true;
    }
    template <typename T> static bool read(const QJsonValue &from, T &v)
    {
        if constexpr (std::is_enum_v<T>) {
            const int at = from.isString() ? int(choices(v).indexOf(from.toString())) : -1;
            if (at < 0) return false;
            v = T(at + firstChoice<T>);
            return true;
        } else {
            if (!from.isObject()) return false;
            Reader inner{from.toObject(), true, std::is_same_v<T, CurvePoint>};
            visit(inner, v);
            return inner.ok;
        }
    }
    template <typename T> void operator()(const char *key, T &v)
    {
        const QJsonValue from = object.value(QLatin1String(key));
        if (from.isUndefined()) { if (everyField) ok = false; return; }
        if (!read(from, v)) ok = false;
    }
};

bool sameName(const QString &a, const QString &b) { return a.compare(b, Qt::CaseInsensitive) == 0; }

QVector<CameraRawPreset> sorted(QVector<CameraRawPreset> list)
{
    QCollator order;
    order.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(list.begin(), list.end(), [&](const CameraRawPreset &a, const CameraRawPreset &b) { return order.compare(a.name, b.name) < 0; });
    return list;
}

QString invalidName() { return message("A preset needs a name of 1 to %1 characters.").arg(CameraRawPresetStore::nameLimit); }
QString nameTaken(const QString &name) { return message("There’s already a preset called “%1”.").arg(name); }
QString missing(const QString &name) { return message("There’s no preset called “%1”.").arg(name); }
} // namespace

CameraRawSettings cameraRawForPreset(CameraRawSettings settings)
{
    settings.geometry.guides.clear();
    for (CameraRawPointColor &point : settings.mixer.points) point.visualize = false;
    return settings;
}

QJsonObject cameraRawPresetObject(const CameraRawSettings &settings)
{
    CameraRawSettings kept = cameraRawForPreset(settings.normalized());
    Writer writer;
    visit(writer, kept);
    return writer.object;
}

std::optional<CameraRawSettings> cameraRawFromPreset(const QJsonValue &object)
{
    CameraRawSettings settings;
    if (!Reader::read(object, settings)) return std::nullopt;
    return cameraRawForPreset(settings).normalized();
}

CameraRawPresetStore::CameraRawPresetStore(const QString &path) : path_(path) { reload(); }

CameraRawPresetStore &CameraRawPresetStore::shared()
{
    static CameraRawPresetStore store(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("CameraRawPresets.json")));
    return store;
}

QString CameraRawPresetStore::validName(const QString &name)
{
    const QString trimmed = name.trimmed();
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, trimmed);
    int count = 0;
    while (finder.toNextBoundary() >= 0) ++count;
    return count >= 1 && count <= nameLimit ? trimmed : QString();
}

const CameraRawPreset *CameraRawPresetStore::preset(const QString &name) const
{
    const auto it = std::find_if(presets_.cbegin(), presets_.cend(), [&](const CameraRawPreset &each) { return sameName(each.name, name); });
    return it == presets_.cend() ? nullptr : &*it;
}

const CameraRawPreset *CameraRawPresetStore::matching(const CameraRawSettings &settings, const QString &picked) const
{
    const CameraRawSettings current = cameraRawForPreset(settings);
    const CameraRawPreset *first = nullptr;
    for (const CameraRawPreset &each : presets_) {
        CameraRawSettings saved = each.settings;
        if (saved.whiteBalance == CameraRawWhiteBalance::Auto) { saved.temperature = current.temperature; saved.tint = current.tint; }
        if (!(saved == current)) continue;
        if (each.name == picked) return &each;
        if (!first) first = &each;
    }
    return first;
}

void CameraRawPresetStore::reload()
{
    presets_.clear();
    unreadable_ = {};
    fileIsUnreadable_ = false;
    QFile file(path_);
    if (!file.exists()) return;
    const QJsonObject saved = file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
    if (!saved.value(QStringLiteral("presets")).isArray()) { fileIsUnreadable_ = true; return; }
    for (const QJsonValue &entry : saved.value(QStringLiteral("presets")).toArray()) {
        const QString name = validName(entry[QStringLiteral("name")].toString());
        const std::optional<CameraRawSettings> settings = cameraRawFromPreset(entry[QStringLiteral("settings")]);
        if (!name.isEmpty() && settings && !preset(name)) presets_.append({name, *settings});
        else if (entry.isObject()) unreadable_.append(entry);
    }
    presets_ = sorted(presets_);
}

QString CameraRawPresetStore::save(const CameraRawSettings &settings, const QString &name)
{
    const QString valid = validName(name);
    if (valid.isEmpty()) return invalidName();
    if (const CameraRawPreset *other = preset(valid)) return nameTaken(other->name);
    QVector<CameraRawPreset> list = presets_;
    list.append({valid, cameraRawForPreset(settings).normalized()});
    return write(list);
}

QString CameraRawPresetStore::rename(const QString &name, const QString &newName)
{
    const QString valid = validName(newName);
    if (valid.isEmpty()) return invalidName();
    const CameraRawPreset *renamed = preset(name), *other = preset(valid);
    if (!renamed) return missing(name);
    if (other && other != renamed) return nameTaken(other->name);
    QVector<CameraRawPreset> list = presets_;
    list[renamed - presets_.constData()].name = valid;
    return write(list);
}

QString CameraRawPresetStore::remove(const QString &name)
{
    const CameraRawPreset *removed = preset(name);
    if (!removed) return missing(name);
    QVector<CameraRawPreset> list = presets_;
    list.removeAt(removed - presets_.constData());
    return write(list);
}

// The file first and only then the new list, so a failed write leaves both as they were.
QString CameraRawPresetStore::write(QVector<CameraRawPreset> list)
{
    const QString failed = message("The presets couldn’t be saved: %1");
    if (!QDir().mkpath(QFileInfo(path_).absolutePath())) return failed.arg(message("their folder can’t be made."));
    if (fileIsUnreadable_ && QFile::exists(path_)) {
        const QString backup = path_ + QStringLiteral(".bak");
        QFile::remove(backup);
        QFile file(path_);
        if (!file.rename(backup)) return failed.arg(file.errorString());
    }
    QJsonArray entries;
    for (const CameraRawPreset &each : std::as_const(list))
        entries.append(QJsonObject{{QStringLiteral("name"), each.name}, {QStringLiteral("settings"), cameraRawPresetObject(each.settings)}});
    for (const QJsonValue &each : std::as_const(unreadable_)) entries.append(each);
    QSaveFile file(path_);
    const QByteArray data = QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("presets"), entries}}).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) return failed.arg(file.errorString());
    fileIsUnreadable_ = false;
    presets_ = sorted(std::move(list));
    return {};
}

} // namespace compositor
