#include "rendering/Pixelate.h"
#include "rendering/DeepImage.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace compositor::Pixelate {
QImage apply(const QImage &image, double cell, const QPointF &origin)
{
    if (DeepImage::isDeep(image)) return DeepImage::through(image, [&](const QImage &low) { return apply(low, cell, origin); });
    if (image.isNull() || !std::isfinite(cell) || cell <= 1 || !std::isfinite(origin.x()) || !std::isfinite(origin.y())) return image;
    QImage result = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    const int width = result.width(), height = result.height();
    uchar *bits = result.bits();
    const qsizetype stride = result.bytesPerLine();
    const auto block = [cell](int pixel, double start) { return qint64(std::floor((pixel + 0.5 - start) / cell)); };
    std::vector<int> blocks(static_cast<size_t>(width));
    const qint64 first = block(0, origin.x());
    for (int x = 0; x < width; ++x) blocks[size_t(x)] = int(block(x, origin.x()) - first);
    const int count = blocks.back() + 1;
    // The first row of each band of blocks, then the height.
    std::vector<int> bands;
    for (int y = 0; y < height; ++y) if (y == 0 || block(y, origin.y()) != block(y - 1, origin.y())) bands.push_back(y);
    bands.push_back(height);
    #pragma omp parallel for schedule(dynamic)
    for (int band = 0; band < int(bands.size()) - 1; ++band) {
        std::vector<quint64> sums(size_t(count) * 4), pixels(static_cast<size_t>(count));
        for (int y = bands[size_t(band)]; y < bands[size_t(band) + 1]; ++y) {
            const uchar *line = bits + y * stride;
            for (int x = 0; x < width; ++x) {
                const size_t b = size_t(blocks[size_t(x)]);
                for (int c = 0; c < 4; ++c) sums[b * 4 + c] += line[x * 4 + c];
                ++pixels[b];
            }
        }
        for (size_t b = 0; b < size_t(count); ++b)
            if (pixels[b]) for (int c = 0; c < 4; ++c) sums[b * 4 + c] = (sums[b * 4 + c] + pixels[b] / 2) / pixels[b];
        for (int y = bands[size_t(band)]; y < bands[size_t(band) + 1]; ++y) {
            uchar *line = bits + y * stride;
            for (int x = 0; x < width; ++x) for (int c = 0; c < 4; ++c) line[x * 4 + c] = uchar(sums[size_t(blocks[size_t(x)]) * 4 + c]);
        }
    }
    return result;
}
} // namespace compositor::Pixelate
