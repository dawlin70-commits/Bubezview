/**
 * @file folder_save_planner_page.h
 * @brief Dedicated Save Planner step for FolderOrganizeWizard: destination folder,
 *        unified subfolder builder (none, custom name, year/custom, year, location, camera, format, size),
 *        optional file renaming, and a live interactive tree schema preview.
 */

#pragma once

#include "folder_studio_engine.h"

#include <QWidget>
#include <QLabel>
#include <QPushButton>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QTreeWidget>
#include <QVector>
#include <QList>

class QHBoxLayout;

/**
 * @class FolderSavePlannerPage
 * @brief Two-column save planner widget (left: save options, right: live destination tree schema).
 *
 * Computes the exact MovePlanItem list in real time so the visual schema matches disk execution 1:1.
 */
class FolderSavePlannerPage : public QWidget {
    Q_OBJECT

public:
    /**
     * @brief Constructs the Save Planner page.
     * @param parent Optional parent widget.
     */
    explicit FolderSavePlannerPage(QWidget *parent = nullptr);

    /**
     * @brief Configures the planner for a batch of selected files/records.
     * @param sourceFolder Canonical path of the source folder being organized.
     * @param category Active macro-category (Images, Documents, Media, Archives).
     * @param selectedRecords Records of the files to be moved in this batch.
     * @param rememberedBaseDest Previously chosen base destination folder (may be empty).
     * @param suggestedNewFolderName Auto-suggested custom folder name (e.g. "Ampezzo 2024"), may be empty.
     */
    void configure(const QString &sourceFolder,
                   RenameCategoryFilter category,
                   const QVector<WizardFileRecord> &selectedRecords,
                   const QString &rememberedBaseDest,
                   const QString &suggestedNewFolderName,
                   int totalCategoryFiles = 0);

    /**
     * @brief Replaces the active record list and rebuilds the preview tree without resetting user-selected options.
     * @param selectedRecords Updated records still remaining to be moved.
     */
    void updateRecordsPreservingSettings(const QVector<WizardFileRecord> &selectedRecords);

    /** @brief Returns the currently chosen base destination folder (remembered across batches). */
    QString baseDestinationFolder() const { return m_baseDestFolder; }

    /** @brief Returns the exact move plan currently shown in the live schema tree. */
    const QList<MovePlanItem> &currentPlan() const { return m_plan; }

    /** @brief Returns the effective top-level destination directory (base folder or base/customFolder). */
    QString effectiveRootDestination() const;

    /**
     * @brief Populates the shared Organize top bar with Save Planner controls.
     * @param leftParent Parent widget for left-side buttons.
     * @param leftLay Layout for left-side buttons (Back, Include All).
     * @param rightParent Parent widget for right-side buttons.
     * @param rightLay Layout for right-side buttons (Keep Here, Move Files).
     */
    void populateTopBar(QWidget *leftParent, QHBoxLayout *leftLay,
                        QWidget *rightParent, QHBoxLayout *rightLay);

    /** @brief Refreshes Duotone vector icons on top-bar controls to match the active theme. */
    void updateThemeIcons();

signals:
    /** @brief Emitted when the user clicks Back to return to file preparation. */
    void backRequested();

    /** @brief Emitted when the user wants to include all files of the active category instead of only the current group. */
    void includeAllRequested();

    /**
     * @brief Emitted when the user clicks Move Files to execute the planned schema.
     * @param plan Exact list of MovePlanItem entries matching the preview tree.
     * @param baseDestFolder Base destination directory to remember for subsequent batches.
     * @param effectiveRootDir Top-level destination directory where files will land.
     */
    void confirmMoveRequested(const QList<MovePlanItem> &plan,
                              const QString &baseDestFolder,
                              const QString &effectiveRootDir);

private:
    /** @brief Unified subfolder mode within the chosen destination folder. */
    enum class SubfolderMode {
        None = 0,
        CustomFolder = 1,
        YearAndCustom = 2,
        ByYear = 3,
        ByYearMonth = 4,
        ByLocation = 5,
        ByCamera = 6,
        ByFormat = 7,
        BySize = 8,
        ByArtist = 9,
        ArtistYearAlbum = 10, ///< Audio: Artist / YYYY - Album (omits year if absent)
        ArtistAlbum = 11,     ///< Audio: Artist / Album
        YearAlbum = 12,       ///< Audio: YYYY - Album
        ByType = 13           ///< Documents: PDF / Office / Text
    };

    /** @brief Optional batch rename pattern for moved files. */
    enum class RenameStyle {
        FolderAndNumber = 0,
        DateAndNumber = 1,
        DateLocationAndNumber = 2,
        CustomPrefixAndNumber = 3,
        TrackAndTitle = 4,    ///< Audio: 01 - Track Title
        TrackArtistTitle = 5, ///< Audio: 01 - Artist - Track Title
        ArtistAndTitle = 6    ///< Audio: Artist - Track Title
    };

    void setupUi();
    void populateSubfolderModes(bool preferCustomFolder, bool preferAudioAlbumStructure);
    void populateRenameStyles();
    void updateCustomFolderFieldVisibility();
    void rebuildPlanAndTree();
    QString defaultSiblingDestRoot() const;
    /** @brief Discovers album companion files (cover.jpg, folder.jpg, .lrc, .cue, .log) in source album folders. */
    QHash<QString, QStringList> collectAudioCompanionFiles() const;
    static QString sanitizeHumanFolderName(const QString &raw);
    static QString sanitizeFilenamePart(const QString &raw);

    QString m_sourceFolder;
    QString m_baseDestFolder;
    QString m_savedExternalDest;
    bool m_keepInSourceFolder = false;
    RenameCategoryFilter m_category = RenameCategoryFilter::Images;
    QVector<WizardFileRecord> m_records;
    QHash<QString, QStringList> m_cachedAudioCompanions; ///< Cached per-folder audio companion & extra files computed once in configure()
    int m_unbatchedAudioLeftoverCount = 0;               ///< Count of other audio tracks in source album folder(s) excluded from this batch
    QStringList m_unbatchedAudioFolders;                 ///< Folder names where unbatched audio tracks remain behind
    QList<MovePlanItem> m_plan;

    // Left column: options
    QWidget *m_destSectionWidget = nullptr;
    QLabel *m_lblBaseDest = nullptr;
    QPushButton *m_btnChooseDest = nullptr;
    QLabel *m_lblInsideWarn = nullptr;
    QLabel *m_lblFolderLeftoverWarn = nullptr;

    QCheckBox *m_chkSubfolders = nullptr;
    QComboBox *m_comboSubfolders = nullptr;
    QLineEdit *m_editCustomFolder = nullptr;
    QCheckBox *m_chkIncludeAlbumFiles = nullptr;

    QCheckBox *m_chkRename = nullptr;
    QComboBox *m_comboRenameStyle = nullptr;
    QLineEdit *m_editCustomPrefix = nullptr;

    // Right column: live tree schema
    QLabel *m_lblSchemaSummary = nullptr;
    QTreeWidget *m_treeSchema = nullptr;

    // Top slim action bar
    QPushButton *m_btnBack = nullptr;
    QPushButton *m_btnIncludeAll = nullptr;
    QPushButton *m_btnKeepHere = nullptr;
    QPushButton *m_btnApply = nullptr;
};
