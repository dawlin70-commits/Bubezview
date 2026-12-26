#include "audio_tag_dialog.h"
#include "core/audio/audio_album_auditor.h"
#include "cover_selection_dialog.h"
#include "theme_manager.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QScrollArea>
#include <QHeaderView>
#include <QFileDialog>
#include <QMenu>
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
#include <QLocale>
#include <QPointer>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QDesktopServices>
#include <QTimer>
#include <QEventLoop>
#include <QThreadPool>
#include <QSemaphore>
#include <algorithm>
#include <cmath>

namespace {
constexpr int kFolderArtistSubdirIdx = 2;
constexpr int kFolderCustomTemplateIdx = 6;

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
                               bool autoDiscoverSiblings,
                               bool headlessBatch)
    : FramelessDialog(parent)
    , m_initialFilePath(currentFilePath)
    , m_isEmbedded(isEmbedded)
    , m_headlessAutoBatch(headlessBatch)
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
    m_extraCoverPaths.clear();
    m_selectedFolderCoverPath.clear();
    m_folderCoverPaths.clear();
    m_removeCover = false;
    m_appendNewCover = false;
    m_selectedCoverStreamIdx = -1;
    m_embeddedCoversTrackPath.clear();
    m_embeddedCovers.clear();
    m_lastMatchedReleaseMbid.clear();
    m_folderManuallyEdited = false;
    m_folderActionStaged = false;
    m_filesActionStaged = false;
    m_hasMixedDiscs = false;
    m_hasMixedAlbumArtists = false;

    m_isUpdatingUi = true;
    if (m_txtAlbumArtist) m_txtAlbumArtist->clear();
    if (m_txtArtist) m_txtArtist->clear();
    if (m_txtAlbum) m_txtAlbum->clear();
    if (m_txtYear) m_txtYear->clear();
    if (m_txtGenre) m_txtGenre->clear();
    if (m_txtDisc) {
        m_txtDisc->clear();
        m_txtDisc->setPlaceholderText(tr("e.g. 1/2"));
    }
    if (m_txtComment) m_txtComment->clear();
    if (m_chkCompilation) m_chkCompilation->setChecked(false);
    if (m_chkNoCoverAvailable) m_chkNoCoverAvailable->setChecked(false);
    m_initialNoCoverExempt = false;
    if (m_chkIgnoreWarnings) m_chkIgnoreWarnings->setChecked(false);
    m_initialIgnoreWarnings = false;
    if (m_chkApplyFolderRename) m_chkApplyFolderRename->setChecked(false);
    if (m_chkApplyFileRename) m_chkApplyFileRename->setChecked(false);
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
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    const QString savedFolderFmt = settings.value(QStringLiteral("audio_tag/custom_folder_format"),
                                                  QStringLiteral("{album_artist} - ({year}) {album}")).toString();

    auto makeSectionHeader = [](const QString &text, QWidget *parent) -> QLabel * {
        auto *lbl = new QLabel(text.toUpper(), parent);
        lbl->setObjectName(QStringLiteral("InspectorSectionTitle"));
        return lbl;
    };
    auto makeHairline = [](QWidget *parent, bool vertical = false) -> QFrame * {
        auto *line = new QFrame(parent);
        line->setObjectName(QStringLiteral("HairlineDivider"));
        if (vertical) {
            line->setFixedWidth(1);
            line->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        } else {
            line->setFixedHeight(1);
            line->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        }
        return line;
    };

    // 1. Top Navigation Strip: Album / Track Scope Switch on left + 4 clean status tabs on right
    auto *reportBar = new QFrame(this);
    reportBar->setObjectName(QStringLiteral("FolderReportBar"));
    auto *reportLayout = new QHBoxLayout(reportBar);
    reportLayout->setContentsMargins(14, 7, 14, 0);
    reportLayout->setSpacing(4);

    m_scopePill = new QFrame(reportBar);
    m_scopePill->setObjectName(QStringLiteral("ScopeSwitchFrame"));
    auto *scopeLayout = new QHBoxLayout(m_scopePill);
    scopeLayout->setContentsMargins(2, 2, 2, 2);
    scopeLayout->setSpacing(2);

    m_btnScopeAlbum = new QPushButton(tr("Album"), m_scopePill);
    m_btnScopeAlbum->setCheckable(true);
    m_btnScopeAlbum->setChecked(true);
    m_btnScopeAlbum->setCursor(Qt::PointingHandCursor);
    m_btnScopeAlbum->setToolTip(tr("Edit tags for the whole album"));

    m_btnScopeTrack = new QPushButton(tr("Track"), m_scopePill);
    m_btnScopeTrack->setCheckable(true);
    m_btnScopeTrack->setCursor(Qt::PointingHandCursor);
    m_btnScopeTrack->setToolTip(tr("Edit tags for the selected single track"));

    connect(m_btnScopeAlbum, &QPushButton::clicked, this, [this]() {
        if (m_activeSection == 1) setFilesFolderSubMode(false);
        else setEditScope(false);
    });
    connect(m_btnScopeTrack, &QPushButton::clicked, this, [this]() {
        if (m_activeSection == 1) setFilesFolderSubMode(true);
        else setEditScope(true);
    });

    scopeLayout->addWidget(m_btnScopeAlbum);
    scopeLayout->addWidget(m_btnScopeTrack);
    auto *scopeWrap = new QVBoxLayout();
    scopeWrap->setContentsMargins(0, 0, 0, 7);
    scopeWrap->addWidget(m_scopePill);
    reportLayout->addLayout(scopeWrap);
    reportLayout->addStretch(1);

    auto makeBadge = [reportBar](const QString &text, const QString &tip) -> QPushButton * {
        auto *b = new QPushButton(text, reportBar);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tip);
        b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        return b;
    };

    m_badgeFolder = makeBadge(tr("Info"), tr("Album overview, diagnosis, Wikipedia info, and folder naming"));
    m_badgeFiles = makeBadge(tr("Files"), tr("Click to manage audio filenames"));
    m_badgeTags = makeBadge(tr("Tags"), tr("Click to edit album & track metadata tags"));
    m_badgeCover = makeBadge(tr("Cover"), tr("Click to manage album cover art"));

    connect(m_badgeFolder, &QPushButton::clicked, this, [this]() { setActiveSection(0); });
    connect(m_badgeFiles, &QPushButton::clicked, this, [this]() { setActiveSection(1); });
    connect(m_badgeTags, &QPushButton::clicked, this, [this]() { setActiveSection(2); });
    connect(m_badgeCover, &QPushButton::clicked, this, [this]() { setActiveSection(3); });

    reportLayout->addWidget(m_badgeFolder);
    reportLayout->addWidget(m_badgeFiles);
    reportLayout->addWidget(m_badgeTags);
    reportLayout->addWidget(m_badgeCover);

    mainLayout->addWidget(reportBar);
    mainLayout->addWidget(makeHairline(this, false));

    // 2. Main Split Body: Borderless Left Studio Inspector (284px) | 1px Hairline | Open Right Canvas
    auto *bodyLayout = new QHBoxLayout();
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);

    m_leftStack = new QStackedWidget(this);
    m_leftStack->setObjectName(QStringLiteral("InspectorSidebar"));
    m_leftStack->setFixedWidth(284);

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

    // --- LEFT PAGE 0: Dedicated Info Quick Actions + Wikipedia & Web Lookup ---
    auto *leftPageInfo = new QWidget(m_leftStack);
    auto *leftPageInfoLayout = new QVBoxLayout(leftPageInfo);
    leftPageInfoLayout->setContentsMargins(14, 14, 14, 14);
    leftPageInfoLayout->setSpacing(9);

    leftPageInfoLayout->addWidget(makeSectionHeader(tr("Quick Actions"), leftPageInfo));

    m_btnAutoFixAlbum = new QPushButton(tr("✨ Auto-Fix Album"), leftPageInfo);
    m_btnAutoFixAlbum->setCursor(Qt::PointingHandCursor);
    m_btnAutoFixAlbum->setMinimumHeight(34);
    m_btnAutoFixAlbum->setToolTip(tr("Automatically audit and fix tags, partial/missing cover art, and naming for this album in preview (nothing is written until you click Apply)"));
    connect(m_btnAutoFixAlbum, &QPushButton::clicked, this, &AudioTagDialog::onAutoFixAlbumClicked);
    leftPageInfoLayout->addWidget(m_btnAutoFixAlbum);

    m_btnDeepSearch = new QPushButton(tr("🎧 Recognize Tracks (AcoustID)"), leftPageInfo);
    m_btnDeepSearch->setCursor(Qt::PointingHandCursor);
    m_btnDeepSearch->setMinimumHeight(32);
    m_btnDeepSearch->setToolTip(tr("Identify tracks by audio fingerprint via AcoustID (requires fpcalc and your free personal API key). Right-click to change saved API key."));
    m_btnDeepSearch->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_btnDeepSearch, &QPushButton::clicked, this, &AudioTagDialog::onDeepSearchClicked);
    connect(m_btnDeepSearch, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu menu(this);
        QAction *actKey = menu.addAction(tr("Configure AcoustID API Key..."));
        connect(actKey, &QAction::triggered, this, [this]() {
            QString key;
            promptAcoustIdApiKey(key, false);
        });
        menu.exec(m_btnDeepSearch->mapToGlobal(pos));
    });
    leftPageInfoLayout->addWidget(m_btnDeepSearch);

    leftPageInfoLayout->addSpacing(6);
    leftPageInfoLayout->addWidget(makeHairline(leftPageInfo, false));
    leftPageInfoLayout->addSpacing(6);

    leftPageInfoLayout->addWidget(makeSectionHeader(tr("Wikipedia & Web Lookup"), leftPageInfo));

    auto *wikiRow = new QHBoxLayout();
    wikiRow->setContentsMargins(0, 0, 0, 0);
    wikiRow->setSpacing(6);

    m_cmbWikiLang = new QComboBox(leftPageInfo);
    m_cmbWikiLang->addItem(QStringLiteral("IT"), QStringLiteral("it"));
    m_cmbWikiLang->addItem(QStringLiteral("EN"), QStringLiteral("en"));
    m_cmbWikiLang->addItem(QStringLiteral("FR"), QStringLiteral("fr"));
    m_cmbWikiLang->addItem(QStringLiteral("DE"), QStringLiteral("de"));
    m_cmbWikiLang->addItem(QStringLiteral("ES"), QStringLiteral("es"));
    m_cmbWikiLang->setFixedWidth(60);
    m_cmbWikiLang->setToolTip(tr("Wikipedia edition language"));
    const QString sysLang = QLocale::system().name().left(2).toLower();
    const int langIdx = m_cmbWikiLang->findData(sysLang);
    m_cmbWikiLang->setCurrentIndex(langIdx >= 0 ? langIdx : 1);

    m_btnWikiInfo = new QPushButton(tr("📖 Wikipedia"), leftPageInfo);
    m_btnWikiInfo->setCursor(Qt::PointingHandCursor);
    m_btnWikiInfo->setMinimumHeight(30);
    m_btnWikiInfo->setProperty("tagSearchBtn", true);
    m_btnWikiInfo->setToolTip(tr("Fetch album or artist summary inline from Wikipedia"));
    connect(m_btnWikiInfo, &QPushButton::clicked, this, &AudioTagDialog::fetchWikipediaAlbumInfo);

    wikiRow->addWidget(m_cmbWikiLang);
    wikiRow->addWidget(m_btnWikiInfo, 1);
    leftPageInfoLayout->addLayout(wikiRow);

    m_btnWebInfo = new QPushButton(tr("🌐 Web Browser"), leftPageInfo);
    m_btnWebInfo->setCursor(Qt::PointingHandCursor);
    m_btnWebInfo->setMinimumHeight(30);
    m_btnWebInfo->setProperty("tagSearchBtn", true);
    m_btnWebInfo->setToolTip(tr("Open a web search for this album in your default browser"));
    connect(m_btnWebInfo, &QPushButton::clicked, this, &AudioTagDialog::openWebAlbumSearch);
    leftPageInfoLayout->addWidget(m_btnWebInfo);

    leftPageInfoLayout->addSpacing(6);
    leftPageInfoLayout->addWidget(makeHairline(leftPageInfo, false));
    leftPageInfoLayout->addSpacing(4);

    m_chkIgnoreWarnings = new QCheckBox(tr("Ignore warnings"), leftPageInfo);
    m_chkIgnoreWarnings->setCursor(Qt::PointingHandCursor);
    m_chkIgnoreWarnings->setStyleSheet(QStringLiteral("QCheckBox { background: transparent; }"));
    m_chkIgnoreWarnings->setToolTip(
        tr("Mark this folder as OK (e.g. mixed formats, bootleg, or custom collection) so it no longer appears in 'Problems only' or Auto-Fix."));
    connect(m_chkIgnoreWarnings, &QCheckBox::toggled, this, [this](bool) {
        if (m_isUpdatingUi) return;
        updateHealthBadges();
        checkIfModified();
    });
    leftPageInfoLayout->addWidget(m_chkIgnoreWarnings);

    leftPageInfoLayout->addStretch();
    m_leftStack->addWidget(leftPageInfo);

    // --- LEFT PAGE 1: Files & Folder Naming Sub-Stack (0 = Files, 1 = Folder) ---
    m_filesLeftStack = new QStackedWidget(m_leftStack);

    // Subpage 0: Audio File Naming Tool
    auto *leftPageFiles = new QWidget(m_filesLeftStack);
    auto *leftPageFilesLayout = new QVBoxLayout(leftPageFiles);
    leftPageFilesLayout->setContentsMargins(14, 14, 14, 14);
    leftPageFilesLayout->setSpacing(9);

    leftPageFilesLayout->addWidget(makeSectionHeader(tr("Audio File Names"), leftPageFiles));

    leftPageFilesLayout->addWidget(new QLabel(tr("Filename Format:"), leftPageFiles));
    m_cmbFilePattern = new QComboBox(leftPageFiles);
    m_cmbFilePattern->addItems({
        tr("01 - Title"),
        tr("01. Title"),
        tr("01 - Artist - Title"),
        tr("Artist - Title (Single)"),
        tr("01 Title")
    });
    leftPageFilesLayout->addWidget(m_cmbFilePattern);

    m_chkPrefixDiscNumber = new QCheckBox(tr("Prefix disc number (e.g. 1-01)"), leftPageFiles);
    m_chkPrefixDiscNumber->setToolTip(tr("Prepends the disc number (1-01, 2-01...) at the start of each filename"));
    leftPageFilesLayout->addWidget(m_chkPrefixDiscNumber);

    m_chkApplyFileRename = new QCheckBox(tr("Rename files on Apply"), leftPageFiles);
    m_chkApplyFileRename->setToolTip(tr("When checked, renames audio files whose names differ from the preview on Apply"));
    leftPageFilesLayout->addWidget(m_chkApplyFileRename);

    auto *lblManualFileHint = new QLabel(tr("Double-click any cell in 'New File Name' on the right to rename individual files freely."), leftPageFiles);
    lblManualFileHint->setObjectName(QStringLiteral("MutedHintLabel"));
    lblManualFileHint->setWordWrap(true);
    leftPageFilesLayout->addSpacing(4);
    leftPageFilesLayout->addWidget(lblManualFileHint);

    leftPageFilesLayout->addStretch();
    m_filesLeftStack->addWidget(leftPageFiles);

    // Subpage 1: Album Folder Naming Tool
    auto *leftPageFolder = new QWidget(m_filesLeftStack);
    auto *leftPageFolderLayout = new QVBoxLayout(leftPageFolder);
    leftPageFolderLayout->setContentsMargins(14, 14, 14, 14);
    leftPageFolderLayout->setSpacing(8);

    leftPageFolderLayout->addWidget(makeSectionHeader(tr("Album Folder"), leftPageFolder));

    leftPageFolderLayout->addWidget(new QLabel(tr("Naming Preset:"), leftPageFolder));
    m_cmbFolderPattern = new QComboBox(leftPageFolder);
    m_cmbFolderPattern->addItems({
        tr("Album Artist - Album"),
        tr("Album Artist - (Year) Album"),
        tr("Album Artist / Year - Album"),
        tr("Year - Album"),
        tr("Album Artist"),
        tr("Album"),
        tr("Custom Template...")
    });
    leftPageFolderLayout->addWidget(m_cmbFolderPattern);

    auto *lblDefaultPresetHint = new QLabel(
        tr("Saved as the default format for future reorganizations."), leftPageFolder);
    lblDefaultPresetHint->setObjectName(QStringLiteral("MutedHintLabel"));
    lblDefaultPresetHint->setWordWrap(true);
    leftPageFolderLayout->addWidget(lblDefaultPresetHint);

    m_customFolderContainer = new QWidget(leftPageFolder);
    auto *cfLayout = new QVBoxLayout(m_customFolderContainer);
    cfLayout->setContentsMargins(0, 2, 0, 2);
    cfLayout->setSpacing(4);
    m_txtCustomFolderFormat = new QLineEdit(savedFolderFmt, m_customFolderContainer);
    m_txtCustomFolderFormat->setMinimumHeight(28);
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
    leftPageFolderLayout->addWidget(m_customFolderContainer);

    leftPageFolderLayout->addSpacing(2);
    leftPageFolderLayout->addWidget(new QLabel(tr("Target Folder Name:"), leftPageFolder));
    m_txtDirectFolderName = new QLineEdit(leftPageFolder);
    m_txtDirectFolderName->setMinimumHeight(28);
    m_txtDirectFolderName->setPlaceholderText(tr("Type any custom folder name..."));
    leftPageFolderLayout->addWidget(m_txtDirectFolderName);

    m_chkApplyFolderRename = new QCheckBox(tr("Rename folder on Apply"), leftPageFolder);
    m_chkApplyFolderRename->setToolTip(tr("When checked, renames or moves the album folder to the target name on Apply"));
    leftPageFolderLayout->addWidget(m_chkApplyFolderRename);

    leftPageFolderLayout->addStretch();
    m_filesLeftStack->addWidget(leftPageFolder);
    m_leftStack->addWidget(m_filesLeftStack);

    connect(m_cmbFolderPattern, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_customFolderContainer) m_customFolderContainer->setVisible(idx == kFolderCustomTemplateIdx);
        if (!m_isUpdatingUi) {
            QSettings(QStringLiteral("Bubez"), QStringLiteral("BubezView"))
                .setValue(QStringLiteral("audio_tag/default_folder_pattern"), idx);
            m_folderManuallyEdited = false;
            syncDirectFolderNameFromPattern();
            if (!m_trackEditMode) setFolderActionStaged(true);
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_txtCustomFolderFormat, &QLineEdit::textChanged, this, [this](const QString &txt) {
        QSettings(QStringLiteral("Bubez"), QStringLiteral("BubezView"))
            .setValue(QStringLiteral("audio_tag/custom_folder_format"), txt);
        if (!m_isUpdatingUi && m_cmbFolderPattern->currentIndex() == kFolderCustomTemplateIdx) {
            m_folderManuallyEdited = false;
            syncDirectFolderNameFromPattern();
            if (!m_trackEditMode) setFolderActionStaged(true);
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_txtDirectFolderName, &QLineEdit::textEdited, this, [this](const QString &) {
        if (!m_isUpdatingUi) {
            m_folderManuallyEdited = true;
            if (!m_trackEditMode) setFolderActionStaged(true);
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_chkApplyFolderRename, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_isUpdatingUi) return;
        m_folderActionStaged = checked && !m_trackEditMode;
        updateLivePreviews();
        checkIfModified();
    });

    connect(m_cmbFilePattern, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!m_isUpdatingUi) {
            for (AudioTrackItem &t : m_tracks) t.customFileName.clear();
            if (!m_trackEditMode) setFilesActionStaged(true);
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_chkPrefixDiscNumber, &QCheckBox::toggled, this, [this](bool) {
        if (!m_isUpdatingUi) {
            for (AudioTrackItem &t : m_tracks) t.customFileName.clear();
            if (!m_trackEditMode) setFilesActionStaged(true);
            updateLivePreviews();
            checkIfModified();
        }
    });
    connect(m_chkApplyFileRename, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_isUpdatingUi) return;
        m_filesActionStaged = checked && !m_trackEditMode;
        updateLivePreviews();
        checkIfModified();
    });

    // --- LEFT PAGE 2: Tag Editor Stack (Subpage 0 = Album Tags, Subpage 1 = Single Track Tags) ---
    m_tagsLeftStack = new QStackedWidget(m_leftStack);

    auto configureTagInput = [](QLineEdit *edit) {
        edit->setMinimumHeight(28);
        edit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    };

    // Subpage 0: Album Tags (clean borderless Studio Inspector form)
    auto *albumTagsScroll = new QScrollArea(m_tagsLeftStack);
    albumTagsScroll->setWidgetResizable(true);
    albumTagsScroll->setFrameShape(QFrame::NoFrame);
    albumTagsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    albumTagsScroll->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; border: none; }"));
    albumTagsScroll->viewport()->setAutoFillBackground(false);

    auto *albumTagsPage = new QWidget(albumTagsScroll);
    albumTagsPage->setAutoFillBackground(false);
    auto *atLayout = new QVBoxLayout(albumTagsPage);
    atLayout->setContentsMargins(14, 14, 14, 14);
    atLayout->setSpacing(7);

    atLayout->addWidget(makeSectionHeader(tr("Album Metadata"), albumTagsPage));

    // Quick 3-button online lookup row pinned right at the top (always visible without scrolling)
    auto *tagsSearchRow = new QHBoxLayout();
    tagsSearchRow->setSpacing(6);

    m_btnSearchTags = new QPushButton(tr("🔍 Online"), albumTagsPage);
    m_btnSearchTags->setCursor(Qt::PointingHandCursor);
    m_btnSearchTags->setMinimumHeight(30);
    m_btnSearchTags->setToolTip(tr("Search MusicBrainz by durations (CD TOC), track titles, tags, or folder"));
    connect(m_btnSearchTags, &QPushButton::clicked, this, &AudioTagDialog::onSearchOnlineTagsClicked);
    tagsSearchRow->addWidget(m_btnSearchTags, 1);

    auto *btnDeepTags = new QPushButton(tr("🎧 Deep"), albumTagsPage);
    btnDeepTags->setCursor(Qt::PointingHandCursor);
    btnDeepTags->setMinimumHeight(30);
    btnDeepTags->setProperty("tagSearchBtn", true);
    btnDeepTags->setToolTip(tr("Identify tracks by audio fingerprint via AcoustID (requires fpcalc and your free personal API key)"));
    connect(btnDeepTags, &QPushButton::clicked, this, &AudioTagDialog::onDeepSearchClicked);
    tagsSearchRow->addWidget(btnDeepTags, 1);

    auto *btnWebTags = new QPushButton(tr("🌐 Web"), albumTagsPage);
    btnWebTags->setCursor(Qt::PointingHandCursor);
    btnWebTags->setMinimumHeight(30);
    btnWebTags->setProperty("tagSearchBtn", true);
    btnWebTags->setToolTip(tr("Search this album on the web in your browser to quickly check year, tracklist, or edition"));
    connect(btnWebTags, &QPushButton::clicked, this, &AudioTagDialog::openWebAlbumSearch);
    tagsSearchRow->addWidget(btnWebTags, 1);
    atLayout->addLayout(tagsSearchRow);

    auto *lblAlbumArt = new QLabel(tr("Album Artist:"), albumTagsPage);
    m_txtAlbumArtist = new QLineEdit(albumTagsPage);
    configureTagInput(m_txtAlbumArtist);
    m_txtAlbumArtist->setPlaceholderText(tr("e.g. Various Artists"));
    atLayout->addWidget(lblAlbumArt);
    atLayout->addWidget(m_txtAlbumArtist);

    m_lblArtistAlbumRow = new QLabel(tr("Artist:"), albumTagsPage);
    m_txtArtist = new QLineEdit(albumTagsPage);
    configureTagInput(m_txtArtist);
    atLayout->addWidget(m_lblArtistAlbumRow);
    atLayout->addWidget(m_txtArtist);

    atLayout->addWidget(new QLabel(tr("Album:"), albumTagsPage));
    m_txtAlbum = new QLineEdit(albumTagsPage);
    configureTagInput(m_txtAlbum);
    atLayout->addWidget(m_txtAlbum);

    // Side-by-side Year + Disc row for compact, balanced proportions
    auto *yearDiscRow = new QHBoxLayout();
    yearDiscRow->setSpacing(8);
    auto *yearCol = new QVBoxLayout();
    yearCol->setSpacing(3);
    yearCol->addWidget(new QLabel(tr("Year:"), albumTagsPage));
    m_txtYear = new QLineEdit(albumTagsPage);
    configureTagInput(m_txtYear);
    yearCol->addWidget(m_txtYear);
    auto *discCol = new QVBoxLayout();
    discCol->setSpacing(3);
    discCol->addWidget(new QLabel(tr("Disc:"), albumTagsPage));
    m_txtDisc = new QLineEdit(albumTagsPage);
    configureTagInput(m_txtDisc);
    m_txtDisc->setPlaceholderText(tr("e.g. 1/2"));
    discCol->addWidget(m_txtDisc);
    yearDiscRow->addLayout(yearCol, 1);
    yearDiscRow->addLayout(discCol, 1);
    atLayout->addLayout(yearDiscRow);

    atLayout->addWidget(new QLabel(tr("Genre:"), albumTagsPage));
    m_txtGenre = new QLineEdit(albumTagsPage);
    configureTagInput(m_txtGenre);
    atLayout->addWidget(m_txtGenre);

    atLayout->addWidget(new QLabel(tr("Comment:"), albumTagsPage));
    m_txtComment = new QLineEdit(albumTagsPage);
    configureTagInput(m_txtComment);
    atLayout->addWidget(m_txtComment);

    atLayout->addSpacing(2);
    m_chkCompilation = new QCheckBox(tr("Compilation / Soundtrack"), albumTagsPage);
    m_chkCompilation->setToolTip(tr("Marks album as a compilation and preserves per-track artists"));
    atLayout->addWidget(m_chkCompilation);

    atLayout->addStretch();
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
    auto *ttLayout = new QVBoxLayout(trackTagsPage);
    ttLayout->setContentsMargins(14, 14, 14, 14);
    ttLayout->setSpacing(7);

    ttLayout->addWidget(makeSectionHeader(tr("Selected Track"), trackTagsPage));

    m_lblSelectedTrackHint = new QLabel(tr("Select a row on the right"), trackTagsPage);
    m_lblSelectedTrackHint->setObjectName(QStringLiteral("MutedHintLabel"));
    ttLayout->addWidget(m_lblSelectedTrackHint);

    ttLayout->addWidget(new QLabel(tr("Track #:"), trackTagsPage));
    m_txtTrackNum = new QLineEdit(trackTagsPage);
    configureTagInput(m_txtTrackNum);
    ttLayout->addWidget(m_txtTrackNum);

    ttLayout->addWidget(new QLabel(tr("Title:"), trackTagsPage));
    m_txtTrackTitle = new QLineEdit(trackTagsPage);
    configureTagInput(m_txtTrackTitle);
    ttLayout->addWidget(m_txtTrackTitle);

    ttLayout->addWidget(new QLabel(tr("Artist:"), trackTagsPage));
    m_txtTrackArtist = new QLineEdit(trackTagsPage);
    configureTagInput(m_txtTrackArtist);
    ttLayout->addWidget(m_txtTrackArtist);

    ttLayout->addWidget(new QLabel(tr("Genre:"), trackTagsPage));
    m_txtTrackGenre = new QLineEdit(trackTagsPage);
    configureTagInput(m_txtTrackGenre);
    ttLayout->addWidget(m_txtTrackGenre);

    // Per-track Year is only relevant for Compilation / Soundtrack albums with mixed release years
    m_lblTrackYear = new QLabel(tr("Year:"), trackTagsPage);
    m_txtTrackYear = new QLineEdit(trackTagsPage);
    configureTagInput(m_txtTrackYear);
    m_lblTrackYear->setVisible(false);
    m_txtTrackYear->setVisible(false);
    ttLayout->addWidget(m_lblTrackYear);
    ttLayout->addWidget(m_txtTrackYear);

    ttLayout->addStretch();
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
        if ((col == 2 || col == 3 || col == 4) && !m_folderManuallyEdited) {
            syncDirectFolderNameFromPattern();
        }
        updateLivePreviews();
        checkIfModified();
    };

    connect(m_txtAlbumArtist, &QLineEdit::textEdited, this, [this](const QString &) {
        if (!m_isUpdatingUi) {
            if (!m_folderManuallyEdited) syncDirectFolderNameFromPattern();
            updateLivePreviews();
            checkIfModified();
        }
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
        // Hide single-artist row in Compilation mode and reveal per-track Year in Track mode
        if (m_lblArtistAlbumRow) m_lblArtistAlbumRow->setVisible(!checked);
        if (m_txtArtist) {
            m_txtArtist->setVisible(!checked);
            m_txtArtist->setEnabled(!checked);
        }
        if (m_lblTrackYear) m_lblTrackYear->setVisible(checked);
        if (m_txtTrackYear) m_txtTrackYear->setVisible(checked);
        if (m_isUpdatingUi) return;
        m_isUpdatingUi = true;
        if (checked && m_txtAlbumArtist->text().trimmed().isEmpty()) {
            m_txtAlbumArtist->setText(QStringLiteral("Various Artists"));
        }
        m_isUpdatingUi = false;
        if (!m_folderManuallyEdited) syncDirectFolderNameFromPattern();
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

    // --- LEFT PAGE 3: Streamlined Album Cover Art Controls (3 clean actions, cover.jpg managed automatically) ---
    auto *leftPageCover = new QWidget(m_leftStack);
    auto *leftPageCoverLayout = new QVBoxLayout(leftPageCover);
    leftPageCoverLayout->setContentsMargins(14, 14, 14, 14);
    leftPageCoverLayout->setSpacing(10);

    leftPageCoverLayout->addWidget(makeSectionHeader(tr("Album Cover"), leftPageCover));

    m_btnDownloadCover = new QPushButton(tr("🌐 Search Online"), leftPageCover);
    m_btnDownloadCover->setCursor(Qt::PointingHandCursor);
    m_btnDownloadCover->setMinimumHeight(34);
    m_btnDownloadCover->setToolTip(tr("Search and choose cover art from online candidates"));
    connect(m_btnDownloadCover, &QPushButton::clicked, this, &AudioTagDialog::onDownloadCoverClicked);
    leftPageCoverLayout->addWidget(m_btnDownloadCover);

    m_btnChangeCover = new QPushButton(tr("📁 Choose from File..."), leftPageCover);
    m_btnChangeCover->setCursor(Qt::PointingHandCursor);
    m_btnChangeCover->setMinimumHeight(32);
    m_btnChangeCover->setToolTip(tr("Select a cover image from your local drive"));
    connect(m_btnChangeCover, &QPushButton::clicked, this, &AudioTagDialog::onChangeCoverClicked);
    leftPageCoverLayout->addWidget(m_btnChangeCover);

    m_btnRemoveCover = new QPushButton(tr("✕ Remove Cover"), leftPageCover);
    m_btnRemoveCover->setCursor(Qt::PointingHandCursor);
    m_btnRemoveCover->setMinimumHeight(32);
    m_btnRemoveCover->setToolTip(tr("Remove embedded cover art and folder cover.jpg on Apply"));
    connect(m_btnRemoveCover, &QPushButton::clicked, this, &AudioTagDialog::onRemoveCoverClicked);
    leftPageCoverLayout->addWidget(m_btnRemoveCover);

    m_chkNoCoverAvailable = new QCheckBox(tr("No cover available"), leftPageCover);
    m_chkNoCoverAvailable->setCursor(Qt::PointingHandCursor);
    m_chkNoCoverAvailable->setToolTip(
        tr("Mark this album (e.g. bootleg, live or custom recording) as having no official cover art "
           "so BubezView stops flagging it as missing."));
    connect(m_chkNoCoverAvailable, &QCheckBox::toggled, this, [this](bool) {
        if (m_isUpdatingUi) return;
        updateHealthBadges();
        checkIfModified();
    });
    leftPageCoverLayout->addSpacing(4);
    leftPageCoverLayout->addWidget(m_chkNoCoverAvailable);

    auto *lblCoverAutoHint = new QLabel(
        tr("Cover art is embedded in audio tags and also saved as cover.jpg in the album folder for universal player support."),
        leftPageCover);
    lblCoverAutoHint->setObjectName(QStringLiteral("MutedHintLabel"));
    lblCoverAutoHint->setWordWrap(true);
    leftPageCoverLayout->addSpacing(4);
    leftPageCoverLayout->addWidget(lblCoverAutoHint);

    leftPageCoverLayout->addStretch();
    m_leftStack->addWidget(leftPageCover);

    bodyLayout->addWidget(m_leftStack, 0);
    bodyLayout->addWidget(makeHairline(this, true), 0);

    // --- RIGHT COLUMN: Open Studio Canvas (4-Page Stack, zero nested outer boxes) ---
    m_rightStack = new QStackedWidget(this);
    m_rightStack->setObjectName(QStringLiteral("InspectorCanvas"));

    // Right Page 0: Dedicated Info & Album Diagnosis Dashboard (scrollable)
    auto *pageInfoScroll = new QScrollArea(m_rightStack);
    pageInfoScroll->setWidgetResizable(true);
    pageInfoScroll->setFrameShape(QFrame::NoFrame);
    pageInfoScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *pageInfo = new QWidget(pageInfoScroll);
    auto *infoViewLayout = new QVBoxLayout(pageInfo);
    infoViewLayout->setContentsMargins(18, 16, 18, 16);
    infoViewLayout->setSpacing(10);

    infoViewLayout->addWidget(makeSectionHeader(tr("Album Diagnosis"), pageInfo));

    m_lblFolderSummaryInfo = new QLabel(QString(), pageInfo);
    m_lblFolderSummaryInfo->setWordWrap(true);
    m_lblFolderSummaryInfo->setStyleSheet(QStringLiteral("font-weight: 600;"));
    infoViewLayout->addWidget(m_lblFolderSummaryInfo);

    auto makeJumpBtn = [pageInfo](const QString &label) -> QPushButton * {
        auto *b = new QPushButton(label, pageInfo);
        b->setCursor(Qt::PointingHandCursor);
        b->setVisible(false);
        b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        b->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: rgba(59, 130, 246, 0.16); color: #60a5fa; "
            "border: 1px solid rgba(59, 130, 246, 0.45); border-radius: 6px; padding: 3px 10px; font-weight: 600; font-size: 11px; }"
            "QPushButton:hover { background-color: rgba(59, 130, 246, 0.28); border-color: #60a5fa; }"));
        return b;
    };

    auto addDiagRow = [infoViewLayout](QLabel *lbl, QPushButton *btn) {
        auto *row = new QHBoxLayout();
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(10);
        row->addWidget(lbl, 1);
        row->addWidget(btn, 0, Qt::AlignVCenter);
        infoViewLayout->addLayout(row);
    };

    m_lblDiagTags = new QLabel(QString(), pageInfo);
    m_lblDiagTags->setWordWrap(true);
    m_btnJumpTags = makeJumpBtn(tr("Edit Tags →"));
    connect(m_btnJumpTags, &QPushButton::clicked, this, [this]() { setActiveSection(2); });

    m_btnResolveDuplicates = new QPushButton(tr("🔴 Duplicates →"), pageInfo);
    m_btnResolveDuplicates->setCursor(Qt::PointingHandCursor);
    m_btnResolveDuplicates->setVisible(false);
    m_btnResolveDuplicates->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_btnResolveDuplicates->setToolTip(tr("Open the Duplicates tool for this album, clean duplicates, and return here with updated info"));
    m_btnResolveDuplicates->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: rgba(239, 68, 68, 0.20); color: #f87171; "
        "border: 1px solid rgba(239, 68, 68, 0.55); border-radius: 6px; padding: 3px 10px; font-weight: 700; font-size: 11px; }"
        "QPushButton:hover { background-color: rgba(239, 68, 68, 0.34); border-color: #f87171; }"));
    connect(m_btnResolveDuplicates, &QPushButton::clicked, this, [this]() {
        if (!m_duplicateResolver || m_tracks.isEmpty()) return;
        QStringList curPaths;
        curPaths.reserve(m_tracks.size());
        for (const AudioTrackItem &t : m_tracks) curPaths.append(t.filePath);

        hide();
        int remainingDups = m_duplicateGroupCount;
        const QStringList surviving = m_duplicateResolver(curPaths, &remainingDups);
        m_duplicateGroupCount = qMax(0, remainingDups);

        QStringList existing;
        existing.reserve(surviving.size());
        for (const QString &p : surviving) {
            if (QFileInfo::exists(p)) existing.append(p);
        }
        if (!existing.isEmpty()) {
            reloadCandidateFiles(existing);
        } else {
            updateHealthBadges();
        }
        show();
        raise();
        activateWindow();
    });

    {
        auto *tagsDiagRow = new QHBoxLayout();
        tagsDiagRow->setContentsMargins(0, 0, 0, 0);
        tagsDiagRow->setSpacing(10);
        tagsDiagRow->addWidget(m_lblDiagTags, 1);
        tagsDiagRow->addWidget(m_btnResolveDuplicates, 0, Qt::AlignVCenter);
        tagsDiagRow->addWidget(m_btnJumpTags, 0, Qt::AlignVCenter);
        infoViewLayout->addLayout(tagsDiagRow);
    }

    m_lblDiagCover = new QLabel(QString(), pageInfo);
    m_lblDiagCover->setWordWrap(true);
    m_btnJumpCover = makeJumpBtn(tr("Fix Cover →"));
    connect(m_btnJumpCover, &QPushButton::clicked, this, [this]() { setActiveSection(3); });
    addDiagRow(m_lblDiagCover, m_btnJumpCover);

    m_lblDiagFiles = new QLabel(QString(), pageInfo);
    m_lblDiagFiles->setWordWrap(true);
    m_btnJumpFiles = makeJumpBtn(tr("Fix Files →"));
    connect(m_btnJumpFiles, &QPushButton::clicked, this, [this]() {
        setFilesFolderSubMode(false);
        setActiveSection(1);
    });
    addDiagRow(m_lblDiagFiles, m_btnJumpFiles);

    m_lblDiagFolder = new QLabel(QString(), pageInfo);
    m_lblDiagFolder->setWordWrap(true);
    m_btnJumpFolder = makeJumpBtn(tr("Fix Folder →"));
    connect(m_btnJumpFolder, &QPushButton::clicked, this, [this]() {
        setFilesFolderSubMode(true);
        setActiveSection(1);
    });
    addDiagRow(m_lblDiagFolder, m_btnJumpFolder);

    m_lblDiagExtras = new QLabel(QString(), pageInfo);
    m_lblDiagExtras->setWordWrap(true);
    m_lblDiagExtras->setVisible(false);
    infoViewLayout->addWidget(m_lblDiagExtras);

    m_lblDiagAllOk = new QLabel(QString(), pageInfo);
    m_lblDiagAllOk->setWordWrap(true);
    m_lblDiagAllOk->setVisible(false);
    infoViewLayout->addWidget(m_lblDiagAllOk);

    auto *diagActionRow = new QHBoxLayout();
    diagActionRow->setContentsMargins(0, 4, 0, 0);
    diagActionRow->setSpacing(8);
    m_btnUnifyCompilation = new QPushButton(tr("✨ Unify Collection / Compilation..."), pageInfo);
    m_btnUnifyCompilation->setCursor(Qt::PointingHandCursor);
    m_btnUnifyCompilation->setVisible(false);
    m_btnUnifyCompilation->setToolTip(tr("Unify all tracks as a Collection / Best Of (shared Album Artist) or as a Various Artists Compilation"));
    m_btnUnifyCompilation->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: rgba(245, 158, 11, 0.22); color: #fbbf24; "
        "border: 1px solid rgba(245, 158, 11, 0.55); border-radius: 6px; padding: 5px 12px; font-weight: 700; }"
        "QPushButton:hover { background-color: rgba(245, 158, 11, 0.34); border-color: #fbbf24; }"));
    connect(m_btnUnifyCompilation, &QPushButton::clicked, this, &AudioTagDialog::onUnifyCompilationClicked);
    diagActionRow->addWidget(m_btnUnifyCompilation);
    diagActionRow->addStretch();
    infoViewLayout->addLayout(diagActionRow);

    infoViewLayout->addStretch();
    pageInfoScroll->setWidget(pageInfo);
    m_rightStack->addWidget(pageInfoScroll);

    // Right Page 1: Files & Folder Sub-Stack (0 = Editable Audio Files Diff Table, 1 = Folder Preview)
    m_filesRightStack = new QStackedWidget(m_rightStack);

    // Subpage 0: Dedicated Editable Audio Files Diff Table
    auto *pageFiles = new QWidget(m_filesRightStack);
    auto *filesLayout = new QVBoxLayout(pageFiles);
    filesLayout->setContentsMargins(14, 12, 14, 12);
    filesLayout->setSpacing(8);

    m_lblFilesCount = new QLabel(tr("Rename Preview"), pageFiles);
    m_lblFilesCount->setObjectName(QStringLiteral("CanvasHeaderLabel"));
    filesLayout->addWidget(m_lblFilesCount);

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
    m_tableFilesPreview->setWordWrap(false);
    connect(m_tableFilesPreview, &QTableWidget::cellChanged, this, [this](int row, int col) {
        if (m_isUpdatingUi || col != 2 || row < 0 || row >= m_tracks.size()) return;
        if (auto *item = m_tableFilesPreview->item(row, 2)) {
            QString entered = sanitizePathComponent(item->text());
            const QString origExt = QFileInfo(m_tracks[row].filePath).suffix();
            if (!entered.isEmpty() && !origExt.isEmpty() && !entered.endsWith(QLatin1Char('.') + origExt, Qt::CaseInsensitive)) {
                entered += QLatin1Char('.') + origExt;
            }
            m_tracks[row].customFileName = entered;
            if (!m_trackEditMode) setFilesActionStaged(true);
            updateLivePreviews();
            checkIfModified();
        }
    });
    filesLayout->addWidget(m_tableFilesPreview, 1);
    m_filesRightStack->addWidget(pageFiles);

    // Subpage 1: Album Folder Rename Preview
    auto *pageFolderPreview = new QWidget(m_filesRightStack);
    auto *folderPreviewLayout = new QVBoxLayout(pageFolderPreview);
    folderPreviewLayout->setContentsMargins(18, 16, 18, 16);
    folderPreviewLayout->setSpacing(12);

    folderPreviewLayout->addWidget(makeSectionHeader(tr("Album Folder Preview"), pageFolderPreview));

    auto *folderDiffGrid = new QGridLayout();
    folderDiffGrid->setContentsMargins(0, 0, 0, 0);
    folderDiffGrid->setHorizontalSpacing(14);
    folderDiffGrid->setVerticalSpacing(8);

    m_lblParentPath = new QLabel(QStringLiteral("—"), pageFolderPreview);
    m_lblParentPath->setWordWrap(true);
    m_lblCurrentFolder = new QLabel(QStringLiteral("—"), pageFolderPreview);
    m_lblCurrentFolder->setWordWrap(true);
    m_lblTargetFolder = new QLabel(tr("(Unchanged)"), pageFolderPreview);
    m_lblTargetFolder->setWordWrap(true);

    auto *lblLoc = new QLabel(tr("Location:"), pageFolderPreview);
    lblLoc->setObjectName(QStringLiteral("MutedHintLabel"));
    auto *lblCur = new QLabel(tr("Current Folder:"), pageFolderPreview);
    lblCur->setObjectName(QStringLiteral("MutedHintLabel"));
    auto *lblNew = new QLabel(tr("New Folder:"), pageFolderPreview);
    lblNew->setObjectName(QStringLiteral("MutedHintLabel"));

    folderDiffGrid->addWidget(lblLoc, 0, 0);
    folderDiffGrid->addWidget(m_lblParentPath, 0, 1);
    folderDiffGrid->addWidget(lblCur, 1, 0);
    folderDiffGrid->addWidget(m_lblCurrentFolder, 1, 1);
    folderDiffGrid->addWidget(lblNew, 2, 0);
    folderDiffGrid->addWidget(m_lblTargetFolder, 2, 1);
    folderDiffGrid->setColumnStretch(1, 1);
    folderPreviewLayout->addLayout(folderDiffGrid);

    auto *lblFolderInPlaceHint = new QLabel(
        tr("Use this view to rename the album folder in place without moving your library. "
           "If you plan to reorganize your library in the Save Planner step, you can leave 'Rename folder on Apply' unchecked."),
        pageFolderPreview);
    lblFolderInPlaceHint->setObjectName(QStringLiteral("MutedHintLabel"));
    lblFolderInPlaceHint->setWordWrap(true);
    folderPreviewLayout->addSpacing(6);
    folderPreviewLayout->addWidget(lblFolderInPlaceHint);
    folderPreviewLayout->addStretch();
    m_filesRightStack->addWidget(pageFolderPreview);

    m_rightStack->addWidget(m_filesRightStack);

    // Right Page 2: Fully Editable Track Tags Table with balanced header + spacious toolbar buttons
    auto *pageTags = new QWidget(m_rightStack);
    auto *tagsLayout = new QVBoxLayout(pageTags);
    tagsLayout->setContentsMargins(14, 12, 14, 12);
    tagsLayout->setSpacing(8);

    auto *tagsToolsLayout = new QHBoxLayout();
    tagsToolsLayout->setSpacing(8);

    m_lblTracksCount = new QLabel(tr("Tracks"), pageTags);
    m_lblTracksCount->setObjectName(QStringLiteral("CanvasHeaderLabel"));
    tagsToolsLayout->addWidget(m_lblTracksCount);
    tagsToolsLayout->addStretch();

    m_btnAutoTitle = new QPushButton(tr("🏷️ From Filenames"), pageTags);
    m_btnAutoTitle->setCursor(Qt::PointingHandCursor);
    m_btnAutoTitle->setMinimumHeight(30);
    m_btnAutoTitle->setProperty("tagToolBtn", true);
    m_btnAutoTitle->setToolTip(tr("Populate track titles from filenames by stripping leading track numbers"));
    connect(m_btnAutoTitle, &QPushButton::clicked, this, &AudioTagDialog::onAutoTitleFromFilenamesClicked);
    tagsToolsLayout->addWidget(m_btnAutoTitle);

    m_btnAutoNumber = new QPushButton(tr("01..N"), pageTags);
    m_btnAutoNumber->setCursor(Qt::PointingHandCursor);
    m_btnAutoNumber->setMinimumHeight(30);
    m_btnAutoNumber->setProperty("tagToolBtn", true);
    m_btnAutoNumber->setToolTip(tr("Number all tracks sequentially with two digits"));
    connect(m_btnAutoNumber, &QPushButton::clicked, this, &AudioTagDialog::onAutoNumberClicked);
    tagsToolsLayout->addWidget(m_btnAutoNumber);

    m_btnTitleCase = new QPushButton(tr("Aa Title Case"), pageTags);
    m_btnTitleCase->setCursor(Qt::PointingHandCursor);
    m_btnTitleCase->setMinimumHeight(30);
    m_btnTitleCase->setProperty("tagToolBtn", true);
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
    m_tableTracks->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Interactive);
    m_tableTracks->horizontalHeader()->setSectionResizeMode(6, QHeaderView::ResizeToContents);
    m_tableTracks->setColumnWidth(2, 130);
    m_tableTracks->setColumnWidth(3, 95);
    m_tableTracks->setColumnWidth(5, 105);
    m_tableTracks->setWordWrap(false);
    m_tableTracks->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableTracks->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tableTracks->setAlternatingRowColors(true);
    connect(m_tableTracks, &QTableWidget::cellClicked, this, &AudioTagDialog::onTableRowSelected);
    connect(m_tableTracks, &QTableWidget::currentCellChanged, this, [this](int currentRow, int, int, int) {
        if (!m_isUpdatingUi && currentRow >= 0 && currentRow != m_currentTrackIdx) {
            onTableRowSelected(currentRow);
        }
    });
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

    // Right Page 3: Perfectly Vertically & Horizontally Centered Cover Art View + Multi-Image Strip
    auto *pageCover = new QWidget(m_rightStack);
    auto *coverViewLayout = new QVBoxLayout(pageCover);
    coverViewLayout->setContentsMargins(18, 10, 18, 10);
    coverViewLayout->setSpacing(8);
    coverViewLayout->addStretch(1);

    m_lblCoverImage = new QLabel(pageCover);
    m_lblCoverImage->setFixedSize(180, 180);
    m_lblCoverImage->setAlignment(Qt::AlignCenter);
    coverViewLayout->addWidget(m_lblCoverImage, 0, Qt::AlignHCenter);

    m_lblCoverInfo = new QLabel(tr("No cover art found."), pageCover);
    m_lblCoverInfo->setWordWrap(true);
    m_lblCoverInfo->setAlignment(Qt::AlignCenter);
    m_lblCoverInfo->setMinimumHeight(34);
    m_lblCoverInfo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_lblCoverInfo->setContentsMargins(0, 4, 0, 2);
    coverViewLayout->addWidget(m_lblCoverInfo);

    // Quick embed & partial-cover propagation buttons shown above the strip
    auto *folderEmbedRow = new QHBoxLayout();
    folderEmbedRow->setContentsMargins(0, 0, 0, 2);
    folderEmbedRow->setSpacing(8);
    folderEmbedRow->addStretch();

    m_btnPropagateCover = new QPushButton(tr("📋 Apply Cover to All Tracks"), pageCover);
    m_btnPropagateCover->setCursor(Qt::PointingHandCursor);
    m_btnPropagateCover->setVisible(false);
    m_btnPropagateCover->setToolTip(tr("Copy the existing embedded cover art to all tracks missing a cover (and save cover.jpg) on Apply"));
    m_btnPropagateCover->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: rgba(245, 158, 11, 0.22); color: #fbbf24; "
        "border: 1px solid rgba(245, 158, 11, 0.55); border-radius: 6px; padding: 4px 12px; font-weight: 700; font-size: 12px; }"
        "QPushButton:hover { background-color: rgba(245, 158, 11, 0.34); border-color: #fbbf24; }"));
    connect(m_btnPropagateCover, &QPushButton::clicked, this, [this]() {
        stageExistingEmbeddedCoverToAllTracks();
    });
    folderEmbedRow->addWidget(m_btnPropagateCover);

    m_btnEmbedFolderImg = new QPushButton(tr("📥 Use as Primary Cover"), pageCover);
    m_btnEmbedFolderImg->setCursor(Qt::PointingHandCursor);
    m_btnEmbedFolderImg->setVisible(false);
    m_btnEmbedFolderImg->setToolTip(tr("Stage the selected image (from folder or embedded strip) as the primary cover art on Apply"));
    m_btnEmbedFolderImg->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: rgba(37, 99, 235, 0.24); color: #60a5fa; "
        "border: 1px solid rgba(59, 130, 246, 0.55); border-radius: 6px; padding: 4px 12px; font-weight: 700; font-size: 12px; }"
        "QPushButton:hover { background-color: rgba(37, 99, 235, 0.38); border-color: #60a5fa; }"));
    connect(m_btnEmbedFolderImg, &QPushButton::clicked, this, [this]() {
        if (!m_selectedFolderCoverPath.isEmpty() && QFileInfo::exists(m_selectedFolderCoverPath)) {
            m_newCoverPath = m_selectedFolderCoverPath;
            m_extraCoverPaths.clear();
            m_removeCover = false;
            m_appendNewCover = false;
            updateCoverPreview();
            updateLivePreviews();
            checkIfModified();
            return;
        }
        // User selected an embedded image stream from the strip -> extract that exact image as primary cover
        if (m_selectedCoverStreamIdx >= 0 && !m_embeddedCoversTrackPath.isEmpty()) {
            const QList<EmbeddedCoverInfo> hiResCovers =
                AudioProcessor::extractAllEmbeddedCovers(m_embeddedCoversTrackPath, 1400);
            QPixmap chosen;
            for (const EmbeddedCoverInfo &ec : hiResCovers) {
                if (ec.videoStreamIndex == m_selectedCoverStreamIdx && !ec.pixmap.isNull()) {
                    chosen = ec.pixmap;
                    break;
                }
            }
            if (chosen.isNull()) {
                for (const EmbeddedCoverInfo &ec : m_embeddedCovers) {
                    if (ec.videoStreamIndex == m_selectedCoverStreamIdx && !ec.pixmap.isNull()) {
                        chosen = ec.pixmap;
                        break;
                    }
                }
            }
            if (!chosen.isNull()) {
                const QString tmpPath = QDir::tempPath()
                    + QStringLiteral("/bubez_selected_cover_%1_%2.jpg")
                          .arg(QCoreApplication::applicationPid()).arg(m_selectedCoverStreamIdx);
                if (chosen.save(tmpPath, "JPG", 95)) {
                    m_newCoverPath = tmpPath;
                    m_extraCoverPaths.clear();
                    m_removeCover = false;
                    m_appendNewCover = false;
                    updateCoverPreview();
                    updateLivePreviews();
                    checkIfModified();
                }
            }
        }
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
    m_listCovers->setGridSize(QSize(104, 80));
    m_listCovers->setFixedHeight(88);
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
        const int previewDim = qMax(120, m_lblCoverImage->width() - 22);

        if (sourceTag == QLatin1String("embedded") && streamIdx >= 0) {
            m_selectedCoverStreamIdx = streamIdx;
            m_selectedFolderCoverPath.clear();
            if (m_btnEmbedFolderImg) {
                m_btnEmbedFolderImg->setVisible(m_embeddedCovers.size() > 1);
            }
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

    coverViewLayout->addStretch(1);
    m_rightStack->addWidget(pageCover);

    bodyLayout->addWidget(m_rightStack, 1);
    mainLayout->addLayout(bodyLayout, 1);

    // 3. Bottom Action Bar with subtle top hairline
    mainLayout->addWidget(makeHairline(this, false));
    auto *footerBar = new QFrame(this);
    footerBar->setObjectName(QStringLiteral("InspectorFooter"));
    auto *actionsLayout = new QHBoxLayout(footerBar);
    actionsLayout->setContentsMargins(14, 10, 14, 10);
    actionsLayout->setSpacing(10);

    m_lblActionSummary = new QLabel(tr("No pending changes"), footerBar);
    m_lblActionSummary->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    m_btnReset = new QPushButton(tr("Reset"), footerBar);
    m_btnReset->setCursor(Qt::PointingHandCursor);
    m_btnReset->setMinimumHeight(32);
    m_btnReset->setEnabled(false);
    m_btnReset->setToolTip(tr("Revert all unsaved edits back to the last loaded or saved state"));
    connect(m_btnReset, &QPushButton::clicked, this, &AudioTagDialog::revertAllEdits);

    m_btnCancel = new QPushButton(tr("Cancel"), footerBar);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    m_btnCancel->setMinimumHeight(32);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btnSave = new QPushButton(tr("Apply Changes"), footerBar);
    m_btnSave->setCursor(Qt::PointingHandCursor);
    m_btnSave->setMinimumHeight(32);
    connect(m_btnSave, &QPushButton::clicked, this, &AudioTagDialog::onSaveClicked);

    actionsLayout->addWidget(m_lblActionSummary, 1);
    actionsLayout->addWidget(m_btnReset);
    actionsLayout->addWidget(m_btnCancel);
    actionsLayout->addWidget(m_btnSave);
    if (m_isEmbedded) {
        m_btnCancel->setVisible(false);
    }
    mainLayout->addWidget(footerBar);

    setActiveSection(0);
    setEditScope(false);
    applyTheme();
}

void AudioTagDialog::setDuplicateResolver(int duplicateGroupCount,
                                          std::function<QStringList(const QStringList &, int *)> resolver)
{
    m_duplicateGroupCount = qMax(0, duplicateGroupCount);
    m_duplicateResolver = std::move(resolver);
    updateHealthBadges();
}

void AudioTagDialog::reloadCandidateFiles(const QStringList &newCandidateFiles)
{
    if (newCandidateFiles.isEmpty()) return;
    m_candidateFiles = newCandidateFiles;
    m_initialFilePath = newCandidateFiles.first();
    m_currentTrackIdx = 0;
    m_embeddedCoversTrackPath.clear();
    loadTracks();
    updateHealthBadges();
    updateActionSummary();
}

void AudioTagDialog::setActiveSection(int sectionIndex)
{
    m_activeSection = qBound(0, sectionIndex, 3);
    if (m_leftStack) m_leftStack->setCurrentIndex(m_activeSection);
    if (m_rightStack) m_rightStack->setCurrentIndex(m_activeSection);

    // Contextual top-left switch: hidden on Info (0) and Cover (3);
    // Files | Folder on Tab 1; Album | Track on Tab 2 (Tags).
    if (m_scopePill) {
        const bool showSwitch = (m_activeSection == 1 || m_activeSection == 2);
        m_scopePill->setVisible(showSwitch);
        if (m_activeSection == 1) {
            if (m_btnScopeAlbum) {
                m_btnScopeAlbum->setText(tr("Files"));
                m_btnScopeAlbum->setToolTip(tr("Manage audio track filenames"));
                m_btnScopeAlbum->setChecked(!m_filesFolderSubMode);
            }
            if (m_btnScopeTrack) {
                m_btnScopeTrack->setText(tr("Folder"));
                m_btnScopeTrack->setToolTip(tr("Manage album folder naming"));
                m_btnScopeTrack->setChecked(m_filesFolderSubMode);
            }
            if (m_filesLeftStack) m_filesLeftStack->setCurrentIndex(m_filesFolderSubMode ? 1 : 0);
            if (m_filesRightStack) m_filesRightStack->setCurrentIndex(m_filesFolderSubMode ? 1 : 0);
        } else if (m_activeSection == 2) {
            if (m_btnScopeAlbum) {
                m_btnScopeAlbum->setText(tr("Album"));
                m_btnScopeAlbum->setToolTip(tr("Edit tags for the whole album"));
                m_btnScopeAlbum->setChecked(!m_trackEditMode);
            }
            if (m_btnScopeTrack) {
                m_btnScopeTrack->setText(tr("Track"));
                m_btnScopeTrack->setToolTip(tr("Edit tags for the selected single track"));
                m_btnScopeTrack->setChecked(m_trackEditMode);
            }
        }
    }

    updateHealthBadges();
    updateActionSummary();
}

void AudioTagDialog::setFilesFolderSubMode(bool folderMode)
{
    m_filesFolderSubMode = folderMode;
    if (m_filesLeftStack) m_filesLeftStack->setCurrentIndex(folderMode ? 1 : 0);
    if (m_filesRightStack) m_filesRightStack->setCurrentIndex(folderMode ? 1 : 0);
    if (m_activeSection == 1) {
        if (m_btnScopeAlbum) m_btnScopeAlbum->setChecked(!folderMode);
        if (m_btnScopeTrack) m_btnScopeTrack->setChecked(folderMode);
    }
}

bool AudioTagDialog::stageExistingEmbeddedCoverToAllTracks()
{
    if (m_tracks.isEmpty()) return false;

    // Prefer the currently selected embedded stream if available, otherwise first track with embedded cover
    QString sourceTrackPath;
    for (const AudioTrackItem &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover) {
            sourceTrackPath = t.filePath;
            break;
        }
    }
    if (sourceTrackPath.isEmpty()) return false;

    QPixmap fullCover = AudioProcessor::extractCoverArt(sourceTrackPath, 1400);
    if (fullCover.isNull()) {
        for (const AudioTrackItem &t : m_tracks) {
            if (!t.originalCover.isNull()) {
                fullCover = t.originalCover;
                break;
            }
        }
    }
    if (fullCover.isNull()) return false;

    const QString tmpPath = QDir::tempPath() + QStringLiteral("/bubez_propagate_cover_%1_%2.jpg")
                                .arg(QCoreApplication::applicationPid())
                                .arg(qHash(sourceTrackPath), 0, 16);
    if (!fullCover.save(tmpPath, "JPG", 95)) return false;

    m_newCoverPath = tmpPath;
    m_extraCoverPaths.clear();
    m_removeCover = false;
    m_appendNewCover = false;
    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();
    return true;
}

void AudioTagDialog::setEditScope(bool trackMode)
{
    m_trackEditMode = trackMode;
    if (m_activeSection == 2) {
        if (m_btnScopeAlbum) m_btnScopeAlbum->setChecked(!trackMode);
        if (m_btnScopeTrack) m_btnScopeTrack->setChecked(trackMode);
    }
    if (m_tagsLeftStack) m_tagsLeftStack->setCurrentIndex(trackMode ? 1 : 0);
    if (m_chkApplyFolderRename) m_chkApplyFolderRename->setEnabled(!trackMode);
    if (m_chkApplyFileRename) m_chkApplyFileRename->setEnabled(!trackMode);
    if (trackMode) syncTrackEditorFromCurrentRow();
    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();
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

    // Probe metadata in parallel across CPU cores so large multi-disc albums (e.g. 42 tracks) open in <0.5s
    const int totalFiles = m_candidateFiles.size();
    QVector<AudioMetadata> probedMeta(totalFiles);
    if (totalFiles > 1) {
        QSemaphore doneSem(0);
        QThreadPool *pool = QThreadPool::globalInstance();
        for (int i = 0; i < totalFiles; ++i) {
            const QString path = m_candidateFiles.at(i);
            pool->start([i, path, &probedMeta, &doneSem]() {
                probedMeta[i] = AudioProcessor::readMetadata(path);
                doneSem.release();
            });
        }
        doneSem.acquire(totalFiles);
    } else if (totalFiles == 1) {
        probedMeta[0] = AudioProcessor::readMetadata(m_candidateFiles.first());
    }

    for (int i = 0; i < totalFiles; ++i) {
        const QString &path = m_candidateFiles.at(i);
        const AudioMetadata &meta = probedMeta.at(i);
        QPixmap cov;
        // Skip expensive QPixmap cover extraction in headless batch Auto-Fix (UI is never shown)
        if (!m_headlessAutoBatch) {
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
        }

        AudioTrackItem item;
        item.filePath = path;
        item.metadata = meta;
        item.originalMetadata = meta;
        item.originalCover = cov;
        // Only count artwork actually embedded inside the audio stream (not arbitrary folder scans like disc.jpg)
        item.originalHadCover = meta.hasEmbeddedCover;
        m_tracks.append(item);
    }

    // Sort tracks cleanly by (discNumber, trackNumber, fileName) so multi-disc albums always stay in CD1 -> CD2 -> CD3 order
    auto parseLeadingInt = [](const QString &raw, int fallback) -> int {
        const QString s = raw.trimmed().section(QLatin1Char('/'), 0, 0).trimmed();
        bool ok = false;
        const int v = s.toInt(&ok);
        return (ok && v > 0) ? v : fallback;
    };
    std::stable_sort(m_tracks.begin(), m_tracks.end(), [&parseLeadingInt](const AudioTrackItem &a, const AudioTrackItem &b) {
        const int da = parseLeadingInt(a.metadata.discNumber, 1);
        const int db = parseLeadingInt(b.metadata.discNumber, 1);
        if (da != db) return da < db;
        const int ta = parseLeadingInt(a.metadata.trackNumber, 999999);
        const int tb = parseLeadingInt(b.metadata.trackNumber, 999999);
        if (ta != tb) return ta < tb;
        return QFileInfo(a.filePath).fileName().localeAwareCompare(QFileInfo(b.filePath).fileName()) < 0;
    });

    for (const AudioTrackItem &item : m_tracks) {
        const AudioMetadata &meta = item.metadata;
        m_tableTracks->insertRow(row);

        QString numStr = meta.trackNumber.trimmed();
        if (numStr.contains('/')) numStr = numStr.split('/').first().trimmed();
        if (!numStr.isEmpty()) {
            bool isInt = false;
            const int n = numStr.toInt(&isInt);
            if (isInt) numStr = QString("%1").arg(n, 2, 10, QChar('0'));
        }
        auto *numItem = new QTableWidgetItem(numStr);
        numItem->setTextAlignment(Qt::AlignCenter);
        m_tableTracks->setItem(row, 0, numItem);

        m_tableTracks->setItem(row, 1, new QTableWidgetItem(meta.title));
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

        if (item.filePath == m_initialFilePath) {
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
        m_initialNoCoverExempt = AudioProcessor::isAlbumCoverExempt(
            effectiveAlbumArtist(), m_initialAlbum, m_initialFolderName);
        if (m_chkNoCoverAvailable) m_chkNoCoverAvailable->setChecked(m_initialNoCoverExempt);
        m_initialIgnoreWarnings = AudioProcessor::isAlbumWarningsIgnored(
            effectiveAlbumArtist(), m_initialAlbum, m_initialFolderName);
        if (m_chkIgnoreWarnings) m_chkIgnoreWarnings->setChecked(m_initialIgnoreWarnings);
    }

    m_isUpdatingUi = false;
    if (!m_headlessAutoBatch) {
        updateCoverPreview();
        updateLivePreviews();
        updateHealthBadges();
        updateActionSummary();
    }
}

void AudioTagDialog::analyzeAlbumCommonFields()
{
    if (m_tracks.isEmpty()) return;

    QList<AudioAlbumAuditor::TrackInput> auditInputs;
    auditInputs.reserve(m_tracks.size());
    QString firstArtist, firstAlbumArtist, firstAlbum, firstYear, firstGenre, firstDisc, firstComment;

    for (const AudioTrackItem &t : m_tracks) {
        const AudioMetadata &m = t.metadata;
        if (firstArtist.isEmpty() && !m.artist.trimmed().isEmpty()) firstArtist = m.artist.trimmed();
        if (firstAlbumArtist.isEmpty() && !m.albumArtist.trimmed().isEmpty()) firstAlbumArtist = m.albumArtist.trimmed();
        if (firstAlbum.isEmpty() && !m.album.trimmed().isEmpty()) firstAlbum = m.album.trimmed();
        if (firstYear.isEmpty() && !m.year.trimmed().isEmpty()) firstYear = m.year.trimmed();
        if (firstGenre.isEmpty() && !m.genre.trimmed().isEmpty()) firstGenre = m.genre.trimmed();
        if (firstDisc.isEmpty() && !m.discNumber.trimmed().isEmpty()) firstDisc = m.discNumber.trimmed();
        if (firstComment.isEmpty() && !m.comment.trimmed().isEmpty()) firstComment = m.comment.trimmed();

        AudioAlbumAuditor::TrackInput ti;
        ti.filePath = t.filePath;
        ti.fileName = t.customFileName;
        ti.metadata = m;
        ti.hasCover = t.originalHadCover || m.hasEmbeddedCover;
        auditInputs.append(ti);
    }

    AudioAlbumAuditor::AuditOptions opts;
    opts.checkFolderCover = false;
    opts.checkCueSheets = false;
    opts.treatAsAlbum = (m_tracks.size() >= 2);
    const AudioAlbumAuditor::AuditReport rep = AudioAlbumAuditor::audit(auditInputs, opts);

    m_hasMixedAlbumArtists = rep.hasMixedAlbumArtists;
    m_hasMixedDiscs = rep.hasMixedDiscs;

    // Prefer AudioAlbumAuditor's dominant values over track[0] so a single mistagged first track
    // never pollutes the album-level editor fields.
    const QString domArtist = !rep.dominantArtist.isEmpty() ? rep.dominantArtist : firstArtist;
    const QString domAlbumArtist = !rep.dominantAlbumArtist.isEmpty() ? rep.dominantAlbumArtist : firstAlbumArtist;
    const QString domAlbum = !rep.dominantAlbum.isEmpty() ? rep.dominantAlbum : firstAlbum;
    const QString domYear = !rep.dominantYear.isEmpty() ? rep.dominantYear : firstYear;
    const QString domGenre = !rep.dominantGenre.isEmpty() ? rep.dominantGenre : firstGenre;

    // Only treat as compilation if AudioAlbumAuditor confirms a genuine multi-artist compilation
    // (never on single-artist Greatest Hits with a stray TCMP=1 flag or 1 outlier track).
    m_chkCompilation->setChecked(rep.isCompilation);
    m_txtArtist->setEnabled(!rep.isCompilation);
    if (rep.isCompilation) {
        m_txtAlbumArtist->setText(domAlbumArtist.isEmpty() ? QStringLiteral("Various Artists") : domAlbumArtist);
        m_txtArtist->clear();
    } else {
        m_txtAlbumArtist->setText(domAlbumArtist.isEmpty() ? domArtist : domAlbumArtist);
        m_txtArtist->setText(domArtist);
    }

    m_txtAlbum->setText(domAlbum);
    m_txtYear->setText(domYear);
    m_txtGenre->setText(domGenre);
    if (m_hasMixedDiscs) {
        m_txtDisc->clear();
        m_txtDisc->setPlaceholderText(tr("Mixed (per-track)"));
    } else {
        m_txtDisc->setPlaceholderText(tr("e.g. 1/2"));
        m_txtDisc->setText(firstDisc);
    }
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

    // Also list image files living in the album folder, sorted so front/cover/folder ALWAYS come before back/inlay/booklet
    m_folderCoverPaths.clear();
    const QDir albumDir = QFileInfo(trackPath).dir();
    QFileInfoList imgFiles = albumDir.entryInfoList(
        {QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.png"), QStringLiteral("*.webp")},
        QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::IgnoreCase);
    auto coverNameRank = [](const QFileInfo &fi) -> int {
        const QString stem = fi.completeBaseName().toLower();
        if (stem == QLatin1String("cover") || stem == QLatin1String("front") || stem == QLatin1String("folder")) return 0;
        if (stem.contains(QLatin1String("front")) || stem.contains(QLatin1String("cover")) || stem.contains(QLatin1String("folder"))) return 1;
        if (stem.contains(QLatin1String("back")) || stem.contains(QLatin1String("inlay"))
            || stem.contains(QLatin1String("booklet")) || stem.contains(QLatin1String("cd"))
            || stem.contains(QLatin1String("disc"))) return 3;
        return 2;
    };
    std::stable_sort(imgFiles.begin(), imgFiles.end(), [&coverNameRank](const QFileInfo &a, const QFileInfo &b) {
        const int ra = coverNameRank(a);
        const int rb = coverNameRank(b);
        if (ra != rb) return ra < rb;
        return a.fileName().localeAwareCompare(b.fileName()) < 0;
    });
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

    int embeddedCount = 0;
    for (const auto &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover) embeddedCount++;
    }
    const int total = m_tracks.size();

    if (m_removeCover) {
        if (m_listCovers) m_listCovers->setVisible(false);
        if (m_btnEmbedFolderImg) m_btnEmbedFolderImg->setVisible(false);
        if (m_btnEmbedAllFolderImgs) m_btnEmbedAllFolderImgs->setVisible(false);
        if (m_btnPropagateCover) m_btnPropagateCover->setVisible(false);
        m_lblCoverImage->clear();
        m_lblCoverImage->setPixmap(QPixmap());
        m_lblCoverImage->setText(tr("🎵\nNo Cover Art\n(Will be removed)"));
        if (m_lblCoverInfo) {
            m_lblCoverInfo->setText(m_trackEditMode
                ? tr("Cover art will be removed from the selected track on Apply.")
                : tr("Cover art will be removed from all %1 tracks (and folder) on Apply.").arg(total));
        }
        return;
    }

    refreshCoverGallery();
    if (m_btnPropagateCover) {
        m_btnPropagateCover->setVisible(embeddedCount > 0 && embeddedCount < total && m_newCoverPath.isEmpty());
    }
    const int previewDim = qMax(120, m_lblCoverImage->width() - 22);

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
    const bool needsJpgConvert = (ext != QLatin1String("jpg") && ext != QLatin1String("jpeg") && ext != QLatin1String("png"));
    if (ext.isEmpty() || ext == QLatin1String("jpeg") || needsJpgConvert) {
        ext = QStringLiteral("jpg");
    }
    const QString destCover = QStringLiteral("%1/cover.%2").arg(targetDir, ext);

    if (needsJpgConvert) {
        QImage img(sourcePath);
        if (!img.isNull()) {
            if (QFile::exists(destCover)) QFile::remove(destCover);
            if (img.save(destCover, "JPG", 92)) return destCover;
        }
    }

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
        if (m_chkNoCoverAvailable) m_chkNoCoverAvailable->setChecked(false);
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
    // Always clear any staged cover and mark existing artwork for removal so the preview disappears immediately
    m_newCoverPath.clear();
    m_extraCoverPaths.clear();
    m_appendNewCover = false;
    m_selectedCoverStreamIdx = -1;
    m_selectedFolderCoverPath.clear();

    bool hasExistingCover = false;
    for (const auto &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover || !t.originalCover.isNull()) {
            hasExistingCover = true;
            break;
        }
    }
    m_removeCover = hasExistingCover;

    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();
}

void AudioTagDialog::onDownloadCoverClicked()
{
    if (m_tracks.isEmpty()) return;

    // Pass structured album metadata so CoverSelectionDialog can run targeted multi-source
    // queries (Cover Art Archive, Deezer, iTunes) and rank candidates accurately.
    CoverSearchContext ctx;
    ctx.artist = effectiveAlbumArtist();
    ctx.album = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
    ctx.year = m_txtYear ? m_txtYear->text().trimmed() : QString();
    ctx.releaseMbid = m_lastMatchedReleaseMbid;
    ctx.fallbackQuery = QFileInfo(m_tracks[0].filePath).dir().dirName();

    CoverSelectionDialog dlg(ctx, this);
    if (dlg.exec() == QDialog::Accepted) {
        QString downloadedPath = dlg.selectedCoverPath();
        if (!downloadedPath.isEmpty() && QFileInfo::exists(downloadedPath)) {
            m_newCoverPath = downloadedPath;
            m_extraCoverPaths.clear();
            m_removeCover = false;
            m_appendNewCover = false;
            if (m_chkNoCoverAvailable) m_chkNoCoverAvailable->setChecked(false);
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
    setFolderActionStaged(false);

    m_cmbFilePattern->setCurrentIndex(m_initialFilePatternIdx);
    m_chkPrefixDiscNumber->setChecked(m_initialDiscPrefix);
    setFilesActionStaged(false);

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
        if (!numStr.isEmpty()) {
            bool isInt = false;
            const int n = numStr.toInt(&isInt);
            if (isInt) numStr = QString("%1").arg(n, 2, 10, QChar('0'));
        }
        if (auto *it = m_tableTracks->item(i, 0)) it->setText(numStr);
        if (auto *it = m_tableTracks->item(i, 1)) {
            it->setText(item.originalMetadata.title);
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
    if (m_chkNoCoverAvailable) m_chkNoCoverAvailable->setChecked(m_initialNoCoverExempt);
    if (m_chkIgnoreWarnings) m_chkIgnoreWarnings->setChecked(m_initialIgnoreWarnings);
    m_isUpdatingUi = false;

    syncTrackEditorFromCurrentRow();
    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();
}

void AudioTagDialog::sortTracksByDiscAndTrack()
{
    if (m_tracks.isEmpty() || !m_tableTracks) return;

    auto parseLeadingInt = [](const QString &raw, int fallback) -> int {
        const QString s = raw.trimmed().section(QLatin1Char('/'), 0, 0).trimmed();
        bool ok = false;
        const int v = s.toInt(&ok);
        return (ok && v > 0) ? v : fallback;
    };

    QSet<int> distinctDiscs;
    for (const auto &t : m_tracks) {
        distinctDiscs.insert(parseLeadingInt(t.metadata.discNumber, 1));
    }
    m_hasMixedDiscs = (distinctDiscs.size() >= 2);
    if (m_chkPrefixDiscNumber && m_hasMixedDiscs && !m_chkPrefixDiscNumber->isChecked()) {
        const bool prevUpd = m_isUpdatingUi;
        m_isUpdatingUi = true;
        m_chkPrefixDiscNumber->setChecked(true);
        m_isUpdatingUi = prevUpd;
    }

    const QString prevSelectedPath = (m_currentTrackIdx >= 0 && m_currentTrackIdx < m_tracks.size())
        ? m_tracks[m_currentTrackIdx].filePath : QString();

    std::stable_sort(m_tracks.begin(), m_tracks.end(), [&parseLeadingInt](const AudioTrackItem &a, const AudioTrackItem &b) {
        const int da = parseLeadingInt(a.metadata.discNumber, 1);
        const int db = parseLeadingInt(b.metadata.discNumber, 1);
        if (da != db) return da < db;
        const int ta = parseLeadingInt(a.metadata.trackNumber, 999999);
        const int tb = parseLeadingInt(b.metadata.trackNumber, 999999);
        if (ta != tb) return ta < tb;
        return QFileInfo(a.filePath).fileName().localeAwareCompare(QFileInfo(b.filePath).fileName()) < 0;
    });

    const bool prevUpd = m_isUpdatingUi;
    m_isUpdatingUi = true;
    m_tableTracks->setRowCount(0);
    int newSelectedRow = 0;
    for (int row = 0; row < m_tracks.size(); ++row) {
        const AudioMetadata &meta = m_tracks[row].metadata;
        m_tableTracks->insertRow(row);

        QString numStr = meta.trackNumber.trimmed();
        if (numStr.contains(QLatin1Char('/'))) numStr = numStr.section(QLatin1Char('/'), 0, 0).trimmed();
        if (!numStr.isEmpty()) {
            bool isInt = false;
            const int n = numStr.toInt(&isInt);
            if (isInt && n > 0) numStr = QStringLiteral("%1").arg(n, 2, 10, QLatin1Char('0'));
        }
        auto *numItem = new QTableWidgetItem(numStr);
        numItem->setTextAlignment(Qt::AlignCenter);
        m_tableTracks->setItem(row, 0, numItem);

        m_tableTracks->setItem(row, 1, new QTableWidgetItem(meta.title));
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

        if (!prevSelectedPath.isEmpty() && m_tracks[row].filePath == prevSelectedPath) {
            newSelectedRow = row;
        }
    }
    m_currentTrackIdx = newSelectedRow;
    if (m_tableTracks->rowCount() > 0) {
        m_tableTracks->selectRow(newSelectedRow);
    }
    m_isUpdatingUi = prevUpd;
}

void AudioTagDialog::onAutoNumberClicked()
{
    if (m_tracks.isEmpty() || !m_tableTracks) return;

    auto parseDisc = [](const QString &raw) -> int {
        const QString s = raw.trimmed().section(QLatin1Char('/'), 0, 0).trimmed();
        bool ok = false;
        const int v = s.toInt(&ok);
        return (ok && v > 0) ? v : 1;
    };

    const bool multiDiscMode = (m_chkPrefixDiscNumber && m_chkPrefixDiscNumber->isChecked());
    if (multiDiscMode) {
        // Group tracks cleanly by disc first, then renumber 01..N separately inside each disc
        sortTracksByDiscAndTrack();
        m_isUpdatingUi = true;
        QHash<int, int> perDiscCounter;
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            const int d = parseDisc(m_tracks[i].metadata.discNumber);
            const int nextNum = ++perDiscCounter[d];
            const QString num = QStringLiteral("%1").arg(nextNum, 2, 10, QLatin1Char('0'));
            m_tracks[i].metadata.trackNumber = num;
            if (QTableWidgetItem *item = m_tableTracks->item(i, 0)) item->setText(num);
        }
        m_isUpdatingUi = false;
    } else {
        // Single-disc sequential numbering 01..N: clear any stale mixed discNumber tags so no phantom discs remain
        m_isUpdatingUi = true;
        for (int i = 0; i < m_tableTracks->rowCount(); ++i) {
            const QString num = QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'));
            if (i < m_tracks.size()) {
                m_tracks[i].metadata.trackNumber = num;
                if (m_hasMixedDiscs) {
                    m_tracks[i].metadata.discNumber.clear();
                }
            }
            if (QTableWidgetItem *item = m_tableTracks->item(i, 0)) item->setText(num);
        }
        if (m_hasMixedDiscs) {
            m_hasMixedDiscs = false;
            if (m_txtDisc) m_txtDisc->clear();
        }
        m_isUpdatingUi = false;
    }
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
    const bool noCoverExemptChanged =
        m_chkNoCoverAvailable && (m_chkNoCoverAvailable->isChecked() != m_initialNoCoverExempt);
    const bool ignoreWarningsChanged =
        m_chkIgnoreWarnings && (m_chkIgnoreWarnings->isChecked() != m_initialIgnoreWarnings);
    return hasTagFieldChanges() ||
           hasPendingFolderRename() ||
           (pendingFileRenameCount() > 0) ||
           m_removeCover ||
           !m_newCoverPath.isEmpty() ||
           noCoverExemptChanged ||
           ignoreWarningsChanged;
}

void AudioTagDialog::checkIfModified()
{
    const bool modified = hasModifiedTags();
    if (m_btnReset) m_btnReset->setEnabled(modified);
    updateActionSummary();
    emit tagsModified(modified);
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

    const QString sidebarBg = isDark ? QStringLiteral("#14171c") : QStringLiteral("#f1f5f9");
    const QString canvasBg = isDark ? QStringLiteral("#1a1e24") : QStringLiteral("#ffffff");
    const QString hairlineCol = isDark ? QStringLiteral("rgba(255, 255, 255, 0.08)") : QStringLiteral("rgba(15, 23, 42, 0.10)");
    // Subtle alternating row shading and clear, readable selection highlight
    const QString rowBaseBg = isDark ? QStringLiteral("#1c2026") : QStringLiteral("#ffffff");
    const QString rowAltBg = isDark ? QStringLiteral("#20252c") : QStringLiteral("#f8fafc");
    const QString rowSelBg = isDark ? QStringLiteral("rgba(59, 130, 246, 0.28)") : QStringLiteral("#dbeafe");
    const QString rowSelText = isDark ? QStringLiteral("#ffffff") : QStringLiteral("#0f172a");
    const QString rowHoverBg = isDark ? QStringLiteral("rgba(255, 255, 255, 0.05)") : QStringLiteral("#f1f5f9");

    // Use named token replacement instead of multi-call .arg(%10..%18) to avoid %1 prefix collisions
    QString qss = QStringLiteral(
        "QLabel { color: @TEXT@; font-size: 13px; }"
        "QLabel#InspectorSectionTitle { color: @SUBTEXT@; font-size: 11px; font-weight: 700; letter-spacing: 0.7px; padding-bottom: 2px; }"
        "QLabel#MutedHintLabel { color: @SUBTEXT@; font-size: 11px; }"
        "QLabel#CanvasHeaderLabel { color: @TEXT@; font-size: 13px; font-weight: 700; }"
        "QFrame#FolderReportBar, QFrame#InspectorFooter { background-color: @SIDEBAR@; border: none; }"
        "QStackedWidget#InspectorSidebar { background-color: @SIDEBAR@; border: none; }"
        "QStackedWidget#InspectorCanvas { background-color: @CANVAS@; border: none; }"
        "QFrame#HairlineDivider { background-color: @HAIRLINE@; border: none; }"
        "QFrame#ScopeSwitchFrame { background-color: @INPUT_BG@; border: 1px solid @INPUT_BD@; border-radius: 10px; }"
        "QLineEdit, QComboBox { background-color: @INPUT_BG@; border: 1px solid @INPUT_BD@; border-radius: 6px; padding: 3px 8px; min-height: 20px; color: @TEXT@; font-size: 13px; }"
        "QLineEdit:focus, QComboBox:focus { border-color: @ACCENT@; }"
        "QTableWidget { background-color: @ROW_BG@; alternate-background-color: @ROW_ALT@; color: @TEXT@; border: 1px solid @HAIRLINE@; border-radius: 6px; gridline-color: @HAIRLINE@; selection-background-color: @ROW_SEL@; selection-color: @ROW_SEL_TXT@; font-size: 13px; outline: none; }"
        "QTableWidget::item:hover { background-color: @ROW_HOVER@; }"
        "QTableWidget::item:selected { background-color: @ROW_SEL@; color: @ROW_SEL_TXT@; }"
        "QHeaderView::section { background-color: @HEADER_BG@; color: @SUBTEXT@; padding: 6px 8px; border: none; border-bottom: 1px solid @HAIRLINE@; border-right: 1px solid @HAIRLINE@; font-weight: 700; font-size: 12px; }"
        "QCheckBox { color: @SUBTEXT@; font-size: 12px; spacing: 6px; }"
        "QCheckBox::indicator { width: 15px; height: 15px; background-color: @INPUT_BG@; border: 1px solid @INPUT_BD@; border-radius: 4px; }"
        "QCheckBox::indicator:checked { background-color: @ACCENT_SOLID@; border-color: @ACCENT@; }"
        "QPushButton { background-color: @BTN_BG@; color: @TEXT@; border: 1px solid @INPUT_BD@; border-radius: 6px; padding: 5px 12px; font-size: 12px; }"
        "QPushButton:hover { background-color: @BTN_HOVER@; color: @TEXT@; border-color: @ACCENT@; }"
        "QPushButton[tagToolBtn=\"true\"] { background-color: @BTN_BG@; color: @TEXT@; border: 1px solid @INPUT_BD@; padding: 5px 14px; font-size: 12px; font-weight: 600; border-radius: 6px; }"
        "QPushButton[tagToolBtn=\"true\"]:hover { background-color: @BTN_HOVER@; color: @TEXT@; border-color: @ACCENT@; }"
        "QPushButton[tagSearchBtn=\"true\"] { background-color: @BTN_BG@; color: @TEXT@; border: 1px solid @INPUT_BD@; padding: 5px 6px; font-size: 11px; font-weight: 600; border-radius: 6px; }"
        "QPushButton[tagSearchBtn=\"true\"]:hover { background-color: @BTN_HOVER@; color: @TEXT@; border-color: @ACCENT@; }"
        "QPushButton[tokenChip=\"true\"] { padding: 2px 6px; font-size: 11px; border-radius: 4px; color: @ACCENT@; }"
    );
    qss.replace(QStringLiteral("@TEXT@"), textCol);
    qss.replace(QStringLiteral("@SUBTEXT@"), subTextCol);
    qss.replace(QStringLiteral("@SIDEBAR@"), sidebarBg);
    qss.replace(QStringLiteral("@CANVAS@"), canvasBg);
    qss.replace(QStringLiteral("@HAIRLINE@"), hairlineCol);
    qss.replace(QStringLiteral("@INPUT_BG@"), inputBg);
    qss.replace(QStringLiteral("@INPUT_BD@"), inputBorder);
    qss.replace(QStringLiteral("@ACCENT@"), accent);
    qss.replace(QStringLiteral("@ACCENT_SOLID@"), accentSolid);
    qss.replace(QStringLiteral("@ROW_BG@"), rowBaseBg);
    qss.replace(QStringLiteral("@ROW_ALT@"), rowAltBg);
    qss.replace(QStringLiteral("@ROW_SEL@"), rowSelBg);
    qss.replace(QStringLiteral("@ROW_SEL_TXT@"), rowSelText);
    qss.replace(QStringLiteral("@ROW_HOVER@"), rowHoverBg);
    qss.replace(QStringLiteral("@HEADER_BG@"), headerBg);
    qss.replace(QStringLiteral("@BTN_BG@"), btnBg);
    qss.replace(QStringLiteral("@BTN_HOVER@"), btnHover);
    setStyleSheet(qss);

    const QString scopeBtnStyle = QStringLiteral(
        "QPushButton { background: transparent; color: %1; border: none; border-radius: 8px; padding: 3px 12px; font-size: 12px; font-weight: 600; }"
        "QPushButton:hover { color: %2; }"
        "QPushButton:checked { background-color: %3; color: #ffffff; }")
        .arg(subTextCol, textCol, accentSolid);
    if (m_btnScopeAlbum) m_btnScopeAlbum->setStyleSheet(scopeBtnStyle);
    if (m_btnScopeTrack) m_btnScopeTrack->setStyleSheet(scopeBtnStyle);

    if (m_lblCoverImage) {
        m_lblCoverImage->setStyleSheet(QStringLiteral(
            "background-color: %1; border: 1px solid %2; border-radius: 12px; padding: 8px; color: %3; font-size: 13px;")
            .arg(sidebarBg, hairlineCol, subTextCol));
    }
    if (m_listCovers) {
        m_listCovers->setStyleSheet(QStringLiteral(
            "QListWidget#CoverStripList { background: transparent; border: none; outline: none; }"
            "QListWidget#CoverStripList::item { background-color: %1; border: 1px solid %2; border-radius: 8px; padding: 4px; color: %3; font-size: 11px; }"
            "QListWidget#CoverStripList::item:hover { background-color: %4; border-color: %5; }"
            "QListWidget#CoverStripList::item:selected { background-color: %6; border: 2px solid %5; color: %7; font-weight: bold; }")
            .arg(tableBg, groupBorder, subTextCol, btnHover, accentSolid, selBg, selText));
    }
    // Primary action (Auto-Fix Album): BubezView accent blue — no traffic-light clash
    if (m_btnAutoFixAlbum) {
        m_btnAutoFixAlbum->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; border-radius: 6px; padding: 6px 12px; font-weight: bold; font-size: 12px; }"
            "QPushButton:hover { background-color: %2; border-color: %2; }")
            .arg(accentSolid, accentHover));
    }
    // Secondary action (Deep Search AcoustID): clean neutral style
    if (m_btnDeepSearch) {
        m_btnDeepSearch->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 12px; font-weight: 600; font-size: 12px; }"
            "QPushButton:hover { background-color: %4; border-color: %5; }")
            .arg(btnBg, textCol, inputBorder, btnHover, accent));
    }
    if (m_btnDownloadCover) {
        m_btnDownloadCover->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; border-radius: 6px; padding: 6px 12px; font-weight: bold; font-size: 12px; }"
            "QPushButton:hover { background-color: %2; border-color: %2; }")
            .arg(accentSolid, accentHover));
    }
    if (m_btnRemoveCover) {
        m_btnRemoveCover->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: transparent; color: #ef4444; border: 1px solid rgba(239, 68, 68, 0.35); border-radius: 6px; padding: 6px 12px; font-weight: 600; font-size: 12px; }"
            "QPushButton:hover { background-color: rgba(239, 68, 68, 0.14); border-color: #ef4444; }"));
    }
    if (m_btnSearchTags) {
        m_btnSearchTags->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; border-radius: 6px; padding: 5px 6px; font-weight: bold; font-size: 11px; }"
            "QPushButton:hover { background-color: %2; border-color: %2; }")
            .arg(accentSolid, accentHover));
    }
    if (m_btnSave) {
        m_btnSave->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; font-weight: bold; border: 1px solid %1; border-radius: 6px; padding: 6px 18px; font-size: 13px; }"
            "QPushButton:hover { background-color: %2; border-color: %2; }")
            .arg(accentSolid, accentHover));
    }
}

void AudioTagDialog::openWebAlbumSearch()
{
    const QString artist = effectiveAlbumArtist();
    const QString album = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
    QStringList terms;
    if (!artist.isEmpty() && artist.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) != 0) {
        terms << artist;
    }
    if (!album.isEmpty()) {
        terms << QStringLiteral("\"%1\"").arg(album);
    }
    if (terms.isEmpty() && !m_tracks.isEmpty()) {
        terms << QFileInfo(m_tracks.first().filePath).dir().dirName();
    }
    if (terms.isEmpty()) return;
    const QString query = terms.join(QLatin1Char(' '));
    const QUrl url(QStringLiteral("https://www.google.com/search?q=%1")
                       .arg(QString::fromUtf8(QUrl::toPercentEncoding(query))));
    QDesktopServices::openUrl(url);
}

void AudioTagDialog::fetchWikipediaAlbumInfo()
{
    const QString artist = effectiveAlbumArtist();
    const QString album = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
    const bool hasSpecificArtist = !artist.isEmpty()
        && artist.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) != 0;

    QString query;
    if (!album.isEmpty() && hasSpecificArtist) {
        query = QStringLiteral("\"%1\" \"%2\" album").arg(album, artist);
    } else if (!album.isEmpty()) {
        query = QStringLiteral("\"%1\" album").arg(album);
    } else if (hasSpecificArtist) {
        query = artist;
    } else if (!m_tracks.isEmpty()) {
        query = QFileInfo(m_tracks.first().filePath).dir().dirName() + QStringLiteral(" album");
    }
    if (query.isEmpty()) {
        FramelessDialog::showMessage(this, tr("Wikipedia"), tr("Enter an album or artist name first."),
                                     FramelessDialog::MessageSeverity::Info);
        return;
    }

    const QString lang = m_cmbWikiLang ? m_cmbWikiLang->currentData().toString() : QStringLiteral("en");
    const int reqGen = ++m_wikiReqGen;
    if (m_btnWikiInfo) {
        m_btnWikiInfo->setEnabled(false);
        m_btnWikiInfo->setText(tr("⏳ Searching..."));
    }

    auto restoreBtn = [](const QPointer<AudioTagDialog> &g) {
        if (g && g->m_btnWikiInfo) {
            g->m_btnWikiInfo->setEnabled(true);
            g->m_btnWikiInfo->setText(tr("📖 Wikipedia"));
        }
    };

    auto *nam = new QNetworkAccessManager(this);
    const QUrl searchUrl(QStringLiteral("https://%1.wikipedia.org/w/api.php?action=query&list=search&srsearch=%2&format=json&utf8=1&srlimit=6")
                             .arg(lang, QString::fromUtf8(QUrl::toPercentEncoding(query))));
    QNetworkRequest req(searchUrl);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("BubezView/1.0 (https://github.com/bubezview)"));
    req.setTransferTimeout(8000);

    QPointer<AudioTagDialog> guard(this);
    QNetworkReply *reply = nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, nam, reply, lang, reqGen, album, artist, restoreBtn]() {
        reply->deleteLater();
        if (!guard || guard->m_wikiReqGen != reqGen) {
            nam->deleteLater();
            return;
        }
        if (reply->error() != QNetworkReply::NoError) {
            restoreBtn(guard);
            nam->deleteLater();
            FramelessDialog::showMessage(guard.data(), tr("Wikipedia"),
                                         tr("Wikipedia lookup failed: %1").arg(reply->errorString()),
                                         FramelessDialog::MessageSeverity::Warning);
            return;
        }

        const QJsonArray results = QJsonDocument::fromJson(reply->readAll())
                                       .object().value(QStringLiteral("query")).toObject()
                                       .value(QStringLiteral("search")).toArray();
        if (results.isEmpty()) {
            restoreBtn(guard);
            nam->deleteLater();
            FramelessDialog::showMessage(guard.data(), tr("Wikipedia"),
                                         tr("No Wikipedia album article found on %1.wikipedia.org.").arg(lang),
                                         FramelessDialog::MessageSeverity::Info);
            return;
        }

        // Prefer the article about the ALBUM over the band's biography
        const QString albLow = album.toLower();
        const QString artLow = artist.toLower();
        QString bestTitle = results.first().toObject().value(QStringLiteral("title")).toString();
        int bestScore = -1000;
        for (const QJsonValue &v : results) {
            const QJsonObject ro = v.toObject();
            const QString t = ro.value(QStringLiteral("title")).toString();
            const QString sn = ro.value(QStringLiteral("snippet")).toString().toLower();
            const QString tl = t.toLower();
            int score = 0;
            if (!albLow.isEmpty() && tl.contains(albLow)) score += 40;
            if (tl.contains(QLatin1String("(album")) || tl.contains(QLatin1String(" album)"))
                || tl.contains(QLatin1String("(ep")) || tl.contains(QLatin1String("(disco"))) score += 60;
            if (sn.contains(QLatin1String("album")) || sn.contains(QLatin1String("disco"))
                || sn.contains(QLatin1String("studio album")) || sn.contains(QLatin1String("raccolta"))) score += 25;
            if (!artLow.isEmpty() && tl == artLow) score -= 50; // Penalize exact band bio when album is requested
            if (score > bestScore) {
                bestScore = score;
                bestTitle = t;
            }
        }

        // Fetch wikitext section 0 (Infobox) + REST summary
        const QUrl parseUrl(QStringLiteral("https://%1.wikipedia.org/w/api.php?action=parse&page=%2&prop=wikitext&section=0&format=json&redirects=1")
                                .arg(lang, QString::fromUtf8(QUrl::toPercentEncoding(bestTitle))));
        QNetworkRequest parseReq(parseUrl);
        parseReq.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("BubezView/1.0 (https://github.com/bubezview)"));
        parseReq.setTransferTimeout(8000);

        QNetworkReply *parseReply = nam->get(parseReq);
        connect(parseReply, &QNetworkReply::finished, guard.data(), [guard, nam, parseReply, lang, reqGen, bestTitle, restoreBtn]() {
            const QByteArray parseRaw = (parseReply->error() == QNetworkReply::NoError) ? parseReply->readAll() : QByteArray();
            parseReply->deleteLater();
            if (!guard || guard->m_wikiReqGen != reqGen) {
                nam->deleteLater();
                return;
            }

            // Extract clean Infobox album fields from wikitext
            QList<QPair<QString, QString>> infoRows;
            if (!parseRaw.isEmpty()) {
                const QString wt = QJsonDocument::fromJson(parseRaw).object()
                                       .value(QStringLiteral("parse")).toObject()
                                       .value(QStringLiteral("wikitext")).toObject()
                                       .value(QStringLiteral("*")).toString();
                auto cleanWikiVal = [](QString v) -> QString {
                    static const QRegularExpression reRef(QStringLiteral("<ref[^>]*>.*?</ref>|<ref[^/]*/>"),
                                                          QRegularExpression::DotMatchesEverythingOption);
                    v.remove(reRef);
                    static const QRegularExpression reComment(QStringLiteral("<!--.*?-->"),
                                                              QRegularExpression::DotMatchesEverythingOption);
                    v.remove(reComment);
                    // Replace [[Link|Label]] -> Label and [[Link]] -> Link
                    static const QRegularExpression rePipeLink(QStringLiteral("\\[\\[[^\\]|]+\\|([^\\]]+)\\]\\]"));
                    v.replace(rePipeLink, QStringLiteral("\\1"));
                    static const QRegularExpression reSimpleLink(QStringLiteral("\\[\\[([^\\]]+)\\]\\]"));
                    v.replace(reSimpleLink, QStringLiteral("\\1"));
                    // Flatten common templates like {{Start date|2013|09|09}} or {{Duration|m=41|s=38}} or {{Flatlist|...}}
                    static const QRegularExpression reBr(QStringLiteral("<br\\s*/?>"), QRegularExpression::CaseInsensitiveOption);
                    v.replace(reBr, QStringLiteral(", "));
                    static const QRegularExpression reHtml(QStringLiteral("<[^>]+>"));
                    v.remove(reHtml);
                    v.replace(QStringLiteral("'''"), QString());
                    v.replace(QStringLiteral("''"), QString());
                    v.remove(QLatin1Char('{'));
                    v.remove(QLatin1Char('}'));
                    v.replace(QLatin1Char('|'), QStringLiteral(" · "));
                    v.replace(QRegularExpression(QStringLiteral("\\s*\\*\\s*")), QStringLiteral(", "));
                    v = v.simplified();
                    while (v.startsWith(QLatin1Char(',')) || v.startsWith(QStringLiteral("·"))) v = v.mid(1).trimmed();
                    return v;
                };

                struct FieldDef { QString label; QStringList keys; };
                const QList<FieldDef> defs = {
                    { tr("Artist"),      { QStringLiteral("artista"), QStringLiteral("artist") } },
                    { tr("Type"),        { QStringLiteral("tipo album"), QStringLiteral("type") } },
                    { tr("Released"),    { QStringLiteral("pubblicazione"), QStringLiteral("released"), QStringLiteral("anno") } },
                    { tr("Genre"),       { QStringLiteral("genere"), QStringLiteral("genre") } },
                    { tr("Length"),      { QStringLiteral("durata"), QStringLiteral("length") } },
                    { tr("Label"),       { QStringLiteral("etichetta"), QStringLiteral("label") } },
                    { tr("Producer"),    { QStringLiteral("produttore"), QStringLiteral("producer") } },
                    { tr("Tracks"),      { QStringLiteral("tracce"), QStringLiteral("numero di tracce") } }
                };

                QMap<QString, QString> kv;
                const QStringList lines = wt.split(QLatin1Char('\n'));
                for (const QString &line : lines) {
                    const QString trLine = line.trimmed();
                    if (!trLine.startsWith(QLatin1Char('|'))) continue;
                    const int eq = trLine.indexOf(QLatin1Char('='));
                    if (eq <= 1) continue;
                    const QString k = trLine.mid(1, eq - 1).trimmed().toLower();
                    const QString v = cleanWikiVal(trLine.mid(eq + 1));
                    if (!k.isEmpty() && !v.isEmpty() && !kv.contains(k)) {
                        kv.insert(k, v);
                    }
                }
                for (const FieldDef &d : defs) {
                    for (const QString &k : d.keys) {
                        if (kv.contains(k)) {
                            infoRows.append({ d.label, kv.value(k) });
                            break;
                        }
                    }
                }
            }

            const QUrl summaryUrl(QStringLiteral("https://%1.wikipedia.org/api/rest_v1/page/summary/%2")
                                      .arg(lang, QString::fromUtf8(QUrl::toPercentEncoding(bestTitle))));
            QNetworkRequest sumReq(summaryUrl);
            sumReq.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("BubezView/1.0 (https://github.com/bubezview)"));
            sumReq.setTransferTimeout(8000);

            QNetworkReply *sumReply = nam->get(sumReq);
            connect(sumReply, &QNetworkReply::finished, guard.data(), [guard, nam, sumReply, reqGen, bestTitle, infoRows, restoreBtn]() {
                sumReply->deleteLater();
                nam->deleteLater();
                restoreBtn(guard);
                if (!guard || guard->m_wikiReqGen != reqGen) return;

                const QJsonObject obj = (sumReply->error() == QNetworkReply::NoError)
                    ? QJsonDocument::fromJson(sumReply->readAll()).object()
                    : QJsonObject();
                const QString title = obj.value(QStringLiteral("title")).toString(bestTitle);
                const QString extract = obj.value(QStringLiteral("extract")).toString();
                const QString pageUrl = obj.value(QStringLiteral("content_urls")).toObject()
                                            .value(QStringLiteral("desktop")).toObject()
                                            .value(QStringLiteral("page")).toString();

                FramelessDialog wikiDlg(guard.data());
                wikiDlg.setDialogTitle(tr("Wikipedia — %1").arg(title));
                wikiDlg.setMinimumSize(560, 400);
                wikiDlg.resize(620, 480);

                const bool isDark = ThemeManager::isDarkTheme();
                const QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
                const QString subCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
                const QString cardBg = isDark ? QStringLiteral("#23272e") : QStringLiteral("#f8fafc");
                const QString borderCol = isDark ? QStringLiteral("#353b44") : QStringLiteral("#cbd5e1");
                const QString accentSolid = QStringLiteral("#0284c7");

                QVBoxLayout *lay = wikiDlg.contentLayout();
                lay->setContentsMargins(18, 12, 18, 16);
                lay->setSpacing(12);

                auto *lblTitle = new QLabel(title, &wikiDlg);
                lblTitle->setWordWrap(true);
                lblTitle->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: 700; color: %1;").arg(textCol));
                lay->addWidget(lblTitle);

                auto *scroll = new QScrollArea(&wikiDlg);
                scroll->setWidgetResizable(true);
                scroll->setFrameShape(QFrame::NoFrame);
                auto *content = new QWidget(scroll);
                auto *cLay = new QVBoxLayout(content);
                cLay->setContentsMargins(0, 0, 6, 0);
                cLay->setSpacing(10);

                if (!infoRows.isEmpty()) {
                    auto *box = new QFrame(content);
                    box->setStyleSheet(QStringLiteral(
                        "QFrame { background-color: %1; border: 1px solid %2; border-radius: 8px; }")
                        .arg(cardBg, borderCol));
                    auto *grid = new QGridLayout(box);
                    grid->setContentsMargins(12, 10, 12, 10);
                    grid->setHorizontalSpacing(14);
                    grid->setVerticalSpacing(6);
                    for (int r = 0; r < infoRows.size(); ++r) {
                        auto *lk = new QLabel(infoRows[r].first + QLatin1Char(':'), box);
                        lk->setStyleSheet(QStringLiteral("color: %1; font-weight: 700; border: none; background: transparent;").arg(subCol));
                        auto *lv = new QLabel(infoRows[r].second, box);
                        lv->setWordWrap(true);
                        lv->setTextInteractionFlags(Qt::TextSelectableByMouse);
                        lv->setStyleSheet(QStringLiteral("color: %1; border: none; background: transparent;").arg(textCol));
                        grid->addWidget(lk, r, 0, Qt::AlignTop);
                        grid->addWidget(lv, r, 1);
                    }
                    grid->setColumnStretch(1, 1);
                    cLay->addWidget(box);
                }

                auto *lblExtract = new QLabel(extract.isEmpty() ? tr("No summary available.") : extract, content);
                lblExtract->setWordWrap(true);
                lblExtract->setTextInteractionFlags(Qt::TextSelectableByMouse);
                lblExtract->setStyleSheet(QStringLiteral("color: %1; font-size: 13px; line-height: 1.45;").arg(textCol));
                cLay->addWidget(lblExtract);
                cLay->addStretch();

                scroll->setWidget(content);
                lay->addWidget(scroll, 1);

                auto *btnRow = new QHBoxLayout();
                if (!pageUrl.isEmpty()) {
                    auto *btnOpen = new QPushButton(tr("🌐 Open on Wikipedia"), &wikiDlg);
                    btnOpen->setCursor(Qt::PointingHandCursor);
                    btnOpen->setStyleSheet(QStringLiteral(
                        "QPushButton { background-color: %1; color: #ffffff; border: none; border-radius: 6px; padding: 6px 14px; font-weight: 700; }"
                        "QPushButton:hover { background-color: #0369a1; }").arg(accentSolid));
                    connect(btnOpen, &QPushButton::clicked, &wikiDlg, [pageUrl]() {
                        QDesktopServices::openUrl(QUrl(pageUrl));
                    });
                    btnRow->addWidget(btnOpen);
                }
                btnRow->addStretch();
                auto *btnClose = new QPushButton(tr("Close"), &wikiDlg);
                btnClose->setCursor(Qt::PointingHandCursor);
                connect(btnClose, &QPushButton::clicked, &wikiDlg, &QDialog::accept);
                btnRow->addWidget(btnClose);
                lay->addLayout(btnRow);

                wikiDlg.exec();
            });
        });
    });
}
