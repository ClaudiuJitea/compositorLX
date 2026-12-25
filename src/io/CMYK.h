#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>
#include <QVector>
#include <optional>
namespace compositor
{
struct CMYKProfile {
    QString name;
    QByteArray data;
    static std::optional<CMYKProfile> fromData(const QByteArray &data, const QString &name = {});
    bool operator==(const CMYKProfile &) const = default;
};
namespace CMYK
{
// Every CMYK profile there is to choose, by name. Read once, and again when a folder has changed since.
QVector<CMYKProfile> installed();
// The profile proofing and CMYK export use: the one last chosen, or a generic one.
std::optional<CMYKProfile> chosen();
std::optional<CMYKProfile> chosen(const QVector<CMYKProfile> &from);
// For a CMYK file that names no profile: macOS's Generic CMYK, or Ghostscript's default here.
std::optional<CMYKProfile> generic(const QVector<CMYKProfile> &from = installed());
// A file came in as CMYK through `profile`: kept, as Load Profile keeps one, and chosen, so proofing and CMYK export go
// back to the inks it was made for.
CMYKProfile adopt(const CMYKProfile &profile);
bool choose(const CMYKProfile &profile);
std::optional<CMYKProfile> load(const QString &path);
QByteArray inks(const QImage &source, const CMYKProfile &profile, const QColor &matte = Qt::white);
QImage fromInks(const QByteArray &inks, const QSize &size, const CMYKProfile &profile);
QImage proof(const QImage &source, const CMYKProfile &profile, bool gamutWarning = false,
             bool showProof = true);
} // namespace CMYK
} // namespace compositor
