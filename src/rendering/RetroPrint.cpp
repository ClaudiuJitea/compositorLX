#include "rendering/RetroPrint.h"
#include "DitherPixels.h"
#include "rendering/DeepImage.h"
#include "rendering/RasterOperations.h"
#include <algorithm>
#include <array>
#include <cmath>

RetroPrintSettings RetroPrintSettings::normalized() const
{
    const auto clamp = [](double value, double low, double high, double fallback) {
        return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
    };
    const RetroPrintSettings defaults;
    return {clamp(dotSize, 3, 48, defaults.dotSize), clamp(ink, 0, 100, defaults.ink), clamp(grain, 0, 100, defaults.grain),
            clamp(separation, 0, 8, defaults.separation), clamp(distress, 0, 100, defaults.distress), clamp(glow, 0, 100, defaults.glow)};
}

QImage RetroPrintSettings::apply(const QImage &image, quint32 seed) const
{
    // Its plates mix the channels (mac FilterKind.mixesChannels).
    if (compositor::DeepImage::isDeep(image))
        return compositor::DeepImage::through(image, [&](const QImage &low) { return apply(low, seed); }, true);
    const RetroPrintSettings s = normalized();
    if (image.isNull() || s.isIdentity()) return image;
    QImage out = image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    const int width = out.width(), height = out.height();
    if (s.glow > 0) {
        // Diffuse just the highlights under the screen. Some of the light takes on the warm paper color.
        QImage lights(out.size(), out.format());
        if (lights.isNull()) return {};
        std::array<float, 256> power;
        for (int i = 0; i < 256; ++i) power[size_t(i)] = float(std::pow(i / 255.0, 12.0));
        const uchar *from = out.constBits();
        uchar *to = lights.bits();
        const qsizetype stride = out.bytesPerLine(), lightStride = lights.bytesPerLine();
        #pragma omp parallel for schedule(static)
        for (int y = 0; y < height; ++y) {
            const uchar *in = from + y * stride;
            uchar *light = to + y * lightStride;
            for (int x = 0; x < width; ++x, in += 4, light += 4) {
                const int a = in[3];
                light[3] = uchar(a);
                if (!a) { light[0] = light[1] = light[2] = 0; continue; }
                float c[3];
                for (int i = 0; i < 3; ++i) c[i] = a == 255 ? power[in[i]] : float(std::pow(std::min(1.0, double(in[i]) / a), 12.0));
                const float warm[3] = {0.95f * c[0] + 0.15f * c[1] + 0.10f * c[2], 0.48f * c[0] + 0.65f * c[1] + 0.08f * c[2],
                                       0.30f * c[0] + 0.17f * c[1] + 0.57f * c[2]};
                for (int i = 0; i < 3; ++i) light[i] = uchar(std::lround(std::clamp(warm[i], 0.f, 1.f) * a));
            }
        }
        compositor::RasterOperations::addGlow(out, lights, std::max(1.0, std::max(width, height) * 0.0075), s.glow / 100 * 2.5);
    }
    retro_print_apply(out.bits(), size_t(width), size_t(height), size_t(out.bytesPerLine()), float(s.dotSize), float(s.ink / 100),
                      float(s.grain / 100), float(s.separation), float(s.distress / 100), seed);
    return out;
}
