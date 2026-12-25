#pragma once

#include <QGuiApplication>
#include <QIconEngine>
#include <QPalette>
#include <QPainter>
#include <QPainterPath>
#include <QTransform>
#include <algorithm>
#include <cmath>
#include <functional>

namespace compositor {

// The Eyedropper's pipette in the 24-unit icon grid, shared by its toolbar icon and the canvas cursor: a tapered glass
// tube with its tip at the lower left, a collar, and a rounded rubber bulb at the upper right, at 45 degrees.
struct PipetteParts { QPainterPath tube, collar, bulb; };
inline PipetteParts pipetteParts()
{
    // Drawn along +x from the tip, then turned to point down and to the left.
    QPainterPath tube; tube.moveTo(0, 0); tube.lineTo(2.6, -0.85); tube.lineTo(4.2, -1.7); tube.lineTo(12.2, -1.7);
    tube.lineTo(12.2, 1.7); tube.lineTo(4.2, 1.7); tube.lineTo(2.6, 0.85); tube.closeSubpath();
    QPainterPath collar; collar.addRoundedRect(QRectF(11.8, -3.1, 2.6, 6.2), 0.9, 0.9);
    QPainterPath bulb; bulb.moveTo(14.4, -2.3); bulb.lineTo(18.6, -2.3); bulb.arcTo(QRectF(16.3, -2.3, 4.6, 4.6), 90, -180);
    bulb.lineTo(14.4, 2.3); bulb.closeSubpath();
    QTransform turn; turn.translate(4.6, 19.4); turn.rotate(-45);
    return {turn.map(tube), turn.map(collar), turn.map(bulb)};
}
constexpr QPointF pipetteTip(4.6, 19.4);

// Render vector geometry at the requested size instead of scaling a tiny bitmap.
class EditorIconEngine final : public QIconEngine {
public:
    explicit EditorIconEngine(int kind) : kind_(kind) {}
    QIconEngine *clone() const override { return new EditorIconEngine(kind_); }
    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap result(size); result.fill(Qt::transparent);
        QPainter painter(&result); paint(&painter, QRect(QPoint(), size), mode, state);
        return result;
    }
    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override
    {
        QPainter &p = *painter;
        p.save();
        const qreal side = std::min(rect.width(), rect.height());
        p.translate(rect.x() + (rect.width() - side) / 2, rect.y() + (rect.height() - side) / 2);
        p.scale(side / 24, side / 24);
        p.translate(12, 12); p.scale(1.15, 1.15); p.translate(-12, -12);
        p.setRenderHint(QPainter::Antialiasing);
        // Drawn in the theme's text tones, so the glyphs read on a dark and a light scheme alike: the accent's tint
        // when switched on, the strongest tone under the pointer, the disabled tone when unavailable.
        const QPalette palette = QGuiApplication::palette();
        const QColor text = palette.color(QPalette::WindowText), window = palette.color(QPalette::Window);
        const bool dark = window.lightnessF() < .5;
        const QColor accent = palette.color(QPalette::Highlight);
        const auto blend = [](const QColor &a, const QColor &b, double t) {
            return QColor::fromRgbF(float(a.redF() + (b.redF() - a.redF()) * t), float(a.greenF() + (b.greenF() - a.greenF()) * t),
                                    float(a.blueF() + (b.blueF() - a.blueF()) * t));
        };
        const QColor ink = mode == QIcon::Disabled ? palette.color(QPalette::Disabled, QPalette::WindowText)
            : state == QIcon::On ? (dark ? blend(accent, Qt::white, .55) : accent.darker(115))
            : mode == QIcon::Active ? (dark ? QColor(Qt::white) : QColor(Qt::black)) : blend(text, accent, .04);
        p.setPen(QPen(ink, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        const int kind = kind_;
        switch (kind) {
        case 0: // Move
            p.drawLine(QPointF(12, 4.5), QPointF(12, 19.5));
            p.drawLine(QPointF(4.5, 12), QPointF(19.5, 12));
            p.drawPolyline(QPolygonF{QPointF(9.5, 7), QPointF(12, 4.5), QPointF(14.5, 7)});
            p.drawPolyline(QPolygonF{QPointF(9.5, 17), QPointF(12, 19.5), QPointF(14.5, 17)});
            p.drawPolyline(QPolygonF{QPointF(7, 9.5), QPointF(4.5, 12), QPointF(7, 14.5)});
            p.drawPolyline(QPolygonF{QPointF(17, 9.5), QPointF(19.5, 12), QPointF(17, 14.5)}); break;
        case 1: { // Marquee
            QPen dashed(ink, 1.25, Qt::DashLine, Qt::FlatCap, Qt::MiterJoin); dashed.setDashPattern({2, 1.7}); p.setPen(dashed);
            p.drawRect(QRectF(5, 5.5, 14, 13)); break;
        }
        case 2: { // Lasso
            QPainterPath path; path.moveTo(5.5, 10.0); path.cubicTo(6.3, 6.1, 11.0, 4.9, 15.6, 6.5);
            path.cubicTo(19.4, 7.9, 19.5, 11.4, 16.4, 13.3); path.cubicTo(13.2, 15.3, 7.2, 14.5, 5.8, 11.2); path.closeSubpath();
            p.drawPath(path); p.drawLine(QPointF(11.2, 14.5), QPointF(14.8, 18.3)); p.drawEllipse(QPointF(15.4, 18.8), .65, .65); break;
        }
        case 3: // Magic wand
            p.drawLine(QPointF(7.0, 17.0), QPointF(15.8, 8.2)); p.drawLine(QPointF(8.2, 18.2), QPointF(17.0, 9.4));
            p.drawLine(QPointF(17.8, 4.8), QPointF(17.8, 8.0)); p.drawLine(QPointF(16.2, 6.4), QPointF(19.4, 6.4));
            p.drawLine(QPointF(7.0, 8.0), QPointF(7.0, 10.4)); p.drawLine(QPointF(5.8, 9.2), QPointF(8.2, 9.2));
            p.drawLine(QPointF(17.8, 15.0), QPointF(17.8, 17.4)); p.drawLine(QPointF(16.6, 16.2), QPointF(19.0, 16.2)); break;
        case 4: // Crop
            p.drawLine(QPointF(7.5, 4.8), QPointF(7.5, 16.5)); p.drawLine(QPointF(7.5, 16.5), QPointF(19.0, 16.5));
            p.drawLine(QPointF(4.8, 7.5), QPointF(16.5, 7.5)); p.drawLine(QPointF(16.5, 7.5), QPointF(16.5, 19.0)); break;
        case 5: { // Brush
            QPainterPath tip; tip.moveTo(6.2, 17.8); tip.cubicTo(6.6, 14.8, 8.2, 14.0, 10.1, 14.4);
            tip.lineTo(12.1, 16.3); tip.cubicTo(11.7, 18.3, 9.3, 19.3, 6.2, 17.8); p.drawPath(tip);
            QPainterPath handle; handle.moveTo(10.0, 14.4); handle.lineTo(16.9, 6.4); handle.cubicTo(18.7, 4.4, 21.0, 6.7, 19.0, 8.5); handle.lineTo(12.0, 16.4); p.drawPath(handle); break;
        }
        case 6: { // Healing
            p.save(); p.translate(12.0, 12.0); p.rotate(-43);
            p.drawRoundedRect(QRectF(-7.0, -3.0, 14.0, 6.0), 3.0, 3.0);
            p.drawLine(QPointF(-2.5, -2.8), QPointF(-2.5, 2.8));
            p.drawLine(QPointF(2.5, -2.8), QPointF(2.5, 2.8));
            p.drawPoint(QPointF(0, -1)); p.drawPoint(QPointF(0, 1)); p.restore(); break;
        }
        case 7: // Clone stamp
            p.drawEllipse(QRectF(10.0, 5.0, 4.0, 4.0)); p.drawLine(QPointF(12.0, 9.0), QPointF(12.0, 14.0));
            p.drawLine(QPointF(8.0, 14.0), QPointF(16.0, 14.0)); p.drawRoundedRect(QRectF(7.0, 14.0, 10.0, 3.0), 1.0, 1.0); p.drawLine(QPointF(6.0, 19.0), QPointF(18.0, 19.0)); break;
        case 8: { // Blur
            QPainterPath drop; drop.moveTo(12.0, 4.8); drop.cubicTo(12.0, 4.8, 7.5, 11.7, 7.5, 15.0);
            drop.cubicTo(7.5, 21.0, 16.5, 21.0, 16.5, 15.0); drop.cubicTo(16.5, 11.7, 12.0, 4.8, 12.0, 4.8); p.drawPath(drop); break;
        }
        case 9: { // Gradient
            QLinearGradient fade(5, 12, 19, 12);
            QColor transparent = ink; transparent.setAlpha(20);
            fade.setColorAt(0, ink); fade.setColorAt(1, transparent);
            p.setBrush(fade); p.drawRoundedRect(QRectF(5, 5.5, 14, 13), 1.5, 1.5); break;
        }
        case 10: // Shape
            p.drawEllipse(QRectF(5.0, 5.0, 10.0, 10.0)); p.drawRoundedRect(QRectF(10.0, 10.0, 9.0, 9.0), 1.3, 1.3); break;
        case 11: { // Eyedropper: a tapered glass pipette, its collar and rubber bulb
            const PipetteParts pipette = pipetteParts();
            p.drawPath(pipette.tube); p.setBrush(ink); p.drawPath(pipette.collar); p.drawPath(pipette.bulb); break;
        }
        case 12: { // Hand
            QPainterPath hand; hand.moveTo(8.0, 18.0); hand.lineTo(5.7, 12.8); hand.cubicTo(5.0, 11.2, 6.8, 10.2, 7.8, 11.7);
            hand.lineTo(9.4, 13.7); hand.lineTo(7.8, 7.7); hand.cubicTo(7.4, 6.1, 9.7, 5.7, 10.0, 7.3); hand.lineTo(11.2, 11.6);
            hand.lineTo(10.4, 6.3); hand.cubicTo(10.2, 4.7, 12.5, 4.5, 12.8, 6.1); hand.lineTo(13.6, 11.2); hand.lineTo(13.1, 7.0);
            hand.cubicTo(12.9, 5.5, 15.1, 5.4, 15.4, 6.9); hand.lineTo(16.0, 11.8); hand.lineTo(16.0, 8.7); hand.cubicTo(15.9, 7.2, 18.0, 7.2, 18.2, 8.7);
            hand.lineTo(18.6, 13.4); hand.cubicTo(18.9, 17.3, 16.6, 19.2, 12.8, 19.4); hand.cubicTo(10.6, 19.5, 9.1, 18.9, 8.0, 18.0); p.drawPath(hand); break;
        }
        case 13: // Zoom out
            p.drawEllipse(QRectF(6.0, 5.5, 10.5, 10.5)); p.drawLine(QPointF(15.0, 14.5), QPointF(19.2, 18.7)); p.drawLine(QPointF(8.7, 10.8), QPointF(13.8, 10.8)); break;
        case 15: // Text
            p.setPen(QPen(ink, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(6.0, 6.5), QPointF(18.0, 6.5)); p.drawLine(QPointF(12.0, 6.5), QPointF(12.0, 18.0));
            p.drawLine(QPointF(8.8, 18.0), QPointF(15.2, 18.0)); break;
        case 16: { // Linked dimensions
            p.save(); p.translate(12.0, 12.0); p.rotate(-38.0);
            p.drawRoundedRect(QRectF(-8.0, -3.2, 9.5, 6.4), 3.2, 3.2);
            p.drawRoundedRect(QRectF(-1.5, -3.2, 9.5, 6.4), 3.2, 3.2);
            p.drawLine(QPointF(-3.1, 0.0), QPointF(3.1, 0.0));
            p.restore(); break;
        }
        case 17: { // New layer
            QPainterPath page; page.moveTo(13, 4.5); page.lineTo(6, 4.5); page.lineTo(6, 19.5);
            page.lineTo(18, 19.5); page.lineTo(18, 9.5); page.lineTo(13, 4.5);
            page.lineTo(13, 9.5); page.lineTo(18, 9.5); p.drawPath(page);
            p.drawLine(QPointF(9, 14), QPointF(15, 14)); p.drawLine(QPointF(12, 11), QPointF(12, 17)); break;
        }
        case 18: { // Layer group
            QPainterPath folder; folder.moveTo(4.5, 18.5); folder.lineTo(4.5, 6); folder.lineTo(10, 6);
            folder.lineTo(12, 8.5); folder.lineTo(19.5, 8.5); folder.lineTo(19.5, 18.5); folder.closeSubpath();
            p.drawPath(folder); break;
        }
        case 19: // Duplicate layer
            p.drawRoundedRect(QRectF(8.5, 8.5, 11, 11), 1.5, 1.5);
            p.drawPolyline(QPolygonF{QPointF(6, 15.5), QPointF(4.5, 15.5), QPointF(4.5, 4.5), QPointF(15.5, 4.5), QPointF(15.5, 6)}); break;
        case 20: // Layer mask
            p.drawRoundedRect(QRectF(4.5, 6, 15, 12), 1.5, 1.5);
            p.setBrush(ink); p.drawEllipse(QPointF(12, 12), 3, 3); break;
        case 21: // More layer actions
            p.setBrush(ink); p.setPen(Qt::NoPen);
            for (int x : {6, 12, 18}) p.drawEllipse(QPointF(x, 12), 1.3, 1.3);
            break;
        case 22: // Delete layer
            p.drawLine(QPointF(5, 7), QPointF(19, 7));
            p.drawPolyline(QPolygonF{QPointF(9, 7), QPointF(9, 4.5), QPointF(15, 4.5), QPointF(15, 7)});
            p.drawPolyline(QPolygonF{QPointF(6.5, 7), QPointF(7.5, 19.5), QPointF(16.5, 19.5), QPointF(17.5, 7)});
            p.drawLine(QPointF(10, 10.5), QPointF(10.5, 16)); p.drawLine(QPointF(14, 10.5), QPointF(13.5, 16)); break;
        case 23: // Zoom tool (neutral magnifier)
            p.drawEllipse(QRectF(5, 4.5, 12, 12)); p.drawLine(QPointF(15.5, 15), QPointF(20, 19.5)); break;
        case 14: // Zoom in
            p.drawEllipse(QRectF(6.0, 5.5, 10.5, 10.5)); p.drawLine(QPointF(15.0, 14.5), QPointF(19.2, 18.7));
            p.drawLine(QPointF(8.7, 10.8), QPointF(13.8, 10.8)); p.drawLine(QPointF(11.25, 8.25), QPointF(11.25, 13.35)); break;
        case 24: // Align left
            p.drawLine(QPointF(6.0, 7.5), QPointF(18.0, 7.5));
            p.drawLine(QPointF(6.0, 12.0), QPointF(13.5, 12.0));
            p.drawLine(QPointF(6.0, 16.5), QPointF(16.5, 16.5)); break;
        case 25: // Align center
            p.drawLine(QPointF(6.0, 7.5), QPointF(18.0, 7.5));
            p.drawLine(QPointF(8.0, 12.0), QPointF(16.0, 12.0));
            p.drawLine(QPointF(7.0, 16.5), QPointF(17.0, 16.5)); break;
        case 26: // Align right
            p.drawLine(QPointF(6.0, 7.5), QPointF(18.0, 7.5));
            p.drawLine(QPointF(10.5, 12.0), QPointF(18.0, 12.0));
            p.drawLine(QPointF(7.5, 16.5), QPointF(18.0, 16.5)); break;
        case 27: // New selection (single square)
            p.drawRect(QRectF(6.0, 6.0, 11.0, 11.0)); break;
        case 28: // Add to selection (square with plus badge)
            p.drawRect(QRectF(5.0, 7.5, 9.5, 9.5));
            p.drawLine(QPointF(14.0, 9.0), QPointF(19.0, 9.0));
            p.drawLine(QPointF(16.5, 6.5), QPointF(16.5, 11.5)); break;
        case 29: // Subtract from selection (square with minus badge)
            p.drawRect(QRectF(5.0, 7.5, 9.5, 9.5));
            p.drawLine(QPointF(14.0, 9.0), QPointF(19.0, 9.0)); break;
        case 31: { // New adjustment layer (a circle, its left half filled)
            p.drawEllipse(QPointF(12, 12), 7, 7);
            QPainterPath half; half.moveTo(12, 5); half.arcTo(QRectF(5, 5, 14, 14), 90, 180); half.closeSubpath();
            p.setBrush(ink); p.drawPath(half); break;
        }
        case 30: { // Layer effects (fx)
            QFont f = p.font();
            f.setPixelSize(11);
            f.setBold(true);
            f.setItalic(true);
            p.setFont(f);
            p.setPen(ink);
            p.drawText(QRectF(2, 3, 20, 18), Qt::AlignCenter, QStringLiteral("fx"));
            break;
        }
        case 32: // Close (the layer search's x)
            p.drawLine(QPointF(7, 7), QPointF(17, 17)); p.drawLine(QPointF(17, 7), QPointF(7, 17)); break;
        case 33: // Filter (three lines, each shorter than the one above)
            p.drawLine(QPointF(5, 7.5), QPointF(19, 7.5));
            p.drawLine(QPointF(7.5, 12), QPointF(16.5, 12));
            p.drawLine(QPointF(10, 16.5), QPointF(14, 16.5)); break;
        case 34: // Play
            p.setBrush(ink); p.setPen(Qt::NoPen);
            p.drawPolygon(QPolygonF{QPointF(8, 5.5), QPointF(18.5, 12), QPointF(8, 18.5)}); break;
        case 35: // Pause
            p.setBrush(ink); p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(7, 5.5, 3.5, 13), 1, 1); p.drawRoundedRect(QRectF(13.5, 5.5, 3.5, 13), 1, 1); break;
        case 36: case 37: case 38: { // Expand, Contract, Feather Selection (mac SelectionModifyIcon, its 18-unit grid)
            // Drawn without the 1.15 enlargement every other glyph takes: these fill their square to the edge.
            p.translate(12, 12); p.scale(1 / 1.15, 1 / 1.15); p.translate(-12, -12);
            const double u = 24.0 / 18;
            const auto at = [u](double x, double y) { return QPointF(x * u, y * u); };
            const auto square = [u](double inset) { return QRectF(inset * u, inset * u, (18 - inset * 2) * u, (18 - inset * 2) * u); };
            const auto corners = [&](const std::function<void(const std::function<QPointF(double, double)> &)> &draw) {
                for (const auto &[fx, fy] : {std::pair{false, false}, {true, false}, {false, true}, {true, true}})
                    draw([&, fx = fx, fy = fy](double x, double y) { return at(fx ? 18 - x : x, fy ? 18 - y : y); });
            };
            const QPen line(ink, 1.4 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            if (kind == 36 || kind == 37) {
                QPen dashed(ink, 1.3 * u, Qt::CustomDashLine, Qt::FlatCap, Qt::MiterJoin);
                dashed.setDashPattern(kind == 36 ? QVector<qreal>{1.6 / 1.3, 1.2 / 1.3} : QVector<qreal>{1.8 / 1.3, 1.4 / 1.3});
                p.setPen(dashed); p.drawRect(square(kind == 36 ? 6.2 : 1.4));
                p.setPen(line);
                corners([&](const std::function<QPointF(double, double)> &c) {
                    if (kind == 36) { p.drawLine(c(4.3, 4.3), c(1.6, 1.6)); p.drawPolyline(QPolygonF{c(1.6, 4.3), c(1.6, 1.6), c(4.3, 1.6)}); }
                    else { p.drawLine(c(4.3, 4.3), c(7.2, 7.2)); p.drawPolyline(QPolygonF{c(7.2, 4.8), c(7.2, 7.2), c(4.8, 7.2)}); }
                });
            } else {
                p.setPen(Qt::NoPen); p.setBrush(ink); p.drawRoundedRect(square(6), 1 * u, 1 * u);
                p.setBrush(Qt::NoBrush);
                QColor middle = ink; middle.setAlphaF(ink.alphaF() * .6f);
                p.setPen(QPen(middle, 1.3 * u)); p.drawRoundedRect(square(3.8), 2 * u, 2 * u);
                QColor outer = ink; outer.setAlphaF(ink.alphaF() * .28f);
                p.setPen(QPen(outer, 1.2 * u)); p.drawRoundedRect(square(1.4), 3.4 * u, 3.4 * u);
            }
            break;
        }
        case 39: case 40: case 41: case 42: case 43: case 44: { // Align left, horizontal centers, right, top, vertical centers, bottom
            // A guide line with two bars of different lengths lined up against it (SF Symbols align.horizontal.*, align.vertical.*).
            const bool vertical = kind >= 42;
            const int where = (kind - 39) % 3;   // 0 start, 1 middle, 2 end
            p.save();
            if (vertical) { p.translate(12, 12); p.rotate(90); p.scale(1, -1); p.translate(-12, -12); }
            const double line = where == 0 ? 5 : where == 1 ? 12 : 19;
            p.drawLine(QPointF(line, 4), QPointF(line, 20));
            p.setPen(Qt::NoPen); p.setBrush(ink);
            const auto bar = [&](double length, double y) {
                const double left = where == 0 ? line + 1.8 : where == 1 ? 12 - length / 2 : line - 1.8 - length;
                p.drawRoundedRect(QRectF(left, y, length, 4), 1, 1);
            };
            bar(where == 1 ? 13 : 11, 6.5); bar(where == 1 ? 8 : 6.5, 13.5);
            p.restore();
            break;
        }
        case 45: case 46: case 47: case 48: { // Distribute horizontal centers, vertical centers, horizontal spacing, vertical spacing
            const bool vertical = kind == 46 || kind == 48, spacing = kind >= 47;
            p.save();
            if (vertical) { p.translate(12, 12); p.rotate(90); p.translate(-12, -12); }
            if (spacing) { p.drawLine(QPointF(4, 4), QPointF(4, 20)); p.drawLine(QPointF(20, 4), QPointF(20, 20)); }
            p.setPen(Qt::NoPen); p.setBrush(ink);
            if (spacing) { p.drawRoundedRect(QRectF(7, 7, 3.5, 10), 1, 1); p.drawRoundedRect(QRectF(13.5, 9, 3.5, 6), 1, 1); }
            else {
                p.drawRoundedRect(QRectF(4.5, 8, 3.5, 8), 1, 1); p.drawRoundedRect(QRectF(10.25, 5, 3.5, 14), 1, 1); p.drawRoundedRect(QRectF(16, 9, 3.5, 6), 1, 1);
                p.setPen(QPen(ink, 1, Qt::DotLine)); p.setBrush(Qt::NoBrush); p.drawLine(QPointF(3, 12), QPointF(21, 12));
            }
            p.restore();
            break;
        }
        case 49: case 50: { // Flip Horizontal, Flip Vertical (SF Symbols arrow.left.and.right.righttriangle.left.righttriangle.right)
            p.save();
            if (kind == 50) { p.translate(12, 12); p.rotate(90); p.translate(-12, -12); }
            p.drawLine(QPointF(12, 3.5), QPointF(12, 20.5));
            p.setBrush(ink); p.drawPolygon(QPolygonF{QPointF(10, 9.5), QPointF(10, 19.5), QPointF(3.5, 19.5)});
            p.setBrush(Qt::NoBrush); p.drawPolygon(QPolygonF{QPointF(14, 9.5), QPointF(14, 19.5), QPointF(20.5, 19.5)});
            p.drawLine(QPointF(6, 5), QPointF(18, 5));
            p.drawPolyline(QPolygonF{QPointF(7.8, 3.2), QPointF(6, 5), QPointF(7.8, 6.8)});
            p.drawPolyline(QPolygonF{QPointF(16.2, 3.2), QPointF(18, 5), QPointF(16.2, 6.8)});
            p.restore();
            break;
        }
        case 51: { // New filter layer: a ring around a checkered disc (mac b611179 CheckerCircleIcon)
            p.drawEllipse(QPointF(12, 12), 7.5, 7.5);
            p.save();
            QPainterPath disc; disc.addEllipse(QPointF(12, 12), 5, 5);
            p.setClipPath(disc);
            p.setPen(Qt::NoPen); p.setBrush(ink);
            for (int row = 0; row < 4; ++row) for (int column = 0; column < 4; ++column)
                if ((row + column) % 2 == 0) p.drawRect(QRectF(7 + column * 2.5, 7 + row * 2.5, 2.5, 2.5));
            p.restore();
            break;
        }
        case 56: { // Warp: concentric arcs and spokes, a square grip at each corner (mac WarpIcon, its 20 x 16 grid)
            p.save(); p.translate(2, 4);
            const QPointF center(10, 21); const double spread = M_PI / 7;
            const auto at = [&](double radius, double angle) { return QPointF(center.x() + radius * std::sin(angle), center.y() - radius * std::cos(angle)); };
            p.setPen(QPen(ink, 1));
            for (int i = 0; i < 4; ++i) {
                const double radius = 19 - 10 * i / 3.0, angle = (2 * i / 3.0 - 1) * spread;
                QPainterPath arc; arc.moveTo(at(radius, -spread));
                for (int step = 1; step <= 12; ++step) arc.lineTo(at(radius, -spread + 2 * spread * step / 12));
                p.drawPath(arc); p.drawLine(at(19, angle), at(9, angle));
                if (i == 0 || i == 3) for (const double r : {19.0, 9.0}) p.fillRect(QRectF(at(r, angle) - QPointF(1.25, 1.25), QSizeF(2.5, 2.5)), ink);
            }
            p.restore(); break;
        }
        case 58: { // Presets (mac square.stack)
            p.drawRoundedRect(QRectF(5, 10, 14, 10), 2, 2); p.drawLine(QPointF(6.5, 7.2), QPointF(17.5, 7.2)); p.drawLine(QPointF(8, 4.5), QPointF(16, 4.5)); break;
        }
        case 59: { // Rename (mac pencil)
            p.save(); p.translate(12, 12); p.rotate(45);
            p.drawRect(QRectF(-2, -9, 4, 13)); QPainterPath tip; tip.moveTo(-2, 4); tip.lineTo(0, 8.5); tip.lineTo(2, 4); p.drawPath(tip);
            p.drawLine(QPointF(-2, -6), QPointF(2, -6)); p.restore(); break;
        }
        case 57: { // Reset (mac arrow.counterclockwise)
            p.drawArc(QRectF(5, 5.5, 14, 14), 130 * 16, 310 * 16);
            QPainterPath head; head.moveTo(8.6, 3.2); head.lineTo(7.2, 7.4); head.lineTo(11.4, 8.4); p.drawPath(head); break;
        }
        case 54: case 55: { // Shown, Hidden (mac eye, eye.slash)
            QPainterPath lid; lid.moveTo(3, 12); lid.cubicTo(6, 6.6, 18, 6.6, 21, 12); lid.cubicTo(18, 17.4, 6, 17.4, 3, 12);
            p.drawPath(lid); p.setBrush(ink); p.drawEllipse(QPointF(12, 12), 2.3, 2.3); p.setBrush(Qt::NoBrush);
            if (kind == 55) p.drawLine(QPointF(4.5, 19), QPointF(19.5, 5));
            break;
        }
        case 52: case 53: { // Sound on, sound off (mac speaker.wave.2.fill, speaker.slash.fill)
            QPainterPath speaker;
            speaker.moveTo(4.5, 9.5); speaker.lineTo(8, 9.5); speaker.lineTo(12.5, 5.5); speaker.lineTo(12.5, 18.5);
            speaker.lineTo(8, 14.5); speaker.lineTo(4.5, 14.5); speaker.closeSubpath();
            p.save(); p.setPen(Qt::NoPen); p.setBrush(ink); p.drawPath(speaker); p.restore();
            if (kind_ == 52) {
                p.drawArc(QRectF(10.5, 8.5, 7, 7), -55 * 16, 110 * 16);
                p.drawArc(QRectF(9, 5.5, 12, 13), -55 * 16, 110 * 16);
            } else {
                p.drawLine(QPointF(4, 4.5), QPointF(20, 19.5));
            }
            break;
        }
        default: break;
        }

        p.restore();
    }
private:
    int kind_;
};

inline QIcon editorIcon(int kind) { return QIcon(new EditorIconEngine(kind)); }
} // namespace compositor
