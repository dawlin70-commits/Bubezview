/**
 * @file folder_studio_widget.cpp
 * @brief Implementation of FolderStudioWidget: multi-format Duplicates, PhotoRec/TestDisk Recovery,
 *        Smart Tree Organizer, and Batch Rename / Cleanup tools with async scanning and Undo rollback.
 */

#include "folder_studio_widget.h"
#include "folder_organize_wizard.h"
#include "studio_duplicates_gallery.h"
#include "frameless_dialog.h"
#include "theme_manager.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLayout>
#include <QHeaderView>
#include <QListView>
#include <QFileDialog>
#include <QScrollBar>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QCoreApplication>
#include <QThreadPool>
#include <QPointer>
#include <QMetaObject>
#include <QRegularExpression>
#include <QFont>
#include <QFontMetrics>
#include <QImageReader>
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QDesktopServices>
#include <QUrl>
#include <QGuiApplication>
#include <QClipboard>
#include <QStyle>
#include <QSet>
#include <QMutex>
#include <QMutexLocker>

#ifdef HAVE_POPPLER_QT6
#include <poppler/qt6/poppler-qt6.h>
#endif

// StudioFlowLayout, StudioFileCard, and renderStudioThumbnail are provided by studio_duplicates_gallery.h

FolderStudioWidget::FolderStudioWidget(const QString &folderPath, QWidget *parent)
    : IFolderStudioWidget(parent)
    , m_aliveFlag(std::make_shared<std::atomic<bool>>(true))
    , m_cancelFlag(std::make_shared<std::atomic<bool>>(false))
    , m_renameCancelFlag(std::make_shared<std::atomic<bool>>(false))
    , m_thumbGeneration(std::make_shared<std::atomic<uint64_t>>(0))
{
    setObjectName(QStringLiteral("FolderStudioWidget"));
    setupUi();
    setTargetFolder(folderPath);
    updateTheme();
}

FolderStudioWidget::~FolderStudioWidget()
{
    // Mark widget destroyed and cancel all child workers before draining the thread pool
    // so no background lambda remains executing inside bubez_folder.so during dlclose().
    if (m_aliveFlag) {
        m_aliveFlag->store(false, std::memory_order_release);
    }
    cancelActiveOperations();
    QThreadPool::globalInstance()->waitForDone(5000);
}

void FolderStudioWidget::setTargetFolder(const QString &folderPath)
{
    QString canonical = QDir(folderPath).canonicalPath();
    if (canonical.isEmpty()) {
        canonical = folderPath;
    }

    // Preserve active scan results when returning from file preview to the exact same folder,
    // but reset/rescan the guided wizard if Edit Mode was previously exited or its inventory is empty.
    const bool sameFolder = (!m_currentFolder.isEmpty() && canonical == m_currentFolder);
    if (sameFolder) {
        if (m_lblFolderContext) {
            const QString name = QFileInfo(m_currentFolder).fileName();
            m_lblFolderContext->setText(tr("Folder: %1").arg(name.isEmpty() ? m_currentFolder : name));
            m_lblFolderContext->setToolTip(m_currentFolder);
        }
        QString restrictedReason;
        if (!FolderStudioEngine::isAllowedStudioFolder(m_currentFolder, &restrictedReason)) {
            if (m_lblRestrictedReason) m_lblRestrictedReason->setText(restrictedReason);
            if (m_restrictedCard) m_restrictedCard->setVisible(true);
            if (m_stack) m_stack->setVisible(false);
            if (m_lblStatus) m_lblStatus->setText(tr("Protected folder — read-only"));
            m_needsWizardResetOnReenter = false;
            m_previewSessionActive = false;
            return;
        }
        if (m_organizeWizard && (m_needsWizardResetOnReenter || m_organizeWizard->needsInventoryRefresh(m_currentFolder))) {
            m_organizeWizard->setTargetFolder(m_currentFolder);
            m_organizeThumbsDirty = false;
        } else if (m_organizeWizard && m_previewSessionActive) {
            if (m_activeTool == FolderStudioTool::TreeOrganizer) {
                m_organizeWizard->invalidateThumbnailCacheAndReload();
                m_organizeThumbsDirty = false;
            } else {
                // Defer Organize thumbnail reload until the user actually switches back to Organize
                m_organizeThumbsDirty = true;
            }
        }
        m_needsWizardResetOnReenter = false;
        m_previewSessionActive = false;
        refreshUndoButtons();
        return;
    }

    m_needsWizardResetOnReenter = false;
    m_previewLaunchInProgress = false;
    m_previewSessionActive = false;
    m_organizeThumbsDirty = false;
    cancelActiveOperations();
    m_needsWizardResetOnReenter = false;
    m_currentFolder = canonical;
    m_thumbCache.clear();
    m_activeCards.clear();
    if (m_thumbGeneration) {
        m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    }

    if (m_lblFolderContext) {
        const QString name = QFileInfo(m_currentFolder).fileName();
        m_lblFolderContext->setText(tr("Folder: %1").arg(name.isEmpty() ? m_currentFolder : name));
        m_lblFolderContext->setToolTip(m_currentFolder);
    }

    QString restrictedReason;
    if (!FolderStudioEngine::isAllowedStudioFolder(m_currentFolder, &restrictedReason)) {
        if (m_lblRestrictedReason) m_lblRestrictedReason->setText(restrictedReason);
        if (m_restrictedCard) m_restrictedCard->setVisible(true);
        if (m_stack) m_stack->setVisible(false);
        if (m_statusBanner) m_statusBanner->setVisible(true);
        if (m_lblStatus) m_lblStatus->setText(tr("Protected folder — read-only"));
        return;
    }

    if (m_restrictedCard) m_restrictedCard->setVisible(false);
    if (m_stack) m_stack->setVisible(true);
    if (m_statusBanner) {
        m_statusBanner->setVisible(m_activeTool != FolderStudioTool::TreeOrganizer);
    }

    if (m_organizeWizard) {
        m_organizeWizard->setTargetFolder(m_currentFolder);
    }

    // Reset stale results from any previously visited folder
    if (m_dupGallery) {
        m_dupGallery->setBaseFolder(m_currentFolder);
        m_dupGallery->clearThumbCache();
    }
    clearDuplicatesGallery();
    clearRecoveryGallery();
    if (m_tableRename) m_tableRename->setRowCount(0);
    if (m_tableCleanup) m_tableCleanup->setRowCount(0);
    m_recoveryItems.clear();
    m_recActionableItems.clear();
    m_renamePlan.clear();
    m_cleanupItems.clear();

    if (m_btnDupSelectRec) m_btnDupSelectRec->setEnabled(false);
    if (m_btnDupTrash) {
        m_btnDupTrash->setEnabled(false);
        m_btnDupTrash->setText(tr("Trash Checked Duplicates"));
    }
    if (m_btnRecFix) m_btnRecFix->setEnabled(false);
    if (m_btnRecTrash) m_btnRecTrash->setEnabled(false);
    if (m_btnRenameApply) {
        m_btnRenameApply->setEnabled(false);
        m_btnRenameApply->setText(tr("Apply Rename"));
    }
    if (m_btnRenameSelectAll) m_btnRenameSelectAll->setEnabled(false);
    if (m_btnRenameDeselectAll) m_btnRenameDeselectAll->setEnabled(false);
    if (m_btnCleanTrash) m_btnCleanTrash->setEnabled(false);

    if (m_lblStatus) {
        m_lblStatus->setText(tr("Ready"));
    }
    if (m_activeTool == FolderStudioTool::BatchTools) {
        scheduleBatchRenamePreview();
    }
    refreshUndoButtons();
}

void FolderStudioWidget::setActiveTool(FolderStudioTool tool)
{
    m_activeTool = tool;
    if (tool != FolderStudioTool::BatchTools && m_renameDebounceTimer) {
        m_renameDebounceTimer->stop();
    }
    const bool isRestricted = (m_restrictedCard && m_restrictedCard->isVisible());
    if (m_statusBanner) {
        // Organize provides its own unified single top bar; keep the shared banner for the other tabs or protected folders.
        m_statusBanner->setVisible(tool != FolderStudioTool::TreeOrganizer || isRestricted);
    }
    // Clear stale tab-specific status messages when switching tabs while idle,
    // without overwriting the read-only banner on protected system folders.
    if (m_lblStatus && !m_isBusy && !isRestricted) {
        m_lblStatus->setText(tr("Ready"));
    }
    if (m_stack) {
        const int idx = qBound(0, static_cast<int>(tool), m_stack->count() - 1);
        m_stack->setCurrentIndex(idx);
    }
    if (tool == FolderStudioTool::TreeOrganizer && m_organizeWizard && !isRestricted) {
        if (m_needsWizardResetOnReenter) {
            m_needsWizardResetOnReenter = false;
            m_organizeThumbsDirty = false;
            m_organizeWizard->setTargetFolder(m_currentFolder);
        } else if (m_organizeThumbsDirty) {
            m_organizeThumbsDirty = false;
            m_organizeWizard->invalidateThumbnailCacheAndReload();
        }
    }
    if (tool == FolderStudioTool::BatchTools && m_renamePlan.isEmpty() && !m_currentFolder.isEmpty() &&
        FolderStudioEngine::isAllowedStudioFolder(m_currentFolder)) {
        scheduleBatchRenamePreview();
    }
    refreshUndoButtons();
}

void FolderStudioWidget::cancelActiveOperations()
{
    if (m_cancelFlag) {
        m_cancelFlag->store(true, std::memory_order_relaxed);
    }
    // Replace cancellation tokens so queued callbacks from superseded workers are ignored immediately
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    if (m_renameCancelFlag) {
        m_renameCancelFlag->store(true, std::memory_order_relaxed);
    }
    m_renameCancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_renamePreviewRunning = false;
    // Also cancel any in-flight background thumbnail rendering so exiting Edit Mode
    // or clicking Cancel stops flooding the GUI event loop immediately.
    if (m_thumbGeneration) {
        m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    }
    if (m_dupGallery) {
        m_dupGallery->cancelThumbnailLoads();
    }
    if (m_renameDebounceTimer) {
        m_renameDebounceTimer->stop();
    }
    if (m_organizeWizard) {
        m_organizeWizard->cancelOperations();
    }
    if (!m_previewLaunchInProgress && !m_previewSessionActive) {
        m_needsWizardResetOnReenter = true;
    }
    if (m_isBusy) {
        setBusy(false, tr("Cancelled"));
    } else if (m_progressBar) {
        m_progressBar->setVisible(false);
    }
}

void FolderStudioWidget::setOnFolderModified(std::function<void()> cb)
{
    m_onFolderModified = std::move(cb);
    if (m_organizeWizard) m_organizeWizard->setOnFolderModified(m_onFolderModified);
}

void FolderStudioWidget::setOnPreviewFileRequested(std::function<void(const QString &, const QStringList &)> cb)
{
    if (cb) {
        m_onPreviewFileRequested = [this, rawCb = std::move(cb)](const QString &path, const QStringList &ctx) {
            m_previewLaunchInProgress = true;
            m_previewSessionActive = true;
            rawCb(path, ctx);
            m_previewLaunchInProgress = false;
        };
    } else {
        m_onPreviewFileRequested = nullptr;
    }
    if (m_organizeWizard) m_organizeWizard->setOnPreviewFileRequested(m_onPreviewFileRequested);
}

void FolderStudioWidget::setOnOpenFolderRequested(std::function<void(const QString &)> cb)
{
    m_onOpenFolderRequested = std::move(cb);
    if (m_organizeWizard) m_organizeWizard->setOnOpenFolderRequested(m_onOpenFolderRequested);
}

void FolderStudioWidget::notifyFileRemoved(const QString &filePath)
{
    const QString targetAbs = QFileInfo(filePath).absoluteFilePath();
    if (targetAbs.isEmpty()) return;

    m_thumbCache.remove(filePath);
    m_thumbCache.remove(targetAbs);

    // 1. Prune from shared Duplicates gallery & Organize Wizard
    if (m_organizeWizard) {
        m_organizeWizard->notifyFileRemoved(targetAbs);
    }
    if (m_dupGallery && m_dupGallery->removeFilePath(targetAbs)) {
        if (m_lblStatus) {
            const int rem = m_dupGallery->groupCount();
            m_lblStatus->setText(rem == 0
                ? tr("All duplicate groups resolved.")
                : tr("Updated: %1 duplicate/equivalent group(s) remaining.").arg(rem));
        }
    }

    // 2. Prune from cached Recovery items
    bool recChanged = false;
    for (int i = m_recoveryItems.size() - 1; i >= 0; --i) {
        if (QFileInfo(m_recoveryItems.at(i).path).absoluteFilePath() == targetAbs) {
            m_recoveryItems.removeAt(i);
            recChanged = true;
        }
    }
    if (recChanged) {
        const QSet<QString> prevChecked = m_recCheckedPaths;
        populateRecoveryGallery(m_recoveryItems);
        QSet<QString> restoredChecked;
        for (const RecoveryItem &r : m_recActionableItems) {
            if (prevChecked.contains(r.path)) restoredChecked.insert(r.path);
        }
        m_recCheckedPaths = restoredChecked;
        for (const QPointer<StudioFileCard> &card : m_recCards) {
            if (card) card->setCheckedSilent(m_recCheckedPaths.contains(card->filePath()));
        }
        updateRecoveryActionButtons();
    }

    // 3. Prune from live Batch Rename preview plan & table
    const QString cleanTarget = QDir::cleanPath(targetAbs);
    bool renameChanged = false;
    for (int i = m_renamePlan.size() - 1; i >= 0; --i) {
        if (QDir::cleanPath(m_renamePlan.at(i).sourcePath) == cleanTarget) {
            m_renamePlan.removeAt(i);
            if (m_tableRename && i < m_tableRename->rowCount()) {
                m_tableRename->removeRow(i);
            }
            renameChanged = true;
        }
    }
    if (renameChanged) {
        updateRenameApplyButtonState();
    }

    // 4. Prune from Cleanup items & table
    bool cleanChanged = false;
    for (int i = m_cleanupItems.size() - 1; i >= 0; --i) {
        if (QDir::cleanPath(m_cleanupItems.at(i).path) == cleanTarget) {
            m_cleanupItems.removeAt(i);
            if (m_tableCleanup && i < m_tableCleanup->rowCount()) {
                m_tableCleanup->removeRow(i);
            }
            cleanChanged = true;
        }
    }
    if (cleanChanged) {
        updateCleanupTrashButtonState();
    }
}

void FolderStudioWidget::setupUi()
{
    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(12, 6, 12, 10);
    rootLay->setSpacing(6);

    // Top shared status, summary & async progress strip (unified across all 4 tabs,
    // styled with the clean Organize header format and fonts)
    m_statusBanner = new QFrame(this);
    m_statusBanner->setObjectName(QStringLiteral("StudioStatusBanner"));
    m_statusBanner->setFixedHeight(38);
    auto *statusLay = new QHBoxLayout(m_statusBanner);
    statusLay->setContentsMargins(12, 6, 12, 6);
    statusLay->setSpacing(10);

    m_lblFolderContext = new QLabel(tr("Folder: -"), m_statusBanner);
    m_lblFolderContext->setObjectName(QStringLiteral("StudioGroupTitle"));
    statusLay->addWidget(m_lblFolderContext);

    m_lblStatus = new QLabel(tr("Ready"), m_statusBanner);
    m_lblStatus->setObjectName(QStringLiteral("StudioHintLabel"));
    m_lblStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    statusLay->addWidget(m_lblStatus, 1);

    m_progressBar = new QProgressBar(m_statusBanner);
    m_progressBar->setFixedWidth(180);
    m_progressBar->setFixedHeight(10);
    m_progressBar->setTextVisible(false);
    m_progressBar->setVisible(false);
    statusLay->addWidget(m_progressBar);

    m_btnCancelScan = new QPushButton(tr("Cancel"), m_statusBanner);
    m_btnCancelScan->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnCancelScan->setCursor(Qt::PointingHandCursor);
    m_btnCancelScan->setFixedHeight(25);
    m_btnCancelScan->setVisible(false);
    connect(m_btnCancelScan, &QPushButton::clicked, this, &FolderStudioWidget::cancelActiveOperations);
    statusLay->addWidget(m_btnCancelScan);

    rootLay->addWidget(m_statusBanner);

    // Protected-folder safety card (shown when a system, hidden, or dual-boot OS folder is opened)
    m_restrictedCard = new QFrame(this);
    m_restrictedCard->setObjectName(QStringLiteral("StudioCard"));
    auto *rOuter = new QVBoxLayout(m_restrictedCard);
    rOuter->setContentsMargins(32, 32, 32, 32);
    rOuter->addStretch(1);

    auto *rBox = new QWidget(m_restrictedCard);
    rBox->setMaximumWidth(560);
    rBox->setMinimumWidth(360);
    auto *rBoxLay = new QVBoxLayout(rBox);
    rBoxLay->setContentsMargins(0, 0, 0, 0);
    rBoxLay->setSpacing(10);

    auto *rIcon = new QLabel(QStringLiteral("🛡"), rBox);
    rIcon->setAlignment(Qt::AlignCenter);
    rIcon->setStyleSheet(QStringLiteral("font-size: 38px;"));
    rBoxLay->addWidget(rIcon);

    auto *rTitle = new QLabel(tr("Protected System Folder"), rBox);
    rTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
    rTitle->setAlignment(Qt::AlignCenter);
    rBoxLay->addWidget(rTitle);

    m_lblRestrictedReason = new QLabel(rBox);
    m_lblRestrictedReason->setObjectName(QStringLiteral("StudioHintLabel"));
    m_lblRestrictedReason->setWordWrap(true);
    m_lblRestrictedReason->setAlignment(Qt::AlignCenter);
    m_lblRestrictedReason->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    rBoxLay->addWidget(m_lblRestrictedReason);

    auto *rHint = new QLabel(
        tr("For your safety, Folder Studio (Organize, Duplicates, Rename, Verify) only operates on user data folders inside your Home, /media, /run/media, or /mnt."),
        rBox);
    rHint->setObjectName(QStringLiteral("StudioHintLabel"));
    rHint->setWordWrap(true);
    rHint->setAlignment(Qt::AlignCenter);
    rHint->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    rBoxLay->addWidget(rHint);

    auto *rCenter = new QHBoxLayout();
    rCenter->addStretch(1);
    rCenter->addWidget(rBox);
    rCenter->addStretch(1);
    rOuter->addLayout(rCenter);
    rOuter->addStretch(1);
    m_restrictedCard->setVisible(false);
    rootLay->addWidget(m_restrictedCard, 1);

    // Main 4-tool workspace stack
    m_stack = new QStackedWidget(this);
    m_stack->addWidget(buildDuplicatesPage()); // 0: Duplicates
    m_stack->addWidget(buildRecoveryPage());   // 1: Recovery
    m_stack->addWidget(buildOrganizerPage());  // 2: TreeOrganizer
    m_stack->addWidget(buildBatchPage());      // 3: BatchTools
    m_stack->setCurrentIndex(static_cast<int>(FolderStudioTool::TreeOrganizer));
    rootLay->addWidget(m_stack, 1);
}

QWidget *FolderStudioWidget::buildDuplicatesPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);

    // Filter options & action controls card
    auto *ctrlFrame = new QFrame(page);
    ctrlFrame->setObjectName(QStringLiteral("StudioCard"));
    auto *ctrlLay = new QVBoxLayout(ctrlFrame);
    ctrlLay->setContentsMargins(12, 8, 12, 8);
    ctrlLay->setSpacing(6);

    auto *checksRow = new QHBoxLayout();
    checksRow->setSpacing(14);
    m_chkDupExact = new QCheckBox(tr("Exact (All Formats)"), ctrlFrame);
    m_chkDupExact->setChecked(true);
    m_chkDupDocs = new QCheckBox(tr("Documents (PDF / Text)"), ctrlFrame);
    m_chkDupDocs->setChecked(true);
    m_chkDupMedia = new QCheckBox(tr("Audio / Video"), ctrlFrame);
    m_chkDupMedia->setChecked(true);
    m_chkDupImages = new QCheckBox(tr("Similar Images"), ctrlFrame);
    m_chkDupImages->setChecked(true);
    m_chkDupArchive = new QCheckBox(tr("Archive vs Folder"), ctrlFrame);
    m_chkDupArchive->setChecked(true);
    m_chkDupRecursive = new QCheckBox(tr("Subfolders"), ctrlFrame);
    m_chkDupRecursive->setChecked(true);

    checksRow->addWidget(m_chkDupExact);
    checksRow->addWidget(m_chkDupDocs);
    checksRow->addWidget(m_chkDupMedia);
    checksRow->addWidget(m_chkDupImages);
    checksRow->addWidget(m_chkDupArchive);
    checksRow->addWidget(m_chkDupRecursive);
    checksRow->addStretch(1);
    ctrlLay->addLayout(checksRow);

    auto *actionsRow = new QHBoxLayout();
    actionsRow->setSpacing(10);

    auto *lblSim = new QLabel(tr("Image similarity:"), ctrlFrame);
    actionsRow->addWidget(lblSim);

    m_sliderImgSim = new QSlider(Qt::Horizontal, ctrlFrame);
    m_sliderImgSim->setRange(80, 98);
    m_sliderImgSim->setValue(90);
    m_sliderImgSim->setFixedWidth(130);
    actionsRow->addWidget(m_sliderImgSim);

    m_lblImgSimVal = new QLabel(QStringLiteral("90%"), ctrlFrame);
    m_lblImgSimVal->setFixedWidth(36);
    connect(m_sliderImgSim, &QSlider::valueChanged, this, [this](int v) {
        if (m_lblImgSimVal) m_lblImgSimVal->setText(QStringLiteral("%1%").arg(v));
    });
    actionsRow->addWidget(m_lblImgSimVal);

    actionsRow->addStretch(1);

    m_btnDupScan = new QPushButton(tr("Scan Duplicates && Equivalents"), ctrlFrame);
    m_btnDupScan->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnDupScan->setCursor(Qt::PointingHandCursor);
    m_btnDupScan->setFixedHeight(32);
    connect(m_btnDupScan, &QPushButton::clicked, this, &FolderStudioWidget::startDuplicatesScan);
    actionsRow->addWidget(m_btnDupScan);

    m_btnDupSelectRec = new QPushButton(tr("Select Recommended"), ctrlFrame);
    m_btnDupSelectRec->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnDupSelectRec->setCursor(Qt::PointingHandCursor);
    m_btnDupSelectRec->setFixedHeight(32);
    m_btnDupSelectRec->setEnabled(false);
    m_btnDupSelectRec->setToolTip(tr("Bulk-select recommended copies to trash while keeping each group's ★ Keep original"));
    connect(m_btnDupSelectRec, &QPushButton::clicked, this, [this]() {
        if (!m_dupGallery || m_dupGallery->groupCount() == 0) return;
        QMenu menu(this);
        QAction *actExact = menu.addAction(tr("Exact && Same Photo only"));
        connect(actExact, &QAction::triggered, this, [this]() {
            if (m_dupGallery) m_dupGallery->selectRecommended(false);
        });
        QAction *actAll = menu.addAction(tr("All Recommended (incl. Similar Shots)"));
        connect(actAll, &QAction::triggered, this, [this]() {
            if (m_dupGallery) m_dupGallery->selectRecommended(true);
        });
        menu.addSeparator();
        QAction *actNone = menu.addAction(tr("Deselect All"));
        connect(actNone, &QAction::triggered, this, [this]() {
            if (m_dupGallery) m_dupGallery->deselectAll();
        });
        menu.exec(m_btnDupSelectRec->mapToGlobal(QPoint(0, m_btnDupSelectRec->height() + 2)));
    });
    actionsRow->addWidget(m_btnDupSelectRec);

    m_btnDupTrash = new QPushButton(tr("Trash Checked Duplicates"), ctrlFrame);
    m_btnDupTrash->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnDupTrash->setCursor(Qt::PointingHandCursor);
    m_btnDupTrash->setFixedHeight(32);
    m_btnDupTrash->setEnabled(false);
    connect(m_btnDupTrash, &QPushButton::clicked, this, &FolderStudioWidget::trashCheckedDuplicates);
    actionsRow->addWidget(m_btnDupTrash);

    ctrlLay->addLayout(actionsRow);
    lay->addWidget(ctrlFrame);

    // Shared visual grouped thumbnail gallery (identical to FolderOrganizeWizard Step 3)
    m_dupGallery = new StudioDuplicatesGallery(page);
    m_dupGallery->setEmptyText(
        tr("Click \"Scan Duplicates & Equivalents\" to visually compare exact copies, similar images, documents, media, and archives."));
    connect(m_dupGallery, &StudioDuplicatesGallery::checkedCountChanged, this, [this](int count) {
        if (m_btnDupTrash) {
            m_btnDupTrash->setEnabled(!m_isBusy && count > 0);
            m_btnDupTrash->setText(count > 0
                ? tr("Trash Checked (%1)").arg(count)
                : tr("Trash Checked Duplicates"));
        }
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::groupCountChanged, this, [this](int gCount) {
        if (m_btnDupSelectRec) {
            m_btnDupSelectRec->setEnabled(!m_isBusy && gCount > 0);
        }
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::statusMessageRequested, this, [this](const QString &msg) {
        if (m_lblStatus) m_lblStatus->setText(msg);
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::previewFileRequested, this, [this](const QString &p, const QStringList &grp) {
        if (!p.isEmpty() && m_onPreviewFileRequested) m_onPreviewFileRequested(p, grp);
    });
    lay->addWidget(m_dupGallery, 1);
    return page;
}

QWidget *FolderStudioWidget::buildRecoveryPage()
{
    auto *page = new QWidget(this);
    auto *outerLay = new QVBoxLayout(page);
    outerLay->setContentsMargins(0, 0, 0, 0);
    outerLay->setSpacing(0);

    m_batchTabs = new QTabWidget(page);

    // --- Sub-tab 1: File Integrity (Corrupt user files & wrong binary extensions) ---
    auto *integrityTab = new QWidget(m_batchTabs);
    auto *lay = new QVBoxLayout(integrityTab);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(6);

    auto *ctrlFrame = new QFrame(integrityTab);
    ctrlFrame->setObjectName(QStringLiteral("StudioCard"));
    auto *ctrlLay = new QVBoxLayout(ctrlFrame);
    ctrlLay->setContentsMargins(12, 8, 12, 8);
    ctrlLay->setSpacing(8);

    // Row 1: Scan options (isolated from action buttons so buttons never clip in any locale)
    auto *optionsRow = new QHBoxLayout();
    optionsRow->setSpacing(12);

    m_chkRecRecursive = new QCheckBox(tr("Include Subfolders"), ctrlFrame);
    m_chkRecRecursive->setChecked(true);
    optionsRow->addWidget(m_chkRecRecursive);

    optionsRow->addStretch(1);
    ctrlLay->addLayout(optionsRow);

    // Row 2: Action buttons with full horizontal breathing room
    auto *actionsRow = new QHBoxLayout();
    actionsRow->setSpacing(8);

    m_btnRecScan = new QPushButton(tr("Verify Folder"), ctrlFrame);
    m_btnRecScan->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnRecScan->setCursor(Qt::PointingHandCursor);
    m_btnRecScan->setFixedHeight(30);
    connect(m_btnRecScan, &QPushButton::clicked, this, &FolderStudioWidget::startRecoveryScan);
    actionsRow->addWidget(m_btnRecScan);

    m_btnRecFix = new QPushButton(tr("Fix Extensions"), ctrlFrame);
    m_btnRecFix->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnRecFix->setCursor(Qt::PointingHandCursor);
    m_btnRecFix->setFixedHeight(30);
    m_btnRecFix->setEnabled(false);
    connect(m_btnRecFix, &QPushButton::clicked, this, &FolderStudioWidget::applyRecoveryRenames);
    actionsRow->addWidget(m_btnRecFix);

    m_btnRecTrash = new QPushButton(tr("Trash Junk && Corrupt"), ctrlFrame);
    m_btnRecTrash->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnRecTrash->setCursor(Qt::PointingHandCursor);
    m_btnRecTrash->setFixedHeight(30);
    m_btnRecTrash->setEnabled(false);
    connect(m_btnRecTrash, &QPushButton::clicked, this, &FolderStudioWidget::trashRecoveryJunkAndCorrupt);
    actionsRow->addWidget(m_btnRecTrash);

    m_btnRecUndo = new QPushButton(tr("Undo Last"), ctrlFrame);
    m_btnRecUndo->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnRecUndo->setCursor(Qt::PointingHandCursor);
    m_btnRecUndo->setFixedHeight(30);
    connect(m_btnRecUndo, &QPushButton::clicked, this, &FolderStudioWidget::triggerUndoLastOperation);
    actionsRow->addWidget(m_btnRecUndo);

    actionsRow->addStretch(1);
    ctrlLay->addLayout(actionsRow);

    lay->addWidget(ctrlFrame);

    // Visual thumbnail gallery for actionable verification issues
    m_recScrollArea = new QScrollArea(integrityTab);
    m_recScrollArea->setObjectName(QStringLiteral("StudioGalleryScroll"));
    m_recScrollArea->setWidgetResizable(true);
    m_recScrollArea->setFrameShape(QFrame::NoFrame);
    m_recScrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_recContainer = new QWidget(m_recScrollArea);
    m_recContainer->setObjectName(QStringLiteral("StudioGalleryCanvas"));
    auto *recRootLay = new QVBoxLayout(m_recContainer);
    recRootLay->setContentsMargins(6, 6, 6, 12);
    recRootLay->setSpacing(10);

    m_lblRecEmpty = new QLabel(
        tr("Click \"Verify Folder\" to check user file integrity, detect wrong binary extensions, and filter corrupt or temp files."),
        m_recContainer);
    m_lblRecEmpty->setObjectName(QStringLiteral("StudioEmptyHint"));
    m_lblRecEmpty->setAlignment(Qt::AlignCenter);
    m_lblRecEmpty->setWordWrap(true);
    recRootLay->addWidget(m_lblRecEmpty);

    auto *flowHost = new QWidget(m_recContainer);
    flowHost->setObjectName(QStringLiteral("StudioGalleryCanvas"));
    QSizePolicy flowSp(QSizePolicy::Expanding, QSizePolicy::Preferred);
    flowSp.setHeightForWidth(true);
    flowHost->setSizePolicy(flowSp);
    m_recFlowLayout = new StudioFlowLayout(flowHost, 4, 12, 12);
    recRootLay->addWidget(flowHost);
    recRootLay->addStretch(1);

    m_recScrollArea->setWidget(m_recContainer);
    lay->addWidget(m_recScrollArea, 1);
    m_batchTabs->addTab(integrityTab, tr("Verify Folder"));

    // --- Sub-tab 2: Empty Dirs, Broken Links & Temp Junk ---
    auto *cleanTab = new QWidget(m_batchTabs);
    auto *clnLay = new QVBoxLayout(cleanTab);
    clnLay->setContentsMargins(8, 8, 8, 8);
    clnLay->setSpacing(6);

    auto *clnCard = new QFrame(cleanTab);
    clnCard->setObjectName(QStringLiteral("StudioCard"));
    auto *clnRow = new QHBoxLayout(clnCard);
    clnRow->setContentsMargins(12, 8, 12, 8);
    clnRow->setSpacing(12);

    m_chkCleanRecursive = new QCheckBox(tr("Scan Subfolders"), clnCard);
    m_chkCleanRecursive->setChecked(true);
    clnRow->addWidget(m_chkCleanRecursive);
    clnRow->addStretch(1);

    m_btnCleanScan = new QPushButton(tr("Scan Empty Dirs, Broken Links && Junk"), clnCard);
    m_btnCleanScan->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnCleanScan->setCursor(Qt::PointingHandCursor);
    m_btnCleanScan->setFixedHeight(30);
    connect(m_btnCleanScan, &QPushButton::clicked, this, &FolderStudioWidget::startCleanupScan);
    clnRow->addWidget(m_btnCleanScan);

    m_btnCleanTrash = new QPushButton(tr("Move Checked to Trash"), clnCard);
    m_btnCleanTrash->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnCleanTrash->setCursor(Qt::PointingHandCursor);
    m_btnCleanTrash->setFixedHeight(30);
    m_btnCleanTrash->setEnabled(false);
    connect(m_btnCleanTrash, &QPushButton::clicked, this, &FolderStudioWidget::trashCheckedCleanupItems);
    clnRow->addWidget(m_btnCleanTrash);

    clnLay->addWidget(clnCard);

    m_tableCleanup = new QTableWidget(0, 3, cleanTab);
    m_tableCleanup->setHorizontalHeaderLabels({tr("Category"), tr("Path"), tr("Size")});
    m_tableCleanup->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableCleanup->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tableCleanup->setAlternatingRowColors(true);
    m_tableCleanup->verticalHeader()->setVisible(false);
    m_tableCleanup->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_tableCleanup->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_tableCleanup->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    m_tableCleanup->setColumnWidth(0, 140);
    m_tableCleanup->setColumnWidth(2, 90);
    connect(m_tableCleanup, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (item && item->column() == 0) updateCleanupTrashButtonState();
    });
    clnLay->addWidget(m_tableCleanup, 1);

    m_batchTabs->addTab(cleanTab, tr("Empty Dirs && Junk Cleaner"));

    outerLay->addWidget(m_batchTabs, 1);
    return page;
}

QWidget *FolderStudioWidget::buildOrganizerPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    m_organizeWizard = new FolderOrganizeWizard(page);
    m_organizeWizard->setOnFolderModified(m_onFolderModified);
    m_organizeWizard->setOnPreviewFileRequested(m_onPreviewFileRequested);
    m_organizeWizard->setOnOpenFolderRequested(m_onOpenFolderRequested);
    m_organizeWizard->setOnStatusChanged([this](bool busy, const QString &text) {
        if (!busy) {
            if (!m_isBusy && !m_renamePreviewRunning && m_progressBar) {
                m_progressBar->setVisible(false);
            }
            if (m_activeTool == FolderStudioTool::TreeOrganizer && m_lblStatus && !text.isEmpty()) {
                m_lblStatus->setText(text);
            }
            return;
        }
        if (m_activeTool != FolderStudioTool::TreeOrganizer) return;
        if (m_progressBar && !m_isBusy) {
            m_progressBar->setVisible(true);
            m_progressBar->setRange(0, 0);
        }
        if (m_lblStatus && !text.isEmpty()) m_lblStatus->setText(text);
    });
    lay->addWidget(m_organizeWizard, 1);
    return page;
}

QWidget *FolderStudioWidget::buildBatchPage()
{
    // Dedicated Smart Batch Rename page (index 3)
    auto *page = new QWidget(this);
    auto *renLay = new QVBoxLayout(page);
    renLay->setContentsMargins(0, 0, 0, 0);
    renLay->setSpacing(6);

    auto *renCard = new QFrame(page);
    renCard->setObjectName(QStringLiteral("StudioCard"));
    auto *cardLay = new QVBoxLayout(renCard);
    cardLay->setContentsMargins(12, 8, 12, 8);
    cardLay->setSpacing(8);

    // Row 1: Category Filter + Rename Mode + Subfolders
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(10);

    auto styleCombo = [](QComboBox *combo) {
        combo->setView(new QListView(combo));
        combo->setFixedHeight(30);
    };

    topRow->addWidget(new QLabel(tr("Files:"), renCard));
    m_comboRenameCategory = new QComboBox(renCard);
    styleCombo(m_comboRenameCategory);
    m_comboRenameCategory->addItem(tr("All Files"), static_cast<int>(RenameCategoryFilter::AllFiles));
    m_comboRenameCategory->addItem(tr("Images / Photos"), static_cast<int>(RenameCategoryFilter::Images));
    m_comboRenameCategory->addItem(tr("Documents & Text"), static_cast<int>(RenameCategoryFilter::Documents));
    m_comboRenameCategory->addItem(tr("Audio / Music"), static_cast<int>(RenameCategoryFilter::Audio));
    m_comboRenameCategory->addItem(tr("Video"), static_cast<int>(RenameCategoryFilter::Video));
    m_comboRenameCategory->addItem(tr("Archives"), static_cast<int>(RenameCategoryFilter::Archives));
    m_comboRenameCategory->addItem(tr("Other Files"), static_cast<int>(RenameCategoryFilter::Other));
    connect(m_comboRenameCategory, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
        updateRenameTokenChips();
        scheduleBatchRenamePreview();
    });
    topRow->addWidget(m_comboRenameCategory);

    topRow->addWidget(new QLabel(tr("Mode:"), renCard));
    m_comboRenameMode = new QComboBox(renCard);
    styleCombo(m_comboRenameMode);
    m_comboRenameMode->addItem(tr("Name + Number / Date"), static_cast<int>(RenameMode::NameAndNumber));
    m_comboRenameMode->addItem(tr("Add Date to Name"), static_cast<int>(RenameMode::AddDate));
    m_comboRenameMode->addItem(tr("Find & Replace"), static_cast<int>(RenameMode::FindReplace));
    m_comboRenameMode->addItem(tr("Clean & Format Case"), static_cast<int>(RenameMode::FormatCase));
    m_comboRenameMode->addItem(tr("Custom Pattern (Tags)"), static_cast<int>(RenameMode::CustomPattern));
    connect(m_comboRenameMode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
        updateRenameModeUi();
        scheduleBatchRenamePreview();
    });
    topRow->addWidget(m_comboRenameMode);

    m_chkRenameRecursive = new QCheckBox(tr("Include Subfolders"), renCard);
    m_chkRenameRecursive->setChecked(true);
    connect(m_chkRenameRecursive, &QCheckBox::toggled, this, [this]() { scheduleBatchRenamePreview(); });
    topRow->addWidget(m_chkRenameRecursive);
    topRow->addStretch(1);
    cardLay->addLayout(topRow);

    // Row 2: Mode-specific controls
    m_renameModeStack = new QStackedWidget(renCard);

    // Mode 0: Name + Number / Date
    auto *pNameNum = new QWidget(m_renameModeStack);
    auto *p0Lay = new QHBoxLayout(pNameNum);
    p0Lay->setContentsMargins(0, 0, 0, 0);
    p0Lay->setSpacing(8);
    p0Lay->addWidget(new QLabel(tr("Name:"), pNameNum));
    m_editRenameBaseName = new QLineEdit(pNameNum);
    m_editRenameBaseName->setPlaceholderText(tr("e.g. Mountain (empty = keep original)"));
    m_editRenameBaseName->setFixedHeight(30);
    p0Lay->addWidget(m_editRenameBaseName, 1);

    p0Lay->addWidget(new QLabel(tr("Sep:"), pNameNum));
    m_comboRenameSep = new QComboBox(pNameNum);
    styleCombo(m_comboRenameSep);
    m_comboRenameSep->addItem(QStringLiteral("_"), QStringLiteral("_"));
    m_comboRenameSep->addItem(QStringLiteral("-"), QStringLiteral("-"));
    m_comboRenameSep->addItem(tr("Space"), QStringLiteral(" "));
    p0Lay->addWidget(m_comboRenameSep);

    p0Lay->addWidget(new QLabel(tr("Number:"), pNameNum));
    m_comboRenameNumber = new QComboBox(pNameNum);
    styleCombo(m_comboRenameNumber);
    m_comboRenameNumber->addItem(QStringLiteral("1, 2, 3"), static_cast<int>(RenameNumberStyle::Plain));
    m_comboRenameNumber->addItem(QStringLiteral("01, 02, 03"), static_cast<int>(RenameNumberStyle::Pad2));
    m_comboRenameNumber->addItem(QStringLiteral("001, 002, 003"), static_cast<int>(RenameNumberStyle::Pad3));
    m_comboRenameNumber->addItem(tr("None"), static_cast<int>(RenameNumberStyle::None));
    p0Lay->addWidget(m_comboRenameNumber);

    p0Lay->addWidget(new QLabel(tr("Date:"), pNameNum));
    m_comboRenameDatePos = new QComboBox(pNameNum);
    styleCombo(m_comboRenameDatePos);
    m_comboRenameDatePos->addItem(tr("None"), static_cast<int>(RenameDatePosition::None));
    m_comboRenameDatePos->addItem(tr("After Name"), static_cast<int>(RenameDatePosition::Suffix));
    m_comboRenameDatePos->addItem(tr("Before Name"), static_cast<int>(RenameDatePosition::Prefix));
    p0Lay->addWidget(m_comboRenameDatePos);

    m_comboRenameDateSrc = new QComboBox(pNameNum);
    styleCombo(m_comboRenameDateSrc);
    m_comboRenameDateSrc->addItem(tr("Auto (EXIF / Created)"), static_cast<int>(RenameDateSource::AutoMetadata));
    m_comboRenameDateSrc->addItem(tr("Modified Date"), static_cast<int>(RenameDateSource::FileModified));
    m_comboRenameDateSrc->addItem(tr("Created Date"), static_cast<int>(RenameDateSource::FileCreated));
    p0Lay->addWidget(m_comboRenameDateSrc);
    m_renameModeStack->addWidget(pNameNum);

    // Mode 1: Add Date to Name
    auto *pAddDate = new QWidget(m_renameModeStack);
    auto *p1Lay = new QHBoxLayout(pAddDate);
    p1Lay->setContentsMargins(0, 0, 0, 0);
    p1Lay->setSpacing(8);
    p1Lay->addWidget(new QLabel(tr("Position:"), pAddDate));
    m_comboAddDatePos = new QComboBox(pAddDate);
    styleCombo(m_comboAddDatePos);
    m_comboAddDatePos->addItem(tr("Before Name (YYYY-MM-DD_file)"), static_cast<int>(RenameDatePosition::Prefix));
    m_comboAddDatePos->addItem(tr("After Name (file_YYYY-MM-DD)"), static_cast<int>(RenameDatePosition::Suffix));
    p1Lay->addWidget(m_comboAddDatePos);

    p1Lay->addWidget(new QLabel(tr("Sep:"), pAddDate));
    m_comboAddDateSep = new QComboBox(pAddDate);
    styleCombo(m_comboAddDateSep);
    m_comboAddDateSep->addItem(QStringLiteral("_"), QStringLiteral("_"));
    m_comboAddDateSep->addItem(QStringLiteral("-"), QStringLiteral("-"));
    m_comboAddDateSep->addItem(tr("Space"), QStringLiteral(" "));
    p1Lay->addWidget(m_comboAddDateSep);

    p1Lay->addWidget(new QLabel(tr("Date Source:"), pAddDate));
    m_comboAddDateSrc = new QComboBox(pAddDate);
    styleCombo(m_comboAddDateSrc);
    m_comboAddDateSrc->addItem(tr("Auto (EXIF / Created)"), static_cast<int>(RenameDateSource::AutoMetadata));
    m_comboAddDateSrc->addItem(tr("File Created Date"), static_cast<int>(RenameDateSource::FileCreated));
    m_comboAddDateSrc->addItem(tr("File Modified Date"), static_cast<int>(RenameDateSource::FileModified));
    p1Lay->addWidget(m_comboAddDateSrc);
    p1Lay->addStretch(1);
    m_renameModeStack->addWidget(pAddDate);

    // Mode 2: Find & Replace
    auto *pFindRep = new QWidget(m_renameModeStack);
    auto *p2Lay = new QHBoxLayout(pFindRep);
    p2Lay->setContentsMargins(0, 0, 0, 0);
    p2Lay->setSpacing(8);
    p2Lay->addWidget(new QLabel(tr("Find:"), pFindRep));
    m_editRenameFind = new QLineEdit(pFindRep);
    m_editRenameFind->setPlaceholderText(tr("Text or regex to match..."));
    m_editRenameFind->setFixedHeight(30);
    p2Lay->addWidget(m_editRenameFind, 1);

    p2Lay->addWidget(new QLabel(tr("Replace:"), pFindRep));
    m_editRenameReplace = new QLineEdit(pFindRep);
    m_editRenameReplace->setPlaceholderText(tr("Replacement text (empty = remove)..."));
    m_editRenameReplace->setFixedHeight(30);
    p2Lay->addWidget(m_editRenameReplace, 1);

    m_chkRenameRegex = new QCheckBox(tr("Regex"), pFindRep);
    p2Lay->addWidget(m_chkRenameRegex);
    m_renameModeStack->addWidget(pFindRep);

    // Mode 3: Clean & Format Case
    auto *pCase = new QWidget(m_renameModeStack);
    auto *p3Lay = new QHBoxLayout(pCase);
    p3Lay->setContentsMargins(0, 0, 0, 0);
    p3Lay->setSpacing(8);
    p3Lay->addWidget(new QLabel(tr("Format:"), pCase));
    m_comboRenameCase = new QComboBox(pCase);
    styleCombo(m_comboRenameCase);
    m_comboRenameCase->addItem(tr("lowercase (my_photo)"), static_cast<int>(RenameCaseStyle::Lowercase));
    m_comboRenameCase->addItem(tr("UPPERCASE (MY_PHOTO)"), static_cast<int>(RenameCaseStyle::Uppercase));
    m_comboRenameCase->addItem(tr("Title Case (My Photo)"), static_cast<int>(RenameCaseStyle::TitleCase));
    m_comboRenameCase->addItem(tr("Replace spaces with _"), static_cast<int>(RenameCaseStyle::CleanSpaces));
    p3Lay->addWidget(m_comboRenameCase);
    p3Lay->addStretch(1);
    m_renameModeStack->addWidget(pCase);

    // Mode 4: Custom Pattern (Tags)
    auto *pPattern = new QWidget(m_renameModeStack);
    auto *p4Lay = new QVBoxLayout(pPattern);
    p4Lay->setContentsMargins(0, 0, 0, 0);
    p4Lay->setSpacing(6);

    auto *patInputRow = new QHBoxLayout();
    patInputRow->setSpacing(8);
    patInputRow->addWidget(new QLabel(tr("Pattern:"), pPattern));
    m_editRenamePattern = new QLineEdit(pPattern);
    m_editRenamePattern->setPlaceholderText(tr("e.g. {date}_{name} or {name}_{counter:03}"));
    m_editRenamePattern->setFixedHeight(30);
    patInputRow->addWidget(m_editRenamePattern, 1);
    p4Lay->addLayout(patInputRow);

    m_renameChipContainer = new QWidget(pPattern);
    m_renameChipRow = new QHBoxLayout(m_renameChipContainer);
    m_renameChipRow->setContentsMargins(0, 0, 0, 0);
    m_renameChipRow->setSpacing(6);
    p4Lay->addWidget(m_renameChipContainer);
    m_renameModeStack->addWidget(pPattern);

    cardLay->addWidget(m_renameModeStack);

    // Row 3: Selection & Action Buttons
    auto *renBtnRow = new QHBoxLayout();
    renBtnRow->setSpacing(8);

    m_btnRenameSelectAll = new QPushButton(tr("Select All"), renCard);
    m_btnRenameSelectAll->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnRenameSelectAll->setCursor(Qt::PointingHandCursor);
    m_btnRenameSelectAll->setFixedHeight(30);
    m_btnRenameSelectAll->setEnabled(false);
    connect(m_btnRenameSelectAll, &QPushButton::clicked, this, [this]() { setAllRenameRowsChecked(true); });
    renBtnRow->addWidget(m_btnRenameSelectAll);

    m_btnRenameDeselectAll = new QPushButton(tr("Deselect All"), renCard);
    m_btnRenameDeselectAll->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnRenameDeselectAll->setCursor(Qt::PointingHandCursor);
    m_btnRenameDeselectAll->setFixedHeight(30);
    m_btnRenameDeselectAll->setEnabled(false);
    connect(m_btnRenameDeselectAll, &QPushButton::clicked, this, [this]() { setAllRenameRowsChecked(false); });
    renBtnRow->addWidget(m_btnRenameDeselectAll);

    renBtnRow->addStretch(1);

    m_btnRenameApply = new QPushButton(tr("Apply Rename"), renCard);
    m_btnRenameApply->setObjectName(QStringLiteral("StudioSuccessBtn"));
    m_btnRenameApply->setCursor(Qt::PointingHandCursor);
    m_btnRenameApply->setFixedHeight(30);
    m_btnRenameApply->setEnabled(false);
    connect(m_btnRenameApply, &QPushButton::clicked, this, &FolderStudioWidget::applyBatchRenamePlan);
    renBtnRow->addWidget(m_btnRenameApply);

    m_btnRenameUndo = new QPushButton(tr("Undo Last"), renCard);
    m_btnRenameUndo->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnRenameUndo->setCursor(Qt::PointingHandCursor);
    m_btnRenameUndo->setFixedHeight(30);
    connect(m_btnRenameUndo, &QPushButton::clicked, this, &FolderStudioWidget::triggerUndoLastOperation);
    renBtnRow->addWidget(m_btnRenameUndo);

    cardLay->addLayout(renBtnRow);
    renLay->addWidget(renCard);

    // Debounced live auto-preview whenever any Rename control changes
    m_renameDebounceTimer = new QTimer(this);
    m_renameDebounceTimer->setSingleShot(true);
    m_renameDebounceTimer->setInterval(180);
    connect(m_renameDebounceTimer, &QTimer::timeout, this, &FolderStudioWidget::startBatchRenamePreview);

    auto hookCombo = [this](QComboBox *c) {
        if (c) connect(c, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { scheduleBatchRenamePreview(); });
    };
    auto hookEdit = [this](QLineEdit *e) {
        if (e) connect(e, &QLineEdit::textChanged, this, [this]() { scheduleBatchRenamePreview(); });
    };
    hookEdit(m_editRenameBaseName);
    hookCombo(m_comboRenameSep);
    hookCombo(m_comboRenameNumber);
    hookCombo(m_comboRenameDatePos);
    hookCombo(m_comboRenameDateSrc);
    hookCombo(m_comboAddDatePos);
    hookCombo(m_comboAddDateSep);
    hookCombo(m_comboAddDateSrc);
    hookEdit(m_editRenameFind);
    hookEdit(m_editRenameReplace);
    if (m_chkRenameRegex) connect(m_chkRenameRegex, &QCheckBox::toggled, this, [this]() { scheduleBatchRenamePreview(); });
    hookCombo(m_comboRenameCase);
    hookEdit(m_editRenamePattern);

    updateRenameTokenChips();
    updateRenameModeUi();

    m_tableRename = new QTableWidget(0, 3, page);
    m_tableRename->setHorizontalHeaderLabels({tr("Original File"), tr("New Filename"), tr("Reason")});
    m_tableRename->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableRename->setEditTriggers(QAbstractItemView::NoEditTriggers);
    connect(m_tableRename, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row < 0 || row >= m_renamePlan.size() || !m_onPreviewFileRequested) return;
        QStringList ctx;
        ctx.reserve(m_renamePlan.size());
        for (const MovePlanItem &m : m_renamePlan) ctx.append(m.sourcePath);
        m_previewSessionActive = true;
        m_onPreviewFileRequested(m_renamePlan.at(row).sourcePath, ctx);
    });
    m_tableRename->setAlternatingRowColors(true);
    m_tableRename->verticalHeader()->setVisible(false);
    m_tableRename->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tableRename->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_tableRename->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    m_tableRename->setColumnWidth(2, 180);
    connect(m_tableRename, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (item && item->column() == 0) updateRenameApplyButtonState();
    });

    renLay->addWidget(m_tableRename, 1);
    return page;
}

// =============================================================================
// VISUAL THUMBNAIL PIPELINE
// =============================================================================

void FolderStudioWidget::requestThumbnailsForPaths(const QStringList &paths)
{
    if (paths.isEmpty()) return;

    QStringList missing;
    QSet<QString> seen;
    for (const QString &p : paths) {
        if (p.isEmpty() || seen.contains(p)) continue;
        seen.insert(p);
        auto it = m_thumbCache.constFind(p);
        if (it != m_thumbCache.constEnd() && !it.value().isNull()) {
            applyThumbnailToCards(p, it.value());
        } else {
            missing.append(p);
        }
    }

    if (missing.isEmpty()) return;

    // Read current generation without incrementing so loading batch 2 does not cancel batch 1 thumbnails;
    // clearRecoveryGallery(), setTargetFolder(), and cancelActiveOperations() increment m_thumbGeneration.
    const uint64_t gen = m_thumbGeneration->load(std::memory_order_relaxed);
    auto genPtr = m_thumbGeneration;
    auto alive = m_aliveFlag;
    FolderStudioWidget *rawSelf = this;

    QThreadPool::globalInstance()->start([rawSelf, alive, genPtr, gen, missing]() {
        constexpr int kMaxThumbCacheEntries = 400;
        const QSize thumbSize(170, 110);
        for (const QString &path : missing) {
            if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) return;
            QImage img = renderStudioThumbnail(path, thumbSize);
            if (img.isNull()) continue;
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, genPtr, gen, path, img]() {
                    if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) return;
                    const QPixmap pix = QPixmap::fromImage(img);
                    // Cap thumbnail cache size so huge PhotoRec dumps do not exhaust RAM/VRAM
                    if (rawSelf->m_thumbCache.size() >= kMaxThumbCacheEntries) {
                        rawSelf->m_thumbCache.clear();
                    }
                    rawSelf->m_thumbCache.insert(path, pix);
                    rawSelf->applyThumbnailToCards(path, pix);
                }, Qt::QueuedConnection);
            }
        }
    });
}

void FolderStudioWidget::applyThumbnailToCards(const QString &filePath, const QPixmap &pixmap)
{
    const auto cards = m_activeCards.values(filePath);
    for (const QPointer<StudioFileCard> &card : cards) {
        if (card) {
            card->setThumbnailPixmap(pixmap);
        }
    }
}

// =============================================================================
// 1. DUPLICATES WORKFLOW
// =============================================================================

void FolderStudioWidget::clearDuplicatesGallery()
{
    if (m_dupGallery) {
        m_dupGallery->clear(
            tr("Click \"Scan Duplicates & Equivalents\" to visually compare exact copies, similar images, documents, media, and archives."));
    }
}

void FolderStudioWidget::startDuplicatesScan()
{
    if (m_currentFolder.isEmpty() || m_isBusy) return;

    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    const QString folder = m_currentFolder;
    const bool recursive = m_chkDupRecursive->isChecked();
    const bool exact = m_chkDupExact->isChecked();
    const bool docs = m_chkDupDocs->isChecked();
    const bool media = m_chkDupMedia->isChecked();
    const bool imgs = m_chkDupImages->isChecked();
    const bool archives = m_chkDupArchive->isChecked();
    const int sim = m_sliderImgSim->value();

    if (m_dupGallery) {
        m_dupGallery->setBaseFolder(folder);
        m_dupGallery->clear(tr("Scanning folder for duplicates and visual matches..."));
    }
    m_btnDupTrash->setEnabled(false);
    setBusy(true, tr("Scanning folder for exact and multi-format duplicates..."));

    auto alive = m_aliveFlag;
    FolderStudioWidget *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, folder, recursive, exact, docs, media, imgs, archives, sim]() {
        auto progressCb = [rawSelf, alive, cancel](int cur, int total, const QString &text) {
            if (cancel->load(std::memory_order_relaxed) || !alive->load(std::memory_order_acquire)) return;
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, cur, total, text]() {
                    if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag ||
                        cancel->load(std::memory_order_relaxed)) return;
                    if (rawSelf->m_progressBar) {
                        rawSelf->m_progressBar->setRange(0, qMax(1, total));
                        rawSelf->m_progressBar->setValue(cur);
                    }
                    if (rawSelf->m_lblStatus) rawSelf->m_lblStatus->setText(text);
                }, Qt::QueuedConnection);
            }
        };

        QList<DuplicateGroup> groups = FolderStudioEngine::scanDuplicates(
            folder, recursive, exact, docs, media, imgs, archives, sim, *cancel, progressCb);

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, groups]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                if (cancel->load(std::memory_order_relaxed)) {
                    rawSelf->setBusy(false, tr("Scan cancelled."));
                    return;
                }
                rawSelf->populateDuplicatesGallery(groups);
                // Only write the Duplicates tab summary into the shared status banner if the
                // Duplicates tab is still active, so it never contradicts Organize's badge.
                const QString statusMsg = (rawSelf->m_activeTool == FolderStudioTool::Duplicates)
                    ? (groups.isEmpty()
                        ? tr("No duplicates or equivalents found.")
                        : tr("Found %1 duplicate/equivalent group(s). Double-click any card to preview and flip through the group.").arg(groups.size()))
                    : tr("Ready");
                rawSelf->setBusy(false, statusMsg);
            }, Qt::QueuedConnection);
        }
    });
}

void FolderStudioWidget::populateDuplicatesGallery(const QList<DuplicateGroup> &groups)
{
    if (m_dupGallery) {
        m_dupGallery->setGroups(groups, tr("No duplicates or equivalents found in this folder."));
    }
    if (m_btnDupSelectRec) {
        m_btnDupSelectRec->setEnabled(!m_isBusy && m_dupGallery && m_dupGallery->groupCount() > 0);
    }
    if (m_btnDupTrash) {
        const int cnt = m_dupGallery ? m_dupGallery->checkedCount() : 0;
        m_btnDupTrash->setEnabled(!m_isBusy && cnt > 0);
        m_btnDupTrash->setText(cnt > 0
            ? tr("Trash Checked (%1)").arg(cnt)
            : tr("Trash Checked Duplicates"));
    }
}

void FolderStudioWidget::trashCheckedDuplicates()
{
    const QStringList toTrash = m_dupGallery ? m_dupGallery->safeCheckedPathsToTrash() : QStringList();
    if (toTrash.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Nothing to Trash"),
            tr("No duplicate items are currently checked. Check the copies you want to move to Trash."),
            FramelessDialog::MessageSeverity::Info);
        return;
    }

    if (!FramelessDialog::askConfirmation(
            this,
            tr("Move Checked Duplicates to Trash"),
            tr("Move %1 checked duplicate item(s) to the system Trash?\n(At least one unchecked file per group will be safely kept.)").arg(toTrash.size()),
            tr("Move to Trash"),
            tr("Cancel"),
            true)) {
        return;
    }

    int trashed = 0;
    QStringList errors;
    FolderStudioEngine::trashItems(toTrash, &trashed, &errors);

    if (!errors.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Trash Completed with Warnings"),
            tr("Moved %1 item(s) to Trash.\n\nErrors:\n%2")
                .arg(trashed)
                .arg(errors.mid(0, 10).join(QLatin1Char('\n'))),
            FramelessDialog::MessageSeverity::Warning);
    } else {
        m_lblStatus->setText(tr("Moved %1 duplicate item(s) to Trash.").arg(trashed));
    }

    invalidateOtherTabsAfterMutation(FolderStudioTool::Duplicates);
    if (m_onFolderModified) m_onFolderModified();
    startDuplicatesScan();
}

// =============================================================================
// 2. RECOVERY WORKFLOW (PhotoRec / TestDisk)
// =============================================================================

void FolderStudioWidget::clearRecoveryGallery()
{
    if (m_thumbGeneration) {
        m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    }
    for (const QPointer<StudioFileCard> &card : m_recCards) {
        if (card) {
            m_activeCards.remove(card->filePath(), card);
        }
    }
    m_recCards.clear();
    m_recCheckedPaths.clear();
    m_recRenderedCount = 0;
    if (m_btnRecLoadMore) {
        if (m_recContainer && m_recContainer->layout()) {
            m_recContainer->layout()->removeWidget(m_btnRecLoadMore);
        }
        m_btnRecLoadMore->deleteLater();
        m_btnRecLoadMore = nullptr;
    }

    if (m_recContainer) m_recContainer->setUpdatesEnabled(false);
    if (m_recFlowLayout) {
        QLayoutItem *it = nullptr;
        while ((it = m_recFlowLayout->takeAt(0)) != nullptr) {
            if (QWidget *w = it->widget()) {
                w->deleteLater();
            }
            delete it;
        }
    }
    if (m_lblRecEmpty) {
        m_lblRecEmpty->setText(tr("Click \"Verify Folder\" to check user file integrity, detect wrong binary extensions, and filter corrupt or temp files."));
        m_lblRecEmpty->show();
    }
    if (m_recContainer) m_recContainer->setUpdatesEnabled(true);
}

void FolderStudioWidget::startRecoveryScan()
{
    if (m_currentFolder.isEmpty() || m_isBusy) return;

    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    const QString folder = m_currentFolder;
    const bool recursive = m_chkRecRecursive->isChecked();

    m_recoveryItems.clear();
    m_recActionableItems.clear();
    clearRecoveryGallery();
    if (m_lblRecEmpty) m_lblRecEmpty->setText(tr("Verifying user files and checking headers..."));
    m_btnRecFix->setEnabled(false);
    m_btnRecTrash->setEnabled(false);
    setBusy(true, tr("Verifying user file integrity and binary headers..."));

    auto alive = m_aliveFlag;
    FolderStudioWidget *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, folder, recursive]() {
        auto progressCb = [rawSelf, alive, cancel](int cur, int total, const QString &text) {
            if (cancel->load(std::memory_order_relaxed) || !alive->load(std::memory_order_acquire)) return;
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, cur, total, text]() {
                    if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag ||
                        cancel->load(std::memory_order_relaxed)) return;
                    if (rawSelf->m_progressBar) {
                        rawSelf->m_progressBar->setRange(0, qMax(1, total));
                        rawSelf->m_progressBar->setValue(cur);
                    }
                    if (rawSelf->m_lblStatus) rawSelf->m_lblStatus->setText(text);
                }, Qt::QueuedConnection);
            }
        };

        QList<RecoveryItem> items = FolderStudioEngine::scanRecovery(folder, recursive, 0, *cancel, progressCb);

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, items]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                if (cancel->load(std::memory_order_relaxed)) {
                    rawSelf->setBusy(false, tr("Verification cancelled."));
                    return;
                }
                rawSelf->populateRecoveryGallery(items);
                const QString statusMsg = (rawSelf->m_activeTool == FolderStudioTool::Recovery && rawSelf->m_lblStatus)
                    ? rawSelf->m_lblStatus->text()
                    : tr("Ready");
                rawSelf->setBusy(false, statusMsg);
            }, Qt::QueuedConnection);
        }
    });
}

void FolderStudioWidget::populateRecoveryGallery(const QList<RecoveryItem> &items)
{
    m_recoveryItems = items;
    m_recActionableItems.clear();
    clearRecoveryGallery();

    if (items.isEmpty()) {
        if (m_lblRecEmpty) {
            m_lblRecEmpty->setText(tr("No user files found to verify in this folder."));
            m_lblRecEmpty->show();
        }
        if (m_lblStatus && m_activeTool == FolderStudioTool::Recovery) {
            m_lblStatus->setText(tr("No user files found to verify in this folder."));
        }
        m_btnRecFix->setEnabled(false);
        m_btnRecTrash->setEnabled(false);
        refreshUndoButtons();
        return;
    }

    int healthy = 0, wrongExt = 0, corrupt = 0, junk = 0;
    for (const RecoveryItem &r : items) {
        switch (r.status) {
        case RecoveryStatus::Healthy:
            ++healthy;
            break;
        case RecoveryStatus::WrongExtension:
            ++wrongExt;
            m_recActionableItems.append(r);
            m_recCheckedPaths.insert(r.path);
            break;
        case RecoveryStatus::Corrupt:
            ++corrupt;
            m_recActionableItems.append(r);
            m_recCheckedPaths.insert(r.path);
            break;
        case RecoveryStatus::Junk:
            ++junk;
            m_recActionableItems.append(r);
            m_recCheckedPaths.insert(r.path);
            break;
        }
    }

    const QString summaryText = tr("%1 Healthy • %2 Wrong Ext • %3 Corrupt • %4 Temp Junk")
        .arg(healthy).arg(wrongExt).arg(corrupt).arg(junk);
    if (m_lblStatus && m_activeTool == FolderStudioTool::Recovery) {
        m_lblStatus->setText(summaryText);
    }

    m_btnRecFix->setEnabled(!m_isBusy && wrongExt > 0);
    m_btnRecTrash->setEnabled(!m_isBusy && (corrupt > 0 || junk > 0));
    refreshUndoButtons();

    // Only instantiate cards for actionable items; never flood the UI with hundreds of Healthy cards
    if (m_recActionableItems.isEmpty()) {
        if (m_lblRecEmpty) {
            m_lblRecEmpty->setText(tr("All %1 verified user file(s) are healthy! No issues found.").arg(healthy));
            m_lblRecEmpty->show();
        }
        return;
    }

    if (m_lblRecEmpty) m_lblRecEmpty->hide();
    appendNextRecoveryBatch();
}

void FolderStudioWidget::appendNextRecoveryBatch()
{
    if (!m_recFlowLayout || m_recRenderedCount >= m_recActionableItems.size()) return;

    if (m_recContainer) m_recContainer->setUpdatesEnabled(false);

    if (m_btnRecLoadMore) {
        if (m_recContainer && m_recContainer->layout()) {
            m_recContainer->layout()->removeWidget(m_btnRecLoadMore);
        }
        m_btnRecLoadMore->deleteLater();
        m_btnRecLoadMore = nullptr;
    }

    QStringList allActionablePaths;
    allActionablePaths.reserve(m_recActionableItems.size());
    for (const RecoveryItem &r : m_recActionableItems) {
        allActionablePaths.append(r.path);
    }

    constexpr int kRecBatchSize = 40;
    const int endIdx = qMin(m_recActionableItems.size(), m_recRenderedCount + kRecBatchSize);
    QWidget *flowParent = m_recFlowLayout->parentWidget();
    QStringList batchThumbPaths;

    for (int idx = m_recRenderedCount; idx < endIdx; ++idx) {
        const RecoveryItem &r = m_recActionableItems.at(idx);
        const QString currentName = QFileInfo(r.path).fileName();

        QString statusText;
        QString tone;
        switch (r.status) {
        case RecoveryStatus::Healthy:
            statusText = tr("Healthy");
            tone = QStringLiteral("keep");
            break;
        case RecoveryStatus::WrongExtension:
            statusText = tr("Wrong Ext");
            tone = QStringLiteral("warn");
            break;
        case RecoveryStatus::Corrupt:
            statusText = tr("Corrupt");
            tone = QStringLiteral("danger");
            break;
        case RecoveryStatus::Junk:
            statusText = tr("Temp Junk");
            tone = QStringLiteral("neutral");
            break;
        }

        const bool hasBetterName = (!r.suggestedName.isEmpty() && r.suggestedName != currentName &&
                                    r.status == RecoveryStatus::WrongExtension);
        const QString fmtStr = r.detectedExt.isEmpty()
            ? r.detectedMime
            : QStringLiteral(".%1").arg(r.detectedExt.toUpper());
        const QString metaLine = QStringLiteral("%1 • %2")
            .arg(FolderStudioEngine::formatBytes(r.sizeBytes), fmtStr);
        const QString subLine = hasBetterName
            ? QStringLiteral("→ %1").arg(r.suggestedName)
            : r.reason;
        const QString tooltip = QStringLiteral("%1\n%2: %3\n%4")
            .arg(r.path, statusText, r.reason,
                 hasBetterName ? tr("Suggested extension fix: %1").arg(r.suggestedName) : tr("Double-click to preview"));

        const QString itemPath = r.path;
        auto *card = new StudioFileCard(
            itemPath,
            currentName,
            statusText,
            tone,
            metaLine,
            subLine,
            m_recCheckedPaths.contains(itemPath),
            tooltip,
            [this, itemPath, allActionablePaths]() {
                if (!itemPath.isEmpty() && m_onPreviewFileRequested) {
                    m_onPreviewFileRequested(itemPath, allActionablePaths);
                }
            },
            flowParent);
        if (card->checkBox()) {
            connect(card->checkBox(), &QCheckBox::toggled, this, [this, itemPath](bool checked) {
                if (checked) m_recCheckedPaths.insert(itemPath);
                else m_recCheckedPaths.remove(itemPath);
                updateRecoveryActionButtons();
            });
        }
        if (r.status == RecoveryStatus::WrongExtension) {
            card->setProperty("cardAction", QStringLiteral("rename"));
            card->style()->unpolish(card);
            card->style()->polish(card);
        }

        const RecoveryStatus recStatus = r.status;
        const QString recSuggested = r.suggestedName;
        const QString recReason = r.reason;
        QPointer<StudioFileCard> safeCard(card);
        card->setOnContextMenu([this, safeCard, itemPath, allActionablePaths, recStatus, recSuggested, recReason](const QPoint &globalPos) {
            if (!safeCard) return;
            QMenu menu(this);
            QString actionDesc;
            if (!safeCard->isChecked()) {
                actionDesc = tr("Planned action: Skipped (unchecked)");
            } else if (recStatus == RecoveryStatus::WrongExtension) {
                actionDesc = tr("Planned action: Fix extension → %1").arg(recSuggested);
            } else if (recStatus == RecoveryStatus::Corrupt) {
                actionDesc = tr("Planned action: Move to Trash (Corrupt file)");
            } else {
                actionDesc = tr("Planned action: Move to Trash (Temp junk)");
            }
            QAction *actPlanned = menu.addAction(actionDesc);
            actPlanned->setEnabled(false);
            if (!recReason.isEmpty()) {
                QAction *actReason = menu.addAction(tr("Reason: %1").arg(recReason));
                actReason->setEnabled(false);
            }
            menu.addSeparator();
            menu.addAction(tr("Preview File"), this, [this, itemPath, allActionablePaths]() {
                if (!itemPath.isEmpty() && m_onPreviewFileRequested) {
                    m_onPreviewFileRequested(itemPath, allActionablePaths);
                }
            });
            menu.addAction(tr("Open Containing Folder"), this, [itemPath]() {
                const QString dir = QFileInfo(itemPath).absolutePath();
                if (!dir.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
            });
            menu.addAction(tr("Copy File Path"), this, [itemPath]() {
                if (QClipboard *cb = QGuiApplication::clipboard()) cb->setText(itemPath);
            });
            menu.addSeparator();
            menu.addAction(safeCard->isChecked() ? tr("Exclude from Action (Uncheck)") : tr("Include in Action (Check)"), this, [safeCard]() {
                if (safeCard && safeCard->checkBox()) safeCard->checkBox()->toggle();
            });
            menu.exec(globalPos);
        });

        m_recFlowLayout->addWidget(card);
        m_recCards.append(card);
        m_activeCards.insert(itemPath, card);
        batchThumbPaths.append(itemPath);
    }

    m_recRenderedCount = endIdx;

    const int remaining = m_recActionableItems.size() - m_recRenderedCount;
    if (remaining > 0 && m_recContainer) {
        if (auto *rootLay = qobject_cast<QVBoxLayout *>(m_recContainer->layout())) {
            m_btnRecLoadMore = new QPushButton(
                tr("Show More Issues (%1 remaining)").arg(remaining), m_recContainer);
            m_btnRecLoadMore->setObjectName(QStringLiteral("StudioSecondaryBtn"));
            m_btnRecLoadMore->setCursor(Qt::PointingHandCursor);
            m_btnRecLoadMore->setFixedHeight(34);
            connect(m_btnRecLoadMore, &QPushButton::clicked, this, &FolderStudioWidget::appendNextRecoveryBatch);
            // Insert before trailing stretch
            const int insertPos = qMax(0, rootLay->count() - 1);
            rootLay->insertWidget(insertPos, m_btnRecLoadMore, 0, Qt::AlignHCenter);
        }
    }

    m_recFlowLayout->invalidate();
    if (flowParent) flowParent->updateGeometry();
    if (m_recContainer) {
        m_recContainer->setUpdatesEnabled(true);
        m_recContainer->updateGeometry();
    }
    requestThumbnailsForPaths(batchThumbPaths);
}

void FolderStudioWidget::applyRecoveryRenames()
{
    if (m_isBusy) return;
    QList<MovePlanItem> plan;
    QSet<QString> reserved;
    for (const RecoveryItem &r : m_recActionableItems) {
        if (!m_recCheckedPaths.contains(r.path)) continue;
        if (r.status != RecoveryStatus::WrongExtension) continue;
        const QFileInfo fi(r.path);
        if (!r.suggestedName.isEmpty() && r.suggestedName != fi.fileName()) {
            // Disambiguate colliding suggested filenames within the same batch or existing files
            QString dest = fi.absolutePath() + QLatin1Char('/') + r.suggestedName;
            if (QFileInfo::exists(dest) || reserved.contains(dest)) {
                const QFileInfo destFi(dest);
                const QString stem = destFi.completeBaseName();
                const QString ext = destFi.suffix();
                for (int n = 1; n < 10000; ++n) {
                    const QString cand = ext.isEmpty()
                        ? QStringLiteral("%1/%2_%3").arg(fi.absolutePath(), stem).arg(n, 2, 10, QLatin1Char('0'))
                        : QStringLiteral("%1/%2_%3.%4").arg(fi.absolutePath(), stem).arg(n, 2, 10, QLatin1Char('0')).arg(ext);
                    if (!QFileInfo::exists(cand) && !reserved.contains(cand)) {
                        dest = cand;
                        break;
                    }
                }
            }
            reserved.insert(dest);
            MovePlanItem m;
            m.sourcePath = r.path;
            m.destPath = dest;
            m.reason = r.reason;
            plan.append(m);
        }
    }

    if (plan.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Nothing to Fix"),
            tr("No checked wrong-extension files require fixing."),
            FramelessDialog::MessageSeverity::Info);
        return;
    }

    if (!FramelessDialog::askConfirmation(
            this,
            tr("Apply Extension Fixes"),
            tr("Repair extensions for %1 file(s)?\nAn Undo rollback manifest will be saved automatically.").arg(plan.size()),
            tr("Apply Fixes"),
            tr("Cancel"),
            false)) {
        return;
    }

    int applied = 0;
    QStringList errors;
    FolderStudioEngine::executeMovePlan(plan, m_currentFolder, false, true, &applied, &errors);
    refreshUndoButtons();

    if (!errors.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Completed with Warnings"),
            tr("Repaired %1 file(s).\n\nErrors:\n%2").arg(applied).arg(errors.mid(0, 10).join(QLatin1Char('\n'))),
            FramelessDialog::MessageSeverity::Warning);
    } else {
        m_lblStatus->setText(tr("Repaired extensions for %1 file(s).").arg(applied));
    }

    invalidateOtherTabsAfterMutation(FolderStudioTool::Recovery);
    if (m_onFolderModified) m_onFolderModified();
    startRecoveryScan();
}

void FolderStudioWidget::trashRecoveryJunkAndCorrupt()
{
    if (m_isBusy) return;
    QStringList toTrash;
    for (const RecoveryItem &r : m_recActionableItems) {
        if (!m_recCheckedPaths.contains(r.path)) continue;
        if (r.status == RecoveryStatus::Junk || r.status == RecoveryStatus::Corrupt) {
            toTrash.append(r.path);
        }
    }

    if (toTrash.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("No Junk or Corrupt Items"),
            tr("No checked Junk or Corrupt files to move to Trash."),
            FramelessDialog::MessageSeverity::Info);
        return;
    }

    if (!FramelessDialog::askConfirmation(
            this,
            tr("Trash Junk & Corrupt Files"),
            tr("Move %1 checked Junk / Corrupt file(s) to the system Trash?").arg(toTrash.size()),
            tr("Move to Trash"),
            tr("Cancel"),
            true)) {
        return;
    }

    int trashed = 0;
    QStringList errors;
    FolderStudioEngine::trashItems(toTrash, &trashed, &errors);
    if (!errors.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Trash Completed with Warnings"),
            tr("Moved %1 Junk/Corrupt item(s) to Trash.\n\nErrors:\n%2")
                .arg(trashed)
                .arg(errors.mid(0, 10).join(QLatin1Char('\n'))),
            FramelessDialog::MessageSeverity::Warning);
    } else {
        m_lblStatus->setText(tr("Moved %1 Junk/Corrupt item(s) to Trash.").arg(trashed));
    }
    invalidateOtherTabsAfterMutation(FolderStudioTool::Recovery);
    if (m_onFolderModified) m_onFolderModified();
    startRecoveryScan();
}

// =============================================================================
// 3. BATCH RENAME & CLEANUP WORKFLOW
// =============================================================================

void FolderStudioWidget::updateRenameModeUi()
{
    if (!m_comboRenameMode || !m_renameModeStack) return;
    const int idx = m_comboRenameMode->currentIndex();
    m_renameModeStack->setCurrentIndex(qBound(0, idx, m_renameModeStack->count() - 1));
    const auto mode = static_cast<RenameMode>(m_comboRenameMode->currentData().toInt());
    m_renameModeStack->setFixedHeight(mode == RenameMode::CustomPattern ? 62 : 32);
}

void FolderStudioWidget::updateRenameTokenChips()
{
    if (!m_renameChipRow || !m_renameChipContainer || !m_comboRenameCategory) return;

    while (QLayoutItem *item = m_renameChipRow->takeAt(0)) {
        if (QWidget *w = item->widget()) w->deleteLater();
        delete item;
    }

    auto *lbl = new QLabel(tr("Available tags:"), m_renameChipContainer);
    m_renameChipRow->addWidget(lbl);

    const auto filter = static_cast<RenameCategoryFilter>(m_comboRenameCategory->currentData().toInt());
    QStringList tokens;
    switch (filter) {
    case RenameCategoryFilter::Images:
        tokens = {QStringLiteral("{name}"), QStringLiteral("{date}"), QStringLiteral("{camera}"),
                  QStringLiteral("{counter}"), QStringLiteral("{counter:03}")};
        break;
    case RenameCategoryFilter::Documents:
        tokens = {QStringLiteral("{name}"), QStringLiteral("{title}"), QStringLiteral("{date}"),
                  QStringLiteral("{counter}"), QStringLiteral("{counter:03}")};
        break;
    case RenameCategoryFilter::AllFiles:
    case RenameCategoryFilter::Media:
    case RenameCategoryFilter::Audio:
    case RenameCategoryFilter::Video:
    case RenameCategoryFilter::Archives:
    case RenameCategoryFilter::Other:
        tokens = {QStringLiteral("{name}"), QStringLiteral("{date}"), QStringLiteral("{type}"),
                  QStringLiteral("{counter}"), QStringLiteral("{counter:03}")};
        break;
    }

    for (const QString &tok : tokens) {
        auto *chip = new QPushButton(tok, m_renameChipContainer);
        chip->setObjectName(QStringLiteral("StudioChipBtn"));
        chip->setCursor(Qt::PointingHandCursor);
        chip->setFixedHeight(24);
        connect(chip, &QPushButton::clicked, this, [this, tok]() {
            if (m_editRenamePattern) {
                m_editRenamePattern->insert(tok);
                m_editRenamePattern->setFocus();
            }
        });
        m_renameChipRow->addWidget(chip);
    }
    m_renameChipRow->addStretch(1);
}

void FolderStudioWidget::setAllRenameRowsChecked(bool checked)
{
    if (!m_tableRename) return;
    m_tableRename->setUpdatesEnabled(false);
    m_tableRename->blockSignals(true);
    const Qt::CheckState state = checked ? Qt::Checked : Qt::Unchecked;
    for (int row = 0; row < m_tableRename->rowCount(); ++row) {
        if (QTableWidgetItem *item = m_tableRename->item(row, 0)) {
            item->setCheckState(state);
        }
    }
    m_tableRename->blockSignals(false);
    m_tableRename->setUpdatesEnabled(true);
    updateRenameApplyButtonState();
}

void FolderStudioWidget::scheduleBatchRenamePreview()
{
    if (m_activeTool != FolderStudioTool::BatchTools) return;
    if (m_currentFolder.isEmpty() || !FolderStudioEngine::isAllowedStudioFolder(m_currentFolder)) return;
    // Disable Apply immediately while the debounced preview is dirty so stale plans can never be applied
    if (m_btnRenameApply) m_btnRenameApply->setEnabled(false);
    if (m_renameDebounceTimer) m_renameDebounceTimer->start();
}

void FolderStudioWidget::startBatchRenamePreview()
{
    if (m_currentFolder.isEmpty() || !FolderStudioEngine::isAllowedStudioFolder(m_currentFolder)) return;
    if (m_renameCancelFlag) m_renameCancelFlag->store(true, std::memory_order_relaxed);

    BatchRenameOptions opts;
    opts.categoryFilter = static_cast<RenameCategoryFilter>(m_comboRenameCategory->currentData().toInt());
    opts.mode = static_cast<RenameMode>(m_comboRenameMode->currentData().toInt());
    opts.recursive = m_chkRenameRecursive->isChecked();

    opts.baseName = m_editRenameBaseName->text().trimmed();
    opts.separator = m_comboRenameSep->currentData().toString();
    opts.numberStyle = static_cast<RenameNumberStyle>(m_comboRenameNumber->currentData().toInt());
    opts.datePosition = static_cast<RenameDatePosition>(m_comboRenameDatePos->currentData().toInt());
    opts.dateSource = static_cast<RenameDateSource>(m_comboRenameDateSrc->currentData().toInt());

    if (opts.mode == RenameMode::AddDate) {
        opts.datePosition = static_cast<RenameDatePosition>(m_comboAddDatePos->currentData().toInt());
        opts.separator = m_comboAddDateSep->currentData().toString();
        opts.dateSource = static_cast<RenameDateSource>(m_comboAddDateSrc->currentData().toInt());
    } else if (opts.mode == RenameMode::FindReplace) {
        opts.findText = m_editRenameFind->text();
        opts.replaceText = m_editRenameReplace->text();
        opts.useRegex = m_chkRenameRegex->isChecked();
        if (opts.useRegex && !opts.findText.isEmpty()) {
            const QRegularExpression rx(opts.findText);
            if (!rx.isValid()) {
                // Replace token so any cancelled prior worker cannot overwrite this regex error status
                m_renameCancelFlag = std::make_shared<std::atomic<bool>>(false);
                m_renamePreviewRunning = false;
                m_tableRename->setRowCount(0);
                m_renamePlan.clear();
                m_btnRenameApply->setEnabled(false);
                m_btnRenameApply->setText(tr("Apply Rename"));
                if (m_btnRenameSelectAll) m_btnRenameSelectAll->setEnabled(false);
                if (m_btnRenameDeselectAll) m_btnRenameDeselectAll->setEnabled(false);
                if (!m_isBusy) {
                    if (m_progressBar) m_progressBar->setVisible(false);
                    if (m_lblStatus) m_lblStatus->setText(tr("Invalid regex: %1").arg(rx.errorString()));
                }
                return;
            }
        }
    } else if (opts.mode == RenameMode::FormatCase) {
        opts.caseStyle = static_cast<RenameCaseStyle>(m_comboRenameCase->currentData().toInt());
    } else if (opts.mode == RenameMode::CustomPattern) {
        opts.pattern = m_editRenamePattern->text().trimmed();
    }

    m_renameCancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_renamePreviewRunning = true;
    auto cancel = m_renameCancelFlag;
    const QString folder = m_currentFolder;

    m_btnRenameApply->setEnabled(false);
    if (!m_isBusy) {
        if (m_progressBar) {
            m_progressBar->setVisible(true);
            m_progressBar->setRange(0, 0);
        }
        if (m_lblStatus) {
            m_lblStatus->setText(tr("Updating rename preview..."));
        }
    }

    auto alive = m_aliveFlag;
    FolderStudioWidget *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, folder, opts]() {
        QList<MovePlanItem> plan = FolderStudioEngine::planBatchRename(folder, opts, *cancel);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, plan]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_renameCancelFlag) return;
                rawSelf->m_renamePreviewRunning = false;
                if (cancel->load(std::memory_order_relaxed)) {
                    if (!rawSelf->m_isBusy) {
                        if (rawSelf->m_progressBar) rawSelf->m_progressBar->setVisible(false);
                        if (rawSelf->m_lblStatus) rawSelf->m_lblStatus->setText(tr("Batch rename preview cancelled."));
                    }
                    return;
                }
                rawSelf->populateBatchRenameTable(plan);
                if (!rawSelf->m_isBusy) {
                    if (rawSelf->m_progressBar) rawSelf->m_progressBar->setVisible(false);
                    if (rawSelf->m_activeTool == FolderStudioTool::BatchTools && rawSelf->m_lblStatus) {
                        rawSelf->m_lblStatus->setText(plan.isEmpty()
                            ? tr("No filenames would change with the current settings.")
                            : tr("%1 file(s) ready to rename • Double-click a row to preview").arg(plan.size()));
                    }
                }
            }, Qt::QueuedConnection);
        }
    });
}

void FolderStudioWidget::populateBatchRenameTable(const QList<MovePlanItem> &plan)
{
    m_renamePlan = plan;
    m_tableRename->setUpdatesEnabled(false);
    m_tableRename->blockSignals(true);
    m_tableRename->setRowCount(plan.size());
    for (int row = 0; row < plan.size(); ++row) {
        const MovePlanItem &m = plan.at(row);
        auto *origItem = new QTableWidgetItem(QFileInfo(m.sourcePath).fileName());
        origItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        origItem->setCheckState(Qt::Checked);
        origItem->setToolTip(tr("%1\nDouble-click to preview file").arg(relativeDisplayPath(m.sourcePath)));
        m_tableRename->setItem(row, 0, origItem);
        m_tableRename->setItem(row, 1, new QTableWidgetItem(QFileInfo(m.destPath).fileName()));
        m_tableRename->setItem(row, 2, new QTableWidgetItem(m.reason));
    }
    m_tableRename->blockSignals(false);
    m_tableRename->setUpdatesEnabled(true);
    const bool hasRows = !plan.isEmpty();
    m_btnRenameApply->setEnabled(hasRows && !m_isBusy);
    m_btnRenameApply->setText(hasRows ? tr("Apply Rename (%1)").arg(plan.size()) : tr("Apply Rename"));
    if (m_btnRenameSelectAll) m_btnRenameSelectAll->setEnabled(hasRows && !m_isBusy);
    if (m_btnRenameDeselectAll) m_btnRenameDeselectAll->setEnabled(hasRows && !m_isBusy);
    refreshUndoButtons();
}

void FolderStudioWidget::applyBatchRenamePlan()
{
    if (m_isBusy || m_renamePreviewRunning || m_renamePlan.isEmpty()) return;
    if (m_renameDebounceTimer && m_renameDebounceTimer->isActive()) {
        // Preview is still pending debounce; wait for fresh plan before applying
        return;
    }

    QList<MovePlanItem> selectedPlan;
    selectedPlan.reserve(m_renamePlan.size());
    for (int row = 0; row < m_renamePlan.size() && row < m_tableRename->rowCount(); ++row) {
        if (const QTableWidgetItem *item = m_tableRename->item(row, 0)) {
            if (item->checkState() == Qt::Checked) {
                selectedPlan.append(m_renamePlan.at(row));
            }
        }
    }

    if (selectedPlan.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("No Files Selected"),
            tr("Check at least one file in the preview list to rename."),
            FramelessDialog::MessageSeverity::Info);
        return;
    }

    if (!FramelessDialog::askConfirmation(
            this,
            tr("Apply Batch Rename"),
            tr("Rename %1 file(s)?\nAn Undo rollback manifest will be saved automatically.").arg(selectedPlan.size()),
            tr("Apply Rename"),
            tr("Cancel"),
            false)) {
        return;
    }

    int applied = 0;
    QStringList errors;
    FolderStudioEngine::executeMovePlan(selectedPlan, m_currentFolder, false, true, &applied, &errors);

    m_renamePlan.clear();
    m_tableRename->setRowCount(0);
    m_btnRenameApply->setEnabled(false);
    m_btnRenameApply->setText(tr("Apply Rename"));
    if (m_btnRenameSelectAll) m_btnRenameSelectAll->setEnabled(false);
    if (m_btnRenameDeselectAll) m_btnRenameDeselectAll->setEnabled(false);
    refreshUndoButtons();

    if (!errors.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Rename Completed with Warnings"),
            tr("Renamed %1 file(s).\n\nErrors:\n%2").arg(applied).arg(errors.mid(0, 10).join(QLatin1Char('\n'))),
            FramelessDialog::MessageSeverity::Warning);
    } else {
        m_lblStatus->setText(tr("Batch renamed %1 file(s).").arg(applied));
    }

    invalidateOtherTabsAfterMutation(FolderStudioTool::BatchTools);
    if (m_onFolderModified) m_onFolderModified();
    scheduleBatchRenamePreview();
}

void FolderStudioWidget::startCleanupScan()
{
    if (m_currentFolder.isEmpty() || m_isBusy) return;

    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    const QString folder = m_currentFolder;
    const bool recursive = m_chkCleanRecursive->isChecked();

    m_tableCleanup->setRowCount(0);
    m_cleanupItems.clear();
    m_btnCleanTrash->setEnabled(false);
    setBusy(true, tr("Scanning for empty folders, broken symlinks, 0-byte files, and temp junk..."));

    auto alive = m_aliveFlag;
    FolderStudioWidget *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, folder, recursive]() {
        QList<CleanupItem> items = FolderStudioEngine::scanCleanup(folder, recursive, *cancel);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, items]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                if (cancel->load(std::memory_order_relaxed)) {
                    rawSelf->setBusy(false, tr("Cleanup scan cancelled."));
                    return;
                }
                rawSelf->populateCleanupTable(items);
                const QString statusMsg = (rawSelf->m_activeTool == FolderStudioTool::Recovery)
                    ? (items.isEmpty()
                        ? tr("Folder is clean — no empty directories or junk found.")
                        : tr("Found %1 cleanup candidate(s).").arg(items.size()))
                    : tr("Ready");
                rawSelf->setBusy(false, statusMsg);
            }, Qt::QueuedConnection);
        }
    });
}

void FolderStudioWidget::populateCleanupTable(const QList<CleanupItem> &items)
{
    m_cleanupItems = items;
    m_tableCleanup->setUpdatesEnabled(false);
    m_tableCleanup->blockSignals(true);
    m_tableCleanup->setRowCount(items.size());

    auto kindStr = [this](CleanupKind k) -> QString {
        switch (k) {
        case CleanupKind::EmptyDir:      return tr("Empty Folder");
        case CleanupKind::BrokenSymlink: return tr("Broken Symlink");
        case CleanupKind::ZeroByteFile:  return tr("0-Byte File");
        case CleanupKind::TempJunk:      return tr("OS / Temp Junk");
        }
        return QString();
    };

    for (int row = 0; row < items.size(); ++row) {
        const CleanupItem &c = items.at(row);
        auto *kindItem = new QTableWidgetItem(kindStr(c.kind));
        kindItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        kindItem->setCheckState(Qt::Checked);
        m_tableCleanup->setItem(row, 0, kindItem);
        m_tableCleanup->setItem(row, 1, new QTableWidgetItem(relativeDisplayPath(c.path)));
        m_tableCleanup->setItem(row, 2, new QTableWidgetItem(c.kind == CleanupKind::EmptyDir ? QStringLiteral("—") : FolderStudioEngine::formatBytes(c.sizeBytes)));
    }
    m_tableCleanup->blockSignals(false);
    m_tableCleanup->setUpdatesEnabled(true);
    m_btnCleanTrash->setEnabled(!items.isEmpty());
}

void FolderStudioWidget::trashCheckedCleanupItems()
{
    if (m_isBusy) return;
    QStringList toTrash;
    for (int row = 0; row < m_cleanupItems.size(); ++row) {
        QTableWidgetItem *chk = m_tableCleanup->item(row, 0);
        if (chk && chk->checkState() == Qt::Checked) {
            toTrash.append(m_cleanupItems.at(row).path);
        }
    }

    if (toTrash.isEmpty()) return;

    if (!FramelessDialog::askConfirmation(
            this,
            tr("Clean Checked Items"),
            tr("Move %1 checked cleanup item(s) to the system Trash?").arg(toTrash.size()),
            tr("Move to Trash"),
            tr("Cancel"),
            true)) {
        return;
    }

    int trashed = 0;
    QStringList errors;
    FolderStudioEngine::trashItems(toTrash, &trashed, &errors);
    if (!errors.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Cleanup Completed with Warnings"),
            tr("Cleaned %1 item(s) to Trash.\n\nErrors:\n%2")
                .arg(trashed)
                .arg(errors.mid(0, 10).join(QLatin1Char('\n'))),
            FramelessDialog::MessageSeverity::Warning);
    } else {
        m_lblStatus->setText(tr("Cleaned %1 item(s) to Trash.").arg(trashed));
    }
    invalidateOtherTabsAfterMutation(FolderStudioTool::Recovery);
    // Cleanup may also have trashed files shown in the sibling Integrity sub-tab
    m_recoveryItems.clear();
    m_recActionableItems.clear();
    clearRecoveryGallery();
    updateRecoveryActionButtons();
    if (m_onFolderModified) m_onFolderModified();
    startCleanupScan();
}

// =============================================================================
// SHARED UNDO, BUSY STATE & THEME
// =============================================================================

void FolderStudioWidget::invalidateOtherTabsAfterMutation(FolderStudioTool sourceTool)
{
    if (sourceTool != FolderStudioTool::Duplicates) {
        clearDuplicatesGallery();
        if (m_btnDupSelectRec) m_btnDupSelectRec->setEnabled(false);
    if (m_btnDupTrash) {
        m_btnDupTrash->setEnabled(false);
        m_btnDupTrash->setText(tr("Trash Checked Duplicates"));
    }
    }
    if (sourceTool != FolderStudioTool::Recovery) {
        m_recoveryItems.clear();
        m_recActionableItems.clear();
        clearRecoveryGallery();
        updateRecoveryActionButtons();
        m_cleanupItems.clear();
        if (m_tableCleanup) m_tableCleanup->setRowCount(0);
        updateCleanupTrashButtonState();
    }
    if (sourceTool != FolderStudioTool::BatchTools) {
        m_renamePlan.clear();
        if (m_tableRename) m_tableRename->setRowCount(0);
        updateRenameApplyButtonState();
    }
    if (sourceTool != FolderStudioTool::TreeOrganizer && m_organizeWizard) {
        m_needsWizardResetOnReenter = true;
    }
}

void FolderStudioWidget::updateRecoveryActionButtons()
{
    if (!m_btnRecFix && !m_btnRecTrash) return;
    bool hasFix = false;
    bool hasTrash = false;
    if (!m_isBusy) {
        for (const RecoveryItem &r : m_recActionableItems) {
            if (!m_recCheckedPaths.contains(r.path)) continue;
            if (r.status == RecoveryStatus::Corrupt || r.status == RecoveryStatus::Junk) {
                hasTrash = true;
            } else if (r.status == RecoveryStatus::WrongExtension) {
                hasFix = true;
            }
        }
    }
    if (m_btnRecFix) m_btnRecFix->setEnabled(hasFix);
    if (m_btnRecTrash) m_btnRecTrash->setEnabled(hasTrash);
}

void FolderStudioWidget::updateRenameApplyButtonState()
{
    if (!m_btnRenameApply || !m_tableRename) return;
    int checked = 0;
    const int rows = qMin(m_renamePlan.size(), m_tableRename->rowCount());
    for (int r = 0; r < rows; ++r) {
        if (const QTableWidgetItem *it = m_tableRename->item(r, 0)) {
            if (it->checkState() == Qt::Checked) ++checked;
        }
    }
    const bool pendingPreview = m_renamePreviewRunning || (m_renameDebounceTimer && m_renameDebounceTimer->isActive());
    m_btnRenameApply->setEnabled(!m_isBusy && !pendingPreview && checked > 0);
    m_btnRenameApply->setText(checked > 0 ? tr("Apply Rename (%1)").arg(checked) : tr("Apply Rename"));
    const bool hasRows = !m_renamePlan.isEmpty();
    if (m_btnRenameSelectAll) m_btnRenameSelectAll->setEnabled(!m_isBusy && hasRows);
    if (m_btnRenameDeselectAll) m_btnRenameDeselectAll->setEnabled(!m_isBusy && hasRows);
}

void FolderStudioWidget::updateCleanupTrashButtonState()
{
    if (!m_btnCleanTrash || !m_tableCleanup) return;
    int checked = 0;
    const int rows = qMin(m_cleanupItems.size(), m_tableCleanup->rowCount());
    for (int r = 0; r < rows; ++r) {
        if (const QTableWidgetItem *it = m_tableCleanup->item(r, 0)) {
            if (it->checkState() == Qt::Checked) ++checked;
        }
    }
    m_btnCleanTrash->setEnabled(!m_isBusy && checked > 0);
}

void FolderStudioWidget::triggerUndoLastOperation()
{
    if (!FolderStudioEngine::canUndoLastOperation(m_currentFolder)) return;

    if (!FramelessDialog::askConfirmation(
            this,
            tr("Undo Last Folder Operation"),
            tr("Revert the last move / organize / rename operation and restore original paths?"),
            tr("Undo"),
            tr("Cancel"),
            false)) {
        return;
    }

    int restored = 0;
    QStringList errors;
    FolderStudioEngine::undoLastOperation(&restored, &errors, m_currentFolder);

    // Clear stale plans and galleries whose file paths may have just been moved back
    clearDuplicatesGallery();
    clearRecoveryGallery();
    if (m_tableRename) m_tableRename->setRowCount(0);
    if (m_tableCleanup) m_tableCleanup->setRowCount(0);
    m_recoveryItems.clear();
    m_recActionableItems.clear();
    m_renamePlan.clear();
    m_cleanupItems.clear();
    if (m_btnDupSelectRec) m_btnDupSelectRec->setEnabled(false);
    if (m_btnDupTrash) {
        m_btnDupTrash->setEnabled(false);
        m_btnDupTrash->setText(tr("Trash Checked Duplicates"));
    }
    if (m_btnRecFix) m_btnRecFix->setEnabled(false);
    if (m_btnRecTrash) m_btnRecTrash->setEnabled(false);
    if (m_btnRenameApply) {
        m_btnRenameApply->setEnabled(false);
        m_btnRenameApply->setText(tr("Apply Rename"));
    }
    if (m_btnRenameSelectAll) m_btnRenameSelectAll->setEnabled(false);
    if (m_btnRenameDeselectAll) m_btnRenameDeselectAll->setEnabled(false);
    if (m_btnCleanTrash) m_btnCleanTrash->setEnabled(false);
    if (m_organizeWizard) m_needsWizardResetOnReenter = true;
    refreshUndoButtons();

    if (!errors.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Undo Completed with Warnings"),
            tr("Restored %1 file(s).\n\nErrors:\n%2").arg(restored).arg(errors.mid(0, 10).join(QLatin1Char('\n'))),
            FramelessDialog::MessageSeverity::Warning);
    } else {
        m_lblStatus->setText(tr("Undo complete: restored %1 file(s).").arg(restored));
    }

    if (m_onFolderModified) m_onFolderModified();
    if (m_activeTool == FolderStudioTool::BatchTools) {
        scheduleBatchRenamePreview();
    }
}

void FolderStudioWidget::refreshUndoButtons()
{
    const bool canUndo = !m_isBusy && FolderStudioEngine::canUndoLastOperation(m_currentFolder);
    if (m_btnRecUndo) m_btnRecUndo->setEnabled(canUndo);
    if (m_btnRenameUndo) m_btnRenameUndo->setEnabled(canUndo);
    if (m_organizeWizard) m_organizeWizard->refreshUndoState();
}

void FolderStudioWidget::setBusy(bool busy, const QString &statusText)
{
    m_isBusy = busy;
    if (m_progressBar) {
        m_progressBar->setVisible(busy);
        if (busy) m_progressBar->setRange(0, 0); // Indeterminate until first progress callback
    }
    if (m_btnCancelScan) m_btnCancelScan->setVisible(busy);
    if (m_lblStatus && !statusText.isEmpty()) m_lblStatus->setText(statusText);

    if (m_btnDupScan) m_btnDupScan->setEnabled(!busy);
    if (m_btnRecScan) m_btnRecScan->setEnabled(!busy);
    if (m_btnCleanScan) m_btnCleanScan->setEnabled(!busy);

    // Prevent destructive disk mutations while background workers are scanning
    if (busy) {
        if (m_btnDupSelectRec) m_btnDupSelectRec->setEnabled(false);
    if (m_btnDupTrash) {
        m_btnDupTrash->setEnabled(false);
        m_btnDupTrash->setText(tr("Trash Checked Duplicates"));
    }
        if (m_btnRecFix) m_btnRecFix->setEnabled(false);
        if (m_btnRecTrash) m_btnRecTrash->setEnabled(false);
        if (m_btnRenameApply) m_btnRenameApply->setEnabled(false);
        if (m_btnRenameSelectAll) m_btnRenameSelectAll->setEnabled(false);
        if (m_btnRenameDeselectAll) m_btnRenameDeselectAll->setEnabled(false);
        if (m_btnCleanTrash) m_btnCleanTrash->setEnabled(false);
    } else {
        if (m_btnDupSelectRec) {
            m_btnDupSelectRec->setEnabled(m_dupGallery && m_dupGallery->groupCount() > 0);
        }
        if (m_btnDupTrash) {
            const int cnt = m_dupGallery ? m_dupGallery->checkedCount() : 0;
            m_btnDupTrash->setEnabled(cnt > 0);
            m_btnDupTrash->setText(cnt > 0
                ? tr("Trash Checked (%1)").arg(cnt)
                : tr("Trash Checked Duplicates"));
        }
        updateRecoveryActionButtons();
        updateRenameApplyButtonState();
        updateCleanupTrashButtonState();
    }
    refreshUndoButtons();
}

QString FolderStudioWidget::relativeDisplayPath(const QString &fullPath) const
{
    if (m_currentFolder.isEmpty()) return fullPath;
    QDir root(m_currentFolder);
    const QString rel = root.relativeFilePath(fullPath);
    return rel.startsWith(QStringLiteral("..")) ? fullPath : rel;
}

void FolderStudioWidget::updateTheme()
{
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const int presetKey = static_cast<int>(preset);
    if (m_lastAppliedThemePreset == presetKey) {
        return;
    }
    m_lastAppliedThemePreset = presetKey;
    const bool isLight = !ThemeManager::isDark(preset);
    const bool isZinc = (preset == ThemePreset::ZincGray);

    const QString bg = isLight ? QStringLiteral("#eef1f5")
                               : (isZinc ? QStringLiteral("#494a4f") : QStringLiteral("#181a1f"));
    const QString cardBg = isLight ? QStringLiteral("#ffffff")
                                   : (isZinc ? QStringLiteral("#3c3d42") : QStringLiteral("#1e232e"));
    const QString altBg = isLight ? QStringLiteral("#f8fafc")
                                  : (isZinc ? QStringLiteral("#44454a") : QStringLiteral("#232936"));
    const QString border = isLight ? QStringLiteral("rgba(15, 23, 42, 0.12)")
                                   : (isZinc ? QStringLiteral("rgba(255, 255, 255, 0.18)") : QStringLiteral("rgba(255, 255, 255, 0.09)"));
    const QString text = isLight ? QStringLiteral("#0f172a") : QStringLiteral("#f1f5f9");
    const QString subText = isLight ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8");
    const QString inputBg = isLight ? QStringLiteral("#f1f5f9")
                                    : (isZinc ? QStringLiteral("#333438") : QStringLiteral("#141820"));
    const QString secBtnBg = isLight ? QStringLiteral("#e2e8f0")
                                     : (isZinc ? QStringLiteral("#56575e") : QStringLiteral("#283040"));
    const QString secBtnHover = isLight ? QStringLiteral("#cbd5e1")
                                        : (isZinc ? QStringLiteral("#63646c") : QStringLiteral("#334155"));

    const QString css = QStringLiteral(
        "QWidget#FolderStudioWidget { background-color: %1; color: %2; }"
        "QFrame#StudioStatusBanner, QFrame#StudioCard {"
        "   background-color: %3; border: 1px solid %4; border-radius: 12px;"
        "}"
        "QLabel { color: %2; background: transparent; border: none; font-size: 12px; }"
        "QLabel#StudioContextLabel { font-weight: 700; color: #38bdf8; }"
        "QLabel#StudioHintLabel { color: %5; font-size: 11.5px; }"
        "QCheckBox { color: %2; background: transparent; spacing: 7px; font-size: 12px; }"
        "QCheckBox::indicator { width: 16px; height: 16px; border-radius: 4px; border: 1.5px solid %5; background-color: %6; }"
        "QCheckBox::indicator:hover { border-color: #38bdf8; }"
        "QCheckBox::indicator:checked { background-color: #2563eb; border-color: #38bdf8; }"
        "QPushButton#StudioFilterChip {"
        "   background-color: %6; color: %2; border: 1px solid %4; border-radius: 13px; padding: 2px 13px; font-size: 11.5px; font-weight: 500;"
        "}"
        "QPushButton#StudioFilterChip:hover { border-color: #38bdf8; }"
        "QPushButton#StudioFilterChip:checked { background-color: rgba(56, 189, 248, 0.20); color: #38bdf8; border: 1.5px solid #38bdf8; font-weight: 700; }"
        "QPushButton#StudioCategoryCard {"
        "   background-color: %3; color: %2; border: 1.5px solid %4; border-radius: 16px; padding: 0px;"
        "}"
        "QPushButton#StudioCategoryCard:hover { background-color: %9; border: 1.5px solid #38bdf8; }"
        "QPushButton#StudioCategoryCard:pressed { background-color: rgba(56, 189, 248, 0.14); border: 1.5px solid #38bdf8; }"
        "QLabel#StudioHeroTitle { font-size: 20px; font-weight: 700; color: %2; }"
        "QLabel#StudioHeroSub { font-size: 12.5px; color: %5; }"
        "QLabel#StudioCatCardTitle { font-size: 14px; font-weight: 700; color: %2; }"
        "QLabel#StudioCatCardStats { font-size: 12px; font-weight: 600; color: %5; }"
        "QLabel#StudioCatCardStats[hovered=\"true\"] { color: #38bdf8; }"
        "QLabel#StudioCatCardExts { font-size: 10.5px; color: %5; }"
        "QFrame#StudioDivider { background-color: %4; border: none; max-height: 1px; }"
        "QLabel#StudioPathPill { background-color: %6; color: %2; border: 1px solid %4; border-radius: 8px; padding: 5px 10px; font-size: 11.5px; }"
        "QLineEdit, QSpinBox, QComboBox {"
        "   background-color: %6; color: %2; border: 1px solid %4; border-radius: 8px; padding: 3px 10px; font-size: 12px;"
        "}"
        "QLineEdit:focus, QSpinBox:focus, QComboBox:focus { border-color: #38bdf8; }"
        "QComboBox::drop-down { border: none; width: 24px; }"
        "QComboBox QAbstractItemView {"
        "   background-color: %3; color: %2; border: 1px solid %4; selection-background-color: #0284c7; selection-color: #ffffff; outline: none;"
        "}"
        "QPushButton#StudioPrimaryBtn {"
        "   background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #38bdf8, stop:1 #2563eb);"
        "   color: #ffffff; border: none; border-radius: 9px; padding: 0px 14px; font-weight: 600; font-size: 12px;"
        "}"
        "QPushButton#StudioPrimaryBtn:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #7dd3fc, stop:1 #3b82f6); }"
        "QPushButton#StudioPrimaryBtn:disabled { background: %7; color: %5; }"
        "QPushButton#StudioSuccessBtn {"
        "   background-color: #16a34a; color: #ffffff; border: none; border-radius: 9px; padding: 0px 14px; font-weight: 600; font-size: 12px;"
        "}"
        "QPushButton#StudioSuccessBtn:hover { background-color: #22c55e; }"
        "QPushButton#StudioSuccessBtn:disabled { background-color: %7; color: %5; }"
        "QPushButton#StudioDangerBtn {"
        "   background-color: rgba(239, 68, 68, 0.16); color: #ef4444; border: 1px solid rgba(239, 68, 68, 0.35);"
        "   border-radius: 9px; padding: 0px 13px; font-weight: 600; font-size: 12px;"
        "}"
        "QPushButton#StudioDangerBtn:hover { background-color: #ef4444; color: #ffffff; }"
        "QPushButton#StudioDangerBtn:disabled { background-color: %7; color: %5; border-color: %4; }"
        "QPushButton#StudioSecondaryBtn, QPushButton#StudioChipBtn {"
        "   background-color: %7; color: %2; border: 1px solid %4; border-radius: 8px; padding: 0px 12px; font-weight: 600; font-size: 11.5px;"
        "}"
        "QPushButton#StudioSecondaryBtn:hover, QPushButton#StudioChipBtn:hover { background-color: %8; }"
        "QPushButton#StudioSecondaryBtn:disabled { color: %5; }"
        "QPushButton#StudioIconBtn {"
        "   background-color: %7; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0px;"
        "}"
        "QPushButton#StudioIconBtn:hover { background-color: %8; border-color: rgba(56, 189, 248, 0.55); }"
        "QPushButton#StudioIconBtn[tone=\"danger\"] {"
        "   background-color: rgba(244, 63, 94, 0.14); border-color: rgba(244, 63, 94, 0.36);"
        "}"
        "QPushButton#StudioIconBtn[tone=\"danger\"]:hover {"
        "   background-color: rgba(244, 63, 94, 0.26); border-color: rgba(244, 63, 94, 0.65);"
        "}"
        "QPushButton#StudioIconBtn:disabled { opacity: 0.45; }"
        "QPushButton#StudioMicroPill {"
        "   background-color: %7; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0px 9px; font-weight: 600; font-size: 11px;"
        "}"
        "QPushButton#StudioMicroPill:hover { background-color: %8; border-color: rgba(56, 189, 248, 0.55); }"
        "QPushButton#StudioMicroPill[tone=\"accent\"] {"
        "   background-color: rgba(56, 189, 248, 0.14); color: #38bdf8; border-color: rgba(56, 189, 248, 0.38);"
        "}"
        "QPushButton#StudioMicroPill[tone=\"accent\"]:hover {"
        "   background-color: rgba(56, 189, 248, 0.24); border-color: rgba(56, 189, 248, 0.65);"
        "}"
        "QPushButton#StudioMicroPill[tone=\"teal\"] {"
        "   background-color: rgba(45, 212, 191, 0.14); color: #2dd4bf; border-color: rgba(45, 212, 191, 0.38);"
        "}"
        "QPushButton#StudioMicroPill[tone=\"teal\"]:hover {"
        "   background-color: rgba(45, 212, 191, 0.24); border-color: rgba(45, 212, 191, 0.65);"
        "}"
        "QTreeWidget, QTableWidget {"
        "   background-color: %3; alternate-background-color: %9; color: %2;"
        "   border: 1px solid %4; border-radius: 12px; gridline-color: %4; outline: none; font-size: 12px;"
        "}"
        "QListWidget#StudioWizardGallery {"
        "   background-color: %3; color: %2; border: 1px solid %4; border-radius: 12px; outline: none; padding: 6px;"
        "}"
        "QListWidget#StudioGroupsList {"
        "   background: transparent; color: %2; border: none; outline: none; padding: 0px;"
        "}"
        "QListWidget#StudioGroupsList::item {"
        "   background-color: %9; color: %2; border: 1px solid %4; border-radius: 9px;"
        "   padding: 6px 8px; margin: 0px 2px 3px 0px;"
        "}"
        "QListWidget#StudioGroupsList::item:hover {"
        "   background-color: %7; border-color: rgba(56, 189, 248, 0.55);"
        "}"
        "QListWidget#StudioGroupsList::item:selected {"
        "   background-color: rgba(56, 189, 248, 0.16); color: %2; border: 1.5px solid #38bdf8;"
        "}"
        "QLabel#StudioWarnBanner {"
        "   background-color: rgba(245, 158, 11, 0.14); color: #f59e0b; border: 1px solid rgba(245, 158, 11, 0.38);"
        "   border-radius: 8px; padding: 5px 10px; font-size: 11.5px; font-weight: 600;"
        "}"
        "QScrollArea#StudioGalleryScroll, QScrollArea#StudioGalleryScroll > QWidget, QScrollArea#StudioGalleryScroll > QWidget > QWidget, QWidget#StudioGalleryCanvas, QWidget#StudioGroupCardsHost {"
        "   background: transparent; border: none;"
        "}"
        "QFrame#StudioGroupCard {"
        "   background-color: %3; border: 1px solid %4; border-radius: 14px;"
        "}"
        "QLabel#StudioKindPill {"
        "   background-color: rgba(56, 189, 248, 0.16); color: #38bdf8; border: 1px solid rgba(56, 189, 248, 0.32);"
        "   border-radius: 6px; padding: 2px 8px; font-weight: 700; font-size: 11px;"
        "}"
        "QLabel#StudioGroupTitle { font-weight: 700; font-size: 13px; color: %2; }"
        "QLabel#StudioGroupMeta { font-size: 11.5px; color: %5; }"
        "QFrame#StudioFileCard {"
        "   background-color: %9; border: 1.5px solid %4; border-radius: 12px;"
        "}"
        "QFrame#StudioFileCard:hover {"
        "   border-color: #38bdf8;"
        "}"
        "QFrame#StudioFileCard[cardChecked=\"true\"] {"
        "   border-color: rgba(239, 68, 68, 0.75);"
        "}"
        "QFrame#StudioFileCard[cardAction=\"rename\"][cardChecked=\"true\"] {"
        "   border-color: rgba(56, 189, 248, 0.85);"
        "}"
        "QFrame#StudioFileCard[cardTone=\"keep\"][cardChecked=\"false\"] {"
        "   border-color: rgba(34, 197, 94, 0.55);"
        "}"
        "QLabel#StudioThumbBox {"
        "   background-color: %6; border: 1px solid %4; border-radius: 8px; color: %5; font-weight: 700; font-size: 12px;"
        "}"
        "QLabel#StudioBadgePill {"
        "   border-radius: 6px; padding: 2px 7px; font-weight: 700; font-size: 10.5px;"
        "}"
        "QLabel#StudioBadgePill[tone=\"keep\"] {"
        "   background-color: rgba(34, 197, 94, 0.16); color: #22c55e; border: 1px solid rgba(34, 197, 94, 0.35);"
        "}"
        "QLabel#StudioBadgePill[tone=\"danger\"] {"
        "   background-color: rgba(239, 68, 68, 0.16); color: #ef4444; border: 1px solid rgba(239, 68, 68, 0.35);"
        "}"
        "QLabel#StudioBadgePill[tone=\"warn\"] {"
        "   background-color: rgba(245, 158, 11, 0.16); color: #f59e0b; border: 1px solid rgba(245, 158, 11, 0.35);"
        "}"
        "QLabel#StudioBadgePill[tone=\"neutral\"] {"
        "   background-color: %7; color: %5; border: 1px solid %4;"
        "}"
        "QLabel#StudioCardTitle { font-weight: 600; font-size: 11.5px; color: %2; }"
        "QLabel#StudioCardMeta { font-size: 10.5px; color: %5; }"
        "QLabel#StudioCardSub { font-size: 10.5px; color: #38bdf8; }"
        "QLabel#StudioEmptyHint { color: %5; font-size: 13px; padding: 36px 24px; }"
        "QHeaderView::section {"
        "   background-color: %6; color: %5; border: none; border-bottom: 1px solid %4; padding: 6px 8px; font-weight: 600; font-size: 11.5px;"
        "}"
        "QTabWidget::pane { border: 1px solid %4; border-radius: 12px; background-color: %1; top: -1px; }"
        "QTabBar::tab {"
        "   background-color: %7; color: %5; border: 1px solid %4; border-bottom: none;"
        "   border-top-left-radius: 8px; border-top-right-radius: 8px; padding: 6px 16px; margin-right: 4px; font-weight: 600; font-size: 12px;"
        "}"
        "QTabBar::tab:selected { background-color: %3; color: %2; }"
        "QProgressBar { background-color: %6; border: none; border-radius: 5px; }"
        "QProgressBar::chunk { background-color: #38bdf8; border-radius: 5px; }"
        "QProgressBar#StudioInlineProgress { background-color: %6; border: 1px solid %4; border-radius: 4px; }"
        "QProgressBar#StudioInlineProgress::chunk { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #38bdf8, stop:1 #2563eb); border-radius: 3px; }"
        "QPushButton#StudioInlineCancelBtn { background-color: transparent; border: 1px solid transparent; border-radius: 6px; padding: 0px; }"
        "QPushButton#StudioInlineCancelBtn:hover { background-color: rgba(239, 68, 68, 0.14); border-color: rgba(239, 68, 68, 0.35); }"
    ).arg(bg, text, cardBg, border, subText, inputBg, secBtnBg, secBtnHover, altBg);

    setStyleSheet(css + ThemeManager::scrollBarStyleSheet(preset));
    if (m_organizeWizard) m_organizeWizard->updateTheme();
}
