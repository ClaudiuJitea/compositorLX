#pragma once
#include "core/Document.h"
#include <functional>
#include <optional>
namespace compositor {
class GifIO {
public:
    static std::optional<GifAnimation> read(const QByteArray &data, QString *error = nullptr);
    static std::optional<GifAnimation> readFile(const QString &path, QString *error = nullptr);
    static QJsonObject metadata(const GifAnimation &animation, const QString &id);
    static bool restoreMetadata(GifAnimation &animation, const QJsonObject &metadata, QString *error);
    static bool write(const Document &document, const QString &path, const QSize &size, bool loop, bool transparency, QString *error = nullptr);
    // The animated GIF as written, in memory (mac GIFExporter.encode), for Export As to preview and size before it's
    // saved. `progress` hears each frame as it's encoded (done, total) and stops the encoding by returning false.
    static std::optional<QByteArray> encode(const Document &document, const QSize &size, bool loop, bool transparency,
                                            QString *error = nullptr, const std::function<bool(int, int)> &progress = {});
};
}
