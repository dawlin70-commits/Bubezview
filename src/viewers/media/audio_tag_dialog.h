#pragma once

#include "dialogs/frameless_dialog.h"
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QListWidget>
#include <QPixmap>
#include <QStringList>
#include <QList>
#include <functional>
#include "core/audio/audio_album_auditor.h"
#include "core/audio/audio_processor.h"

/**
 * @struct AudioTrackItem
 * @brief Represents an individual audio track item in the batch tag and folder organizer.
 */
struct AudioTrackItem {
    QString filePath;
    QString customFileName;         ///< Optional manual per-file rename override from the Files tab
    AudioMetadata metadata;
    AudioMetadata originalMetadata;
    QPixmap originalCover;
    bool originalHadCover = false;
};

/**
 * @class AudioTagDialog
 * @brief Unified Album, Folder, File, Cover Art, and Tag Organizer.
 *
 * Uses a compact top bar with an Album / Track scope switch on the left and
 * 4 clickable traffic-light health badges (Folder, Files, Tags, Cover) on the right.
 * Each section owns its dedicated left control panel and right live-preview/editor.
 */
class AudioTagDialog : public FramelessDialog {
    Q_OBJECT

public:
    explicit AudioTagDialog(const QString &currentFilePath,
                            const QStringList &siblingFiles = QStringList(),
                            QWidget *parent = nullptr,
                            bool isEmbedded = false,
                            bool autoDiscoverSiblings = true,
                            bool headlessBatch = false);
    ~AudioTagDialog() override;

    /**
     * @brief Loads or reloads the current track and its album sibling files into the organizer.
     * @param currentFilePath Primary track path.
     * @param siblingFiles All sibling files in the directory.
     * @param autoDiscoverSiblings When true (default), auto-loads all audio files in the parent folder if siblingFiles has <= 1 entry.
     */
    void loadFiles(const QString &currentFilePath,
                   const QStringList &siblingFiles = QStringList(),
                   bool autoDiscoverSiblings = true);

    /**
     * @brief Returns the primary file path currently loaded.
     */
    QString currentFilePath() const { return m_initialFilePath; }

    /**
     * @brief Refreshes theme styling when the application theme changes.
     */
    void refreshTheme();

    /**
     * @brief Sets an optional prefix prepended to the dynamic dialog title (e.g. "[3/12 • Cover] ").
     * @param prefix Prefix text prepended before Artist — Album.
     */
    void setTitlePrefix(const QString &prefix);

    /**
     * @brief Reverts all unsaved tag, cover, folder, and file rename edits back to the last loaded/saved state.
     * Invoked by BubezView's top header Undo button when the Tag workspace is active.
     */
    void revertAllEdits();

    /**
     * @brief Saves or copies an image file directly into the album folder as cover.jpg (or original format).
     * @param sourcePath Absolute path of the downloaded or chosen source image.
     * @return Absolute path to the saved cover image inside the album directory.
     */
    QString saveCoverToAlbumFolder(const QString &sourcePath);

    /**
     * @brief Checks if any tag, cover, folder rename, or file rename change is pending.
     * @return True if modified.
     */
    bool hasModifiedTags() const;

    /**
     * @struct AutoFixProposal
     * @brief Dry-run analysis result produced by analyzeAutoFixProposal() without modifying files on disk.
     */
    struct AutoFixProposal {
        enum class Confidence {
            Verified100,  ///< 100% confident (all tracks matched or already clean, no ambiguity)
            NeedsReview,  ///< Below 100%, dirty/conflicting tags, 2-3 artist supervision, or missing cover
            Error         ///< Network/lookup error
        };

        enum class ArtistClass {
            SingleArtist,     ///< Single artist across all tracks
            GuestSession,     ///< One dominant primary artist (>=60%) with guest/feat. credits
            Compilation,      ///< >=4 distinct artists with no dominant artist (Various Artists)
            NeedsSupervision  ///< 2-3 distinct artists (e.g. Dire Straits & Mark Knopfler) requiring manual choice
        };

        Confidence confidence = Confidence::NeedsReview;
        ArtistClass artistClass = ArtistClass::SingleArtist;
        bool alreadyComplete = false;    ///< True when existing tags & cover are already clean and valid
        bool tagsChanged = false;        ///< True when tag lookup or compilation tagging staged changes
        bool coverFound = false;         ///< True when a local or online cover candidate is staged
        bool coverIsOnline = false;      ///< True when proposedCoverPath was downloaded from an online source
        bool coverVisuallyVerified = false; ///< True when an online cover was visually confirmed (dHash) by >=2 independent sources or against a local cover
        bool isNetworkError = false;     ///< True when online lookup failed due to network/timeout
        int suggestedSection = 2;        ///< Recommended manual review tab (2 = Tags, 3 = Cover)

        QString beforeArtist;
        QString beforeAlbum;
        QString beforeYear;
        QString proposedArtist;
        QString proposedAlbum;
        QString proposedYear;
        QString proposedCoverPath;       ///< Local or temporary downloaded cover image path (not yet written)
        QSize proposedCoverSize;         ///< Pixel dimensions of proposedCoverPath if valid
        QString reason;                  ///< Human-readable diagnostic summary
        bool proposedCompilation = false; ///< Cached compilation flag from Phase 1 analysis
        QMap<QString, AudioMetadata> proposedTracksByPath; ///< Cached per-track metadata from Phase 1 so Phase 2 skips redundant MusicBrainz calls
    };

    /**
     * @struct DirectorOrder
     * @brief Authoritative diagnostic order passed from the Director (FolderStudioEngine / Organize gallery)
     *        so AudioTagDialog never contradicts the 3 health dots.
     */
    struct DirectorOrder {
        bool tagNeedsWork = false;
        bool coverNeedsWork = false;
        bool fileNeedsWork = false;
        bool needsArtistSupervision = false;
        bool needsCompilationTag = false;
        bool hasOutlierArtist = false;
        bool hasYearIssue = false;
        bool hasTrackNumIssue = false;
        QString directorTagReason;
        QString directorCoverReason;
        QString directorFileReason;
    };

    /**
     * @brief Performs a strict 100%-confidence dry-run analysis of tags, artist classification,
     *        existing-tag sanity, and cover art without writing anything to disk.
     * @param forceTagVerify When true (e.g. after a CUE split), verifies tags online even if fields are populated.
     * @param directorOrder Optional authoritative order from the Director (Organize 3-dot health engine).
     * @return Populated AutoFixProposal ready for user review and visual cover approval.
     */
    AutoFixProposal analyzeAutoFixProposal(bool forceTagVerify = false,
                                           const DirectorOrder *directorOrder = nullptr);

    /**
     * @brief Applies an approved AutoFixProposal to disk, writing only the user-confirmed aspects.
     * @param applyTags Whether to write staged tag modifications.
     * @param applyCover Whether to embed/save the proposed cover art.
     * @param approvedCoverPath Cover path to apply when applyCover is true (empty keeps existing).
     * @param renameGenericFiles Whether to stage renaming of generic/numeric filenames to "01 - Title".
     * @param renameFolder Whether to stage renaming of the parent album folder.
     * @param markAsCompilation Whether to mark the album as Compilation (Album Artist = Various Artists).
     * @param proposal Optional Phase 1 AutoFixProposal containing cached per-track metadata (avoids re-querying MusicBrainz).
     * @return True if changes were written (or nothing needed writing).
     */
    bool applyAutoFixProposal(bool applyTags,
                              bool applyCover,
                              const QString &approvedCoverPath,
                              bool renameGenericFiles = false,
                              bool renameFolder = false,
                              bool markAsCompilation = false,
                              const AutoFixProposal *proposal = nullptr);

    /**
     * @brief Registers a host callback used by the Info tab's 'Duplicates (N)' button.
     * @param duplicateGroupCount Number of verified duplicate groups affecting this album (0 hides the button).
     * @param resolver Receives current album track paths and an output pointer for remaining duplicate count,
     *                 opens StudioDuplicatesGallery, and returns surviving paths.
     */
    void setDuplicateResolver(int duplicateGroupCount,
                              std::function<QStringList(const QStringList &, int *)> resolver);

    /**
     * @brief Reloads the dialog with an updated track list (e.g. after resolving duplicate files) and refreshes diagnostics.
     * @param newCandidateFiles Surviving audio file paths to display and audit.
     */
    void reloadCandidateFiles(const QStringList &newCandidateFiles);

    /**
     * @brief Switches the active editor section in the dialog.
     * @param sectionIndex 0 = Info, 1 = Files & Folder, 2 = Tags, 3 = Cover.
     */
    void setActiveSection(int sectionIndex);

    /**
     * @brief Pre-stages an already discovered cover image (e.g. from batch Auto-Fix) into the editor preview.
     * @param coverPath Absolute path to the proposed cover image file.
     */
    void stageProposedCover(const QString &coverPath);

signals:
    /**
     * @brief Emitted when album cover artwork is saved or removed in the album folder.
     * @param coverPath Absolute path of the saved cover art image file, or empty if removed.
     */
    void coverArtChanged(const QString &coverPath);

    /**
     * @brief Emitted when tags have been written to disk so the main player can refresh metadata.
     */
    void tagsSaved();

    /**
     * @brief Emitted when audio files or their parent album folder were renamed on disk.
     * @param newCurrentFilePath Updated path of the primary file.
     * @param updatedSiblingFiles Updated list of all audio file paths in the album folder.
     */
    void pathsRenamed(const QString &newCurrentFilePath, const QStringList &updatedSiblingFiles);

    /**
     * @brief Emitted when unsaved changes state changes.
     * @param modified True if any tag, cover, or rename action is pending.
     */
    void tagsModified(bool modified);

private slots:
    void onChangeCoverClicked();
    void onAddCoverClicked();
    void onRemoveCoverClicked();
    void onDownloadCoverClicked();
    void onAutoNumberClicked();
    void onAutoTitleFromFilenamesClicked();
    void onSearchOnlineTagsClicked();
    /**
     * @brief Launches Deep Search via AcoustID audio fingerprinting.
     */
    void onDeepSearchClicked();
    void onAutoFixAlbumClicked();
    void onTitleCaseClicked();
    void onSaveClicked();
    void onTableRowSelected(int row);
    void checkIfModified();
    void setEditScope(bool trackMode);

    /**
     * @brief Switches the Files & Folder section (Tab 1) between File Naming (false) and Folder Naming (true).
     * @param folderMode True to show folder naming controls/preview, false for track filename controls/preview.
     */
    void setFilesFolderSubMode(bool folderMode);

    /**
     * @brief Extracts an existing embedded cover from a track that has one and stages it for all tracks.
     * @return True if an existing embedded cover was successfully extracted and staged.
     */
    bool stageExistingEmbeddedCoverToAllTracks();

private:
    void setupUi();
    void applyTheme();
    void loadTracks();
    void updateCoverPreview();
    void refreshCoverGallery();
    bool downloadCoverFromMusicBrainzRelease(const QString &releaseMbid, QString &outTempPath);
    /**
     * @brief Performs a high-confidence automated cover art lookup via Deezer and iTunes
     *        with optional multi-source 64-bit perceptual dHash visual verification.
     * @param artist Album artist name.
     * @param album Album title.
     * @param year Optional 4-digit release year.
     * @param outTempPath Output path to the downloaded temporary JPEG image on success.
     * @param outVisuallyVerified Optional flag set to true when >=2 independent sources (or an existing local cover)
     *                            visually match the downloaded HD cover (dHash Hamming distance <= 10).
     * @param referenceImagePath Optional local low-res cover path used as a visual reference for HD upgrade confirmation.
     * @param caaTempPath Optional Cover Art Archive image already downloaded for the matched MusicBrainz release.
     * @return True if a high-confidence match was found and downloaded cleanly.
     */
    bool downloadBestOnlineCover(const QString &artist,
                                 const QString &album,
                                 const QString &year,
                                 QString &outTempPath,
                                 bool *outVisuallyVerified = nullptr,
                                 const QString &referenceImagePath = QString(),
                                 const QString &caaTempPath = QString());
    /**
     * @struct AutoFixCoverResult
     * @brief Unified result returned by resolveAutoFixCover() for both single-album and batch Auto-Fix.
     */
    struct AutoFixCoverResult {
        bool found = false;            ///< True when a valid cover image was found/staged
        bool isOnline = false;         ///< True when downloaded from online (CAA/Deezer/iTunes)
        bool visuallyVerified = false; ///< True when an online cover passed multi-source/local dHash visual verification
        bool fromEmbedded = false;     ///< True when propagated from an existing embedded track cover
        bool fromFolder = false;       ///< True when picked from an adjacent folder cover image
        QString coverPath;             ///< Path to the resolved cover image (local or temp file)
        QSize coverSize;               ///< Pixel dimensions of the resolved cover image
    };
    /**
     * @brief Unified cover resolution pipeline shared by single-album and batch Auto-Fix.
     *
     * Priority order:
     * 1. Existing embedded cover on a subset of tracks (unless low-res < 400px while a hi-res folder cover exists).
     * 2. Adjacent hi-res (>= 400px) folder cover (cover/folder/front, including parent dir for CD/Disc subfolders).
     * 3. Online HD cover lookup (Cover Art Archive by MBID -> Deezer -> iTunes album -> iTunes artist+album).
     * 4. Fallback to low-res (< 400px) local folder cover if online lookup found nothing.
     *
     * @param tracksWithEmbeddedCover Number of tracks currently holding embedded cover art.
     * @param artist Candidate album artist for online lookup.
     * @param album Candidate album title for online lookup.
     * @param year Optional 4-digit release year for online lookup.
     * @return Populated AutoFixCoverResult.
     */
    AutoFixCoverResult resolveAutoFixCover(int tracksWithEmbeddedCover,
                                           const QString &artist,
                                           const QString &album,
                                           const QString &year);
    /**
     * @brief Prompts the user for their personal AcoustID API key in a themed FramelessDialog.
     * @param outKey Receives the trimmed API key when accepted.
     * @param isFallback True when invoked as a fallback from Auto-Fix Album.
     * @return True if a non-empty API key was saved and accepted.
     */
    bool promptAcoustIdApiKey(QString &outKey, bool isFallback = false);
    /**
     * @brief Identifies the album via AcoustID audio fingerprints and populates tags from MusicBrainz.
     * @param isFallback True when invoked as a fallback from Auto-Fix Album.
     * @return True if a matching release was found and applied.
     */
    bool runAcoustIdDeepSearch(bool isFallback = false);
    /**
     * @brief Runs a live AudioAlbumAuditor pass over the current in-memory table and cover state.
     * @param checkFs Whether to also scan disk for folder covers and CUE sheets.
     * @return Populated AudioAlbumAuditor::AuditReport.
     */
    AudioAlbumAuditor::AuditReport runLiveAlbumAudit(bool checkFs = true) const;

    /**
     * @brief Performs deterministic, zero-network local tag cleanup in memory
     *        (false TCMP=1, 1-track outlier artist/year, missing/junk titles & track # from clean filenames).
     * @param preAudit Audit report computed before cleanup.
     * @return True if at least one in-memory tag field was repaired.
     */
    bool applySafeLocalTagCleanup(const AudioAlbumAuditor::AuditReport &preAudit);

    /**
     * @brief Returns true when album, artist, year, track titles, and track numbers are all populated.
     */
    bool areEssentialTagsComplete() const;
    void syncTrackEditorFromCurrentRow();
    void analyzeAlbumCommonFields();
    void autoDetectFolderPattern();
    void autoDetectFilePattern();
    void syncDirectFolderNameFromPattern();
    /**
     * @brief Synchronizes the folder-rename staged flag and its UI checkbox.
     * @param staged True to stage folder renaming on Apply.
     */
    void setFolderActionStaged(bool staged);
    /**
     * @brief Synchronizes the file-rename staged flag and its UI checkbox.
     * @param staged True to stage file renaming on Apply.
     */
    void setFilesActionStaged(bool staged);
    void updateDynamicDialogTitle();
    void sortTracksByDiscAndTrack();
    void updateLivePreviews();
    void updateHealthBadges();
    void updateActionSummary();

    /**
     * @brief Prompts the user for a single shared compilation Album name (pre-filled from
     *        the cleaned folder name), applies it to all tracks, and marks Compilation = true.
     */
    void onUnifyCompilationClicked();

    /**
     * @brief Opens the default web browser with a search query for the current album or artist.
     */
    void openWebAlbumSearch();

    /**
     * @brief Fetches a concise album or artist summary via the Wikipedia REST API and shows it inline.
     */
    void fetchWikipediaAlbumInfo();

    bool hasTagFieldChanges() const;
    bool hasPendingFolderRename() const;
    int pendingFileRenameCount() const;
    bool folderMatchesAnyPreset(const QString &folderName) const;

    QString effectiveAlbumArtist() const;
    QString expandFolderTemplate(const QString &tmpl) const;
    QString computePatternFolderName(int patternIdx) const;
    QString computeTargetFolderName() const;
    QString computeTargetFileName(int trackIndex, int patternIdx = -1, bool forceDiscPrefix = false, bool useOverrideDisc = false) const;
    QString sanitizePathComponent(const QString &raw) const;
    QString toTitleCase(const QString &input);

    QString m_initialFilePath;
    QStringList m_candidateFiles;
    QList<AudioTrackItem> m_tracks;
    int m_currentTrackIdx = 0;
    int m_activeSection = 0; ///< 0 = Info, 1 = Files & Folder, 2 = Tags, 3 = Cover
    bool m_trackEditMode = false; ///< false = Album scope, true = Single Track scope
    bool m_filesFolderSubMode = false; ///< false = Files submode, true = Folder submode (Tab 1)
    bool m_isEmbedded = false;
    bool m_isUpdatingUi = false;
    bool m_folderManuallyEdited = false;
    bool m_folderActionStaged = false;
    bool m_filesActionStaged = false;
    bool m_hasMixedDiscs = false;
    bool m_hasMixedAlbumArtists = false;

    // Initial snapshot of common fields and detected patterns
    QString m_initialFolderName;
    int m_initialFolderPatternIdx = 0;
    int m_initialFilePatternIdx = 0;
    bool m_initialDiscPrefix = false;
    QString m_initialAlbumArtist;
    QString m_initialArtist;
    QString m_initialAlbum;
    QString m_initialYear;
    QString m_initialGenre;
    QString m_initialDisc;
    QString m_initialComment;
    bool m_initialCompilation = false;
    bool m_initialNoCoverExempt = false;
    bool m_initialIgnoreWarnings = false;

    // Top Bar: Contextual scope/submode switch + 4 dedicated 1:1 health badges
    QFrame *m_scopePill = nullptr;
    QPushButton *m_btnScopeAlbum = nullptr;
    QPushButton *m_btnScopeTrack = nullptr;
    QPushButton *m_badgeFolder = nullptr;
    QPushButton *m_badgeFiles = nullptr;
    QPushButton *m_badgeTags = nullptr;
    QPushButton *m_badgeCover = nullptr;

    // Left Context-Sensitive Control Stack (4 dedicated pages)
    QStackedWidget *m_leftStack = nullptr;
    QStackedWidget *m_filesLeftStack = nullptr; ///< Tab 1 left sub-stack: 0 = Files, 1 = Folder

    // Left Page 0: Dedicated Album Folder Naming Tool + Quick Actions
    QComboBox *m_cmbFolderPattern = nullptr;
    QWidget *m_customFolderContainer = nullptr;
    QLineEdit *m_txtCustomFolderFormat = nullptr;
    QLineEdit *m_txtDirectFolderName = nullptr;
    QCheckBox *m_chkApplyFolderRename = nullptr;
    QPushButton *m_btnDeepSearch = nullptr;
    QPushButton *m_btnAutoFixAlbum = nullptr;
    QString m_lastMatchedReleaseMbid;
    bool m_suppressOnlineSuccessPopup = false;
    bool m_headlessAutoBatch = false;
    QString m_lastOnlineError;

    // Left Page 1: Dedicated Audio File Naming Tool
    QComboBox *m_cmbFilePattern = nullptr;
    QCheckBox *m_chkPrefixDiscNumber = nullptr;
    QCheckBox *m_chkApplyFileRename = nullptr;

    // Left Page 2: Tag Editor Stack (Subpage 0 = Album Tags, Subpage 1 = Single Track Tags)
    QStackedWidget *m_tagsLeftStack = nullptr;
    QLabel *m_lblArtistAlbumRow = nullptr;
    QLineEdit *m_txtAlbumArtist = nullptr;
    QLineEdit *m_txtArtist = nullptr;
    QLineEdit *m_txtAlbum = nullptr;
    QLineEdit *m_txtYear = nullptr;
    QLineEdit *m_txtGenre = nullptr;
    QLineEdit *m_txtDisc = nullptr;
    QLineEdit *m_txtComment = nullptr;
    QCheckBox *m_chkCompilation = nullptr;
    QPushButton *m_btnSearchTags = nullptr;

    // Single-Track Editor Fields (Left Page 2, Subpage 1)
    QLabel *m_lblSelectedTrackHint = nullptr;
    QLineEdit *m_txtTrackNum = nullptr;
    QLineEdit *m_txtTrackTitle = nullptr;
    QLineEdit *m_txtTrackArtist = nullptr;
    QLabel *m_lblTrackYear = nullptr;
    QLineEdit *m_txtTrackYear = nullptr;
    QLineEdit *m_txtTrackGenre = nullptr;

    // Left Page 3: Cover Art Controls
    QPushButton *m_btnDownloadCover = nullptr;
    QPushButton *m_btnChangeCover = nullptr;
    QPushButton *m_btnRemoveCover = nullptr;
    QCheckBox *m_chkNoCoverAvailable = nullptr;
    QPushButton *m_btnEmbedFolderImg = nullptr;
    QPushButton *m_btnEmbedAllFolderImgs = nullptr;
    QString m_newCoverPath;
    QStringList m_extraCoverPaths;
    QString m_selectedFolderCoverPath;
    QStringList m_folderCoverPaths;
    bool m_removeCover = false;
    bool m_appendNewCover = false;
    int m_selectedCoverStreamIdx = -1;
    QString m_embeddedCoversTrackPath;
    QList<EmbeddedCoverInfo> m_embeddedCovers;

    // Right Column: Context-Sensitive 4-Page Stack
    QStackedWidget *m_rightStack = nullptr;
    QStackedWidget *m_filesRightStack = nullptr; ///< Tab 1 right sub-stack: 0 = Files diff, 1 = Folder preview

    // Right Page 0: Dedicated Info & Album Diagnosis Dashboard
    QLabel *m_lblParentPath = nullptr;
    QLabel *m_lblCurrentFolder = nullptr;
    QLabel *m_lblTargetFolder = nullptr;
    QLabel *m_lblFolderSummaryInfo = nullptr;
    QLabel *m_lblDiagTags = nullptr;
    QLabel *m_lblDiagCover = nullptr;
    QLabel *m_lblDiagFiles = nullptr;
    QLabel *m_lblDiagFolder = nullptr;
    QLabel *m_lblDiagExtras = nullptr;
    QLabel *m_lblDiagAllOk = nullptr;
    QPushButton *m_btnJumpTags = nullptr;
    QPushButton *m_btnJumpCover = nullptr;
    QPushButton *m_btnJumpFiles = nullptr;
    QPushButton *m_btnJumpFolder = nullptr;
    QPushButton *m_btnUnifyCompilation = nullptr;
    QPushButton *m_btnResolveDuplicates = nullptr;
    QPushButton *m_btnPropagateCover = nullptr;
    int m_duplicateGroupCount = 0;
    std::function<QStringList(const QStringList &, int *)> m_duplicateResolver;
    QComboBox *m_cmbWikiLang = nullptr;
    QPushButton *m_btnWikiInfo = nullptr;
    QPushButton *m_btnWebInfo = nullptr;
    QCheckBox *m_chkIgnoreWarnings = nullptr;
    int m_wikiReqGen = 0;

    // Right Page 1: Dedicated Editable Audio Files Diff Table
    QLabel *m_lblFilesCount = nullptr;
    QTableWidget *m_tableFilesPreview = nullptr;

    // Right Page 2: Fully Editable Track Tags Table
    QLabel *m_lblTracksCount = nullptr;
    QTableWidget *m_tableTracks = nullptr;
    QPushButton *m_btnAutoTitle = nullptr;
    QPushButton *m_btnAutoNumber = nullptr;
    QPushButton *m_btnTitleCase = nullptr;

    // Right Page 3: Clean Centered Cover Art Preview + Multi-Image Strip
    QLabel *m_lblCoverImage = nullptr;
    QLabel *m_lblCoverInfo = nullptr;
    QListWidget *m_listCovers = nullptr;

    // Bottom Action Bar
    QString m_titlePrefix;
    QLabel *m_lblActionSummary = nullptr;
    QPushButton *m_btnReset = nullptr;
    QPushButton *m_btnSave = nullptr;
    QPushButton *m_btnCancel = nullptr;
};
