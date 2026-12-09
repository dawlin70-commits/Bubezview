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
                            bool autoDiscoverSiblings = true);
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
     * @brief Attempts a fully automated, non-interactive MusicBrainz tag + Cover Art Archive lookup
     *        and writes high-confidence results to disk.
     * @param outError Populated with a short human-readable reason if manual review is still needed.
     * @return True if all required tags and cover art are now complete and saved (or already complete).
     */
    bool tryAutoFixAndSave(QString &outError);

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
    void onAutoFixAlbumClicked();
    void onTitleCaseClicked();
    void onSaveClicked();
    void onTableRowSelected(int row);
    void checkIfModified();
    void setActiveSection(int sectionIndex);
    void setEditScope(bool trackMode);

private:
    void setupUi();
    void applyTheme();
    void loadTracks();
    void updateCoverPreview();
    void refreshCoverGallery();
    bool downloadCoverFromMusicBrainzRelease(const QString &releaseMbid, QString &outTempPath);
    void syncTrackEditorFromCurrentRow();
    void analyzeAlbumCommonFields();
    void autoDetectFolderPattern();
    void autoDetectFilePattern();
    void syncDirectFolderNameFromPattern();
    void updateLivePreviews();
    void updateHealthBadges();
    void updateActionSummary();

    /**
     * @brief Prompts the user for a single shared compilation Album name (pre-filled from
     *        the cleaned folder name), applies it to all tracks, and marks Compilation = true.
     */
    void onUnifyCompilationClicked();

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
    int m_activeSection = 0; ///< 0 = Folder, 1 = Files, 2 = Tags, 3 = Cover
    bool m_trackEditMode = false; ///< false = Album scope, true = Single Track scope
    bool m_isEmbedded = false;
    bool m_isUpdatingUi = false;
    bool m_folderManuallyEdited = false;
    bool m_folderActionStaged = false;
    bool m_filesActionStaged = false;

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

    // Top Bar: Album / Track scope switch + 4 dedicated 1:1 health badges
    QPushButton *m_btnScopeAlbum = nullptr;
    QPushButton *m_btnScopeTrack = nullptr;
    QPushButton *m_badgeFolder = nullptr;
    QPushButton *m_badgeFiles = nullptr;
    QPushButton *m_badgeTags = nullptr;
    QPushButton *m_badgeCover = nullptr;

    // Left Context-Sensitive Control Stack (4 dedicated pages)
    QStackedWidget *m_leftStack = nullptr;

    // Left Page 0: Dedicated Album Folder Naming Tool + Quick Actions
    QComboBox *m_cmbFolderPattern = nullptr;
    QWidget *m_customFolderContainer = nullptr;
    QLineEdit *m_txtCustomFolderFormat = nullptr;
    QLineEdit *m_txtDirectFolderName = nullptr;
    QPushButton *m_btnFolderSearchOnline = nullptr;
    QPushButton *m_btnAutoFixAlbum = nullptr;
    QString m_lastMatchedReleaseMbid;
    bool m_suppressOnlineSuccessPopup = false;
    bool m_headlessAutoBatch = false;
    QString m_lastOnlineError;

    // Left Page 1: Dedicated Audio File Naming Tool
    QComboBox *m_cmbFilePattern = nullptr;
    QCheckBox *m_chkPrefixDiscNumber = nullptr;

    // Left Page 2: Tag Editor Stack (Subpage 0 = Album Tags, Subpage 1 = Single Track Tags)
    QStackedWidget *m_tagsLeftStack = nullptr;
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
    QCheckBox *m_chkSaveFolderCover = nullptr;
    QCheckBox *m_chkRemoveFolderCover = nullptr;
    QPushButton *m_btnDownloadCover = nullptr;
    QPushButton *m_btnChangeCover = nullptr;
    QPushButton *m_btnAddCover = nullptr;
    QPushButton *m_btnRemoveCover = nullptr;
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

    // Right Page 0: Dedicated Folder Preview & Album Diagnosis Card
    QLabel *m_lblParentPath = nullptr;
    QLabel *m_lblCurrentFolder = nullptr;
    QLabel *m_lblTargetFolder = nullptr;
    QLabel *m_lblFolderSummaryInfo = nullptr;
    QLabel *m_lblDiagTags = nullptr;
    QLabel *m_lblDiagCover = nullptr;
    QLabel *m_lblDiagFiles = nullptr;
    QLabel *m_lblDiagAllOk = nullptr;
    QPushButton *m_btnUnifyCompilation = nullptr;

    // Right Page 1: Dedicated Editable Audio Files Diff Table
    QTableWidget *m_tableFilesPreview = nullptr;

    // Right Page 2: Fully Editable Track Tags Table
    QTableWidget *m_tableTracks = nullptr;
    QPushButton *m_btnAutoTitle = nullptr;
    QPushButton *m_btnAutoNumber = nullptr;
    QPushButton *m_btnTitleCase = nullptr;

    // Right Page 3: Clean Centered Cover Art Preview + Multi-Image Strip
    QLabel *m_lblCoverImage = nullptr;
    QLabel *m_lblCoverInfo = nullptr;
    QListWidget *m_listCovers = nullptr;

    // Bottom Action Bar (Revert handled by BubezView header Undo button)
    QLabel *m_lblActionSummary = nullptr;
    QPushButton *m_btnSave = nullptr;
    QPushButton *m_btnCancel = nullptr;
};
