/**
 * @file folder_organize_wizard.h
 * @brief Guided Folder Organize Wizard hosted inside FolderStudioWidget.
 *
 * Streamlined, human-centric workflow:
 * 1. Macro-categories (none pre-selected) → click to reveal dynamic Subcategories
 * 2. Unified Preview & Save:
 *    - Single clean top toolbar (How to organize, collapsible Filters, Duplicates badge, Thumbnails/Trash)
 *    - Scrollable left sidebar: automatic Photo Events (clustered by >2-day gaps + top location) for Images,
 *      or destination folders for grouped modes (Year, Year/Month, Format, Size, Artist), swapping cleanly
 *      with the collapsible Filters drawer when opened
 *    - Full-height BubezView gallery-style thumbnails with per-card & batch Trash and real viewer preview
 *    - Continuous event-by-event moving: moving a selected event/subset stays in Organize on the remaining files
 * 3. Shared StudioDuplicatesGallery (opened on demand when duplicates or destination conflicts exist)
 * 4. Final Summary (read-only remaining files + safe cleanup of empty dirs/broken links/temp junk)
 */

#pragma once

#include "folder_studio_engine.h"

#include <QWidget>
#include <QStackedWidget>
#include <QScrollArea>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QTableWidget>
#include <QProgressBar>
#include <QTimer>
#include <QHash>
#include <QSet>
#include <QPixmap>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

class StudioDuplicatesGallery;
class FolderSavePlannerPage;
class QVBoxLayout;
class QHBoxLayout;
class QGridLayout;

/**
 * @class FolderOrganizeWizard
 * @brief Stateful guided workflow for organizing, deduplicating, and cleaning folders.
 */
class FolderOrganizeWizard : public QWidget {
    Q_OBJECT

public:
    /**
     * @brief Constructs the guided Folder Organize Wizard.
     * @param parent Optional parent widget.
     */
    explicit FolderOrganizeWizard(QWidget *parent = nullptr);
    ~FolderOrganizeWizard() override;

    /** @brief Sets the target folder and resets the wizard to Page 0 (async inventory scan). */
    void setTargetFolder(const QString &folderPath);

    /** @brief Returns true if the wizard has no valid inventory for @p canonicalFolder or needs a fresh scan. */
    bool needsInventoryRefresh(const QString &canonicalFolder) const;

    /** @brief Cancels any in-flight background scans or lazy thumbnail workers. */
    void cancelOperations();

    /** @brief Registers a callback invoked whenever files on disk are moved or trashed. */
    void setOnFolderModified(std::function<void()> cb);

    /** @brief Registers the preview callback (opens BubezView's main viewer in clean Studio Preview Mode). */
    void setOnPreviewFileRequested(std::function<void(const QString &, const QStringList &)> cb);

    /** @brief Registers a callback reporting background busy state and status text. */
    void setOnStatusChanged(std::function<void(bool busy, const QString &text)> cb);

    /** @brief Registers a callback to exit Edit Mode and open a destination or parent folder in BubezView. */
    void setOnOpenFolderRequested(std::function<void(const QString &)> cb);

    /** @brief Updates the Undo button enabled state from the studio engine. */
    void refreshUndoState();

    /**
     * @brief Prunes an externally trashed file from the active wizard state and refreshes the active page.
     * @param filePath Absolute path of the removed file.
     */
    void notifyFileRemoved(const QString &filePath);

    /**
     * @brief Clears cached thumbnails and reloads visible cards from disk (e.g. after rotating in full-screen preview).
     */
    void invalidateThumbnailCacheAndReload();

    /** @brief Re-applies theme-aware Duotone vector icons across all wizard controls. */
    void updateTheme();

private:
    /** @brief Lightweight summary computed per macro-category during inventory scan. */
    struct CategorySummary {
        int count = 0;         ///< Total number of files in the category
        qint64 totalBytes = 0; ///< Combined file size in bytes
        QString extSummary;    ///< Human-readable top extensions list (e.g. ".PNG (11), .JPG (4)")
    };

    /** @brief Grouping view mode for the left sidebar when organizing Images. */
    enum class PhotoGroupView {
        Events = 0,   ///< Auto-clustered photo events (>2-day date gaps)
        Location = 1, ///< Grouped by resolved city/location
        Camera = 2,   ///< Grouped by camera/device EXIF model
        Size = 3,     ///< Grouped by file size tier
        Folder = 4    ///< Grouped by source subfolder
    };

    /** @brief Grouping view mode for the left sidebar when organizing Audio / Music. */
    enum class AudioGroupView {
        Folder = 0,         ///< 1-to-1 physical folder view showing all tracks + every extra file inside each folder
        AlbumsAndOther = 1, ///< Folder-aware Albums, Untagged Folders, Singles & Recordings
        Artist = 2,         ///< Grouped by album artist / artist
        Year = 3,           ///< Grouped by release year
        Format = 4,         ///< Grouped by audio format (FLAC, MP3, M4A, etc.)
        Size = 5            ///< Grouped by file size tier
    };

    /** @brief Grouping view mode for the left sidebar when organizing Documents, Video, or Archives. */
    enum class GenericGroupView {
        Primary = 0, ///< Category default: Type (Documents), Year/Month (Video), Format (Archives)
        Year = 1,    ///< Grouped by year (internal PDF/metadata date or mtime)
        Format = 2,  ///< Grouped by file extension/format
        Folder = 3,  ///< Grouped by source subfolder
        Size = 4     ///< Grouped by file size tier
    };

    /** @brief Unified group cluster for Documents, Video, and Archives in Page 1. */
    struct GenericGroupCluster {
        QString id;        ///< Unique cluster key
        QString icon;      ///< Display icon
        QString label;     ///< Human-readable group title
        QStringList paths; ///< Ordered absolute file paths belonging to this group
    };

    /** @brief Auto-clustered photo group (event by date, location, camera, or size tier). */
    struct PhotoEventCluster {
        QString id;           ///< Unique cluster key
        QString label;        ///< Display label (e.g. "12–15 ago 2024\nAmpezzo (IT)")
        QDate startDate;      ///< First capture date in this group (valid in Events mode)
        QDate endDate;        ///< Last capture date in this group (valid in Events mode)
        QString topLocation;  ///< Most frequent / target city/location in this group
        QStringList paths;    ///< File paths belonging to this group
    };

    void setupUi();
    QWidget *buildStep1CategoryPage();
    QWidget *buildStep2OrganizePage();
    QWidget *buildStep3DuplicatesPage();
    QWidget *buildStep4SummaryPage();

    void startInventoryScan();
    void onInventoryReady(const QHash<int, QStringList> &grouped, const QHash<int, CategorySummary> &summaries);
    void onMacroCategoryClicked(RenameCategoryFilter cat);
    void rebuildSubcategoryChips(RenameCategoryFilter cat, bool selectAllByDefault = false);
    void updateCategorySelectionControls();
    void startCategoryQueue();
    void syncTopBarForPage(int pageIndex);
    void applyThemeIcons();

    void enterOrganizePage();
    void rebuildPhotoEvents();
    /** @brief Rebuilds folder-aware audio groups (Albums/FolderGroups/Singles/Recordings or Artist/Year/Format/Size). */
    void rebuildAudioGroups();
    /** @brief Rebuilds unified groups for Documents, Video, or Archives according to m_genericGroupView. */
    void rebuildGenericGroups();
    /** @brief Returns true when the active category uses GenericGroupCluster (Documents, Video, Archives). */
    bool usesGenericSidebarCategory() const;
    /** @brief Populates m_comboSidebarView items for the active category. */
    void syncSidebarViewCombo();
    /** @brief Returns true if a non-empty sidebar search filter query is currently active. */
    bool isSidebarSearchActive() const;
    /** @brief Returns the subset of m_activeWorkingFiles matching the active sidebar search (or all when empty). */
    QSet<QString> filteredWorkingFileSet() const;
    /** @brief Builds a lowercase in-memory searchable corpus (filename, folder, tags, EXIF city/camera/date) for @p r. */
    QString buildSearchCorpusForRecord(const WizardFileRecord &r) const;
    /** @brief Evaluates whether @p path (with optional metadata @p rec) matches the current sidebar search query. */
    bool matchesSidebarSearch(const QString &path, const WizardFileRecord *rec) const;
    /** @brief Rebuilds groups and gallery after the sidebar search text or Deep toggle changes. */
    void onSidebarSearchChanged();
    /** @brief Runs asynchronous deep-content matching (PDF/TXT/Archive/EXIF) on non-filename matches. */
    void triggerAsyncSidebarDeepSearch();
    /** @brief Resets sidebar search text, Deep toggle, and pending async deep-search state. */
    void resetSidebarSearch();
    void updateLeftSidebarVisibility();
    void refreshGroupModeOptions();
    void scheduleRefreshPreview();
    void refreshGroupSavePreview();
    void populatePlanGallery(const QList<MovePlanItem> &plan);
    QList<MovePlanItem> visibleActivePlanItems() const;
    void updatePlanGallerySelectionControls();
    void updatePlanSummary();
    void trashWorkingFiles(const QStringList &paths);
    /** @brief Rotates a photo 90° clockwise losslessly (EXIF Orientation for JPEG/WebP, mtime-safe fallback for PNG/BMP). */
    void rotateWorkingPhoto(const QString &filePath);
    /** @brief City-only suggestion aggregated during a photo-by-photo Gemini AI scan (never includes exact landmarks). */
    struct SuggestedCityInfo {
        QString city;               ///< Municipality name (e.g. "Ampezzo").
        QString countryCode;        ///< 2-letter ISO country code (e.g. "IT").
        bool hasGps = false;        ///< True if municipality-center coordinates are available.
        double latitude = 0.0;      ///< Municipality-center latitude.
        double longitude = 0.0;     ///< Municipality-center longitude.
        int photoCount = 0;         ///< Number of photos recognized in this city during the scan.

        QString displayCity() const {
            if (city.isEmpty()) return QString();
            return countryCode.isEmpty() ? city : QStringLiteral("%1 (%2)").arg(city, countryCode);
        }
    };

    /** @brief Opens the Set Location dialog (Gemini AI recognition + offline GeoLocator search + Google Lens) to tag explicit, checked, or visible photos losslessly. */
    void openSetLocationDialog(const QStringList &explicitPaths = {});
    /** @brief Runs photo-by-photo Gemini AI recognition across @p targetPaths, saves recognized places losslessly, and opens the unrecognized review dialog at the end. */
    void runPhotoByPhotoGeminiScan(const QStringList &targetPaths);
    /** @brief Opens the end-of-scan review dialog showing unrecognized photos and suggesting the cities (without exact landmarks) found during the scan. */
    void openUnrecognizedPhotosLocationDialog(const QStringList &unrecognizedPaths,
                                              int recognizedCount,
                                              const QVector<SuggestedCityInfo> &suggestedCities);
    /** @brief Writes only Location/GPS metadata losslessly to @p paths (preserving capture dates and other fields). */
    void applyLocationToPhotos(const QStringList &paths, const QString &city, const QString &country,
                               const QString &landmark, bool hasGps, double lat, double lon);
    /** @brief Opens the Change Date / Move to Event dialog for the given photo paths (or checked photos if empty). */
    void openChangeDateEventDialog(const QStringList &explicitPaths = {});
    /** @brief Updates EXIF DateTimeOriginal (losslessly for JPEG/WebP) + file mtime (and optional event location) for @p paths. */
    void applyDateAndEventToPhotos(const QStringList &paths, const QDate &newDate,
                                   const QString &eventLocation = QString(),
                                   bool copyEventGps = false, double gpsLat = 0.0, double gpsLon = 0.0);
    /** @brief Event filter supporting direct sidebar and group-card drag-and-drop and responsive reflow. */
    bool eventFilter(QObject *watched, QEvent *event) override;
    /** @brief Returns true if drag-and-drop onto sidebar/group targets is supported for the active category and view mode. */
    bool isDropSupportedInCurrentView() const;
    /** @brief Returns true if dropping from @p sourceGroupId onto @p targetGroupId is valid in the active view. */
    bool canDropOnGroup(const QString &targetGroupId, const QString &sourceGroupId) const;
    /** @brief Highlights (or clears highlight on) the sidebar item currently hovered during a drag operation. */
    void setSidebarDropHighlight(QListWidgetItem *item);
    /** @brief Prompts for confirmation and applies the view-appropriate action for files dropped onto @p targetGroupId. */
    void handleGroupDrop(const QStringList &paths, const QString &targetGroupId);
    /** @brief Moves @p paths on disk into @p destFolder (collision-safe) and updates all in-memory wizard records. */
    void moveFilesToFolderOnDrop(const QStringList &paths, const QString &destFolder, const QString &destLabel);
    /** @brief Writes updated Audio tags (album, artist, or year) for @p paths on a worker thread and refreshes groups. */
    void applyAudioTagOnDrop(const QStringList &paths, const QString &fieldKind,
                             const QString &primaryValue,
                             const QString &extraAlbumArtist = QString(),
                             const QString &extraYear = QString());
    /** @brief Updates release year/date metadata for @p paths via ffmpeg on a worker thread and refreshes groups. */
    void applyVideoYearOnDrop(const QStringList &paths, const QString &targetYear, const QDate &targetDate);
    /** @brief Re-runs grouped section height reflow and lazy thumbnail loading when returning from the viewer. */
    void showEvent(QShowEvent *event) override;
    /** @brief Returns the active gallery list widget(s): either the flat gallery or all group section galleries. */
    QVector<QListWidget *> activeGalleryLists() const;
    /** @brief Returns the absolute paths of all currently checked cards across active gallery lists. */
    QStringList checkedGalleryPaths() const;
    /** @brief Safely removes and schedules deletion of all grouped photo section cards. */
    void clearGroupedPhotoSections();
    /** @brief Recomputes inner list heights in grouped view when viewport width changes. */
    void reflowGroupedSectionHeights();
    /** @brief Opens the unified AudioTagDialog (from core) for explicit, checked, or selected group tracks. */
    /**
     * @brief Opens AudioTagDialog for the given audio tracks (or current selection).
     * @param explicitPaths Optional explicit audio track paths to edit.
     * @param deferPreviewRefresh When true, defers asynchronous gallery rebuild after edits.
     * @param initialSection Optional tab index to focus on open (0=Info, 1=Files/Folder, 2=Tags, 3=Cover).
     * @param dialogParent Optional parent widget for modality/stacking (defaults to this wizard).
     * @param preStagedCoverPath Optional already-discovered cover image to pre-stage in the editor preview.
     * @param titlePrefix Optional prefix prepended to the editor dialog title (e.g. "[3/12 • Cover] ").
     * @return True if tags, cover art, or filenames were actually saved; false if cancelled.
     */
    bool openAudioTagEditor(const QStringList &explicitPaths = {},
                            bool deferPreviewRefresh = false,
                            int initialSection = -1,
                            QWidget *dialogParent = nullptr,
                            const QString &preStagedCoverPath = QString(),
                            const QString &titlePrefix = QString());
    /** @brief 1-click guided check for Audio Organize: jumps to Save Planner when all folders are ready, or highlights incomplete folders. */
    void runAutoOrganizeAudio();
    /** @brief Opens a lightweight Video Tags dialog with manual Wikipedia/Wikidata search and lossless ffmpeg writing. */
    void openVideoTagDialog(const QStringList &explicitPaths = {});
    /** @brief Re-scans metadata and refreshes audio groups/badges after AudioTagDialog writes changes to disk. */
    void refreshAudioAfterTagEdit(const QStringList &affectedPaths,
                                  const QString &renamedFrom = QString(),
                                  const QString &renamedTo = QString(),
                                  const QStringList &updatedSiblings = {},
                                  bool deferPreviewRefresh = false);
    /** @brief A single sub-block slice when a group card is subdivided locally by a secondary criterion. */
    struct SubgroupSlice {
        QString key;       ///< Stable subgroup key
        QString label;     ///< Human-readable sub-header label (including icon prefix)
        QStringList paths; ///< Ordered file paths inside this sub-block
    };

    /** @brief Returns the active subgroup mode for @p groupId (-1 when not subdivided). */
    int effectiveSubgroupModeForCard(const QString &groupId) const;
    /** @brief Returns available secondary grouping options for the active category (excluding the current primary view). */
    QList<QPair<int, QString>> availableSubgroupModes() const;
    /** @brief Partitions @p paths into ordered sub-blocks according to @p mode for the active category. */
    QVector<SubgroupSlice> splitPathsBySubgroup(const QStringList &paths, int mode,
                                                const QHash<QString, const WizardFileRecord *> &recByPath) const;
    /** @brief Creates the compact 26x24 icon-only Subdivide menu button for a group card header. */
    QPushButton *createCardSubgroupButton(QWidget *card, const QString &groupId,
                                          const QColor &neutralCol, const QColor &accentCol);
    /** @brief Toggles selection across all gallery lists belonging to @p groupId (including subdivided sub-blocks). */
    void toggleGroupSelection(const QString &groupId);
    /** @brief Clears all per-card and global secondary subdivision overrides. */
    void resetCardSubgroupModes();
    /** @brief Rebuilds the grouped photo cards container for "All Photos" view. */
    void populateGroupedPhotoSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                      const QSet<QString> &prevChecked);
    /** @brief Rebuilds the grouped audio album/folder cards container with Tag & Cover health badges. */
    void populateGroupedAudioSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                      const QSet<QString> &prevChecked);
    /** @brief Rebuilds the grouped section cards container for Documents, Video, or Archives. */
    void populateGroupedGenericSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                        const QSet<QString> &prevChecked);
    /** @brief Computes a clean human-readable folder name suggestion for the currently selected photo group(s). */
    QString suggestedFolderNameForSelection(const QStringList &explicitPaths = {},
                                            const QString &explicitGroupId = {}) const;
    /** @brief Opens Page 2 (Save Planner) for the currently selected event/group (or checked/explicit files). */
    void openSavePlannerStep(const QStringList &explicitPaths = {},
                             const QString &explicitGroupId = {});
    /** @brief Marks the selected group/files as done without moving, or closes the Organize session when finished. */
    void markSelectionDoneInSession();
    /** @brief Executes a confirmed move plan emitted by FolderSavePlannerPage. */
    void executePlannedMove(const QList<MovePlanItem> &plan,
                            const QString &baseDestFolder,
                            const QString &effectiveRootDir);
    void setWizardStatus(bool busy, const QString &text);

    void runBackgroundDuplicatesCheck();
    void openDuplicatesPage();
    void populateWizardDuplicatesTable(const QList<DuplicateGroup> &groups, bool updateSourceCache = true);
    void trashCheckedWizardDuplicates();

    void enterFinalSummaryStep();
    void runFinalSummaryScan();
    void trashCheckedFinalCleanup();
    void trashSourceFolder();
    void triggerUndo();

    /** @brief Opens the file in BubezView's main viewer (clean Studio Preview Mode). */
    void openPreviewForPath(const QString &filePath, const QStringList &contextPaths);

    void scheduleVisiblePlanThumbnails();
    void loadVisiblePlanThumbnails();

    void updateHeaderBreadcrumb();
    QString defaultSiblingDestRoot() const;
    QString categoryDisplayName(RenameCategoryFilter cat) const;
    QString relativeDisplayPath(const QString &fullPath) const;

    QString m_currentFolder;
    QString m_destRootFolder;
    QString m_lastSavedDestDir;
    QStringList m_remainingEntryPaths;
    bool m_skipTrashConfirmInSession = false;
    std::shared_ptr<std::atomic<bool>> m_aliveFlag;
    std::shared_ptr<std::atomic<bool>> m_cancelFlag;
    std::shared_ptr<std::atomic<bool>> m_dupCancelFlag;
    std::shared_ptr<std::atomic<uint64_t>> m_thumbGeneration;
    bool m_isBusy = false;

    std::function<void()> m_onFolderModified;
    std::function<void(const QString &, const QStringList &)> m_onPreviewFileRequested;
    std::function<void(bool, const QString &)> m_onStatusChanged;
    std::function<void(const QString &)> m_onOpenFolderRequested;

    QHash<int, QStringList> m_inventoryByCategory;
    int m_selectedMacroCategory = -1;
    QSet<QString> m_selectedSubcatKeys;
    QStringList m_activeSubcatFiles;
    RenameCategoryFilter m_activeCategory = RenameCategoryFilter::Images;
    QStringList m_activeCategoryAllFiles;
    QVector<WizardFileRecord> m_categoryRecords;
    QStringList m_activeWorkingFiles;
    PhotoGroupView m_photoGroupView = PhotoGroupView::Events;
    AudioGroupView m_audioGroupView = AudioGroupView::Folder;
    GenericGroupView m_genericGroupView = GenericGroupView::Primary;

    QVector<PhotoEventCluster> m_photoEvents;
    QSet<QString> m_selectedEventIds; ///< Empty = all events shown
    QVector<AudioGroupCluster> m_audioGroups;
    QSet<QString> m_selectedAudioGroupIds; ///< Empty = all audio groups shown
    QVector<GenericGroupCluster> m_genericGroups;
    QSet<QString> m_selectedGenericGroupIds; ///< Empty = all generic groups shown
    QList<DuplicateGroup> m_cachedDupGroups;
    QList<MovePlanItem> m_activePlan;
    QList<CleanupItem> m_finalCleanupItems;
    int m_totalOrganizedInSession = 0;

    QHash<QString, QPixmap> m_thumbCache;
    QPoint m_dragStartPos;
    QString m_dragSourcePath;
    QString m_dragSourceGroupId;
    QListWidget *m_dragSourceList = nullptr;
    QListWidgetItem *m_dragHoverSidebarItem = nullptr;
    QFrame *m_sidebarDropOverlay = nullptr;
    QTimer *m_thumbScrollTimer = nullptr;
    QTimer *m_planRefreshTimer = nullptr;

    // Shared unified top bar (single bar across all Organize steps + center status / inline progress)
    QFrame *m_topBarCard = nullptr;
    QWidget *m_topLeftSlots[5] = {};
    QWidget *m_topRightSlots[5] = {};
    QLabel *m_lblTopStatus = nullptr;
    QWidget *m_topProgressHost = nullptr;
    QLabel *m_lblTopProgress = nullptr;
    QProgressBar *m_topProgressBar = nullptr;
    QPushButton *m_btnTopCancel = nullptr;

    // Shared wizard controls and stacked pages
    QPushButton *m_btnReviewDuplicates = nullptr;
    QPushButton *m_btnRestart = nullptr;
    QStackedWidget *m_pages = nullptr;

    // Page 0: Macro-category soft cards (1-click direct entry into Step 2)
    QCheckBox *m_chkRecursive = nullptr;
    QLabel *m_lblInventoryHint = nullptr;
    QHBoxLayout *m_catRowTop = nullptr;
    QHBoxLayout *m_catRowBottom = nullptr;
    QPushButton *m_tileCatImages = nullptr;
    QPushButton *m_tileCatDocs = nullptr;
    QPushButton *m_tileCatAudio = nullptr;
    QPushButton *m_tileCatVideo = nullptr;
    QPushButton *m_tileCatArchives = nullptr;
    QPushButton *m_tileCatOther = nullptr;
    QFrame *m_subcatPanel = nullptr;
    QLabel *m_lblSubcatTitle = nullptr;
    QWidget *m_subcatChipsHost = nullptr;
    QPushButton *m_btnStartWizard = nullptr;

    // Page 1: Unified Preview & Save (scrollable left Groups sidebar + gallery)
    QPushButton *m_btnSetLocation = nullptr;
    QPushButton *m_btnChangeDate = nullptr;
    QPushButton *m_btnEditAudioTags = nullptr;
    QPushButton *m_btnAutoOrganizeAudio = nullptr;
    QPushButton *m_btnEditVideoTags = nullptr;
    QCheckBox *m_chkHideThumbs = nullptr;
    QPushButton *m_btnPlanSelectAll = nullptr;
    QPushButton *m_btnPlanTrashSelected = nullptr;

    // Scrollable left sidebar for Photo Groups (Events/Location/Camera/Size) or Destination Folders
    QFrame *m_groupsSidebar = nullptr;
    QComboBox *m_comboSidebarView = nullptr;
    QLineEdit *m_editSidebarSearch = nullptr;
    QPushButton *m_btnSidebarDeepSearch = nullptr;
    QTimer *m_sidebarSearchTimer = nullptr;
    QTimer *m_sidebarDeepTimer = nullptr;
    std::shared_ptr<std::atomic<quint64>> m_sidebarDeepGeneration;
    QSet<QString> m_sidebarDeepMatchedPaths;
    QSet<QString> m_sidebarDeepExcludedPaths;
    bool m_sidebarHasDeepResults = false;
    QCheckBox *m_chkAudioOnlyIssues = nullptr;
    QLabel *m_lblGroupsSidebarTitle = nullptr;
    QListWidget *m_groupsList = nullptr;

    QListWidget *m_planGallery = nullptr;
    QScrollArea *m_groupedScroll = nullptr;
    QWidget *m_groupedContainer = nullptr;
    QVBoxLayout *m_groupedLayout = nullptr;
    struct GroupSectionWidgets {
        QString groupId;
        QFrame *card = nullptr;
        QListWidget *list = nullptr;
    };
    QVector<GroupSectionWidgets> m_groupSections;
    QHash<QString, int> m_cardSubgroupMode; ///< Per-card secondary subdivision override (-1 = None)
    int m_globalSubgroupMode = -1;          ///< Optional global secondary subdivision applied to all cards (-1 = None)
    QPushButton *m_btnPlanBack = nullptr;
    QPushButton *m_btnPlanDone = nullptr;
    QPushButton *m_btnPlanApply = nullptr;

    // Page 2: Dedicated Save Planner (destination new/existing, subfolders, rename, live tree schema)
    FolderSavePlannerPage *m_savePlannerPage = nullptr;
    QStringList m_lastSavePlannerPaths;
    QString m_lastSavePlannerGroupId;
    int m_dupReturnPage = 1;

    // Page 2: Shared StudioDuplicatesGallery (opened on demand)
    QLabel *m_lblDupHeader = nullptr;
    QCheckBox *m_chkDupHideThumbs = nullptr;
    QPushButton *m_btnDupScan = nullptr;
    QPushButton *m_btnDupSelectRec = nullptr;
    QPushButton *m_btnDupTrash = nullptr;
    StudioDuplicatesGallery *m_dupGallery = nullptr;
    QPushButton *m_btnDupBack = nullptr;

    // Page 3: Final Summary, Remaining Files Inspector & Safe Cleanup
    QLabel *m_lblFinalSummary = nullptr;
    QLabel *m_lblRemainingFiles = nullptr;
    QPushButton *m_btnOpenDest = nullptr;
    QPushButton *m_btnOrganizeRemaining = nullptr;
    QPushButton *m_btnFinalUndo = nullptr;
    QPushButton *m_btnTrashSourceFolder = nullptr;
    QLabel *m_lblRemainingEmpty = nullptr;
    QTableWidget *m_tableRemaining = nullptr;
    QWidget *m_cleanupSection = nullptr;
    QTableWidget *m_tableFinalCleanup = nullptr;
    QPushButton *m_btnCleanFinal = nullptr;
};
