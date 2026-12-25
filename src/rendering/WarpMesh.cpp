#include "rendering/WarpMesh.h"

#include "BrushPixels.h"
#include "core/DocumentLimits.h"
#include "rendering/DeepImage.h"
#include "rendering/DownsampleCache.h"

#include <QColorSpace>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace compositor {
namespace {
double smooth(double t) { return t * t * (3 - 2 * t); }

// The four interior control weights of a bicubic Bézier patch, which vanish on the perimeter.
std::array<double, 4> surfaceWeights(double u, double v)
{
    const double envelope = 9 * u * (1 - u) * v * (1 - v);
    return {(1 - u) * (1 - v) * envelope, u * (1 - v) * envelope, (1 - u) * v * envelope, u * v * envelope};
}

bool isCorner(int i) { return std::find(WarpMesh::corners.begin(), WarpMesh::corners.end(), i) != WarpMesh::corners.end(); }

// A unit point of the layer's box in document pixels; the flips are the picture's, not the box's (mac LayerTransform.point).
class Placement {
public:
    explicit Placement(const LayerTransform &transform)
        : center_(transform.center()), size_(transform.size), cosine_(std::cos(qDegreesToRadians(transform.rotation))),
          sine_(std::sin(qDegreesToRadians(transform.rotation))) {}
    QPointF operator()(double u, double v) const
    {
        const double x = (u - 0.5) * size_.width(), y = (v - 0.5) * size_.height();
        return {center_.x() + x * cosine_ - y * sine_, center_.y() + x * sine_ + y * cosine_};
    }
private:
    QPointF center_;
    QSizeF size_;
    double cosine_, sine_;
};
} // namespace

bool WarpMesh::changed() const
{
    const auto moved = [](const QPointF &p) { return p.x() != 0 || p.y() != 0; };
    return std::any_of(nodes_.begin(), nodes_.end(), moved) || std::any_of(bends_.begin(), bends_.end(), moved)
        || std::any_of(surface_.begin(), surface_.end(), moved);
}

// The corner patch, its four edge curves, and the smooth interior bend.
QPointF WarpMesh::base(double u, double v) const
{
    const auto curve = [&](size_t i, double t) { return (bends_[i] * (1 - t) + bends_[i + 1] * t) * (3 * t * (1 - t)); };
    // A tangent bends its full edge, with cubic falloff toward the opposite edge.
    const auto falloff = [](double t) { return t * t * t; };
    const QPointF top = nodes_[0] * (1 - u) + nodes_[3] * u, bottom = nodes_[12] * (1 - u) + nodes_[15] * u;
    QPointF offset = top * (1 - v) + bottom * v + curve(0, u) * falloff(1 - v) + curve(2, u) * falloff(v)
        + curve(4, v) * falloff(1 - u) + curve(6, v) * falloff(u);
    const std::array<double, 4> weights = surfaceWeights(u, v);
    for (size_t i = 0; i < 4; ++i) offset += surface_[i] * weights[i];
    return offset;
}

std::array<QPointF, 16> WarpMesh::residuals() const
{
    std::array<QPointF, 16> local;
    for (size_t i = 0; i < 16; ++i) local[i] = nodes_[i] - base(double(i % 4) / 3, double(i / 4) / 3);
    return local;
}

// The other intersections follow the surface, each keeping what it was moved by on its own; pinned ones stay.
void WarpMesh::keepResiduals(const std::array<QPointF, 16> &local)
{
    for (int i = 0; i < 16; ++i)
        if (!isCorner(i) && !pins.contains(i)) nodes_[size_t(i)] = base(double(i % 4) / 3, double(i / 4) / 3) + local[size_t(i)];
}

WarpMesh WarpMesh::moved(int control, const QPointF &delta) const
{
    if (control < 0 || control >= 24 || pins.contains(control)) return *this;
    WarpMesh result = *this;
    // A tangent's grip is shown halfway to its control point, so that moves twice as far.
    if (control < 16) result.nodes_[size_t(control)] += delta;
    else result.bends_[size_t(control - 16)] += delta * 2;
    if (control >= 16 || isCorner(control)) result.keepResiduals(residuals());
    return result;
}

WarpMesh WarpMesh::moved(const Target &target, const QPointF &delta) const
{
    if (target.control >= 0) return moved(target.control, delta);
    const double u = target.surface.x(), v = target.surface.y();
    struct Edge { size_t bend; double along, toward; size_t first, second; };
    const std::array<Edge, 4> edges{{{0, u, 1 - v, 0, 1}, {2, u, v, 2, 3}, {4, v, 1 - u, 0, 2}, {6, v, u, 1, 3}}};
    std::array<double, 4> shares;
    for (size_t i = 0; i < 4; ++i) shares[i] = smooth(std::max(0.0, 2 * edges[i].toward - 1));
    const double edgeShare = std::accumulate(shares.begin(), shares.end(), 0.0);
    const std::array<double, 4> weights = surfaceWeights(u, v);
    // Follow the grab point through the interior and blend toward an edge bend near the perimeter.
    const double strength = std::max(std::inner_product(weights.begin(), weights.end(), weights.begin(), 0.0), 1.0 / 32);
    WarpMesh result = *this;
    for (size_t i = 0; i < 4; ++i) result.surface_[i] += delta * (std::max(0.0, 1 - edgeShare) * weights[i] / strength);
    for (size_t i = 0; i < 4; ++i) {
        const auto &[bend, along, toward, first, second] = edges[i];
        if (shares[i] <= 0) continue;
        const double curve = 3 * along * (1 - along);
        // The two tangents and the interior controls beside them move together.
        const double profile = toward * toward * (toward + 6 * (1 - toward));
        const double gain = shares[i] / (std::max(1.0, edgeShare) * std::max(curve * profile * ((1 - along) * (1 - along) + along * along), 1.0 / 8));
        const QPointF a = delta * (gain * (1 - along)), b = delta * (gain * along);
        result.bends_[bend] += a;
        result.bends_[bend + 1] += b;
        result.surface_[first] += a * 2;
        result.surface_[second] += b * 2;
    }
    result.keepResiduals(residuals());
    return result;
}

std::vector<QPointF> WarpMesh::controls(const LayerTransform &transform) const
{
    const Placement place(transform);
    std::vector<QPointF> points;
    points.reserve(24);
    for (size_t i = 0; i < 16; ++i) points.push_back(place(double(i % 4) / 3, double(i / 4) / 3) + nodes_[i]);
    for (size_t i = 0; i < 8; ++i) {
        const QPointF a = points[size_t(anchors[i])], b = points[size_t(ends[i])];
        points.push_back(a + (b - a) / 6 + bends_[i] / 2);
    }
    return points;
}

std::optional<QPointF> WarpMesh::surfacePoint(const QPointF &point, const LayerTransform &transform) const
{
    constexpr int divisions = 12, stride = divisions + 1;
    const std::vector<QPointF> points = grid(transform, divisions);
    const auto hit = [&](int a, int b, int c) -> std::optional<QPointF> {
        const QPointF p = points[size_t(a)], ab = points[size_t(b)] - p, ac = points[size_t(c)] - p, ap = point - p;
        const double area = ab.x() * ac.y() - ab.y() * ac.x();
        if (std::abs(area) <= 1e-9) return std::nullopt;
        const double v = (ap.x() * ac.y() - ap.y() * ac.x()) / area, w = (ab.x() * ap.y() - ab.y() * ap.x()) / area;
        if (v < 0 || w < 0 || v + w > 1) return std::nullopt;
        const double u = 1 - v - w;
        const double column = (a % stride) * u + (b % stride) * v + (c % stride) * w, row = (a / stride) * u + (b / stride) * v + (c / stride) * w;
        return QPointF(std::clamp(column / divisions, 0.0, 1.0), std::clamp(row / divisions, 0.0, 1.0));
    };
    // The rasterizer's draw order backwards: where a folded mesh covers a point more than once, what shows is picked.
    for (int row = divisions - 1; row >= 0; --row) for (int column = divisions - 1; column >= 0; --column) {
        const int i = row * stride + column;
        if (const auto unit = hit(i, i + stride + 1, i + stride)) return unit;
        if (const auto unit = hit(i, i + 1, i + stride + 1)) return unit;
    }
    return std::nullopt;
}

// Smoothstep gives a local edit no slope at its cell's boundaries, keeping the surface's own tangents there. The canvas's
// outline and the pixels sample this same surface.
std::vector<QPointF> WarpMesh::grid(const LayerTransform &transform, int divisions) const
{
    const Placement place(transform);
    const std::array<QPointF, 16> local = residuals();
    std::vector<QPointF> points;
    points.reserve(size_t(divisions + 1) * size_t(divisions + 1));
    for (int row = 0; row <= divisions; ++row) {
        const double v = double(row) / divisions;
        const int y = std::min(2, int(v * 3));
        const double t = smooth(v * 3 - y);
        for (int column = 0; column <= divisions; ++column) {
            const double u = double(column) / divisions;
            const int x = std::min(2, int(u * 3));
            const double s = smooth(u * 3 - x);
            const size_t i = size_t(y * 4 + x);
            const QPointF top = local[i] * (1 - s) + local[i + 1] * s, bottom = local[i + 4] * (1 - s) + local[i + 5] * s;
            points.push_back(place(u, v) + base(u, v) + top * (1 - t) + bottom * t);
        }
    }
    return points;
}

std::optional<WarpMesh::Warped> WarpMesh::warp(const QImage &image, const LayerTransform &transform, bool mask, int limit) const
{
    if (image.isNull()) return std::nullopt;
    const int divisions = limit > 0 ? 48 : 144;
    const std::vector<QPointF> points = grid(transform, divisions);
    double left = points[0].x(), right = left, top = points[0].y(), bottom = top;
    for (const QPointF &p : points) {
        if (!(std::abs(p.x()) <= 1'000'000 && std::abs(p.y()) <= 1'000'000)) return std::nullopt;
        left = std::min(left, p.x()); right = std::max(right, p.x()); top = std::min(top, p.y()); bottom = std::max(bottom, p.y());
    }
    left = std::floor(left); top = std::floor(top);
    const QSizeF size(std::ceil(right) - left, std::ceil(bottom) - top);
    if (size.width() < 1 || size.height() < 1 || size.width() > DocumentLimits::maxSide || size.height() > DocumentLimits::maxSide
        || size.width() * size.height() > double(DocumentLimits::maxSurfacePixels)) return std::nullopt;
    Warped result;
    result.transform.origin = QPointF(left, top);
    result.transform.size = size;
    result.transform.sampling = transform.sampling;
    // A uniform 1 × 1 mask covers any shape.
    if (mask && image.size() == QSize(1, 1)) { result.image = image; return result; }
    const double longest = std::max(size.width(), size.height()), scale = limit > 0 ? std::min(1.0, limit / longest) : 1.0;
    const int w = int(std::ceil(size.width() * scale)), h = int(std::ceil(size.height() * scale));
    const QImage source = limit > 0 ? DownsampleCache::shared().image(image, std::max(double(w) / image.width(), double(h) / image.height())) : image;
    const QImage pixels = mask ? source.convertToFormat(QImage::Format_Grayscale8) : DeepImage::canonical(source);
    const bool deep = !mask && DeepImage::isDeep(pixels), hdr = !mask && DeepImage::isHDR(pixels);
    const size_t pixelBytes = size_t(pixels.depth()) / 8;
    // The kernel takes rows without the padding QImage gives one-channel ones.
    std::vector<uchar> packed;
    const void *from = pixels.constBits();
    if (size_t(pixels.bytesPerLine()) != size_t(pixels.width()) * pixelBytes) {
        const size_t row = size_t(pixels.width()) * pixelBytes;
        packed.resize(row * size_t(pixels.height()));
        for (int y = 0; y < pixels.height(); ++y) std::memcpy(packed.data() + size_t(y) * row, pixels.constScanLine(y), row);
        from = packed.data();
    }
    std::vector<MeshVertex> vertices;
    vertices.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        const double u = double(i % size_t(divisions + 1)) / divisions, v = double(i / size_t(divisions + 1)) / divisions;
        vertices.push_back({(points[i].x() - left) * w / size.width(), (points[i].y() - top) * h / size.height(),
                            (transform.flipX ? 1 - u : u) * pixels.width(), (transform.flipY ? 1 - v : v) * pixels.height()});
    }
    std::vector<uchar> target(size_t(w) * size_t(h) * pixelBytes, 0);
    mesh_raster(from, pixels.width(), pixels.height(), target.data(), w, h, vertices.data(), divisions, mask ? 1 : 4, deep, hdr,
                transform.sampling == Sampling::Nearest);
    result.image = QImage(w, h, pixels.format());
    if (result.image.isNull()) return std::nullopt;
    result.image.setColorSpace(image.colorSpace());
    for (int y = 0; y < h; ++y) std::memcpy(result.image.scanLine(y), target.data() + size_t(y) * size_t(w) * pixelBytes, size_t(w) * pixelBytes);
    return result;
}

} // namespace compositor
