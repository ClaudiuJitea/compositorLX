#pragma once

#include "core/Document.h"

#include <QByteArray>
#include <QImage>
#include <QMap>
#include <QPointF>
#include <QString>
#include <QStringList>

#include <optional>

namespace compositor {

// Reads a Photoshop 6 type layer ("TySh") into the editor's text model (macOS PSDText.swift; Adobe's Photoshop File
// Formats Specification, Type Tool Object Setting). The engine dictionary inside EngineData supplies the face, size,
// color, tracking, leading and alignment. Anything the model cannot represent (vertical text, shear, uneven scale)
// stays pixels.
struct PSDTextSource {
    TextStyle style;
    QStringList notes;
    QPointF documentAnchor;     // Document point that the image anchor should land on.
    double rotation = 0.0;
    bool flipY = false;
    bool anchorIsFrame = false; // The anchor is the paragraph frame's top-left; otherwise the point-text baseline.
};

struct PSDTextRendered {
    QImage image;
    LayerTransform transform;
};

// A Photoshop layer's effects (its `lfx2` descriptor, or `lmfx` when it has several of one kind), as the layer
// effects the editor has, with a line for each part that couldn't come across (macOS PSDEffects.swift, 1.9.3).
namespace PSDEffects {
struct Result {
    LayerEffects effects;
    QStringList notes;
};
// `fill` is the layer's Fill opacity (0–255) and `globalAngle` the document's light angle, which effects set to use
// it follow instead of their own. Nothing when the layer has no effects the editor can show and nothing to note.
std::optional<Result> parse(const QMap<QString, QByteArray> &extra, quint8 fill, double globalAngle);
} // namespace PSDEffects

namespace PSDText {
QString rasterizedNote();
QString firstStyleNote();
QString warpNote();
QString fauxNote();
QString justifyNote();
// Null when the face is installed.
QString missingFontNote(const QString &name);

std::optional<QRectF> artboard(const QMap<QString, QByteArray> &extra);
std::optional<PSDTextSource> parse(const QMap<QString, QByteArray> &extra);
std::optional<PSDTextRendered> render(const PSDTextSource &source);
} // namespace PSDText

} // namespace compositor
