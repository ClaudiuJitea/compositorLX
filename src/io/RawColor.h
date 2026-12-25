#pragma once

#include <array>
#include <vector>

// The color side of developing a RAW: white balance in Kelvin and tint, and the tone curve Boost turns on.
namespace compositor::RawColor {

using Matrix = std::array<std::array<double, 3>, 3>;
using Triple = std::array<double, 3>;

[[nodiscard]] Triple multiply(const Matrix &matrix, const Triple &value);
// False when the matrix has no inverse.
[[nodiscard]] bool invert(const Matrix &matrix, Matrix &inverse);

// Linear sRGB of the light at `temperature` Kelvin, `tint` away from the black-body line (positive is greener light,
// so it takes the picture toward magenta), at luminance 1.
[[nodiscard]] Triple lightColor(double temperature, double tint);
// The other way: what light has this linear sRGB color. Kept to what the sliders reach.
void describeLight(const Triple &linear, double &temperature, double &tint);

// Scene light in, display light out, both linear with white at 1: what a camera's own picture does to its RAW.
[[nodiscard]] double toneCurve(double linear);

// The whole way from linear light to sRGB, with `boost` of the tone curve, as a table over the square root of the light.
class ToneTable {
public:
    explicit ToneTable(double boost);
    // 0…1 for 0…1 (and beyond is white).
    [[nodiscard]] float operator()(float linear) const;
private:
    std::vector<float> values_;
};

} // namespace compositor::RawColor
