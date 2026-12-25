#pragma once
#include <QImage>

// Filter › Retro Print (mac 94f2194 RetroPrint.swift): a halftone screen, worn ink and glowing highlights. The screen and
// the plates' offsets are measured in layer pixels.
struct RetroPrintSettings {
    double dotSize = 8.5, ink = 65, grain = 55, separation = 1.2, distress = 30, glow = 45;
    [[nodiscard]] bool isIdentity() const { return ink == 0 && grain == 0 && separation == 0 && distress == 0 && glow == 0; }
    [[nodiscard]] RetroPrintSettings normalized() const;
    // `seed`: one for the whole edit, so the preview and OK give the same grain and wear.
    [[nodiscard]] QImage apply(const QImage &image, quint32 seed) const;
    bool operator==(const RetroPrintSettings &) const = default;
};
