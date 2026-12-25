#include "rendering/GpuOperations.h"
#include "rendering/DeepImage.h"
#include "rendering/ProgressiveBlur.h"
#include "AdjustPixels.h"
#include <array>
#include <cstring>
#include <QColorSpace>
#include <algorithm>
#include <cmath>
#include <functional>
#include <mutex>

namespace compositor::GpuOperations {
namespace {
// Automatic's cost for the Camera Raw table (tools/FeatureBenchmark); see cameraRawLookup.
constexpr double cameraRawLookupCost = 8;
QImage runLocal(const QImage &image, int halo, const std::function<QImage(const QImage &)> &run) {
    QImage result = run(image);
    if (!result.isNull())
        return result;
    // Large convolutions use overlapping tiles. The halo covers every pass, so the
    // interior has exactly the same boundary samples as a full-surface evaluation.
    if (image.width() <= 1024 && image.height() <= 1024)
        return {};
    result = QImage(image.size(), image.format());
    if (result.isNull())
        return {};
    for (int y = 0; y < image.height(); y += 512)
        for (int x = 0; x < image.width(); x += 512) {
            QRect interior(x, y, std::min(512, image.width() - x), std::min(512, image.height() - y));
            const QRect region = interior.adjusted(-halo, -halo, halo, halo).intersected(image.rect());
            const QImage part = run(image.copy(region));
            if (part.isNull())
                return {};
            const int bytes = image.depth() / 8;
            for (int row = 0; row < interior.height(); ++row)
                std::copy_n(part.constScanLine(interior.y() - region.y() + row) + (interior.x() - region.x()) * bytes,
                            interior.width() * bytes, result.scanLine(interior.y() + row) + interior.x() * bytes);
        }
    result.setDotsPerMeterX(image.dotsPerMeterX());
    result.setDotsPerMeterY(image.dotsPerMeterY());
    result.setColorSpace(image.colorSpace());
    for (const auto &key : image.textKeys())
        result.setText(key, image.text(key));
    return result;
}
} // namespace
QImage gaussian(const QImage &image, double radius, bool bytes) {
    if (!std::isfinite(radius) || radius <= 0 || !GpuRenderer::shouldAttempt(image.size(), 32))
        return {};
    radius = std::clamp(radius, .1, 250.);
    return runLocal(image, int(std::ceil(radius * 3)) + 6, [&](const QImage &tile) {
        GpuGraph graph;
        int at = graph.gaussian(graph.source(tile), radius, bytes);
        return graph.execute(at, tile.format());
    });
}
// Automatic costs from tools/GpuBenchmark (1080p, cold, Iris Xe): Black & White and Color Balance gain
// ~30-40×, Exposure only ~1.1× since its CPU lookup table; Invert is faster on the CPU (memory bound).
static double cost(GpuOp op) {
    switch (op) {
    case GpuOp::BlackWhite:
    case GpuOp::ColorBalance:
    case GpuOp::Exposure:
        return 16;
    case GpuOp::Invert:
        return 1;
    default:
        return 8;
    }
}
QImage simple(const QImage &image, GpuOp op, const GpuParameters &p, unsigned quantization) {
    if (!GpuRenderer::shouldAttempt(image.size(), cost(op)))
        return {};
    return runLocal(image, 0, [&](const QImage &tile) {
        GpuGraph graph;
        return graph.execute(graph.pass(op, graph.source(tile), -1, p, quantization), tile.format());
    });
}
QImage lookup(const QImage &image, const float *tables) {
    // Levels/Curves: ~10× faster than the single-threaded CPU table at 1080p.
    if (!GpuRenderer::shouldAttempt(image.size(), 8))
        return {};
    QImage table(256, 1, QImage::Format_RGBA32FPx4_Premultiplied);
    auto *data = reinterpret_cast<float *>(table.bits());
    for (int i = 0; i < 256; ++i) {
        for (int c = 0; c < 3; ++c)
            data[i * 4 + c] = tables[c * 256 + i];
        data[i * 4 + 3] = 1;
    }
    return runLocal(image, 0, [&](const QImage &tile) {
        GpuGraph graph;
        int in = graph.source(tile), lut = graph.source(table);
        return graph.execute(graph.pass(GpuOp::Lookup, in, lut, {}, 1), tile.format());
    });
}
QImage cube(const QImage &image, const float *values, int grid, int clipping) {
    // This CPU kernel is already parallel and faster than upload/readback in the
    // measured standalone Camera RAW path. Keep GPU execution available for testing
    // and explicit GPU mode; resident graph cube passes do not need this boundary.
    if (!values || grid < 2 || grid > 65 || !GpuRenderer::shouldAttempt(image.size(), 1))
        return {};
    QImage table(grid * grid, grid, QImage::Format_RGBA32FPx4_Premultiplied);
    auto *data = reinterpret_cast<float *>(table.bits());
    for (int i = 0; i < grid * grid * grid; ++i) {
        for (int c = 0; c < 3; ++c)
            data[i * 4 + c] = values[i * 3 + c];
        data[i * 4 + 3] = 1;
    }
    GpuParameters p{};
    p[GpuParam::Cube::grid] = grid;
    p[GpuParam::Cube::clipping] = clipping;
    return runLocal(image, 0, [&](const QImage &tile) {
        GpuGraph graph;
        int in = graph.source(tile), lut = graph.source(table);
        return graph.execute(graph.pass(GpuOp::Cube, in, lut, p, 1), tile.format());
    });
}
int appendThresholdBloom(GpuGraph &graph, int input, double amount, double radius, double threshold, bool deep, unsigned quantization) {
    const QSize size = graph.nodes()[size_t(input)].size;
    const int pad = int(std::ceil(radius * 3)) + 2;
    // Room of clear pixels around the picture, and later the picture cut out of it again.
    const auto shifted = [&](int from, QSize source, int by, QSize to, unsigned precision) {
        using T = GpuParam::Transform;
        GpuParameters t{};
        t[T::m11] = t[T::m22] = t[T::opacity] = 1;
        t[T::dx] = t[T::dy] = float(by);
        t[T::sourceWidth] = float(source.width());
        t[T::sourceHeight] = float(source.height());
        return graph.pass(GpuOp::Transform, from, -1, t, precision, to);
    };
    const QSize wide(size.width() + 2 * pad, size.height() + 2 * pad);
    const int picture = shifted(input, size, -pad, wide, graph.nodes()[size_t(input)].quantization);
    using B = GpuParam::Bloom;
    GpuParameters p{};
    p[B::deep] = deep ? 1 : 0;
    p[B::amount] = float(std::clamp(amount, 0., 100.) / 50);
    p[B::cutoff] = float(std::min(.999, std::clamp(threshold, 0., 100.) / 100));
    p[B::gain] = float(1 / std::min(.1, 1 - double(p[B::cutoff])));
    const auto stage = [&](int number, int from, int auxiliary) {
        p[B::stage] = float(number);
        return graph.pass(GpuOp::Bloom, from, auxiliary, p);
    };
    const int coverage = graph.gaussian(stage(2, picture, -1), radius);
    const int kept = stage(3, picture, coverage);
    const int lights = graph.gaussian(stage(1, picture, -1), radius);
    return shifted(stage(5, picture, stage(4, kept, lights)), wide, pad, size, quantization);
}
QImage bloom(const QImage &image, double amount, double radius, bool deep, double threshold) {
    if (!std::isfinite(amount) || amount <= 0 || !std::isfinite(radius) || radius <= 0 ||
        !GpuRenderer::shouldAttempt(image.size(), 32))
        return {};
    radius = std::clamp(radius, .1, 150.);
    GpuParameters p{};
    p[GpuParam::Bloom::amount] = float(std::clamp(amount, 0., 100.) / 50);
    p[GpuParam::Bloom::deep] = deep ? 1 : 0;
    if (threshold > 0)
        return runLocal(image, int(std::ceil(radius * 3)) + 6, [&](const QImage &tile) {
            GpuGraph graph;
            return graph.execute(appendThresholdBloom(graph, graph.source(tile), amount, radius, threshold, deep, deep ? 0 : 1), tile.format());
        });
    return runLocal(image, int(std::ceil(radius * 3)) + 6, [&](const QImage &tile) {
        GpuGraph graph;
        int in = graph.source(tile), blur = graph.gaussian(in, radius, !deep);
        return graph.execute(graph.pass(GpuOp::Bloom, in, blur, p, deep ? 0 : 1), tile.format());
    });
}
int appendMotion(GpuGraph &graph, int input, double angle, double distance, unsigned quantization, QPoint origin, bool carryEdges) {
    if (!std::isfinite(angle) || !std::isfinite(distance) || distance <= 0)
        return input;
    const double radians = std::clamp(angle, -90., 90.) * M_PI / 180, dx = std::cos(radians), dy = -std::sin(radians);
    const bool horizontal = std::abs(dx) >= std::abs(dy);
    const double major = horizontal ? dx : dy;
    GpuParameters p{};
    p[GpuParam::MotionBlur::horizontal] = horizontal ? 1 : 0;
    p[GpuParam::MotionBlur::slope] = float((horizontal ? dy : dx) / major);
    p[GpuParam::MotionBlur::reach] = float(std::lround(std::clamp(distance, 1., 2000.) * std::abs(major) / 2));
    p[GpuParam::MotionBlur::origin] = float(horizontal ? origin.x() : origin.y());
    p[GpuParam::MotionBlur::carry] = carryEdges ? 1 : 0;
    return graph.pass(GpuOp::MotionBlur, input, -1, p, quantization);
}
int appendExtended(GpuGraph &graph, int input, int room, unsigned quantization, const std::function<int(int)> &blur) {
    if (input < 0)
        return -1;
    const QSize size = graph.nodes()[size_t(input)].size, wide(size.width() + 2 * room, size.height() + 2 * room);
    const auto moved = [&](int from, QSize source, int by, QSize to) {
        using C = GpuParam::Copy;
        GpuParameters p{};
        p[C::dx] = p[C::dy] = float(by);
        p[C::sourceWidth] = float(source.width());
        p[C::sourceHeight] = float(source.height());
        return graph.pass(GpuOp::Copy, from, -1, p, quantization, to);
    };
    const int blurred = blur(moved(input, size, -room, wide));
    return blurred < 0 ? -1 : moved(blurred, wide, room, size);
}
QImage motion(const QImage &image, double angle, double distance, bool carryEdges, QPoint origin) {
    if (!std::isfinite(angle) || !std::isfinite(distance) || distance <= 0 ||
        !GpuRenderer::shouldAttempt(image.size(), 16))
        return {};
    GpuGraph graph;
    return graph.execute(appendMotion(graph, graph.source(image), angle, distance, image.depth() <= 32 ? 1 : 0, origin, carryEdges),
                         image.format());
}
bool cameraRawLookup(QImage &pixels, const float *table, int grid, RenderBackend backend) {
    if (pixels.format() != QImage::Format_RGBA8888_Premultiplied || pixels.isNull() || !table ||
        !camera_raw_lookup_is_valid(table, grid))
        return false;
    if (backend == RenderBackend::Cpu ||
        (backend == RenderBackend::Auto && !GpuRenderer::shouldAttempt(pixels.size(), cameraRawLookupCost)))
        return false;
    // The table as one float channel, kept for as long as the same table comes back (a slider held still).
    static std::mutex mutex;
    static std::shared_ptr<const std::vector<float>> cached;
    const size_t count = size_t(grid) * grid * grid * 3;
    std::shared_ptr<const std::vector<float>> values;
    {
        std::lock_guard lock(mutex);
        if (!cached || cached->size() != count || !std::equal(cached->begin(), cached->end(), table))
            cached = std::make_shared<const std::vector<float>>(table, table + count);
        values = cached;
    }
    GpuGraph graph;
    GpuParameters p{};
    p[GpuParam::CameraRawLookup::grid] = float(grid);
    const int lookup = graph.pass(GpuOp::CameraRawLookup, graph.source(pixels), graph.channel(values, QSize(int(count), 1)), p);
    QImage result = graph.execute(lookup, QImage::Format_RGBA8888_Premultiplied, backend == RenderBackend::Vulkan ? RenderBackend::Vulkan : RenderBackend::Auto);
    if (result.isNull() || result.size() != pixels.size())
        return false;
    // Alpha came back as the "redo" mark: the CPU redoes those pixels and every pixel gets its own alpha again.
    const int width = pixels.width(), height = pixels.height();
    std::vector<uint8_t> uncertain(size_t(width) * height);
    #pragma omp parallel for schedule(static)
    for (int y = 0; y < height; ++y) {
        const uchar *source = pixels.constScanLine(y);
        uchar *out = result.scanLine(y);
        uint8_t *mark = uncertain.data() + size_t(y) * width;
        for (int x = 0; x < width; ++x) {
            mark[x] = out[x * 4 + 3] == 0 && source[x * 4 + 3] != 0;
            out[x * 4 + 3] = source[x * 4 + 3];
        }
    }
    camera_raw_repair_lookup(result.bits(), pixels.constBits(), uncertain.data(), size_t(width), size_t(height),
                             size_t(result.bytesPerLine()), table, grid);
    result.setColorSpace(pixels.colorSpace());
    result.setDotsPerMeterX(pixels.dotsPerMeterX());
    result.setDotsPerMeterY(pixels.dotsPerMeterY());
    for (const auto &key : pixels.textKeys())
        result.setText(key, pixels.text(key));
    pixels = result;
    return true;
}
int appendHueSaturation(GpuGraph &graph, int input, const HueSaturationSettings &settings, unsigned quantization) {
    const auto responses = RasterOperations::hueSaturationResponses(settings);
    QImage table(361, 1, QImage::Format_RGBA32FPx4_Premultiplied);
    auto *values = reinterpret_cast<float *>(table.bits());
    for (int i = 0; i <= 360; ++i) {
        for (int c = 0; c < 3; ++c)
            values[i * 4 + c] = float(responses[size_t(i)][size_t(c)]);
        values[i * 4 + 3] = 1;
    }
    const auto &master = settings.adjustments[size_t(settings.range)];
    const double hue = std::fmod(master.hue, 360.);
    GpuParameters p{};
    p[GpuParam::HueSaturation::colorize] = settings.colorize;
    p[GpuParam::HueSaturation::hue] = float((hue < 0 ? hue + 360 : hue) / 360);
    p[GpuParam::HueSaturation::saturation] = float(std::clamp(master.saturation / 100, 0., 1.));
    p[GpuParam::HueSaturation::lightness] = float(master.lightness / 100);
    return graph.pass(GpuOp::HueSaturation, input, graph.source(table), p, quantization);
}
int appendGradientMap(GpuGraph &graph, int input, const std::array<uint8_t, 768> &table, unsigned quantization) {
    QImage ramp(256, 1, QImage::Format_RGBA32FPx4_Premultiplied);
    auto *values = reinterpret_cast<float *>(ramp.bits());
    for (int i = 0; i < 256; ++i) {
        for (int c = 0; c < 3; ++c)
            values[i * 4 + c] = table[size_t(i) * 3 + size_t(c)] / 255.f;
        values[i * 4 + 3] = 1;
    }
    return graph.pass(GpuOp::GradientMap, input, graph.source(ramp), {}, quantization);
}
int appendBlackWhite(GpuGraph &graph, int input, const float *weights, bool tint, double tintHue, double tintSaturation,
                     unsigned quantization) {
    GpuParameters p{};
    for (int i = 0; i < 6; ++i)
        p[GpuParam::BlackWhite::red + i] = weights[i];
    p[GpuParam::BlackWhite::tint] = tint ? 1 : 0;
    p[GpuParam::BlackWhite::tintHue] = float(tintHue / 360);
    p[GpuParam::BlackWhite::tintSaturation] = float(tintSaturation);
    return graph.pass(GpuOp::BlackWhite, input, -1, p, quantization);
}
int appendColorBalance(GpuGraph &graph, int input, const float *shadows, const float *midtones, const float *highlights,
                       bool preserveLuminosity, unsigned quantization) {
    GpuParameters p{};
    for (int i = 0; i < 3; ++i) {
        p[GpuParam::ColorBalance::shadowRed + i] = shadows[i];
        p[GpuParam::ColorBalance::midRed + i] = midtones[i];
        p[GpuParam::ColorBalance::highlightRed + i] = highlights[i];
    }
    p[GpuParam::ColorBalance::preserveLuminosity] = preserveLuminosity ? 1 : 0;
    return graph.pass(GpuOp::ColorBalance, input, -1, p, quantization);
}
int appendNoise(GpuGraph &graph, int input, float amount, bool gaussian, bool monochromatic, quint32 seed, QPoint origin,
                unsigned quantization) {
    GpuParameters p{};
    p[GpuParam::Noise::amount] = amount;
    p[GpuParam::Noise::gaussian] = gaussian ? 1 : 0;
    p[GpuParam::Noise::monochromatic] = monochromatic ? 1 : 0;
    p[GpuParam::Noise::seedLow] = float(seed & 0xffffu);
    p[GpuParam::Noise::seedHigh] = float(seed >> 16);
    p[GpuParam::Noise::originX] = float(origin.x());
    p[GpuParam::Noise::originY] = float(origin.y());
    return graph.pass(GpuOp::Noise, input, -1, p, quantization);
}
int appendGrain(GpuGraph &graph, int input, double amount, double size, double roughness, quint32 seed, QPointF origin,
                double unitsPerPixel, unsigned quantization) {
    if (!(amount > 0) || !(unitsPerPixel > 0))
        return input;
    GpuParameters p{};
    p[GpuParam::Grain::amount] = float(std::clamp(amount, 0., 100.));
    p[GpuParam::Grain::size] = float(std::clamp(size, .5, 20.));
    p[GpuParam::Grain::roughness] = float(std::clamp(roughness, 0., 100.));
    p[GpuParam::Grain::seedLow] = float(seed & 0xffffu);
    p[GpuParam::Grain::seedHigh] = float(seed >> 16);
    p[GpuParam::Grain::originX] = float(origin.x());
    p[GpuParam::Grain::originY] = float(origin.y());
    p[GpuParam::Grain::unitsPerPixel] = float(unitsPerPixel);
    return graph.pass(GpuOp::Grain, input, -1, p, quantization);
}
int appendProgressive(GpuGraph &graph, int original, const ProgressiveBlurSettings &s, unsigned precision) {
    double low = std::clamp(s.from, 0., 250.), high = std::clamp(s.to, 0., 250.);
    if (s.inverted)
        std::swap(low, high);
    const double strongest = std::max(low, high);
    if (strongest <= 0)
        return original;
    QPointF delta = s.end - s.start;
    if (std::hypot(delta.x(), delta.y()) < 1)
        delta = {0, 1};
    int previous = original, result = -1;
    for (int level = 1; level <= 12; ++level) {
        int blurred = graph.gaussian(original, strongest * level / 12);
        // The CPU pyramid converts each blurred level back to the source format.
        blurred = graph.pass(GpuOp::Copy, blurred, -1, {}, precision);
        using P = GpuParam::ProgressiveMix;
        GpuParameters p{};
        p[P::startX] = s.start.x();
        p[P::startY] = s.start.y();
        p[P::deltaX] = delta.x();
        p[P::deltaY] = delta.y();
        p[P::radial] = s.radial ? 1 : 0;
        p[P::low] = low;
        p[P::high] = high;
        p[P::strongest] = strongest;
        p[P::level] = level;
        int candidate = graph.pass(GpuOp::ProgressiveMix, previous, blurred, p);
        if (result < 0)
            result = candidate;
        else {
            GpuParameters add{};
            add[GpuParam::Mix::amount] = -1;
            result = graph.pass(GpuOp::Mix, result, candidate, add);
        }
        previous = blurred;
    }
    return result;
}
QImage progressive(const QImage &image, const ProgressiveBlurSettings &s) {
    if (!GpuRenderer::shouldAttempt(image.size(), 100))
        return {};
    const unsigned precision = DeepImage::isHDR(image)    ? (image.depth() == 64 ? 3 : 0)
                               : DeepImage::isDeep(image) ? 2
                                                          : 1;
    GpuGraph graph;
    const int output = appendProgressive(graph, graph.source(image), s, precision);
    return graph.execute(output, DeepImage::canonical(image).format());
}
int appendRgbSplit(GpuGraph &graph, int input, const RgbSplitSettings &s, unsigned edges, QPoint origin) {
    const QSize size = graph.nodes()[input].size;
    for (double n : {s.distance, s.blur, s.angle, s.reach, s.center.x(), s.center.y()})
        if (!std::isfinite(n) || std::abs(n) > 1e7) {
            return -1;
        }
    // The deterministic sample jitter depends only on image coordinates. Cache the last two planes (the image's, and
    // the padded streaks' with blur) as float channels so slider changes reuse both their CPU data and their uploads.
    struct Noise { std::shared_ptr<const std::vector<float>> plane; QSize size; QPoint origin; };
    static std::mutex mutex;
    static std::array<Noise, 2> cache;
    const auto noiseFor = [&](QSize planeSize, QPoint planeOrigin) {
        std::lock_guard lock(mutex);
        for (const Noise &n : cache) if (n.plane && n.size == planeSize && n.origin == planeOrigin) return n.plane;
        auto next = std::make_shared<std::vector<float>>(size_t(planeSize.width()) * planeSize.height());
        #pragma omp parallel for if(planeSize.width() * planeSize.height() > 65536)
        for (int y = 0; y < planeSize.height(); ++y)
            for (int x = 0; x < planeSize.width(); ++x) {
                const double hash = std::sin((x + planeOrigin.x()) * 12.9898 + (y + planeOrigin.y()) * 78.233) * 43758.5453;
                (*next)[size_t(y) * planeSize.width() + x] = float(hash - std::floor(hash));
            }
        cache[1] = cache[0];
        cache[0] = Noise{next, planeSize, planeOrigin};
        return std::shared_ptr<const std::vector<float>>(next);
    };
    const double radians = s.angle * M_PI / 180;
    if (s.smearSamples() > 1) {
        // Two passes, as macOS's since 79f98de: the streaks into a copy padded by the spectrum's reach, then the
        // spectrum read from it.
        const int pad = s.twoPassPad(size);
        const QSize padded(size.width() + pad * 2, size.height() + pad * 2);
        using S = GpuParam::RgbSmear;
        GpuParameters first{};
        first[S::blur] = s.blur;
        first[S::directionX] = std::cos(radians);
        first[S::directionY] = -std::sin(radians);
        first[S::centerX] = s.center.x();
        first[S::centerY] = s.center.y();
        first[S::reach] = s.reach;
        first[S::radial] = s.radial ? 1 : 0;
        first[S::smearSamples] = s.smearSamples();
        first[S::edges] = edges & 15;
        first[S::pad] = pad;
        const int streaks = graph.pass(GpuOp::RgbSmear, input, graph.channel(noiseFor(padded, origin - QPoint(pad, pad)), padded),
                                       first, 0, padded);
        using T = GpuParam::RgbSpectrum;
        GpuParameters second{};
        second[T::distance] = s.distance;
        second[T::directionX] = std::cos(radians);
        second[T::directionY] = -std::sin(radians);
        second[T::centerX] = s.center.x();
        second[T::centerY] = s.center.y();
        second[T::reach] = s.reach;
        second[T::radial] = s.radial ? 1 : 0;
        second[T::spectralSamples] = s.spectralSamples();
        second[T::pad] = pad;
        return graph.pass(GpuOp::RgbSpectrum, streaks, graph.channel(noiseFor(size, origin), size), second, 0, size);
    }
    using P = GpuParam::RgbSplit;
    GpuParameters p{};
    p[P::distance] = s.distance;
    p[P::blur] = s.blur;
    p[P::directionX] = std::cos(radians);
    p[P::directionY] = -std::sin(radians);
    p[P::centerX] = s.center.x();
    p[P::centerY] = s.center.y();
    p[P::reach] = s.reach;
    p[P::radial] = s.radial ? 1 : 0;
    p[P::spectralSamples] = s.spectralSamples();
    p[P::smearSamples] = s.smearSamples();
    p[P::edges] = edges & 15;
    return graph.pass(GpuOp::RgbSplit, input, graph.channel(noiseFor(size, origin), size), p);
}
QImage rgbSplit(const QImage &image, const RgbSplitSettings &s, unsigned edges, GpuExecution *report) {
    if (qint64(image.width()) * image.height() <= (qint64(1) << 22)) {
        GpuGraph graph;
        const int output = appendRgbSplit(graph, graph.source(image), s, edges);
        return graph.execute(output, image.format(), RenderBackend::Vulkan, report);
    }
    // A large picture goes in bands of rows, each with the split's and the streak's reach above and below, so the padded
    // float copy of the two passes stays within the GPU's memory budget. The jitter keeps the image's own coordinates,
    // so the bands join up exactly as one dispatch would draw them.
    double axis = 1;
    if (s.radial) {
        double farthest = 0;
        for (const QPointF corner : {QPointF(0, 0), QPointF(image.width(), 0), QPointF(0, image.height()), QPointF(image.width(), image.height())})
            farthest = std::max(farthest, std::hypot(corner.x() - s.center.x(), corner.y() - s.center.y()));
        axis = farthest / std::max(s.reach, 1.0);
    }
    const int margin = s.twoPassPad(image.size()) + int(std::ceil(std::clamp(s.blur * axis / 2, 0.0, 1e5))) + 4;
    const int bandRows = std::max(64, int((qint64(1) << 21) / std::max(1, image.width())));
    QImage result(image.size(), image.format());
    const qsizetype bytes = qsizetype(image.width()) * image.depth() / 8;
    for (int top = 0; top < image.height(); top += bandRows) {
        const int bottom = std::min(image.height(), top + bandRows);
        const int from = std::max(0, top - margin), to = std::min(image.height(), bottom + margin);
        RgbSplitSettings band = s;
        band.center.ry() -= from;
        // The band's own top and bottom carry their edge on; the picture's keep the edges asked for.
        const unsigned bandEdges = (edges & 15) | (from > 0 ? 4u : 0u) | (to < image.height() ? 8u : 0u);
        GpuGraph graph;
        const int output = appendRgbSplit(graph, graph.source(image.copy(0, from, image.width(), to - from)), band, bandEdges, QPoint(0, from));
        const QImage piece = graph.execute(output, image.format(), RenderBackend::Vulkan, report);
        if (piece.isNull()) return {};
        for (int y = top; y < bottom; ++y) std::memcpy(result.scanLine(y), piece.constScanLine(y - from), bytes);
    }
    return result;
}
QImage composite(const QImage &image, const QImage &top, int mode, float opacity, unsigned quantization) {
    if (image.size() != top.size() || !GpuRenderer::shouldAttempt(image.size(), 8))
        return {};
    GpuGraph graph;
    int in = graph.source(image), over = graph.source(top);
    GpuParameters p{};
    p[GpuParam::Composite::mode] = mode;
    p[GpuParam::Composite::opacity] = opacity;
    return graph.execute(graph.pass(GpuOp::Composite, in, over, p, quantization), image.format());
}
} // namespace compositor::GpuOperations
