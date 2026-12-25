#pragma once

#include "core/CameraRaw.h"

#include <QDialog>
#include <QCheckBox>
#include <QLabel>
#include <QSlider>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QTimer>
#include <QFutureWatcher>
#include <atomic>
#include <memory>
#include <optional>

namespace compositor {

class RawDevelopDialog final : public QDialog {
    Q_OBJECT
public:
    explicit RawDevelopDialog(QWidget *parent, const QString &filePath);
    ~RawDevelopDialog() override;

    [[nodiscard]] RawDevelopSettings settings() const { return settings_; }
    [[nodiscard]] QImage developedImage() const { return developedFullImage_; }
    [[nodiscard]] bool isPreviewRunning() const;
    [[nodiscard]] bool isImportRunning() const;
    [[nodiscard]] bool isPreviewPending() const { return previewPending_; }
    [[nodiscard]] quint64 previewRevision() const { return previewRevision_; }

    void triggerPreviewImmediate();
    void done(int r) override;
    void reject() override;

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onSliderChanged();
    void onResetClicked();
    void onImportClicked();
    void onPreviewFinished();
    void onImportFinished();

private:
    void schedulePreviewUpdate();
    void startNextPreviewJob();
    // Most files are imported as they come: the full frame at the settings first shown is developed while the person
    // looks at the preview, for Import to find ready (mac RawImporter.Queue.prepare).
    void prepareFullFrame();

    QString filePath_;
    RawDevelopSettings settings_;
    RawDevelopSettings asShotSettings_;
    QImage developedFullImage_;

    QLabel *previewLabel_ = nullptr;
    QDoubleSpinBox *exposureSpin_ = nullptr;
    QSlider *exposureSlider_ = nullptr;
    QDoubleSpinBox *tempSpin_ = nullptr;
    QSlider *tempSlider_ = nullptr;
    QDoubleSpinBox *tintSpin_ = nullptr;
    QSlider *tintSlider_ = nullptr;
    QDoubleSpinBox *noiseSpin_ = nullptr;
    QSlider *noiseSlider_ = nullptr;
    QCheckBox *lensBox_ = nullptr;
    QCheckBox *highlightBox_ = nullptr;
    QDoubleSpinBox *boostSpin_ = nullptr;
    QSlider *boostSlider_ = nullptr;
    QPushButton *resetButton_ = nullptr;
    QPushButton *importButton_ = nullptr;
    QPushButton *cancelButton_ = nullptr;

    QTimer *debounceTimer_ = nullptr;
    QFutureWatcher<QImage> *previewWatcher_ = nullptr;
    QFutureWatcher<QImage> *importWatcher_ = nullptr;

    std::shared_ptr<std::atomic<bool>> cancelToken_;
    struct Prepared { RawDevelopSettings settings; std::shared_ptr<std::atomic<bool>> cancel; QFuture<QImage> frame; };
    std::optional<Prepared> prepared_;
    quint64 previewRevision_ = 0;
    quint64 inFlightRevision_ = 0;
    bool previewPending_ = false;
    bool updating_ = false;
    bool isClosed_ = false;
};

} // namespace compositor

