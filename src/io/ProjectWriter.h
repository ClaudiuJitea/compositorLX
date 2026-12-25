#pragma once

#include "core/Document.h"

#include <stdexcept>

#include "io/ProjectDigest.h"

namespace compositor {

class ProjectWriteError final : public std::runtime_error {
public:
    explicit ProjectWriteError(const QString &message, bool isConflict = false);
    [[nodiscard]] QString message() const { return message_; }
    [[nodiscard]] bool isConflict() const { return isConflict_; }
private:
    QString message_;
    bool isConflict_ = false;
};

enum class SaveFaultInjection {
    None,
    FailAfterBackupBeforeInstall,
    FailInstallStaged,
    FailRollbackRestore,
    CrashAfterBackupBeforeInstall
};

struct SaveResult final {
    enum class Status {
        Success,
        Conflict,
        IoError
    };
    Status status = Status::Success;
    QString errorMessage;
    std::optional<ProjectDigest> installedDigest;
};

struct ExpectedDestinationState final {
    enum class Mode {
        Any,
        MustBeAbsent,
        MustMatchDigest
    };
    Mode mode = Mode::Any;
    ProjectDigest digest;

    static ExpectedDestinationState any() {
        return {Mode::Any, {}};
    }
    static ExpectedDestinationState mustBeAbsent() {
        return {Mode::MustBeAbsent, {}};
    }
    static ExpectedDestinationState mustMatch(const ProjectDigest &d) {
        return {Mode::MustMatchDigest, d};
    }
};

class ProjectWriter final {
public:
    // The newest format version (mac ProjectManifest.current). New saves write the lowest version their content needs.
    static constexpr int currentVersion = 25;
    using SaveResult = compositor::SaveResult;
    using ExpectedDestinationState = compositor::ExpectedDestinationState;
    using WorkerDelayHook = std::function<void(const QString &stage, const QString &destination)>;

    static void setWorkerDelayHook(WorkerDelayHook hook);
    // A text layer's style as the project file stores it (mac LayerTextStyle Codable), for MCP's get_project.
    [[nodiscard]] static QJsonObject textStyleJson(const TextStyle &style);

    static void save(const Document &document, const QString &projectDirectory,
                     SaveFaultInjection fault = SaveFaultInjection::None);
    static SaveResult saveAtomicChecked(const Document &document,
                                       const QString &projectDirectory,
                                       const ExpectedDestinationState &expectedState,
                                       SaveFaultInjection fault = SaveFaultInjection::None);
    static SaveResult saveAtomicChecked(const Document &document,
                                       const QString &projectDirectory,
                                       const std::optional<ProjectDigest> &expectedDigest,
                                       bool checkConflict = true,
                                       SaveFaultInjection fault = SaveFaultInjection::None);
    static bool recoverInterruptedPackage(const QString &projectDirectory);
    [[nodiscard]] static int computeTargetVersion(const Document &document);
    // The lowest format version that can carry everything in `document`, whatever version it was loaded as. Code that
    // brings content into a document (copying layers between tabs) raises `formatVersion` to at least this.
    [[nodiscard]] static int minimumRequiredVersion(const Document &document);
};

} // namespace compositor
