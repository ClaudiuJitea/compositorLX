#pragma once

#include <QByteArray>
#include <QImage>
#include <QString>

namespace compositor {

class ImageImporter final {
public:
    // A CMYK image (JPEG, TIFF) is converted through its own profile, or the generic one when it names none, and
    // `cmykProfile` gets that profile's ICC data; it's left empty for any other image.
    static QImage read(const QString &path, QString *error = nullptr, QByteArray *cmykProfile = nullptr);
};

} // namespace compositor
