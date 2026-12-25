#pragma once

#include "core/Document.h"

#include <QImage>
#include <QPointF>
#include <QSet>
#include <array>
#include <optional>
#include <vector>

namespace compositor {

// The Move bar's Warp (mac 2.0 WarpMesh). Offsets in document pixels: four corners carry the surface, eight tangents bend its
// edges, and each of the 16 intersections can move on its own without disturbing the others.
struct WarpMesh {
    // What a drag moves: a control (0…15 intersections, 16…23 tangent grips), or the surface itself at a unit point.
    struct Target {
        int control = -1;
        QPointF surface;
        bool operator==(const Target &) const = default;
    };
    struct Warped { QImage image; LayerTransform transform; };

    static constexpr std::array<int, 4> corners{0, 3, 12, 15};
    static constexpr std::array<int, 8> anchors{0, 3, 12, 15, 0, 12, 3, 15};
    static constexpr std::array<int, 8> ends{3, 0, 15, 12, 12, 0, 15, 3};

    QSet<int> pins;

    [[nodiscard]] bool changed() const;
    [[nodiscard]] WarpMesh moved(int control, const QPointF &delta) const;
    [[nodiscard]] WarpMesh moved(const Target &target, const QPointF &delta) const;
    // The 24 controls over `transform`, in document pixels.
    [[nodiscard]] std::vector<QPointF> controls(const LayerTransform &transform) const;
    // The undeformed unit coordinates under a point on the warped surface.
    [[nodiscard]] std::optional<QPointF> surfacePoint(const QPointF &point, const LayerTransform &transform) const;
    // (divisions + 1)² points of the surface, row by row, in document pixels.
    [[nodiscard]] std::vector<QPointF> grid(const LayerTransform &transform, int divisions) const;
    // `image`, placed at `transform`, over the surface. `mask`: one gray channel. `limit` caps the result's long side for
    // a preview; 0 makes it whole. Nothing when it would be too large.
    [[nodiscard]] std::optional<Warped> warp(const QImage &image, const LayerTransform &transform, bool mask, int limit = 0) const;

    bool operator==(const WarpMesh &) const = default;

private:
    [[nodiscard]] QPointF base(double u, double v) const;
    [[nodiscard]] std::array<QPointF, 16> residuals() const;
    void keepResiduals(const std::array<QPointF, 16> &local);

    std::array<QPointF, 16> nodes_{};
    std::array<QPointF, 8> bends_{};
    std::array<QPointF, 4> surface_{};
};

} // namespace compositor
