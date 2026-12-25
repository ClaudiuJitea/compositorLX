#include "core/Document.h"

#include <QPainter>

#include <cmath>

namespace compositor {

bool LayerTransform::isValid() const
{
    return std::isfinite(origin.x()) && std::isfinite(origin.y())
        && std::isfinite(size.width()) && std::isfinite(size.height())
        && std::isfinite(rotation)
        && size.width() >= 1.0 && size.width() <= 300000.0
        && size.height() >= 1.0 && size.height() <= 300000.0
        && std::abs(origin.x()) <= 1000000.0 && std::abs(origin.y()) <= 1000000.0;
}

LayerTransform resizedByHandle(const LayerTransform &start, const QPoint &sign, const QPointF &startPoint,
                               const QPointF &point, bool fromCenter, bool lockRatio)
{
    QTransform rotation, inverseRotation;
    rotation.rotate(start.rotation);
    inverseRotation.rotate(-start.rotation);
    const QSizeF s = start.size;
    const QPointF initialHandle = start.center() + rotation.map(QPointF(sign.x() * s.width() / 2.0, sign.y() * s.height() / 2.0));
    const QPointF anchor = fromCenter ? start.center()
                                      : start.center() + rotation.map(QPointF(-sign.x() * s.width() / 2.0, -sign.y() * s.height() / 2.0));
    const QPointF local = inverseRotation.map(initialHandle + point - startPoint - anchor) * (fromCenter ? 2.0 : 1.0);
    // Dragging a handle past the opposite side turns the layer over rather than stopping at nothing: the size stays
    // positive and the layer is flipped on that axis, as a negative scale would (mac TransformDrag.updated).
    const double rawWidth = sign.x() ? local.x() * sign.x() : s.width();
    const double rawHeight = sign.y() ? local.y() * sign.y() : s.height();
    const bool mirroredX = rawWidth < 0, mirroredY = rawHeight < 0;
    double width = std::max(1.0, std::abs(rawWidth));
    double height = std::max(1.0, std::abs(rawHeight));
    if (lockRatio) {
        const double factor = !sign.x() ? height / s.height()
            : !sign.y() ? width / s.width()
            : std::max(1.0 / std::min(s.width(), s.height()),
                       (local.x() * sign.x() * s.width() + local.y() * sign.y() * s.height())
                           / (s.width() * s.width() + s.height() * s.height()));
        width = s.width() * factor;
        height = s.height() * factor;
    }
    // Turned over, the box lies on the other side of the anchor.
    const double offsetX = sign.x() * width / 2.0 * (mirroredX ? -1 : 1);
    const double offsetY = sign.y() * height / 2.0 * (mirroredY ? -1 : 1);
    const QPointF center = fromCenter ? anchor : anchor + rotation.map(QPointF(offsetX, offsetY));
    LayerTransform out = start;
    out.size = QSizeF(width, height);
    if (mirroredX) out.flipX = !out.flipX;
    if (mirroredY) out.flipY = !out.flipY;
    out.origin = center - QPointF(width / 2.0, height / 2.0);
    return out;
}

QPointF LayerTransform::center() const
{
    return origin + QPointF(size.width() / 2.0, size.height() / 2.0);
}

static QTransform unitMap(const LayerTransform &value)
{
    QTransform map;
    map.translate(value.center().x(), value.center().y());
    map.rotate(value.rotation);
    map.scale((value.flipX ? -1 : 1) * value.size.width(), (value.flipY ? -1 : 1) * value.size.height());
    map.translate(-0.5, -0.5);
    return map;
}

LayerTransform LayerTransform::following(const LayerTransform &oldPlacement, const LayerTransform &newPlacement) const
{
    if (oldPlacement == newPlacement) return *this;
    if (oldPlacement.size == newPlacement.size && oldPlacement.rotation == newPlacement.rotation
        && oldPlacement.flipX == newPlacement.flipX && oldPlacement.flipY == newPlacement.flipY) {
        LayerTransform moved = *this;
        moved.origin += newPlacement.origin - oldPlacement.origin;
        return moved;
    }
    bool ok = false;
    const QTransform carry = unitMap(oldPlacement).inverted(&ok) * unitMap(newPlacement);
    if (!ok) return *this;
    return placing(unitMap(*this) * carry);
}

// A transform placing the unit square as `map` does: a rotated, maybe flipped rectangle (shear, which only uneven
// scaling of something rotated adds, is dropped). Mac LayerTransform.placing.
LayerTransform LayerTransform::placing(const QTransform &map) const
{
    const double sign = flipX ? -1.0 : 1.0;
    const double angle = std::atan2(map.m12() * sign, map.m11() * sign);
    const double along = -map.m21() * std::sin(angle) + map.m22() * std::cos(angle);
    const QPointF middle = map.map(QPointF(0.5, 0.5));
    LayerTransform result = *this;
    result.size = QSizeF(std::hypot(map.m11(), map.m12()), std::abs(along));
    const double degrees = angle * 180.0 / M_PI;
    result.rotation = degrees + std::round((rotation - degrees) / 360.0) * 360.0;
    result.flipY = along < 0;
    result.origin = middle - QPointF(result.size.width() / 2.0, result.size.height() / 2.0);
    return result;
}

QTransform LayerTransform::unitToDocument() const { return unitMap(*this); }

LayerTransform LayerTransform::scaled(double percent, const QSizeF &pixelSize) const
{
    LayerTransform result = *this;
    const QPointF middle = center();
    result.size = QSizeF(pixelSize.width() * percent / 100.0, pixelSize.height() * percent / 100.0);
    result.origin = middle - QPointF(result.size.width() / 2.0, result.size.height() / 2.0);
    return result;
}

LayerTransform LayerTransform::rounded() const
{
    LayerTransform result = *this;
    result.origin = QPointF(std::round(origin.x()), std::round(origin.y()));
    result.size = QSizeF(std::max(1.0, std::round(size.width())), std::max(1.0, std::round(size.height())));
    result.rotation = std::round(rotation);
    return result;
}

LayerTransform LayerTransform::mirrored(bool horizontally, double axis) const
{
    LayerTransform result = *this;
    if (horizontally) {
        result.flipX = !flipX;
        result.origin.setX(2 * axis - center().x() - size.width() / 2);
    } else {
        result.flipY = !flipY;
        result.origin.setY(2 * axis - center().y() - size.height() / 2);
    }
    result.rotation = -rotation;
    return result;
}

bool LayerTransform::samePlacement(const LayerTransform &other) const
{
    return origin == other.origin && size == other.size && rotation == other.rotation
        && flipX == other.flipX && flipY == other.flipY;
}

Sampling samplingFromString(const QString &value)
{
    if (value == QStringLiteral("Nearest")) return Sampling::Nearest;
    if (value == QStringLiteral("Smooth")) return Sampling::Smooth;
    return Sampling::HighQuality;
}

QString samplingToString(Sampling value)
{
    switch (value) {
    case Sampling::Nearest: return QStringLiteral("Nearest");
    case Sampling::Smooth: return QStringLiteral("Smooth");
    case Sampling::HighQuality: return QStringLiteral("High quality");
    }
    return QStringLiteral("High quality");
}

std::optional<BlendMode> blendModeFromString(const QString &value)
{
    if (value == QStringLiteral("Normal")) return BlendMode::Normal;
    if (value == QStringLiteral("Darken")) return BlendMode::Darken;
    if (value == QStringLiteral("Multiply")) return BlendMode::Multiply;
    if (value == QStringLiteral("Color Burn")) return BlendMode::ColorBurn;
    if (value == QStringLiteral("Linear Burn")) return BlendMode::LinearBurn;
    if (value == QStringLiteral("Lighten")) return BlendMode::Lighten;
    if (value == QStringLiteral("Screen")) return BlendMode::Screen;
    if (value == QStringLiteral("Color Dodge")) return BlendMode::ColorDodge;
    if (value == QStringLiteral("Linear Dodge (Add)")) return BlendMode::LinearDodge;
    if (value == QStringLiteral("Overlay")) return BlendMode::Overlay;
    if (value == QStringLiteral("Soft Light")) return BlendMode::SoftLight;
    if (value == QStringLiteral("Hard Light")) return BlendMode::HardLight;
    if (value == QStringLiteral("Vivid Light")) return BlendMode::VividLight;
    if (value == QStringLiteral("Linear Light")) return BlendMode::LinearLight;
    if (value == QStringLiteral("Pin Light")) return BlendMode::PinLight;
    if (value == QStringLiteral("Hard Mix")) return BlendMode::HardMix;
    if (value == QStringLiteral("Difference")) return BlendMode::Difference;
    if (value == QStringLiteral("Exclusion")) return BlendMode::Exclusion;
    if (value == QStringLiteral("Subtract")) return BlendMode::Subtract;
    if (value == QStringLiteral("Divide")) return BlendMode::Divide;
    if (value == QStringLiteral("Hue")) return BlendMode::Hue;
    if (value == QStringLiteral("Saturation")) return BlendMode::Saturation;
    if (value == QStringLiteral("Color")) return BlendMode::Color;
    if (value == QStringLiteral("Luminosity")) return BlendMode::Luminosity;
    return std::nullopt;
}

QString blendModeToString(BlendMode mode)
{
    switch (mode) {
    case BlendMode::Normal: return QStringLiteral("Normal");
    case BlendMode::Darken: return QStringLiteral("Darken");
    case BlendMode::Multiply: return QStringLiteral("Multiply");
    case BlendMode::ColorBurn: return QStringLiteral("Color Burn");
    case BlendMode::LinearBurn: return QStringLiteral("Linear Burn");
    case BlendMode::Lighten: return QStringLiteral("Lighten");
    case BlendMode::Screen: return QStringLiteral("Screen");
    case BlendMode::ColorDodge: return QStringLiteral("Color Dodge");
    case BlendMode::LinearDodge: return QStringLiteral("Linear Dodge (Add)");
    case BlendMode::Overlay: return QStringLiteral("Overlay");
    case BlendMode::SoftLight: return QStringLiteral("Soft Light");
    case BlendMode::HardLight: return QStringLiteral("Hard Light");
    case BlendMode::VividLight: return QStringLiteral("Vivid Light");
    case BlendMode::LinearLight: return QStringLiteral("Linear Light");
    case BlendMode::PinLight: return QStringLiteral("Pin Light");
    case BlendMode::HardMix: return QStringLiteral("Hard Mix");
    case BlendMode::Difference: return QStringLiteral("Difference");
    case BlendMode::Exclusion: return QStringLiteral("Exclusion");
    case BlendMode::Subtract: return QStringLiteral("Subtract");
    case BlendMode::Divide: return QStringLiteral("Divide");
    case BlendMode::Hue: return QStringLiteral("Hue");
    case BlendMode::Saturation: return QStringLiteral("Saturation");
    case BlendMode::Color: return QStringLiteral("Color");
    case BlendMode::Luminosity: return QStringLiteral("Luminosity");
    }
    return QStringLiteral("Normal");
}

QPainter::CompositionMode compositionMode(BlendMode mode)
{
    switch (mode) {
    case BlendMode::Multiply: return QPainter::CompositionMode_Multiply;
    case BlendMode::Screen: return QPainter::CompositionMode_Screen;
    case BlendMode::Overlay: return QPainter::CompositionMode_Overlay;
    case BlendMode::Darken: return QPainter::CompositionMode_Darken;
    case BlendMode::Lighten: return QPainter::CompositionMode_Lighten;
    case BlendMode::Difference: return QPainter::CompositionMode_Difference;
    case BlendMode::Exclusion: return QPainter::CompositionMode_Exclusion;
    case BlendMode::ColorDodge: return QPainter::CompositionMode_ColorDodge;
    case BlendMode::ColorBurn: return QPainter::CompositionMode_ColorBurn;
    case BlendMode::SoftLight: return QPainter::CompositionMode_SoftLight;
    case BlendMode::HardLight: return QPainter::CompositionMode_HardLight;
    case BlendMode::Hue:
    case BlendMode::Saturation:
    case BlendMode::Color:
    case BlendMode::Luminosity:
    case BlendMode::LinearBurn:
    case BlendMode::LinearDodge:
    case BlendMode::VividLight:
    case BlendMode::LinearLight:
    case BlendMode::PinLight:
    case BlendMode::HardMix:
    case BlendMode::Subtract:
    case BlendMode::Divide:
    case BlendMode::Normal:
        return QPainter::CompositionMode_SourceOver;
    }
    return QPainter::CompositionMode_SourceOver;
}

QString guideAxisToString(CanvasGuide::Axis axis)
{
    return axis == CanvasGuide::Axis::Horizontal ? QStringLiteral("horizontal") : QStringLiteral("vertical");
}

std::optional<CanvasGuide::Axis> guideAxisFromString(const QString &value)
{
    if (value == QStringLiteral("horizontal")) return CanvasGuide::Axis::Horizontal;
    if (value == QStringLiteral("vertical")) return CanvasGuide::Axis::Vertical;
    return std::nullopt;
}

QString textAlignmentToString(TextAlignment align)
{
    switch (align) {
    case TextAlignment::Left: return QStringLiteral("Left");
    case TextAlignment::Center: return QStringLiteral("Center");
    case TextAlignment::Right: return QStringLiteral("Right");
    }
    return QStringLiteral("Left");
}

std::optional<TextAlignment> textAlignmentFromString(const QString &value)
{
    if (value == QStringLiteral("Left")) return TextAlignment::Left;
    if (value == QStringLiteral("Center")) return TextAlignment::Center;
    if (value == QStringLiteral("Right")) return TextAlignment::Right;
    return std::nullopt;
}

QString shapeKindToString(ShapeKind kind)
{
    switch (kind) {
    case ShapeKind::Rectangle: return QStringLiteral("Rectangle");
    case ShapeKind::Ellipse: return QStringLiteral("Ellipse");
    case ShapeKind::Line: return QStringLiteral("Line");
    }
    return QStringLiteral("Rectangle");
}

std::optional<ShapeKind> shapeKindFromString(const QString &value)
{
    if (value == QStringLiteral("Rectangle")) return ShapeKind::Rectangle;
    if (value == QStringLiteral("Ellipse")) return ShapeKind::Ellipse;
    if (value == QStringLiteral("Line")) return ShapeKind::Line;
    return std::nullopt;
}

QString adjustmentKindToString(AdjustmentKind kind)
{
    switch (kind) {
    case AdjustmentKind::HueSaturation: return QStringLiteral("Hue/Saturation");
    case AdjustmentKind::Levels: return QStringLiteral("Levels");
    case AdjustmentKind::Curves: return QStringLiteral("Curves");
    case AdjustmentKind::Exposure: return QStringLiteral("Exposure");
    case AdjustmentKind::GradientMap: return QStringLiteral("Gradient Map");
    case AdjustmentKind::Grain: return QStringLiteral("Grain");
    case AdjustmentKind::Invert: return QStringLiteral("Invert");
    case AdjustmentKind::BlackWhite: return QStringLiteral("Black & White");
    case AdjustmentKind::ColorBalance: return QStringLiteral("Color Balance");
    case AdjustmentKind::GaussianBlur: return QStringLiteral("Gaussian Blur");
    case AdjustmentKind::MotionBlur: return QStringLiteral("Motion Blur");
    case AdjustmentKind::ProgressiveBlur: return QStringLiteral("Progressive Blur");
    case AdjustmentKind::BloomGlow: return QStringLiteral("Bloom / Glow");
    case AdjustmentKind::RgbSplit: return QStringLiteral("RGB Split");
    case AdjustmentKind::AddNoise: return QStringLiteral("Add Noise");
    case AdjustmentKind::Vignette: return QStringLiteral("Vignette");
    case AdjustmentKind::LensEffects: return QStringLiteral("Lens Effects");
    case AdjustmentKind::TonalContrast: return QStringLiteral("Tonal Contrast");
    case AdjustmentKind::Sharpen: return QStringLiteral("Sharpen");
    case AdjustmentKind::ReduceNoise: return QStringLiteral("Reduce Noise");
    }
    return QStringLiteral("Hue/Saturation");
}

std::optional<AdjustmentKind> adjustmentKindFromString(const QString &value)
{
    if (value == QStringLiteral("Hue/Saturation")) return AdjustmentKind::HueSaturation;
    if (value == QStringLiteral("Levels")) return AdjustmentKind::Levels;
    if (value == QStringLiteral("Curves")) return AdjustmentKind::Curves;
    if (value == QStringLiteral("Exposure")) return AdjustmentKind::Exposure;
    if (value == QStringLiteral("Gradient Map")) return AdjustmentKind::GradientMap;
    if (value == QStringLiteral("Grain")) return AdjustmentKind::Grain;
    if (value == QStringLiteral("Invert")) return AdjustmentKind::Invert;
    if (value == QStringLiteral("Black & White")) return AdjustmentKind::BlackWhite;
    if (value == QStringLiteral("Color Balance")) return AdjustmentKind::ColorBalance;
    if (value == QStringLiteral("Gaussian Blur")) return AdjustmentKind::GaussianBlur;
    if (value == QStringLiteral("Motion Blur")) return AdjustmentKind::MotionBlur;
    if (value == QStringLiteral("Progressive Blur")) return AdjustmentKind::ProgressiveBlur;
    if (value == QStringLiteral("Bloom / Glow")) return AdjustmentKind::BloomGlow;
    if (value == QStringLiteral("RGB Split")) return AdjustmentKind::RgbSplit;
    if (value == QStringLiteral("Add Noise")) return AdjustmentKind::AddNoise;
    if (value == QStringLiteral("Vignette")) return AdjustmentKind::Vignette;
    if (value == QStringLiteral("Lens Effects")) return AdjustmentKind::LensEffects;
    if (value == QStringLiteral("Tonal Contrast")) return AdjustmentKind::TonalContrast;
    if (value == QStringLiteral("Sharpen")) return AdjustmentKind::Sharpen;
    if (value == QStringLiteral("Reduce Noise")) return AdjustmentKind::ReduceNoise;
    return std::nullopt;
}

bool isVersion16Adjustment(AdjustmentKind kind)
{
    return kind == AdjustmentKind::ProgressiveBlur || kind == AdjustmentKind::BloomGlow || kind == AdjustmentKind::RgbSplit;
}

bool isVersion9Adjustment(AdjustmentKind kind)
{
    return kind == AdjustmentKind::GaussianBlur || kind == AdjustmentKind::MotionBlur || kind == AdjustmentKind::AddNoise;
}

int adjustmentKindVersion(AdjustmentKind kind)
{
    switch (kind) {
    case AdjustmentKind::GaussianBlur: case AdjustmentKind::MotionBlur: case AdjustmentKind::AddNoise: return 9;
    case AdjustmentKind::ProgressiveBlur: case AdjustmentKind::BloomGlow: case AdjustmentKind::RgbSplit: return 16;
    case AdjustmentKind::Vignette: case AdjustmentKind::LensEffects: case AdjustmentKind::TonalContrast: return 18;
    case AdjustmentKind::Sharpen: return 19;
    case AdjustmentKind::ReduceNoise: return 21;
    default: return 7;
    }
}

int adjustmentRequiredVersion(const QJsonObject &adjustment)
{
    if (adjustment.isEmpty()) return 1;
    int version = 7;
    if (const auto kind = adjustmentKindFromString(adjustment.value(QStringLiteral("kind")).toString()))
        version = adjustmentKindVersion(*kind);
    if (adjustment.contains(QStringLiteral("filterLayerSettings"))) {
        version = std::max(version, 16);
        const QJsonObject f = adjustment.value(QStringLiteral("filterLayerSettings")).toObject();
        if (f.contains(QStringLiteral("vignette")) || f.contains(QStringLiteral("tonal")) || f.contains(QStringLiteral("lens")))
            version = std::max(version, 18);
        if (f.value(QStringLiteral("lens")).toObject().contains(QStringLiteral("prismFringe"))) version = std::max(version, 20);
        if (f.contains(QStringLiteral("sharpen"))) version = std::max(version, 19);
        if (f.contains(QStringLiteral("reduceNoise"))) version = std::max(version, 21);
        if (f.contains(QStringLiteral("bloomThreshold"))) version = std::max(version, 25);
    }
    return version;
}

QString layerEffectKindToString(LayerEffectKind kind)
{
    switch (kind) {
    case LayerEffectKind::Stroke: return QStringLiteral("Stroke");
    case LayerEffectKind::DropShadow: return QStringLiteral("Drop Shadow");
    case LayerEffectKind::ColorOverlay: return QStringLiteral("Color Overlay");
    case LayerEffectKind::InnerShadow: return QStringLiteral("Inner Shadow");
    case LayerEffectKind::OuterGlow: return QStringLiteral("Outer Glow");
    case LayerEffectKind::InnerGlow: return QStringLiteral("Inner Glow");
    case LayerEffectKind::Fill: return QStringLiteral("Fill");
    }
    return QStringLiteral("Stroke");
}

std::optional<LayerEffectKind> layerEffectKindFromString(const QString &value)
{
    if (value == QStringLiteral("Stroke") || value == QStringLiteral("stroke")) return LayerEffectKind::Stroke;
    if (value == QStringLiteral("Drop Shadow") || value == QStringLiteral("shadow")) return LayerEffectKind::DropShadow;
    if (value == QStringLiteral("Color Overlay") || value == QStringLiteral("colorOverlay")) return LayerEffectKind::ColorOverlay;
    if (value == QStringLiteral("Inner Shadow") || value == QStringLiteral("innerShadow")) return LayerEffectKind::InnerShadow;
    if (value == QStringLiteral("Outer Glow") || value == QStringLiteral("outerGlow")) return LayerEffectKind::OuterGlow;
    if (value == QStringLiteral("Inner Glow") || value == QStringLiteral("innerGlow")) return LayerEffectKind::InnerGlow;
    if (value == QStringLiteral("Fill") || value == QStringLiteral("fill")) return LayerEffectKind::Fill;
    return std::nullopt;
}

} // namespace compositor
