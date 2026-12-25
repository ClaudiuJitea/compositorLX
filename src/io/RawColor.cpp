#include "io/RawColor.h"

#include <algorithm>
#include <cmath>

namespace compositor::RawColor {
namespace {

constexpr Matrix xyzToRgb{{{3.2404542, -1.5371385, -0.4985314}, {-0.9692660, 1.8760108, 0.0415560}, {0.0556434, -0.2040259, 1.0572252}}};
constexpr Matrix rgbToXyz{{{0.4124564, 0.3575761, 0.1804375}, {0.2126729, 0.7151522, 0.0721750}, {0.0193339, 0.1191920, 0.9503041}}};

// The tint slider's unit: how far a light is from the black-body line, in CIE 1960 (u, v).
constexpr double tintUnit = 1.0 / 3000.0;

struct Uv { double u = 0, v = 0; };

// The black-body line in CIE 1960 (Krystek 1985), good from 1000 K to 15000 K.
Uv blackBody(double t)
{
    return {(0.860117757 + 1.54118254e-4 * t + 1.28641212e-7 * t * t) / (1 + 8.42420235e-4 * t + 7.08145163e-7 * t * t),
            (0.317398726 + 4.22806245e-5 * t + 4.20481691e-8 * t * t) / (1 - 2.89741816e-5 * t + 1.61456053e-7 * t * t)};
}

// The line's direction at `t`, toward lower temperatures, one unit long.
Uv along(double t)
{
    const Uv cold = blackBody(t * .999), hot = blackBody(t * 1.001);
    const double u = cold.u - hot.u, v = cold.v - hot.v, length = std::hypot(u, v);
    return {u / length, v / length};
}

double encoded(double linear) { return linear <= .0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1 / 2.4) - .055; }

} // namespace

Triple multiply(const Matrix &m, const Triple &v)
{
    Triple out{};
    for (size_t i = 0; i < 3; ++i) out[i] = m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2];
    return out;
}

bool invert(const Matrix &m, Matrix &out)
{
    const auto minor = [&](int r0, int r1, int c0, int c1) { return m[size_t(r0)][size_t(c0)] * m[size_t(r1)][size_t(c1)] - m[size_t(r0)][size_t(c1)] * m[size_t(r1)][size_t(c0)]; };
    const double determinant = m[0][0] * minor(1, 2, 1, 2) - m[0][1] * minor(1, 2, 0, 2) + m[0][2] * minor(1, 2, 0, 1);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-9) return false;
    out = {{{minor(1, 2, 1, 2), -minor(0, 2, 1, 2), minor(0, 1, 1, 2)},
            {-minor(1, 2, 0, 2), minor(0, 2, 0, 2), -minor(0, 1, 0, 2)},
            {minor(1, 2, 0, 1), -minor(0, 2, 0, 1), minor(0, 1, 0, 1)}}};
    for (auto &row : out) for (double &value : row) value /= determinant;
    return true;
}

Triple lightColor(double temperature, double tint)
{
    const double t = std::clamp(temperature, 1700.0, 15000.0);
    const Uv on = blackBody(t), line = along(t);
    // Square to the line, on its green side.
    const double u = on.u - line.v * tint * tintUnit * (line.u >= 0 ? 1 : -1);
    const double v = on.v + line.u * tint * tintUnit * (line.u >= 0 ? 1 : -1);
    const double scale = 2 * u - 8 * v + 4, x = 3 * u / scale, y = 2 * v / scale;
    return multiply(xyzToRgb, {x / y, 1, (1 - x - y) / y});
}

void describeLight(const Triple &linear, double &temperature, double &tint)
{
    const Triple xyz = multiply(rgbToXyz, linear);
    const double sum = xyz[0] + 15 * xyz[1] + 3 * xyz[2];
    temperature = 6500; tint = 0;
    if (!(sum > 1e-9) || !std::isfinite(sum)) return;
    const Uv light{4 * xyz[0] / sum, 6 * xyz[1] / sum};
    // The temperature whose line the light is square to, found by halving in reciprocal Kelvin, where steps look even.
    double low = 1e6 / 15000, high = 1e6 / 1700;
    for (int step = 0; step < 48; ++step) {
        const double middle = (low + high) / 2, t = 1e6 / middle;
        const Uv on = blackBody(t), line = along(t);
        ((light.u - on.u) * line.u + (light.v - on.v) * line.v > 0 ? low : high) = middle;
    }
    const double t = 2e6 / (low + high);
    const Uv on = blackBody(t), line = along(t);
    const double side = ((light.v - on.v) * line.u - (light.u - on.u) * line.v) * (line.u >= 0 ? 1 : -1);
    temperature = std::clamp(t, 2000.0, 12000.0);
    tint = std::clamp(side / tintUnit, -150.0, 150.0);
}

double toneCurve(double linear)
{
    // Stops below white, and how many stops the curve lifts them: the middle of what the pictures five makers' cameras
    // saved beside their RAWs show (Sony, Canon, Nikon, Google, Apple). Apple publishes no numbers for its own curve.
    static constexpr std::array<double, 11> stops{-12, -10, -8, -7, -6, -5, -4, -3, -2, -1, 0};
    static constexpr std::array<double, 11> lift{-.6, -.6, -.45, -.1, .25, .65, 1.08, 1.22, .98, .56, 0};
    constexpr size_t count = stops.size();
    if (!(linear > 0)) return 0;
    if (linear >= 1) return 1;
    const double at = std::log2(linear);
    if (at <= stops.front()) return linear * std::exp2(lift.front());
    static const std::array<double, count> slopes = [] {
        std::array<double, count> result{};
        const auto secant = [](size_t i) { return (lift[i + 1] - lift[i]) / (stops[i + 1] - stops[i]); };
        for (size_t i = 0; i < count; ++i) {
            if (i == 0) result[i] = 0;
            else if (i + 1 == count) result[i] = secant(i - 1);
            else {
                // A smooth join that never overshoots its neighbors.
                const double before = secant(i - 1), after = secant(i);
                result[i] = before * after <= 0 ? 0 : 2 * before * after / (before + after);
            }
        }
        return result;
    }();
    size_t i = 0;
    while (i + 2 < count && at > stops[i + 1]) ++i;
    const double width = stops[i + 1] - stops[i], t = (at - stops[i]) / width, t2 = t * t, t3 = t2 * t;
    const double raised = (2 * t3 - 3 * t2 + 1) * lift[i] + (t3 - 2 * t2 + t) * width * slopes[i]
                        + (3 * t2 - 2 * t3) * lift[i + 1] + (t3 - t2) * width * slopes[i + 1];
    return std::min(1.0, linear * std::exp2(raised));
}

ToneTable::ToneTable(double boost)
{
    constexpr int size = 8192;
    const double amount = std::clamp(boost, 0.0, 1.0);
    values_.resize(size_t(size) + 2);
    for (int i = 0; i <= size; ++i) {
        const double root = double(i) / size, linear = root * root, flat = encoded(linear);
        values_[size_t(i)] = float(flat + (encoded(toneCurve(linear)) - flat) * amount);
    }
    values_[size_t(size) + 1] = values_[size_t(size)];
}

float ToneTable::operator()(float linear) const
{
    if (!(linear > 0)) return values_.front();
    if (linear >= 1) return values_.back();
    const float at = std::sqrt(linear) * float(values_.size() - 2);
    const auto index = size_t(at);
    return values_[index] + (values_[index + 1] - values_[index]) * (at - float(index));
}

} // namespace compositor::RawColor
