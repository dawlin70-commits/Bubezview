/**
 * @file folder_studio_widget.h
 * @brief Embedded Folder Studio UI widget implemented inside bubez_folder.so.
 *
 * Provides four universal, multi-format folder workflows:
 * - Duplicates: exact SHA-256 + document SimHash + audio/video + similar images + archive-vs-folder
 * - Recovery: PhotoRec / TestDisk magic-byte format detection, corruption check, junk filter & smart naming
 * - Tree Organizer: smart folder reorganization & flattening with Dry-Run preview & Undo rollback
 * - Batch Tools: token-based smart batch rename + empty-dir / broken-symlink / temp-junk cleaner
 */

#pragma once

#include "core/interfaces/i_folder_studio_plugin.h"
#include "folder_studio_engine.h"

#include <QStackedWidget>
#include <QHBoxLayout>
#include <QTabWidget>
#include <QTableWidget>
#include <QScrollArea>
#include <QCheckBox>
#include <QSpinBox>
#include <QSlider>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QProgressBar>
#include <QLabel>
#include <QFrame>
#include <QHash>
#include <QMultiHash>
#include <QPixmap>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <cstdint>
#include <memory>

class StudioFileCard;
class StudioFlowLayout;
class StudioDuplicatesGallery;
class FolderOrganizeWizard;

/**
 * @class FolderStudioWidget
 * @brief Multi-format Folder Studio workspace hosted inside FolderViewer Edit Mode.
 */
class FolderStudioWidget : public IFolderStudioWidget {
    Q_OBJECT

public:
    /**
     * @brief Constructs the Folder Studio UI for a given root directory.
     * @param folderPath Initial directory path.
     * @param parent Optional parent widget.
     */
    explicit FolderStudioWidget(const QString &folderPath, QWidget *parent = nullptr);
    ~FolderStudioWidget() override;

    /** @copydoc IFolderStudioWidget::setTargetFolder */
    void setTargetFolder(const QString &folderPath) override;

    /** @copydoc IFolderStudioWidget::setActiveTool */
    void setActiveTool(FolderStudioTool tool) override;

    /** @copydoc IFolderStudioWidget::updateTheme */
    void updateTheme() override;

    /** @copydoc IFolderStudioWidget::cancelActiveOperations */
    void cancelActiveOperations() override;

    /** @copydoc IFolderStudioWidget::setOnFolderModified */
    void setOnFolderModified(std::function<void()> cb) override;

    /** @copydoc IFolderStudioWidget::setOnPreviewFileRequested */
    void setOnPreviewFileRequested(std::function<void(const QString &, const QStringList &)> cb) override;

    /** @copydoc IFolderStudioWidget::notifyFileRemoved */
    void notifyFileRemoved(const QString &filePath) override;

    /** @copydoc IFolderStudioWidget::setOnOpenFolderRequested */
    void setOnOpenFolderRequested(std::function<void(const QString &)> cb) override;

private:
    void setupUi();
    QWidget *buildDuplicatesPage();
    QWidget *buildRecoveryPage();
    QWidget *buildOrganizerPage();
    QWidget *buildBatchPage();

    // Async workflow triggers
    void startDuplicatesScan();
    void populateDuplicatesGallery(const QList<DuplicateGroup> &groups);
    void clearDuplicatesGallery();
    void trashCheckedDuplicates();

    void startRecoveryScan();
    void populateRecoveryGallery(const QList<RecoveryItem> &items);
    void appendNextRecoveryBatch();
    void clearRecoveryGallery();
    void applyRecoveryRenames();
    void trashRecoveryJunkAndCorrupt();

    // Visual thumbnail card pipeline
    void requestThumbnailsForPaths(const QStringList &paths);
    void applyThumbnailToCards(const QString &filePath, const QPixmap &pixmap);

    void scheduleBatchRenamePreview();
    void startBatchRenamePreview();
    void populateBatchRenameTable(const QList<MovePlanItem> &plan);
    void applyBatchRenamePlan();
    void updateRenameModeUi();
    void updateRenameTokenChips();
    void setAllRenameRowsChecked(bool checked);

    void startCleanupScan();
    void populateCleanupTable(const QList<CleanupItem> &items);
    void trashCheckedCleanupItems();

    void triggerUndoLastOperation();
    void refreshUndoButtons();
    void invalidateOtherTabsAfterMutation(FolderStudioTool sourceTool);
    void updateRecoveryActionButtons();
    void updateRenameApplyButtonState();
    void updateCleanupTrashButtonState();
    void setBusy(bool busy, const QString &statusText = QString());
    QString relativeDisplayPath(const QString &fullPath) const;

    QString m_currentFolder;
    FolderStudioTool m_activeTool = FolderStudioTool::TreeOrganizer;
    std::shared_ptr<std::atomic<bool>> m_aliveFlag;
    std::shared_ptr<std::atomic<bool>> m_cancelFlag;
    std::shared_ptr<std::atomic<bool>> m_renameCancelFlag;
    std::shared_ptr<std::atomic<uint64_t>> m_thumbGeneration;
    bool m_isBusy = false;
    bool m_renamePreviewRunning = false;
    bool m_previewLaunchInProgress = false;
    bool m_previewSessionActive = false;
    bool m_needsWizardResetOnReenter = false;
    bool m_organizeThumbsDirty = false;

    std::function<void()> m_onFolderModified;
    std::function<void(const QString &, const QStringList &)> m_onPreviewFileRequested;
    std::function<void(const QString &)> m_onOpenFolderRequested;

    // Shared thumbnail cache & active visual card registry
    QHash<QString, QPixmap> m_thumbCache;
    QMultiHash<QString, QPointer<StudioFileCard>> m_activeCards;

    // Shared top status / progress banner
    QFrame *m_statusBanner = nullptr;
    QLabel *m_lblFolderContext = nullptr;
    QLabel *m_lblStatus = nullptr;
    QProgressBar *m_progressBar = nullptr;
    QPushButton *m_btnCancelScan = nullptr;

    QStackedWidget *m_stack = nullptr;
    QFrame *m_restrictedCard = nullptr;
    QLabel *m_lblRestrictedReason = nullptr;

    // Page 0: Duplicates (Shared grouped visual thumbnail gallery)
    QCheckBox *m_chkDupExact = nullptr;
    QCheckBox *m_chkDupDocs = nullptr;
    QCheckBox *m_chkDupMedia = nullptr;
    QCheckBox *m_chkDupImages = nullptr;
    QCheckBox *m_chkDupArchive = nullptr;
    QCheckBox *m_chkDupRecursive = nullptr;
    QSlider *m_sliderImgSim = nullptr;
    QLabel *m_lblImgSimVal = nullptr;
    QPushButton *m_btnDupScan = nullptr;
    QPushButton *m_btnDupSelectRec = nullptr;
    QPushButton *m_btnDupTrash = nullptr;
    StudioDuplicatesGallery *m_dupGallery = nullptr;

    // Page 1: Folder Integrity Verification (actionable user files only)
    QCheckBox *m_chkRecRecursive = nullptr;
    QPushButton *m_btnRecScan = nullptr;
    QPushButton *m_btnRecFix = nullptr;
    QPushButton *m_btnRecTrash = nullptr;
    QPushButton *m_btnRecUndo = nullptr;
    QScrollArea *m_recScrollArea = nullptr;
    QWidget *m_recContainer = nullptr;
    StudioFlowLayout *m_recFlowLayout = nullptr;
    QLabel *m_lblRecEmpty = nullptr;
    QList<RecoveryItem> m_recoveryItems;
    QList<RecoveryItem> m_recActionableItems;
    QSet<QString> m_recCheckedPaths;
    QVector<QPointer<StudioFileCard>> m_recCards;
    int m_recRenderedCount = 0;
    QPushButton *m_btnRecLoadMore = nullptr;
    int m_lastAppliedThemePreset = -1;

    // Page 2: Guided Tree Organizer Wizard
    FolderOrganizeWizard *m_organizeWizard = nullptr;

    // Page 3: Batch Tools (Smart Batch Rename)
    QTabWidget *m_batchTabs = nullptr;
    QComboBox *m_comboRenameCategory = nullptr;
    QComboBox *m_comboRenameMode = nullptr;
    QCheckBox *m_chkRenameRecursive = nullptr;
    QStackedWidget *m_renameModeStack = nullptr;

    // Mode 0: Name + Number / Date
    QLineEdit *m_editRenameBaseName = nullptr;
    QComboBox *m_comboRenameSep = nullptr;
    QComboBox *m_comboRenameNumber = nullptr;
    QComboBox *m_comboRenameDatePos = nullptr;
    QComboBox *m_comboRenameDateSrc = nullptr;

    // Mode 1: Add Date
    QComboBox *m_comboAddDatePos = nullptr;
    QComboBox *m_comboAddDateSep = nullptr;
    QComboBox *m_comboAddDateSrc = nullptr;

    // Mode 2: Find & Replace
    QLineEdit *m_editRenameFind = nullptr;
    QLineEdit *m_editRenameReplace = nullptr;
    QCheckBox *m_chkRenameRegex = nullptr;

    // Mode 3: Format Case
    QComboBox *m_comboRenameCase = nullptr;

    // Mode 4: Custom Pattern
    QLineEdit *m_editRenamePattern = nullptr;
    QHBoxLayout *m_renameChipRow = nullptr;
    QWidget *m_renameChipContainer = nullptr;

    QPushButton *m_btnRenameSelectAll = nullptr;
    QPushButton *m_btnRenameDeselectAll = nullptr;
    QPushButton *m_btnRenameApply = nullptr;
    QPushButton *m_btnRenameUndo = nullptr;
    QTableWidget *m_tableRename = nullptr;
    QTimer *m_renameDebounceTimer = nullptr;
    QList<MovePlanItem> m_renamePlan;

    QCheckBox *m_chkCleanRecursive = nullptr;
    QPushButton *m_btnCleanScan = nullptr;
    QPushButton *m_btnCleanTrash = nullptr;
    QTableWidget *m_tableCleanup = nullptr;
    QList<CleanupItem> m_cleanupItems;
};
