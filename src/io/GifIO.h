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
    // The frames an export has (mac GIFExportSchedule): where each starts, in hundredths of a second, and which layers
    // move. Empty with `error` set when a layer's timeline can't be written.
    struct Track { int layer = 0; QVector<int> starts; int end = 0; };
    struct Schedule { QVector<Track> tracks; QVector<int> starts; int end = 0; };
    static std::optional<Schedule> schedule(const Document &document, QString *error = nullptr);
    // `background` is what shows through where the picture is clear, when it isn't kept transparent.
    static bool write(const Document &document, const QString &path, const QSize &size, bool loop, bool transparency, QString *error = nullptr,
                      const QColor &background = Qt::white);
    // The animated GIF as written, in memory (mac GIFExporter.encode), for Export As to preview and size before it's
    // saved. `progress` hears each frame as it's encoded (done, total) and stops the encoding by returning false.
    static std::optional<QByteArray> encode(const Document &document, const QSize &size, bool loop, bool transparency,
                                            QString *error = nullptr, const std::function<bool(int, int)> &progress = {},
                                            const QColor &background = Qt::white);
};
}
