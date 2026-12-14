#pragma once

#include <QJsonObject>

#include "core/Document.h"

#include <QString>

#include <stdexcept>

namespace compositor {

class ProjectError final : public std::runtime_error {
public:
    explicit ProjectError(const QString &message);
    [[nodiscard]] QString message() const;

private:
    QString message_;
};

class ProjectReader final {
public:
    [[nodiscard]] static Document load(const QString &projectDirectory);
    // What's wrong with an adjustment layer's settings, as opening a project of `formatVersion` would say; empty when
    // they'd open (for MCP's set_adjustment, mac EditorAutomation.mergedAdjustment).
    [[nodiscard]] static QString adjustmentProblem(const QJsonObject &adjustment, int formatVersion);
};

} // namespace compositor

