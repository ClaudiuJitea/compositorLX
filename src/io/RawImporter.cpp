#include "io/RawImporter.h"
#include "io/LensCorrection.h"
#include "io/RawColor.h"
#include "rendering/DeepImage.h"

#include <QColorSpace>
#include <QDateTime>
#include <QFileInfo>
#include <QImage>
#include <QTransform>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <unistd.h>
#include <vector>

#if defined(COMPOSITOR_HAVE_LIBRAW)
#include <libraw/libraw.h>
#endif

namespace compositor {

#if defined(COMPOSITOR_HAVE_LIBRAW)
namespace {

struct LibRawCloser { void operator()(libraw_data_t *raw) const { libraw_close(raw); } };
struct LibRawImageCloser { void operator()(libraw_processed_image_t *image) const { libraw_dcraw_clear_mem(image); } };
using LibRawHandle = std::unique_ptr<libraw_data_t, LibRawCloser>;
using LibRawImage = std::unique_ptr<libraw_processed_image_t, LibRawImageCloser>;

// The file opened and its header read, or nothing.
LibRawHandle openRaw(const QString &path)
{
    const QFileInfo file(path);
    if (!file.isFile() || file.size() <= 0 || file.size() > RawImporter::MaxFileBytes) return {};
    LibRawHandle raw(libraw_init(0));
    if (raw && libraw_open_file(raw.get(), path.toUtf8().constData()) != LIBRAW_SUCCESS) raw.reset();
    return raw;
}

// The most pixels any stage of developing the file takes; 0 when it is more than a layer may be.
qint64 largestStage(const libraw_data_t &raw)
{
    int width = raw.sizes.width, height = raw.sizes.height;
    if (raw.sizes.flip == 5 || raw.sizes.flip == 6) std::swap(width, height);
    const double aspect = raw.sizes.pixel_aspect > .001 ? raw.sizes.pixel_aspect : 1.0;
    const int shownWidth = int(aspect > 1 ? std::ceil(width * aspect) : width), shownHeight = int(aspect < 1 ? std::ceil(height / aspect) : height);
    const int side = std::max({int(raw.sizes.raw_width), int(raw.sizes.raw_height), width, height, shownWidth, shownHeight});
    const qint64 pixels = std::max({qint64(raw.sizes.raw_width) * raw.sizes.raw_height, qint64(width) * height, qint64(shownWidth) * shownHeight});
    return side > 0 && side <= RawImporter::MaxDimension && pixels <= RawImporter::MaxDecodedPixels ? pixels : 0;
}

// How this camera sees color, and the white balance it chose.
struct CameraColor {
    bool measured = false;              // false: no matrix for this camera, so LibRaw's own sRGB is taken as it comes
    bool balanced = false;              // the file's values already have the camera's white balance in them
    RawColor::Matrix toRgb{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};     // balanced camera values to linear sRGB, white to white
    RawColor::Matrix fromRgb{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};   // light in linear sRGB to what the sensor reads
    RawColor::Triple asShot{1, 1, 1};   // what the camera multiplied its channels by
    double baseline = 0;                // stops the file asks for before any other change (DNG BaselineExposure)

    // The multipliers that make light at this temperature and tint neutral.
    [[nodiscard]] RawColor::Triple multipliers(double temperature, double tint) const
    {
        RawColor::Triple seen = RawColor::multiply(fromRgb, RawColor::lightColor(temperature, tint));
        for (double &value : seen) value = 1 / std::max(value, 1e-4);
        return seen;
    }
};

// Read before LibRaw processes the frame, which overwrites pre_mul.
CameraColor cameraColor(const libraw_data_t &raw)
{
    CameraColor color;
    const auto &data = raw.color;
    if (raw.idata.dng_version && std::isfinite(data.dng_levels.baseline_exposure) && std::abs(data.dng_levels.baseline_exposure) <= 5)
        color.baseline = data.dng_levels.baseline_exposure;
    if (raw.idata.colors != 3 || !(data.pre_mul[0] > 1e-5f && data.pre_mul[1] > 1e-5f && data.pre_mul[2] > 1e-5f)) return color;
    RawColor::Matrix toRgb{}, inverse{};
    for (size_t i = 0; i < 3; ++i) for (size_t j = 0; j < 3; ++j) toRgb[i][j] = data.rgb_cam[i][j];
    if (!RawColor::invert(toRgb, inverse)) return color;
    color.measured = true;
    color.toRgb = toRgb;
    for (size_t i = 0; i < 3; ++i) for (size_t j = 0; j < 3; ++j) color.fromRgb[i][j] = inverse[i][j] / data.pre_mul[i];
    const bool chosen = data.cam_mul[0] > 1e-5f && data.cam_mul[1] > 1e-5f && data.cam_mul[2] > 1e-5f;
    for (size_t i = 0; i < 3; ++i) color.asShot[i] = chosen ? data.cam_mul[i] : data.pre_mul[i];
    color.balanced = chosen && data.as_shot_wb_applied;
    return color;
}

// A decoded frame: the camera's own colors in linear light, balanced as the camera chose, neutral white at 1. Channels
// that saturate later than white does go past it, up to `clip`.
struct Frame {
    CameraColor color;
    RawColor::Triple clip{1, 1, 1};
    int flip = 0;                                    // still to do, when the lens is corrected first
    int width = 0, height = 0;
    LibRawImage decoded;                             // the full frame, as LibRaw hands it over…
    double scale = 1;                                // …with what its values are multiplied by
    QImage pixels;                                   // or, once reduced or corrected, four floats a pixel

    void row(int y, float *out) const
    {
        if (!pixels.isNull()) { std::copy_n(reinterpret_cast<const float *>(pixels.constScanLine(y)), size_t(width) * 4, out); return; }
        const int colors = decoded->colors;
        const auto *in = reinterpret_cast<const quint16 *>(decoded->data) + size_t(y) * size_t(width) * size_t(colors);
        const float factor = float(scale / 65535);
        for (int x = 0; x < width; ++x, in += colors, out += 4) {
            out[0] = in[0] * factor;
            out[1] = in[colors == 3 ? 1 : 0] * factor;
            out[2] = in[colors == 3 ? 2 : 0] * factor;
            out[3] = 1;
        }
    }
};

bool stopped(const std::atomic<bool> *cancelled) { return cancelled && cancelled->load(); }

// The frame as floats at `size`, each pixel the average of the light that falls on it.
QImage averaged(const Frame &frame, const QSize &size)
{
    QImage result(size, QImage::Format_RGBA32FPx4_Premultiplied);
    if (result.isNull()) return {};
    uchar *bits = result.bits(); const qsizetype stride = result.bytesPerLine();
    const double stepX = double(frame.width) / size.width(), stepY = double(frame.height) / size.height();
    #pragma omp parallel
    {
        std::vector<float> line(size_t(frame.width) * 4);
        std::vector<double> sums(size_t(size.width()) * 4);
        #pragma omp for schedule(static)
        for (int y = 0; y < size.height(); ++y) {
            std::fill(sums.begin(), sums.end(), 0.0);
            const double top = y * stepY, bottom = std::min(double(frame.height), (y + 1) * stepY);
            for (int sy = int(top); sy < frame.height && sy < bottom; ++sy) {
                const double tall = std::min(bottom, sy + 1.0) - std::max(top, double(sy));
                if (tall <= 0) continue;
                frame.row(sy, line.data());
                for (int x = 0; x < size.width(); ++x) {
                    const double left = x * stepX, right = std::min(double(frame.width), (x + 1) * stepX);
                    for (int sx = int(left); sx < frame.width && sx < right; ++sx) {
                        const double part = tall * (std::min(right, sx + 1.0) - std::max(left, double(sx)));
                        if (part > 0) for (size_t c = 0; c < 4; ++c) sums[size_t(x) * 4 + c] += part * line[size_t(sx) * 4 + c];
                    }
                }
            }
            auto *out = reinterpret_cast<float *>(bits + y * stride);
            for (size_t i = 0; i < sums.size(); i += 4)
                for (size_t c = 0; c < 4; ++c) out[i + c] = float(sums[i + c] / sums[i + 3]);
        }
    }
    return result;
}

// What to multiply each pixel by to take `amount` (0…1) of the grain out of its brightness, leaving its color. The grain is
// told apart by size: the frame is split into finer and coarser detail, and in each what is no stronger than the noise
// measured in this very frame goes. Worked on the root of the light, where a sensor's noise is about even throughout.
std::vector<float> quieted(const Frame &frame, float amount, const std::atomic<bool> *cancelled)
{
    const int width = frame.width, height = frame.height;
    const size_t count = size_t(width) * size_t(height);
    std::vector<float> root(count), current, next(count), result(count, 0.0f);
    #pragma omp parallel
    {
        std::vector<float> line(size_t(width) * 4);
        #pragma omp for schedule(static)
        for (int y = 0; y < height; ++y) {
            frame.row(y, line.data());
            for (int x = 0; x < width; ++x) {
                const float *p = line.data() + size_t(x) * 4;
                root[size_t(y) * size_t(width) + size_t(x)] = std::sqrt(std::max(0.0f, p[0] * .25f + p[1] * .5f + p[2] * .25f));
            }
        }
    }
    current = root;
    // How much of plain noise each size of detail holds, for this smoothing (Starck and Murtagh).
    static constexpr std::array<float, 4> share{.889f, .200f, .086f, .041f};
    const auto mirror = [](int at, int size) { while (at < 0 || at >= size) at = at < 0 ? -at : 2 * size - 2 - at; return at; };
    float noise = 0;
    for (size_t level = 0; level < share.size() && std::min(width, height) > (4 << level); ++level) {
        if (stopped(cancelled)) return {};
        const int step = 1 << level;
        static constexpr float weights[5]{1 / 16.f, 4 / 16.f, 6 / 16.f, 4 / 16.f, 1 / 16.f};
        #pragma omp parallel
        {
            std::vector<float> column(static_cast<size_t>(width));
            #pragma omp for schedule(static)
            for (int y = 0; y < height; ++y) {
                const float *rows[5];
                for (int k = 0; k < 5; ++k) rows[k] = current.data() + size_t(mirror(y + (k - 2) * step, height)) * size_t(width);
                for (int x = 0; x < width; ++x)
                    column[size_t(x)] = rows[0][x] * weights[0] + rows[1][x] * weights[1] + rows[2][x] * weights[2] + rows[3][x] * weights[3] + rows[4][x] * weights[4];
                float *out = next.data() + size_t(y) * size_t(width);
                for (int x = 0; x < width; ++x) {
                    float sum = 0;
                    if (x >= 2 * step && x + 2 * step < width) for (int k = 0; k < 5; ++k) sum += weights[k] * column[size_t(x + (k - 2) * step)];
                    else for (int k = 0; k < 5; ++k) sum += weights[k] * column[size_t(mirror(x + (k - 2) * step, width))];
                    out[x] = sum;
                }
            }
        }
        if (level == 0) {
            // The middle size of the finest detail, which is nearly all noise.
            std::vector<float> sizes;
            const size_t stride = std::max<size_t>(1, count / 200000);
            for (size_t i = 0; i < count; i += stride) if (root[i] > 0) sizes.push_back(std::abs(current[i] - next[i]));
            if (sizes.empty()) return {};
            std::nth_element(sizes.begin(), sizes.begin() + std::ptrdiff_t(sizes.size() / 2), sizes.end());
            noise = sizes[sizes.size() / 2] / .6745f / share[0];
        }
        const float least = 3.5f * std::clamp(amount, 0.0f, 1.0f) * noise * share[level];
        #pragma omp parallel for schedule(static)
        for (qint64 i = 0; i < qint64(count); ++i) {
            const float detail = current[size_t(i)] - next[size_t(i)];
            if (std::abs(detail) > least) result[size_t(i)] += detail - least * least / detail;
        }
        current.swap(next);
    }
    #pragma omp parallel for schedule(static)
    for (qint64 i = 0; i < qint64(count); ++i) {
        const float was = root[size_t(i)], now = std::max(0.0f, result[size_t(i)] + current[size_t(i)]);
        const float ratio = was > 1e-4f ? std::min(3.0f, now / was) : 1.0f;
        result[size_t(i)] = ratio * ratio;
    }
    return result;
}

// Brings back what a channel lost where it clipped, from the channels that didn't, then fits what is above white under it.
void recoverHighlights(float *pixel, const float *clip, float most)
{
    float trust[3], total = .02f, light = .02f * most;
    for (int c = 0; c < 3; ++c) {
        const float t = std::clamp((pixel[c] / clip[c] - .92f) / .075f, 0.0f, 1.0f);
        trust[c] = 1 - t * t * (3 - 2 * t);
        total += trust[c]; light += trust[c] * pixel[c];
    }
    constexpr float knee = .6f;
    const float bend = (most - knee) / (1 - knee);
    for (int c = 0; c < 3; ++c) {
        float value = trust[c] * pixel[c] + (1 - trust[c]) * std::max(pixel[c], light / total);
        if (value > knee) {
            const float t = std::min(1.0f, (value - knee) / (most - knee));
            value = knee + (1 - knee) * bend * t / (1 + (bend - 1) * t);
        }
        pixel[c] = value;
    }
}

// A frame's colors at `settings`: white balance, highlights, the camera's matrix, exposure, then the tone curve.
QImage toned(const Frame &frame, const RawDevelopSettings &settings, const std::atomic<bool> *cancelled)
{
    // What the sliders' light asks for against the light the camera assumed, so its own balance comes back exactly.
    RawColor::Triple gain{1, 1, 1};
    if (settings.temperature != settings.asShotTemperature || settings.tint != settings.asShotTint) {
        const auto chosen = frame.color.multipliers(settings.temperature, settings.tint);
        const auto assumed = frame.color.multipliers(settings.asShotTemperature, settings.asShotTint);
        for (size_t c = 0; c < 3; ++c) gain[c] = chosen[c] / assumed[c];
    }
    // White is where the first channel saturates: past it the color can't be told any more.
    const double white = std::min({frame.clip[0] * gain[0], frame.clip[1] * gain[1], frame.clip[2] * gain[2]});
    float gains[3], clip[3], matrix[3][3], most = 1;
    for (size_t c = 0; c < 3; ++c) {
        gains[c] = float(gain[c] / white);
        clip[c] = float(frame.clip[c]) * gains[c];
        most = std::max(most, clip[c]);
        for (size_t j = 0; j < 3; ++j) matrix[c][j] = float(frame.color.toRgb[c][j]);
    }
    const bool recover = settings.highlightRecovery && most > 1.001f;
    const float exposure = float(std::exp2(double(std::clamp(settings.exposure, -3.0f, 3.0f)) + std::max(0.0, frame.color.baseline)));
    // A file that asks to be darkened keeps its white (the DNG specification's exposure curve).
    const float slope = float(std::exp2(std::min(0.0, frame.color.baseline)));
    const float a = 16.0f / 9 * (1 - slope), b = slope - a / 2, c0 = 1 - a - b;
    const RawColor::ToneTable tone(settings.boost);
    const std::vector<float> quiet = settings.noiseReduction > 0 ? quieted(frame, settings.noiseReduction, cancelled) : std::vector<float>();
    if (stopped(cancelled)) return {};

    QImage result(frame.width, frame.height, QImage::Format_RGBA64_Premultiplied);
    if (result.isNull()) return {};
    uchar *bits = result.bits(); const qsizetype stride = result.bytesPerLine();
    #pragma omp parallel
    {
        std::vector<float> line(size_t(frame.width) * 4);
        #pragma omp for schedule(static)
        for (int y = 0; y < frame.height; ++y) {
            if (stopped(cancelled)) continue;
            frame.row(y, line.data());
            auto *out = reinterpret_cast<quint16 *>(bits + y * stride);
            for (int x = 0; x < frame.width; ++x, out += 4) {
                float *pixel = line.data() + size_t(x) * 4;
                const float still = quiet.empty() ? 1.0f : quiet[size_t(y) * size_t(frame.width) + size_t(x)];
                for (int c = 0; c < 3; ++c) pixel[c] *= gains[c] * still;
                if (recover) recoverHighlights(pixel, clip, most);
                else for (int c = 0; c < 3; ++c) pixel[c] = std::min(pixel[c], 1.0f);
                const float alpha = std::clamp(pixel[3], 0.0f, 1.0f);
                for (int c = 0; c < 3; ++c) {
                    float light = matrix[c][0] * pixel[0] + matrix[c][1] * pixel[1] + matrix[c][2] * pixel[2];
                    if (slope < 1) light = light <= .25f ? light * slope : light < 1 ? (a * light + b) * light + c0 : light;
                    out[c] = quint16(tone(light * exposure) * alpha * 65535 + .5f);
                }
                out[3] = quint16(alpha * 65535 + .5f);
            }
        }
    }
    if (stopped(cancelled)) return {};
    if (const int angle = frame.flip == 3 ? 180 : frame.flip == 5 ? -90 : frame.flip == 6 ? 90 : 0) return result.transformed(QTransform().rotate(angle));
    if (frame.flip == 1 || frame.flip == 2) return result.mirrored(frame.flip == 1, frame.flip == 2);
    if (frame.flip == 4 || frame.flip == 7) return result.transformed(QTransform(0, frame.flip == 4 ? 1 : -1, frame.flip == 4 ? 1 : -1, 0, 0, 0));
    return result;
}

// The last preview's decoded frame, so moving a slider doesn't decode the file again (mac RawImporter.Queue).
struct HeldPreview {
    QString path;
    QDateTime changed;
    qint64 bytes = 0;
    int limit = 0;
    bool lens = false;
    std::shared_ptr<const Frame> frame;
    [[nodiscard]] bool isFor(const HeldPreview &other) const
    {
        return path == other.path && changed == other.changed && bytes == other.bytes && limit == other.limit && lens == other.lens;
    }
};
std::mutex heldMutex;
HeldPreview held;

} // namespace
#endif

QStringList RawImporter::supportedExtensions() {
    return {
        QStringLiteral("cr2"), QStringLiteral("cr3"), QStringLiteral("nef"), QStringLiteral("nrw"),
        QStringLiteral("arw"), QStringLiteral("srf"), QStringLiteral("sr2"), QStringLiteral("dng"),
        QStringLiteral("orf"), QStringLiteral("rw2"), QStringLiteral("pef"), QStringLiteral("ptx"),
        QStringLiteral("raf"), QStringLiteral("3fr"), QStringLiteral("fff"), QStringLiteral("dcr"),
        QStringLiteral("kdc"), QStringLiteral("k25"), QStringLiteral("mef"), QStringLiteral("mos"),
        QStringLiteral("mrw"), QStringLiteral("erf"), QStringLiteral("x3f"), QStringLiteral("raw"),
        QStringLiteral("rwl"), QStringLiteral("iiq"), QStringLiteral("srw"), QStringLiteral("bay")
    };
}

bool RawImporter::matches(const QString &filePath) {
    const QString ext = QFileInfo(filePath).suffix().toLower();
    return supportedExtensions().contains(ext);
}

bool RawImporter::probeDimensions(const QString &filePath, RawDimensions &dims) {
    dims = RawDimensions{};
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile() || fi.size() <= 0 || fi.size() > MaxFileBytes) {
        return false;
    }
#if defined(COMPOSITOR_HAVE_LIBRAW)
    libraw_data_t *lr = libraw_init(0);
    if (!lr) return false;
    if (libraw_open_file(lr, filePath.toUtf8().constData()) != LIBRAW_SUCCESS) {
        libraw_close(lr);
        return false;
    }
    dims.rawWidth = lr->sizes.raw_width;
    dims.rawHeight = lr->sizes.raw_height;
    dims.visibleWidth = lr->sizes.width;
    dims.visibleHeight = lr->sizes.height;
    dims.pixelAspect = lr->sizes.pixel_aspect > 0.001 ? lr->sizes.pixel_aspect : 1.0;
    dims.flip = lr->sizes.flip;

    libraw_adjust_sizes_info_only(lr);
    dims.outputWidth = lr->sizes.iwidth > 0 ? int(lr->sizes.iwidth) : dims.visibleWidth;
    dims.outputHeight = lr->sizes.iheight > 0 ? int(lr->sizes.iheight) : dims.visibleHeight;

    libraw_close(lr);
    return true;
#else
    return false;
#endif
}

bool RawImporter::pixelSize(const QString &filePath, int &width, int &height) {
    width = 0; height = 0;
    RawDimensions dims;
    if (!probeDimensions(filePath, dims)) return false;

    const double a = dims.pixelAspect > 0.001 ? dims.pixelAspect : 1.0;
    const int calcW = int(a > 1.0 ? std::ceil(std::max(dims.visibleWidth, dims.outputWidth) * a) : std::max(dims.visibleWidth, dims.outputWidth));
    const int calcH = int(a < 1.0 ? std::ceil(std::max(dims.visibleHeight, dims.outputHeight) / a) : std::max(dims.visibleHeight, dims.outputHeight));
    const int worstW = std::max({dims.rawWidth, dims.visibleWidth, dims.outputWidth, calcW});
    const int worstH = std::max({dims.rawHeight, dims.visibleHeight, dims.outputHeight, calcH});
    const int worstDim = std::max(worstW, worstH);
    const qint64 worstPixels = std::max({qint64(dims.rawWidth) * dims.rawHeight,
                                         qint64(dims.visibleWidth) * dims.visibleHeight,
                                         qint64(dims.outputWidth) * dims.outputHeight,
                                         qint64(calcW) * calcH});

    if (worstDim <= 0 || worstDim > MaxDimension || worstPixels > MaxDecodedPixels) {
        return false;
    }
    width = dims.outputWidth;
    height = dims.outputHeight;
    return true;
}

std::optional<RawDevelopSettings> RawImporter::asShot(const QString &filePath) {
#if defined(COMPOSITOR_HAVE_LIBRAW)
    const LibRawHandle raw = openRaw(filePath);
    if (!raw || largestStage(*raw) == 0) return std::nullopt;
    const CameraColor color = cameraColor(*raw);
    // The light the camera's multipliers make neutral.
    RawColor::Triple neutral;
    for (size_t c = 0; c < 3; ++c) neutral[c] = 1 / color.asShot[c];
    RawColor::Matrix inverse{};
    double temperature = 6500, tint = 0;
    if (RawColor::invert(color.fromRgb, inverse)) RawColor::describeLight(RawColor::multiply(inverse, neutral), temperature, tint);
    RawDevelopSettings settings;
    // Whole numbers, as the sliders show them.
    settings.temperature = settings.asShotTemperature = float(std::round(temperature));
    settings.tint = settings.asShotTint = float(std::round(tint));
    return settings;
#else
    Q_UNUSED(filePath);
    return std::nullopt;
#endif
}

#if defined(COMPOSITOR_HAVE_LIBRAW)
static LensMetadata lensMetadata(const libraw_data_t &raw)
{
    return {QString::fromUtf8(raw.idata.make).trimmed(), QString::fromUtf8(raw.idata.model).trimmed(),
            QString::fromUtf8(raw.lens.LensMake).trimmed(), QString::fromUtf8(raw.lens.Lens).trimmed(),
            raw.other.focal_len, raw.other.aperture, 1000};
}
#endif
QString RawImporter::lensProfile(const QString &filePath)
{
#if defined(COMPOSITOR_HAVE_LIBRAW)
    const QFileInfo info(filePath);
    if (!info.isFile() || info.size() <= 0 || info.size() > MaxFileBytes) return {};
    libraw_data_t *raw = libraw_init(0);
    if (!raw) return {};
    const QString name = libraw_open_file(raw, filePath.toUtf8().constData()) == LIBRAW_SUCCESS
        ? LensCorrection::profileName(lensMetadata(*raw)) : QString();
    libraw_close(raw);
    return name;
#else
    Q_UNUSED(filePath);
    return {};
#endif
}

qint64 RawImporter::physicalMemory()
{
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? qint64(pages) * size : 0;
}

bool RawImporter::canPrepare(qint64 pixels, qint64 memory) { return pixels <= memory / 16 / 12; }

void RawImporter::release(const QString &filePath)
{
#if defined(COMPOSITOR_HAVE_LIBRAW)
    std::lock_guard lock(heldMutex);
    if (held.path == filePath) held = {};
#else
    Q_UNUSED(filePath);
#endif
}

#if defined(COMPOSITOR_HAVE_LIBRAW)
// Decodes the file, at half size and reduced to `limit` for a preview.
static std::shared_ptr<const Frame> decode(const QString &path, const RawDevelopSettings &settings, int limit, qint64 budget,
                                           const std::atomic<bool> *cancelled)
{
    const LibRawHandle raw = openRaw(path);
    if (!raw || stopped(cancelled)) return {};
    const qint64 pixels = largestStage(*raw);
    if (pixels == 0 || (limit <= 0 && pixels > budget)) return {};
    if (libraw_unpack(raw.get()) != LIBRAW_SUCCESS || stopped(cancelled)) return {};

    auto frame = std::make_shared<Frame>();
    frame->color = cameraColor(*raw);
    const CameraColor &color = frame->color;
    const LensMetadata lens = lensMetadata(*raw);
    const bool correctLens = settings.lensCorrection && !LensCorrection::profileName(lens).isEmpty();
    auto &params = raw->params;
    if (correctLens) { frame->flip = raw->sizes.flip; params.user_flip = 0; }
    params.output_bps = 16;
    params.gamm[0] = params.gamm[1] = 1;
    params.no_auto_bright = 1;
    params.half_size = limit > 0 && std::max(raw->sizes.width, raw->sizes.height) > limit;
    // Some makers record where the sensor stops being linear, below the most a value can hold: that is its white.
    long white = 0;
    for (const long level : raw->color.linear_max) if (level > 0) white = white > 0 ? std::min(white, level) : level;
    if (white > long(raw->color.maximum) * 6 / 10 && white < long(raw->color.maximum)) params.user_sat = int(white);
    if (color.measured) {
        // The camera's colors, balanced, nothing clipped: the rest is done here, where the sliders can change it.
        params.output_color = 0;
        params.highlight = 1;
        const double most = std::max({color.asShot[0], color.asShot[1], color.asShot[2]}), least = std::min({color.asShot[0], color.asShot[1], color.asShot[2]});
        for (int c = 0; c < 4; ++c) params.user_mul[c] = color.balanced ? 1.0f : float(color.asShot[size_t(c == 3 ? 1 : c)] / color.asShot[1]);
        if (!color.balanced) {
            frame->scale = most / least;
            for (size_t c = 0; c < 3; ++c) frame->clip[c] = color.asShot[c] / least;
        }
    } else {
        params.output_color = 1;
        params.highlight = 0;
        params.use_camera_wb = 1;
    }
    if (libraw_dcraw_process(raw.get()) != LIBRAW_SUCCESS || stopped(cancelled)) return {};
    int status = 0;
    frame->decoded.reset(libraw_dcraw_make_mem_image(raw.get(), &status));
    const auto *image = frame->decoded.get();
    if (!image || image->type != LIBRAW_IMAGE_BITMAP || (image->colors != 3 && image->colors != 1) || image->bits != 16
        || image->width <= 0 || image->height <= 0 || image->width > RawImporter::MaxDimension || image->height > RawImporter::MaxDimension
        || qint64(image->width) * image->height > budget || stopped(cancelled)) return {};
    libraw_free_image(raw.get());
    frame->width = image->width; frame->height = image->height;

    const QSize full(frame->width, frame->height);
    const QSize size = limit > 0 && std::max(full.width(), full.height()) > limit ? full.scaled(limit, limit, Qt::KeepAspectRatio) : full;
    if (limit > 0 || correctLens) {
        frame->pixels = averaged(*frame, size);
        if (frame->pixels.isNull() || stopped(cancelled)) return {};
        frame->decoded.reset();
        frame->width = size.width(); frame->height = size.height();
    }
    if (correctLens) {
        // On the light itself, before any curve: a lens darkens its corners in proportion.
        frame->pixels.setColorSpace(QColorSpace::SRgbLinear);
        std::atomic<bool> never{false};
        frame->pixels = LensCorrection::apply(frame->pixels, lens, cancelled ? const_cast<std::atomic<bool> *>(cancelled) : &never);
        if (frame->pixels.isNull()) return {};
    }
    return frame;
}
#endif

QImage RawImporter::develop(const QString &filePath, const RawDevelopSettings &settings, int limit,
                            std::atomic<bool> *cancelled, qint64 pixelBudget) {
    if (cancelled && cancelled->load()) return {};
#if defined(COMPOSITOR_HAVE_LIBRAW)
    const qint64 budget = pixelBudget > 0 ? std::min(pixelBudget, MaxOutputPixels) : MaxOutputPixels;
    std::shared_ptr<const Frame> frame;
    if (limit > 0) {
        const QFileInfo file(filePath);
        HeldPreview wanted{filePath, file.lastModified(), file.size(), limit, settings.lensCorrection, {}};
        {
            std::lock_guard lock(heldMutex);
            if (held.isFor(wanted)) frame = held.frame;
        }
        if (!frame) {
            frame = decode(filePath, settings, limit, budget, cancelled);
            if (!frame) return {};
            wanted.frame = frame;
            std::lock_guard lock(heldMutex);
            held = wanted;
        }
    } else {
        frame = decode(filePath, settings, 0, budget, cancelled);
        if (!frame) return {};
    }
    // The full frame stays at 16 bits, so a RAW's latitude is there for later Levels, Curves and Camera Raw.
    const QImage wide = toned(*frame, settings, cancelled);
    if (wide.isNull() || limit <= 0) return wide;
    return DeepImage::dithered(wide).convertToFormat(QImage::Format_ARGB32_Premultiplied);
#else
    Q_UNUSED(settings);
    Q_UNUSED(limit);
    Q_UNUSED(cancelled);
    Q_UNUSED(pixelBudget);
    return {};
#endif
}

} // namespace compositor
