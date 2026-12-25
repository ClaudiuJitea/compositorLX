#pragma once

#include "core/CameraRaw.h"
#include "AdjustPixels.h"
#include <vector>

namespace compositor::CameraRawTables
{
inline constexpr int size = 17, grid = 33;
struct Brightness {
    double brightest = 128, luminance = 128, logBrightest = 128;
};
enum class Part { All, BeforeShadows, AfterShadows };
const uint8_t *exposureTables();
// Measured at `image`'s own depth when it is RGBA64 premultiplied, and at 8 bits otherwise.
Brightness brightness(const QImage &image);
std::vector<CameraRawStage> stages(const CameraRawSettings &settings, const Brightness &brightness,
                                   Part part = Part::All);
std::vector<CameraRawStage> mixerStages(const CameraRawMixerSettings &settings);
std::vector<CameraRawStage> gradingStages(const CameraRawGradingSettings &settings);
std::vector<float> compose(const std::vector<CameraRawStage> &stages, bool identity = false);
CameraRawStage whiteBalance(double temperature, double tint);
std::optional<std::pair<double, double>> neutralize(double red, double green, double blue);
// `image` is RGBA8888 or RGBA64 premultiplied. `shown`: a 16-bit picture's 8-bit copy, through the same stages before this
// one: smooth areas are told from textured ones on it, as the preview does.
void applyShadows(QImage &image, double amount, double scale, const QImage &shown = {});
} // namespace compositor::CameraRawTables
