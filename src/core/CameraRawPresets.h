#pragma once

#include "core/CameraRaw.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVector>
#include <optional>

// Named Camera Raw looks (mac 2.2.1 CameraRawPresets). They belong to the app, not to a project, and are stored with the Mac's
// own names for every setting, so a preset file moves between the two.
namespace compositor {

// `settings` as a preset stores them: without the Geometry guide lines, which belong to the image they were drawn on, or the
// point colors' Visualize switches, which are a view of the panel.
[[nodiscard]] CameraRawSettings cameraRawForPreset(CameraRawSettings settings);
[[nodiscard]] QJsonObject cameraRawPresetObject(const CameraRawSettings &settings);
// Settings read back: fields left out take their defaults, unknown ones are ignored, values are clamped to their ranges.
// Nothing when they can't be read (not an object, or a choice this build lacks).
[[nodiscard]] std::optional<CameraRawSettings> cameraRawFromPreset(const QJsonValue &object);

struct CameraRawPreset {
    QString name;
    CameraRawSettings settings;
};

// One JSON file, {"version": 1, "presets": [{"name": …, "settings": {…}}]}. A preset this build can't read is left out of the
// list but written back as it was; a file that can't be read at all is set aside as .bak before it is replaced.
class CameraRawPresetStore final {
public:
    static constexpr int nameLimit = 64;
    explicit CameraRawPresetStore(const QString &path);
    // The app's own, in its data folder.
    static CameraRawPresetStore &shared();

    [[nodiscard]] const QVector<CameraRawPreset> &presets() const { return presets_; }   // sorted by name, ignoring case
    [[nodiscard]] const CameraRawPreset *preset(const QString &name) const;
    // The preset `settings` are set to, preferring `picked` when several match. One saved with White Balance › Auto matches
    // whatever balance Auto found for this image.
    [[nodiscard]] const CameraRawPreset *matching(const CameraRawSettings &settings, const QString &picked = {}) const;
    // `name` trimmed; empty when that leaves nothing, or more than `nameLimit` characters.
    [[nodiscard]] static QString validName(const QString &name);
    void reload();
    // Each says why it couldn't be done, or nothing when it was.
    QString save(const CameraRawSettings &settings, const QString &name);
    QString rename(const QString &name, const QString &newName);
    QString remove(const QString &name);

private:
    QString write(QVector<CameraRawPreset> list);

    QString path_;
    QVector<CameraRawPreset> presets_;
    QJsonArray unreadable_;
    bool fileIsUnreadable_ = false;
};

} // namespace compositor
