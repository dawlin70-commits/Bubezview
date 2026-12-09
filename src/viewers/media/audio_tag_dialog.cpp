#include "audio_tag_dialog.h"
#include "cover_selection_dialog.h"
#include "theme_manager.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QScrollArea>
#include <QHeaderView>
#include <QFileDialog>
#include <QProgressDialog>
#include <QFileInfo>
#include <QFile>
#include <QDir>
#include <QSet>
#include <QSettings>
#include <QProcess>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QApplication>
#include <QCoreApplication>
#include <QPointer>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QTimer>
#include <QEventLoop>
#include <algorithm>
#include <cmath>

namespace {
constexpr int kFolderCustomTemplateIdx = 5;

/**
 * @brief Formats a duration in milliseconds as mm:ss.
 */
QString formatTrackDuration(qint64 durationMs)
{
    if (durationMs <= 0) return QStringLiteral("00:00");
    const qint64 sec = durationMs / 1000;
    return QStringLiteral("%1:%2")
        .arg(sec / 60, 2, 10, QChar('0'))
        .arg(sec % 60, 2, 10, QChar('0'));
}

} // namespace

AudioTagDialog::AudioTagDialog(const QString &currentFilePath,
                               const QStringList &siblingFiles,
                               QWidget *parent,
                               bool isEmbedded,
                               bool autoDiscoverSiblings)
    : FramelessDialog(parent)
    , m_initialFilePath(currentFilePath)
    , m_isEmbedded(isEmbedded)
{
    setWindowTitle(tr("Album, Folder & Tag Organizer - BubezView"));
    if (m_isEmbedded) {
        setWindowFlags(Qt::Widget);
        headerBar()->setVisible(false);
        container()->setStyleSheet("background: transparent; border: none;");
        // Collapse FramelessDialog's outer padding in embedded mode to eliminate wasted margins
        if (layout()) layout()->setContentsMargins(0, 0, 0, 0);
        if (container()->layout()) container()->layout()->setContentsMargins(0, 0, 0, 0);
        setMinimumSize(600, 340);
    } else {
        setMinimumSize(960, 580);
        resize(1060, 640);
    }

    setupUi();
    if (!currentFilePath.isEmpty()) {
        loadFiles(currentFilePath, siblingFiles, autoDiscoverSiblings);
    }
}

AudioTagDialog::~AudioTagDialog() = default;

void AudioTagDialog::loadFiles(const QString &currentFilePath, const QStringList &siblingFiles, bool autoDiscoverSiblings)
{
    m_initialFilePath = currentFilePath;
    m_candidateFiles.clear();
    m_currentTrackIdx = 0;
    m_newCoverPath.clear();
    m_removeCover = false;
    m_folderManuallyEdited = false;
    m_folderActionStaged = false;
    m_filesActionStaged = false;

    m_isUpdatingUi = true;
    if (m_txtAlbumArtist) m_txtAlbumArtist->clear();
    if (m_txtArtist) m_txtArtist->clear();
    if (m_txtAlbum) m_txtAlbum->clear();
    if (m_txtYear) m_txtYear->clear();
    if (m_txtGenre) m_txtGenre->clear();
    if (m_txtDisc) m_txtDisc->clear();
    if (m_txtComment) m_txtComment->clear();
    if (m_chkCompilation) m_chkCompilation->setChecked(false);
    if (m_customFolderContainer) m_customFolderContainer->setVisible(false);
    m_isUpdatingUi = false;

    static const QStringList audioExts = {
        QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("wav"),
        QStringLiteral("ogg"), QStringLiteral("oga"), QStringLiteral("m4a"),
        QStringLiteral("aac"), QStringLiteral("wma"), QStringLiteral("opus"),
        QStringLiteral("alac"), QStringLiteral("aiff"), QStringLiteral("aif"),
        QStringLiteral("ape"), QStringLiteral("wv"), QStringLiteral("mka"),
        QStringLiteral("mpc"), QStringLiteral("amr"), QStringLiteral("caf"),
        QStringLiteral("dsf"), QStringLiteral("dff")
    };
    for (const QString &path : siblingFiles) {
        const QString ext = QFileInfo(path).suffix().toLower();
        if (audioExts.contains(ext) && !m_candidateFiles.contains(path)) {
            m_candidateFiles.append(path);
        }
    }
    if (autoDiscoverSiblings && m_candidateFiles.size() <= 1 && !m_initialFilePath.isEmpty() && QFileInfo::exists(m_initialFilePath)) {
        const QDir dir = QFileInfo(m_initialFilePath).dir();
        const QFileInfoList entries = dir.entryInfoList(QDir::Files, QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo &fi : entries) {
            if (audioExts.contains(fi.suffix().toLower()) && !m_candidateFiles.contains(fi.absoluteFilePath())) {
                m_candidateFiles.append(fi.absoluteFilePath());
            }
        }
    }
    if (!m_initialFilePath.isEmpty() && !m_candidateFiles.contains(m_initialFilePath) && QFileInfo::exists(m_initialFilePath)) {
        m_candidateFiles.prepend(m_initialFilePath);
    }
    std::sort(m_candidateFiles.begin(), m_candidateFiles.end(), [](const QString &a, const QString &b) {
        return QFileInfo(a).fileName().compare(QFileInfo(b).fileName(), Qt::CaseInsensitive) < 0;
    });

    loadTracks();
}

void AudioTagDialog::refreshTheme()
{
    applyTheme();
    updateHealthBadges();
    updateLivePreviews();
}

void AudioTagDialog::setupUi()
{
    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setContentsMargins(m_isEmbedded ? 4 : 8, m_isEmbedded ? 4 : 6, m_isEmbedded ? 4 : 8, m_isEmbedded ? 4 : 8);
    mainLayout->setSpacing(8);

    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    const QString savedFolderFmt = settings.value(QStringLiteral("audio_tag/custom_folder_format"),
                                                  QStringLiteral("{album_artist} - ({year}) {album}")).toString();

    // 1. Top Bar: Album / Track Scope Switch on left + 4 dedicated 1:1 section badges on right
    auto *reportBar = new QFrame(this);
    reportBar->setObjectName(QStringLiteral("FolderReportBar"));
    auto *reportLayout = new QHBoxLayout(reportBar);
    reportLayout->setContentsMargins(8, 5, 8, 5);
    reportLayout->setSpacing(6);

    auto *scopePill = new QFrame(reportBar);
    scopePill->setObjectName(QStringLiteral("ScopeSwitchFrame"));
    auto *scopeLayout = new QHBoxLayout(scopePill);
    scopeLayout->setContentsMargins(2, 2, 2, 2);
    scopeLayout->setSpacing(2);

    m_btnScopeAlbum = new QPushButton(tr("Album"), scopePill);
    m_btnScopeAlbum->setCheckable(true);
    m_btnScopeAlbum->setChecked(true);
    m_btnScopeAlbum->setCursor(Qt::PointingHandCursor);
    m_btnScopeAlbum->setToolTip(tr("Edit tags and cover art for the whole album"));

    m_btnScopeTrack = new QPushButton(tr("Track"), scopePill);
    m_btnScopeTrack->setCheckable(true);
    m_btnScopeTrack->setCursor(Qt::PointingHandCursor);
    m_btnScopeTrack->setToolTip(tr("Edit tags and cover art for the selected single track"));

    connect(m_btnScopeAlbum, &QPushButton::clicked, this, [this]() { setEditScope(false); });
    connect(m_btnScopeTrack, &QPushButton::clicked, this, [this]() { setEditScope(true); });

    scopeLayout->addWidget(m_btnScopeAlbum);
    scopeLayout->addWidget(m_btnScopeTrack);
    reportLayout->addWidget(scopePill);
    reportLayout->addStretch(1);

    auto makeBadge = [reportBar](const QString &text, const QString &tip) -> QPushButton * {
        auto *b = new QPushButton(text, reportBar);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tip);
        b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        return b;
    };

    m_badgeFolder = makeBadge(tr("Folder: —"), tr("Click to manage album folder naming"));
    m_badgeFiles = makeBadge(tr("Files: —"), tr("Click to manage audio filenames"));
    m_badgeTags = makeBadge(tr("Tags: —"), tr("Click to edit album & track metadata tags"));
    m_badgeCover = makeBadge(tr("Cover: —"), tr("Click to manage album cover art"));

    connect(m_badgeFolder, &QPushButton::clicked, this, [this]() { setActiveSection(0); });
    connect(m_badgeFiles, &QPushButton::clicked, this, [this]() { setActiveSection(1); });
    connect(m_badgeTags, &QPushButton::clicked, this, [this]() { setActiveSection(2); });
    connect(m_badgeCover, &QPushButton::clicked, this, [this]() { setActiveSection(3); });

    reportLayout->addWidget(m_badgeFolder);
    reportLayout->addWidget(m_badgeFiles);
    reportLayout->addWidget(m_badgeTags);
    reportLayout->addWidget(m_badgeCover);

    mainLayout->addWidget(reportBar);

    // 2. Main Split Body: Compact Left Controls (286px) + Wide Right Preview/Editor
    auto *bodyLayout = new QHBoxLayout();
    bodyLayout->setSpacing(10);

    m_leftStack = new QStackedWidget(this);
    m_leftStack->setFixedWidth(286);

    auto createTokenChip = [](const QString &label, const QString &token, QLineEdit *target, QWidget *parent) -> QPushButton * {
        auto *chip = new QPushButton(label, parent);
        chip->setCursor(Qt::PointingHandCursor);
        chip->setProperty("tokenChip", true);
        chip->setToolTip(tr("Insert %1").arg(token));
        QObject::connect(chip, &QPushButton::clicked, target, [target, token]() {
            target->insert(token);
            target->setFocus();
        });
        return chip;
    };

    // --- LEFT PAGE 0: Dedicated Album Folder Naming Tool ---
    auto *leftPageFolder = new QWidget(m_leftStack);
    auto *leftPageFolderLayout = new QVBoxLayout(leftPageFolder);
    leftPageFolderLayout->setContentsMargins(0, 0, 0, 0);
    leftPageFolderLayout->setSpacing(8);

    auto *grpFolder = new QGroupBox(tr("📁 Album Folder Name"), leftPageFolder);
    auto *fldLayout = new QVBoxLayout(grpFolder);
    fldLayout->setSpacing(7);
    fldLayout->setContentsMargins(10, 14, 10, 12);

    fldLayout->addWidget(new QLabel(tr("Naming Preset:"), grpFolder));
    m_cmbFolderPattern = new QComboBox(grpFolder);
    m_cmbFolderPattern->addItems({
        tr("Album Artist - Album"),
        tr("Album Artist - (Year) Album"),
        tr("Year - Album"),
        tr("Album Artist"),
        tr("Album"),
        tr("Custom Template...")
    });
    fldLayout->addWidget(m_cmbFolderPattern);

    m_customFolderContainer = new QWidget(grpFolder);
    auto *cfLayout = new QVBoxLayout(m_customFolderContainer);
    cfLayout->setContentsMargins(0, 2, 0, 2);
    cfLayout->setSpacing(4);
    m_txtCustomFolderFormat = new QLineEdit(savedFolderFmt, m_customFolderContainer);
    m_txtCustomFolderFormat->setMinimumHeight(26);
    m_txtCustomFolderFormat->setPlaceholderText(QStringLiteral("{album_artist} - ({year}) {album}"));
    cfLayout->addWidget(m_txtCustomFolderFormat);

    auto *cfChipsRow = new QHBoxLayout();
    cfChipsRow->setSpacing(3);
    cfChipsRow->addWidget(createTokenChip(tr("+Artist"), QStringLiteral("{album_artist}"), m_txtCustomFolderFormat, m_customFolderContainer));
    cfChipsRow->addWidget(createTokenChip(tr("+Album"), QStringLiteral("{album}"), m_txtCustomFolderFormat, m_customFolderContainer));
    cfChipsRow->addWidget(createTokenChip(tr("+Year"), QStringLiteral("{year}"), m_txtCustomFolderFormat, m_customFolderContainer));
    cfChipsRow->addWidget(createTokenChip(tr("+Genre"), QStringLiteral("{genre}"), m_txtCustomFolderFormat, m_customFolderContainer));
    cfChipsRow->addStretch();
    cfLayout->addLayout(cfChipsRow);
    m_customFolderContainer->setVisible(false);
    fldLayout->addWidget(m_customFolderContainer);

    fldLayout->addSpacing(4);
    fldLayout->addWidget(new QLabel(tr("Target Folder Name:"), grpFolder));
    m_txtDirectFolderName = new QLineEdit(grpFolder);
    m_txtDirectFolderName->setMinimumHeight(28);
    m_txtDirectFolderName->setPlaceholderText(tr("Type any custom folder name..."));
    fldLayout->addWidget(m_txtDirectFolderName);

    leftPageFolderLayout->addWidget(grpFolder);

    // Quick Actions card on first screen: Manual Online Search + 1-Click Auto-Fix Album
    auto *grpQuick = new QGroupBox(tr("⚡ Quick Actions"), leftPageFolder);
    auto *quickLay = new QVBoxLayout(grpQuick);
    quickLay->setSpacing(8);
    quickLay->setContentsMargins(10, 14, 10, 12);

    m_btnFolderSearchOnline = new QPushButton(tr("🔍 Search Tags Online"), grpQuick);
    m_btnFolderSearchOnline->setCursor(Qt::PointingHandCursor);
    m_btnFolderSearchOnline->setMinimumHeight(32);
    m_btnFolderSearchOnline->setToolTip(tr("Search and populate album & track tags from MusicBrainz"));
    connect(m_btnFolderSearchOnline, &QPushButton::clicked, this, &AudioTagDialog::onSearchOnlineTagsClicked);
    quickLay->addWidget(m_btnFolderSearchOnline);

    m_btnAutoFixAlbum = new QPushButton(tr("✨ Auto-Fix Album"), grpQuick);
    m_btnAutoFixAlbum->setCursor(Qt::PointingHandCursor);
    m_btnAutoFixAlbum->setMinimumHeight(34);
    m_btnAutoFixAlbum->setToolTip(tr("Automatically search tags, download missing cover art, and prepare folder/file names in preview (nothing is written until you click Apply)"));
    connect(m_btnAutoFixAlbum, &QPushButton::clicked, this, &AudioTagDialog::onAutoFixAlbumClicked);
    quickLay->addWidget(m_btnAutoFixAlbum);

    leftPageFolderLayout->addWidget(grpQuick);
    leftPageFolderLayout->addStretch();
    m_leftStack->addWidget(leftPageFolder);

    connect(m_cmbFolderPattern, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_customFolderContainer) m_customFolderContainer->setVisible(idx == kFolderCustomTemplateIdx);
        if (!m_isUpdatingUi) {
            m_folderManuallyEdited = false;
            m_folderActionStaged = true;
            syncDirectFolderNameFromPattern();
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_txtCustomFolderFormat, &QLineEdit::textChanged, this, [this](const QString &txt) {
        QSettings(QStringLiteral("Bubez"), QStringLiteral("BubezView"))
            .setValue(QStringLiteral("audio_tag/custom_folder_format"), txt);
        if (!m_isUpdatingUi && m_cmbFolderPattern->currentIndex() == kFolderCustomTemplateIdx) {
            m_folderManuallyEdited = false;
            m_folderActionStaged = true;
            syncDirectFolderNameFromPattern();
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_txtDirectFolderName, &QLineEdit::textEdited, this, [this](const QString &) {
        if (!m_isUpdatingUi) {
            m_folderManuallyEdited = true;
            m_folderActionStaged = true;
            updateLivePreviews();
            checkIfModified();
        }
    });

    // --- LEFT PAGE 1: Dedicated Audio File Naming Tool ---
    auto *leftPageFiles = new QWidget(m_leftStack);
    auto *leftPageFilesLayout = new QVBoxLayout(leftPageFiles);
    leftPageFilesLayout->setContentsMargins(0, 0, 0, 0);
    leftPageFilesLayout->setSpacing(8);

    auto *grpFiles = new QGroupBox(tr("📄 Audio File Names"), leftPageFiles);
    auto *flLayout = new QVBoxLayout(grpFiles);
    flLayout->setSpacing(8);
    flLayout->setContentsMargins(10, 14, 10, 12);

    flLayout->addWidget(new QLabel(tr("Filename Format:"), grpFiles));
    m_cmbFilePattern = new QComboBox(grpFiles);
    m_cmbFilePattern->addItems({
        tr("01 - Title"),
        tr("01. Title"),
        tr("01 - Artist - Title"),
        tr("Title")
    });
    flLayout->addWidget(m_cmbFilePattern);

    m_chkPrefixDiscNumber = new QCheckBox(tr("Prefix disc number (e.g. 1-01)"), grpFiles);
    m_chkPrefixDiscNumber->setToolTip(tr("Prepends the disc number (1-01, 2-01...) at the start of each filename"));
    flLayout->addWidget(m_chkPrefixDiscNumber);

    auto *lblManualFileHint = new QLabel(tr("Double-click any cell in 'New File Name' on the right to rename individual files freely."), grpFiles);
    lblManualFileHint->setWordWrap(true);
    lblManualFileHint->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 11px;"));
    flLayout->addSpacing(4);
    flLayout->addWidget(lblManualFileHint);

    leftPageFilesLayout->addWidget(grpFiles);
    leftPageFilesLayout->addStretch();
    m_leftStack->addWidget(leftPageFiles);

    connect(m_cmbFilePattern, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!m_isUpdatingUi) {
            for (AudioTrackItem &t : m_tracks) t.customFileName.clear();
            m_filesActionStaged = true;
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_chkPrefixDiscNumber, &QCheckBox::toggled, this, [this](bool) {
        if (!m_isUpdatingUi) {
            for (AudioTrackItem &t : m_tracks) t.customFileName.clear();
            m_filesActionStaged = true;
            updateLivePreviews();
            checkIfModified();
        }
    });

    // --- LEFT PAGE 2: Tag Editor Stack (Subpage 0 = Album Tags, Subpage 1 = Single Track Tags) ---
    m_tagsLeftStack = new QStackedWidget(m_leftStack);

    auto configureTagInput = [](QLineEdit *edit) {
        edit->setMinimumHeight(26);
        edit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    };

    // Subpage 0: Album Tags (clean form with NO "All" checkboxes!)
    auto *albumTagsScroll = new QScrollArea(m_tagsLeftStack);
    albumTagsScroll->setWidgetResizable(true);
    albumTagsScroll->setFrameShape(QFrame::NoFrame);
    albumTagsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    albumTagsScroll->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; border: none; }"));
    albumTagsScroll->viewport()->setAutoFillBackground(false);

    auto *albumTagsPage = new QWidget(albumTagsScroll);
    albumTagsPage->setAutoFillBackground(false);
    auto *albumTagsPageLayout = new QVBoxLayout(albumTagsPage);
    albumTagsPageLayout->setContentsMargins(0, 0, 2, 0);
    albumTagsPageLayout->setSpacing(6);

    auto *grpAlbumTags = new QGroupBox(tr("🏷️ Album Tags"), albumTagsPage);
    auto *atLayout = new QVBoxLayout(grpAlbumTags);
    atLayout->setSpacing(6);
    atLayout->setContentsMargins(10, 14, 10, 10);

    auto *formGrid = new QGridLayout();
    formGrid->setHorizontalSpacing(6);
    formGrid->setVerticalSpacing(5);

    m_txtAlbumArtist = new QLineEdit(grpAlbumTags);
    configureTagInput(m_txtAlbumArtist);
    m_txtAlbumArtist->setPlaceholderText(tr("e.g. Various Artists"));
    formGrid->addWidget(new QLabel(tr("Album Artist:"), grpAlbumTags), 0, 0);
    formGrid->addWidget(m_txtAlbumArtist, 0, 1);

    m_txtArtist = new QLineEdit(grpAlbumTags);
    configureTagInput(m_txtArtist);
    formGrid->addWidget(new QLabel(tr("Artist:"), grpAlbumTags), 1, 0);
    formGrid->addWidget(m_txtArtist, 1, 1);

    m_txtAlbum = new QLineEdit(grpAlbumTags);
    configureTagInput(m_txtAlbum);
    formGrid->addWidget(new QLabel(tr("Album:"), grpAlbumTags), 2, 0);
    formGrid->addWidget(m_txtAlbum, 2, 1);

    m_txtYear = new QLineEdit(grpAlbumTags);
    configureTagInput(m_txtYear);
    formGrid->addWidget(new QLabel(tr("Year:"), grpAlbumTags), 3, 0);
    formGrid->addWidget(m_txtYear, 3, 1);

    m_txtGenre = new QLineEdit(grpAlbumTags);
    configureTagInput(m_txtGenre);
    formGrid->addWidget(new QLabel(tr("Genre:"), grpAlbumTags), 4, 0);
    formGrid->addWidget(m_txtGenre, 4, 1);

    m_txtDisc = new QLineEdit(grpAlbumTags);
    configureTagInput(m_txtDisc);
    m_txtDisc->setPlaceholderText(tr("e.g. 1/2"));
    formGrid->addWidget(new QLabel(tr("Disc:"), grpAlbumTags), 5, 0);
    formGrid->addWidget(m_txtDisc, 5, 1);

    m_txtComment = new QLineEdit(grpAlbumTags);
    configureTagInput(m_txtComment);
    formGrid->addWidget(new QLabel(tr("Comment:"), grpAlbumTags), 6, 0);
    formGrid->addWidget(m_txtComment, 6, 1);

    atLayout->addLayout(formGrid);

    m_chkCompilation = new QCheckBox(tr("Compilation / Soundtrack"), grpAlbumTags);
    m_chkCompilation->setToolTip(tr("Marks album as a compilation and preserves per-track artists"));
    atLayout->addWidget(m_chkCompilation);

    atLayout->addSpacing(2);
    m_btnSearchTags = new QPushButton(tr("🔍 Search Online"), grpAlbumTags);
    m_btnSearchTags->setCursor(Qt::PointingHandCursor);
    m_btnSearchTags->setMinimumHeight(30);
    m_btnSearchTags->setToolTip(tr("Search MusicBrainz by durations (CD TOC), track titles, tags, or folder"));
    connect(m_btnSearchTags, &QPushButton::clicked, this, &AudioTagDialog::onSearchOnlineTagsClicked);
    atLayout->addWidget(m_btnSearchTags);

    albumTagsPageLayout->addWidget(grpAlbumTags);
    albumTagsPageLayout->addStretch();
    albumTagsScroll->setWidget(albumTagsPage);
    m_tagsLeftStack->addWidget(albumTagsScroll);

    // Subpage 1: Single Track Tags Editor
    auto *trackTagsScroll = new QScrollArea(m_tagsLeftStack);
    trackTagsScroll->setWidgetResizable(true);
    trackTagsScroll->setFrameShape(QFrame::NoFrame);
    trackTagsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    trackTagsScroll->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; border: none; }"));
    trackTagsScroll->viewport()->setAutoFillBackground(false);

    auto *trackTagsPage = new QWidget(trackTagsScroll);
    trackTagsPage->setAutoFillBackground(false);
    auto *trackTagsPageLayout = new QVBoxLayout(trackTagsPage);
    trackTagsPageLayout->setContentsMargins(0, 0, 2, 0);
    trackTagsPageLayout->setSpacing(6);

    auto *grpTrackTags = new QGroupBox(tr("🎵 Selected Track Tags"), trackTagsPage);
    auto *ttLayout = new QVBoxLayout(grpTrackTags);
    ttLayout->setSpacing(6);
    ttLayout->setContentsMargins(10, 14, 10, 10);

    m_lblSelectedTrackHint = new QLabel(tr("Select a row on the right"), grpTrackTags);
    m_lblSelectedTrackHint->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 11px;"));
    ttLayout->addWidget(m_lblSelectedTrackHint);

    auto *tGrid = new QGridLayout();
    tGrid->setHorizontalSpacing(6);
    tGrid->setVerticalSpacing(5);

    m_txtTrackNum = new QLineEdit(grpTrackTags);
    configureTagInput(m_txtTrackNum);
    tGrid->addWidget(new QLabel(tr("Track #:"), grpTrackTags), 0, 0);
    tGrid->addWidget(m_txtTrackNum, 0, 1);

    m_txtTrackTitle = new QLineEdit(grpTrackTags);
    configureTagInput(m_txtTrackTitle);
    tGrid->addWidget(new QLabel(tr("Title:"), grpTrackTags), 1, 0);
    tGrid->addWidget(m_txtTrackTitle, 1, 1);

    m_txtTrackArtist = new QLineEdit(grpTrackTags);
    configureTagInput(m_txtTrackArtist);
    tGrid->addWidget(new QLabel(tr("Artist:"), grpTrackTags), 2, 0);
    tGrid->addWidget(m_txtTrackArtist, 2, 1);

    m_txtTrackGenre = new QLineEdit(grpTrackTags);
    configureTagInput(m_txtTrackGenre);
    tGrid->addWidget(new QLabel(tr("Genre:"), grpTrackTags), 3, 0);
    tGrid->addWidget(m_txtTrackGenre, 3, 1);

    // Per-track Year is only relevant for Compilation / Soundtrack albums with mixed release years
    m_lblTrackYear = new QLabel(tr("Year:"), grpTrackTags);
    m_txtTrackYear = new QLineEdit(grpTrackTags);
    configureTagInput(m_txtTrackYear);
    m_lblTrackYear->setVisible(false);
    m_txtTrackYear->setVisible(false);
    tGrid->addWidget(m_lblTrackYear, 4, 0);
    tGrid->addWidget(m_txtTrackYear, 4, 1);

    ttLayout->addLayout(tGrid);
    trackTagsPageLayout->addWidget(grpTrackTags);
    trackTagsPageLayout->addStretch();
    trackTagsScroll->setWidget(trackTagsPage);
    m_tagsLeftStack->addWidget(trackTagsScroll);

    m_leftStack->addWidget(m_tagsLeftStack);

    // Album-scope field propagation to all tracks in the preview table
    auto propagateAlbumField = [this](int col, const QString &val) {
        if (m_isUpdatingUi) return;
        m_isUpdatingUi = true;
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            if (col == 2) m_tracks[i].metadata.artist = val;
            else if (col == 3) m_tracks[i].metadata.album = val;
            else if (col == 4) { m_tracks[i].metadata.year = val; m_tracks[i].metadata.date = val; }
            else if (col == 5) m_tracks[i].metadata.genre = val;
            if (auto *it = m_tableTracks->item(i, col)) it->setText(val);
        }
        m_isUpdatingUi = false;
        updateLivePreviews();
        checkIfModified();
    };

    connect(m_txtAlbumArtist, &QLineEdit::textEdited, this, [this](const QString &) {
        if (!m_isUpdatingUi) { updateLivePreviews(); checkIfModified(); }
    });
    connect(m_txtArtist, &QLineEdit::textEdited, this, [this, propagateAlbumField](const QString &v) {
        if (!m_chkCompilation->isChecked()) propagateAlbumField(2, v.trimmed());
    });
    connect(m_txtAlbum, &QLineEdit::textEdited, this, [propagateAlbumField](const QString &v) {
        propagateAlbumField(3, v.trimmed());
    });
    connect(m_txtYear, &QLineEdit::textEdited, this, [propagateAlbumField](const QString &v) {
        propagateAlbumField(4, v.trimmed());
    });
    connect(m_txtGenre, &QLineEdit::textEdited, this, [propagateAlbumField](const QString &v) {
        propagateAlbumField(5, v.trimmed());
    });
    connect(m_txtDisc, &QLineEdit::textEdited, this, [this](const QString &) {
        if (!m_isUpdatingUi) { updateLivePreviews(); checkIfModified(); }
    });
    connect(m_txtComment, &QLineEdit::textEdited, this, [this](const QString &v) {
        if (m_isUpdatingUi) return;
        for (AudioTrackItem &t : m_tracks) t.metadata.comment = v.trimmed();
        checkIfModified();
    });
    connect(m_chkCompilation, &QCheckBox::toggled, this, [this](bool checked) {
        // Keep per-track Year field synchronized even during programmatic load/revert updates
        if (m_lblTrackYear) m_lblTrackYear->setVisible(checked);
        if (m_txtTrackYear) m_txtTrackYear->setVisible(checked);
        if (m_isUpdatingUi) return;
        m_isUpdatingUi = true;
        m_txtArtist->setEnabled(!checked);
        if (checked && m_txtAlbumArtist->text().trimmed().isEmpty()) {
            m_txtAlbumArtist->setText(QStringLiteral("Various Artists"));
        }
        m_isUpdatingUi = false;
        updateLivePreviews();
        checkIfModified();
    });

    // Single-track editor field propagation to the selected row
    auto editSelectedTrackField = [this](int col, const QString &val) {
        if (m_isUpdatingUi || m_currentTrackIdx < 0 || m_currentTrackIdx >= m_tracks.size()) return;
        m_isUpdatingUi = true;
        AudioMetadata &m = m_tracks[m_currentTrackIdx].metadata;
        if (col == 0) m.trackNumber = val;
        else if (col == 1) m.title = val;
        else if (col == 2) m.artist = val;
        else if (col == 3) m.album = val;
        else if (col == 4) { m.year = val; m.date = val; }
        else if (col == 5) m.genre = val;
        else if (col == 99) m.comment = val;
        if (col <= 5 && m_currentTrackIdx < m_tableTracks->rowCount()) {
            if (auto *it = m_tableTracks->item(m_currentTrackIdx, col)) it->setText(val);
        }
        m_isUpdatingUi = false;
        updateLivePreviews();
        checkIfModified();
    };
    connect(m_txtTrackNum, &QLineEdit::textEdited, this, [editSelectedTrackField](const QString &v) { editSelectedTrackField(0, v.trimmed()); });
    connect(m_txtTrackTitle, &QLineEdit::textEdited, this, [editSelectedTrackField](const QString &v) { editSelectedTrackField(1, v.trimmed()); });
    connect(m_txtTrackArtist, &QLineEdit::textEdited, this, [editSelectedTrackField](const QString &v) { editSelectedTrackField(2, v.trimmed()); });
    connect(m_txtTrackYear, &QLineEdit::textEdited, this, [editSelectedTrackField](const QString &v) { editSelectedTrackField(4, v.trimmed()); });
    connect(m_txtTrackGenre, &QLineEdit::textEdited, this, [editSelectedTrackField](const QString &v) { editSelectedTrackField(5, v.trimmed()); });

    // --- LEFT PAGE 3: Album Cover Art Controls ---
    auto *leftPageCover = new QWidget(m_leftStack);
    auto *leftPageCoverLayout = new QVBoxLayout(leftPageCover);
    leftPageCoverLayout->setContentsMargins(0, 0, 0, 0);
    leftPageCoverLayout->setSpacing(8);

    auto *grpCover = new QGroupBox(tr("🖼️ Album Cover Art"), leftPageCover);
    auto *covCardLayout = new QVBoxLayout(grpCover);
    covCardLayout->setSpacing(8);
    covCardLayout->setContentsMargins(10, 14, 10, 12);

    m_chkSaveFolderCover = new QCheckBox(tr("Save cover.jpg in folder"), grpCover);
    m_chkSaveFolderCover->setChecked(true);
    m_chkSaveFolderCover->setToolTip(tr("Save cover.jpg in the album folder when applying new cover art"));

    m_chkRemoveFolderCover = new QCheckBox(tr("Trash folder cover on remove"), grpCover);
    m_chkRemoveFolderCover->setChecked(true);
    m_chkRemoveFolderCover->setToolTip(tr("When removing cover art, also move cover.jpg / Folder.jpg / front.jpg in the folder to Trash"));

    auto *coverBtns = new QHBoxLayout();
    coverBtns->setSpacing(6);

    m_btnDownloadCover = new QPushButton(tr("🌐 Download"), grpCover);
    m_btnDownloadCover->setCursor(Qt::PointingHandCursor);
    m_btnDownloadCover->setMinimumHeight(32);
    m_btnDownloadCover->setToolTip(tr("Search and choose cover art from online candidates"));
    connect(m_btnDownloadCover, &QPushButton::clicked, this, &AudioTagDialog::onDownloadCoverClicked);

    m_btnChangeCover = new QPushButton(tr("📁 Browse"), grpCover);
    m_btnChangeCover->setCursor(Qt::PointingHandCursor);
    m_btnChangeCover->setMinimumHeight(32);
    m_btnChangeCover->setToolTip(tr("Select a cover image from your local drive"));
    connect(m_btnChangeCover, &QPushButton::clicked, this, &AudioTagDialog::onChangeCoverClicked);

    m_btnRemoveCover = new QPushButton(tr("❌"), grpCover);
    m_btnRemoveCover->setCursor(Qt::PointingHandCursor);
    m_btnRemoveCover->setFixedSize(34, 32);
    m_btnRemoveCover->setToolTip(tr("Remove cover art"));
    connect(m_btnRemoveCover, &QPushButton::clicked, this, &AudioTagDialog::onRemoveCoverClicked);

    coverBtns->addWidget(m_btnDownloadCover);
    coverBtns->addWidget(m_btnChangeCover);
    coverBtns->addWidget(m_btnRemoveCover);

    m_btnAddCover = new QPushButton(tr("➕ Add Image..."), grpCover);
    m_btnAddCover->setCursor(Qt::PointingHandCursor);
    m_btnAddCover->setMinimumHeight(30);
    m_btnAddCover->setToolTip(tr("Append an additional embedded image (Back Cover, Disc, Booklet) without replacing the Front Cover"));
    connect(m_btnAddCover, &QPushButton::clicked, this, &AudioTagDialog::onAddCoverClicked);

    covCardLayout->addWidget(m_chkSaveFolderCover);
    covCardLayout->addWidget(m_chkRemoveFolderCover);
    covCardLayout->addSpacing(4);
    covCardLayout->addLayout(coverBtns);
    covCardLayout->addWidget(m_btnAddCover);
    leftPageCoverLayout->addWidget(grpCover);
    leftPageCoverLayout->addStretch();
    m_leftStack->addWidget(leftPageCover);

    bodyLayout->addWidget(m_leftStack, 0);

    // --- RIGHT COLUMN: Context-Sensitive 4-Page Stack ---
    m_rightStack = new QStackedWidget(this);

    // Right Page 0: Dedicated Folder Preview
    auto *pageFolder = new QWidget(m_rightStack);
    auto *folderViewLayout = new QVBoxLayout(pageFolder);
    folderViewLayout->setContentsMargins(0, 0, 0, 0);
    folderViewLayout->setSpacing(10);

    auto *folderDiffCard = new QFrame(pageFolder);
    folderDiffCard->setObjectName(QStringLiteral("FolderDiffCard"));
    auto *folderDiffGrid = new QGridLayout(folderDiffCard);
    folderDiffGrid->setContentsMargins(14, 14, 14, 14);
    folderDiffGrid->setSpacing(10);

    m_lblParentPath = new QLabel(QStringLiteral("—"), folderDiffCard);
    m_lblParentPath->setWordWrap(true);
    m_lblCurrentFolder = new QLabel(QStringLiteral("—"), folderDiffCard);
    m_lblCurrentFolder->setWordWrap(true);
    m_lblTargetFolder = new QLabel(tr("(Unchanged)"), folderDiffCard);
    m_lblTargetFolder->setWordWrap(true);

    folderDiffGrid->addWidget(new QLabel(tr("Location:"), folderDiffCard), 0, 0);
    folderDiffGrid->addWidget(m_lblParentPath, 0, 1);
    folderDiffGrid->addWidget(new QLabel(tr("Current Folder:"), folderDiffCard), 1, 0);
    folderDiffGrid->addWidget(m_lblCurrentFolder, 1, 1);
    folderDiffGrid->addWidget(new QLabel(tr("New Folder:"), folderDiffCard), 2, 0);
    folderDiffGrid->addWidget(m_lblTargetFolder, 2, 1);
    folderDiffGrid->setColumnStretch(1, 1);
    folderViewLayout->addWidget(folderDiffCard);

    auto *diagCard = new QFrame(pageFolder);
    diagCard->setObjectName(QStringLiteral("FolderDiffCard"));
    auto *diagLay = new QVBoxLayout(diagCard);
    diagLay->setContentsMargins(14, 12, 14, 12);
    diagLay->setSpacing(7);

    m_lblFolderSummaryInfo = new QLabel(QString(), diagCard);
    m_lblFolderSummaryInfo->setWordWrap(true);
    m_lblFolderSummaryInfo->setStyleSheet(QStringLiteral("font-weight: 600;"));
    diagLay->addWidget(m_lblFolderSummaryInfo);

    m_lblDiagTags = new QLabel(QString(), diagCard);
    m_lblDiagTags->setWordWrap(true);
    diagLay->addWidget(m_lblDiagTags);

    m_lblDiagCover = new QLabel(QString(), diagCard);
    m_lblDiagCover->setWordWrap(true);
    diagLay->addWidget(m_lblDiagCover);

    m_lblDiagFiles = new QLabel(QString(), diagCard);
    m_lblDiagFiles->setWordWrap(true);
    diagLay->addWidget(m_lblDiagFiles);

    m_lblDiagAllOk = new QLabel(QString(), diagCard);
    m_lblDiagAllOk->setWordWrap(true);
    m_lblDiagAllOk->setVisible(false);
    diagLay->addWidget(m_lblDiagAllOk);

    auto *diagActionRow = new QHBoxLayout();
    diagActionRow->setContentsMargins(0, 4, 0, 0);
    m_btnUnifyCompilation = new QPushButton(tr("✨ Unify as Compilation..."), diagCard);
    m_btnUnifyCompilation->setCursor(Qt::PointingHandCursor);
    m_btnUnifyCompilation->setVisible(false);
    m_btnUnifyCompilation->setToolTip(tr("Assign a single shared Album name to all tracks and mark this folder as a Compilation"));
    m_btnUnifyCompilation->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: rgba(245, 158, 11, 0.22); color: #fbbf24; "
        "border: 1px solid rgba(245, 158, 11, 0.55); border-radius: 6px; padding: 5px 12px; font-weight: 700; }"
        "QPushButton:hover { background-color: rgba(245, 158, 11, 0.34); border-color: #fbbf24; }"));
    connect(m_btnUnifyCompilation, &QPushButton::clicked, this, &AudioTagDialog::onUnifyCompilationClicked);
    diagActionRow->addWidget(m_btnUnifyCompilation);
    diagActionRow->addStretch();
    diagLay->addLayout(diagActionRow);

    folderViewLayout->addWidget(diagCard);
    folderViewLayout->addStretch();
    m_rightStack->addWidget(pageFolder);

    // Right Page 1: Dedicated Editable Audio Files Diff Table
    auto *pageFiles = new QWidget(m_rightStack);
    auto *filesLayout = new QVBoxLayout(pageFiles);
    filesLayout->setContentsMargins(0, 0, 0, 0);
    filesLayout->setSpacing(6);

    m_tableFilesPreview = new QTableWidget(pageFiles);
    m_tableFilesPreview->setColumnCount(4);
    m_tableFilesPreview->verticalHeader()->setVisible(false);
    m_tableFilesPreview->setHorizontalHeaderLabels({tr("#"), tr("Current File Name"), tr("New File Name (editable)"), tr("Status")});
    m_tableFilesPreview->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_tableFilesPreview->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_tableFilesPreview->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_tableFilesPreview->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_tableFilesPreview->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableFilesPreview->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tableFilesPreview->setAlternatingRowColors(true);
    connect(m_tableFilesPreview, &QTableWidget::cellChanged, this, [this](int row, int col) {
        if (m_isUpdatingUi || col != 2 || row < 0 || row >= m_tracks.size()) return;
        if (auto *item = m_tableFilesPreview->item(row, 2)) {
            QString entered = sanitizePathComponent(item->text());
            const QString origExt = QFileInfo(m_tracks[row].filePath).suffix();
            if (!entered.isEmpty() && !origExt.isEmpty() && !entered.endsWith(QLatin1Char('.') + origExt, Qt::CaseInsensitive)) {
                entered += QLatin1Char('.') + origExt;
            }
            m_tracks[row].customFileName = entered;
            m_filesActionStaged = true;
            updateLivePreviews();
            checkIfModified();
        }
    });
    filesLayout->addWidget(m_tableFilesPreview, 1);
    m_rightStack->addWidget(pageFiles);

    // Right Page 2: Fully Editable Track Tags Table (no clipped hint label, no duplicate row header!)
    auto *pageTags = new QWidget(m_rightStack);
    auto *tagsLayout = new QVBoxLayout(pageTags);
    tagsLayout->setContentsMargins(0, 0, 0, 0);
    tagsLayout->setSpacing(6);

    auto *tagsToolsLayout = new QHBoxLayout();
    tagsToolsLayout->setSpacing(6);
    tagsToolsLayout->addStretch();

    m_btnAutoTitle = new QPushButton(tr("🏷️ From Filenames"), pageTags);
    m_btnAutoTitle->setCursor(Qt::PointingHandCursor);
    m_btnAutoTitle->setToolTip(tr("Populate track titles from filenames by stripping leading track numbers"));
    connect(m_btnAutoTitle, &QPushButton::clicked, this, &AudioTagDialog::onAutoTitleFromFilenamesClicked);
    tagsToolsLayout->addWidget(m_btnAutoTitle);

    m_btnAutoNumber = new QPushButton(tr("01..N"), pageTags);
    m_btnAutoNumber->setCursor(Qt::PointingHandCursor);
    m_btnAutoNumber->setToolTip(tr("Number all tracks sequentially with two digits"));
    connect(m_btnAutoNumber, &QPushButton::clicked, this, &AudioTagDialog::onAutoNumberClicked);
    tagsToolsLayout->addWidget(m_btnAutoNumber);

    m_btnTitleCase = new QPushButton(tr("Aa Title Case"), pageTags);
    m_btnTitleCase->setCursor(Qt::PointingHandCursor);
    m_btnTitleCase->setToolTip(tr("Capitalize words in track titles"));
    connect(m_btnTitleCase, &QPushButton::clicked, this, &AudioTagDialog::onTitleCaseClicked);
    tagsToolsLayout->addWidget(m_btnTitleCase);
    tagsLayout->addLayout(tagsToolsLayout);

    m_tableTracks = new QTableWidget(pageTags);
    m_tableTracks->setColumnCount(7);
    m_tableTracks->verticalHeader()->setVisible(false);
    m_tableTracks->setHorizontalHeaderLabels({tr("#"), tr("Title"), tr("Artist"), tr("Album"), tr("Year"), tr("Genre"), tr("Duration")});
    m_tableTracks->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_tableTracks->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_tableTracks->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    m_tableTracks->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
    m_tableTracks->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_tableTracks->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    m_tableTracks->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    m_tableTracks->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableTracks->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tableTracks->setAlternatingRowColors(true);
    connect(m_tableTracks, &QTableWidget::cellClicked, this, &AudioTagDialog::onTableRowSelected);
    connect(m_tableTracks, &QTableWidget::cellChanged, this, [this](int row, int col) {
        if (m_isUpdatingUi || row < 0 || row >= m_tracks.size()) return;
        auto *it = m_tableTracks->item(row, col);
        if (!it) return;
        const QString val = it->text().trimmed();
        if (col == 0) m_tracks[row].metadata.trackNumber = val;
        else if (col == 1) m_tracks[row].metadata.title = val;
        else if (col == 2) m_tracks[row].metadata.artist = val;
        else if (col == 3) m_tracks[row].metadata.album = val;
        else if (col == 4) { m_tracks[row].metadata.year = val; m_tracks[row].metadata.date = val; }
        else if (col == 5) m_tracks[row].metadata.genre = val;
        if (row == m_currentTrackIdx) syncTrackEditorFromCurrentRow();
        updateLivePreviews();
        checkIfModified();
    });
    tagsLayout->addWidget(m_tableTracks, 1);
    m_rightStack->addWidget(pageTags);

    // Right Page 3: Clean Centered Cover Art View + Multi-Image Strip
    auto *pageCover = new QWidget(m_rightStack);
    auto *coverViewLayout = new QVBoxLayout(pageCover);
    coverViewLayout->setContentsMargins(14, 8, 14, 8);
    coverViewLayout->setSpacing(6);
    coverViewLayout->addStretch(1);

    m_lblCoverImage = new QLabel(pageCover);
    m_lblCoverImage->setFixedSize(176, 176);
    m_lblCoverImage->setAlignment(Qt::AlignCenter);
    coverViewLayout->addWidget(m_lblCoverImage, 0, Qt::AlignHCenter);

    m_lblCoverInfo = new QLabel(tr("No cover art found."), pageCover);
    m_lblCoverInfo->setWordWrap(true);
    m_lblCoverInfo->setAlignment(Qt::AlignCenter);
    m_lblCoverInfo->setContentsMargins(0, 2, 0, 2);
    coverViewLayout->addWidget(m_lblCoverInfo);

    // Quick embed buttons for folder images shown in the strip below
    auto *folderEmbedRow = new QHBoxLayout();
    folderEmbedRow->setContentsMargins(0, 0, 0, 2);
    folderEmbedRow->setSpacing(8);
    folderEmbedRow->addStretch();

    m_btnEmbedFolderImg = new QPushButton(tr("📥 Embed This Image"), pageCover);
    m_btnEmbedFolderImg->setCursor(Qt::PointingHandCursor);
    m_btnEmbedFolderImg->setVisible(false);
    m_btnEmbedFolderImg->setToolTip(tr("Stage the selected folder image to be embedded inside the audio files on Apply"));
    m_btnEmbedFolderImg->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: rgba(37, 99, 235, 0.24); color: #60a5fa; "
        "border: 1px solid rgba(59, 130, 246, 0.55); border-radius: 6px; padding: 4px 12px; font-weight: 700; font-size: 12px; }"
        "QPushButton:hover { background-color: rgba(37, 99, 235, 0.38); border-color: #60a5fa; }"));
    connect(m_btnEmbedFolderImg, &QPushButton::clicked, this, [this]() {
        if (m_selectedFolderCoverPath.isEmpty() || !QFileInfo::exists(m_selectedFolderCoverPath)) return;
        m_newCoverPath = m_selectedFolderCoverPath;
        m_extraCoverPaths.clear();
        m_removeCover = false;
        m_appendNewCover = false;
        updateCoverPreview();
        updateLivePreviews();
        checkIfModified();
    });
    folderEmbedRow->addWidget(m_btnEmbedFolderImg);

    m_btnEmbedAllFolderImgs = new QPushButton(tr("📥 Embed All"), pageCover);
    m_btnEmbedAllFolderImgs->setCursor(Qt::PointingHandCursor);
    m_btnEmbedAllFolderImgs->setVisible(false);
    m_btnEmbedAllFolderImgs->setToolTip(tr("Stage all folder images (front, back, booklet, etc.) to be embedded inside the audio files on Apply"));
    m_btnEmbedAllFolderImgs->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: rgba(34, 197, 94, 0.20); color: #4ade80; "
        "border: 1px solid rgba(34, 197, 94, 0.50); border-radius: 6px; padding: 4px 12px; font-weight: 700; font-size: 12px; }"
        "QPushButton:hover { background-color: rgba(34, 197, 94, 0.34); border-color: #4ade80; }"));
    connect(m_btnEmbedAllFolderImgs, &QPushButton::clicked, this, [this]() {
        if (m_folderCoverPaths.isEmpty()) return;
        QStringList ordered = m_folderCoverPaths;
        // Put the currently previewed folder image first (as primary front cover) if selected
        if (!m_selectedFolderCoverPath.isEmpty()) {
            const int idx = ordered.indexOf(m_selectedFolderCoverPath);
            if (idx > 0) {
                ordered.move(idx, 0);
            }
        }
        m_newCoverPath = ordered.first();
        m_extraCoverPaths = ordered.mid(1);
        m_removeCover = false;
        m_appendNewCover = false;
        updateCoverPreview();
        updateLivePreviews();
        checkIfModified();
    });
    folderEmbedRow->addWidget(m_btnEmbedAllFolderImgs);
    folderEmbedRow->addStretch();
    coverViewLayout->addLayout(folderEmbedRow);

    // Multi-image strip: shows all embedded attached_pic streams (Front, Back, Disc, Booklet) + folder images
    m_listCovers = new QListWidget(pageCover);
    m_listCovers->setObjectName(QStringLiteral("CoverStripList"));
    m_listCovers->setFrameShape(QFrame::NoFrame);
    m_listCovers->setViewMode(QListView::IconMode);
    m_listCovers->setFlow(QListView::LeftToRight);
    m_listCovers->setWrapping(false);
    m_listCovers->setResizeMode(QListView::Adjust);
    m_listCovers->setMovement(QListView::Static);
    m_listCovers->setIconSize(QSize(48, 48));
    m_listCovers->setGridSize(QSize(86, 76));
    m_listCovers->setFixedHeight(84);
    m_listCovers->setSpacing(6);
    m_listCovers->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_listCovers->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_listCovers->setVisible(false);
    connect(m_listCovers, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || !m_listCovers || !m_lblCoverImage) return;
        QListWidgetItem *it = m_listCovers->item(row);
        if (!it) return;
        const int streamIdx = it->data(Qt::UserRole).toInt();
        const QString sourceTag = it->data(Qt::UserRole + 1).toString();
        const int previewDim = qMax(120, m_lblCoverImage->width() - 8);

        if (sourceTag == QLatin1String("embedded") && streamIdx >= 0) {
            m_selectedCoverStreamIdx = streamIdx;
            m_selectedFolderCoverPath.clear();
            if (m_btnEmbedFolderImg) m_btnEmbedFolderImg->setVisible(false);
            for (const EmbeddedCoverInfo &ec : m_embeddedCovers) {
                if (ec.videoStreamIndex == streamIdx && !ec.pixmap.isNull()) {
                    m_lblCoverImage->setText(QString());
                    m_lblCoverImage->setPixmap(ec.pixmap.scaled(previewDim, previewDim, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                    if (m_lblCoverInfo) {
                        m_lblCoverInfo->setText(
                            tr("<b>Embedded Image #%1 (%2)</b> • %3 × %4 px<br><small>%5 embedded image(s) in this file</small>")
                                .arg(streamIdx + 1)
                                .arg(ec.roleLabel)
                                .arg(ec.width).arg(ec.height)
                                .arg(m_embeddedCovers.size()));
                    }
                    break;
                }
            }
        } else if (!sourceTag.isEmpty() && QFileInfo::exists(sourceTag)) {
            m_selectedCoverStreamIdx = -1;
            m_selectedFolderCoverPath = sourceTag;
            if (m_btnEmbedFolderImg) m_btnEmbedFolderImg->setVisible(true);
            QPixmap pix(sourceTag);
            if (!pix.isNull()) {
                m_lblCoverImage->setText(QString());
                m_lblCoverImage->setPixmap(pix.scaled(previewDim, previewDim, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                if (m_lblCoverInfo) {
                    m_lblCoverInfo->setText(
                        tr("<b>Folder Image</b> • %1 × %2 px<br><small>%3 (double-click or click Embed)</small>")
                            .arg(pix.width()).arg(pix.height())
                            .arg(QFileInfo(sourceTag).fileName()));
                }
            }
        }
    });
    connect(m_listCovers, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *it) {
        if (!it) return;
        const QString sourceTag = it->data(Qt::UserRole + 1).toString();
        if (sourceTag != QLatin1String("embedded") && !sourceTag.isEmpty() && QFileInfo::exists(sourceTag)) {
            m_selectedFolderCoverPath = sourceTag;
            if (m_btnEmbedFolderImg) m_btnEmbedFolderImg->click();
        }
    });
    coverViewLayout->addWidget(m_listCovers);

    coverViewLayout->addStretch();
    m_rightStack->addWidget(pageCover);

    bodyLayout->addWidget(m_rightStack, 1);
    mainLayout->addLayout(bodyLayout, 1);

    // 3. Bottom Action Bar
    auto *actionsLayout = new QHBoxLayout();
    actionsLayout->setSpacing(10);

    m_lblActionSummary = new QLabel(tr("No pending changes"), this);
    m_lblActionSummary->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    m_btnCancel = new QPushButton(tr("Cancel"), this);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btnSave = new QPushButton(tr("Apply Changes"), this);
    m_btnSave->setCursor(Qt::PointingHandCursor);
    connect(m_btnSave, &QPushButton::clicked, this, &AudioTagDialog::onSaveClicked);

    actionsLayout->addWidget(m_lblActionSummary, 1);
    actionsLayout->addWidget(m_btnCancel);
    actionsLayout->addWidget(m_btnSave);
    if (m_isEmbedded) {
        m_btnCancel->setVisible(false);
    }
    mainLayout->addLayout(actionsLayout);

    setActiveSection(0);
    setEditScope(false);
    applyTheme();
}

void AudioTagDialog::setActiveSection(int sectionIndex)
{
    m_activeSection = qBound(0, sectionIndex, 3);
    if (m_leftStack) m_leftStack->setCurrentIndex(m_activeSection);
    if (m_rightStack) m_rightStack->setCurrentIndex(m_activeSection);
    updateHealthBadges();
    updateActionSummary();
}

void AudioTagDialog::setEditScope(bool trackMode)
{
    m_trackEditMode = trackMode;
    if (m_btnScopeAlbum) m_btnScopeAlbum->setChecked(!trackMode);
    if (m_btnScopeTrack) m_btnScopeTrack->setChecked(trackMode);
    if (m_tagsLeftStack) m_tagsLeftStack->setCurrentIndex(trackMode ? 1 : 0);
    if (trackMode) syncTrackEditorFromCurrentRow();
    updateCoverPreview();
}

void AudioTagDialog::syncTrackEditorFromCurrentRow()
{
    if (m_currentTrackIdx < 0 || m_currentTrackIdx >= m_tracks.size()) return;
    const bool prevUpdating = m_isUpdatingUi;
    m_isUpdatingUi = true;
    const AudioMetadata &m = m_tracks[m_currentTrackIdx].metadata;
    if (m_lblSelectedTrackHint) {
        m_lblSelectedTrackHint->setText(tr("Editing track %1 of %2").arg(m_currentTrackIdx + 1).arg(m_tracks.size()));
    }
    if (m_txtTrackNum) {
        QString num = m_tableTracks->item(m_currentTrackIdx, 0) ? m_tableTracks->item(m_currentTrackIdx, 0)->text() : m.trackNumber;
        m_txtTrackNum->setText(num);
    }
    if (m_txtTrackTitle) m_txtTrackTitle->setText(m_tableTracks->item(m_currentTrackIdx, 1) ? m_tableTracks->item(m_currentTrackIdx, 1)->text() : m.title);
    if (m_txtTrackArtist) m_txtTrackArtist->setText(m_tableTracks->item(m_currentTrackIdx, 2) ? m_tableTracks->item(m_currentTrackIdx, 2)->text() : m.artist);
    const bool showTrackYear = m_chkCompilation && m_chkCompilation->isChecked();
    if (m_lblTrackYear) m_lblTrackYear->setVisible(showTrackYear);
    if (m_txtTrackYear) {
        m_txtTrackYear->setVisible(showTrackYear);
        m_txtTrackYear->setText(m_tableTracks->item(m_currentTrackIdx, 4) ? m_tableTracks->item(m_currentTrackIdx, 4)->text() : m.year);
    }
    if (m_txtTrackGenre) m_txtTrackGenre->setText(m_tableTracks->item(m_currentTrackIdx, 5) ? m_tableTracks->item(m_currentTrackIdx, 5)->text() : m.genre);
    m_isUpdatingUi = prevUpdating;
}

void AudioTagDialog::loadTracks()
{
    m_isUpdatingUi = true;
    m_tracks.clear();
    m_tableTracks->setRowCount(0);

    int row = 0;
    int initialRowToSelect = 0;
    // Cache the shared album/folder cover so loading N tracks in the same directory
    // never runs redundant disk reads or N ffmpeg extractions.
    QPixmap sharedCover;
    bool checkedDirFallback = false;

    for (const QString &path : m_candidateFiles) {
        AudioMetadata meta = AudioProcessor::readMetadata(path);
        QPixmap cov;
        if (!sharedCover.isNull() && (meta.hasEmbeddedCover || checkedDirFallback)) {
            cov = sharedCover;
        } else if (meta.hasEmbeddedCover || !checkedDirFallback) {
            cov = AudioProcessor::extractCoverArt(path, 240);
            if (!meta.hasEmbeddedCover) {
                checkedDirFallback = true;
            }
            if (!cov.isNull() && sharedCover.isNull()) {
                sharedCover = cov;
            }
        }

        AudioTrackItem item;
        item.filePath = path;
        item.metadata = meta;
        item.originalMetadata = meta;
        item.originalCover = cov;
        // Only count artwork actually embedded inside the audio stream (not arbitrary folder scans like disc.jpg)
        item.originalHadCover = meta.hasEmbeddedCover;
        m_tracks.append(item);

        m_tableTracks->insertRow(row);

        QString numStr = meta.trackNumber.trimmed();
        if (numStr.contains('/')) numStr = numStr.split('/').first().trimmed();
        if (numStr.isEmpty()) {
            numStr = QString("%1").arg(row + 1, 2, 10, QChar('0'));
        } else {
            bool isInt = false;
            const int n = numStr.toInt(&isInt);
            if (isInt) numStr = QString("%1").arg(n, 2, 10, QChar('0'));
        }
        auto *numItem = new QTableWidgetItem(numStr);
        numItem->setTextAlignment(Qt::AlignCenter);
        m_tableTracks->setItem(row, 0, numItem);

        const QString displayTitle = meta.title.isEmpty() ? QFileInfo(path).completeBaseName() : meta.title;
        m_tableTracks->setItem(row, 1, new QTableWidgetItem(displayTitle));
        m_tableTracks->setItem(row, 2, new QTableWidgetItem(meta.artist));
        m_tableTracks->setItem(row, 3, new QTableWidgetItem(meta.album));
        auto *yrItem = new QTableWidgetItem(meta.year);
        yrItem->setTextAlignment(Qt::AlignCenter);
        m_tableTracks->setItem(row, 4, yrItem);
        m_tableTracks->setItem(row, 5, new QTableWidgetItem(meta.genre));

        auto *durItem = new QTableWidgetItem(formatTrackDuration(meta.durationMs));
        durItem->setFlags(durItem->flags() & ~Qt::ItemIsEditable);
        durItem->setTextAlignment(Qt::AlignCenter);
        m_tableTracks->setItem(row, 6, durItem);

        if (path == m_initialFilePath) {
            initialRowToSelect = row;
        }
        row++;
    }

    if (!m_tracks.isEmpty()) {
        m_currentTrackIdx = initialRowToSelect;
        m_tableTracks->selectRow(initialRowToSelect);
        analyzeAlbumCommonFields();
        autoDetectFolderPattern();
        autoDetectFilePattern();
        syncTrackEditorFromCurrentRow();

        m_initialFolderName = QFileInfo(m_tracks[0].filePath).dir().dirName();
        m_initialFolderPatternIdx = m_cmbFolderPattern->currentIndex();
        m_initialFilePatternIdx = m_cmbFilePattern->currentIndex();
        m_initialDiscPrefix = m_chkPrefixDiscNumber->isChecked();
        m_initialAlbumArtist = m_txtAlbumArtist->text();
        m_initialArtist = m_txtArtist->text();
        m_initialAlbum = m_txtAlbum->text();
        m_initialYear = m_txtYear->text();
        m_initialGenre = m_txtGenre->text();
        m_initialDisc = m_txtDisc->text();
        m_initialComment = m_txtComment->text();
        m_initialCompilation = m_chkCompilation->isChecked();
    }

    m_isUpdatingUi = false;
    updateCoverPreview();
    updateLivePreviews();
    updateHealthBadges();
    updateActionSummary();
}

void AudioTagDialog::analyzeAlbumCommonFields()
{
    if (m_tracks.isEmpty()) return;

    QSet<QString> distinctArtists;
    QString firstArtist, firstAlbumArtist, firstAlbum, firstYear, firstGenre, firstDisc, firstComment;
    bool anyCompilationFlag = false;

    for (const AudioTrackItem &t : m_tracks) {
        const AudioMetadata &m = t.metadata;
        if (!m.artist.trimmed().isEmpty()) {
            distinctArtists.insert(m.artist.trimmed().toLower());
            if (firstArtist.isEmpty()) firstArtist = m.artist.trimmed();
        }
        if (firstAlbumArtist.isEmpty() && !m.albumArtist.trimmed().isEmpty()) firstAlbumArtist = m.albumArtist.trimmed();
        if (firstAlbum.isEmpty() && !m.album.trimmed().isEmpty()) firstAlbum = m.album.trimmed();
        if (firstYear.isEmpty() && !m.year.trimmed().isEmpty()) firstYear = m.year.trimmed();
        if (firstGenre.isEmpty() && !m.genre.trimmed().isEmpty()) firstGenre = m.genre.trimmed();
        if (firstDisc.isEmpty() && !m.discNumber.trimmed().isEmpty()) firstDisc = m.discNumber.trimmed();
        if (firstComment.isEmpty() && !m.comment.trimmed().isEmpty()) firstComment = m.comment.trimmed();
        if (m.isCompilation) anyCompilationFlag = true;
    }

    const bool isMultiArtist = (distinctArtists.size() >= 2) || anyCompilationFlag ||
                               firstAlbumArtist.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) == 0;

    m_chkCompilation->setChecked(isMultiArtist);
    m_txtArtist->setEnabled(!isMultiArtist);
    if (isMultiArtist) {
        m_txtAlbumArtist->setText(firstAlbumArtist.isEmpty() ? QStringLiteral("Various Artists") : firstAlbumArtist);
        m_txtArtist->clear();
    } else {
        m_txtAlbumArtist->setText(firstAlbumArtist.isEmpty() ? firstArtist : firstAlbumArtist);
        m_txtArtist->setText(firstArtist);
    }

    m_txtAlbum->setText(firstAlbum);
    m_txtYear->setText(firstYear);
    m_txtGenre->setText(firstGenre);
    m_txtDisc->setText(firstDisc);
    m_txtComment->setText(firstComment);
}

void AudioTagDialog::refreshCoverGallery()
{
    if (!m_listCovers) return;
    if (m_currentTrackIdx < 0 || m_currentTrackIdx >= m_tracks.size()) {
        m_listCovers->clear();
        m_listCovers->setVisible(false);
        return;
    }

    const QString trackPath = m_tracks[m_currentTrackIdx].filePath;
    if (trackPath != m_embeddedCoversTrackPath) {
        m_embeddedCoversTrackPath = trackPath;
        m_embeddedCovers = AudioProcessor::extractAllEmbeddedCovers(trackPath, 260);
        m_selectedCoverStreamIdx = m_embeddedCovers.isEmpty() ? -1 : m_embeddedCovers.first().videoStreamIndex;
    }

    m_listCovers->blockSignals(true);
    m_listCovers->clear();

    for (const EmbeddedCoverInfo &ec : m_embeddedCovers) {
        QString shortLabel = QStringLiteral("#%1 %2").arg(ec.videoStreamIndex + 1).arg(ec.roleLabel);
        if (shortLabel.length() > 14) shortLabel = shortLabel.left(13) + QStringLiteral("…");
        auto *it = new QListWidgetItem(QIcon(ec.pixmap.scaled(56, 56, Qt::KeepAspectRatio, Qt::SmoothTransformation)), shortLabel);
        it->setData(Qt::UserRole, ec.videoStreamIndex);
        it->setData(Qt::UserRole + 1, QStringLiteral("embedded"));
        it->setToolTip(tr("Embedded #%1: %2 (%3 × %4 px)").arg(ec.videoStreamIndex + 1).arg(ec.roleLabel).arg(ec.width).arg(ec.height));
        m_listCovers->addItem(it);
    }

    // Also list image files living in the album folder (cover.jpg, back.jpg, cd.jpg, etc.)
    m_folderCoverPaths.clear();
    const QDir albumDir = QFileInfo(trackPath).dir();
    const QFileInfoList imgFiles = albumDir.entryInfoList(
        {QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.png"), QStringLiteral("*.webp")},
        QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::IgnoreCase);
    const int maxFolderImgs = qMin(imgFiles.size(), 12);
    for (int i = 0; i < maxFolderImgs; ++i) {
        const QFileInfo &fi = imgFiles.at(i);
        QPixmap thumb(fi.absoluteFilePath());
        if (thumb.isNull()) continue;
        m_folderCoverPaths.append(fi.absoluteFilePath());
        QString label = QStringLiteral("📁 ") + fi.fileName();
        if (label.length() > 14) label = label.left(13) + QStringLiteral("…");
        auto *it = new QListWidgetItem(QIcon(thumb.scaled(48, 48, Qt::KeepAspectRatio, Qt::SmoothTransformation)), label);
        it->setData(Qt::UserRole, -1);
        it->setData(Qt::UserRole + 1, fi.absoluteFilePath());
        it->setToolTip(tr("Folder image: %1 (%2 × %3 px) — double-click to embed").arg(fi.fileName()).arg(thumb.width()).arg(thumb.height()));
        m_listCovers->addItem(it);
    }

    if (m_embeddedCovers.isEmpty() && !m_folderCoverPaths.isEmpty()) {
        if (m_selectedFolderCoverPath.isEmpty() || !m_folderCoverPaths.contains(m_selectedFolderCoverPath)) {
            m_selectedFolderCoverPath = m_folderCoverPaths.first();
        }
    } else if (!m_embeddedCovers.isEmpty() && !m_folderCoverPaths.contains(m_selectedFolderCoverPath)) {
        m_selectedFolderCoverPath.clear();
    }

    if (m_btnEmbedFolderImg) {
        m_btnEmbedFolderImg->setVisible(!m_selectedFolderCoverPath.isEmpty());
    }
    if (m_btnEmbedAllFolderImgs) {
        const bool showAll = (m_folderCoverPaths.size() >= 2);
        m_btnEmbedAllFolderImgs->setVisible(showAll);
        if (showAll) {
            m_btnEmbedAllFolderImgs->setText(tr("📥 Embed All (%1)").arg(m_folderCoverPaths.size()));
        }
    }

    m_listCovers->setVisible(m_listCovers->count() >= 2);
    if (m_listCovers->count() > 0) {
        m_listCovers->setCurrentRow(0);
    }
    m_listCovers->blockSignals(false);
}

void AudioTagDialog::updateCoverPreview()
{
    if (!m_lblCoverImage) return;
    refreshCoverGallery();
    const int previewDim = qMax(120, m_lblCoverImage->width() - 10);

    int embeddedCount = 0;
    for (const auto &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover) embeddedCount++;
    }
    const int total = m_tracks.size();

    if (m_removeCover) {
        m_lblCoverImage->setPixmap(QPixmap());
        m_lblCoverImage->setText(tr("No Cover\n(Will be removed)"));
        if (m_lblCoverInfo) {
            if (m_selectedCoverStreamIdx >= 0 && m_embeddedCovers.size() > 1) {
                m_lblCoverInfo->setText(
                    tr("Embedded image #%1 will be removed on Apply (%2 other embedded image(s) will be preserved).")
                        .arg(m_selectedCoverStreamIdx + 1)
                        .arg(m_embeddedCovers.size() - 1));
            } else {
                m_lblCoverInfo->setText(m_trackEditMode
                    ? tr("Cover art will be removed from the selected track on Apply.")
                    : tr("Cover art will be removed from all %1 tracks (and folder) on Apply.").arg(total));
            }
        }
        return;
    }

    if (!m_newCoverPath.isEmpty()) {
        QPixmap pix(m_newCoverPath);
        if (!pix.isNull()) {
            m_lblCoverImage->setText(QString());
            m_lblCoverImage->setPixmap(pix.scaled(previewDim, previewDim, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            if (m_lblCoverInfo) {
                if (!m_extraCoverPaths.isEmpty()) {
                    m_lblCoverInfo->setText(tr("<b>%1 Images Ready to Embed</b> • %2 × %3 px<br><small>Primary: %4 + %5 more image(s)</small>")
                                                .arg(1 + m_extraCoverPaths.size())
                                                .arg(pix.width()).arg(pix.height())
                                                .arg(QFileInfo(m_newCoverPath).fileName())
                                                .arg(m_extraCoverPaths.size()));
                } else if (m_appendNewCover) {
                    m_lblCoverInfo->setText(tr("<b>Additional Image Ready (Will be appended)</b> • %1 × %2 px<br><small>%3 — existing covers preserved</small>")
                                                .arg(pix.width()).arg(pix.height())
                                                .arg(QFileInfo(m_newCoverPath).fileName()));
                } else {
                    m_lblCoverInfo->setText(tr("<b>New Cover Ready</b> • %1 × %2 px<br><small>%3</small>")
                                                .arg(pix.width()).arg(pix.height())
                                                .arg(QFileInfo(m_newCoverPath).fileName()));
                }
            }
            return;
        }
    }

    if (m_currentTrackIdx >= 0 && m_currentTrackIdx < m_tracks.size()) {
        const AudioTrackItem &item = m_tracks[m_currentTrackIdx];
        if (!item.originalCover.isNull()) {
            m_lblCoverImage->setText(QString());
            m_lblCoverImage->setPixmap(item.originalCover.scaled(previewDim, previewDim, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            if (m_lblCoverInfo) {
                // Prefer real original dimensions from ffprobe stream metadata over the scaled preview pixmap
                const int origW = (!m_embeddedCovers.isEmpty() && m_embeddedCovers.first().width > 0)
                    ? m_embeddedCovers.first().width : item.originalCover.width();
                const int origH = (!m_embeddedCovers.isEmpty() && m_embeddedCovers.first().height > 0)
                    ? m_embeddedCovers.first().height : item.originalCover.height();
                if (embeddedCount == 0) {
                    m_lblCoverInfo->setText(tr("<b>Folder Image Only</b> • %1 × %2 px • Not embedded in audio files")
                                                .arg(origW).arg(origH));
                } else {
                    const QString extraInfo = (m_embeddedCovers.size() > 1)
                        ? tr(" • %1 embedded images").arg(m_embeddedCovers.size())
                        : QString();
                    m_lblCoverInfo->setText(tr("<b>Current Cover</b> • %1 × %2 px • %3/%4 tracks%5")
                                                .arg(origW).arg(origH)
                                                .arg(embeddedCount).arg(total).arg(extraInfo));
                }
            }
            return;
        }
    }

    m_lblCoverImage->setPixmap(QPixmap());
    m_lblCoverImage->setText(tr("🎵\nNo Cover Art"));
    if (m_lblCoverInfo) {
        m_lblCoverInfo->setText(tr("Present on %1/%2 tracks — use Download or Browse to add artwork.").arg(embeddedCount).arg(total));
    }
}

void AudioTagDialog::onTableRowSelected(int row)
{
    if (row >= 0 && row < m_tracks.size()) {
        m_currentTrackIdx = row;
        syncTrackEditorFromCurrentRow();
        updateCoverPreview();
    }
}

QString AudioTagDialog::saveCoverToAlbumFolder(const QString &sourcePath)
{
    if (sourcePath.isEmpty() || !QFileInfo::exists(sourcePath)) return QString();

    QString targetDir;
    if (m_currentTrackIdx >= 0 && m_currentTrackIdx < m_tracks.size()) {
        targetDir = QFileInfo(m_tracks[m_currentTrackIdx].filePath).dir().absolutePath();
    } else if (!m_tracks.isEmpty()) {
        targetDir = QFileInfo(m_tracks[0].filePath).dir().absolutePath();
    } else if (!m_initialFilePath.isEmpty()) {
        targetDir = QFileInfo(m_initialFilePath).dir().absolutePath();
    }

    if (targetDir.isEmpty() || !QDir(targetDir).exists()) return sourcePath;

    QFileInfo srcFi(sourcePath);
    if (srcFi.dir().absolutePath() == targetDir && srcFi.baseName().toLower() == "cover") {
        return sourcePath;
    }

    QString ext = srcFi.suffix().toLower();
    if (ext.isEmpty() || ext == "jpeg") ext = "jpg";
    QString destCover = QString("%1/cover.%2").arg(targetDir, ext);

    if (QFile::exists(destCover)) QFile::remove(destCover);
    if (QFile::copy(sourcePath, destCover)) return destCover;
    return sourcePath;
}

static QString initialCoverBrowseDir(const QList<AudioTrackItem> &tracks, int currentIdx, const QString &fallbackPath)
{
    QString dirPath;
    if (currentIdx >= 0 && currentIdx < tracks.size()) {
        dirPath = QFileInfo(tracks[currentIdx].filePath).absolutePath();
    } else if (!tracks.isEmpty()) {
        dirPath = QFileInfo(tracks.first().filePath).absolutePath();
    } else if (!fallbackPath.isEmpty()) {
        dirPath = QFileInfo(fallbackPath).absolutePath();
    }
    if (dirPath.isEmpty() || !QDir(dirPath).exists()) return QString();

    // If inside a disc subfolder (Cd 1, Cd 2, Disc 1) that has no local images, open its parent album folder if it has images
    const QDir curDir(dirPath);
    const QStringList imgFilters = {QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.png"), QStringLiteral("*.webp")};
    if (curDir.entryList(imgFilters, QDir::Files).isEmpty()) {
        const QString nameLow = curDir.dirName().toLower();
        if (nameLow.startsWith(QLatin1String("cd")) || nameLow.startsWith(QLatin1String("disc")) || nameLow.startsWith(QLatin1String("disk"))) {
            QDir parentDir = curDir;
            if (parentDir.cdUp() && !parentDir.entryList(imgFilters, QDir::Files).isEmpty()) {
                return parentDir.absolutePath();
            }
        }
    }
    return dirPath;
}

void AudioTagDialog::onChangeCoverClicked()
{
    const QString startDir = initialCoverBrowseDir(m_tracks, m_currentTrackIdx, m_initialFilePath);
    QString file = QFileDialog::getOpenFileName(this, tr("Select Cover Image"), startDir, tr("Images (*.jpg *.jpeg *.png *.webp)"));
    if (!file.isEmpty()) {
        m_newCoverPath = file;
        m_extraCoverPaths.clear();
        m_removeCover = false;
        m_appendNewCover = false;
        updateCoverPreview();
        updateLivePreviews();
        checkIfModified();
    }
}

void AudioTagDialog::onAddCoverClicked()
{
    const QString startDir = initialCoverBrowseDir(m_tracks, m_currentTrackIdx, m_initialFilePath);
    QString file = QFileDialog::getOpenFileName(this, tr("Add Additional Embedded Image"), startDir, tr("Images (*.jpg *.jpeg *.png *.webp)"));
    if (!file.isEmpty()) {
        m_newCoverPath = file;
        m_extraCoverPaths.clear();
        m_removeCover = false;
        m_appendNewCover = true;
        updateCoverPreview();
        updateLivePreviews();
        checkIfModified();
    }
}

void AudioTagDialog::onRemoveCoverClicked()
{
    m_removeCover = !m_removeCover;
    if (m_removeCover) {
        m_newCoverPath.clear();
        m_extraCoverPaths.clear();
        m_appendNewCover = false;
    }
    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();
}

void AudioTagDialog::onDownloadCoverClicked()
{
    if (m_tracks.isEmpty()) return;

    const QString artist = effectiveAlbumArtist();
    const QString album = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
    QString query = QStringLiteral("%1 %2").arg(artist, album).trimmed();
    if (query.isEmpty()) {
        query = QFileInfo(m_tracks[0].filePath).dir().dirName();
    }

    CoverSelectionDialog dlg(query, this);
    if (dlg.exec() == QDialog::Accepted) {
        QString downloadedPath = dlg.selectedCoverPath();
        if (!downloadedPath.isEmpty() && QFileInfo::exists(downloadedPath)) {
            m_newCoverPath = downloadedPath;
            m_extraCoverPaths.clear();
            m_removeCover = false;
            m_appendNewCover = false;
            updateCoverPreview();
            updateLivePreviews();
            checkIfModified();
        }
    }
}

void AudioTagDialog::revertAllEdits()
{
    if (m_tracks.isEmpty()) return;

    m_isUpdatingUi = true;
    m_cmbFolderPattern->setCurrentIndex(m_initialFolderPatternIdx);
    if (m_customFolderContainer) m_customFolderContainer->setVisible(m_initialFolderPatternIdx == kFolderCustomTemplateIdx);
    m_txtDirectFolderName->setText(m_initialFolderName);
    m_folderManuallyEdited = false;
    m_folderActionStaged = false;

    m_cmbFilePattern->setCurrentIndex(m_initialFilePatternIdx);
    m_chkPrefixDiscNumber->setChecked(m_initialDiscPrefix);
    m_filesActionStaged = false;

    m_txtAlbumArtist->setText(m_initialAlbumArtist);
    m_txtArtist->setText(m_initialArtist);
    m_txtArtist->setEnabled(!m_initialCompilation);
    m_txtAlbum->setText(m_initialAlbum);
    m_txtYear->setText(m_initialYear);
    m_txtGenre->setText(m_initialGenre);
    m_txtDisc->setText(m_initialDisc);
    m_txtComment->setText(m_initialComment);
    m_chkCompilation->setChecked(m_initialCompilation);

    for (int i = 0; i < m_tracks.size(); ++i) {
        AudioTrackItem &item = m_tracks[i];
        item.metadata = item.originalMetadata;
        item.customFileName.clear();

        QString numStr = item.originalMetadata.trackNumber.trimmed();
        if (numStr.contains('/')) numStr = numStr.split('/').first().trimmed();
        if (numStr.isEmpty()) {
            numStr = QString("%1").arg(i + 1, 2, 10, QChar('0'));
        } else {
            bool isInt = false;
            const int n = numStr.toInt(&isInt);
            if (isInt) numStr = QString("%1").arg(n, 2, 10, QChar('0'));
        }
        if (auto *it = m_tableTracks->item(i, 0)) it->setText(numStr);
        if (auto *it = m_tableTracks->item(i, 1)) {
            it->setText(item.originalMetadata.title.isEmpty() ? QFileInfo(item.filePath).completeBaseName() : item.originalMetadata.title);
        }
        if (auto *it = m_tableTracks->item(i, 2)) it->setText(item.originalMetadata.artist);
        if (auto *it = m_tableTracks->item(i, 3)) it->setText(item.originalMetadata.album);
        if (auto *it = m_tableTracks->item(i, 4)) it->setText(item.originalMetadata.year);
        if (auto *it = m_tableTracks->item(i, 5)) it->setText(item.originalMetadata.genre);
    }

    m_newCoverPath.clear();
    m_extraCoverPaths.clear();
    m_removeCover = false;
    m_appendNewCover = false;
    m_isUpdatingUi = false;

    syncTrackEditorFromCurrentRow();
    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();
}

void AudioTagDialog::onAutoNumberClicked()
{
    m_isUpdatingUi = true;
    for (int i = 0; i < m_tableTracks->rowCount(); ++i) {
        const QString num = QString("%1").arg(i + 1, 2, 10, QChar('0'));
        if (i < m_tracks.size()) m_tracks[i].metadata.trackNumber = num;
        if (QTableWidgetItem *item = m_tableTracks->item(i, 0)) item->setText(num);
    }
    m_isUpdatingUi = false;
    syncTrackEditorFromCurrentRow();
    updateLivePreviews();
    checkIfModified();
}

void AudioTagDialog::onAutoTitleFromFilenamesClicked()
{
    static const QRegularExpression reLeading(
        R"(^\s*(?:\[\d{1,2}(?:-\d{1,2})?\]|\d{1,2}(?:-\d{1,2})?(?!\.\d{3}))\s*(?:[\.\-_]\s*|\s+))");
    static const QRegularExpression reTrailing(R"(\s*\[[^\]]+\]\s*$)");

    m_isUpdatingUi = true;
    for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
        QString base = QFileInfo(m_tracks[i].filePath).completeBaseName();
        base.remove(reLeading);
        base.remove(reTrailing);
        base = base.trimmed();
        m_tracks[i].metadata.title = base;
        if (QTableWidgetItem *titleItem = m_tableTracks->item(i, 1)) titleItem->setText(base);
    }
    m_isUpdatingUi = false;
    syncTrackEditorFromCurrentRow();
    updateLivePreviews();
    checkIfModified();
}

bool AudioTagDialog::hasModifiedTags() const
{
    return hasTagFieldChanges() ||
           hasPendingFolderRename() ||
           (pendingFileRenameCount() > 0) ||
           m_removeCover ||
           !m_newCoverPath.isEmpty();
}

void AudioTagDialog::checkIfModified()
{
    updateActionSummary();
    emit tagsModified(hasModifiedTags());
}

void AudioTagDialog::applyTheme()
{
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDarkTheme();

    QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
    QString subTextCol = isDark ? QStringLiteral("#c5cbd3") : QStringLiteral("#475569");
    QString inputBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#ffffff");
    QString inputBorder = isDark ? QStringLiteral("#353b44") : QStringLiteral("#cbd5e1");
    QString groupBorder = isDark ? QStringLiteral("#2a2f35") : QStringLiteral("#cbd5e1");
    QString cardBg = isDark ? QStringLiteral("rgba(255, 255, 255, 0.02)") : QStringLiteral("rgba(15, 23, 42, 0.02)");
    QString tableBg = isDark ? QStringLiteral("#1e2226") : QStringLiteral("#ffffff");
    QString tableAltBg = isDark ? QStringLiteral("#24292f") : QStringLiteral("#f8fafc");
    QString headerBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#f1f5f9");
    QString selBg = isDark ? QStringLiteral("#383c42") : QStringLiteral("#e2e8f0");
    QString selText = isDark ? QStringLiteral("#ffffff") : QStringLiteral("#0f172a");
    QString btnBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#f1f5f9");
    QString btnHover = isDark ? QStringLiteral("#353b44") : QStringLiteral("#e2e8f0");
    QString accent = QStringLiteral("#61afef");
    QString accentSolid = QStringLiteral("#0284c7");
    QString accentHover = QStringLiteral("#0369a1");

    if (preset == ThemePreset::ZincGray) {
        textCol = QStringLiteral("#f8fafc");
        subTextCol = QStringLiteral("#d1d5db");
        inputBg = QStringLiteral("#2a2b2e");
        inputBorder = QStringLiteral("rgba(255, 255, 255, 0.16)");
        groupBorder = QStringLiteral("rgba(255, 255, 255, 0.12)");
        cardBg = QStringLiteral("rgba(255, 255, 255, 0.03)");
        tableBg = QStringLiteral("#26272a");
        tableAltBg = QStringLiteral("#2e3034");
        headerBg = QStringLiteral("#38393e");
        selBg = QStringLiteral("#4e5058");
        selText = QStringLiteral("#ffffff");
        btnBg = QStringLiteral("#47484e");
        btnHover = QStringLiteral("#585960");
        accent = QStringLiteral("#60a5fa");
        accentSolid = QStringLiteral("#2563eb");
        accentHover = QStringLiteral("#1d4ed8");
    } else if (preset == ThemePreset::BreezeDark) {
        inputBg = QStringLiteral("#22262a");
        inputBorder = QStringLiteral("#2a3037");
        groupBorder = QStringLiteral("#23272b");
        tableBg = QStringLiteral("#181b1d");
        tableAltBg = QStringLiteral("#22262a");
        headerBg = QStringLiteral("#22262a");
        selBg = QStringLiteral("#2a3037");
        btnBg = QStringLiteral("#22262a");
        btnHover = QStringLiteral("#2a3037");
        accent = QStringLiteral("#3daee9");
        accentSolid = QStringLiteral("#3daee9");
        accentHover = QStringLiteral("#2980b9");
    } else if (!isDark) {
        accent = QStringLiteral("#0284c7");
        accentSolid = QStringLiteral("#0284c7");
        accentHover = QStringLiteral("#0369a1");
    }

    setStyleSheet(QStringLiteral(
        "QLabel { color: %1; font-size: 13px; }"
        "QFrame#FolderReportBar, QFrame#FolderDiffCard { background-color: %15; border: 1px solid %4; border-radius: 8px; }"
        "QFrame#ScopeSwitchFrame { background-color: %2; border: 1px solid %3; border-radius: 10px; }"
        "QLineEdit, QComboBox { background-color: %2; border: 1px solid %3; border-radius: 6px; padding: 3px 8px; min-height: 20px; color: %1; font-size: 13px; }"
        "QLineEdit:focus, QComboBox:focus { border-color: %11; }"
        "QGroupBox { background-color: %15; border: 1px solid %4; border-radius: 8px; margin-top: 10px; padding-top: 12px; padding-bottom: 10px; padding-left: 8px; padding-right: 8px; font-weight: bold; font-size: 13px; color: %1; }"
        "QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 10px; padding: 0 4px; color: %11; }"
        "QTableWidget { background-color: %5; alternate-background-color: %6; color: %1; border: 1px solid %4; border-radius: 6px; gridline-color: %4; selection-background-color: %8; selection-color: %9; font-size: 13px; }"
        "QHeaderView::section { background-color: %7; color: %10; padding: 5px 6px; border: 1px solid %4; font-weight: bold; font-size: 12px; }"
        "QCheckBox { color: %10; font-size: 12px; spacing: 5px; }"
        "QCheckBox::indicator { width: 15px; height: 15px; background-color: %2; border: 1px solid %3; border-radius: 4px; }"
        "QCheckBox::indicator:checked { background-color: %12; border-color: %11; }"
        "QPushButton { background-color: %13; color: %1; border: 1px solid %3; border-radius: 6px; padding: 5px 10px; font-size: 12px; }"
        "QPushButton:hover { background-color: %14; color: %9; }"
        "QPushButton[tokenChip=\"true\"] { padding: 2px 5px; font-size: 11px; border-radius: 4px; color: %11; }"
    ).arg(textCol, inputBg, inputBorder, groupBorder, tableBg, tableAltBg, headerBg,
          selBg, selText, subTextCol, accent, accentSolid, btnBg, btnHover, cardBg));

    const QString scopeBtnStyle = QStringLiteral(
        "QPushButton { background: transparent; color: %1; border: none; border-radius: 8px; padding: 3px 12px; font-size: 12px; font-weight: 600; }"
        "QPushButton:hover { color: %2; }"
        "QPushButton:checked { background-color: %3; color: #ffffff; }")
        .arg(subTextCol, textCol, accentSolid);
    if (m_btnScopeAlbum) m_btnScopeAlbum->setStyleSheet(scopeBtnStyle);
    if (m_btnScopeTrack) m_btnScopeTrack->setStyleSheet(scopeBtnStyle);

    if (m_lblCoverImage) {
        m_lblCoverImage->setStyleSheet(QStringLiteral(
            "background-color: %1; border: 1px solid %2; border-radius: 12px; padding: 6px; color: %3; font-size: 14px;")
            .arg(tableBg, groupBorder, subTextCol));
    }
    if (m_listCovers) {
        m_listCovers->setStyleSheet(QStringLiteral(
            "QListWidget#CoverStripList { background: transparent; border: none; outline: none; }"
            "QListWidget#CoverStripList::item { background-color: %1; border: 1px solid %2; border-radius: 8px; padding: 4px; color: %3; font-size: 11px; }"
            "QListWidget#CoverStripList::item:hover { background-color: %4; border-color: %5; }"
            "QListWidget#CoverStripList::item:selected { background-color: %6; border: 2px solid %5; color: %7; font-weight: bold; }")
            .arg(tableBg, groupBorder, subTextCol, btnHover, accentSolid, selBg, selText));
    }
    if (m_btnFolderSearchOnline) {
        m_btnFolderSearchOnline->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %2; border-radius: 6px; padding: 6px 12px; font-weight: bold; font-size: 12px; }"
            "QPushButton:hover { background-color: %3; }")
            .arg(isDark ? QStringLiteral("#075985") : accentSolid, accentSolid, accentHover));
    }
    if (m_btnAutoFixAlbum) {
        m_btnAutoFixAlbum->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %2; border-radius: 6px; padding: 6px 12px; font-weight: bold; font-size: 12px; }"
            "QPushButton:hover { background-color: %3; }")
            .arg(isDark ? QStringLiteral("#15803d") : QStringLiteral("#16a34a"),
                 QStringLiteral("#16a34a"),
                 isDark ? QStringLiteral("#166534") : QStringLiteral("#15803d")));
    }
    if (m_btnRemoveCover) {
        m_btnRemoveCover->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ef4444; border: 1px solid %2; border-radius: 6px; padding: 0px; font-size: 12px; }"
            "QPushButton:hover { background-color: %3; border-color: #ef4444; }")
            .arg(btnBg, inputBorder, btnHover));
    }
    if (m_btnSearchTags) {
        m_btnSearchTags->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %2; border-radius: 6px; padding: 6px 12px; font-weight: bold; font-size: 12px; }"
            "QPushButton:hover { background-color: %3; }")
            .arg(isDark ? QStringLiteral("#075985") : accentSolid, accentSolid, accentHover));
    }
    if (m_btnSave) {
        m_btnSave->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; font-weight: bold; border: 1px solid %2; border-radius: 6px; padding: 6px 18px; font-size: 13px; }"
            "QPushButton:hover { background-color: %2; }")
            .arg(accentSolid, accentHover));
    }
}
