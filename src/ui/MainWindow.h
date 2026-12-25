#pragma once

#include "core/CameraRaw.h"
#include "core/EditorSession.h"
#include "io/ProjectDigest.h"
#include "io/ProjectWatcher.h"
#include "io/ProjectWriter.h"

#include <QMainWindow>
#include <QPointer>
#include <QVector>
#include <QMap>
#include <QSet>
#include <QFuture>
#include <QFutureWatcher>
#include <QMessageBox>
#include <QJsonObject>

#include <memory>
#include <optional>
#include <functional>

class QDialog;
class QListView;
class QLineEdit;
class QLabel;
class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QSlider;
class QToolButton;
class QTimer;
class QCloseEvent;
class QTabBar;
class QStackedWidget;
class QSpinBox;
class QColorDialog;
class QPushButton;
class QMenu;
class QLocalServer;
class QAction;

namespace compositor {

struct CMYKProfile;
class GifTimeline;
class MovieTimeline;
class CanvasWidget;
class ColorPickerDialog;
class CanvasRulerWidget;
class CanvasRulerCornerWidget;
class Document;
class LayerListModel;
class ScrubLabel;
class SegmentedControl;
class InlineTextEditor;

void restoreLayer(Document *doc, EditorSession &session, const QUuid &target, const Layer &original);

class MainWindow final : public QMainWindow {
public:
    // Puts the window back at the size, place and maximized state it was closed in; a first launch takes most of the
    // screen. Only the real app remembers (tests and tools keep the default).
    void restoreWindowState();
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    bool openProject(const QString &path);
    // Rebuilds the menus that list filters from Settings › Filters.
    void applyFilterMenus();
    // Copies layers, with what's in their folders, into another open project or a new one, as far from the middle of its
    // canvas as they were from their own's (mac ProjectWorkspace.copyLayers).
    bool copyLayersToTab(const QVector<QUuid> &ids, int targetIndex, bool newTab,
                         const QString &historyName = QString());
    // MCP control (mac 1.9.3): the editor answers `compositor-lx --mcp` on a socket only this user can open. The real
    // app starts it; tests call mcpPerform with a request as the companion sends it ({action, arguments, input?, output?}).
    void startMcpServer();
    // Checks for an update a second after launch and then once a day, unless Settings › Updates turns it off (mac
    // Sparkle with SUEnableAutomaticChecks). `userInitiated` is Help › Check for Updates: errors and "up to date" show,
    // and a skipped version is offered again.
    void startAutomaticUpdateChecks();
    void runUpdateCheck(bool userInitiated);
    QJsonObject mcpPerform(const QJsonObject &request);
    // Settings: General (Appearance, MCP control and the AI apps to add Compositor to), Shortcuts and Updates.
    void showSettings(int page = 0);
    // `overrides` develops RAW files with the settings it makes of their as-shot ones, without the Develop dialog; what it
    // throws goes to the caller. With `error`, what couldn't be imported is said there instead of in a message.
    using RawOverrides = std::function<RawDevelopSettings(const RawDevelopSettings &asShot, bool supportsLensCorrection)>;
    bool importImageFiles(const QStringList &paths, const std::optional<QPointF> &center = std::nullopt,
                          const RawOverrides &overrides = {}, QString *error = nullptr);
    // Dropped or handed-in files: one project at most, opened first, then the images (mac ProjectController.receive).
    bool receiveFiles(const QStringList &paths);

    [[nodiscard]] EditorSession &session() { return session_; }
    [[nodiscard]] const EditorSession &session() const { return session_; }
    [[nodiscard]] std::shared_ptr<Document> document() const { return document_; }
    [[nodiscard]] LayerListModel *layerModel() const { return layerModel_; }
    [[nodiscard]] QListView *layerView() const { return layerView_; }
    [[nodiscard]] CanvasWidget *canvas() const { return canvas_; }
    [[nodiscard]] QDoubleSpinBox *transformXField() const { return xField_; }
    [[nodiscard]] InlineTextEditor *inlineTextEditor() const;
    [[nodiscard]] CanvasRulerWidget *horizontalRuler() const { return horizontalRuler_; }
    [[nodiscard]] CanvasRulerWidget *verticalRuler() const { return verticalRuler_; }
    [[nodiscard]] CanvasRulerCornerWidget *rulerCorner() const { return rulerCorner_; }
    [[nodiscard]] std::optional<LayerEffectKind> selectedEffectKind() const { return selectedEffect_ ? std::optional<LayerEffectKind>(selectedEffect_->kind) : std::nullopt; }
    [[nodiscard]] QColor foregroundColor() const { return session_.foregroundColor(); }
    [[nodiscard]] QColor backgroundColor() const { return session_.backgroundColor(); }
    [[nodiscard]] QToolButton *menuRestoreButton() const { return menuRestoreButton_; }
    [[nodiscard]] QMenu *quickFileMenu() const { return quickFileMenu_; }
    [[nodiscard]] bool isMenuBarVisible() const;
    void updateMenuRestoreButton();
    void syncDocumentViews(bool compositeChanged = true);
    // The status bar's canvas size, and the selection's size and feather.
    void updateStatusDimensions();
    // The Layers panel's right-click menu for the active layer (mac NativeLayerList.contextMenu), and the row selection a
    // right-click makes first. Both are used by the panel and by tests.
    void populateLayerContextMenu(QMenu &menu);
    // The Layers panel's search text and kind toggles applied to the list (macOS LayersHeader).
    void applyLayerFilter();
    void setLayerSearchOpen(bool open);
    void updateLayerFilterState();
    void selectRowForContextMenu(const QModelIndex &index);
    void updateRulerVisibility();
    void toggleCanvasOnly();

    [[nodiscard]] ScrubLabel *brushSizeLabel() const { return brushSizeLabel_; }
    [[nodiscard]] ScrubLabel *brushHardnessLabel() const { return brushHardnessLabel_; }
    [[nodiscard]] ScrubLabel *brushOpacityLabel() const { return brushOpacityLabel_; }
    [[nodiscard]] ScrubLabel *brushSmoothingLabel() const { return brushSmoothingLabel_; }
    [[nodiscard]] ScrubLabel *xLabel() const { return xLabel_; }
    [[nodiscard]] ScrubLabel *yLabel() const { return yLabel_; }
    [[nodiscard]] ScrubLabel *widthLabel() const { return widthLabel_; }
    [[nodiscard]] ScrubLabel *heightLabel() const { return heightLabel_; }
    [[nodiscard]] ScrubLabel *rotationLabel() const { return rotationLabel_; }
    [[nodiscard]] ScrubLabel *shapeRadiusLabel() const { return shapeRadiusLabel_; }
    [[nodiscard]] ScrubLabel *shapeLineWidthLabel() const { return shapeLineWidthLabel_; }
    [[nodiscard]] ScrubLabel *wandToleranceLabel() const { return wandToleranceLabel_; }
    [[nodiscard]] ScrubLabel *objectEdgeOffsetLabel() const { return objectEdgeOffsetLabel_; }
    [[nodiscard]] ScrubLabel *selectionAmountLabel() const { return selectionAmountLabel_; }
    [[nodiscard]] ScrubLabel *gradientOpacityLabel() const { return gradientOpacityLabel_; }
    [[nodiscard]] ScrubLabel *textSizeLabel() const { return textSizeLabel_; }
    [[nodiscard]] ScrubLabel *textTrackingLabel() const { return textTrackingLabel_; }
    [[nodiscard]] ScrubLabel *textLeadingLabel() const { return textLeadingLabel_; }
    [[nodiscard]] ScrubLabel *layerOpacityLabel() const { return layerOpacityLabel_; }

    [[nodiscard]] bool isMaskDragPending() const { return pendingMaskDrag_; }
    [[nodiscard]] QPoint maskDragStartPos() const { return maskDragStartPos_; }
    [[nodiscard]] QUuid maskDragLayerId() const { return maskDragLayerId_; }

    [[nodiscard]] QDoubleSpinBox *brushSizeField() const { return brushSizeField_; }
    [[nodiscard]] QDoubleSpinBox *brushHardnessField() const { return brushHardnessField_; }
    [[nodiscard]] QDoubleSpinBox *brushOpacityField() const { return brushOpacityField_; }
    [[nodiscard]] QDoubleSpinBox *blurRadiusField() const { return blurRadiusField_; }
    [[nodiscard]] QDoubleSpinBox *brushSmoothingField() const { return brushSmoothingField_; }
    [[nodiscard]] QDoubleSpinBox *xField() const { return xField_; }
    [[nodiscard]] QDoubleSpinBox *yField() const { return yField_; }
    [[nodiscard]] QDoubleSpinBox *widthField() const { return widthField_; }
    [[nodiscard]] QDoubleSpinBox *heightField() const { return heightField_; }
    [[nodiscard]] QDoubleSpinBox *rotationField() const { return rotationField_; }
    [[nodiscard]] QDoubleSpinBox *shapeRadiusField() const { return shapeRadiusField_; }
    [[nodiscard]] QDoubleSpinBox *shapeLineWidthField() const { return shapeLineWidthField_; }
    [[nodiscard]] QSpinBox *wandToleranceField() const { return wandToleranceField_; }
    [[nodiscard]] QSpinBox *objectEdgeOffsetField() const { return objectEdgeOffsetField_; }
    [[nodiscard]] QSpinBox *selectionAmountField() const { return selectionAmountField_; }
    [[nodiscard]] QDoubleSpinBox *gradientOpacityField() const { return gradientOpacityField_; }
    [[nodiscard]] QDoubleSpinBox *textSizeField() const { return textSizeField_; }
    [[nodiscard]] QDoubleSpinBox *textTrackingField() const { return textTrackingField_; }
    [[nodiscard]] QDoubleSpinBox *textLeadingField() const { return textLeadingField_; }
    [[nodiscard]] QSlider *opacitySlider() const { return opacitySlider_; }
    [[nodiscard]] SegmentedControl *smearMode() const { return smearMode_; }
    [[nodiscard]] QLabel *statusHint() const { return statusHint_; }
    void openColorPicker(bool background = false);
    // Swatches, the canvas's copy of the foreground and a pending gradient follow the session's palette (on a mask the
    // swatches show black and white, the brush's Paint choice).
    void refreshPaletteSwatches();
    void cycleSmearMode();
    void cycleToolMode();
    void updateSmearStatusHint();
    void updateToolHint();
    void updateBlurRadiusVisibility();

    QFuture<ProjectWriter::SaveResult> saveProjectAsync(int tabIndex = -1, bool asNew = false, const QString &explicitDestination = QString(), bool isAutosave = false);
    QFuture<ProjectWriter::SaveResult> saveRecoveryAsync(int tabIndex = -1);
    bool saveProject(bool wait = false, const QString &explicitDestination = QString());
    bool saveProjectAs(const QString &explicitDestination, bool wait = false);
    bool saveProjectAs(bool wait = false);
    void finishWriting(const QString &destination = QString());
    [[nodiscard]] bool hasInFlightSave(int tabIndex = -1) const;

    static void setMessageDialogHook(std::function<std::optional<QMessageBox::StandardButton>(const QString &title, const QString &text)> hook);

    void handleExternalChangeValidated(int tabIndex, const QUuid &capturedDocId, uint64_t requestId, const QString &path, const std::optional<ProjectDigest> &expectedDigest, const ProjectDigest &newDigest, const std::shared_ptr<Document> &loadedDoc);
    void handleExternalChange(int tabIndex, const QString &path, const ProjectDigest &newDigest);
    void handleExternalRemoval(int tabIndex, const QString &path);
    void promptExternalChange(int tabIndex, const QString &path, const ProjectDigest &newDigest);
    void activateTab(int index);
    void closeTab(int index);
    void setupWatcherForTab(int tabIndex, const QString &path);
    [[nodiscard]] ProjectWatcher *tabWatcher(int tabIndex) const;
    void noteRecentProject(const QString &path);
    [[nodiscard]] QStringList recentProjects() const;
    // File > Open Recent: the projects still on disk, newest first (mac RecentProjects).
    [[nodiscard]] QStringList existingRecentProjects() const;
    void clearRecentProjects();
    // Takes one project off the recent list (the welcome panel's ✕ beside it); the project itself is left alone.
    void removeRecentProject(const QString &path);
    // Shows or puts away the welcome panel; put away, the area stays empty until File › New Canvas or the + tab.
    void setStartPanelShown(bool shown);
    [[nodiscard]] QMenu *openRecentMenu() const { return openRecentMenu_; }
    [[nodiscard]] QString recoveryPath(int tabIndex = -1) const;
    [[nodiscard]] QString recoveryDirectory() const;
    void removeRecovery(int tabIndex = -1);
    void autosave();
    void offerRecovery();

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct McpCommand { QString title; QPointer<QAction> action; QPointer<QToolButton> button; bool enabled = false; };
    QUuid mcpTabId(int index);
    QJsonObject mcpProject(int index);
    QVector<McpCommand> mcpCommands();
    void mcpAuthorize();
    QJsonObject mcpRun(const QString &action, const QJsonObject &args, const QString &input, const QString &output);
    QPointer<QLocalServer> mcpServer_;
    bool updateCheckRunning_ = false;
    std::function<void()> updateChecked_;   // Settings › Updates, while open, shows the new Last checked
    bool mcpHandling_ = false;
    QToolButton *alignButton_ = nullptr;
    // Destructive filter previews (C1). Large layers render on a worker from a snapshot of the document and only the
    // newest result is shown; small layers render here. While the dialog is open the filter runs on a copy of the layer no
    // larger than `limit` pixels a side (mac FilterEdit.previewLimit); once it has closed, on the layer itself, the last
    // preview staying up until that's done.
public:
    static constexpr int previewLimit = 2048;
    static constexpr int lookupPreviewLimit = 8000;   // Levels and Hue/Saturation (mac LevelsEdit, HueSaturationEdit)
    static constexpr int fullSizePreview = 0;         // patterns whose spacing must match what OK makes
private:
    void previewFilter(QWidget *dialog, const QUuid &target, const Layer &original,
                       std::function<bool(EditorSession &)> apply, int limit = previewLimit);
public:
    // What such a preview filters: `original`, or its reduced copy, kept while the same layer is previewed.
    Layer previewSource(const Layer &original, int limit);
private:
    std::pair<qint64, Layer> previewCopy_;
    void startFilterPreview();
    struct FilterPreviewResult {
        Layer layer;
        std::function<bool(EditorSession &)> lastFilter;
    };
    struct FilterPreviewRequest {
        QPointer<QWidget> dialog;
        QUuid target;
        std::shared_ptr<Document> snapshot;
        std::function<bool(EditorSession &)> apply;
        quint64 generation = 0, epoch = 0;
        QSize fullSize;   // the layer's own size, when the snapshot holds a smaller copy of it
        Layer original;
    };
    static FilterPreviewResult renderFilter(const FilterPreviewRequest &request);
    QFutureWatcher<FilterPreviewResult> *filterPreviewWatcher_ = nullptr;
    std::optional<FilterPreviewRequest> filterPreviewPending_, filterPreviewRunning_;
    quint64 filterPreviewRequested_ = 0, filterPreviewApplied_ = 0, filterPreviewAppliedEpoch_ = 0;
    bool filterPreviewAppliedReduced_ = false;
    void finishInlineText();
    void createActions();
    void chooseProject();
    void newProject();
    QString nextUntitledTitle() const;
    void importImages();
    bool confirmReplacement();
    [[nodiscard]] QString newRecoveryPath() const;
    void exportPng(bool jpegDefault = false);
    void exportAsDialog(bool jpegDefault = false);
    void setupCMYK(QMenu *view);
    // A CMYK file made a new document: its profile is kept and chosen, and the proof follows it.
    void adoptCMYK(const CMYKProfile &profile);
    void resizeImageDialog();
    void resizeCanvasDialog();
    void keepZoomRecentered();
    void cropDialog();
    void trimDialog();
    void levelsDialog();
    void exposureDialog();
    void hueSaturationDialog();
    void colorRangeDialog();
    void gridSettingsDialog();
    void curvesDialog();
    void gradientMapDialog();
    void grainDialog();
    void blackWhiteDialog();
    void colorBalanceDialog();
    void addNoiseDialog();
    void previewGradient(const QPointF &start, const QPointF &end, bool radial,
                         bool foregroundTransparent, bool reversed, double opacity);
    void finishGradient(bool commit);
    void gaussianBlurDialog();
    void motionBlurDialog();
    void cameraRawDialog();
    void vignetteDialog();
    void bloomGlowDialog();
    void ditherDialog();
    void lensEffectsDialog();
    void scanlinesDialog();
    void pixelateDialog();
    void retroPrintDialog();
    void contentAwareFillDialog();
    void lensCorrectionDialog();
    // Layer › New Adjustment Layer: adds one of `kind` and opens its panel.
    void addAdjustmentLayer(const QString &kind);
    QMenu *filterMenu_ = nullptr;
    // In FilterMenuSettings' two groups and order.
    QVector<QVector<QAction *>> filterActions_;
    void progressiveBlurDialog();
    void filterLayerDialog(const QString &kind);
    // Puts a previewed layer back as it was, dropping any preview still being rendered.
    void restoreFilterLayer(const QUuid &id, const Layer &original);
    void searchCommands();
    int runPortDialog(QDialog &dialog);
    // Runs a color picker over an edit panel, floating, with a click on the canvas sampling the composited color into it
    // (mac sampleIntoColorPicker: every picker but a dialog's, which covers the canvas).
    int runSamplingPicker(ColorPickerDialog &picker);
    ScanlinesSettings scanlinesSettings_;
    std::optional<QPoint> layerPanStart_;
    int layerPanScroll_ = 0;
    std::optional<QUuid> revealedLayer_;
    void tonalContrastDialog();
    // Filter › Sharpen and Reduce Noise (mac 1.5.10, 1.6.2), as filters and as adjustment layers.
    void sharpenDialog();
    void reduceNoiseDialog();
    // Filter › Rim Light (mac b9a0ed8) and Filter › Volumetric Light (mac 1405545 …).
    void rimLightDialog();
    void volumetricLightDialog();
    // Opens the panel that edits an adjustment layer of `kind` (Layer › Edit Adjustment, a double-click, a new layer).
    void editAdjustmentLayer(const QString &kind);
    void removeBackgroundDialog();
    void keyboardShortcutsDialog();
    void selectSubjectAction();
    void selectObjectRequested(const QPoint &point, int mode, int edgeOffset, bool smoothEdges, bool sampleAllLayers);
    void layerEffectsDialog(const std::optional<QUuid> &layerId = std::nullopt,
                            std::optional<LayerEffectKind> initialKind = std::nullopt, bool adding = false);
    void beginPersistentTransform(const QString &name);
    void finishPersistentTransform(bool apply);
    void updateTransformButtons();
    void copyPixels(bool merged = false);
    void cutPixels();
    void pastePixels();
    void layerViaCopy();
    void copyWholeLayers();
    bool pasteWholeLayers();
    void deleteLayersWithMaskChoice();
    // The Layers panel's Export Layer as PNG… / Export Layers as PNGs… (mac 0673a4a): each selected layer on its own,
    // trimmed to its pixels and named after it; one to a file, several to a folder. `destination` skips the panel (tests).
    void exportLayersAsPng(const QString &destination = {});
    void showAbout();
    void showAboutQt();
    void checkForUpdates();
    void refreshTitle();
    void updateInspector();
    void updateCommandStates();
    void selectLayer(const QModelIndex &index);
    void stashCurrentTab();
    void finishPendingCanvasEdits();
    void installTabCloseButton(int index);
    void installInNewTab(EditorSession session, const QString &title);

    GifTimeline *gifTimeline_ = nullptr;

    MovieTimeline *movieTimeline_ = nullptr;
    CanvasWidget *canvas_ = nullptr;
    CanvasRulerCornerWidget *rulerCorner_ = nullptr;
    CanvasRulerWidget *horizontalRuler_ = nullptr;
    CanvasRulerWidget *verticalRuler_ = nullptr;
    QAction *actionShowRulers_ = nullptr;
    QAction *actionShowGuides_ = nullptr;
    QAction *actionShowGrid_ = nullptr;
    QAction *actionSnap_ = nullptr;
    QAction *actionSnapToGuides_ = nullptr;
    QAction *actionSnapToGrid_ = nullptr;
    QAction *actionSnapToLayers_ = nullptr;
    QAction *actionSnapToDocumentBounds_ = nullptr;
    QAction *actionLockGuides_ = nullptr;
    QAction *actionClearGuides_ = nullptr;
    QStackedWidget *canvasStack_ = nullptr;
    QDoubleSpinBox *newCanvasWidth_ = nullptr;
    QDoubleSpinBox *newCanvasHeight_ = nullptr;
    LayerListModel *layerModel_ = nullptr;
    QListView *layerView_ = nullptr;
    QLabel *tabTitle_ = nullptr;
    QTabBar *tabs_ = nullptr;
    QToolButton *layerMenuButton_ = nullptr;
    QAction *actionFullscreen_ = nullptr;
    bool canvasOnly_ = false;
    Qt::WindowStates stateBeforeCanvasOnly_;
    QDoubleSpinBox *zoomField_ = nullptr;
    QLabel *layerCount_ = nullptr;
    QWidget *layersTitle_ = nullptr;
    QLineEdit *layerSearch_ = nullptr;
    QToolButton *layerSearchButton_ = nullptr;
    QToolButton *layerFilterButton_ = nullptr;
    QWidget *layerNoMatch_ = nullptr;
    QSet<QString> layerFilterTypes_;
    QLabel *statusDimensions_ = nullptr;
    QLabel *statusHint_ = nullptr;
    QLabel *foregroundSwatch_ = nullptr;
    QLabel *backgroundSwatch_ = nullptr;
    QComboBox *blendMode_ = nullptr;
    SegmentedControl *sampling_ = nullptr;
    SegmentedControl *smearMode_ = nullptr;
    QCheckBox *showTransformControls_ = nullptr;
    bool autoSelectFlipped_ = false;
    bool ratioLockFlipped_ = false;
    void syncHeldModifiers();
    void updateTabOverflow();
    QHash<QString, QPointer<QAction>> commandActions_;   // named actions, built at the end of the constructor
    QToolButton *tabOverflow_ = nullptr;
    QSlider *opacitySlider_ = nullptr;
    QSpinBox *layerOpacityField_ = nullptr;
    QUuid opacityFieldLayer_;   // the layer the field's value was shown or typed for
    ScrubLabel *xLabel_ = nullptr;
    ScrubLabel *yLabel_ = nullptr;
    ScrubLabel *widthLabel_ = nullptr;
    ScrubLabel *heightLabel_ = nullptr;
    ScrubLabel *rotationLabel_ = nullptr;
    ScrubLabel *brushSizeLabel_ = nullptr;
    ScrubLabel *brushHardnessLabel_ = nullptr;
    ScrubLabel *brushOpacityLabel_ = nullptr;
    ScrubLabel *blurRadiusLabel_ = nullptr;
    ScrubLabel *brushSmoothingLabel_ = nullptr;
    ScrubLabel *shapeRadiusLabel_ = nullptr;
    ScrubLabel *shapeLineWidthLabel_ = nullptr;
    ScrubLabel *wandToleranceLabel_ = nullptr;
    ScrubLabel *objectEdgeOffsetLabel_ = nullptr;
    ScrubLabel *selectionAmountLabel_ = nullptr;
    ScrubLabel *gradientOpacityLabel_ = nullptr;
    ScrubLabel *textSizeLabel_ = nullptr;
    ScrubLabel *textTrackingLabel_ = nullptr;
    ScrubLabel *textLeadingLabel_ = nullptr;
    ScrubLabel *layerOpacityLabel_ = nullptr;
    // What the transform fields showed when last filled, or last applied: X, Y, width, height, rotation. Only a field that
    // says something else is applied, so passing through one doesn't round the layer to what it shows.
    [[nodiscard]] std::array<double, 5> transformFieldValues() const;
    std::array<double, 5> shownTransformFields_{};
    double shownScale_ = 100;
    QDoubleSpinBox *xField_ = nullptr;
    QDoubleSpinBox *yField_ = nullptr;
    QDoubleSpinBox *widthField_ = nullptr;
    QDoubleSpinBox *heightField_ = nullptr;
    QDoubleSpinBox *scaleField_ = nullptr;
    QDoubleSpinBox *rotationField_ = nullptr;
    QDoubleSpinBox *brushSizeField_ = nullptr;
    QDoubleSpinBox *brushHardnessField_ = nullptr;
    QDoubleSpinBox *brushOpacityField_ = nullptr;
    QDoubleSpinBox *blurRadiusField_ = nullptr;
    QDoubleSpinBox *brushSmoothingField_ = nullptr;
    QDoubleSpinBox *shapeRadiusField_ = nullptr;
    QDoubleSpinBox *shapeLineWidthField_ = nullptr;
    // The Shape bar's Fill and Stroke swatches and the inside stroke's width (mac 3adce92).
    QToolButton *shapeFillSwatch_ = nullptr, *shapeStrokeSwatch_ = nullptr;
    QLabel *textColorLabel_ = nullptr;
    QToolButton *textColorSwatch_ = nullptr;
    QPushButton *textEditButton_ = nullptr, *textCancelButton_ = nullptr, *textDoneButton_ = nullptr;
    QLabel *shapeFillLabel_ = nullptr, *shapeStrokeLabel_ = nullptr;
    QDoubleSpinBox *shapeStrokeWidthField_ = nullptr;
    ScrubLabel *shapeStrokeWidthLabel_ = nullptr;
    // Shows the selected shape's (or line's) values on the Shape bar, or the next shape's, and which controls apply.
    void updateShapeBar();
    // The Type bar's color swatch and its Edit Text / Cancel / Done buttons (mac TypeControls).
    void updateTypeBar();
    // A swatch's color picker: the selected shape follows it while open, one edit on OK, nothing on Cancel.
    void pickShapeColor(bool fill);
    // The layer the Shape tool last took its kind from, so it adopts a selected shape's kind only as the selection moves.
    std::optional<QUuid> shapeKindAdoptedFor_;
    QToolButton *filterLayerMenuButton_ = nullptr;
    // Alt was held as the left button went down on the Layers panel: a drag from that press is a copy.
    bool layerDragAltAtPress_ = false;
    QSpinBox *wandToleranceField_ = nullptr;
    QSpinBox *objectEdgeOffsetField_ = nullptr;
    QSpinBox *selectionAmountField_ = nullptr;
    QDoubleSpinBox *gradientOpacityField_ = nullptr;
    QDoubleSpinBox *textSizeField_ = nullptr;
    QDoubleSpinBox *textTrackingField_ = nullptr;
    QDoubleSpinBox *textLeadingField_ = nullptr;
    QPushButton *transformApply_ = nullptr;
    QPushButton *transformCancel_ = nullptr;
    std::shared_ptr<Document> document_;
    QPointer<InlineTextEditor> inlineTextEditor_;
    EditorSession session_;
    double brushDiameter_ = 40;
    // Each of the Brush's tips keeps its own size: a broad airbrush and a fine pen aren't the same brush resized (mac
    // EditorSession.brushKindSizes).
    QHash<int, double> brushKindSizes_{{1, 6.0}, {2, 4.0}};
    double brushHardness_ = 1;
    double brushOpacity_ = 1;
    double blurRadius_ = 5;
    double brushSmoothing_ = 0;
    int pendingOpacityDigit_ = -1;
    qint64 pendingOpacityAt_ = 0;
    QImage clipboardImage_;
    QPoint clipboardOrigin_;
    QTimer *autosaveTimer_ = nullptr;
    QVector<EditorSession> workspaceTabs_;
    QVector<QString> tabRecoveryPaths_;
    int currentTab_ = 0;
    bool suggestClipboardOnEmpty_ = false;
    std::function<void(const QPoint &)> colorSampleOverride_;
    QPointer<ColorPickerDialog> colorPicker_;
    std::optional<QPoint> colorPickerPosition_;
    int colorPickerPreviousTool_ = -1;
    bool colorPickerBackground_ = false;
    std::optional<Document> transformOriginalDocument_;
    bool canvasPendingTransform_ = false;
    QPushButton *warpButton_ = nullptr;
    // Swaps the Move bar's controls for Warp's while a mesh is being shaped.
    std::function<void()> updateMoveBar_;
    std::optional<Layer> gradientOriginal_;
    std::optional<QUuid> gradientTarget_;
    bool gradientMaskTarget_ = false;
    bool visibilitySwipeActive_ = false;
    bool visibilitySwipeValue_ = false;
    QSet<QUuid> visibilitySwipeVisited_;
    bool pendingMaskDrag_ = false;
    QPoint maskDragStartPos_;
    QUuid maskDragLayerId_;

    struct EffectSelection {
        QUuid layerId;
        LayerEffectKind kind;
        bool operator==(const EffectSelection &other) const {
            return layerId == other.layerId && kind == other.kind;
        }
    };
    std::optional<EffectSelection> selectedEffect_;
    quint64 currentSelectionRequestId_ = 0;
    std::shared_ptr<std::atomic<bool>> currentSelectionCancelToken_;
    void cancelActiveSelectionTask();
    QToolButton *menuRestoreButton_ = nullptr;
    QMenu *quickFileMenu_ = nullptr;
    QMenu *openRecentMenu_ = nullptr;
    void rebuildOpenRecentMenu();

    QVector<QPointer<ProjectWatcher>> tabWatchers_;
    QVector<std::optional<ProjectDigest>> tabDigests_;
    QVector<bool> tabPendingExternalChange_;
    QVector<std::optional<ProjectDigest>> tabPendingExternalDigest_;
    QVector<std::shared_ptr<Document>> tabPendingExternalDoc_;
    struct InFlightSave {
        int tabIndex = -1;
        QFuture<ProjectWriter::SaveResult> future;
        QPointer<QFutureWatcher<ProjectWriter::SaveResult>> watcher;
        std::function<void(const ProjectWriter::SaveResult &)> completion;
        bool completed = false;
    };
    QMap<QString, InFlightSave> inFlightSaves_;
    void onSaveCompleted(int capturedTabIndex, const QUuid &capturedDocId, const QString &capturedOriginalPath, const QString &capturedDestination, const QUuid &capturedRevision, bool isSaveAs, const ProjectWriter::SaveResult &result, bool isAutosave = false);
};

} // namespace compositor
