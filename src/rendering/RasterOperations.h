#pragma once

#include <cmath>
#include <algorithm>

#include <QColor>
#include <QImage>
#include <functional>
#include <QPoint>
#include <QRectF>
#include <QVector>
#include <QJsonObject>

#include <optional>
#include <array>

namespace compositor {

struct CameraRawSettings;
enum class CameraRawClipping;

struct LevelRange {
    double black = 0, gamma = 1, white = 255, outputBlack = 0, outputWhite = 255;
    // What the macOS app accepts in a project (LevelRange.normalized): it rejects a file whose ranges differ from these.
    [[nodiscard]] LevelRange normalized() const {
        const auto clamp = [](double n, double lo, double hi, double fallback) { return std::isfinite(n) ? std::min(hi, std::max(lo, n)) : fallback; };
        LevelRange r = *this;
        r.black = clamp(black, 0, 254, 0);
        r.white = clamp(white, r.black + 1, 255, 255);
        r.gamma = clamp(gamma, 0.1, 9.99, 1);
        r.outputBlack = clamp(outputBlack, 0, 255, 0);
        r.outputWhite = clamp(outputWhite, 0, 255, 255);
        return r;
    }
    bool operator==(const LevelRange &) const = default;
};

struct LevelsSettings {
    std::array<LevelRange, 4> ranges{}; // RGB, red, green, blue
};
using LevelsHistogram = std::array<std::array<double, 256>, 4>;

enum class ColorRange { Master, Reds, Yellows, Greens, Cyans, Blues, Magentas, Count };

struct HueBand {
    double falloffStart = 0, rangeStart = 0, rangeEnd = 360, falloffEnd = 360;
    [[nodiscard]] static double forward(double from, double to);
    [[nodiscard]] double weight(double hue) const;
    [[nodiscard]] HueBand centered(double hue) const;
    void include(double hue);
    void exclude(double hue);
    bool setHandle(int index, double degrees);
    [[nodiscard]] static HueBand defaultFor(ColorRange range);
    bool operator==(const HueBand &) const = default;
};

struct RangeAdjustment {
    double hue = 0, saturation = 0, lightness = 0;
    bool operator==(const RangeAdjustment &) const = default;
};

struct HueSaturationSettings {
    ColorRange range = ColorRange::Master;
    bool colorize = false;
    bool invertRange = false;
    std::array<RangeAdjustment, size_t(ColorRange::Count)> adjustments{};
    std::array<HueBand, size_t(ColorRange::Count)> bands{};

    HueSaturationSettings();
    HueSaturationSettings(double hue, double saturation = 0, double lightness = 0,
                          bool colorize = false, ColorRange range = ColorRange::Master);
    [[nodiscard]] bool isIdentity() const;
    [[nodiscard]] double weight(ColorRange colorRange, double hue) const;
};

struct CurvePoint {
    double x = 0, y = 0;
    bool operator==(const CurvePoint &) const = default;
};

struct CurvesSettings {
    int channel = 0;
    std::array<QVector<CurvePoint>, 4> channels;
    CurvesSettings();
    [[nodiscard]] bool isValid() const;
    [[nodiscard]] double value(double x, int channelIndex) const;
};

class RasterOperations final {
public:
    static std::optional<QImage> magicWandMask(const QImage &image, const QPoint &seed,
                                                int tolerance = 32, int radius = 0,
                                                bool contiguous = true);
    static QImage inverted(const QImage &image);
    static QImage addNoise(const QImage &image, float amount, bool gaussian,
                           bool monochromatic, quint32 seed);
    static QImage lensDistorted(const QImage &image, double amount);
    static QImage levels(const QImage &image, const LevelsSettings &settings);
    static LevelsHistogram levelsHistogram(const QImage &image, const QImage &coverage = {});
    static LevelsSettings automaticLevels(const LevelsHistogram &histogram, int mode);
    static LevelsSettings sampledLevels(const LevelsSettings &settings, const QColor &sample, int mode);
    static QImage exposure(const QImage &image, double stops, double offset, double gamma);
    static QImage hueSaturation(const QImage &image, const HueSaturationSettings &settings);
    static QImage curves(const QImage &image, const CurvesSettings &settings);
    static QImage adjustment(const QImage &image, const QJsonObject &settings,
                             const QPointF &origin = {}, double unitsPerPixel = 1);
    static QImage gradientMap(const QImage &image, const QColor &shadows, const QColor &highlights, bool reversed);
    static QImage grain(const QImage &image, double amount, double size, double roughness, quint32 seed,
                        const QPointF &origin = {}, double unitsPerPixel = 1);
    static QImage gaussianBlur(const QImage &image, double radius);
    static QImage featherMask(const QImage &mask, double amount);
    // `carryEdges`: past the picture its edge pixels carry on, instead of nothing (an adjustment layer at the canvas's edge).
    // `origin`: the document position of the image's first pixel, which the streak's steps are counted from.
    static QImage motionBlur(const QImage &image, double angleDegrees, double distance, bool carryEdges = false, QPoint origin = {});
    // `blur` run on the picture extended by `room` pixels of its edge on every side, then cut out again: how an adjustment
    // layer's blur meets the canvas's edge (mac 3ceab24).
    static QImage pastEdges(const QImage &image, int room, const std::function<QImage(const QImage &)> &blur);
    static QImage blackWhite(const QImage &image, const float *weights, bool tint, double tintHue, double tintSaturation);
    static QImage colorBalance(const QImage &image, const float *shadows, const float *midtones, const float *highlights, bool preserveLuminosity);
    static QImage vignette(const QImage &image, double amount, const QColor &color,
                           double midpoint = 50.0, double roundness = 100.0, double feather = 60.0,
                           double highlights = 25.0, const std::optional<QRectF> &canvasFrame = std::nullopt);
    // `threshold` (0-100): only what is brighter casts a glow (mac 5a76799); 0 for all of it.
    static QImage bloomGlow(const QImage &image, double amount, double radius, double threshold = 0);
    // Adds the light of `source` (blurred by `sigma` at a fraction of its size) to `image`'s 8-bit pixels, within their alpha
    // (mac PixelFilter.addGlow): Scanlines' and Retro Print's glow.
    static void addGlow(QImage &image, const QImage &source, double sigma, double amount);
    static QImage tonalContrast(const QImage &image, double amount, double radius,
                                double shadows = 40.0, double midtones = 60.0, double highlights = 30.0);
    // `exclusions`: boxes in the image's unit square the fill doesn't copy from (mac cffb497 Exclude Areas).
    static std::optional<QImage> contentAwareFill(const QImage &image, const QImage &coverage, quint32 seed = 0,
                                                  const QVector<QRectF> &exclusions = {});
    static std::optional<QImage> spotHeal(const QImage &image, const QImage &coverage,
                                          double opacity, int mode, quint32 seed);
    static QImage cameraRaw(const QImage &image, const CameraRawSettings &settings,
                            CameraRawClipping clipping = static_cast<CameraRawClipping>(0),
                            double scale = 1.0, quint32 seed = 0,
                            int visualizePointColor = -1, bool sharpenMask = false);
    // Select > Color Range (mac c3e360a): 255 where every color channel is within `fuzziness` of one of the `include`
    // colors (straight sRGB, 3 bytes each) and of none in `exclude`; transparent pixels never match; `invert` selects
    // what doesn't match. Same size as `image`, Grayscale8.
    static QImage colorRangeMask(const QImage &image, const QVector<quint8> &include, const QVector<quint8> &exclude,
                                 int fuzziness, bool invert);
    // The straight color at `point`, averaged over the 3 x 3 pixels around it; nullopt for fully transparent ones.
    static std::optional<std::array<quint8, 3>> colorRangeSample(const QImage &image, const QPoint &point);
    // Adjustment-layer settings parsed once, for the CPU renderer and the GPU document graph alike.
    struct ExposureSettings { double stops = 0, offset = 0, gamma = 1; };
    [[nodiscard]] static LevelsSettings levelsFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static CurvesSettings curvesFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static ExposureSettings exposureFromJson(const QJsonObject &adjustment);
    struct NoiseSettings { float amount = 10; bool gaussian = false, monochromatic = false; quint32 seed = 0; };
    struct GrainSettings { double amount = 25, size = 1.5, roughness = 50; quint32 seed = 0; };
    struct BlackWhiteSettings { std::array<float, 6> weights{.4f, .6f, .4f, .6f, .2f, .8f}; bool tint = false; double tintHue = 40, tintSaturation = .2; };
    struct ColorBalanceSettings { std::array<float, 3> shadows{}, midtones{}, highlights{}; bool preserveLuminosity = true; };
    struct GradientMapSettings { QColor shadows = Qt::black, highlights = Qt::white; bool reversed = false; };
    struct MotionSettings { double angle = 0, distance = 10; };
    [[nodiscard]] static HueSaturationSettings hueSaturationFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static NoiseSettings noiseFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static GrainSettings grainFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static BlackWhiteSettings blackWhiteFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static ColorBalanceSettings colorBalanceFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static GradientMapSettings gradientMapFromJson(const QJsonObject &adjustment);
    [[nodiscard]] static MotionSettings motionFromJson(const QJsonObject &adjustment);
    // Gradient Map's ramp: the color for each 8-bit luma (red, green, blue).
    [[nodiscard]] static std::array<uint8_t, 768> gradientMapTable(const GradientMapSettings &settings);
    // Hue/Saturation's hue, saturation and lightness change for each whole hue degree, 0–360.
    [[nodiscard]] static std::array<std::array<double, 3>, 361> hueSaturationResponses(const HueSaturationSettings &settings);
    // Per-channel 8-bit lookup tables (red, green, blue; 256 entries each) applied by levels() and curves().
    [[nodiscard]] static std::array<float, 768> levelsTables(const LevelsSettings &settings);
    [[nodiscard]] static std::array<float, 768> curvesTables(const CurvesSettings &settings);
    static QJsonObject levelsSettingsToJson(const LevelsSettings &settings);
    static QJsonObject curvesSettingsToJson(const CurvesSettings &settings);
    static QJsonObject hueSaturationSettingsToJson(const HueSaturationSettings &settings);
};

} // namespace compositor
