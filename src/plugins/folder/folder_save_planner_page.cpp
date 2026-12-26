/**
 * @file folder_save_planner_page.cpp
 * @brief Implementation of FolderSavePlannerPage: clean 2-column save planner with unified subfolders and live tree schema.
 */

#include "folder_save_planner_page.h"
#include "core/audio/audio_album_auditor.h"
#include "theme_manager.h"
#include "ui/vector_icons.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFrame>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QDirIterator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QHeaderView>
#include <QListView>
#include <QScrollArea>
#include <QHash>
#include <QSet>
#include <QMap>
#include <algorithm>

FolderSavePlannerPage::FolderSavePlannerPage(QWidget *parent)
    : QWidget(parent)
{
    setupUi();
}

void FolderSavePlannerPage::setupUi()
{
    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(6);

    // Main 2-column split: Left = Save Options, Right = Live Tree Schema
    auto *splitRow = new QHBoxLayout();
    splitRow->setContentsMargins(0, 0, 0, 0);
    splitRow->setSpacing(10);

    // --- Left Column: Options Card (scrollable so warning banners never clip vertically) ---
    auto *optCardFrame = new QFrame(this);
    optCardFrame->setObjectName(QStringLiteral("StudioCard"));
    optCardFrame->setFixedWidth(332);
    auto *optFrameLay = new QVBoxLayout(optCardFrame);
    optFrameLay->setContentsMargins(0, 0, 0, 0);
    optFrameLay->setSpacing(0);

    auto *optScroll = new QScrollArea(optCardFrame);
    optScroll->setWidgetResizable(true);
    optScroll->setFrameShape(QFrame::NoFrame);
    optScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    optScroll->viewport()->setAutoFillBackground(false);

    auto *optCard = new QWidget(optScroll);
    optCard->setAutoFillBackground(false);
    auto *oLay = new QVBoxLayout(optCard);
    oLay->setContentsMargins(14, 12, 14, 12);
    oLay->setSpacing(10);

    // 1. Destination section (disabled / greyed out when "Keep Here" mode is active)
    m_destSectionWidget = new QWidget(optCard);
    auto *destSecLay = new QVBoxLayout(m_destSectionWidget);
    destSecLay->setContentsMargins(0, 0, 0, 0);
    destSecLay->setSpacing(8);

    auto *lblDestTitle = new QLabel(tr("1. Destination Folder"), m_destSectionWidget);
    lblDestTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
    destSecLay->addWidget(lblDestTitle);

    auto *destRow = new QHBoxLayout();
    destRow->setSpacing(6);
    m_lblBaseDest = new QLabel(tr("No folder selected yet"), m_destSectionWidget);
    m_lblBaseDest->setObjectName(QStringLiteral("StudioPathPill"));
    m_lblBaseDest->setWordWrap(true);
    destRow->addWidget(m_lblBaseDest, 1);

    m_btnChooseDest = new QPushButton(tr("Choose..."), m_destSectionWidget);
    m_btnChooseDest->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnChooseDest->setCursor(Qt::PointingHandCursor);
    m_btnChooseDest->setFixedHeight(28);
    connect(m_btnChooseDest, &QPushButton::clicked, this, [this]() {
        const QString startDir = m_baseDestFolder.isEmpty() ? defaultSiblingDestRoot() : m_baseDestFolder;
        const QString chosen = QFileDialog::getExistingDirectory(this, tr("Choose Destination Folder"), startDir);
        if (!chosen.isEmpty()) {
            m_baseDestFolder = chosen;
            m_savedExternalDest = chosen;
            rebuildPlanAndTree();
        }
    });
    destRow->addWidget(m_btnChooseDest);
    destSecLay->addLayout(destRow);
    oLay->addWidget(m_destSectionWidget);

    m_lblInsideWarn = new QLabel(
        tr("Warning: destination is inside the source folder."), optCard);
    m_lblInsideWarn->setObjectName(QStringLiteral("StudioWarnBanner"));
    m_lblInsideWarn->setWordWrap(true);
    m_lblInsideWarn->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_lblInsideWarn->setMinimumHeight(46);
    m_lblInsideWarn->setVisible(false);
    oLay->addWidget(m_lblInsideWarn);

    m_lblFolderLeftoverWarn = new QLabel(optCard);
    m_lblFolderLeftoverWarn->setObjectName(QStringLiteral("StudioWarnBanner"));
    m_lblFolderLeftoverWarn->setWordWrap(true);
    m_lblFolderLeftoverWarn->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    m_lblFolderLeftoverWarn->setVisible(false);
    oLay->addWidget(m_lblFolderLeftoverWarn);

    // 2. Optional Subfolders section (mirrors the File Names checkbox UX)
    auto *sep1 = new QFrame(optCard);
    sep1->setObjectName(QStringLiteral("StudioDivider"));
    sep1->setFixedHeight(1);
    oLay->addWidget(sep1);

    auto *lblSubTitle = new QLabel(tr("2. Subfolders"), optCard);
    lblSubTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
    oLay->addWidget(lblSubTitle);

    m_chkSubfolders = new QCheckBox(tr("Organize into subfolders"), optCard);
    m_chkSubfolders->setChecked(false);
    oLay->addWidget(m_chkSubfolders);

    m_comboSubfolders = new QComboBox(optCard);
    m_comboSubfolders->setView(new QListView(m_comboSubfolders));
    m_comboSubfolders->setFixedHeight(30);
    m_comboSubfolders->setVisible(false);
    connect(m_comboSubfolders, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
        updateCustomFolderFieldVisibility();
        rebuildPlanAndTree();
    });
    oLay->addWidget(m_comboSubfolders);

    m_editCustomFolder = new QLineEdit(optCard);
    m_editCustomFolder->setPlaceholderText(tr("Folder name (e.g. Ampezzo 2024)"));
    m_editCustomFolder->setClearButtonEnabled(true);
    m_editCustomFolder->setFixedHeight(30);
    m_editCustomFolder->setVisible(false);
    connect(m_editCustomFolder, &QLineEdit::textChanged, this, [this]() {
        rebuildPlanAndTree();
    });
    oLay->addWidget(m_editCustomFolder);

    connect(m_chkSubfolders, &QCheckBox::toggled, this, [this](bool on) {
        m_comboSubfolders->setVisible(on);
        updateCustomFolderFieldVisibility();
        rebuildPlanAndTree();
    });

    m_chkIncludeAlbumFiles = new QCheckBox(tr("Include album extra files (covers, .cue, .log)"), optCard);
    m_chkIncludeAlbumFiles->setChecked(true);
    m_chkIncludeAlbumFiles->setVisible(false);
    m_chkIncludeAlbumFiles->setToolTip(tr("Also move all non-audio files and artwork/scans subfolders from the album folder along with the audio tracks"));
    connect(m_chkIncludeAlbumFiles, &QCheckBox::toggled, this, [this]() {
        rebuildPlanAndTree();
    });
    oLay->addWidget(m_chkIncludeAlbumFiles);

    // 3. Rename section
    auto *sep2 = new QFrame(optCard);
    sep2->setObjectName(QStringLiteral("StudioDivider"));
    sep2->setFixedHeight(1);
    oLay->addWidget(sep2);

    auto *lblRenTitle = new QLabel(tr("3. File Names"), optCard);
    lblRenTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
    oLay->addWidget(lblRenTitle);

    m_chkRename = new QCheckBox(tr("Rename moved files"), optCard);
    m_chkRename->setChecked(false);
    oLay->addWidget(m_chkRename);

    m_comboRenameStyle = new QComboBox(optCard);
    m_comboRenameStyle->setView(new QListView(m_comboRenameStyle));
    m_comboRenameStyle->setFixedHeight(30);
    m_comboRenameStyle->setVisible(false);
    oLay->addWidget(m_comboRenameStyle);

    m_editCustomPrefix = new QLineEdit(optCard);
    m_editCustomPrefix->setPlaceholderText(tr("Custom prefix (e.g. Vacation)"));
    m_editCustomPrefix->setClearButtonEnabled(true);
    m_editCustomPrefix->setFixedHeight(30);
    m_editCustomPrefix->setVisible(false);
    oLay->addWidget(m_editCustomPrefix);

    connect(m_chkRename, &QCheckBox::toggled, this, [this](bool on) {
        m_comboRenameStyle->setVisible(on);
        const bool isCustom = on && (static_cast<RenameStyle>(m_comboRenameStyle->currentData().toInt()) == RenameStyle::CustomPrefixAndNumber);
        m_editCustomPrefix->setVisible(isCustom);
        rebuildPlanAndTree();
    });
    connect(m_comboRenameStyle, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
        const bool isCustom = m_chkRename->isChecked()
            && (static_cast<RenameStyle>(m_comboRenameStyle->currentData().toInt()) == RenameStyle::CustomPrefixAndNumber);
        m_editCustomPrefix->setVisible(isCustom);
        rebuildPlanAndTree();
    });
    connect(m_editCustomPrefix, &QLineEdit::textChanged, this, [this]() {
        rebuildPlanAndTree();
    });

    oLay->addStretch(1);
    optScroll->setWidget(optCard);
    optFrameLay->addWidget(optScroll);
    splitRow->addWidget(optCardFrame);

    // --- Right Column: Live Schema Preview Card ---
    auto *schemaCard = new QFrame(this);
    schemaCard->setObjectName(QStringLiteral("StudioCard"));
    auto *sLay = new QVBoxLayout(schemaCard);
    sLay->setContentsMargins(14, 12, 14, 12);
    sLay->setSpacing(8);

    auto *sHdr = new QHBoxLayout();
    auto *lblSchemaTitle = new QLabel(tr("Save Schema Preview"), schemaCard);
    lblSchemaTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
    sHdr->addWidget(lblSchemaTitle);
    m_lblSchemaSummary = new QLabel(schemaCard);
    m_lblSchemaSummary->setObjectName(QStringLiteral("StudioHintLabel"));
    m_lblSchemaSummary->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    sHdr->addWidget(m_lblSchemaSummary, 1);
    sLay->addLayout(sHdr);

    m_treeSchema = new QTreeWidget(schemaCard);
    m_treeSchema->setObjectName(QStringLiteral("StudioWizardGallery"));
    m_treeSchema->setHeaderLabels({tr("Destination Structure"), tr("Details")});
    m_treeSchema->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_treeSchema->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_treeSchema->setAlternatingRowColors(false);
    m_treeSchema->setRootIsDecorated(true);
    m_treeSchema->setIndentation(20);
    m_treeSchema->setSelectionMode(QAbstractItemView::NoSelection);
    m_treeSchema->setEditTriggers(QAbstractItemView::NoEditTriggers);
    sLay->addWidget(m_treeSchema, 1);

    splitRow->addWidget(schemaCard, 1);
    rootLay->addLayout(splitRow, 1);
}

void FolderSavePlannerPage::configure(const QString &sourceFolder,
                                      RenameCategoryFilter category,
                                      const QVector<WizardFileRecord> &selectedRecords,
                                      const QString &rememberedBaseDest,
                                      const QString &suggestedNewFolderName,
                                      int totalCategoryFiles)
{
    m_sourceFolder = sourceFolder;
    m_keepInSourceFolder = false;
    if (m_destSectionWidget) m_destSectionWidget->setEnabled(true);
    if (m_btnKeepHere) {
        m_btnKeepHere->setText(tr("Keep Here"));
        m_btnKeepHere->setToolTip(tr("Reorganize subfolders and filenames inside the current folder without moving files elsewhere"));
    }
    updateThemeIcons();
    if (!rememberedBaseDest.isEmpty() && rememberedBaseDest != sourceFolder) {
        m_savedExternalDest = rememberedBaseDest;
    } else {
        m_savedExternalDest.clear();
    }
    if (m_btnIncludeAll) {
        const bool canExpand = (totalCategoryFiles > selectedRecords.size());
        m_btnIncludeAll->setVisible(canExpand);
        if (canExpand) {
            m_btnIncludeAll->setText(tr("Include all (%1)").arg(totalCategoryFiles));
        }
    }
    m_category = category;
    m_records = selectedRecords;
    if (!rememberedBaseDest.isEmpty()) {
        m_baseDestFolder = rememberedBaseDest;
    } else {
        m_baseDestFolder.clear();
        QString defaultDir;
        if (category == RenameCategoryFilter::Images) {
            defaultDir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
        } else if (category == RenameCategoryFilter::Documents) {
            defaultDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        } else if (category == RenameCategoryFilter::Audio) {
            defaultDir = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
        } else if (category == RenameCategoryFilter::Video) {
            defaultDir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        } else if (category == RenameCategoryFilter::Media) {
            int audioCount = 0;
            for (const WizardFileRecord &r : selectedRecords) {
                if (FolderStudioEngine::isAudioExtension(r.ext)) ++audioCount;
            }
            defaultDir = QStandardPaths::writableLocation(
                audioCount > selectedRecords.size() / 2
                    ? QStandardPaths::MusicLocation
                    : QStandardPaths::MoviesLocation);
        }
        if (!defaultDir.isEmpty() && QDir(defaultDir).exists()) {
            m_baseDestFolder = defaultDir;
        }
    }

    const QString trimmedSuggestion = suggestedNewFolderName.trimmed();
    m_editCustomFolder->blockSignals(true);
    m_editCustomFolder->setText(trimmedSuggestion);
    m_editCustomFolder->blockSignals(false);

    // Detect if this Audio batch contains real tagged album(s) vs loose Singles/Recordings
    bool hasAudioAlbum = false;
    if (category == RenameCategoryFilter::Audio) {
        for (const WizardFileRecord &r : m_records) {
            if (!r.album.trimmed().isEmpty()) {
                hasAudioAlbum = true;
                break;
            }
        }
    }

    // Cache companion & extra files once per configure() so typing in custom folder/prefix never rescans disk per keystroke
    m_unbatchedAudioLeftoverCount = 0;
    m_unbatchedAudioFolders.clear();
    m_cachedAudioCompanions = (category == RenameCategoryFilter::Audio)
        ? collectAudioCompanionFiles()
        : QHash<QString, QStringList>{};
    if (category == RenameCategoryFilter::Audio && !m_records.isEmpty()) {
        QString rootClean = QFileInfo(m_sourceFolder).canonicalFilePath();
        if (rootClean.isEmpty()) rootClean = QDir::cleanPath(m_sourceFolder);
        QHash<QString, QSet<QString>> batchedByDir;
        for (const WizardFileRecord &r : m_records) {
            const QString dirPath = QDir::cleanPath(QFileInfo(r.path).absolutePath());
            if (!dirPath.isEmpty()) batchedByDir[dirPath].insert(QDir::cleanPath(r.path));
        }
        for (auto it = batchedByDir.constBegin(); it != batchedByDir.constEnd(); ++it) {
            QString canonDir = QFileInfo(it.key()).canonicalFilePath();
            if (canonDir.isEmpty()) canonDir = it.key();
            if (canonDir == rootClean && batchedByDir.size() > 1) continue;
            const QFileInfoList entries = QDir(it.key()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks);
            int dirUnbatched = 0;
            for (const QFileInfo &fi : entries) {
                if (FolderStudioEngine::isAudioExtension(fi.suffix().toLower()) &&
                    !it.value().contains(QDir::cleanPath(fi.absoluteFilePath()))) {
                    ++dirUnbatched;
                }
            }
            if (dirUnbatched > 0) {
                m_unbatchedAudioLeftoverCount += dirUnbatched;
                m_unbatchedAudioFolders.append(QFileInfo(it.key()).fileName());
            }
        }
    }
    const bool hasCompanions = !m_cachedAudioCompanions.isEmpty();
    if (m_chkIncludeAlbumFiles) {
        m_chkIncludeAlbumFiles->blockSignals(true);
        m_chkIncludeAlbumFiles->setVisible(hasCompanions);
        m_chkIncludeAlbumFiles->setChecked(hasCompanions);
        m_chkIncludeAlbumFiles->blockSignals(false);
    }

    // Reset optional subfolder & rename checkboxes
    const bool useSubfoldersByDefault = hasAudioAlbum || !trimmedSuggestion.isEmpty();
    m_chkSubfolders->blockSignals(true);
    m_chkSubfolders->setChecked(useSubfoldersByDefault);
    m_chkSubfolders->blockSignals(false);
    m_comboSubfolders->setVisible(useSubfoldersByDefault);

    m_chkRename->blockSignals(true);
    m_chkRename->setChecked(false);
    m_chkRename->blockSignals(false);
    m_comboRenameStyle->setVisible(false);
    m_editCustomPrefix->setVisible(false);

    populateSubfolderModes(!trimmedSuggestion.isEmpty(), hasAudioAlbum);
    populateRenameStyles();
    updateCustomFolderFieldVisibility();
    rebuildPlanAndTree();
}

void FolderSavePlannerPage::populateSubfolderModes(bool preferCustomFolder, bool preferAudioAlbumStructure)
{
    bool hasLoc = false, hasCam = false, hasArtist = false;
    QSet<QString> exts;
    bool hasSmall = false, hasMed = false, hasLarge = false;
    constexpr qint64 k10MB = 10LL * 1024 * 1024;
    constexpr qint64 k200MB = 200LL * 1024 * 1024;

    for (const WizardFileRecord &r : m_records) {
        if (!r.location.isEmpty()) hasLoc = true;
        if (!r.camera.isEmpty()) hasCam = true;
        if (!r.artist.isEmpty() || !r.albumArtist.isEmpty()) hasArtist = true;
        if (!r.ext.isEmpty()) exts.insert(r.ext.toLower());
        if (r.sizeBytes < k10MB) hasSmall = true;
        else if (r.sizeBytes <= k200MB) hasMed = true;
        else hasLarge = true;
    }
    const int sizeTiers = (hasSmall ? 1 : 0) + (hasMed ? 1 : 0) + (hasLarge ? 1 : 0);

    m_comboSubfolders->blockSignals(true);
    m_comboSubfolders->clear();

    if (m_category == RenameCategoryFilter::Audio) {
        m_comboSubfolders->addItem(tr("Artist / Year - Album (Artist/YYYY - Album)"), static_cast<int>(SubfolderMode::ArtistYearAlbum));
        m_comboSubfolders->addItem(tr("Artist / Album"), static_cast<int>(SubfolderMode::ArtistAlbum));
        m_comboSubfolders->addItem(tr("Year - Album (YYYY - Album)"), static_cast<int>(SubfolderMode::YearAlbum));
        m_comboSubfolders->addItem(tr("Custom folder name"), static_cast<int>(SubfolderMode::CustomFolder));
        if (hasArtist) {
            m_comboSubfolders->addItem(tr("By artist"), static_cast<int>(SubfolderMode::ByArtist));
        }
        m_comboSubfolders->addItem(tr("By year (YYYY)"), static_cast<int>(SubfolderMode::ByYear));
        if (exts.size() >= 2) {
            m_comboSubfolders->addItem(tr("By format (FLAC, MP3...)"), static_cast<int>(SubfolderMode::ByFormat));
        }
        if (sizeTiers >= 2) {
            m_comboSubfolders->addItem(tr("By file size"), static_cast<int>(SubfolderMode::BySize));
        }

        const SubfolderMode targetMode = preferAudioAlbumStructure
            ? SubfolderMode::ArtistYearAlbum
            : (preferCustomFolder ? SubfolderMode::CustomFolder : SubfolderMode::ArtistYearAlbum);
        const int defaultIdx = m_comboSubfolders->findData(static_cast<int>(targetMode));
        m_comboSubfolders->setCurrentIndex(defaultIdx >= 0 ? defaultIdx : 0);
        m_comboSubfolders->blockSignals(false);
        return;
    }

    m_comboSubfolders->addItem(tr("Custom folder name"), static_cast<int>(SubfolderMode::CustomFolder));
    m_comboSubfolders->addItem(tr("Year / Custom folder name (YYYY/Name)"), static_cast<int>(SubfolderMode::YearAndCustom));
    m_comboSubfolders->addItem(tr("By year (YYYY)"), static_cast<int>(SubfolderMode::ByYear));
    m_comboSubfolders->addItem(tr("By year and month (YYYY/MM)"), static_cast<int>(SubfolderMode::ByYearMonth));
    if (m_category == RenameCategoryFilter::Documents) {
        m_comboSubfolders->addItem(tr("By document type (PDF, Office, Text)"), static_cast<int>(SubfolderMode::ByType));
    }
    if (m_category == RenameCategoryFilter::Images && hasLoc) {
        m_comboSubfolders->addItem(tr("By location"), static_cast<int>(SubfolderMode::ByLocation));
    }
    if (m_category == RenameCategoryFilter::Images && hasCam) {
        m_comboSubfolders->addItem(tr("By camera"), static_cast<int>(SubfolderMode::ByCamera));
    }
    if (exts.size() >= 2) {
        m_comboSubfolders->addItem(tr("By format (PDF, JPG...)"), static_cast<int>(SubfolderMode::ByFormat));
    }
    if (sizeTiers >= 2) {
        m_comboSubfolders->addItem(tr("By file size"), static_cast<int>(SubfolderMode::BySize));
    }
    if (m_category == RenameCategoryFilter::Media && hasArtist) {
        m_comboSubfolders->addItem(tr("By artist"), static_cast<int>(SubfolderMode::ByArtist));
    }

    const int defaultIdx = preferCustomFolder
        ? m_comboSubfolders->findData(static_cast<int>(SubfolderMode::CustomFolder))
        : 0;
    m_comboSubfolders->setCurrentIndex(defaultIdx >= 0 ? defaultIdx : 0);
    m_comboSubfolders->blockSignals(false);
}

void FolderSavePlannerPage::updateCustomFolderFieldVisibility()
{
    const bool enabled = m_chkSubfolders && m_chkSubfolders->isChecked();
    const auto mode = static_cast<SubfolderMode>(m_comboSubfolders->currentData().toInt());
    const bool needsInput = enabled && (mode == SubfolderMode::CustomFolder || mode == SubfolderMode::YearAndCustom);
    if (m_editCustomFolder) {
        m_editCustomFolder->setVisible(needsInput);
    }
}

void FolderSavePlannerPage::populateRenameStyles()
{
    m_comboRenameStyle->blockSignals(true);
    m_comboRenameStyle->clear();
    if (m_category == RenameCategoryFilter::Audio) {
        m_comboRenameStyle->addItem(tr("Track # - Title (01 - Song)"), static_cast<int>(RenameStyle::TrackAndTitle));
        m_comboRenameStyle->addItem(tr("Track # - Artist - Title (01 - Artist - Song)"), static_cast<int>(RenameStyle::TrackArtistTitle));
        if (m_records.size() == 1) {
            m_comboRenameStyle->addItem(tr("Artist - Title (Artist - Song)"), static_cast<int>(RenameStyle::ArtistAndTitle));
        }
        m_comboRenameStyle->addItem(tr("Folder name + number (Folder_001)"), static_cast<int>(RenameStyle::FolderAndNumber));
        m_comboRenameStyle->addItem(tr("Custom prefix + number"), static_cast<int>(RenameStyle::CustomPrefixAndNumber));
        m_comboRenameStyle->setCurrentIndex(0);
        m_comboRenameStyle->blockSignals(false);
        return;
    }
    m_comboRenameStyle->addItem(tr("Folder name + number (Folder_001)"), static_cast<int>(RenameStyle::FolderAndNumber));
    m_comboRenameStyle->addItem(tr("Date + number (2024-08-12_001)"), static_cast<int>(RenameStyle::DateAndNumber));
    if (m_category == RenameCategoryFilter::Images) {
        m_comboRenameStyle->addItem(tr("Date + location + number (2024-08-12_City_001)"), static_cast<int>(RenameStyle::DateLocationAndNumber));
    }
    m_comboRenameStyle->addItem(tr("Custom prefix + number"), static_cast<int>(RenameStyle::CustomPrefixAndNumber));
    m_comboRenameStyle->setCurrentIndex(0);
    m_comboRenameStyle->blockSignals(false);
}

QHash<QString, QStringList> FolderSavePlannerPage::collectAudioCompanionFiles() const
{
    QHash<QString, QStringList> result;
    if (m_category != RenameCategoryFilter::Audio || m_records.isEmpty()) return result;

    QString rootClean = QFileInfo(m_sourceFolder).canonicalFilePath();
    if (rootClean.isEmpty()) rootClean = QDir::cleanPath(m_sourceFolder);

    // Group batched audio paths per source directory so we can verify no other audio tracks remain behind
    QHash<QString, QSet<QString>> batchedByDir;
    for (const WizardFileRecord &r : m_records) {
        const QString dirPath = QDir::cleanPath(QFileInfo(r.path).absolutePath());
        if (!dirPath.isEmpty()) batchedByDir[dirPath].insert(QDir::cleanPath(r.path));
    }

    for (auto it = batchedByDir.constBegin(); it != batchedByDir.constEnd(); ++it) {
        const QString &dirPath = it.key();
        const QSet<QString> &batchPaths = it.value();

        // Never grab companion files from the scan root itself unless the user opened that single album folder directly
        QString canonDir = QFileInfo(dirPath).canonicalFilePath();
        if (canonDir.isEmpty()) canonDir = dirPath;
        if (canonDir == rootClean && batchedByDir.size() > 1) continue;

        const QDir dir(dirPath);
        if (!dir.exists()) continue;

        const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks);

        // Safety check: only auto-carry companion files when ALL audio files in this subfolder are in the current batch
        bool hasUnbatchedAudio = false;
        for (const QFileInfo &fi : entries) {
            if (FolderStudioEngine::isAudioExtension(fi.suffix().toLower()) &&
                !batchPaths.contains(QDir::cleanPath(fi.absoluteFilePath()))) {
                hasUnbatchedAudio = true;
                break;
            }
        }
        if (hasUnbatchedAudio) continue;

        const QStringList found = FolderStudioEngine::listAudioFolderExtraFiles(dirPath);
        if (!found.isEmpty()) {
            result.insert(dirPath, found);
        }
    }

    // For multi-disc albums (Cd 1, Cd 2, Cd 3 under a shared parent album directory),
    // also include shared parent-folder artwork (e.g. front.jpg, Back.jpg) when all
    // audio files inside that parent album folder are part of the current batch.
    static const QRegularExpression discDirRx(QStringLiteral(R"(^(?:cd|disc|disk)[\s._-]*\d{1,2}\b)"),
                                              QRegularExpression::CaseInsensitiveOption);
    QSet<QString> discParentDirs;
    for (auto it = batchedByDir.constBegin(); it != batchedByDir.constEnd(); ++it) {
        if (discDirRx.match(QFileInfo(it.key()).fileName()).hasMatch()) {
            QDir parentD(it.key());
            if (parentD.cdUp()) {
                const QString pPath = QDir::cleanPath(parentD.absolutePath());
                discParentDirs.insert(pPath);
            }
        }
    }
    QSet<QString> allBatchedPaths;
    for (const WizardFileRecord &r : m_records) {
        allBatchedPaths.insert(QDir::cleanPath(r.path));
    }
    for (const QString &parentPath : discParentDirs) {
        bool anyUnbatchedUnderParent = false;
        QDirIterator pit(parentPath, QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (pit.hasNext()) {
            pit.next();
            const QFileInfo pfi = pit.fileInfo();
            if (FolderStudioEngine::isAudioExtension(pfi.suffix().toLower()) &&
                !allBatchedPaths.contains(QDir::cleanPath(pfi.absoluteFilePath()))) {
                anyUnbatchedUnderParent = true;
                break;
            }
        }
        if (!anyUnbatchedUnderParent) {
            const QStringList parentExtras = FolderStudioEngine::listAudioFolderExtraFiles(parentPath);
            if (!parentExtras.isEmpty()) {
                result.insert(parentPath, parentExtras);
            }
        }
    }

    return result;
}

QString FolderSavePlannerPage::defaultSiblingDestRoot() const
{
    if (m_sourceFolder.isEmpty()) return {};
    QDir d(m_sourceFolder);
    if (d.cdUp()) return d.absolutePath();
    return m_sourceFolder;
}

QString FolderSavePlannerPage::sanitizeHumanFolderName(const QString &raw)
{
    QString s = raw.trimmed();
    s.replace(QLatin1Char('/'), QLatin1Char(' '));
    s.replace(QLatin1Char('\\'), QLatin1Char(' '));
    s.replace(QLatin1Char(':'), QLatin1Char(' '));
    s.replace(QLatin1Char('*'), QLatin1Char(' '));
    s.replace(QLatin1Char('?'), QLatin1Char(' '));
    s.replace(QLatin1Char('"'), QLatin1Char(' '));
    s.replace(QLatin1Char('<'), QLatin1Char(' '));
    s.replace(QLatin1Char('>'), QLatin1Char(' '));
    s.replace(QLatin1Char('|'), QLatin1Char(' '));
    s = s.simplified();
    while (!s.isEmpty() && (s.startsWith(QLatin1Char('.')) || s.startsWith(QLatin1Char(' ')))) {
        s.remove(0, 1);
    }
    s = s.trimmed();
    if (s == QLatin1String(".") || s == QLatin1String("..")) {
        return {};
    }
    return s;
}

QString FolderSavePlannerPage::sanitizeFilenamePart(const QString &raw)
{
    QString s = sanitizeHumanFolderName(raw);
    s.replace(QLatin1Char(' '), QLatin1Char('_'));
    return s;
}

void FolderSavePlannerPage::updateRecordsPreservingSettings(const QVector<WizardFileRecord> &selectedRecords)
{
    m_records = selectedRecords;
    m_unbatchedAudioLeftoverCount = 0;
    m_unbatchedAudioFolders.clear();
    m_cachedAudioCompanions = (m_category == RenameCategoryFilter::Audio)
        ? collectAudioCompanionFiles()
        : QHash<QString, QStringList>{};
    if (m_category == RenameCategoryFilter::Audio && !m_records.isEmpty()) {
        QString rootClean = QFileInfo(m_sourceFolder).canonicalFilePath();
        if (rootClean.isEmpty()) rootClean = QDir::cleanPath(m_sourceFolder);
        QHash<QString, QSet<QString>> batchedByDir;
        for (const WizardFileRecord &r : m_records) {
            const QString dirPath = QDir::cleanPath(QFileInfo(r.path).absolutePath());
            if (!dirPath.isEmpty()) batchedByDir[dirPath].insert(QDir::cleanPath(r.path));
        }
        for (auto it = batchedByDir.constBegin(); it != batchedByDir.constEnd(); ++it) {
            QString canonDir = QFileInfo(it.key()).canonicalFilePath();
            if (canonDir.isEmpty()) canonDir = it.key();
            if (canonDir == rootClean && batchedByDir.size() > 1) continue;
            const QFileInfoList entries = QDir(it.key()).entryInfoList(QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks);
            int dirUnbatched = 0;
            for (const QFileInfo &fi : entries) {
                if (FolderStudioEngine::isAudioExtension(fi.suffix().toLower()) &&
                    !it.value().contains(QDir::cleanPath(fi.absoluteFilePath()))) {
                    ++dirUnbatched;
                }
            }
            if (dirUnbatched > 0) {
                m_unbatchedAudioLeftoverCount += dirUnbatched;
                m_unbatchedAudioFolders.append(QFileInfo(it.key()).fileName());
            }
        }
    }
    const bool hasCompanions = !m_cachedAudioCompanions.isEmpty();
    if (m_chkIncludeAlbumFiles) {
        m_chkIncludeAlbumFiles->setVisible(hasCompanions);
        if (!hasCompanions) {
            m_chkIncludeAlbumFiles->blockSignals(true);
            m_chkIncludeAlbumFiles->setChecked(false);
            m_chkIncludeAlbumFiles->blockSignals(false);
        }
    }
    rebuildPlanAndTree();
}

QString FolderSavePlannerPage::effectiveRootDestination() const
{
    if (m_baseDestFolder.isEmpty()) return {};
    if (m_chkSubfolders && m_chkSubfolders->isChecked()) {
        const auto mode = static_cast<SubfolderMode>(m_comboSubfolders->currentData().toInt());
        if (mode == SubfolderMode::CustomFolder && m_editCustomFolder) {
            const QString customName = sanitizeHumanFolderName(m_editCustomFolder->text());
            if (!customName.isEmpty()) {
                return QDir(m_baseDestFolder).filePath(customName);
            }
        }
    }
    return m_baseDestFolder;
}

void FolderSavePlannerPage::rebuildPlanAndTree()
{
    m_plan.clear();
    m_treeSchema->clear();

    const bool hasDest = !m_baseDestFolder.isEmpty();
    m_lblBaseDest->setText(hasDest ? m_baseDestFolder : tr("No folder selected yet"));
    m_lblBaseDest->setToolTip(m_baseDestFolder);
    m_btnChooseDest->setText(hasDest ? tr("Change...") : tr("Choose..."));

    // Inside-source warning (suppressed when the user explicitly chose "Keep Here")
    if (!m_keepInSourceFolder && hasDest && !m_sourceFolder.isEmpty()) {
        const QString srcClean = QDir::cleanPath(m_sourceFolder);
        const QString dstClean = QDir::cleanPath(m_baseDestFolder);
        const bool isInside = (dstClean == srcClean || dstClean.startsWith(srcClean + QLatin1Char('/')));
        m_lblInsideWarn->setVisible(isInside);
    } else {
        m_lblInsideWarn->setVisible(false);
    }

    const QString virtualBase = hasDest ? m_baseDestFolder : tr("(Chosen Folder)");
    const auto subMode = (m_chkSubfolders && m_chkSubfolders->isChecked())
        ? static_cast<SubfolderMode>(m_comboSubfolders->currentData().toInt())
        : SubfolderMode::None;
    const QString customFolderName = m_editCustomFolder ? sanitizeHumanFolderName(m_editCustomFolder->text()) : QString();
    const bool doRename = m_chkRename && m_chkRename->isChecked();
    const auto renStyle = static_cast<RenameStyle>(m_comboRenameStyle->currentData().toInt());
    const QString customPrefix = sanitizeFilenamePart(m_editCustomPrefix->text());

    // Group records by relative subfolder path inside virtualBase
    struct PlannedRow {
        const WizardFileRecord *rec = nullptr;
        QString relSubDir;
        QString destFileName;
        QString destFullPath;
    };

    QMap<QString, QVector<PlannedRow>> bySubDir;
    qint64 totalBytes = 0;

    // Sort records: for Audio sort by disc/track/filename; otherwise by date then filename
    QVector<const WizardFileRecord *> sortedRecs;
    sortedRecs.reserve(m_records.size());
    for (const WizardFileRecord &r : m_records) {
        sortedRecs.append(&r);
        totalBytes += r.sizeBytes;
    }
    if (m_category == RenameCategoryFilter::Audio) {
        std::sort(sortedRecs.begin(), sortedRecs.end(), [](const WizardFileRecord *a, const WizardFileRecord *b) {
            const int da = a->discNumber > 0 ? a->discNumber : 1;
            const int db = b->discNumber > 0 ? b->discNumber : 1;
            if (da != db) return da < db;
            const int ta = a->trackNumber > 0 ? a->trackNumber : 999999;
            const int tb = b->trackNumber > 0 ? b->trackNumber : 999999;
            if (ta != tb) return ta < tb;
            return a->path.compare(b->path, Qt::CaseInsensitive) < 0;
        });
    } else {
        std::sort(sortedRecs.begin(), sortedRecs.end(), [](const WizardFileRecord *a, const WizardFileRecord *b) {
            if (a->date != b->date) return a->date < b->date;
            return a->path.compare(b->path, Qt::CaseInsensitive) < 0;
        });
    }

    constexpr qint64 k10MB = 10LL * 1024 * 1024;
    constexpr qint64 k200MB = 200LL * 1024 * 1024;
    const QString baseDestLeafLower = hasDest ? QFileInfo(m_baseDestFolder).fileName().toLower() : QString();

    // Detect per-folder compilation / guest-heavy album artist overrides strictly in memory (never mutates file tags).
    // Resolve per-folder artist / compilation classification via AudioAlbumAuditor (single source of truth).
    // Prevents true compilations from exploding into 1-track artist folders AND prevents single-artist
    // releases with a stray TCMP=1 flag (e.g. Greatest Hits) from being misrouted to Various Artists.
    QHash<QString, QString> folderArtistOverride;
    QSet<QString> compilationAlbumKeys;
    if (m_category == RenameCategoryFilter::Audio) {
        const QString srcRootClean = QDir::cleanPath(m_sourceFolder);
        QHash<QString, QVector<const WizardFileRecord *>> recsByDir;
        for (const WizardFileRecord *r : sortedRecs) {
            if (!r->parentDirPath.isEmpty()) {
                recsByDir[r->parentDirPath].append(r);
            }
        }

        for (auto it = recsByDir.cbegin(); it != recsByDir.cend(); ++it) {
            const QString &dirPath = it.key();
            const QVector<const WizardFileRecord *> &dirRecs = it.value();
            if (dirRecs.size() < 2 || QDir::cleanPath(dirPath) == srcRootClean) continue;

            QList<AudioAlbumAuditor::TrackInput> inputs;
            inputs.reserve(dirRecs.size());
            for (const WizardFileRecord *r : dirRecs) {
                AudioAlbumAuditor::TrackInput ti;
                ti.filePath = r->path;
                ti.metadata.album = r->album;
                ti.metadata.artist = r->artist;
                ti.metadata.albumArtist = r->albumArtist;
                ti.metadata.title = r->title;
                ti.metadata.year = r->year;
                ti.metadata.trackNumber = r->trackNumber > 0 ? QString::number(r->trackNumber) : QString();
                ti.metadata.discNumber = r->discNumber > 0 ? QString::number(r->discNumber) : QString();
                ti.metadata.isCompilation = r->isCompilation;
                inputs.append(ti);
            }
            AudioAlbumAuditor::AuditOptions opts;
            opts.albumFolderPath = dirPath;
            opts.checkFolderCover = false;
            opts.checkCueSheets = false;
            opts.treatAsAlbum = true;
            const AudioAlbumAuditor::AuditReport rep = AudioAlbumAuditor::audit(inputs, opts);

            if (rep.isCompilation) {
                folderArtistOverride.insert(dirPath, tr("Various Artists"));
            } else if (!rep.dominantAlbumArtist.isEmpty()
                       && rep.dominantAlbumArtist.compare(QLatin1String("Various Artists"), Qt::CaseInsensitive) != 0) {
                folderArtistOverride.insert(dirPath, sanitizeHumanFolderName(rep.dominantAlbumArtist));
            } else if (!rep.dominantArtist.isEmpty()) {
                folderArtistOverride.insert(dirPath, sanitizeHumanFolderName(rep.dominantArtist));
            }
        }

        // Also detect compilations already split across multiple artist folders (e.g. "Queen/Classic Rock 100",
        // "Led Zeppelin/Classic Rock 100") where >= 4 distinct base artists share the same non-empty Album title.
        QHash<QString, QSet<QString>> artistsByAlbum;
        QHash<QString, QSet<QString>> specificAAByAlbum;
        for (const WizardFileRecord *r : sortedRecs) {
            const QString albLow = sanitizeHumanFolderName(r->album).toLower();
            if (albLow.isEmpty()) continue;
            const QString base = AudioAlbumAuditor::extractBaseArtist(r->artist);
            if (!base.isEmpty()) artistsByAlbum[albLow].insert(base);
            const QString aa = sanitizeHumanFolderName(r->albumArtist);
            if (!aa.isEmpty() && aa.compare(QLatin1String("Various Artists"), Qt::CaseInsensitive) != 0) {
                specificAAByAlbum[albLow].insert(aa.toLower());
            }
        }
        for (auto ait = artistsByAlbum.cbegin(); ait != artistsByAlbum.cend(); ++ait) {
            if (ait.value().size() >= 4 && specificAAByAlbum.value(ait.key()).size() != 1) {
                compilationAlbumKeys.insert(ait.key());
            }
        }
    }

    auto rawAudioArtistFolder = [&folderArtistOverride, &compilationAlbumKeys](const WizardFileRecord *r) -> QString {
        if (!r->parentDirPath.isEmpty()) {
            const auto ov = folderArtistOverride.constFind(r->parentDirPath);
            if (ov != folderArtistOverride.constEnd() && !ov.value().isEmpty()) {
                return ov.value();
            }
        }
        const QString albLow = sanitizeHumanFolderName(r->album).toLower();
        if (!albLow.isEmpty() && compilationAlbumKeys.contains(albLow)) {
            return tr("Various Artists");
        }
        const QString raw = !r->albumArtist.isEmpty() ? r->albumArtist : r->artist;
        const QString clean = sanitizeHumanFolderName(raw);
        return clean.isEmpty() ? tr("Unknown Artist") : clean;
    };

    // Unify case-only folder variants on case-sensitive Linux filesystems (e.g. "Nightwish" vs "NIGHTWISH").
    // Prefer an existing destination folder name first, otherwise prefer mixed-case ("Nightwish") over
    // ALL-CAPS / all-lowercase, breaking ties by frequency.
    auto isMixedCase = [](const QString &s) -> bool {
        bool hasUpper = false;
        bool hasLower = false;
        for (const QChar ch : s) {
            if (ch.isUpper()) hasUpper = true;
            else if (ch.isLower()) hasLower = true;
            if (hasUpper && hasLower) return true;
        }
        return false;
    };

    QHash<QString, QString> canonicalArtistByLower;
    QHash<QString, QString> canonicalAlbumByKey;
    if (m_category == RenameCategoryFilter::Audio) {
        if (hasDest) {
            const QFileInfoList existingArtists = QDir(m_baseDestFolder).entryInfoList(
                QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
            for (const QFileInfo &fi : existingArtists) {
                const QString name = fi.fileName();
                canonicalArtistByLower.insert(name.toLower(), name);
            }
        }
        QHash<QString, QHash<QString, int>> artistVariants;
        QHash<QString, QHash<QString, int>> albumVariants;
        for (const WizardFileRecord *r : sortedRecs) {
            const QString art = rawAudioArtistFolder(r);
            const QString artLow = art.toLower();
            artistVariants[artLow][art] += 1;

            const QString alb = sanitizeHumanFolderName(r->album);
            if (!alb.isEmpty()) {
                const QString albKey = artLow + QLatin1Char('|') + alb.toLower();
                albumVariants[albKey][alb] += 1;
            }
        }
        auto pickBestVariant = [&](const QHash<QString, int> &counts) -> QString {
            QString best;
            bool bestMixed = false;
            int bestCount = -1;
            for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
                const bool mixed = isMixedCase(it.key());
                const int cnt = it.value();
                if (best.isEmpty() || (mixed && !bestMixed) || (mixed == bestMixed && cnt > bestCount)) {
                    best = it.key();
                    bestMixed = mixed;
                    bestCount = cnt;
                }
            }
            return best;
        };
        for (auto it = artistVariants.cbegin(); it != artistVariants.cend(); ++it) {
            if (!canonicalArtistByLower.contains(it.key())) {
                canonicalArtistByLower.insert(it.key(), pickBestVariant(it.value()));
            }
        }
        for (auto it = albumVariants.cbegin(); it != albumVariants.cend(); ++it) {
            canonicalAlbumByKey.insert(it.key(), pickBestVariant(it.value()));
        }
    }

    auto resolveAudioArtistFolder = [&rawAudioArtistFolder, &canonicalArtistByLower](const WizardFileRecord *r) -> QString {
        const QString raw = rawAudioArtistFolder(r);
        return canonicalArtistByLower.value(raw.toLower(), raw);
    };

    // Determine per-folder (and per-compilation-album) release year for Audio:
    // - If all tracks in a source folder (or across a multi-folder compilation album) share one single release year,
    //   use that uniform release year.
    // - If a folder or compilation has mixed per-track years or no year, omit the year in folder names
    //   so the compilation is never split across multiple year folders.
    QHash<QString, QSet<QString>> audioYearsByDir;
    QHash<QString, QSet<QString>> compilationYearsByAlbum;
    if (m_category == RenameCategoryFilter::Audio) {
        for (const WizardFileRecord *r : sortedRecs) {
            const QString y = r->year.trimmed();
            if (!r->parentDirPath.isEmpty() && !y.isEmpty()) {
                audioYearsByDir[r->parentDirPath].insert(y);
            }
            if (!y.isEmpty() && resolveAudioArtistFolder(r).compare(tr("Various Artists"), Qt::CaseInsensitive) == 0) {
                const QString albLow = sanitizeHumanFolderName(r->album).toLower();
                if (!albLow.isEmpty()) {
                    compilationYearsByAlbum[albLow].insert(y);
                }
            }
        }
    }
    QHash<QString, QString> folderUniformYear;
    for (auto it = audioYearsByDir.cbegin(); it != audioYearsByDir.cend(); ++it) {
        folderUniformYear.insert(it.key(), (it.value().size() == 1) ? *it.value().cbegin() : QString());
    }
    QHash<QString, QString> compAlbumUniformYear;
    for (auto it = compilationYearsByAlbum.cbegin(); it != compilationYearsByAlbum.cend(); ++it) {
        compAlbumUniformYear.insert(it.key(), (it.value().size() == 1) ? *it.value().cbegin() : QString());
    }

    auto resolveAudioAlbumFolder = [this, &folderUniformYear, &compAlbumUniformYear, &rawAudioArtistFolder, &resolveAudioArtistFolder, &canonicalAlbumByKey](const WizardFileRecord *r, bool includeYear) -> QString {
        QString alb = sanitizeHumanFolderName(r->album);
        if (!alb.isEmpty()) {
            const QString albKey = rawAudioArtistFolder(r).toLower() + QLatin1Char('|') + alb.toLower();
            alb = canonicalAlbumByKey.value(albKey, alb);
        }
        if (alb.isEmpty()) {
            // Respect existing subfolder name when album tag is missing
            const QString srcClean = QDir::cleanPath(m_sourceFolder);
            if (!r->parentDirPath.isEmpty() && r->parentDirPath != srcClean && !r->parentDirName.isEmpty()) {
                alb = sanitizeHumanFolderName(r->parentDirName);
            }
        }
        if (alb.isEmpty()) alb = tr("Unknown Album");
        QString yr;
        if (resolveAudioArtistFolder(r).compare(tr("Various Artists"), Qt::CaseInsensitive) == 0) {
            const QString albLow = sanitizeHumanFolderName(r->album).toLower();
            yr = compAlbumUniformYear.value(albLow);
        } else {
            yr = sanitizeHumanFolderName(folderUniformYear.contains(r->parentDirPath)
                ? folderUniformYear.value(r->parentDirPath)
                : r->year.trimmed());
        }
        if (includeYear && !yr.isEmpty()) {
            // Avoid duplicating year if album/folder already starts with "YYYY - "
            if (!alb.startsWith(yr + QStringLiteral(" - ")) && !alb.startsWith(yr + QLatin1Char(' '))) {
                return QStringLiteral("%1 - %2").arg(yr, alb);
            }
        }
        return alb;
    };

    // Track which source dirs map to which destination subdirs (with track counts for majority cover routing)
    QHash<QString, QSet<QString>> srcDirToDestSubs;
    QHash<QString, QHash<QString, int>> srcDirDestCounts;

    for (const WizardFileRecord *r : sortedRecs) {
        QString sub;
        switch (subMode) {
        case SubfolderMode::None:
            break;
        case SubfolderMode::CustomFolder:
            sub = customFolderName; // Empty custom name cleanly drops into base folder without blocking!
            break;
        case SubfolderMode::YearAndCustom: {
            const QString cleanYr = sanitizeHumanFolderName(r->year);
            const QString yr = !cleanYr.isEmpty()
                ? cleanYr
                : (r->date.isValid() ? r->date.toString(QStringLiteral("yyyy")) : tr("No date"));
            sub = customFolderName.isEmpty() ? yr : QStringLiteral("%1/%2").arg(yr, customFolderName);
            break;
        }
        case SubfolderMode::ByYear: {
            const QString cleanYr = sanitizeHumanFolderName(r->year);
            sub = !cleanYr.isEmpty()
                ? cleanYr
                : (r->date.isValid() ? r->date.toString(QStringLiteral("yyyy")) : tr("No date"));
            break;
        }
        case SubfolderMode::ByYearMonth:
            sub = r->date.isValid()
                ? r->date.toString(QStringLiteral("yyyy/MM"))
                : tr("No date");
            break;
        case SubfolderMode::ByLocation: {
            QString loc = r->location;
            const int paren = loc.indexOf(QLatin1String(" ("));
            if (paren > 0) loc = loc.left(paren).trimmed();
            const QString cleanLoc = sanitizeHumanFolderName(loc);
            sub = cleanLoc.isEmpty() ? tr("No location") : cleanLoc;
            break;
        }
        case SubfolderMode::ByCamera: {
            QString cam = r->camera;
            cam.replace(QLatin1Char('_'), QLatin1Char(' '));
            const QString cleanCam = sanitizeHumanFolderName(cam);
            sub = cleanCam.isEmpty() ? tr("Other Photos") : cleanCam;
            break;
        }
        case SubfolderMode::ByFormat:
            sub = r->ext.isEmpty() ? tr("Other") : r->ext.toUpper();
            break;
        case SubfolderMode::BySize:
            if (r->sizeBytes < k10MB) sub = tr("Small (under 10 MB)");
            else if (r->sizeBytes <= k200MB) sub = tr("Medium (10-200 MB)");
            else sub = tr("Large (over 200 MB)");
            break;
        case SubfolderMode::ByArtist:
            sub = resolveAudioArtistFolder(r);
            break;
        case SubfolderMode::ArtistYearAlbum: {
            const QString artDir = resolveAudioArtistFolder(r);
            const QString albDir = resolveAudioAlbumFolder(r, true);
            // Avoid Artist/Artist/Album if destination base folder is already that artist folder
            sub = (!baseDestLeafLower.isEmpty() && baseDestLeafLower == artDir.toLower())
                ? albDir
                : QStringLiteral("%1/%2").arg(artDir, albDir);
            break;
        }
        case SubfolderMode::ArtistAlbum: {
            const QString artDir = resolveAudioArtistFolder(r);
            const QString albDir = resolveAudioAlbumFolder(r, false);
            sub = (!baseDestLeafLower.isEmpty() && baseDestLeafLower == artDir.toLower())
                ? albDir
                : QStringLiteral("%1/%2").arg(artDir, albDir);
            break;
        }
        case SubfolderMode::YearAlbum:
            sub = resolveAudioAlbumFolder(r, true);
            break;
        case SubfolderMode::ByType: {
            const QString e = r->ext.toLower();
            if (e == QLatin1String("pdf")) {
                sub = QStringLiteral("PDF");
            } else if (e == QLatin1String("txt") || e == QLatin1String("md") || e == QLatin1String("csv")) {
                sub = tr("Text");
            } else {
                sub = tr("Office");
            }
            break;
        }
        }
        bySubDir[sub].append({r, sub, QString(), QString()});
        const QString srcDir = QDir::cleanPath(QFileInfo(r->path).absolutePath());
        if (!srcDir.isEmpty()) {
            srcDirToDestSubs[srcDir].insert(sub);
            srcDirDestCounts[srcDir][sub] += 1;
            // Also map shared parent album dir of disc subfolders (Cd 1 / Cd 2 / Cd 3) so parent front.jpg / Back.jpg move along
            static const QRegularExpression discSubRx(QStringLiteral(R"(^(?:cd|disc|disk)[\s._-]*\d{1,2}\b)"),
                                                      QRegularExpression::CaseInsensitiveOption);
            if (m_category == RenameCategoryFilter::Audio &&
                discSubRx.match(QFileInfo(srcDir).fileName()).hasMatch()) {
                QDir parentD(srcDir);
                if (parentD.cdUp()) {
                    const QString parentClean = QDir::cleanPath(parentD.absolutePath());
                    srcDirToDestSubs[parentClean].insert(sub);
                    srcDirDestCounts[parentClean][sub] += 1;
                }
            }
        }
    }

    // Build exact filenames & MovePlanItem entries (per-folder sequential numbering when renaming)
    const QString baseFolderLabel = hasDest ? QFileInfo(m_baseDestFolder).fileName() : tr("Folder");

    QSet<QString> claimedDestLower;
    for (auto it = bySubDir.begin(); it != bySubDir.end(); ++it) {
        const QString &sub = it.key();
        QVector<PlannedRow> &rows = it.value();
        const QString dirPath = sub.isEmpty()
            ? virtualBase
            : QDir(virtualBase).filePath(sub);
        const QString leafFolderName = sub.isEmpty() ? baseFolderLabel : QFileInfo(sub).fileName();

        // Detect multi-disc audio albums landing in a single folder so we automatically prefix CD1 - / CD2 - ...
        bool isMultiDiscAlbum = false;
        if (m_category == RenameCategoryFilter::Audio) {
            QSet<int> discNums;
            for (const PlannedRow &row : rows) {
                if (row.rec && row.rec->discNumber > 0) discNums.insert(row.rec->discNumber);
            }
            if (discNums.size() >= 2) {
                isMultiDiscAlbum = true;
                std::stable_sort(rows.begin(), rows.end(), [](const PlannedRow &a, const PlannedRow &b) {
                    const int da = (a.rec && a.rec->discNumber > 0) ? a.rec->discNumber : 1;
                    const int db = (b.rec && b.rec->discNumber > 0) ? b.rec->discNumber : 1;
                    if (da != db) return da < db;
                    const int ta = (a.rec && a.rec->trackNumber > 0) ? a.rec->trackNumber : 999999;
                    const int tb = (b.rec && b.rec->trackNumber > 0) ? b.rec->trackNumber : 999999;
                    if (ta != tb) return ta < tb;
                    return a.rec->fileNameLower.localeAwareCompare(b.rec->fileNameLower) < 0;
                });
            }
        }

        int seq = 1;
        for (PlannedRow &row : rows) {
            const QFileInfo fi(row.rec->path);
            const QString ext = fi.suffix();
            QString targetName = fi.fileName();

            if (doRename) {
                QString stem;
                const int curSeq = seq++;
                const QString num = QStringLiteral("%1").arg(curSeq, 3, 10, QLatin1Char('0'));
                if (renStyle == RenameStyle::TrackAndTitle ||
                    renStyle == RenameStyle::TrackArtistTitle ||
                    renStyle == RenameStyle::ArtistAndTitle) {
                    const int trackNo = row.rec->trackNumber > 0 ? row.rec->trackNumber : curSeq;
                    const QString tNum = QStringLiteral("%1").arg(trackNo, 2, 10, QLatin1Char('0'));
                    QString cleanTitle = sanitizeHumanFolderName(row.rec->title);
                    if (cleanTitle.isEmpty()) cleanTitle = sanitizeHumanFolderName(fi.completeBaseName());
                    if (cleanTitle.isEmpty()) cleanTitle = QStringLiteral("Track_%1").arg(tNum);
                    const QString cleanArtist = sanitizeHumanFolderName(
                        !row.rec->artist.isEmpty() ? row.rec->artist : row.rec->albumArtist);
                    if (renStyle == RenameStyle::TrackAndTitle) {
                        stem = QStringLiteral("%1 - %2").arg(tNum, cleanTitle);
                    } else if (renStyle == RenameStyle::TrackArtistTitle) {
                        stem = cleanArtist.isEmpty()
                            ? QStringLiteral("%1 - %2").arg(tNum, cleanTitle)
                            : QStringLiteral("%1 - %2 - %3").arg(tNum, cleanArtist, cleanTitle);
                    } else {
                        stem = cleanArtist.isEmpty()
                            ? cleanTitle
                            : QStringLiteral("%1 - %2").arg(cleanArtist, cleanTitle);
                    }
                } else if (renStyle == RenameStyle::FolderAndNumber) {
                    const QString base = sanitizeFilenamePart(leafFolderName);
                    stem = QStringLiteral("%1_%2").arg(base.isEmpty() ? QStringLiteral("File") : base, num);
                } else if (renStyle == RenameStyle::DateAndNumber) {
                    const QString d = row.rec->date.isValid()
                        ? row.rec->date.toString(QStringLiteral("yyyy-MM-dd"))
                        : QStringLiteral("undated");
                    stem = QStringLiteral("%1_%2").arg(d, num);
                } else if (renStyle == RenameStyle::DateLocationAndNumber) {
                    const QString d = row.rec->date.isValid()
                        ? row.rec->date.toString(QStringLiteral("yyyy-MM-dd"))
                        : QStringLiteral("undated");
                    QString loc = row.rec->location;
                    const int paren = loc.indexOf(QLatin1String(" ("));
                    if (paren > 0) loc = loc.left(paren).trimmed();
                    const QString cleanLoc = sanitizeFilenamePart(loc);
                    stem = cleanLoc.isEmpty()
                        ? QStringLiteral("%1_%2").arg(d, num)
                        : QStringLiteral("%1_%2_%3").arg(d, cleanLoc, num);
                } else {
                    const QString pref = customPrefix.isEmpty() ? QStringLiteral("File") : customPrefix;
                    stem = QStringLiteral("%1_%2").arg(pref, num);
                }
                targetName = ext.isEmpty() ? stem : QStringLiteral("%1.%2").arg(stem, ext);
            }

            // For multi-disc albums consolidated into one folder, automatically prefix CD1 - / CD2 - ...
            // so tracks across discs never interleave alphabetically.
            if (isMultiDiscAlbum && row.rec && row.rec->discNumber > 0) {
                static const QRegularExpression hasCdPrefixRx(QStringLiteral(R"(^(?:cd|disc)\s*\d+[\s._-])"),
                                                              QRegularExpression::CaseInsensitiveOption);
                if (!hasCdPrefixRx.match(targetName).hasMatch()) {
                    targetName = QStringLiteral("CD%1 - %2").arg(row.rec->discNumber).arg(targetName);
                }
            }

            // Guarantee uniqueness within this batch
            QString candidate = QDir(dirPath).filePath(targetName);
            int dupIdx = 1;
            const QFileInfo candFi(targetName);
            while (claimedDestLower.contains(candidate.toLower())) {
                const QString numbered = ext.isEmpty()
                    ? QStringLiteral("%1_%2").arg(candFi.completeBaseName()).arg(dupIdx, 2, 10, QLatin1Char('0'))
                    : QStringLiteral("%1_%2.%3").arg(candFi.completeBaseName()).arg(dupIdx, 2, 10, QLatin1Char('0')).arg(ext);
                candidate = QDir(dirPath).filePath(numbered);
                targetName = numbered;
                ++dupIdx;
            }
            claimedDestLower.insert(candidate.toLower());

            row.destFileName = targetName;
            row.destFullPath = candidate;

            MovePlanItem item;
            item.sourcePath = row.rec->path;
            item.destPath = candidate;
            item.sizeBytes = row.rec->sizeBytes;
            m_plan.append(std::move(item));
        }
    }

    // Optional Audio album companion files (cover.jpg, folder.jpg, .lrc, .cue, .log)
    struct CompanionRow {
        QString sourcePath;
        QString destFullPath;
        QString fileName;
        qint64 sizeBytes = 0;
    };
    QMap<QString, QVector<CompanionRow>> companionsBySubDir;
    int skippedExtraFilesCount = 0;
    bool splitFolderPreventedExtras = false;
    if (m_category == RenameCategoryFilter::Audio) {
        // Use !isHidden() rather than isVisible() because configure() calls rebuildPlanAndTree()
        // before QStackedWidget switches to this page.
        const bool includeExtras = m_chkIncludeAlbumFiles && !m_chkIncludeAlbumFiles->isHidden() && m_chkIncludeAlbumFiles->isChecked();
        auto isArtworkOrBooklet = [](const QFileInfo &fi) -> bool {
            const QString ext = fi.suffix().toLower();
            return ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ||
                   ext == QLatin1String("png") || ext == QLatin1String("webp") ||
                   ext == QLatin1String("pdf");
        };
        auto isReleaseJunk = [](const QFileInfo &fi) -> bool {
            const QString ext = fi.suffix().toLower();
            const QString lowName = fi.fileName().toLower();
            return ext == QLatin1String("url") || ext == QLatin1String("sfv") ||
                   ext == QLatin1String("nfo") || ext == QLatin1String("gif") ||
                   (ext == QLatin1String("txt") && lowName.contains(QLatin1String("torrent")));
        };

        const QHash<QString, QStringList> &compByDir = m_cachedAudioCompanions;
        for (auto it = compByDir.constBegin(); it != compByDir.constEnd(); ++it) {
            const QSet<QString> &destSubs = srcDirToDestSubs.value(it.key());
            QString targetSub;
            bool artworkOnlyMode = false;

            if (destSubs.size() == 1) {
                targetSub = *destSubs.constBegin();
            } else if (destSubs.size() > 1) {
                // If one album destination receives >= 60% of the tracks from this folder,
                // still carry cover artwork & PDF booklets to that majority destination.
                const QHash<QString, int> &counts = srcDirDestCounts.value(it.key());
                int totalTracks = 0;
                int bestCount = 0;
                QString bestSub;
                for (auto cit = counts.cbegin(); cit != counts.cend(); ++cit) {
                    totalTracks += cit.value();
                    if (cit.value() > bestCount) {
                        bestCount = cit.value();
                        bestSub = cit.key();
                    }
                }
                if (totalTracks > 0 && bestCount * 10 >= totalTracks * 6) {
                    targetSub = bestSub;
                    artworkOnlyMode = true;
                } else {
                    skippedExtraFilesCount += it.value().size();
                    splitFolderPreventedExtras = true;
                    continue;
                }
            } else {
                skippedExtraFilesCount += it.value().size();
                continue;
            }
            if (!includeExtras) {
                skippedExtraFilesCount += it.value().size();
                continue;
            }
            const QString destDirPath = targetSub.isEmpty() ? virtualBase : QDir(virtualBase).filePath(targetSub);
            const QDir srcAlbumDir(it.key());
            for (const QString &compPath : it.value()) {
                const QFileInfo cfi(compPath);
                if (isReleaseJunk(cfi)) {
                    ++skippedExtraFilesCount;
                    continue;
                }
                if (artworkOnlyMode && !isArtworkOrBooklet(cfi)) {
                    ++skippedExtraFilesCount;
                    continue;
                }
                // Preserve relative paths for artwork/scans subfolders (e.g. Scans/page1.jpg)
                QString relComp = srcAlbumDir.relativeFilePath(compPath);
                QString destCandidate = QDir(destDirPath).filePath(relComp);
                if (claimedDestLower.contains(destCandidate.toLower())) {
                    // Auto-number colliding companion files (e.g. multi-disc Cd 1/album.cue + Cd 2/album.cue)
                    const QFileInfo relInfo(relComp);
                    const QString relDir = relInfo.path();
                    const QString cStem = relInfo.completeBaseName();
                    const QString cExt = relInfo.suffix();
                    int dupIdx = 2;
                    while (claimedDestLower.contains(destCandidate.toLower())) {
                        const QString numberedName = cExt.isEmpty()
                            ? QStringLiteral("%1_%2").arg(cStem).arg(dupIdx)
                            : QStringLiteral("%1_%2.%3").arg(cStem).arg(dupIdx).arg(cExt);
                        relComp = (relDir.isEmpty() || relDir == QLatin1String("."))
                            ? numberedName
                            : (relDir + QLatin1Char('/') + numberedName);
                        destCandidate = QDir(destDirPath).filePath(relComp);
                        ++dupIdx;
                    }
                }
                claimedDestLower.insert(destCandidate.toLower());

                MovePlanItem item;
                item.sourcePath = compPath;
                item.destPath = destCandidate;
                item.sizeBytes = cfi.size();
                item.reason = tr("Album folder extra file");
                m_plan.append(std::move(item));
                totalBytes += cfi.size();
                companionsBySubDir[targetSub].append({compPath, destCandidate, relComp, cfi.size()});
            }
        }
    }

    // Update leftover safety banner so no audio tracks or extra folder files are ever silently left behind
    if (m_lblFolderLeftoverWarn) {
        QStringList warnings;
        if (m_unbatchedAudioLeftoverCount > 0) {
            warnings << tr("⚠ %1 other audio track(s) in source folder (%2) are NOT included in this move (companion files will stay with them).")
                .arg(m_unbatchedAudioLeftoverCount)
                .arg(m_unbatchedAudioFolders.mid(0, 3).join(QStringLiteral(", ")));
        }
        if (skippedExtraFilesCount > 0) {
            if (splitFolderPreventedExtras) {
                warnings << tr("⚠ Tracks from the same folder are being split into multiple destinations, so %1 extra folder file(s) (covers/booklet/cue) will stay behind.")
                    .arg(skippedExtraFilesCount);
            } else {
                warnings << tr("⚠ %1 extra file(s) in the source album folder (covers, booklet, scans, .cue/.log) are currently excluded and will remain behind.")
                    .arg(skippedExtraFilesCount);
            }
        }
        if (warnings.isEmpty()) {
            m_lblFolderLeftoverWarn->setVisible(false);
        } else {
            m_lblFolderLeftoverWarn->setText(warnings.join(QLatin1Char('\n')));
            m_lblFolderLeftoverWarn->setVisible(true);
        }
    }

    // --- Populate live QTreeWidget schema ---
    const QString baseLabel = hasDest ? QFileInfo(m_baseDestFolder).fileName() : tr("(Choose destination folder)");
    auto *baseNode = new QTreeWidgetItem(m_treeSchema);
    baseNode->setText(0, QStringLiteral("📁 %1").arg(baseLabel.isEmpty() ? m_baseDestFolder : baseLabel));
    baseNode->setText(1, hasDest ? tr("existing folder") : tr("not selected"));
    QFont boldF = baseNode->font(0);
    boldF.setBold(true);
    baseNode->setFont(0, boldF);

    QString primaryIcon = QStringLiteral("📄 ");
    if (m_category == RenameCategoryFilter::Images) primaryIcon = QStringLiteral("🖼 ");
    else if (m_category == RenameCategoryFilter::Audio) primaryIcon = QStringLiteral("🎵 ");
    else if (m_category == RenameCategoryFilter::Video) primaryIcon = QStringLiteral("🎬 ");
    else if (m_category == RenameCategoryFilter::Archives) primaryIcon = QStringLiteral("📦 ");
    else if (m_category == RenameCategoryFilter::Other) primaryIcon = QStringLiteral("🧩 ");

    // Pre-aggregate recursive file counts, byte totals, and direct child folders for every
    // directory prefix so nested paths like "Artist/Year - Album" render as a real folder tree.
    QHash<QString, int> prefixFileCount;
    QHash<QString, qint64> prefixByteTotal;
    QHash<QString, QSet<QString>> prefixChildDirs;
    for (auto it = bySubDir.constBegin(); it != bySubDir.constEnd(); ++it) {
        const QString &sub = it.key();
        if (sub.isEmpty()) continue;
        const QVector<PlannedRow> &rows = it.value();
        const QVector<CompanionRow> comps = companionsBySubDir.value(sub);

        qint64 subBytes = 0;
        for (const PlannedRow &r : rows) subBytes += r.rec->sizeBytes;
        for (const CompanionRow &c : comps) subBytes += c.sizeBytes;
        const int subCount = rows.size() + comps.size();

        const QStringList segs = sub.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        QString acc;
        for (int s = 0; s < segs.size(); ++s) {
            const QString parentAcc = acc;
            acc = acc.isEmpty() ? segs.at(s) : (acc + QLatin1Char('/') + segs.at(s));
            prefixFileCount[acc] += subCount;
            prefixByteTotal[acc] += subBytes;
            if (!parentAcc.isEmpty()) {
                prefixChildDirs[parentAcc].insert(segs.at(s));
            }
        }
    }

    QHash<QString, QTreeWidgetItem *> dirNodeMap;
    auto ensureDirNode = [&](const QString &subPath) -> QTreeWidgetItem * {
        if (subPath.isEmpty()) return baseNode;
        const QStringList segs = subPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        QTreeWidgetItem *parent = baseNode;
        QString acc;
        for (const QString &seg : segs) {
            acc = acc.isEmpty() ? seg : (acc + QLatin1Char('/') + seg);
            auto found = dirNodeMap.constFind(acc);
            if (found != dirNodeMap.constEnd()) {
                parent = found.value();
                continue;
            }
            const bool dirExists = hasDest && QDir(QDir(m_baseDestFolder).filePath(acc)).exists();
            const int cnt = prefixFileCount.value(acc, 0);
            const qint64 bytes = prefixByteTotal.value(acc, 0);
            const int childDirs = prefixChildDirs.value(acc).size();

            auto *node = new QTreeWidgetItem(parent);
            node->setText(0, QStringLiteral("📁 %1").arg(seg));
            QString detail;
            if (childDirs > 0) {
                const QString subDirStr = (childDirs == 1) ? tr("1 folder") : tr("%1 folders").arg(childDirs);
                detail = dirExists
                    ? tr("%1 • %2 file(s) • %3").arg(subDirStr).arg(cnt).arg(FolderStudioEngine::formatBytes(bytes))
                    : tr("new • %1 • %2 file(s) • %3").arg(subDirStr).arg(cnt).arg(FolderStudioEngine::formatBytes(bytes));
            } else {
                detail = dirExists
                    ? tr("%1 file(s) • %2").arg(cnt).arg(FolderStudioEngine::formatBytes(bytes))
                    : tr("new • %1 file(s) • %2").arg(cnt).arg(FolderStudioEngine::formatBytes(bytes));
            }
            node->setText(1, detail);
            node->setFont(0, boldF);
            dirNodeMap.insert(acc, node);
            parent = node;
        }
        return parent;
    };

    constexpr int kMaxPreviewFilesPerFolder = 40;
    for (auto it = bySubDir.constBegin(); it != bySubDir.constEnd(); ++it) {
        const QString &sub = it.key();
        const QVector<PlannedRow> &rows = it.value();
        const QVector<CompanionRow> comps = companionsBySubDir.value(sub);

        QTreeWidgetItem *parentNode = ensureDirNode(sub);

        const int showCount = qMin(rows.size(), kMaxPreviewFilesPerFolder);
        for (int i = 0; i < showCount; ++i) {
            const PlannedRow &r = rows.at(i);
            const QString origName = QFileInfo(r.rec->path).fileName();
            const bool alreadyInPlace = hasDest && (QDir::cleanPath(r.rec->path) == QDir::cleanPath(r.destFullPath));
            const bool isCaseOnlySelf = hasDest && !alreadyInPlace && QFileInfo::exists(r.destFullPath) &&
                (QFileInfo(r.rec->path) == QFileInfo(r.destFullPath));
            const bool destCollision = hasDest && !alreadyInPlace && QFileInfo::exists(r.destFullPath) && !isCaseOnlySelf;
            auto *fileNode = new QTreeWidgetItem(parentNode);
            fileNode->setText(0, QStringLiteral("%1%2").arg(primaryIcon, r.destFileName));
            if (alreadyInPlace) {
                fileNode->setText(1, tr("already in place • %1").arg(FolderStudioEngine::formatBytes(r.rec->sizeBytes)));
            } else if (destCollision) {
                fileNode->setText(1, tr("exists → auto-rename • %1").arg(FolderStudioEngine::formatBytes(r.rec->sizeBytes)));
            } else if (r.destFileName != origName) {
                fileNode->setText(1, tr("was: %1").arg(origName));
            } else {
                fileNode->setText(1, FolderStudioEngine::formatBytes(r.rec->sizeBytes));
            }
        }
        for (const CompanionRow &c : comps) {
            auto *compNode = new QTreeWidgetItem(parentNode);
            const QString extLower = QFileInfo(c.fileName).suffix().toLower();
            const QString cIcon = (extLower == QLatin1String("jpg") || extLower == QLatin1String("jpeg") ||
                                   extLower == QLatin1String("png") || extLower == QLatin1String("webp"))
                ? QStringLiteral("🖼 ") : QStringLiteral("📝 ");
            const bool compInPlace = hasDest && (QDir::cleanPath(c.sourcePath) == QDir::cleanPath(c.destFullPath));
            const bool compCaseSelf = hasDest && !compInPlace && QFileInfo::exists(c.destFullPath) &&
                (QFileInfo(c.sourcePath) == QFileInfo(c.destFullPath));
            const bool compCollision = hasDest && !compInPlace && QFileInfo::exists(c.destFullPath) && !compCaseSelf;
            compNode->setText(0, QStringLiteral("%1%2").arg(cIcon, c.fileName));
            if (compInPlace) {
                compNode->setText(1, tr("already in place • %1").arg(FolderStudioEngine::formatBytes(c.sizeBytes)));
            } else if (compCollision) {
                compNode->setText(1, tr("exists → auto-rename • %1").arg(FolderStudioEngine::formatBytes(c.sizeBytes)));
            } else {
                compNode->setText(1, tr("album file • %1").arg(FolderStudioEngine::formatBytes(c.sizeBytes)));
            }
        }
        if (rows.size() > kMaxPreviewFilesPerFolder) {
            auto *moreNode = new QTreeWidgetItem(parentNode);
            moreNode->setText(0, tr("... and %1 more file(s)").arg(rows.size() - kMaxPreviewFilesPerFolder));
        }
    }

    m_treeSchema->expandAll();

    int movableCount = 0;
    for (const MovePlanItem &m : m_plan) {
        if (!hasDest || QDir::cleanPath(m.sourcePath) != QDir::cleanPath(m.destPath)) {
            ++movableCount;
        }
    }

    const int totalPlanned = m_plan.size();
    const int folderCount = bySubDir.size();
    const QString folderCountStr = (folderCount == 1) ? tr("1 folder") : tr("%1 folders").arg(folderCount);
    m_lblSchemaSummary->setText(tr("%1 file(s) • %2 • %3")
        .arg(totalPlanned).arg(FolderStudioEngine::formatBytes(totalBytes), folderCountStr));

    if (m_btnApply) {
        if (hasDest && movableCount == 0 && totalPlanned > 0) {
            m_btnApply->setText(tr("Already in Place"));
            m_btnApply->setToolTip(tr("All selected files are already in this exact destination"));
            m_btnApply->setEnabled(false);
        } else if (m_keepInSourceFolder) {
            m_btnApply->setText(tr("Organize Here (%1)").arg(movableCount));
            m_btnApply->setToolTip(tr("Reorganize %1 file(s) inside %2").arg(movableCount).arg(effectiveRootDestination()));
            m_btnApply->setEnabled(hasDest && movableCount > 0);
        } else {
            m_btnApply->setText(tr("Move %1 Files").arg(movableCount));
            m_btnApply->setToolTip(hasDest
                ? tr("Move %1 file(s) to %2").arg(movableCount).arg(effectiveRootDestination())
                : tr("Choose a destination folder on the left to enable moving"));
            m_btnApply->setEnabled(hasDest && movableCount > 0);
        }
    }
}

void FolderSavePlannerPage::populateTopBar(QWidget *leftParent, QHBoxLayout *leftLay,
                                           QWidget *rightParent, QHBoxLayout *rightLay)
{
    if (!leftParent || !leftLay || !rightParent || !rightLay) return;

    m_btnBack = new QPushButton(tr("Back"), leftParent);
    m_btnBack->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnBack->setCursor(Qt::PointingHandCursor);
    m_btnBack->setFixedHeight(26);
    m_btnBack->setIconSize(QSize(15, 15));
    m_btnBack->setToolTip(tr("Back to Files"));
    connect(m_btnBack, &QPushButton::clicked, this, &FolderSavePlannerPage::backRequested);
    leftLay->addWidget(m_btnBack);

    m_btnIncludeAll = new QPushButton(tr("Include all"), leftParent);
    m_btnIncludeAll->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnIncludeAll->setCursor(Qt::PointingHandCursor);
    m_btnIncludeAll->setFixedHeight(26);
    m_btnIncludeAll->setVisible(false);
    m_btnIncludeAll->setToolTip(tr("Switch from the current group to all files in this category"));
    connect(m_btnIncludeAll, &QPushButton::clicked, this, &FolderSavePlannerPage::includeAllRequested);
    leftLay->addWidget(m_btnIncludeAll);

    m_btnKeepHere = new QPushButton(tr("Keep Here"), rightParent);
    m_btnKeepHere->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnKeepHere->setCursor(Qt::PointingHandCursor);
    m_btnKeepHere->setFixedHeight(26);
    m_btnKeepHere->setIconSize(QSize(15, 15));
    m_btnKeepHere->setToolTip(tr("Reorganize subfolders and filenames inside the current folder without moving files elsewhere"));
    connect(m_btnKeepHere, &QPushButton::clicked, this, [this]() {
        m_keepInSourceFolder = !m_keepInSourceFolder;
        if (m_keepInSourceFolder) {
            if (!m_baseDestFolder.isEmpty() && m_baseDestFolder != m_sourceFolder) {
                m_savedExternalDest = m_baseDestFolder;
            }
            m_baseDestFolder = m_sourceFolder;
            m_btnKeepHere->setText(tr("Move Elsewhere"));
            m_btnKeepHere->setToolTip(tr("Switch back to moving files into another destination folder"));
        } else {
            m_baseDestFolder = !m_savedExternalDest.isEmpty() ? m_savedExternalDest : defaultSiblingDestRoot();
            m_btnKeepHere->setText(tr("Keep Here"));
            m_btnKeepHere->setToolTip(tr("Reorganize subfolders and filenames inside the current folder without moving files elsewhere"));
        }
        if (m_destSectionWidget) {
            m_destSectionWidget->setEnabled(!m_keepInSourceFolder);
        }
        updateThemeIcons();
        rebuildPlanAndTree();
    });
    rightLay->addWidget(m_btnKeepHere);

    m_btnApply = new QPushButton(tr("Move Files"), rightParent);
    m_btnApply->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnApply->setCursor(Qt::PointingHandCursor);
    m_btnApply->setFixedHeight(26);
    m_btnApply->setIconSize(QSize(15, 15));
    m_btnApply->setLayoutDirection(Qt::RightToLeft);
    connect(m_btnApply, &QPushButton::clicked, this, [this]() {
        if (m_plan.isEmpty() || m_baseDestFolder.isEmpty()) return;
        QList<MovePlanItem> effectivePlan;
        effectivePlan.reserve(m_plan.size());
        for (const MovePlanItem &item : m_plan) {
            if (QDir::cleanPath(item.sourcePath) != QDir::cleanPath(item.destPath)) {
                effectivePlan.append(item);
            }
        }
        if (effectivePlan.isEmpty()) return;
        const QString rememberedDest = m_keepInSourceFolder ? m_savedExternalDest : m_baseDestFolder;
        emit confirmMoveRequested(effectivePlan, rememberedDest, effectiveRootDestination());
    });
    rightLay->addWidget(m_btnApply);

    updateThemeIcons();
}

void FolderSavePlannerPage::updateThemeIcons()
{
    const bool isDark = ThemeManager::isDark(ThemeManager::effectivePreset(ThemeManager::currentPreset()));
    const QColor neutralCol = isDark ? QColor("#cbd5e1") : QColor("#334155");
    const QColor blueAccent = isDark ? QColor("#38bdf8") : QColor("#0284c7");

    if (m_btnBack) {
        m_btnBack->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::ArrowLeft, neutralCol, 15));
    }
    if (m_btnKeepHere) {
        const VectorIcons::UiIcon keepIcon = m_keepInSourceFolder
            ? VectorIcons::UiIcon::FolderMove
            : VectorIcons::UiIcon::Folder;
        m_btnKeepHere->setIcon(VectorIcons::createDuotoneUiIcon(keepIcon, blueAccent, 15));
    }
    if (m_btnApply) {
        m_btnApply->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::ArrowRight, Qt::white, 15));
    }
}
