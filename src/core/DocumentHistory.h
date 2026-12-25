#pragma once

#include "core/Document.h"

#include <optional>
#include <memory>

namespace compositor {

class DocumentHistory final {
public:
    // The document as it was when the edit now ending began, while its outermost end() is still to come (mac
    // DocumentHistory.endingEditBefore).
    [[nodiscard]] const std::optional<Document> *endingEditBefore() const { return depth_ == 1 && pending_ ? &pending_->document : nullptr; }
    struct Snapshot {
        std::optional<Document> document;
        std::optional<QUuid> activeLayerId;
        QUuid revision;
    };

    // An eighth of the computer's memory, 512 MB at least (mac fb8c7fb): one Blur stroke on a 20-megapixel photo keeps some
    // 80 MB, so the 256 MB every step together was once allowed held only three.
    [[nodiscard]] static qsizetype defaultByteLimit();
    explicit DocumentHistory(int entryLimit = 100, qsizetype retainedByteLimit = defaultByteLimit());
    [[nodiscard]] qsizetype byteLimit() const { return retainedByteLimit_; }

    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;
    [[nodiscard]] QString undoName() const;
    [[nodiscard]] QString redoName() const;
    [[nodiscard]] bool isModified() const;
    [[nodiscard]] int undoCount() const;
    [[nodiscard]] QUuid currentRevision() const { return revision_; }
    void markSaved();
    void markSaved(const QUuid &revision);
    void markModified();
    void reset();
    void begin(const QString &name, const std::shared_ptr<Document> &document);
    // What the edit in progress will be called: what was done last inside it, not what it began as.
    void rename(const QString &name) { if (depth_ > 0) pendingName_ = name; }
    void end(const std::shared_ptr<Document> &document);
    [[nodiscard]] std::optional<Snapshot> undo();
    [[nodiscard]] std::optional<Snapshot> redo();
    [[nodiscard]] qsizetype retainedBytes(const std::shared_ptr<Document> &current) const;

private:
    struct Entry {
        QString name;
        Snapshot before;
        Snapshot after;
    };

    static Snapshot snapshot(const std::shared_ptr<Document> &document, const QUuid &revision);
    void trim(const std::shared_ptr<Document> &current);

    QVector<Entry> past_;
    QVector<Entry> future_;
    QUuid revision_ = QUuid::createUuid();
    std::optional<QUuid> savedRevision_ = revision_;
    std::optional<Snapshot> pending_;
    QString pendingName_ = QStringLiteral("Edit");
    int depth_ = 0;
    int entryLimit_;
    qsizetype retainedByteLimit_;
};

} // namespace compositor
