#include "ui/FilterMenuSettings.h"

#include <QSettings>

namespace compositor::FilterMenuSettings {
namespace {
const QString key = QStringLiteral("filters.hiddenFromMenus");
void store(const QSet<QString> &names)
{
    QSettings settings;
    if (names.isEmpty()) { settings.remove(key); return; }
    QStringList list(names.begin(), names.end());
    list.sort();
    settings.setValue(key, list);
}
} // namespace

const QStringList &layerFilters()
{
    static const QStringList names{
        QStringLiteral("Gaussian Blur"), QStringLiteral("Motion Blur"), QStringLiteral("Progressive Blur"), QStringLiteral("Sharpen"),
        QStringLiteral("Reduce Noise"), QStringLiteral("Add Noise"), QStringLiteral("Vignette"), QStringLiteral("Bloom / Glow"),
        QStringLiteral("RGB Split"), QStringLiteral("Lens Effects"), QStringLiteral("Tonal Contrast")};
    return names;
}

const QStringList &otherFilters()
{
    static const QStringList names{
        QStringLiteral("Pixelate"), QStringLiteral("Dither"), QStringLiteral("Retro Print"), QStringLiteral("Scanlines"),
        QStringLiteral("Volumetric Light"), QStringLiteral("Rim Light"), QStringLiteral("Lens Correction"),
        QStringLiteral("Camera Raw Filter"), QStringLiteral("Remove Background")};
    return names;
}

QSet<QString> hidden()
{
    QSet<QString> names;
    for (const QString &name : QSettings().value(key).toStringList())
        if (layerFilters().contains(name) || otherFilters().contains(name)) names.insert(name);
    return names;
}

void setVisible(bool visible, const QString &filter)
{
    QSet<QString> names = hidden();
    if (visible) names.remove(filter); else names.insert(filter);
    store(names);
}

void showAll() { store({}); }
} // namespace compositor::FilterMenuSettings
