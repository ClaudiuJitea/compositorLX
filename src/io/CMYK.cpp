#include "io/CMYK.h"
#include <lcms2.h>
#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QPair>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>
#include <QSaveFile>
#include <algorithm>

namespace compositor
{
std::optional<CMYKProfile> CMYKProfile::fromData(const QByteArray &data, const QString &name)
{
    if (data.isEmpty() || data.size() > 16 * 1024 * 1024)
        return std::nullopt;
    cmsHPROFILE profile = cmsOpenProfileFromMem(data.constData(), cmsUInt32Number(data.size()));
    if (!profile)
        return std::nullopt;
    const bool valid = cmsGetColorSpace(profile) == cmsSigCmykData;
    char description[512]{};
    cmsGetProfileInfoASCII(profile, cmsInfoDescription, "en", "US", description, sizeof description);
    cmsCloseProfile(profile);
    if (!valid)
        return std::nullopt;
    const QString described = QString::fromUtf8(description).trimmed();
    return CMYKProfile{!name.isEmpty() ? name : !described.isEmpty() ? described : QStringLiteral("Embedded CMYK Profile"), data};
}
namespace CMYK
{
namespace
{
// Where profiles loaded with Load Profile go, copied so they stay readable.
QString loadedFolder()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/CMYK Profiles");
}
QStringList folders()
{
    return {QStringLiteral("/usr/share/color/icc"), QStringLiteral("/usr/local/share/color/icc"),
            QDir::homePath() + QStringLiteral("/.color/icc"),
            QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/color/icc"),
            loadedFolder()};
}
// The folders and the ones inside them, with when each last changed.
using FolderDates = QVector<QPair<QString, QDateTime>>;
FolderDates changeDates(const QStringList &roots)
{
    FolderDates out;
    for (const QString &root : roots) {
        out.push_back({root, QFileInfo(root).lastModified()});
        QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString folder = it.next();
            out.push_back({folder, it.fileInfo().lastModified()});
        }
    }
    return out;
}
QVector<CMYKProfile> read(const QStringList &roots)
{
    QVector<CMYKProfile> out;
    for (const QString &root : roots) {
        QDirIterator it(root, {QStringLiteral("*.icc"), QStringLiteral("*.icm")}, QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile file(it.next());
            if (file.size() > 16 * 1024 * 1024 || !file.open(QIODevice::ReadOnly))
                continue;
            const auto p = CMYKProfile::fromData(file.readAll(), QFileInfo(file).completeBaseName());
            if (p && std::none_of(out.cbegin(), out.cend(), [&](const auto &v) { return v.name == p->name; }))
                out.push_back(*p);
        }
    }
    std::sort(out.begin(), out.end(),
              [](const auto &a, const auto &b) { return a.name.localeAwareCompare(b.name) < 0; });
    return out;
}
} // namespace
QVector<CMYKProfile> installed()
{
    static QMutex lock;
    static FolderDates known;
    static QVector<CMYKProfile> profiles;
    static bool read_ = false;
    const QStringList roots = folders();
    const FolderDates changed = changeDates(roots);
    const QMutexLocker guard(&lock);
    if (!read_ || known != changed) {
        profiles = read(roots);
        known = changed;
        read_ = true;
    }
    return profiles;
}
std::optional<CMYKProfile> generic(const QVector<CMYKProfile> &from)
{
    for (const char *name : {"Generic CMYK Profile", "default_cmyk"})
        for (const CMYKProfile &profile : from)
            if (profile.name == QLatin1String(name)) return profile;
    return from.isEmpty() ? std::nullopt : std::optional<CMYKProfile>(from.first());
}
CMYKProfile adopt(const CMYKProfile &profile)
{
    for (const CMYKProfile &known : installed())
        if (known.data == profile.data) {
            choose(known);
            return known;
        }
    QDir().mkpath(loadedFolder());
    QString file = profile.name;
    file.replace(QLatin1Char('/'), QLatin1Char('-'));
    QSaveFile out(loadedFolder() + QLatin1Char('/') + file + QStringLiteral(".icc"));
    if (out.open(QIODevice::WriteOnly) && out.write(profile.data) == profile.data.size()) (void)out.commit();
    choose(profile);
    return profile;
}
std::optional<CMYKProfile> chosen()
{
    return chosen(installed());
}
std::optional<CMYKProfile> chosen(const QVector<CMYKProfile> &from)
{
    QSettings settings;
    const auto data = settings.value(QStringLiteral("cmykProfileData")).toByteArray();
    if (const auto p =
            CMYKProfile::fromData(data, settings.value(QStringLiteral("cmykProfileName")).toString()))
        return p;
    return generic(from);
}
bool choose(const CMYKProfile &p)
{
    if (!CMYKProfile::fromData(p.data, p.name))
        return false;
    QSettings s;
    s.setValue(QStringLiteral("cmykProfileData"), p.data);
    s.setValue(QStringLiteral("cmykProfileName"), p.name);
    return true;
}
std::optional<CMYKProfile> load(const QString &path)
{
    QFile file(path);
    if (file.size() > 16 * 1024 * 1024 || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    auto p = CMYKProfile::fromData(file.readAll(), QFileInfo(path).completeBaseName());
    if (!p)
        return std::nullopt;
    const QString root = loadedFolder();
    QDir().mkpath(root);
    QSaveFile out(root + QLatin1Char('/') + QFileInfo(path).fileName());
    if (!out.open(QIODevice::WriteOnly) || out.write(p->data) != p->data.size() || !out.commit())
        return std::nullopt;
    choose(*p);
    return p;
}
QByteArray inks(const QImage &source, const CMYKProfile &p, const QColor &matte)
{
    if (source.isNull())
        return {};
    cmsHPROFILE rgb = cmsCreate_sRGBProfile(),
                cmyk = cmsOpenProfileFromMem(p.data.constData(), cmsUInt32Number(p.data.size()));
    if (!cmyk) {
        cmsCloseProfile(rgb);
        return {};
    }
    cmsHTRANSFORM transform = cmsCreateTransform(
        rgb, TYPE_RGB_8, cmyk, TYPE_CMYK_8, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
    cmsCloseProfile(rgb);
    cmsCloseProfile(cmyk);
    if (!transform)
        return {};
    QImage opaque(source.size(), QImage::Format_RGB888);
    opaque.fill(matte);
    {
        QPainter painter(&opaque);
        painter.drawImage(0, 0, source);
    }
    QByteArray out(qsizetype(source.width()) * source.height() * 4, Qt::Uninitialized);
    for (int y = 0; y < source.height(); ++y)
        cmsDoTransform(transform, opaque.constScanLine(y), out.data() + qsizetype(y) * source.width() * 4,
                       source.width());
    cmsDeleteTransform(transform);
    return out;
}
QImage fromInks(const QByteArray &data, const QSize &size, const CMYKProfile &p)
{
    if (size.width() < 1 || size.height() < 1 || data.size() != qint64(size.width()) * size.height() * 4)
        return {};
    cmsHPROFILE rgb = cmsCreate_sRGBProfile(),
                cmyk = cmsOpenProfileFromMem(p.data.constData(), cmsUInt32Number(p.data.size()));
    if (!cmyk) {
        cmsCloseProfile(rgb);
        return {};
    }
    cmsHTRANSFORM transform = cmsCreateTransform(
        cmyk, TYPE_CMYK_8, rgb, TYPE_RGB_8, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_BLACKPOINTCOMPENSATION);
    cmsCloseProfile(rgb);
    cmsCloseProfile(cmyk);
    if (!transform)
        return {};
    QImage out(size, QImage::Format_RGB888);
    for (int y = 0; y < size.height(); ++y)
        cmsDoTransform(transform, data.constData() + qsizetype(y) * size.width() * 4, out.scanLine(y),
                       size.width());
    cmsDeleteTransform(transform);
    return out;
}
QImage proof(const QImage &source, const CMYKProfile &p, bool gamutWarning, bool showProof)
{
    QImage straight = source.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < straight.height(); ++y) {
        auto *row = straight.scanLine(y);
        for (int x = 0; x < straight.width(); ++x)
            row[x * 4 + 3] = 255;
    }
    const QByteArray data = inks(straight, p);
    QImage out = fromInks(data, source.size(), p).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    if (out.isNull())
        return source;
    const QImage alpha = source.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    for (int y = 0; y < out.height(); ++y) {
        auto *dst = out.scanLine(y);
        const auto *src = alpha.constScanLine(y);
        for (int x = 0; x < out.width(); ++x) {
            bool outside = false;
            for (int c = 0; c < 3; ++c)
                outside |= std::abs(int(dst[x * 4 + c]) - int(straight.constScanLine(y)[x * 4 + c])) > 10;
            for (int c = 0; c < 3; ++c) {
                const int value = gamutWarning && outside ? 128
                                  : showProof             ? dst[x * 4 + c]
                                                          : straight.constScanLine(y)[x * 4 + c];
                dst[x * 4 + c] = uchar(value * src[x * 4 + 3] / 255);
            }
            dst[x * 4 + 3] = src[x * 4 + 3];
        }
    }
    return out;
}
} // namespace CMYK
} // namespace compositor
