#include "media_viewer.h"
#include "stereo_oscilloscope_widget.h"
#include "audio_trim_dialog.h"
#include "audio_tag_dialog.h"
#include "core/audio/audio_processor.h"
#include "theme_manager.h"
#include "vector_icons.h"
#include <QStackedWidget>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QFileInfo>
#include <QTime>
#include <QStyle>
#include <QFileDialog>
#include <QMessageBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QGroupBox>
#include <QScrollArea>
#include <QLineEdit>
#include <QGraphicsDropShadowEffect>
#include <QRandomGenerator>
#include <QSettings>
#include <QProcess>
#include <QDir>
#include <QRegularExpression>
#include <QMouseEvent>
#include <QDebug>
#include <QCollator>
#include <QPainter>
#include <QPainterPath>
#include <QLinearGradient>
#include <QRadialGradient>
#include <QApplication>
#include <QPointer>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <clocale>

namespace {

/**
 * @brief Dynamic stacked widget whose minimum size hint only reflects the active page,
 * preventing inactive edit/studio dialog pages from artificially blowing up the minimum
 * reading window width.
 */
class DynamicStackedWidget : public QStackedWidget {
public:
    using QStackedWidget::QStackedWidget;

    QSize sizeHint() const override {
        if (QWidget *w = currentWidget()) {
            return w->sizeHint();
        }
        return QStackedWidget::sizeHint();
    }

    QSize minimumSizeHint() const override {
        if (QWidget *w = currentWidget()) {
            return w->minimumSizeHint();
        }
        return QStackedWidget::minimumSizeHint();
    }
};

} // namespace

MediaViewer::MediaViewer(QWidget *parent)
    : QWidget(parent)
    , m_mpv(nullptr)
    , m_audioCoverWidget(nullptr)
    , m_vinylSleeveWidget(nullptr)
    , m_audioCoverImageLabel(nullptr)
    , m_metaCard(nullptr)
    , m_audioTitleLabel(nullptr)
    , m_audioArtistLabel(nullptr)
    , m_audioAlbumLabel(nullptr)
    , m_audioYearLabel(nullptr)
    , m_audioQualityBadge(nullptr)
    , m_audioSpecsLabel(nullptr)
    , m_audioFileDetailsLabel(nullptr)
    , m_audioOscilloscope(nullptr)
    , m_controlsWidget(nullptr)
    , m_waveformContainer(nullptr)
    , m_waveformScrubber(nullptr)
    , m_waveTimeLeftLabel(nullptr)
    , m_waveTimeRightLabel(nullptr)
    , m_bottomTitleLabel(nullptr)
    , m_bottomFileLabel(nullptr)
    , m_btnShuffle(nullptr)
    , m_btnPrev(nullptr)
    , m_btnPlayPause(nullptr)
    , m_btnNext(nullptr)
    , m_btnLoop(nullptr)
    , m_btnAutoAdvance(nullptr)
    , m_volumePercentLabel(nullptr)
    , m_btnVolume(nullptr)
    , m_sliderVolume(nullptr)
    , m_btnSpeed(nullptr)
    , m_btnTrim(nullptr)
    , m_btnTags(nullptr)
    , m_btnEqualizer(nullptr)
    , m_currentFilePath()
    , m_siblingFiles()
    , m_audioSiblingFiles()
    , m_playbackRate(1.0)
    , m_durationMs(0)
    , m_positionMs(0)
    , m_lastSliderPos(-1)
    , m_lastReportedSec(-1)
    , m_isAudioOnly(true)
    , m_isLooping(false)
    , m_isAutoAdvance(true)
    , m_isShuffle(false)
    , m_isPlaying(false)
    , m_isUserSeeking(false)
    , m_pendingSeekMs(-1)
    , m_seekThrottleTimer(nullptr)
{
    // libmpv requires LC_NUMERIC to be "C"
    std::setlocale(LC_NUMERIC, "C");

    // Seek throttle timer to avoid flooding mpv while user drags waveform
    m_seekThrottleTimer = new QTimer(this);
    m_seekThrottleTimer->setSingleShot(true);
    connect(m_seekThrottleTimer, &QTimer::timeout, this, [this]() {
        if (m_pendingSeekMs >= 0) {
            executeSeek(m_pendingSeekMs, false);
        }
    });

    QSettings settings("Bubez", "BubezView");
    m_isAutoAdvance = settings.value("audio/auto_advance", true).toBool();

    // 1. Initialize audio-only libmpv core engine (no OpenGL / video output)
    m_mpv = mpv_create();
    if (m_mpv) {
        mpv_set_option_string(m_mpv, "terminal", "yes");
        mpv_set_option_string(m_mpv, "msg-level", "ao=v,audio=v");
        mpv_set_option_string(m_mpv, "vid", "no");
        mpv_set_option_string(m_mpv, "vo", "null");
        mpv_set_option_string(m_mpv, "audio-pitch-correction", "yes");
        // Studio-grade audiophile resampling via libsoxr (28-bit linear phase, zero aliasing)
        mpv_set_option_string(m_mpv, "audio-swresample-o", "resampler=soxr,precision=28");
        mpv_set_option_string(m_mpv, "audio-resample-filter-size", "32");
        mpv_set_option_string(m_mpv, "audio-resample-linear", "yes");
        // Prevent mpv from squashing stereo dynamic range
        mpv_set_option_string(m_mpv, "audio-normalize-downmix", "no");
        mpv_set_option_string(m_mpv, "audio-fallback-to-null", "no");
        mpv_set_option_string(m_mpv, "ao", "pulse,pipewire,alsa,jack,null");
        mpv_set_option_string(m_mpv, "audio-exclusive", "no");
        mpv_set_option_string(m_mpv, "audio-device", "auto");

        mpv_set_option_string(m_mpv, "keep-open", "yes");
        mpv_set_option_string(m_mpv, "idle", "yes");

        // Observe playback and metadata properties
        mpv_observe_property(m_mpv, 0, "time-pos", MPV_FORMAT_DOUBLE);
        mpv_observe_property(m_mpv, 0, "duration", MPV_FORMAT_DOUBLE);
        mpv_observe_property(m_mpv, 0, "pause", MPV_FORMAT_FLAG);
        mpv_observe_property(m_mpv, 0, "eof-reached", MPV_FORMAT_FLAG);
        mpv_observe_property(m_mpv, 0, "media-title", MPV_FORMAT_STRING);
        mpv_observe_property(m_mpv, 0, "metadata", MPV_FORMAT_NODE);

        // Async event notification callback
        mpv_set_wakeup_callback(m_mpv, [](void *ctx) {
            QMetaObject::invokeMethod(static_cast<MediaViewer *>(ctx), "processMpvEvents", Qt::QueuedConnection);
        }, this);

        mpv_initialize(m_mpv);
    }

    setupUi();
    applyVolume(100);
}

MediaViewer::~MediaViewer()
{
    if (m_mpv) {
        mpv_set_wakeup_callback(m_mpv, nullptr, nullptr);
    }
    QCoreApplication::removePostedEvents(this);

    if (m_audioTransitionAnim) {
        m_audioTransitionAnim->stop();
    }
    if (m_seekThrottleTimer) {
        m_seekThrottleTimer->stop();
    }
    if (m_audioOscilloscope) {
        m_audioOscilloscope->reset();
    }
    if (m_embeddedTrimDialog) {
        m_embeddedTrimDialog->stopStudioPreview();
    }
    stop();
    if (m_mpv) {
        mpv_terminate_destroy(m_mpv);
        m_mpv = nullptr;
    }
}

void MediaViewer::setupUi()
{
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    // 1. Audio Stacked Workspace (Page 0: Vinyl Player, Page 1: Audio Studio)
    m_audioStackedWidget = new DynamicStackedWidget(this);

    // Page 0: Vinyl Player & Visualizer (Vinyl Record Sleeve + Studio Typography)
    m_audioCoverWidget = new QWidget(m_audioStackedWidget);
    QVBoxLayout *audioRootLayout = new QVBoxLayout(m_audioCoverWidget);
    audioRootLayout->setContentsMargins(16, 8, 16, 4);
    audioRootLayout->setSpacing(6);

    // Top Row: Vinyl Record Sleeve (Left) + Borderless Studio Metadata (Right)
    m_audioTopLayout = new QBoxLayout(QBoxLayout::LeftToRight);
    m_audioTopLayout->setContentsMargins(0, 0, 0, 0);
    m_audioTopLayout->setSpacing(14);

    // 1. Analog Vinyl Sleeve + Peeking Grooved Record
    m_vinylSleeveWidget = new VinylSleeveWidget(m_audioCoverWidget);
    m_audioTopLayout->addWidget(m_vinylSleeveWidget, 0, Qt::AlignVCenter);

    // Keep legacy label pointer hidden for API compatibility
    m_audioCoverImageLabel = new QLabel(m_audioCoverWidget);
    m_audioCoverImageLabel->setVisible(false);

    // 2. Clean Borderless Metadata Column on the Right
    m_metaCard = new QFrame(m_audioCoverWidget);
    m_metaCard->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_metaCard->setMinimumWidth(0);
    m_metaCard->setStyleSheet("QFrame { background: transparent; border: none; }");
    m_metaLayout = new QVBoxLayout(m_metaCard);
    m_metaLayout->setContentsMargins(4, 8, 4, 8);
    m_metaLayout->setSpacing(6);
    m_metaLayout->setAlignment(Qt::AlignVCenter);

    // Top Studio Master / Quality Pill Chip
    m_audioQualityBadge = new QLabel(m_metaCard);
    m_audioQualityBadge->setAlignment(Qt::AlignCenter);
    m_audioQualityBadge->setVisible(false);
    m_badgeLayout = new QHBoxLayout();
    m_badgeLayout->setContentsMargins(0, 0, 0, 6);
    m_badgeLayout->setAlignment(Qt::AlignLeft);
    m_badgeLayout->addWidget(m_audioQualityBadge, 0, Qt::AlignLeft);
    m_metaLayout->addLayout(m_badgeLayout);

    // Track Title (21px bold white)
    m_audioTitleLabel = new QLabel(m_metaCard);
    m_audioTitleLabel->setStyleSheet("font-size: 21px; font-weight: bold; color: #ffffff; border: none; background: transparent; padding: 0px;");
    m_audioTitleLabel->setWordWrap(true);
    m_audioTitleLabel->setMaximumHeight(58);
    m_audioTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_audioTitleLabel->setMinimumWidth(0);
    m_metaLayout->addWidget(m_audioTitleLabel);

    // Artist (14px demibold cyan)
    m_audioArtistLabel = new QLabel(m_metaCard);
    m_audioArtistLabel->setStyleSheet("font-size: 14px; font-weight: 600; color: #38bdf8; border: none; background: transparent; padding: 0px;");
    m_audioArtistLabel->setWordWrap(false);
    m_audioArtistLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_audioArtistLabel->setMinimumWidth(0);
    m_metaLayout->addWidget(m_audioArtistLabel);

    // Album (11.5px light slate)
    m_audioAlbumLabel = new QLabel(m_metaCard);
    m_audioAlbumLabel->setStyleSheet("font-size: 11px; font-weight: normal; color: #cbd5e1; border: none; background: transparent; padding: 0px;");
    m_audioAlbumLabel->setWordWrap(false);
    m_audioAlbumLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_audioAlbumLabel->setMinimumWidth(0);
    m_metaLayout->addWidget(m_audioAlbumLabel);

    // Combined Year • Codec/Bitrate • File Size summary line
    m_audioSpecsLabel = new QLabel(m_metaCard);
    m_audioSpecsLabel->setStyleSheet("font-size: 10px; font-weight: normal; color: #64748b; border: none; background: transparent; padding-top: 2px;");
    m_audioSpecsLabel->setWordWrap(false);
    m_audioSpecsLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_audioSpecsLabel->setMinimumWidth(0);
    m_metaLayout->addWidget(m_audioSpecsLabel);

    // Tag Inspector Badge Chips (Genre, Track #, Year, Audio Specs, Comment)
    m_tagsBadgeContainer = new QWidget(m_metaCard);
    m_tagsBadgeContainer->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_tagsBadgeContainer->setMinimumWidth(0);
    m_tagsBadgeLayout = new QVBoxLayout(m_tagsBadgeContainer);
    m_tagsBadgeLayout->setContentsMargins(0, 4, 0, 0);
    m_tagsBadgeLayout->setSpacing(5);

    m_tagsBadgeRow1Layout = new QHBoxLayout();
    m_tagsBadgeRow1Layout->setContentsMargins(0, 0, 0, 0);
    m_tagsBadgeRow1Layout->setSpacing(6);
    m_tagsBadgeRow1Layout->setAlignment(Qt::AlignLeft);

    m_tagsBadgeRow2Layout = new QHBoxLayout();
    m_tagsBadgeRow2Layout->setContentsMargins(0, 0, 0, 0);
    m_tagsBadgeRow2Layout->setSpacing(6);
    m_tagsBadgeRow2Layout->setAlignment(Qt::AlignLeft);

    auto createTagBadge = [this]() -> QLabel* {
        auto *lbl = new QLabel(m_tagsBadgeContainer);
        lbl->setVisible(false);
        lbl->setMinimumWidth(0);
        return lbl;
    };

    m_badgeTitle = createTagBadge();
    m_badgeArtist = createTagBadge();
    m_badgeAlbumArtist = createTagBadge();
    m_badgeDate = createTagBadge();
    m_badgeGenre = createTagBadge();
    m_badgeTrack = createTagBadge();

    m_badgeTech = new QLabel(m_tagsBadgeContainer);
    m_badgeTech->setStyleSheet("QLabel {"
                               "  background-color: rgba(56, 189, 248, 0.12);"
                               "  border: 1px solid rgba(56, 189, 248, 0.25);"
                               "  border-radius: 9px;"
                               "  padding: 2px 8px;"
                               "  font-size: 11px;"
                               "  color: #38bdf8;"
                               "  font-weight: 600;"
                               "}");
    m_badgeTech->setVisible(false);
    m_badgeTech->setMinimumWidth(0);

    m_tagsBadgeRow1Layout->addWidget(m_badgeTitle);
    m_tagsBadgeRow1Layout->addWidget(m_badgeArtist);
    m_tagsBadgeRow1Layout->addWidget(m_badgeAlbumArtist);

    m_tagsBadgeRow2Layout->addWidget(m_badgeDate);
    m_tagsBadgeRow2Layout->addWidget(m_badgeGenre);
    m_tagsBadgeRow2Layout->addWidget(m_badgeTrack);
    m_tagsBadgeRow2Layout->addWidget(m_badgeTech);

    m_tagsBadgeLayout->addLayout(m_tagsBadgeRow1Layout);
    m_tagsBadgeLayout->addLayout(m_tagsBadgeRow2Layout);

    m_metaLayout->addWidget(m_tagsBadgeContainer);

    // Auxiliary labels preserved for internal state
    m_audioYearLabel = new QLabel(m_metaCard);
    m_audioYearLabel->setVisible(false);
    m_audioFileDetailsLabel = new QLabel(m_metaCard);
    m_audioFileDetailsLabel->setVisible(false);

    m_audioTopLayout->addWidget(m_metaCard, 1, Qt::AlignVCenter);

    audioRootLayout->addLayout(m_audioTopLayout, 1);

    // Bottom: Dual Stereo Waveform & Full-Width Oscilloscope (115px - visible in Edit Mode)
    m_audioOscilloscope = new StereoOscilloscopeWidget(m_audioCoverWidget);
    m_audioOscilloscope->setVisible(false);
    connect(m_audioOscilloscope, &StereoOscilloscopeWidget::seekRequested, this, &MediaViewer::requestSeek);
    audioRootLayout->addWidget(m_audioOscilloscope, 0);

    // Page 0: Vinyl Player & Visualizer
    m_audioStackedWidget->addWidget(m_audioCoverWidget);

    auto wrapScrollable = [](QWidget *page) -> QWidget * {
        auto *scroll = new QScrollArea();
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        scroll->setStyleSheet("QScrollArea { background: transparent; border: none; }");
        scroll->viewport()->setAutoFillBackground(false);
        scroll->setWidget(page);
        page->setAutoFillBackground(false);
        return scroll;
    };

    // Page 1: Full Embedded Audio Studio (Tabs 0..4 -> Workspaces 1..4: Trim, Filters, Pitch & Ch., Equalizer, and Workspace 6: Summary)
    m_embeddedTrimDialog = new AudioTrimDialog(QString(), this, true);
    connect(m_embeddedTrimDialog, &AudioTrimDialog::openTagEditorRequested, this, [this]() {
        openAudioTagDialog();
    });
    connect(m_embeddedTrimDialog, &AudioTrimDialog::studioModificationsChanged, this, [this](bool hasTrim, bool hasFilters, bool hasDsp, bool hasEq) {
        emit audioWorkspaceModified(1, hasTrim);
        emit audioWorkspaceModified(2, hasFilters);
        emit audioWorkspaceModified(3, hasDsp);
        emit audioWorkspaceModified(4, hasEq);
        if (m_audioWorkspaceModifiedCallback) {
            m_audioWorkspaceModifiedCallback(1, hasTrim);
            m_audioWorkspaceModifiedCallback(2, hasFilters);
            m_audioWorkspaceModifiedCallback(3, hasDsp);
            m_audioWorkspaceModifiedCallback(4, hasEq);
        }
    });
    m_audioStackedWidget->addWidget(wrapScrollable(m_embeddedTrimDialog));

    mainLayout->addWidget(m_audioStackedWidget, 1);

    m_workspaceOverlay = new QLabel(this);
    m_workspaceOverlay->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_workspaceOverlay->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_workspaceOverlay->setMinimumSize(0, 0);
    m_workspaceOverlay->hide();

    // 3. Bottom Timeline & Transport Controls Bar
    m_controlsWidget = new QWidget(this);
    m_controlsWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_controlsWidget->setMinimumWidth(0);
    QVBoxLayout *ctrlRootLayout = new QVBoxLayout(m_controlsWidget);
    ctrlRootLayout->setContentsMargins(12, 2, 12, 6);
    ctrlRootLayout->setSpacing(8);

    // 3A. Smooth Spline Waveform Timeline Container (for Audio Mode - Proposta 4)
    m_waveformContainer = new QFrame(m_controlsWidget);
    m_waveformContainer->setObjectName("WaveformContainer");
    m_waveformContainer->setFixedHeight(64);
    QHBoxLayout *waveLayout = new QHBoxLayout(m_waveformContainer);
    waveLayout->setContentsMargins(14, 8, 14, 8);
    waveLayout->setSpacing(12);

    m_waveTimeLeftLabel = new QLabel("00:00", m_waveformContainer);
    m_waveTimeLeftLabel->setFixedWidth(48);
    m_waveTimeLeftLabel->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    m_waveTimeLeftLabel->setStyleSheet("font-size: 10px; font-weight: bold; font-family: monospace; color: #38bdf8; border: none; background: transparent;");

    m_waveformScrubber = new SmoothWaveformScrubber(m_waveformContainer);
    connect(m_waveformScrubber, &SmoothWaveformScrubber::seekRequested, this, &MediaViewer::requestSeek);

    m_waveTimeRightLabel = new QLabel("-00:00", m_waveformContainer);
    m_waveTimeRightLabel->setFixedWidth(52);
    m_waveTimeRightLabel->setAlignment(Qt::AlignVCenter | Qt::AlignRight);
    m_waveTimeRightLabel->setStyleSheet("font-size: 10px; font-weight: bold; font-family: monospace; color: #64748b; border: none; background: transparent;");

    waveLayout->addWidget(m_waveTimeLeftLabel);
    waveLayout->addWidget(m_waveformScrubber, 1);
    waveLayout->addWidget(m_waveTimeRightLabel);
    ctrlRootLayout->addWidget(m_waveformContainer);

    // Bottom row of controls: 3 distinct zones
    QHBoxLayout *bottomRow = new QHBoxLayout();
    bottomRow->setSpacing(10);

    // Zone 1 (Left): Playback speed pill + Hi-Fi track indicator
    QWidget *leftTrackWidget = new QWidget(m_controlsWidget);
    leftTrackWidget->setStyleSheet("background: transparent; border: none;");
    leftTrackWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    leftTrackWidget->setMinimumWidth(0);
    QHBoxLayout *leftTrackLayout = new QHBoxLayout(leftTrackWidget);
    leftTrackLayout->setContentsMargins(0, 0, 0, 0);
    leftTrackLayout->setSpacing(4);

    m_btnSpeed = new QPushButton("1.0x", leftTrackWidget);
    m_btnSpeed->setToolTip(tr("Playback speed"));
    m_btnSpeed->setCursor(Qt::PointingHandCursor);
    connect(m_btnSpeed, &QPushButton::clicked, this, &MediaViewer::showSpeedMenu);

    m_bottomTitleLabel = new QLabel(leftTrackWidget);
    m_bottomTitleLabel->setStyleSheet("font-size: 12px; font-weight: bold; color: #f8fafc; border: none; background: transparent;");
    m_bottomTitleLabel->setVisible(false);
    m_bottomTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_bottomTitleLabel->setMinimumWidth(0);

    m_bottomFileLabel = new QLabel(leftTrackWidget);
    m_bottomFileLabel->setStyleSheet("font-size: 10px; font-weight: 600; color: #94a3b8; border: none; background: transparent;");
    m_bottomFileLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_bottomFileLabel->setMinimumWidth(0);

    leftTrackLayout->addWidget(m_btnSpeed);
    leftTrackLayout->addWidget(m_bottomTitleLabel);
    leftTrackLayout->addWidget(m_bottomFileLabel);
    bottomRow->addWidget(leftTrackWidget, 0, Qt::AlignVCenter);

    bottomRow->addStretch(1);

    // Zone 2 (Center): Playback controls cluster with large circular Play/Pause button
    QHBoxLayout *centerCluster = new QHBoxLayout();
    centerCluster->setSpacing(4);
    centerCluster->setAlignment(Qt::AlignCenter);

    m_btnShuffle = new QPushButton(m_controlsWidget);
    m_btnShuffle->setFixedSize(30, 30);
    m_btnShuffle->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Shuffle, QColor("#94a3b8"), 16));
    m_btnShuffle->setToolTip(tr("Shuffle"));
    m_btnShuffle->setCursor(Qt::PointingHandCursor);
    connect(m_btnShuffle, &QPushButton::clicked, this, &MediaViewer::toggleShuffle);

    m_btnPrev = new QPushButton(m_controlsWidget);
    m_btnPrev->setFixedSize(32, 32);
    m_btnPrev->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Previous, QColor("#cbd5e1"), 18));
    m_btnPrev->setToolTip(tr("Previous track"));
    m_btnPrev->setCursor(Qt::PointingHandCursor);
    connect(m_btnPrev, &QPushButton::clicked, this, &MediaViewer::playPreviousTrack);

    m_btnPlayPause = new QPushButton(m_controlsWidget);
    m_btnPlayPause->setFixedSize(42, 42);
    m_btnPlayPause->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Play, QColor("#ffffff"), 20));
    m_btnPlayPause->setToolTip(tr("Play / Pause"));
    m_btnPlayPause->setCursor(Qt::PointingHandCursor);
    connect(m_btnPlayPause, &QPushButton::clicked, this, &MediaViewer::togglePlayPause);

    m_btnNext = new QPushButton(m_controlsWidget);
    m_btnNext->setFixedSize(32, 32);
    m_btnNext->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Next, QColor("#cbd5e1"), 18));
    m_btnNext->setToolTip(tr("Next track"));
    m_btnNext->setCursor(Qt::PointingHandCursor);
    connect(m_btnNext, &QPushButton::clicked, this, &MediaViewer::playNextTrack);

    m_btnLoop = new QPushButton(m_controlsWidget);
    m_btnLoop->setFixedSize(30, 30);
    m_btnLoop->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Repeat, QColor("#94a3b8"), 16));
    m_btnLoop->setToolTip(tr("Loop playback"));
    m_btnLoop->setCursor(Qt::PointingHandCursor);
    connect(m_btnLoop, &QPushButton::clicked, this, &MediaViewer::toggleLoop);

    m_btnAutoAdvance = new QPushButton(m_controlsWidget);
    m_btnAutoAdvance->setFixedSize(30, 30);
    m_btnAutoAdvance->setCursor(Qt::PointingHandCursor);
    connect(m_btnAutoAdvance, &QPushButton::clicked, this, &MediaViewer::toggleAutoAdvance);
    updateAutoAdvanceUi();

    m_btnTracklist = new QPushButton(m_controlsWidget);
    m_btnTracklist->setFixedSize(30, 30);
    m_btnTracklist->setCursor(Qt::PointingHandCursor);
    m_btnTracklist->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Playlist, QColor("#94a3b8"), 16));
    m_btnTracklist->setToolTip(tr("Show folder audio tracklist drawer"));
    connect(m_btnTracklist, &QPushButton::clicked, this, &MediaViewer::toggleTracklistDrawer);

    centerCluster->addWidget(m_btnShuffle);
    centerCluster->addWidget(m_btnPrev);
    centerCluster->addWidget(m_btnPlayPause);
    centerCluster->addWidget(m_btnNext);
    centerCluster->addWidget(m_btnLoop);
    centerCluster->addWidget(m_btnAutoAdvance);
    centerCluster->addWidget(m_btnTracklist);
    bottomRow->addLayout(centerCluster);

    bottomRow->addStretch(1);

    // Zone 3 (Right): Volume & Swiss-knife tools (visible in Edit Mode)
    QHBoxLayout *rightCluster = new QHBoxLayout();
    rightCluster->setSpacing(5);
    rightCluster->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    m_volumePercentLabel = new QLabel("100%", m_controlsWidget);
    m_volumePercentLabel->setStyleSheet("font-size: 11px; color: #94a3b8; font-family: monospace; border: none; background: transparent;");
    m_volumePercentLabel->setVisible(false);

    m_btnVolume = new QPushButton(m_controlsWidget);
    m_btnVolume->setFixedSize(30, 30);
    m_btnVolume->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Volume, QColor("#cbd5e1"), 18));
    m_btnVolume->setToolTip(tr("Volume / Mute"));
    m_btnVolume->setCursor(Qt::PointingHandCursor);
    connect(m_btnVolume, &QPushButton::clicked, this, [this]() {
        if (!m_sliderVolume) return;
        m_sliderVolume->setValue(m_sliderVolume->value() > 0 ? 0 : 100);
    });

    m_sliderVolume = new QSlider(Qt::Horizontal, m_controlsWidget);
    m_sliderVolume->setRange(0, 100);
    m_sliderVolume->setValue(100);
    m_sliderVolume->setMinimumWidth(40);
    m_sliderVolume->setMaximumWidth(82);
    m_sliderVolume->setToolTip(tr("Volume"));
    connect(m_sliderVolume, &QSlider::valueChanged, this, &MediaViewer::applyVolume);

    m_btnTags = new QPushButton(m_controlsWidget);
    m_btnTags->setFixedSize(30, 30);
    m_btnTags->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Tag, QColor("#cbd5e1"), 18));
    m_btnTags->setToolTip(tr("Edit audio tags & cover art"));
    m_btnTags->setVisible(false);
    connect(m_btnTags, &QPushButton::clicked, this, &MediaViewer::openAudioTagDialog);

    m_btnTrim = new QPushButton(m_controlsWidget);
    m_btnTrim->setFixedSize(30, 30);
    m_btnTrim->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Scissors, QColor("#cbd5e1"), 18));
    m_btnTrim->setToolTip(tr("Trim audio clip"));
    m_btnTrim->setVisible(false);
    connect(m_btnTrim, &QPushButton::clicked, this, &MediaViewer::openAudioTrimDialog);

    m_btnEqualizer = new QPushButton(m_controlsWidget);
    m_btnEqualizer->setFixedSize(30, 30);
    m_btnEqualizer->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Equalizer, QColor("#cbd5e1"), 18));
    m_btnEqualizer->setToolTip(tr("Audio Equalizer & DSP Effects"));
    m_btnEqualizer->setCursor(Qt::PointingHandCursor);
    m_btnEqualizer->setVisible(false);
    connect(m_btnEqualizer, &QPushButton::clicked, this, &MediaViewer::toggleEqualizerDialog);

    rightCluster->addWidget(m_volumePercentLabel);
    rightCluster->addWidget(m_btnVolume);
    rightCluster->addWidget(m_sliderVolume);
    rightCluster->addWidget(m_btnEqualizer);
    rightCluster->addWidget(m_btnTags);
    rightCluster->addWidget(m_btnTrim);
    bottomRow->addLayout(rightCluster);

    ctrlRootLayout->addLayout(bottomRow);

    // Tracklist Drawer (Collapsible bottom drawer)
    m_tracklistDrawer = new QFrame(m_controlsWidget);
    m_tracklistDrawer->setObjectName("TracklistDrawer");
    m_tracklistDrawer->setFixedHeight(170);
    m_tracklistDrawer->setStyleSheet(
        "QFrame#TracklistDrawer {"
        "  background-color: rgba(17, 24, 39, 0.95);"
        "  border: 1px solid rgba(255, 255, 255, 0.1);"
        "  border-radius: 10px;"
        "}"
    );
    QVBoxLayout *drawerLayout = new QVBoxLayout(m_tracklistDrawer);
    drawerLayout->setContentsMargins(12, 8, 12, 8);
    drawerLayout->setSpacing(6);

    QHBoxLayout *drawerHeader = new QHBoxLayout();
    drawerHeader->setContentsMargins(0, 0, 0, 0);
    drawerHeader->setSpacing(8);

    QLabel *lblDrawerTitle = new QLabel(tr("Folder Audio Tracklist"), m_tracklistDrawer);
    lblDrawerTitle->setStyleSheet("font-size: 11px; font-weight: bold; color: #38bdf8; background: transparent; border: none;");
    drawerHeader->addWidget(lblDrawerTitle);
    drawerHeader->addStretch(1);

    QPushButton *btnDrawerClose = new QPushButton(m_tracklistDrawer);
    btnDrawerClose->setFixedSize(20, 20);
    btnDrawerClose->setCursor(Qt::PointingHandCursor);
    btnDrawerClose->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Close, QColor("#94a3b8"), 12));
    btnDrawerClose->setToolTip(tr("Close Tracklist"));
    btnDrawerClose->setStyleSheet("QPushButton { background: transparent; border: none; border-radius: 10px; }"
                                  "QPushButton:hover { background: rgba(255, 255, 255, 0.1); }");
    connect(btnDrawerClose, &QPushButton::clicked, this, [this]() {
        if (m_tracklistDrawer) m_tracklistDrawer->setVisible(false);
    });
    drawerHeader->addWidget(btnDrawerClose);
    drawerLayout->addLayout(drawerHeader);

    m_tracklistWidget = new QListWidget(m_tracklistDrawer);
    m_tracklistWidget->setStyleSheet(
        "QListWidget {"
        "  background: transparent;"
        "  border: none;"
        "  font-size: 11px;"
        "}"
        "QListWidget::item {"
        "  padding: 4px 8px;"
        "  border-radius: 4px;"
        "  color: #cbd5e1;"
        "}"
        "QListWidget::item:hover {"
        "  background-color: rgba(56, 189, 248, 0.12);"
        "  color: #ffffff;"
        "}"
        "QListWidget::item:selected {"
        "  background-color: rgba(56, 189, 248, 0.22);"
        "  color: #38bdf8;"
        "  font-weight: bold;"
        "}"
    );
    connect(m_tracklistWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (!item) return;
        QString path = item->data(Qt::UserRole).toString();
        if (!path.isEmpty() && path != m_currentFilePath) {
            if (m_isPlaying) {
                m_autoPlayNextLoad = true;
            }
            emit trackChangeRequested(path);
        }
    });
    drawerLayout->addWidget(m_tracklistWidget, 1);
    m_tracklistDrawer->setVisible(false);

    ctrlRootLayout->addWidget(m_tracklistDrawer);
    mainLayout->addWidget(m_controlsWidget, 0);

    connect(this, &MediaViewer::trackChangeRequested, this, [this](const QString &path) {
        if (m_trackChangeCallback) m_trackChangeCallback(path);
    });

    updateTheme();
}

bool MediaViewer::loadFile(const QString &filePath)
{
    QString targetPath = filePath;
    // Capture one-shot autoplay flag before clear() resets playback state
    const bool requestedAutoPlay = m_autoPlayNextLoad;

    // Remember whether an audio workspace session is in progress: when the user
    // skips tracks in Edit mode the active workspace page must be preserved.
    const bool keepWorkspace = m_isEditMode;
    clear();

    QFileInfo fi(targetPath);
    if (!fi.exists()) return false;

    m_currentFilePath = targetPath;
    m_lastSliderPos = -1;
    m_lastReportedSec = -1;
    m_isAudioOnly = true;

    m_audioStackedWidget->setVisible(true);
    if (m_workspaceOverlay) m_workspaceOverlay->hide();
    if (!keepWorkspace && m_currentWorkspaceIndex != 0) {
        // Leaving a workspace silently would desynchronize the header capsules.
        m_currentWorkspaceIndex = 0;
        emit audioWorkspaceChanged(0);
        if (m_audioWorkspaceChangedCallback) m_audioWorkspaceChangedCallback(0);
    }
    const int stackPage = (m_currentWorkspaceIndex == 0) ? 0 : 1;
    m_audioStackedWidget->setCurrentIndex(stackPage);
    const bool showPassivePlayer = (m_currentWorkspaceIndex == 0);
    if (m_controlsWidget) m_controlsWidget->setVisible(showPassivePlayer);
    if (m_waveformContainer) {
        m_waveformContainer->setVisible(showPassivePlayer);
        m_waveformContainer->setFixedHeight(64);
    }
    if (m_bottomTitleLabel) m_bottomTitleLabel->setVisible(false);
    if (auto *ctrlLayout = qobject_cast<QVBoxLayout *>(m_controlsWidget->layout())) {
        ctrlLayout->setContentsMargins(12, 2, 12, 6);
    }

    m_audioTitleLabel->setText(fi.fileName());
    m_audioArtistLabel->setText(QString());
    if (m_vinylSleeveWidget) m_vinylSleeveWidget->clearArtwork();
    m_audioCoverImageLabel->setText("🎵");
    m_audioCoverImageLabel->setPixmap(QPixmap());
    m_btnTags->setVisible(m_isEditMode);
    m_btnTrim->setVisible(m_isEditMode);
    if (m_btnEqualizer) m_btnEqualizer->setVisible(m_isEditMode);
    updateAudioBadgeAndCover();
    if (m_waveformScrubber) {
        m_waveformScrubber->loadAudioWaveform(targetPath);
    }
    if (m_audioOscilloscope) {
        m_audioOscilloscope->loadAudioWaveform(targetPath);
        m_audioOscilloscope->setVisible(m_isEditMode);
    }

    // Scan folder for all audio tracks to power Next, Previous and Shuffle
    if (m_audioSiblingFiles.isEmpty()) {
        scanAudioSiblings();
    }
    QString cleanCurrent = QFileInfo(targetPath).canonicalFilePath();
    if (cleanCurrent.isEmpty()) cleanCurrent = QFileInfo(targetPath).absoluteFilePath();
    int curIdx = m_audioSiblingFiles.indexOf(cleanCurrent);
    if (curIdx < 0) {
        QString curName = fi.fileName();
        for (int i = 0; i < m_audioSiblingFiles.size(); ++i) {
            if (QFileInfo(m_audioSiblingFiles.at(i)).fileName() == curName) {
                curIdx = i;
                break;
            }
        }
    }
    if (curIdx >= 0 && m_audioSiblingFiles.size() > 1) {
        if (m_bottomFileLabel) {
            m_bottomFileLabel->setText(QString("•  Hi-Fi  [%1/%2]").arg(curIdx + 1).arg(m_audioSiblingFiles.size()));
        }
        int nextIdx = (curIdx + 1) % m_audioSiblingFiles.size();
        int prevIdx = (curIdx - 1 + m_audioSiblingFiles.size()) % m_audioSiblingFiles.size();
        if (m_btnNext) m_btnNext->setToolTip(tr("Next: %1").arg(QFileInfo(m_audioSiblingFiles[nextIdx]).fileName()));
        if (m_btnPrev) m_btnPrev->setToolTip(tr("Previous: %1").arg(QFileInfo(m_audioSiblingFiles[prevIdx]).fileName()));
    } else {
        if (m_bottomFileLabel) m_bottomFileLabel->setText(QStringLiteral("•  Hi-Fi"));
        if (m_btnNext) m_btnNext->setToolTip(tr("Next track"));
        if (m_btnPrev) m_btnPrev->setToolTip(tr("Previous track"));
    }

    loadWorkspaceMetadata(targetPath);
    if (m_tracklistDrawer && m_tracklistDrawer->isVisible()) {
        updateTracklistDrawer();
    }

    if (!m_mpv) return false;

    // Apply speed, loop and volume before starting playback
    setPlaybackSpeed(m_playbackRate);
    applyVolume(m_sliderVolume ? m_sliderVolume->value() : 100);
    mpv_set_property_string(m_mpv, "loop-file", m_isLooping ? "inf" : "no");

    // Resolve desired playback state: initial opens stay paused, while track-to-track
    // transitions preserve an active playing state (except inside audio editing workspaces).
    m_desiredPlayOnLoad = requestedAutoPlay && (m_currentWorkspaceIndex == 0);

    // Load audio file via libmpv
    qDebug() << "[BubezView-Audio] loadFile executing for:" << targetPath;
    int pause = m_desiredPlayOnLoad ? 0 : 1;
    // Set pause state before loadfile to avoid any brief audio burst when loading paused
    mpv_set_property(m_mpv, "pause", MPV_FORMAT_FLAG, &pause);
    QByteArray pathBytes = targetPath.toUtf8();
    const char *cmd[] = {"loadfile", pathBytes.constData(), "replace", nullptr};
    mpv_command(m_mpv, cmd);
    mpv_set_property(m_mpv, "pause", MPV_FORMAT_FLAG, &pause);
    updatePlaybackStateUi(pause == 0);

    return true;
}

void MediaViewer::updateAudioBadgeAndCover()
{
    if (!m_isAudioOnly || m_currentFilePath.isEmpty()) return;

    AudioMetadata meta = AudioProcessor::readMetadata(m_currentFilePath);
    QFileInfo fi(m_currentFilePath);

    // Title
    QString title = meta.title.isEmpty() ? fi.completeBaseName() : meta.title;
    m_audioTitleLabel->setText(title);
    if (m_bottomTitleLabel) m_bottomTitleLabel->setText(title);
    if (m_bottomFileLabel && m_bottomFileLabel->text().isEmpty()) {
        m_bottomFileLabel->setText(QStringLiteral("•  Hi-Fi"));
    }

    // Artist
    if (m_audioArtistLabel) {
        m_audioArtistLabel->setText(meta.artist.isEmpty() ? tr("Unknown Artist") : meta.artist);
    }

    // Album
    if (m_audioAlbumLabel) {
        m_audioAlbumLabel->setText(meta.album.isEmpty() ? tr("Unknown Album") : meta.album);
    }

    // Year
    QString yearStr = meta.year.isEmpty() ? (meta.date.isEmpty() ? QString() : meta.date.left(4)) : meta.year;
    if (m_audioYearLabel) {
        m_audioYearLabel->setText(yearStr.isEmpty() ? QStringLiteral("—") : yearStr);
    }

    // File Details (Size)
    double mb = static_cast<double>(fi.size()) / (1024.0 * 1024.0);
    QString sizeStr = QString("%1 MB").arg(QString::number(mb, 'f', 1));
    if (m_audioFileDetailsLabel) {
        m_audioFileDetailsLabel->setText(sizeStr);
    }

    // Combined summary line (Proposta 4: "Year 1973  •  FLAC 2569 kbps  •  21.6 MB")
    QStringList summaryParts;
    if (!yearStr.isEmpty()) {
        summaryParts << tr("Year %1").arg(yearStr);
    }
    QString codecStr = meta.codecName.isEmpty() ? fi.suffix().toUpper() : meta.codecName.toUpper();
    if (meta.bitRate > 0) {
        codecStr += QString(" %1 kbps").arg(meta.bitRate);
    }
    summaryParts << codecStr;
    summaryParts << sizeStr;
    if (m_audioSpecsLabel) {
        m_audioSpecsLabel->setText(summaryParts.join(QStringLiteral("  •  ")));
    }

    // Studio Master & Quality Pill Chip (Proposta 4 style)
    if (m_audioQualityBadge) {
        m_audioQualityBadge->setVisible(true);
        QString ext = fi.suffix().toLower();
        bool isLossless = (ext == "flac" || ext == "wav" || ext == "aiff" || ext == "alac" || ext == "ape" || ext == "wv" || ext == "dsf" || ext == "dff");
        bool isHiRes = (meta.bitsPerSample >= 24 || meta.sampleRate >= 48000);
        bool isVinylSource = m_currentFilePath.contains(QStringLiteral("vinyl"), Qt::CaseInsensitive) ||
                             meta.album.contains(QStringLiteral("vinyl"), Qt::CaseInsensitive) ||
                             meta.album.contains(QStringLiteral("quad"), Qt::CaseInsensitive) ||
                             meta.comment.contains(QStringLiteral("vinyl"), Qt::CaseInsensitive);

        QString rateSuffix;
        if (meta.bitsPerSample > 0 && meta.sampleRate > 0) {
            rateSuffix = QString(" • %1-BIT / %2 kHz")
                             .arg(meta.bitsPerSample)
                             .arg(QString::number(meta.sampleRate / 1000.0, 'f', (meta.sampleRate % 1000 == 0) ? 0 : 1));
        } else if (meta.sampleRate > 0) {
            rateSuffix = QString(" • %1 kHz")
                             .arg(QString::number(meta.sampleRate / 1000.0, 'f', (meta.sampleRate % 1000 == 0) ? 0 : 1));
        }

        const QString goldPillStyle =
            "QLabel {"
            "   background: rgba(245, 158, 11, 0.14);"
            "   border: 1px solid rgba(245, 158, 11, 0.45);"
            "   color: #fbbf24;"
            "   font-size: 9px;"
            "   font-weight: bold;"
            "   border-radius: 6px;"
            "   padding: 4px 10px;"
            "}";

        const QString cyanPillStyle =
            "QLabel {"
            "   background: rgba(56, 189, 248, 0.14);"
            "   border: 1px solid rgba(56, 189, 248, 0.42);"
            "   color: #38bdf8;"
            "   font-size: 9px;"
            "   font-weight: bold;"
            "   border-radius: 6px;"
            "   padding: 4px 10px;"
            "}";

        if (isHiRes && isLossless) {
            if (isVinylSource) {
                m_audioQualityBadge->setText(tr("VINYL MASTER") + rateSuffix);
            } else {
                m_audioQualityBadge->setText(tr("HI-RES MASTER") + rateSuffix);
            }
            m_audioQualityBadge->setStyleSheet(goldPillStyle);
        } else if (isLossless) {
            if (isVinylSource) {
                m_audioQualityBadge->setText(tr("VINYL LOSSLESS") + rateSuffix);
                m_audioQualityBadge->setStyleSheet(goldPillStyle);
            } else {
                m_audioQualityBadge->setText(tr("LOSSLESS STUDIO") + rateSuffix);
                m_audioQualityBadge->setStyleSheet(cyanPillStyle);
            }
        } else {
            m_audioQualityBadge->setText(QString("%1 AUDIO%2").arg(codecStr.split(' ').first(), rateSuffix));
            m_audioQualityBadge->setStyleSheet(cyanPillStyle);
        }
    }

    // Extract primary sleeve cover art and secondary vinyl record label art
    QPixmap sleeveCover = AudioProcessor::extractCoverArt(m_currentFilePath, 260);
    QPixmap vinylLabel = AudioProcessor::extractVinylLabelArt(m_currentFilePath, 160);
    if (m_vinylSleeveWidget) {
        m_vinylSleeveWidget->setArtwork(sleeveCover, vinylLabel);
    }

    if (!sleeveCover.isNull()) {
        m_audioCoverImageLabel->setPixmap(makeRoundedPixmap(sleeveCover, 220, 220, 12));
        m_audioCoverImageLabel->setText(QString());
    } else {
        m_audioCoverImageLabel->setPixmap(QPixmap());
        m_audioCoverImageLabel->setText("🎵");
    }

    // Update at-a-glance Tag Health Badges (present = green, missing = amber warning)
    static const QString kTagOkStyle = QStringLiteral(
        "QLabel {"
        "  background-color: rgba(34, 197, 94, 0.12);"
        "  border: 1px solid rgba(34, 197, 94, 0.28);"
        "  border-radius: 9px;"
        "  padding: 2px 8px;"
        "  font-size: 11px;"
        "  color: #86efac;"
        "  font-weight: 500;"
        "}");
    static const QString kTagMissingStyle = QStringLiteral(
        "QLabel {"
        "  background-color: rgba(245, 158, 11, 0.16);"
        "  border: 1px solid rgba(245, 158, 11, 0.45);"
        "  border-radius: 9px;"
        "  padding: 2px 8px;"
        "  font-size: 11px;"
        "  color: #fbbf24;"
        "  font-weight: 600;"
        "}");

    auto applyTagBadge = [](QLabel *badge, const QString &fieldName, const QString &rawVal,
                            const QString &valuePrefix = QString(), int maxLen = 18) {
        if (!badge) return;
        const QString val = rawVal.trimmed();
        if (!val.isEmpty()) {
            QString shown = val;
            if (shown.length() > maxLen) {
                shown = shown.left(maxLen - 1) + QStringLiteral("…");
            }
            badge->setText(QStringLiteral("✓ %1%2").arg(valuePrefix, shown));
            badge->setToolTip(QStringLiteral("%1: %2").arg(fieldName, val));
            badge->setStyleSheet(kTagOkStyle);
        } else {
            badge->setText(QStringLiteral("⚠ %1").arg(fieldName));
            badge->setToolTip(MediaViewer::tr("Missing %1 tag").arg(fieldName));
            badge->setStyleSheet(kTagMissingStyle);
        }
        badge->setVisible(true);
    };

    applyTagBadge(m_badgeTitle, tr("Title"), meta.title, QString(), 18);
    applyTagBadge(m_badgeArtist, tr("Artist"), meta.artist, QString(), 18);
    applyTagBadge(m_badgeAlbumArtist, tr("Album Artist"), meta.albumArtist, QString(), 18);
    applyTagBadge(m_badgeDate, tr("Year"), yearStr, QString(), 10);
    applyTagBadge(m_badgeGenre, tr("Genre"), meta.genre, QString(), 16);
    applyTagBadge(m_badgeTrack, tr("Track #"), meta.trackNumber, QStringLiteral("#"), 10);

    if (m_badgeTech) {
        QStringList techInfo;
        if (meta.channels > 0) {
            techInfo << (meta.channels == 1 ? tr("Mono") : (meta.channels == 2 ? tr("Stereo") : tr("%1 Ch").arg(meta.channels)));
        }
        if (meta.sampleRate > 0) {
            techInfo << QString("%1 kHz").arg(QString::number(meta.sampleRate / 1000.0, 'f', (meta.sampleRate % 1000 == 0) ? 0 : 1));
        }
        if (meta.bitsPerSample > 0) {
            techInfo << QString("%1-bit").arg(meta.bitsPerSample);
        }
        if (!techInfo.isEmpty()) {
            m_badgeTech->setText(techInfo.join(QStringLiteral(" • ")));
            m_badgeTech->setVisible(true);
        } else {
            m_badgeTech->clear();
            m_badgeTech->setVisible(false);
        }
    }
    if (m_tagsBadgeContainer) {
        m_tagsBadgeContainer->setVisible(true);
    }
    updateAudioResponsiveLayout();
}

void MediaViewer::setSiblingFiles(const QStringList &files)
{
    m_siblingFiles = files;
    m_audioSiblingFiles.clear();
    m_audioSiblingFiles.reserve(files.size());
    static const QSet<QString> audioExts = {
        QStringLiteral("mp3"), QStringLiteral("wav"), QStringLiteral("flac"), QStringLiteral("ogg"),
        QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("wma"), QStringLiteral("opus"),
        QStringLiteral("aiff"), QStringLiteral("ape"), QStringLiteral("mac"), QStringLiteral("wv"),
        QStringLiteral("dsf"), QStringLiteral("dff"), QStringLiteral("dsd"), QStringLiteral("mpc"),
        QStringLiteral("mod"), QStringLiteral("xm"), QStringLiteral("it"), QStringLiteral("s3m"),
        QStringLiteral("ac3"), QStringLiteral("eac3"), QStringLiteral("dts")
    };
    QSet<QString> seen;
    seen.reserve(files.size());
    for (const QString &f : files) {
        const int dot = f.lastIndexOf(QLatin1Char('.'));
        if (dot < 0) continue;
        if (audioExts.contains(f.mid(dot + 1).toLower())) {
            const QString clean = QDir::cleanPath(f);
            if (!seen.contains(clean)) {
                seen.insert(clean);
                m_audioSiblingFiles.append(clean);
            }
        }
    }
}

void MediaViewer::scanAudioSiblings()
{
    if (m_currentFilePath.isEmpty()) return;

    QFileInfo fi(m_currentFilePath);
    QDir dir = fi.dir();
    static const QStringList audioExts = {
        "mp3", "flac", "wav", "ogg", "m4a", "aac", "wma", "opus", "aiff", "ape", "mac", "wv",
        "dsf", "dff", "dsd", "mpc", "mod", "xm", "it", "s3m", "ac3", "eac3", "dts"
    };

    // List all files in the folder with natural numeric collation
    QStringList files = dir.entryList(QDir::Files, QDir::NoSort);
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(files.begin(), files.end(), collator);

    QStringList detected;
    for (const QString &f : files) {
        if (f.startsWith('.')) continue;
        QFileInfo entryFi(dir.absoluteFilePath(f));
        if (audioExts.contains(entryFi.suffix().toLower())) {
            QString clean = entryFi.canonicalFilePath();
            if (clean.isEmpty()) clean = entryFi.absoluteFilePath();
            detected.append(clean);
        }
    }

    if (!detected.isEmpty()) {
        m_audioSiblingFiles = detected;
    }
}

void MediaViewer::playNextTrack()
{
    if (!m_isAudioOnly) return;
    if (m_audioSiblingFiles.isEmpty()) {
        scanAudioSiblings();
    }
    if (m_audioSiblingFiles.isEmpty()) return;

    QString cleanCurrent = QFileInfo(m_currentFilePath).canonicalFilePath();
    if (cleanCurrent.isEmpty()) cleanCurrent = QFileInfo(m_currentFilePath).absoluteFilePath();
    int curIdx = m_audioSiblingFiles.indexOf(cleanCurrent);
    if (curIdx < 0) {
        QString currentName = QFileInfo(m_currentFilePath).fileName();
        for (int i = 0; i < m_audioSiblingFiles.size(); ++i) {
            if (QFileInfo(m_audioSiblingFiles.at(i)).fileName() == currentName) {
                curIdx = i;
                break;
            }
        }
    }

    int nextIdx = 0;
    if (m_isShuffle) {
        if (m_audioSiblingFiles.size() > 1) {
            do {
                nextIdx = QRandomGenerator::global()->bounded(m_audioSiblingFiles.size());
            } while (nextIdx == curIdx);
        } else {
            nextIdx = 0;
        }
    } else {
        if (curIdx >= 0 && curIdx + 1 < m_audioSiblingFiles.size()) {
            nextIdx = curIdx + 1;
        } else {
            nextIdx = 0; // Wrap around to first track
        }
    }

    QString nextPath = m_audioSiblingFiles.at(nextIdx);
    if (m_isPlaying) {
        m_autoPlayNextLoad = true;
    }
    emit trackChangeRequested(nextPath);
    if (m_currentFilePath != nextPath) {
        loadFile(nextPath);
    }
}

void MediaViewer::playPreviousTrack()
{
    if (!m_isAudioOnly) return;
    if (m_audioSiblingFiles.isEmpty()) {
        scanAudioSiblings();
    }
    if (m_audioSiblingFiles.isEmpty()) return;

    // If already played for more than 3 seconds, replay current track from start
    if (m_positionMs > 3000) {
        requestSeek(0, true);
        return;
    }

    QString cleanCurrent = QFileInfo(m_currentFilePath).canonicalFilePath();
    if (cleanCurrent.isEmpty()) cleanCurrent = QFileInfo(m_currentFilePath).absoluteFilePath();
    int curIdx = m_audioSiblingFiles.indexOf(cleanCurrent);
    if (curIdx < 0) {
        QString currentName = QFileInfo(m_currentFilePath).fileName();
        for (int i = 0; i < m_audioSiblingFiles.size(); ++i) {
            if (QFileInfo(m_audioSiblingFiles.at(i)).fileName() == currentName) {
                curIdx = i;
                break;
            }
        }
    }

    int prevIdx = 0;
    if (m_isShuffle) {
        if (m_audioSiblingFiles.size() > 1) {
            do {
                prevIdx = QRandomGenerator::global()->bounded(m_audioSiblingFiles.size());
            } while (prevIdx == curIdx);
        } else {
            prevIdx = 0;
        }
    } else {
        if (curIdx > 0) {
            prevIdx = curIdx - 1;
        } else {
            prevIdx = m_audioSiblingFiles.size() - 1; // Wrap around to last track
        }
    }

    QString prevPath = m_audioSiblingFiles.at(prevIdx);
    if (m_isPlaying) {
        m_autoPlayNextLoad = true;
    }
    emit trackChangeRequested(prevPath);
    if (m_currentFilePath != prevPath) {
        loadFile(prevPath);
    }
}

void MediaViewer::toggleShuffle()
{
    m_isShuffle = !m_isShuffle;
    if (m_btnShuffle) {
        m_btnShuffle->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Shuffle, m_isShuffle ? QColor("#38bdf8") : QColor("#94a3b8"), 16));
        m_btnShuffle->setToolTip(m_isShuffle ? tr("Shuffle: ON") : tr("Shuffle: OFF"));
        m_btnShuffle->setStyleSheet(m_isShuffle
            ? "QPushButton { background: rgba(56, 189, 248, 0.2); border: 1px solid #38bdf8; border-radius: 6px; padding: 4px; }"
            : "QPushButton { background: transparent; border: none; border-radius: 6px; padding: 4px; }");
    }
}

void MediaViewer::toggleAutoAdvance()
{
    m_isAutoAdvance = !m_isAutoAdvance;
    QSettings settings("Bubez", "BubezView");
    settings.setValue("audio/auto_advance", m_isAutoAdvance);
    updateAutoAdvanceUi();
}

void MediaViewer::updateAutoAdvanceUi()
{
    ThemePreset preset = ThemeManager::currentPreset();
    bool isDark = (preset == ThemePreset::DarkSlate || preset == ThemePreset::BreezeDark);
    QColor subIconColor = isDark ? QColor("#94a3b8") : QColor("#64748b");
    if (m_btnAutoAdvance) {
        m_btnAutoAdvance->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::AutoAdvance, m_isAutoAdvance ? QColor("#38bdf8") : subIconColor, 18));
        m_btnAutoAdvance->setToolTip(m_isAutoAdvance
            ? tr("Continuous Playback (Auto-Advance): ON\nAutomatically plays the next track when the current one ends.")
            : tr("Continuous Playback (Auto-Advance): OFF\nPlayback stops at the end of the current track. Click to enable."));
        m_btnAutoAdvance->setStyleSheet(m_isAutoAdvance
            ? "QPushButton { background: rgba(56, 189, 248, 0.2); border: 1px solid #38bdf8; border-radius: 6px; padding: 4px; }"
            : "QPushButton { background: transparent; border: none; border-radius: 6px; padding: 4px; }");
    }
}

void MediaViewer::clear()
{
    stop();
    m_currentFilePath.clear();
    m_durationMs = 0;
    m_positionMs = 0;
    m_lastSliderPos = -1;
    m_lastReportedSec = -1;
    m_autoPlayNextLoad = false;
    m_desiredPlayOnLoad = false;

    if (m_waveTimeLeftLabel) m_waveTimeLeftLabel->setText("00:00");
    if (m_waveTimeRightLabel) m_waveTimeRightLabel->setText("-00:00");
    if (m_waveformScrubber) m_waveformScrubber->reset();
    if (m_bottomTitleLabel) m_bottomTitleLabel->setText(QString());
    if (m_bottomFileLabel) m_bottomFileLabel->setText(QString());
    m_audioTitleLabel->setText(QString());
    m_audioArtistLabel->setText(QString());
    if (m_audioAlbumLabel) m_audioAlbumLabel->setText(QString());
    if (m_audioYearLabel) m_audioYearLabel->setText(QString());
    if (m_vinylSleeveWidget) m_vinylSleeveWidget->clearArtwork();
    m_audioCoverImageLabel->setText("🎵");
    m_audioCoverImageLabel->setPixmap(QPixmap());
    m_audioQualityBadge->setVisible(false);
    if (m_audioSpecsLabel) m_audioSpecsLabel->setText(QString());
    if (m_audioFileDetailsLabel) m_audioFileDetailsLabel->setText(QString());
    if (m_audioOscilloscope) m_audioOscilloscope->reset();
    if (m_embeddedTrimDialog) m_embeddedTrimDialog->stopStudioPreview();
}

void MediaViewer::stop()
{
    if (m_mpv) {
        int pause = 1;
        mpv_set_property(m_mpv, "pause", MPV_FORMAT_FLAG, &pause);
        const char *cmd[] = {"stop", nullptr};
        mpv_command(m_mpv, cmd);

        // Immediately disengage silence streaming and exclusive hold so ALSA hardware is released
        mpv_set_property_string(m_mpv, "audio-stream-silence", "no");
        mpv_set_property_string(m_mpv, "audio-exclusive", "no");
    }
    m_isPlaying = false;
    updatePlaybackStateUi(false);
}

void MediaViewer::togglePlayPause()
{
    if (!m_mpv) return;

    // If player is idle or stopped, reload current file to resume playback
    int idle = 0;
    if (mpv_get_property(m_mpv, "idle-active", MPV_FORMAT_FLAG, &idle) >= 0 && idle) {
        if (!m_currentFilePath.isEmpty()) {
            m_autoPlayNextLoad = true;
            loadFile(m_currentFilePath);
            return;
        }
    }

    mpv_command_string(m_mpv, "cycle pause");
}

void MediaViewer::toggleLoop()
{
    m_isLooping = !m_isLooping;
    if (m_mpv) {
        mpv_set_property_string(m_mpv, "loop-file", m_isLooping ? "inf" : "no");
    }
    updateLoopButtonStyle();
}

void MediaViewer::updateTheme()
{
    ThemePreset preset = ThemeManager::currentPreset();
    bool isDark = ThemeManager::isDark(preset);

    QColor mainIconColor = isDark ? QColor("#cbd5e1") : QColor("#e2e8f0");
    QColor subIconColor = QColor("#94a3b8");

    if (m_btnPrev) m_btnPrev->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Previous, mainIconColor, 18));
    if (m_btnNext) m_btnNext->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Next, mainIconColor, 18));
    if (m_btnShuffle) m_btnShuffle->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Shuffle, m_isShuffle ? QColor("#38bdf8") : subIconColor, 16));
    if (m_btnVolume) m_btnVolume->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Volume, mainIconColor, 18));
    if (m_btnTags) m_btnTags->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Tag, mainIconColor, 18));
    if (m_btnTrim) m_btnTrim->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Scissors, mainIconColor, 18));
    if (m_btnEqualizer) m_btnEqualizer->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Equalizer, mainIconColor, 18));
    if (m_btnTracklist) m_btnTracklist->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Playlist, subIconColor, 16));

    if (m_btnPlayPause) {
        m_btnPlayPause->setStyleSheet(
            "QPushButton {"
            "   background: qradialgradient(cx:0.5, cy:0.35, radius:0.8, fx:0.5, fy:0.35, stop:0 #38bdf8, stop:1 #0284c7);"
            "   border: 1px solid rgba(255, 255, 255, 0.25);"
            "   border-radius: 21px;"
            "   padding: 0px;"
            "}"
            "QPushButton:hover {"
            "   background: qradialgradient(cx:0.5, cy:0.35, radius:0.8, fx:0.5, fy:0.35, stop:0 #7dd3fc, stop:1 #0ea5e9);"
            "   border: 1px solid rgba(255, 255, 255, 0.45);"
            "}"
        );
        m_btnPlayPause->setIcon(VectorIcons::createUiIcon(m_isPlaying ? VectorIcons::UiIcon::Pause : VectorIcons::UiIcon::Play, QColor("#ffffff"), 20));
    }

    QString navBtnStyle =
        "QPushButton { background: transparent; border: none; border-radius: 16px; padding: 4px; }"
        "QPushButton:hover { background: rgba(255, 255, 255, 0.08); }";
    if (m_btnPrev) m_btnPrev->setStyleSheet(navBtnStyle);
    if (m_btnNext) m_btnNext->setStyleSheet(navBtnStyle);
    if (m_btnShuffle) {
        m_btnShuffle->setStyleSheet(m_isShuffle
            ? "QPushButton { background: rgba(56, 189, 248, 0.2); border: 1px solid #38bdf8; border-radius: 6px; padding: 4px; }"
            : navBtnStyle);
    }

    // Unified Studio Multimedia Theme (Proposta 4: #111621 -> #0b0e14 seamless canvas)
    QColor accentColor = QColor("#38bdf8");

    m_audioCoverWidget->setStyleSheet(
        "background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #111621, stop:1 #0d1118);"
    );
    if (m_metaCard) {
        m_metaCard->setStyleSheet("QFrame { background: transparent; border: none; }");
    }
    m_audioTitleLabel->setStyleSheet("font-size: 21px; font-weight: bold; color: #ffffff; border: none; background: transparent; padding: 0px;");
    m_audioArtistLabel->setStyleSheet(QString("font-size: 14px; font-weight: 600; color: %1; border: none; background: transparent; padding: 0px;").arg(accentColor.name()));
    if (m_audioAlbumLabel) m_audioAlbumLabel->setStyleSheet("font-size: 11px; font-weight: normal; color: #cbd5e1; border: none; background: transparent; padding: 0px;");
    if (m_audioYearLabel) m_audioYearLabel->setStyleSheet("font-size: 11px; font-weight: 600; color: #cbd5e1; border: none; background: transparent; padding: 0px;");
    if (m_audioSpecsLabel) m_audioSpecsLabel->setStyleSheet("font-size: 10px; font-weight: normal; color: #64748b; border: none; background: transparent; padding-top: 2px;");
    if (m_audioFileDetailsLabel) m_audioFileDetailsLabel->setStyleSheet("font-size: 11px; color: #94a3b8; border: none; background: transparent; padding: 0px;");
    if (m_bottomTitleLabel) m_bottomTitleLabel->setStyleSheet("font-size: 12px; font-weight: bold; color: #f8fafc; border: none; background: transparent;");
    if (m_bottomFileLabel) m_bottomFileLabel->setStyleSheet("font-size: 10px; font-weight: 600; color: #94a3b8; border: none; background: transparent;");

    if (m_waveTimeLeftLabel) {
        m_waveTimeLeftLabel->setStyleSheet("font-size: 10px; font-weight: bold; font-family: monospace; color: #38bdf8; border: none; background: transparent;");
    }
    if (m_waveTimeRightLabel) {
        m_waveTimeRightLabel->setStyleSheet("font-size: 10px; font-weight: bold; font-family: monospace; color: #64748b; border: none; background: transparent;");
    }

    if (m_vinylSleeveWidget) m_vinylSleeveWidget->update();
    if (m_waveformScrubber) m_waveformScrubber->update();
    if (m_audioOscilloscope) m_audioOscilloscope->update();
    if (m_embeddedTrimDialog) m_embeddedTrimDialog->refreshTheme();

    m_controlsWidget->setStyleSheet(
        "QWidget {"
        "   background-color: #0b0e14;"
        "   border: none;"
        "}"
        "QFrame#WaveformContainer {"
        "   background-color: rgba(255, 255, 255, 0.025);"
        "   border: 1px solid rgba(255, 255, 255, 0.075);"
        "   border-radius: 14px;"
        "}"
        "QPushButton {"
        "   background-color: transparent;"
        "   color: #94a3b8;"
        "   font-size: 11px;"
        "   font-weight: 600;"
        "   border: none;"
        "   padding: 3px 5px;"
        "   border-radius: 4px;"
        "}"
        "QPushButton:hover {"
        "   background-color: rgba(255, 255, 255, 0.06);"
        "   color: #ffffff;"
        "}"
        "QSlider::groove:horizontal {"
        "   height: 5px;"
        "   background: rgba(148, 163, 184, 0.22);"
        "   border-radius: 2.5px;"
        "}"
        "QSlider::sub-page:horizontal {"
        "   background: #38bdf8;"
        "   border-radius: 2.5px;"
        "}"
        "QSlider::handle:horizontal {"
        "   background: #ffffff;"
        "   width: 10px;"
        "   height: 10px;"
        "   margin: -3px 0;"
        "   border-radius: 5px;"
        "}"
        "QLabel {"
        "   color: #94a3b8;"
        "   font-size: 11px;"
        "}"
    );

    updateLoopButtonStyle();
    updateAutoAdvanceUi();
    if (m_isAudioOnly) {
        updateAudioResponsiveLayout();
    }
}

void MediaViewer::updateLoopButtonStyle()
{
    ThemePreset preset = ThemeManager::currentPreset();
    bool isDark = (preset == ThemePreset::DarkSlate || preset == ThemePreset::BreezeDark);
    QColor subIconColor = isDark ? QColor("#94a3b8") : QColor("#64748b");
    if (m_btnLoop) {
        m_btnLoop->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Repeat, m_isLooping ? QColor("#38bdf8") : subIconColor, 18));
        m_btnLoop->setStyleSheet(m_isLooping
            ? "QPushButton { background: rgba(56, 189, 248, 0.2); border: 1px solid #38bdf8; border-radius: 6px; padding: 4px; }"
            : "QPushButton { background: transparent; border: none; border-radius: 6px; padding: 4px; }");
    }
}

void MediaViewer::updatePlaybackStateUi(bool playing)
{
    m_isPlaying = playing;
    if (m_btnPlayPause) {
        m_btnPlayPause->setText(QString());
        m_btnPlayPause->setIcon(VectorIcons::createUiIcon(playing ? VectorIcons::UiIcon::Pause : VectorIcons::UiIcon::Play, QColor("#ffffff"), 24));
        m_btnPlayPause->setToolTip(playing ? tr("Pause") : tr("Play"));
    }
    if (m_audioOscilloscope) {
        m_audioOscilloscope->setPlaying(playing);
    }
}

void MediaViewer::setPlaybackSpeed(double rate)
{
    m_playbackRate = rate;
    if (m_mpv) {
        mpv_set_property(m_mpv, "speed", MPV_FORMAT_DOUBLE, &rate);
    }
    m_btnSpeed->setText(QString("%1x").arg(rate, 0, 'f', 1));
}

void MediaViewer::setPosition(int position)
{
    requestSeek(static_cast<qint64>(position), true);
}

void MediaViewer::requestSeek(qint64 targetMs, bool exact)
{
    if (!m_mpv || m_durationMs <= 0) return;

    targetMs = std::clamp<qint64>(targetMs, 0, m_durationMs);
    m_isUserSeeking = true;
    m_pendingSeekMs = targetMs;

    // 1. Instantly update UI timestamps and playhead positions with zero lag
    m_positionMs = targetMs;
    if (m_waveTimeLeftLabel) {
        m_waveTimeLeftLabel->setText(formatTime(targetMs));
    }
    if (m_waveTimeRightLabel) {
        qint64 remMs = qMax<qint64>(0, m_durationMs - targetMs);
        m_waveTimeRightLabel->setText(QString("-%1").arg(formatTime(remMs)));
    }
    if (m_audioOscilloscope) {
        m_audioOscilloscope->setPlaybackPosition(targetMs, m_durationMs);
    }
    if (m_waveformScrubber) {
        m_waveformScrubber->setPlaybackPosition(targetMs, m_durationMs);
    }

    // 2. Perform or schedule non-blocking seek to mpv
    if (exact) {
        if (m_seekThrottleTimer && m_seekThrottleTimer->isActive()) {
            m_seekThrottleTimer->stop();
        }
        executeSeek(targetMs, true);
        // Release seek lock after a small grace period so mpv pipeline catches up cleanly
        QTimer::singleShot(150, this, [this]() {
            m_isUserSeeking = false;
        });
    } else {
        if (m_seekThrottleTimer && !m_seekThrottleTimer->isActive()) {
            m_seekThrottleTimer->start(70); // At most once every 70ms while dragging
        }
    }
}

void MediaViewer::executeSeek(qint64 targetMs, bool exact)
{
    if (!m_mpv) return;

    double sec = static_cast<double>(targetMs) / 1000.0;
    QString secStr = QString::number(sec, 'f', 3);
    QByteArray secBytes = secStr.toUtf8();

    if (exact) {
        const char *cmd[] = {"seek", secBytes.constData(), "absolute+exact", nullptr};
        mpv_command_async(m_mpv, 0, cmd);
    } else {
        const char *cmd[] = {"seek", secBytes.constData(), "absolute+keyframes", nullptr};
        mpv_command_async(m_mpv, 0, cmd);
    }
}

void MediaViewer::applyVolume(int sliderValue)
{
    if (!m_mpv) return;
    double vol = static_cast<double>(sliderValue);
    mpv_set_property(m_mpv, "volume", MPV_FORMAT_DOUBLE, &vol);
    if (m_audioOscilloscope) {
        m_audioOscilloscope->setVolume(vol / 100.0);
    }
    if (m_volumePercentLabel) {
        m_volumePercentLabel->setText(QString("%1%").arg(sliderValue));
    }
    if (m_btnVolume) {
        m_btnVolume->setIcon(VectorIcons::createUiIcon(sliderValue == 0 ? VectorIcons::UiIcon::VolumeMute : VectorIcons::UiIcon::Volume, QColor("#cbd5e1"), 18));
    }
}

