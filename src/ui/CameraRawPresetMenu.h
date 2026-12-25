#pragma once

#include "core/CameraRawPresets.h"

#include <QPointer>
#include <QPushButton>
#include <functional>

class QFrame;

namespace compositor {

// The Presets button at the top of the Camera Raw panel, named for the look in use, and its list of saved looks (mac 2.2.1
// CameraRawPresetMenu). Clicking one applies it and leaves the list open to try another; pointing at one shows Rename and
// Delete, which both happen on its row. The field below them names the panel's settings as a new one.
class CameraRawPresetMenu final : public QPushButton {
    Q_OBJECT
public:
    CameraRawPresetMenu(CameraRawPresetStore &store, std::function<CameraRawSettings()> settings,
                        std::function<void(const CameraRawSettings &)> apply, QWidget *parent = nullptr);
    // The panel's settings changed: the button is named for the preset they match, if any.
    void refresh();
    void openList();

private:
    void rebuild();
    [[nodiscard]] QString current() const;
    // Takes the name being typed on a row. False, saying why, when it can't be used; the field stays open to change it.
    bool finishRenaming();
    void save();

    CameraRawPresetStore &store_;
    std::function<CameraRawSettings()> settings_;
    std::function<void(const CameraRawSettings &)> apply_;
    QPointer<QFrame> list_;
    QString picked_, renaming_, deleting_, failure_;
};

} // namespace compositor
