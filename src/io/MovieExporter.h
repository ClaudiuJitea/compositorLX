#pragma once

#include "core/Document.h"

#include <QColor>
#include <QSize>
#include <QString>
#include <QVector>
#include <functional>

namespace compositor {

enum class MovieQuality { High, Medium, Low };

// File › Export As… as a movie (mac 2.2 MovieExporter): the longest movie layer played through, with its sound, and the
// document flattened around each of its frames as every other export flattens it. FFmpeg reads, times and encodes the frames.
namespace MovieExporter {
inline constexpr int maxSide = 8192;

// The movies an export plays, leaving out hidden layers and those inside hidden folders.
[[nodiscard]] QVector<Layer> movieLayers(const Document &document);
// This build's FFmpeg can write one.
[[nodiscard]] bool isAvailable();
// A quality's file size, next to High's.
[[nodiscard]] double share(MovieQuality quality);
// Encoders take even sides only.
[[nodiscard]] QSize encodedSize(const QSize &size);
// About how many bytes the movie takes at High; the others take their `share` of it. 0, with `error` set, when there's
// nothing to export.
[[nodiscard]] qint64 estimatedSize(const Document &document, const QSize &size, QString *error = nullptr);
// Written beside `path` and moved in when whole, so a canceled or failed export leaves what was there. `progress` is told
// how much is done, 0–1, and returns false to cancel; `error` is then empty.
bool write(const Document &document, const QSize &size, MovieQuality quality, const QColor &background, const QString &path,
           QString *error, const std::function<bool(double)> &progress = {});
} // namespace MovieExporter

} // namespace compositor
