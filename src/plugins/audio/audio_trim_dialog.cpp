#include "audio_trim_dialog.h"
#include "audio_tag_dialog.h"
#include "theme_manager.h"
#include "vector_icons.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QFileDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QApplication>
#include <QTabBar>
#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QPointer>
#include <clocale>
#include <cmath>
#include <algorithm>

namespace {
/**
 * @brief Draws a crisp vector start/end marker icon for trim point buttons.
 * @param isStart True for Start [A] marker, false for End [B] marker.
 * @param color Stroke and fill color.
 * @return High-DPI QIcon.
 */
QIcon createTrimMarkerIcon(bool isStart, const QColor &color)
{
    QPixmap pix(32, 32);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(color);

    if (isStart) {
        // Vertical bar on left + right-pointing bracket/arrow
        p.drawLine(7, 6, 7, 26);
        QPolygonF tri;
        tri << QPointF(13, 9) << QPointF(25, 16) << QPointF(13, 23);
        p.drawPolygon(tri);
    } else {
        // Left-pointing arrow + vertical bar on right
        QPolygonF tri;
        tri << QPointF(19, 9) << QPointF(7, 16) << QPointF(19, 23);
        p.drawPolygon(tri);
        p.drawLine(25, 6, 25, 26);
    }
    return QIcon(pix);
}

} // namespace

// ============================================================================
// AudioTrimDialog Implementation
// ============================================================================
AudioTrimDialog::AudioTrimDialog(const QString &audioFilePath, QWidget *parent, bool isEmbedded)
    : FramelessDialog(parent)
    , m_filePath(audioFilePath)
    , m_isEmbedded(isEmbedded)
    , m_tabWidget(nullptr)
    , m_waveform(nullptr)
    , m_lblStart(nullptr)
    , m_lblEnd(nullptr)
    , m_lblDuration(nullptr)
    , m_btnPlayPreview(nullptr)
    , m_btnSetStart(nullptr)
    , m_btnSetEnd(nullptr)
    , m_spinFadeIn(nullptr)
    , m_spinFadeOut(nullptr)
    , m_comboPresets(nullptr)
    , m_btnPlayFilters(nullptr)
    , m_btnBypass(nullptr)
    , m_sliderSeekFilters(nullptr)
    , m_lblTimeFilters(nullptr)
    , m_spectrumWidget(nullptr)
    , m_sliderLowCut(nullptr)
    , m_lblLowCutVal(nullptr)
    , m_sliderDenoise(nullptr)
    , m_lblDenoiseVal(nullptr)
    , m_comboDehum(nullptr)
    , m_chkDeclick(nullptr)
    , m_chkDeesser(nullptr)
    , m_chkVoiceEnhance(nullptr)
    , m_chkNormalize(nullptr)
    , m_chkNoiseGate(nullptr)
    , m_comboFormat(nullptr)
    , m_comboBitrate(nullptr)
    , m_comboSampleRate(nullptr)
    , m_progressBar(nullptr)
    , m_previewMpv(nullptr)
    , m_playbackTimer(new QTimer(this))
    , m_startMs(0)
    , m_endMs(0)
    , m_isPreviewPlaying(false)
    , m_updatingPresetUI(false)
    , m_isFiltersPlaying(false)
    , m_isBypassActive(false)
{
    if (m_isEmbedded) {
        setWindowFlags(Qt::Widget);
        headerBar()->setVisible(false);
        if (layout()) {
            layout()->setContentsMargins(0, 0, 0, 0);
        }
        container()->setStyleSheet("background: transparent; border: none;");
    } else {
        setWindowTitle(tr("Audio Suite & Tools - BubezView"));
        setMinimumSize(820, 580);
        resize(860, 620);
    }

    applyTheme();

    // Initialize libmpv instance for audio-only sub-clip preview looping
    std::setlocale(LC_NUMERIC, "C");
    m_previewMpv = mpv_create();
    if (m_previewMpv) {
        mpv_set_option_string(m_previewMpv, "terminal", "no");
        mpv_set_option_string(m_previewMpv, "msg-level", "all=no");
        // Strictly disable video & embedded album-art display so mpv never spawns an external window
        mpv_set_option_string(m_previewMpv, "vid", "no");
        mpv_set_option_string(m_previewMpv, "audio-display", "no");
        mpv_set_option_string(m_previewMpv, "vo", "null");
        // Explicitly configure standard desktop audio outputs and keep instance ready when idle
        mpv_set_option_string(m_previewMpv, "ao", "pulse,pipewire,alsa,jack,null");
        mpv_set_option_string(m_previewMpv, "audio-device", "auto");
        mpv_set_option_string(m_previewMpv, "audio-exclusive", "no");
        mpv_set_option_string(m_previewMpv, "audio-fallback-to-null", "yes");
        mpv_set_option_string(m_previewMpv, "idle", "yes");
        mpv_set_option_string(m_previewMpv, "keep-open", "yes");
        mpv_initialize(m_previewMpv);
    }

    m_pcmSampleRate = 22050;

    setupUi();
    installWheelGuards();

    connect(m_playbackTimer, &QTimer::timeout, this, &AudioTrimDialog::updatePreviewTimer);
    if (!m_filePath.isEmpty()) {
        loadAudioFile(m_filePath);
    } else {
        applyPreviewFilters();
    }
}

AudioTrimDialog::~AudioTrimDialog()
{
    stopPreview();
    if (m_previewMpv) {
        mpv_terminate_destroy(m_previewMpv);
        m_previewMpv = nullptr;
    }
}

void AudioTrimDialog::loadAudioFile(const QString &audioFilePath)
{
    stopPreview();
    m_filePath = audioFilePath;
    if (m_filePath.isEmpty() || !QFileInfo::exists(m_filePath)) {
        return;
    }

    m_meta = AudioProcessor::readMetadata(m_filePath);
    m_startMs = 0;
    m_endMs = m_meta.durationMs > 0 ? m_meta.durationMs : 10000;

    // Decode PCM once (capped at 360s) and derive the 260 waveform peaks directly in C++
    // for standard-length tracks, eliminating a redundant second full-file ffmpeg decode.
    m_pcmData = AudioProcessor::extractPcmData(m_filePath, m_pcmSampleRate, 360);

    if (m_waveform) {
        constexpr int kNumBars = 2400;
        QVector<float> peaks;
        if (!m_pcmData.isEmpty() && (m_meta.durationMs <= 0 || m_meta.durationMs <= 360000)) {
            peaks.resize(kNumBars);
            const int totalSamples = m_pcmData.size();
            float globalMax = 0.01f;
            for (int i = 0; i < kNumBars; ++i) {
                const int start = static_cast<int>((static_cast<qint64>(i) * totalSamples) / kNumBars);
                const int end = std::max(start + 1,
                    static_cast<int>((static_cast<qint64>(i + 1) * totalSamples) / kNumBars));
                float bucketMax = 0.0f;
                for (int s = start; s < end && s < totalSamples; ++s) {
                    const float mag = std::abs(m_pcmData[s]);
                    if (mag > bucketMax) bucketMax = mag;
                }
                peaks[i] = bucketMax;
                if (bucketMax > globalMax) globalMax = bucketMax;
            }
            for (int i = 0; i < kNumBars; ++i) {
                peaks[i] = qBound(0.05f, peaks[i] / globalMax, 1.0f);
            }
        } else {
            // Fallback for very long tracks (> 6 min) or empty PCM extraction
            peaks = AudioProcessor::generateWaveformPeaks(m_filePath, 1200);
        }
        m_waveform->setPeaks(peaks);
        m_waveform->setSelection(m_startMs, m_endMs, m_meta.durationMs);
        m_waveform->setCurrentPlayPosition(0, m_meta.durationMs);
        m_waveform->resetZoom();
    }

    if (m_sliderSeekFilters) {
        m_sliderSeekFilters->blockSignals(true);
        m_sliderSeekFilters->setValue(0);
        m_sliderSeekFilters->blockSignals(false);
    }
    if (m_lblTimeFilters) {
        m_lblTimeFilters->setText(QString("00:00.0 / %1").arg(formatTime(m_meta.durationMs)));
    }

    if (m_btnAutoDetectSilence) {
        QSignalBlocker b(m_btnAutoDetectSilence);
        m_btnAutoDetectSilence->setChecked(false);
    }
    if (m_trimContextStack) {
        m_trimContextStack->setCurrentIndex(0);
    }
    if (m_autoSilenceTimer) {
        m_autoSilenceTimer->stop();
    }

    updateTimeLabels();
    m_restoringUndo = true;
    applyPreviewFilters();
    m_restoringUndo = false;

    m_undoStack.clear();
    m_undoStack.append(captureSnapshot());
    m_lastUndoTimer.invalidate();
}

void AudioTrimDialog::setCurrentTabIndex(int index)
{
    if (!m_tabWidget) return;
    if (index >= 0 && index < m_tabWidget->count()) {
        m_tabWidget->setCurrentIndex(index);
    }
    if (m_studioPreviewBar) {
        m_studioPreviewBar->setVisible(index > 0 && index < 4);
    }
    if (index == 4) {
        updateSummaryTab();
    }
}

int AudioTrimDialog::currentTabIndex() const
{
    return m_tabWidget ? m_tabWidget->currentIndex() : 0;
}

void AudioTrimDialog::stopStudioPreview()
{
    stopPreview();
}

void AudioTrimDialog::refreshTheme()
{
    applyTheme();
}

void AudioTrimDialog::installWheelGuards()
{
    const auto combos = findChildren<QComboBox *>();
    for (QComboBox *cb : combos) {
        cb->setFocusPolicy(Qt::StrongFocus);
        cb->installEventFilter(this);
    }
    const auto spins = findChildren<QAbstractSpinBox *>();
    for (QAbstractSpinBox *sb : spins) {
        sb->setFocusPolicy(Qt::StrongFocus);
        sb->installEventFilter(this);
    }
}

bool AudioTrimDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Wheel) {
        if (auto *cb = qobject_cast<QComboBox *>(watched)) {
            if (!cb->view() || !cb->view()->isVisible()) {
                event->ignore();
                return true;
            }
        } else if (auto *sb = qobject_cast<QAbstractSpinBox *>(watched)) {
            if (!sb->hasFocus()) {
                event->ignore();
                return true;
            }
        }
    }
    return FramelessDialog::eventFilter(watched, event);
}

void AudioTrimDialog::setupUi()
{
    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setContentsMargins(4, 2, 4, 2);
    mainLayout->setSpacing(6);

    // 1. Shared Minimal Studio Preview Bar (visible on Filters, Channels/Pitch, and Equalizer tabs)
    m_studioPreviewBar = new QWidget(this);
    QHBoxLayout *playBar = new QHBoxLayout(m_studioPreviewBar);
    playBar->setContentsMargins(6, 2, 10, 2);
    playBar->setSpacing(8);

    m_btnPlayFilters = new QPushButton(tr("Play Preview"), m_studioPreviewBar);
    m_btnPlayFilters->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Play, Qt::white, 15));
    m_btnPlayFilters->setIconSize(QSize(15, 15));
    m_btnPlayFilters->setCursor(Qt::PointingHandCursor);
    m_btnPlayFilters->setMinimumWidth(120);
    m_btnPlayFilters->setStyleSheet(
        "QPushButton {"
        "   background-color: #0284c7;"
        "   color: #ffffff;"
        "   font-weight: bold;"
        "   padding: 5px 12px;"
        "   border-radius: 6px;"
        "   border: 1px solid #0369a1;"
        "}"
        "QPushButton:hover { background-color: #0369a1; }"
    );
    connect(m_btnPlayFilters, &QPushButton::clicked, this, &AudioTrimDialog::onPlayFiltersClicked);
    playBar->addWidget(m_btnPlayFilters);

    m_btnBypass = new QPushButton(tr("🎧 A/B Bypass (Compare Original)"), m_studioPreviewBar);
    m_btnBypass->setCheckable(true);
    m_btnBypass->setCursor(Qt::PointingHandCursor);
    m_btnBypass->setMinimumWidth(200);
    m_btnBypass->setToolTip(tr("Temporarily disable all active filters and equalizer to compare with original audio in real-time."));
    m_btnBypass->setStyleSheet(
        "QPushButton {"
        "   background-color: #282c32;"
        "   color: #eff0f1;"
        "   font-weight: bold;"
        "   padding: 5px 12px;"
        "   border-radius: 6px;"
        "   border: 1px solid #475569;"
        "}"
        "QPushButton:hover { background-color: #353b44; }"
        "QPushButton:checked {"
        "   background-color: #eab308;"
        "   color: #000000;"
        "   border: 1px solid #ca8a04;"
        "}"
    );
    connect(m_btnBypass, &QPushButton::toggled, this, &AudioTrimDialog::onBypassToggled);
    playBar->addWidget(m_btnBypass);

    m_sliderSeekFilters = new QSlider(Qt::Horizontal, m_studioPreviewBar);
    m_sliderSeekFilters->setRange(0, 1000);
    m_sliderSeekFilters->setValue(0);
    connect(m_sliderSeekFilters, &QSlider::sliderMoved, this, &AudioTrimDialog::onFiltersSeek);
    playBar->addWidget(m_sliderSeekFilters, 1);

    m_lblTimeFilters = new QLabel(QString("00:00.0 / %1").arg(formatTime(m_meta.durationMs)), m_studioPreviewBar);
    m_lblTimeFilters->setStyleSheet("font-family: monospace; font-size: 12px; font-weight: bold;");
    m_lblTimeFilters->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_lblTimeFilters->setMinimumWidth(128);
    m_lblTimeFilters->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    playBar->addWidget(m_lblTimeFilters);

    m_studioPreviewBar->setVisible(false); // Hidden on Tab 0 (Trim), shown on Tabs 1..3
    mainLayout->addWidget(m_studioPreviewBar);

    // 3. Five-Tab Suite: Trimming, Acoustic Restoration, Channels & Pitch/Tempo, Equalizer, Summary
    m_tabWidget = new QTabWidget(this);
    m_tabWidget->addTab(createTrimTab(), tr("✂️ Audio Trimming"));
    m_tabWidget->addTab(createFiltersTab(), tr("🎛️ Filters && Noise Reduction"));
    m_tabWidget->addTab(createDspTab(), tr("🔊 Channels, Pitch && Tempo"));
    m_tabWidget->addTab(createEqualizerTab(), tr("🎚️ Track Equalizer"));
    m_tabWidget->addTab(createSummaryTab(), tr("📋 Summary && Save"));
    if (m_isEmbedded && m_tabWidget->tabBar()) {
        m_tabWidget->tabBar()->hide();
    }
    connect(m_tabWidget, &QTabWidget::currentChanged, this, [this](int idx) {
        if (m_studioPreviewBar) {
            m_studioPreviewBar->setVisible(idx > 0 && idx < 4);
        }
        if (idx == 4) {
            updateSummaryTab();
        }
    });
    mainLayout->addWidget(m_tabWidget, 1);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setVisible(false);
    m_progressBar->setStyleSheet("QProgressBar { border-radius: 4px; height: 6px; text-align: center; } QProgressBar::chunk { background-color: #0284c7; border-radius: 4px; }");
    mainLayout->addWidget(m_progressBar);

    updateTimeLabels();
    updateSummaryTab();
}

QWidget *AudioTrimDialog::createTrimTab()
{
    QWidget *tab = new QWidget(this);
    QVBoxLayout *tabLayout = new QVBoxLayout(tab);
    tabLayout->setContentsMargins(10, 6, 10, 6);
    tabLayout->setSpacing(7);

    // 1. Compact Zoomable Waveform Visualizer + Scrollbar
    m_waveform = new WaveformWidget(tab);
    connect(m_waveform, &WaveformWidget::rangeSelected, this, &AudioTrimDialog::onRangeChangedFromWaveform);
    connect(m_waveform, &WaveformWidget::seekRequested, this, &AudioTrimDialog::onWaveformSeek);
    tabLayout->addWidget(m_waveform, 0);

    m_waveformScrollBar = new QScrollBar(Qt::Horizontal, tab);
    m_waveformScrollBar->setFixedHeight(10);
    m_waveformScrollBar->setVisible(false);
    connect(m_waveform, &WaveformWidget::viewRangeChanged, this, [this](qint64 viewStart, qint64 viewEnd, qint64 total) {
        if (!m_waveformScrollBar) return;
        const qint64 span = qMax<qint64>(1, viewEnd - viewStart);
        const bool zoomed = (span < total);
        m_waveformScrollBar->setVisible(zoomed);
        if (zoomed) {
            QSignalBlocker blocker(m_waveformScrollBar);
            m_waveformScrollBar->setRange(0, static_cast<int>(qMax<qint64>(0, total - span)));
            m_waveformScrollBar->setPageStep(static_cast<int>(span));
            m_waveformScrollBar->setValue(static_cast<int>(viewStart));
        }
    });
    connect(m_waveformScrollBar, &QScrollBar::valueChanged, this, [this](int val) {
        if (!m_waveform) return;
        const qint64 span = qMax<qint64>(1, m_waveform->viewEndMs() - m_waveform->viewStartMs());
        m_waveform->setViewRange(val, val + span);
    });
    tabLayout->addWidget(m_waveformScrollBar, 0);

    // 2. Selection Timestamps
    QHBoxLayout *timeLayout = new QHBoxLayout();
    m_lblStart = new QLabel(tab);
    m_lblEnd = new QLabel(tab);
    m_lblDuration = new QLabel(tab);
    m_lblStart->setStyleSheet("color: #10b981; font-weight: bold; font-size: 13px;");
    m_lblEnd->setStyleSheet("color: #f59e0b; font-weight: bold; font-size: 13px;");
    m_lblDuration->setStyleSheet("color: #0284c7; font-weight: bold; font-size: 13px;");
    timeLayout->addWidget(m_lblStart);
    timeLayout->addStretch();
    timeLayout->addWidget(m_lblDuration);
    timeLayout->addStretch();
    timeLayout->addWidget(m_lblEnd);
    tabLayout->addLayout(timeLayout);

    // 3. Quick Markers & Preview Controls
    QHBoxLayout *btnLayout = new QHBoxLayout();
    btnLayout->setSpacing(8);
    m_btnPlayPreview = new QPushButton(tr("Play"), tab);
    m_btnPlayPreview->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Play, Qt::white, 15));
    m_btnPlayPreview->setIconSize(QSize(15, 15));
    m_btnPlayPreview->setToolTip(tr("Play selected A-B loop range"));
    m_btnPlayPreview->setCursor(Qt::PointingHandCursor);
    m_btnPlayPreview->setStyleSheet(
        "QPushButton {"
        "   background-color: #0284c7;"
        "   color: #ffffff;"
        "   padding: 6px 14px;"
        "   font-size: 12px;"
        "   font-weight: bold;"
        "   border-radius: 6px;"
        "   border: 1px solid #0369a1;"
        "}"
        "QPushButton:hover { background-color: #0369a1; }"
    );
    connect(m_btnPlayPreview, &QPushButton::clicked, this, &AudioTrimDialog::onPlayPreviewClicked);

    m_btnSetStart = new QPushButton(tr("Start [A]"), tab);
    m_btnSetStart->setIcon(createTrimMarkerIcon(true, QColor("#10b981")));
    m_btnSetStart->setIconSize(QSize(14, 14));
    m_btnSetStart->setToolTip(tr("Set trim start point [A] to current playhead position"));
    m_btnSetStart->setCursor(Qt::PointingHandCursor);
    connect(m_btnSetStart, &QPushButton::clicked, this, &AudioTrimDialog::onSetStartCurrent);

    m_btnSetEnd = new QPushButton(tr("End [B]"), tab);
    m_btnSetEnd->setIcon(createTrimMarkerIcon(false, QColor("#f59e0b")));
    m_btnSetEnd->setIconSize(QSize(14, 14));
    m_btnSetEnd->setToolTip(tr("Set trim end point [B] to current playhead position"));
    m_btnSetEnd->setCursor(Qt::PointingHandCursor);
    connect(m_btnSetEnd, &QPushButton::clicked, this, &AudioTrimDialog::onSetEndCurrent);

    m_btnAutoDetectSilence = new QPushButton(tr("Auto-Silence"), tab);
    m_btnAutoDetectSilence->setCheckable(true);
    m_btnAutoDetectSilence->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Scissors, QColor("#94a3b8"), 15));
    m_btnAutoDetectSilence->setIconSize(QSize(15, 15));
    m_btnAutoDetectSilence->setCursor(Qt::PointingHandCursor);
    connect(m_btnAutoDetectSilence, &QPushButton::toggled, this, &AudioTrimDialog::setAutoSilencePanelOpen);
    updateAutoSilenceTooltip();

    m_btnSplitCue = new QPushButton(tr("Split CUE"), tab);
    m_btnSplitCue->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Playlist, QColor("#94a3b8"), 15));
    m_btnSplitCue->setIconSize(QSize(15, 15));
    m_btnSplitCue->setCursor(Qt::PointingHandCursor);
    m_btnSplitCue->setToolTip(tr("Automatically split audio into individual tracks using a CUE sheet file."));
    connect(m_btnSplitCue, &QPushButton::clicked, this, &AudioTrimDialog::onSplitCueClicked);

    m_btnZoomIn = new QPushButton(tab);
    m_btnZoomIn->setFixedSize(30, 30);
    m_btnZoomIn->setIconSize(QSize(16, 16));
    m_btnZoomIn->setCursor(Qt::PointingHandCursor);
    m_btnZoomIn->setToolTip(tr("Zoom in waveform (or mouse wheel up)"));
    connect(m_btnZoomIn, &QPushButton::clicked, this, [this]() {
        if (m_waveform) m_waveform->zoomIn();
    });

    m_btnZoomOut = new QPushButton(tab);
    m_btnZoomOut->setFixedSize(30, 30);
    m_btnZoomOut->setIconSize(QSize(16, 16));
    m_btnZoomOut->setCursor(Qt::PointingHandCursor);
    m_btnZoomOut->setToolTip(tr("Zoom out waveform (or mouse wheel down)"));
    connect(m_btnZoomOut, &QPushButton::clicked, this, [this]() {
        if (m_waveform) m_waveform->zoomOut();
    });

    m_btnZoomSelection = new QPushButton(tab);
    m_btnZoomSelection->setFixedSize(30, 30);
    m_btnZoomSelection->setIconSize(QSize(15, 15));
    m_btnZoomSelection->setCursor(Qt::PointingHandCursor);
    m_btnZoomSelection->setToolTip(tr("Zoom to selected range [A - B]"));
    connect(m_btnZoomSelection, &QPushButton::clicked, this, [this]() {
        if (m_waveform) m_waveform->zoomToSelection();
    });

    m_btnZoomReset = new QPushButton(tab);
    m_btnZoomReset->setFixedSize(30, 30);
    m_btnZoomReset->setIconSize(QSize(15, 15));
    m_btnZoomReset->setCursor(Qt::PointingHandCursor);
    m_btnZoomReset->setToolTip(tr("Reset waveform zoom to full track (100%)"));
    connect(m_btnZoomReset, &QPushButton::clicked, this, [this]() {
        if (m_waveform) m_waveform->resetZoom();
    });

    btnLayout->addWidget(m_btnPlayPreview);
    btnLayout->addWidget(m_btnSetStart);
    btnLayout->addWidget(m_btnSetEnd);
    btnLayout->addWidget(m_btnAutoDetectSilence);
    btnLayout->addWidget(m_btnSplitCue);
    btnLayout->addStretch();
    btnLayout->addWidget(m_btnZoomIn);
    btnLayout->addWidget(m_btnZoomOut);
    btnLayout->addWidget(m_btnZoomSelection);
    btnLayout->addWidget(m_btnZoomReset);
    tabLayout->addLayout(btnLayout);

    // 4. Contextual Bottom Panel: swaps cleanly between Fades (Page 0) and Auto-Silence (Page 1)
    m_trimContextStack = new QStackedWidget(tab);
    m_trimContextStack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    // Page 0: Trimming & Fades Options
    QGroupBox *grpTrim = new QGroupBox(tr("Trimming && Fades Options"), m_trimContextStack);
    QGridLayout *grid = new QGridLayout(grpTrim);
    grid->setContentsMargins(10, 8, 10, 8);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(6);

    QLabel *lblFadeIn = new QLabel(tr("Fade-In (sec):"), grpTrim);
    grid->addWidget(lblFadeIn, 0, 0);

    m_spinFadeIn = new QDoubleSpinBox(grpTrim);
    m_spinFadeIn->setRange(0.0, 10.0);
    m_spinFadeIn->setSingleStep(0.5);
    m_spinFadeIn->setValue(0.0);
    m_spinFadeIn->setFixedWidth(90);
    connect(m_spinFadeIn, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &AudioTrimDialog::onFilterChanged);
    grid->addWidget(m_spinFadeIn, 0, 1);

    QLabel *lblFadeOut = new QLabel(tr("Fade-Out (sec):"), grpTrim);
    grid->addWidget(lblFadeOut, 0, 2);

    m_spinFadeOut = new QDoubleSpinBox(grpTrim);
    m_spinFadeOut->setRange(0.0, 10.0);
    m_spinFadeOut->setSingleStep(0.5);
    m_spinFadeOut->setValue(0.0);
    m_spinFadeOut->setFixedWidth(90);
    connect(m_spinFadeOut, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &AudioTrimDialog::onFilterChanged);
    grid->addWidget(m_spinFadeOut, 0, 3);

    m_trimContextStack->addWidget(grpTrim);

    // Page 1: Contextual Auto-Silence Controls (replaces Fades while tuning edge silence threshold)
    QGroupBox *grpSilence = new QGroupBox(tr("Auto-Silence Settings"), m_trimContextStack);
    QHBoxLayout *silLayout = new QHBoxLayout(grpSilence);
    silLayout->setContentsMargins(10, 8, 10, 8);
    silLayout->setSpacing(10);

    silLayout->addWidget(new QLabel(tr("Silence Threshold:"), grpSilence));
    m_sliderSilenceDb = new QSlider(Qt::Horizontal, grpSilence);
    m_sliderSilenceDb->setRange(-70, -15);
    m_sliderSilenceDb->setValue(m_autoSilenceDb);
    m_sliderSilenceDb->setToolTip(tr("Noise floor threshold in dB (lower = gentler, preserves soft intros/outros)"));
    silLayout->addWidget(m_sliderSilenceDb, 1);

    m_lblSilenceDbVal = new QLabel(QString("%1 dB").arg(m_autoSilenceDb), grpSilence);
    m_lblSilenceDbVal->setFixedWidth(50);
    m_lblSilenceDbVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_lblSilenceDbVal->setStyleSheet("font-family: monospace; font-weight: bold;");
    silLayout->addWidget(m_lblSilenceDbVal);

    m_btnAutoSilenceDone = new QPushButton(tr("✓ Done"), grpSilence);
    m_btnAutoSilenceDone->setCursor(Qt::PointingHandCursor);
    m_btnAutoSilenceDone->setStyleSheet(
        "QPushButton { background-color: #0284c7; color: #ffffff; font-weight: bold; padding: 5px 12px; border-radius: 6px; border: 1px solid #0369a1; }"
        "QPushButton:hover { background-color: #0369a1; }"
    );
    connect(m_btnAutoSilenceDone, &QPushButton::clicked, this, [this]() {
        if (m_btnAutoDetectSilence) {
            m_btnAutoDetectSilence->setChecked(false);
        } else {
            setAutoSilencePanelOpen(false);
        }
    });
    silLayout->addWidget(m_btnAutoSilenceDone);

    m_trimContextStack->addWidget(grpSilence);
    m_trimContextStack->setCurrentIndex(0);

    m_autoSilenceTimer = new QTimer(this);
    m_autoSilenceTimer->setSingleShot(true);
    connect(m_autoSilenceTimer, &QTimer::timeout, this, &AudioTrimDialog::onAutoDetectSilenceClicked);

    connect(m_sliderSilenceDb, &QSlider::valueChanged, this, [this](int db) {
        m_autoSilenceDb = db;
        if (m_lblSilenceDbVal) m_lblSilenceDbVal->setText(QString("%1 dB").arg(db));
        updateAutoSilenceTooltip();
        scheduleAutoSilenceRun();
    });

    tabLayout->addWidget(m_trimContextStack);
    tabLayout->addStretch(1);

    return tab;
}

QWidget *AudioTrimDialog::createFiltersTab()
{
    QWidget *tab = new QWidget(this);
    QVBoxLayout *tabLayout = new QVBoxLayout(tab);
    tabLayout->setContentsMargins(8, 6, 8, 6);
    tabLayout->setSpacing(6);

    // 1. Acoustic Presets Header Bar
    QHBoxLayout *presetLayout = new QHBoxLayout();
    QLabel *lblPreset = new QLabel(tr("Acoustic Scenario Preset:"), tab);
    lblPreset->setStyleSheet("font-weight: bold; font-size: 12px;");
    presetLayout->addWidget(lblPreset);

    m_comboPresets = new QComboBox(tab);
    m_comboPresets->addItem(tr("No Filter (Original Audio)"), 0);
    m_comboPresets->addItem(tr("🚗 Traffic, Wind & Low Rumble (Cut < 110Hz)"), 1);
    m_comboPresets->addItem(tr("💨 PC Fan & Microphone Hiss (Adaptive FFT Denoise)"), 2);
    m_comboPresets->addItem(tr("⚡ Electrical Mains Hum (50Hz / 60Hz Notch)"), 3);
    m_comboPresets->addItem(tr("🎙️ Voice & Clear Podcast (Anti-rumble + Denoise + De-Esser + Gate)"), 4);
    m_comboPresets->addItem(tr("📻 Vinyl Restoration & Clean (De-Click + De-Hum + Denoise)"), 5);
    m_comboPresets->addItem(tr("🎚️ Manual & Custom Tuning..."), 6);
    connect(m_comboPresets, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &AudioTrimDialog::onPresetSelected);
    presetLayout->addWidget(m_comboPresets, 1);

    QPushButton *btnResetFilters = new QPushButton(tr("↺ Reset"), tab);
    btnResetFilters->setCursor(Qt::PointingHandCursor);
    btnResetFilters->setToolTip(tr("Reset all acoustic filters and restoration controls to Off"));
    connect(btnResetFilters, &QPushButton::clicked, this, &AudioTrimDialog::resetFilters);
    presetLayout->addWidget(btnResetFilters);
    tabLayout->addLayout(presetLayout);

    // 2. Interactive Spectrum Analyzer & Curve Widget
    m_spectrumWidget = new SpectrumWidget(tab);
    m_spectrumWidget->setFixedHeight(112);
    connect(m_spectrumWidget, &SpectrumWidget::lowCutChanged, this, [this](int hz) {
        if (m_sliderLowCut) m_sliderLowCut->setValue(hz);
    });
    connect(m_spectrumWidget, &SpectrumWidget::highCutChanged, this, [this](int hz) {
        if (m_sliderHighCut) m_sliderHighCut->setValue(hz);
    });
    connect(m_spectrumWidget, &SpectrumWidget::voiceParamChanged, this, [this](int freq, double gain) {
        if (m_chkVoiceEnhance) m_chkVoiceEnhance->setChecked(true);
        if (m_sliderVoiceFreq) m_sliderVoiceFreq->setValue(freq);
        if (m_sliderVoiceGain) m_sliderVoiceGain->setValue(static_cast<int>(gain * 10));
    });
    connect(m_spectrumWidget, &SpectrumWidget::deessParamChanged, this, [this](int freq, double depth) {
        if (m_chkDeesser) m_chkDeesser->setChecked(true);
        if (m_sliderDeessFreq) m_sliderDeessFreq->setValue(freq);
        if (m_sliderDeessDepth) m_sliderDeessDepth->setValue(static_cast<int>(depth * 10));
    });
    tabLayout->addWidget(m_spectrumWidget);

    // 3. Acoustic Cleaning & Enhancement GroupBoxes (Side-by-side or neatly grouped)
    QHBoxLayout *groupsLayout = new QHBoxLayout();
    groupsLayout->setSpacing(8);

    // Left Box: Noise & Rumble Removal
    QGroupBox *grpNoise = new QGroupBox(tr("Noise, Rumble && Cutoff Filters"), tab);
    QGridLayout *gridNoise = new QGridLayout(grpNoise);
    gridNoise->setContentsMargins(10, 8, 10, 8);
    gridNoise->setHorizontalSpacing(8);
    gridNoise->setVerticalSpacing(4);
    gridNoise->setColumnStretch(1, 1);

    QLabel *lblLowCut = new QLabel(tr("Low-Cut (High-Pass):"), grpNoise);
    gridNoise->addWidget(lblLowCut, 0, 0);

    m_sliderLowCut = new QSlider(Qt::Horizontal, grpNoise);
    m_sliderLowCut->setRange(0, 500);
    m_sliderLowCut->setValue(0);
    connect(m_sliderLowCut, &QSlider::valueChanged, this, &AudioTrimDialog::onManualControlChanged);
    gridNoise->addWidget(m_sliderLowCut, 0, 1);

    m_lblLowCutVal = new QLabel(tr("Off"), grpNoise);
    m_lblLowCutVal->setMinimumWidth(68);
    m_lblLowCutVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    gridNoise->addWidget(m_lblLowCutVal, 0, 2);

    QLabel *lblHighCut = new QLabel(tr("High-Cut (Low-Pass):"), grpNoise);
    gridNoise->addWidget(lblHighCut, 1, 0);

    m_sliderHighCut = new QSlider(Qt::Horizontal, grpNoise);
    m_sliderHighCut->setRange(4000, 20000);
    m_sliderHighCut->setValue(20000);
    connect(m_sliderHighCut, &QSlider::valueChanged, this, &AudioTrimDialog::onManualControlChanged);
    gridNoise->addWidget(m_sliderHighCut, 1, 1);

    m_lblHighCutVal = new QLabel(tr("Off"), grpNoise);
    m_lblHighCutVal->setMinimumWidth(68);
    m_lblHighCutVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    gridNoise->addWidget(m_lblHighCutVal, 1, 2);

    QLabel *lblDenoise = new QLabel(tr("FFT Denoise:"), grpNoise);
    gridNoise->addWidget(lblDenoise, 2, 0);

    m_sliderDenoise = new QSlider(Qt::Horizontal, grpNoise);
    m_sliderDenoise->setRange(0, 25);
    m_sliderDenoise->setValue(0);
    connect(m_sliderDenoise, &QSlider::valueChanged, this, &AudioTrimDialog::onManualControlChanged);
    gridNoise->addWidget(m_sliderDenoise, 2, 1);

    m_lblDenoiseVal = new QLabel(tr("Off"), grpNoise);
    m_lblDenoiseVal->setMinimumWidth(68);
    m_lblDenoiseVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    gridNoise->addWidget(m_lblDenoiseVal, 2, 2);

    QLabel *lblDehum = new QLabel(tr("De-Hum Notch:"), grpNoise);
    lblDehum->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    gridNoise->addWidget(lblDehum, 3, 0);

    m_comboDehum = new QComboBox(grpNoise);
    m_comboDehum->addItem(tr("Disabled"), 0);
    m_comboDehum->addItem(tr("50 Hz (EU / Asia)"), 50);
    m_comboDehum->addItem(tr("60 Hz (US / Americas)"), 60);
    connect(m_comboDehum, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &AudioTrimDialog::onManualControlChanged);
    gridNoise->addWidget(m_comboDehum, 3, 1, 1, 2);

    m_chkDeclick = new QCheckBox(tr("Vinyl De-Clicker && De-Pop (Scratches && clicks)"), grpNoise);
    connect(m_chkDeclick, &QCheckBox::toggled, this, &AudioTrimDialog::onManualControlChanged);
    gridNoise->addWidget(m_chkDeclick, 4, 0, 1, 3);

    groupsLayout->addWidget(grpNoise, 1);

    // Right Box: Voice & Dynamics Enhancement
    QGroupBox *grpVoice = new QGroupBox(tr("Voice Clarity && Dynamics"), tab);
    QVBoxLayout *vboxVoice = new QVBoxLayout(grpVoice);
    vboxVoice->setContentsMargins(10, 8, 10, 8);
    vboxVoice->setSpacing(4);

    // Parametric Voice Presence
    QHBoxLayout *rowVoiceHdr = new QHBoxLayout();
    m_chkVoiceEnhance = new QCheckBox(tr("Voice Presence && Clarity"), grpVoice);
    connect(m_chkVoiceEnhance, &QCheckBox::toggled, this, &AudioTrimDialog::onManualControlChanged);
    rowVoiceHdr->addWidget(m_chkVoiceEnhance);

    m_lblVoiceVal = new QLabel("+3.5 dB @ 3.0 kHz", grpVoice);
    m_lblVoiceVal->setStyleSheet("font-size: 11px; color: #10b981; font-weight: bold;");
    rowVoiceHdr->addWidget(m_lblVoiceVal, 0, Qt::AlignRight);
    vboxVoice->addLayout(rowVoiceHdr);

    QHBoxLayout *rowVoiceSliders = new QHBoxLayout();
    rowVoiceSliders->addWidget(new QLabel(tr("Freq:"), grpVoice));
    m_sliderVoiceFreq = new QSlider(Qt::Horizontal, grpVoice);
    m_sliderVoiceFreq->setRange(1000, 5000);
    m_sliderVoiceFreq->setValue(3000);
    connect(m_sliderVoiceFreq, &QSlider::valueChanged, this, [this](int) {
        if (!m_updatingPresetUI && !m_restoringUndo && m_chkVoiceEnhance && !m_chkVoiceEnhance->isChecked()) {
            QSignalBlocker b(m_chkVoiceEnhance);
            m_chkVoiceEnhance->setChecked(true);
        }
        onManualControlChanged();
    });
    rowVoiceSliders->addWidget(m_sliderVoiceFreq, 1);

    rowVoiceSliders->addWidget(new QLabel(tr("Gain:"), grpVoice));
    m_sliderVoiceGain = new QSlider(Qt::Horizontal, grpVoice);
    m_sliderVoiceGain->setRange(5, 120);
    m_sliderVoiceGain->setValue(35);
    connect(m_sliderVoiceGain, &QSlider::valueChanged, this, [this](int) {
        if (!m_updatingPresetUI && !m_restoringUndo && m_chkVoiceEnhance && !m_chkVoiceEnhance->isChecked()) {
            QSignalBlocker b(m_chkVoiceEnhance);
            m_chkVoiceEnhance->setChecked(true);
        }
        onManualControlChanged();
    });
    rowVoiceSliders->addWidget(m_sliderVoiceGain, 1);
    vboxVoice->addLayout(rowVoiceSliders);

    // Parametric De-Esser
    QHBoxLayout *rowDeessHdr = new QHBoxLayout();
    m_chkDeesser = new QCheckBox(tr("De-Esser (Harsh Sibilance Dip)"), grpVoice);
    connect(m_chkDeesser, &QCheckBox::toggled, this, &AudioTrimDialog::onManualControlChanged);
    rowDeessHdr->addWidget(m_chkDeesser);

    m_lblDeessVal = new QLabel("-6.0 dB @ 6.5 kHz", grpVoice);
    m_lblDeessVal->setStyleSheet("font-size: 11px; color: #f59e0b; font-weight: bold;");
    rowDeessHdr->addWidget(m_lblDeessVal, 0, Qt::AlignRight);
    vboxVoice->addLayout(rowDeessHdr);

    QHBoxLayout *rowDeessSliders = new QHBoxLayout();
    rowDeessSliders->addWidget(new QLabel(tr("Freq:"), grpVoice));
    m_sliderDeessFreq = new QSlider(Qt::Horizontal, grpVoice);
    m_sliderDeessFreq->setRange(4000, 10000);
    m_sliderDeessFreq->setValue(6500);
    connect(m_sliderDeessFreq, &QSlider::valueChanged, this, [this](int) {
        if (!m_updatingPresetUI && !m_restoringUndo && m_chkDeesser && !m_chkDeesser->isChecked()) {
            QSignalBlocker b(m_chkDeesser);
            m_chkDeesser->setChecked(true);
        }
        onManualControlChanged();
    });
    rowDeessSliders->addWidget(m_sliderDeessFreq, 1);

    rowDeessSliders->addWidget(new QLabel(tr("Cut:"), grpVoice));
    m_sliderDeessDepth = new QSlider(Qt::Horizontal, grpVoice);
    m_sliderDeessDepth->setRange(-180, -10);
    m_sliderDeessDepth->setValue(-60);
    connect(m_sliderDeessDepth, &QSlider::valueChanged, this, [this](int) {
        if (!m_updatingPresetUI && !m_restoringUndo && m_chkDeesser && !m_chkDeesser->isChecked()) {
            QSignalBlocker b(m_chkDeesser);
            m_chkDeesser->setChecked(true);
        }
        onManualControlChanged();
    });
    rowDeessSliders->addWidget(m_sliderDeessDepth, 1);
    vboxVoice->addLayout(rowDeessSliders);

    m_chkNoiseGate = new QCheckBox(tr("Noise Gate (Mute background hiss during pauses)"), grpVoice);
    connect(m_chkNoiseGate, &QCheckBox::toggled, this, &AudioTrimDialog::onManualControlChanged);
    vboxVoice->addWidget(m_chkNoiseGate);

    m_chkNormalize = new QCheckBox(tr("Loudness Normalization (Broadcast EBU R128)"), grpVoice);
    connect(m_chkNormalize, &QCheckBox::toggled, this, &AudioTrimDialog::onManualControlChanged);
    vboxVoice->addWidget(m_chkNormalize);

    vboxVoice->addStretch();
    groupsLayout->addWidget(grpVoice, 1);

    tabLayout->addLayout(groupsLayout);

    return tab;
}

QWidget *AudioTrimDialog::createEqualizerTab()
{
    QWidget *tab = new QWidget(this);
    QVBoxLayout *tabLayout = new QVBoxLayout(tab);
    tabLayout->setContentsMargins(6, 4, 6, 4);

    m_equalizerWidget = new EqualizerWidget(tab);
    connect(m_equalizerWidget, &EqualizerWidget::configurationChanged, this, [this](const EqualizerPreset &, bool) {
        onFilterChanged();
    });
    tabLayout->addWidget(m_equalizerWidget);

    return tab;
}

QWidget *AudioTrimDialog::createDspTab()
{
    QWidget *tab = new QWidget(this);
    QVBoxLayout *tabLayout = new QVBoxLayout(tab);
    tabLayout->setContentsMargins(16, 14, 16, 14);
    tabLayout->setSpacing(14);

    // 1. Channel Management & Spatiality Group
    QGroupBox *grpChannels = new QGroupBox(tr("Channel Management && Spatiality"), tab);
    QVBoxLayout *channelsLayout = new QVBoxLayout(grpChannels);
    channelsLayout->setSpacing(10);

    QHBoxLayout *rowChannel = new QHBoxLayout();
    QLabel *lblChannelMode = new QLabel(tr("Channel Mode:"), grpChannels);
    lblChannelMode->setStyleSheet("font-weight: bold;");
    rowChannel->addWidget(lblChannelMode);

    m_comboChannels = new QComboBox(grpChannels);
    m_comboChannels->addItem(tr("Original (Stereo / Multichannel)"), static_cast<int>(ChannelMode::Original));
    m_comboChannels->addItem(tr("Stereo ➔ Mono (Balanced Downmix)"), static_cast<int>(ChannelMode::StereoToMono));
    m_comboChannels->addItem(tr("Swap Channels (L ⇄ R)"), static_cast<int>(ChannelMode::SwapChannels));
    m_comboChannels->addItem(tr("Left Channel Only (L) on both sides"), static_cast<int>(ChannelMode::LeftOnly));
    m_comboChannels->addItem(tr("Right Channel Only (R) on both sides"), static_cast<int>(ChannelMode::RightOnly));
    m_comboChannels->addItem(tr("🎤 Vocal Remover / Karaoke (Center Channel Cancellation)"), static_cast<int>(ChannelMode::VocalRemover));
    connect(m_comboChannels, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &AudioTrimDialog::onFilterChanged);
    rowChannel->addWidget(m_comboChannels, 1);
    channelsLayout->addLayout(rowChannel);

    tabLayout->addWidget(grpChannels);

    // 2. Pitch Shift & Time Stretch Group
    QGroupBox *grpPitchTempo = new QGroupBox(tr("Pitch Shift && Time Stretch"), tab);
    QGridLayout *pitchGrid = new QGridLayout(grpPitchTempo);
    pitchGrid->setHorizontalSpacing(14);
    pitchGrid->setVerticalSpacing(12);

    // Pitch Shift
    QLabel *lblPitch = new QLabel(tr("Pitch Shift:"), grpPitchTempo);
    lblPitch->setStyleSheet("font-weight: bold;");
    pitchGrid->addWidget(lblPitch, 0, 0);

    m_sliderPitch = new QSlider(Qt::Horizontal, grpPitchTempo);
    m_sliderPitch->setRange(-12, 12);
    m_sliderPitch->setValue(0);
    m_sliderPitch->setTickInterval(1);
    m_sliderPitch->setTickPosition(QSlider::TicksBelow);
    pitchGrid->addWidget(m_sliderPitch, 0, 1);

    m_lblPitchVal = new QLabel(tr("0 semitones (Original)"), grpPitchTempo);
    m_lblPitchVal->setFixedWidth(160);
    pitchGrid->addWidget(m_lblPitchVal, 0, 2);

    m_btnResetPitch = new QPushButton(tr("Reset"), grpPitchTempo);
    connect(m_btnResetPitch, &QPushButton::clicked, this, &AudioTrimDialog::onResetPitchClicked);
    pitchGrid->addWidget(m_btnResetPitch, 0, 3);

    connect(m_sliderPitch, &QSlider::valueChanged, this, [this](int val) {
        if (val == 0) {
            m_lblPitchVal->setText(tr("0 semitones (Original)"));
        } else if (val > 0) {
            m_lblPitchVal->setText(QString("+%1 %2").arg(val).arg(val == 1 ? tr("semitone") : tr("semitones")));
        } else {
            m_lblPitchVal->setText(QString("%1 %2").arg(val).arg(val == -1 ? tr("semitone") : tr("semitones")));
        }
        onFilterChanged();
    });

    // Time Stretch / Speed
    QLabel *lblSpeed = new QLabel(tr("Time Stretch (Speed):"), grpPitchTempo);
    lblSpeed->setStyleSheet("font-weight: bold;");
    pitchGrid->addWidget(lblSpeed, 1, 0);

    m_sliderSpeed = new QSlider(Qt::Horizontal, grpPitchTempo);
    m_sliderSpeed->setRange(50, 200); // 0.50x to 2.00x
    m_sliderSpeed->setValue(100);
    m_sliderSpeed->setTickInterval(25);
    m_sliderSpeed->setTickPosition(QSlider::TicksBelow);
    pitchGrid->addWidget(m_sliderSpeed, 1, 1);

    m_lblSpeedVal = new QLabel(tr("1.00x (Original)"), grpPitchTempo);
    m_lblSpeedVal->setFixedWidth(160);
    pitchGrid->addWidget(m_lblSpeedVal, 1, 2);

    m_btnResetSpeed = new QPushButton(tr("Reset"), grpPitchTempo);
    connect(m_btnResetSpeed, &QPushButton::clicked, this, &AudioTrimDialog::onResetSpeedClicked);
    pitchGrid->addWidget(m_btnResetSpeed, 1, 3);

    connect(m_sliderSpeed, &QSlider::valueChanged, this, [this](int val) {
        double factor = val / 100.0;
        m_lblSpeedVal->setText(QString("%1x %2").arg(QString::number(factor, 'f', 2), (val == 100 ? tr("(Original)") : QString())));
        onFilterChanged();
    });

    // Reverse checkbox
    m_chkReverse = new QCheckBox(tr("🔄 Reverse Audio Playback"), grpPitchTempo);
    connect(m_chkReverse, &QCheckBox::toggled, this, &AudioTrimDialog::onFilterChanged);
    pitchGrid->addWidget(m_chkReverse, 2, 0, 1, 4);

    // Remove Silence checkbox + contextual threshold/duration controls for internal pauses
    m_chkRemoveSilence = new QCheckBox(tr("✂️ Auto Silence Removal (Trim long gaps between sounds)"), grpPitchTempo);
    pitchGrid->addWidget(m_chkRemoveSilence, 3, 0, 1, 4);

    m_removeSilenceOptsWidget = new QWidget(grpPitchTempo);
    QHBoxLayout *gapLayout = new QHBoxLayout(m_removeSilenceOptsWidget);
    gapLayout->setContentsMargins(24, 2, 0, 2);
    gapLayout->setSpacing(10);

    gapLayout->addWidget(new QLabel(tr("Threshold:"), m_removeSilenceOptsWidget));
    m_sliderGapSilenceDb = new QSlider(Qt::Horizontal, m_removeSilenceOptsWidget);
    m_sliderGapSilenceDb->setRange(-70, -15);
    m_sliderGapSilenceDb->setValue(-50);
    m_sliderGapSilenceDb->setToolTip(tr("Noise floor threshold in dB below which audio is treated as silence"));
    gapLayout->addWidget(m_sliderGapSilenceDb, 1);

    m_lblGapSilenceDbVal = new QLabel(QStringLiteral("-50 dB"), m_removeSilenceOptsWidget);
    m_lblGapSilenceDbVal->setFixedWidth(50);
    m_lblGapSilenceDbVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_lblGapSilenceDbVal->setStyleSheet("font-family: monospace; font-weight: bold;");
    gapLayout->addWidget(m_lblGapSilenceDbVal);

    gapLayout->addWidget(new QLabel(tr("Min Pause:"), m_removeSilenceOptsWidget));
    m_spinGapSilenceSec = new QDoubleSpinBox(m_removeSilenceOptsWidget);
    m_spinGapSilenceSec->setRange(0.1, 5.0);
    m_spinGapSilenceSec->setSingleStep(0.1);
    m_spinGapSilenceSec->setDecimals(1);
    m_spinGapSilenceSec->setSuffix(tr(" s"));
    m_spinGapSilenceSec->setValue(0.5);
    m_spinGapSilenceSec->setFixedWidth(80);
    m_spinGapSilenceSec->setToolTip(tr("Minimum duration of internal pauses to cut out"));
    gapLayout->addWidget(m_spinGapSilenceSec);

    m_removeSilenceOptsWidget->setVisible(false);
    pitchGrid->addWidget(m_removeSilenceOptsWidget, 4, 0, 1, 4);

    connect(m_chkRemoveSilence, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_removeSilenceOptsWidget) m_removeSilenceOptsWidget->setVisible(checked);
        onFilterChanged();
    });
    connect(m_sliderGapSilenceDb, &QSlider::valueChanged, this, [this](int db) {
        if (m_lblGapSilenceDbVal) m_lblGapSilenceDbVal->setText(QString("%1 dB").arg(db));
        onFilterChanged();
    });
    connect(m_spinGapSilenceSec, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double) {
        onFilterChanged();
    });

    tabLayout->addWidget(grpPitchTempo);
    tabLayout->addStretch();

    return tab;
}

QWidget *AudioTrimDialog::createSummaryTab()
{
    QWidget *tab = new QWidget(this);
    QVBoxLayout *tabLayout = new QVBoxLayout(tab);
    tabLayout->setContentsMargins(28, 20, 28, 20);
    tabLayout->setSpacing(16);

    ThemePreset pr = ThemeManager::currentPreset();
    bool isDarkPr = (pr == ThemePreset::DarkSlate || pr == ThemePreset::BreezeDark);

    // 1. Status Banner Card
    m_cardSummaryStatus = new QFrame(tab);
    m_cardSummaryStatus->setObjectName("SummaryStatusCard");
    m_cardSummaryStatus->setMinimumHeight(68);
    QHBoxLayout *bannerLayout = new QHBoxLayout(m_cardSummaryStatus);
    bannerLayout->setContentsMargins(18, 12, 18, 12);
    bannerLayout->setSpacing(14);

    m_lblSummaryIcon = new QLabel("⚡", m_cardSummaryStatus);
    m_lblSummaryIcon->setStyleSheet("font-size: 26px;");
    bannerLayout->addWidget(m_lblSummaryIcon);

    QVBoxLayout *bannerTextLayout = new QVBoxLayout();
    bannerTextLayout->setSpacing(2);
    m_lblSummaryTitle = new QLabel(tr("Ready for Instant Lossless Trim"), m_cardSummaryStatus);
    m_lblSummaryTitle->setStyleSheet(QString("font-size: 14px; font-weight: bold; color: %1;").arg(isDarkPr ? "#f1f5f9" : "#1e293b"));
    m_lblSummaryDesc = new QLabel(tr("Audio stream will be copied directly in ~0.1s without re-encoding, preserving 100% original quality."), m_cardSummaryStatus);
    m_lblSummaryDesc->setStyleSheet(QString("font-size: 11.5px; color: %1;").arg(isDarkPr ? "#94a3b8" : "#64748b"));
    m_lblSummaryDesc->setWordWrap(true);
    bannerTextLayout->addWidget(m_lblSummaryTitle);
    bannerTextLayout->addWidget(m_lblSummaryDesc);
    bannerLayout->addLayout(bannerTextLayout, 1);

    m_btnSummaryResetAll = new QPushButton(tr("🔄 Reset All Changes"), m_cardSummaryStatus);
    m_btnSummaryResetAll->setCursor(Qt::PointingHandCursor);
    m_btnSummaryResetAll->setToolTip(tr("Discard all trimming, audio filters, DSP, and equalizer adjustments"));
    m_btnSummaryResetAll->setStyleSheet(
        "QPushButton {"
        "   background-color: rgba(239, 68, 68, 0.12);"
        "   color: #ef4444;"
        "   border: 1px solid rgba(239, 68, 68, 0.3);"
        "   border-radius: 6px;"
        "   padding: 6px 14px;"
        "   font-size: 12px;"
        "   font-weight: 600;"
        "}"
        "QPushButton:hover {"
        "   background-color: rgba(239, 68, 68, 0.22);"
        "}"
        "QPushButton:disabled {"
        "   opacity: 0.4;"
        "}"
    );
    connect(m_btnSummaryResetAll, &QPushButton::clicked, this, &AudioTrimDialog::resetAll);
    bannerLayout->addWidget(m_btnSummaryResetAll);

    tabLayout->addWidget(m_cardSummaryStatus);

    // 2. Active Modifications Inspection Box
    QGroupBox *grpChanges = new QGroupBox(tr("Active Modifications Inspection"), tab);
    QVBoxLayout *changesLayout = new QVBoxLayout(grpChanges);
    changesLayout->setContentsMargins(14, 16, 14, 14);
    changesLayout->setSpacing(10);

    auto makeRow = [tab](const QString &icon, QLabel *&textLbl, QPushButton *&btn, const QString &btnText, const QString &tooltip) -> QFrame * {
        QFrame *row = new QFrame(tab);
        row->setStyleSheet("QFrame { background: rgba(128, 128, 128, 0.08); border-radius: 6px; padding: 2px 6px; }");
        QHBoxLayout *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(8, 6, 8, 6);
        rowLayout->setSpacing(10);

        QLabel *iconLbl = new QLabel(icon, row);
        iconLbl->setStyleSheet("font-size: 16px;");
        rowLayout->addWidget(iconLbl);

        textLbl = new QLabel(row);
        textLbl->setStyleSheet("font-size: 12.5px; font-weight: 500;");
        textLbl->setWordWrap(true);
        rowLayout->addWidget(textLbl, 1);

        btn = new QPushButton(btnText, row);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(tooltip);
        btn->setStyleSheet(
            "QPushButton {"
            "   background: rgba(255, 255, 255, 0.08);"
            "   border: 1px solid rgba(128, 128, 128, 0.2);"
            "   border-radius: 4px;"
            "   padding: 3px 10px;"
            "   font-size: 11.5px;"
            "}"
            "QPushButton:hover {"
            "   background: rgba(239, 68, 68, 0.15);"
            "   color: #ef4444;"
            "   border-color: rgba(239, 68, 68, 0.35);"
            "}"
        );
        rowLayout->addWidget(btn);
        return row;
    };

    m_rowSummaryTrim = makeRow("✂️", m_lblSummaryTrimText, m_btnSummaryResetTrim, tr("✕ Reset Trim"), tr("Reset selection to full track duration and remove fades"));
    connect(m_btnSummaryResetTrim, &QPushButton::clicked, this, &AudioTrimDialog::resetTrim);
    changesLayout->addWidget(m_rowSummaryTrim);

    m_rowSummaryFilters = makeRow("🎛️", m_lblSummaryFiltersText, m_btnSummaryResetFilters, tr("✕ Clear Filters"), tr("Turn off all acoustic and noise reduction filters"));
    connect(m_btnSummaryResetFilters, &QPushButton::clicked, this, &AudioTrimDialog::resetFilters);
    changesLayout->addWidget(m_rowSummaryFilters);

    m_rowSummaryDsp = makeRow("🔊", m_lblSummaryDspText, m_btnSummaryResetDsp, tr("✕ Reset DSP"), tr("Reset pitch shift, playback tempo, and channel matrix"));
    connect(m_btnSummaryResetDsp, &QPushButton::clicked, this, &AudioTrimDialog::resetDsp);
    changesLayout->addWidget(m_rowSummaryDsp);

    m_rowSummaryEq = makeRow("🎚️", m_lblSummaryEqText, m_btnSummaryResetEq, tr("✕ Flatten EQ"), tr("Reset all 10 equalizer bands to 0 dB flat"));
    connect(m_btnSummaryResetEq, &QPushButton::clicked, this, &AudioTrimDialog::resetEqualizer);
    changesLayout->addWidget(m_rowSummaryEq);

    m_lblSummaryNoChanges = new QLabel(tr("✅ All audio parameters are at default. The file will be saved without unintended modifications."), grpChanges);
    m_lblSummaryNoChanges->setStyleSheet("color: #10b981; font-size: 12.5px; font-weight: 500; padding: 12px 6px;");
    changesLayout->addWidget(m_lblSummaryNoChanges);

    tabLayout->addWidget(grpChanges);

    // 3. Export Card (Interactive Target Format, Bitrate & Sample Rate + Save buttons)
    QGroupBox *grpExport = new QGroupBox(tr("Target && Export"), tab);
    QVBoxLayout *exportLayout = new QVBoxLayout(grpExport);
    exportLayout->setContentsMargins(14, 14, 14, 12);
    exportLayout->setSpacing(10);

    QHBoxLayout *exportParamsRow = new QHBoxLayout();
    exportParamsRow->setSpacing(10);

    exportParamsRow->addWidget(new QLabel(tr("Format:"), grpExport));
    m_comboFormat = new QComboBox(grpExport);
    m_comboFormat->addItem(tr("Original (No Re-encode)"), QStringLiteral("copy"));
    m_comboFormat->addItem(QStringLiteral("MP3"), QStringLiteral("mp3"));
    m_comboFormat->addItem(QStringLiteral("FLAC (Lossless)"), QStringLiteral("flac"));
    m_comboFormat->addItem(QStringLiteral("WAV (PCM)"), QStringLiteral("wav"));
    m_comboFormat->addItem(QStringLiteral("AAC / M4A"), QStringLiteral("aac"));
    m_comboFormat->addItem(QStringLiteral("OGG Vorbis"), QStringLiteral("ogg"));
    m_comboFormat->addItem(QStringLiteral("Opus"), QStringLiteral("opus"));
    connect(m_comboFormat, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &AudioTrimDialog::onFormatChanged);
    exportParamsRow->addWidget(m_comboFormat, 1);

    exportParamsRow->addWidget(new QLabel(tr("Bitrate:"), grpExport));
    m_comboBitrate = new QComboBox(grpExport);
    connect(m_comboBitrate, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &AudioTrimDialog::onFilterChanged);
    exportParamsRow->addWidget(m_comboBitrate, 1);

    exportParamsRow->addWidget(new QLabel(tr("Sample Rate:"), grpExport));
    m_comboSampleRate = new QComboBox(grpExport);
    connect(m_comboSampleRate, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &AudioTrimDialog::onFilterChanged);
    exportParamsRow->addWidget(m_comboSampleRate, 1);

    exportLayout->addLayout(exportParamsRow);
    updateFormatOptions();

    QHBoxLayout *saveBtnLayout = new QHBoxLayout();
    saveBtnLayout->setSpacing(12);

    m_btnSummarySave = new QPushButton(tr("💾 Save Audio File As..."), grpExport);
    m_btnSummarySave->setCursor(Qt::PointingHandCursor);
    m_btnSummarySave->setStyleSheet(
        "QPushButton {"
        "   background-color: #0284c7;"
        "   color: #ffffff;"
        "   font-size: 13px;"
        "   font-weight: bold;"
        "   border-radius: 6px;"
        "   padding: 9px 20px;"
        "}"
        "QPushButton:hover {"
        "   background-color: #0369a1;"
        "}"
    );
    connect(m_btnSummarySave, &QPushButton::clicked, this, &AudioTrimDialog::onSaveClicked);
    saveBtnLayout->addWidget(m_btnSummarySave);

    m_btnSummaryOverwrite = new QPushButton(tr("⚠️ Overwrite Original File"), grpExport);
    m_btnSummaryOverwrite->setCursor(Qt::PointingHandCursor);
    m_btnSummaryOverwrite->setStyleSheet(
        "QPushButton {"
        "   background-color: rgba(245, 158, 11, 0.12);"
        "   color: #f59e0b;"
        "   border: 1px solid rgba(245, 158, 11, 0.35);"
        "   font-size: 13px;"
        "   font-weight: bold;"
        "   border-radius: 6px;"
        "   padding: 9px 18px;"
        "}"
        "QPushButton:hover {"
        "   background-color: rgba(245, 158, 11, 0.22);"
        "}"
    );
    connect(m_btnSummaryOverwrite, &QPushButton::clicked, this, &AudioTrimDialog::onOverwriteClicked);
    saveBtnLayout->addWidget(m_btnSummaryOverwrite);
    saveBtnLayout->addStretch();

    exportLayout->addLayout(saveBtnLayout);
    tabLayout->addWidget(grpExport);

    tabLayout->addStretch(1);
    return tab;
}

void AudioTrimDialog::updateSummaryTab()
{
    if (!m_cardSummaryStatus) return;

    bool trimActive = hasActiveTrim();
    bool filtersActive = hasActiveFilters();
    bool dspActive = hasActiveDsp();
    bool eqActive = hasActiveEq();
    bool anyActive = trimActive || filtersActive || dspActive || eqActive;

    if (m_btnSummaryResetAll) {
        m_btnSummaryResetAll->setEnabled(anyActive);
    }

    // Status Banner
    if (!filtersActive && !dspActive && !eqActive) {
        QString fmt = m_comboFormat ? m_comboFormat->currentData().toString() : "copy";
        if (fmt == "copy") {
            m_cardSummaryStatus->setStyleSheet("QFrame#SummaryStatusCard { background: rgba(16, 185, 129, 0.12); border: 1px solid rgba(16, 185, 129, 0.3); border-radius: 8px; }");
            m_lblSummaryIcon->setText("⚡");
            m_lblSummaryTitle->setText(tr("Ready for Instant Lossless Trim"));
            m_lblSummaryTitle->setStyleSheet("font-size: 14px; font-weight: bold; color: #10b981;");
            m_lblSummaryDesc->setText(tr("Audio stream will be copied directly in ~0.1s without re-encoding, preserving 100% original quality."));
        } else {
            m_cardSummaryStatus->setStyleSheet("QFrame#SummaryStatusCard { background: rgba(2, 132, 199, 0.12); border: 1px solid rgba(2, 132, 199, 0.3); border-radius: 8px; }");
            m_lblSummaryIcon->setText("🔄");
            m_lblSummaryTitle->setText(tr("Format Transcoding to %1").arg(fmt.toUpper()));
            m_lblSummaryTitle->setStyleSheet("font-size: 14px; font-weight: bold; color: #0284c7;");
            m_lblSummaryDesc->setText(tr("No filters active, but file format conversion requires transcoding."));
        }
    } else {
        m_cardSummaryStatus->setStyleSheet("QFrame#SummaryStatusCard { background: rgba(245, 158, 11, 0.12); border: 1px solid rgba(245, 158, 11, 0.3); border-radius: 8px; }");
        m_lblSummaryIcon->setText("🎛️");
        m_lblSummaryTitle->setText(tr("Audio Re-encoding Required"));
        m_lblSummaryTitle->setStyleSheet("font-size: 14px; font-weight: bold; color: #f59e0b;");
        m_lblSummaryDesc->setText(tr("Active acoustic filters, pitch shifts, or equalizer require decoding and re-encoding."));
    }

    // Trim row
    if (m_rowSummaryTrim) {
        m_rowSummaryTrim->setVisible(trimActive);
        if (trimActive) {
            QString txt = tr("Trimming: %1 to %2 (Duration: %3)")
                .arg(formatTime(m_startMs), formatTime(m_endMs), formatTime(m_endMs - m_startMs));
            if (m_spinFadeIn && m_spinFadeOut && (m_spinFadeIn->value() > 0.0 || m_spinFadeOut->value() > 0.0)) {
                txt += tr(" | Fades: In %1s, Out %2s").arg(m_spinFadeIn->value()).arg(m_spinFadeOut->value());
            }
            m_lblSummaryTrimText->setText(txt);
        }
    }

    // Filters row
    if (m_rowSummaryFilters) {
        m_rowSummaryFilters->setVisible(filtersActive);
        if (filtersActive) {
            QStringList fl;
            if (m_sliderLowCut && m_sliderLowCut->value() > 0) fl << tr("Low-Cut %1 Hz").arg(m_sliderLowCut->value());
            if (m_sliderHighCut && m_sliderHighCut->value() < 20000) fl << tr("High-Cut %1 Hz").arg(m_sliderHighCut->value());
            if (m_sliderDenoise && m_sliderDenoise->value() > 0) fl << tr("Denoise -%1 dB").arg(m_sliderDenoise->value());
            if (m_comboDehum && m_comboDehum->currentIndex() > 0) fl << tr("Dehum %1").arg(m_comboDehum->currentText());
            if (m_chkDeclick && m_chkDeclick->isChecked()) fl << tr("De-Click");
            if (m_chkDeesser && m_chkDeesser->isChecked()) fl << tr("De-Esser");
            if (m_chkVoiceEnhance && m_chkVoiceEnhance->isChecked()) fl << tr("Voice Enhancer");
            if (m_chkNormalize && m_chkNormalize->isChecked()) fl << tr("Loudness Normalization");
            if (m_chkNoiseGate && m_chkNoiseGate->isChecked()) fl << tr("Noise Gate");
            m_lblSummaryFiltersText->setText(tr("Filters: %1").arg(fl.join(", ")));
        }
    }

    // DSP row
    if (m_rowSummaryDsp) {
        m_rowSummaryDsp->setVisible(dspActive);
        if (dspActive) {
            QStringList dl;
            if (m_comboChannels && m_comboChannels->currentIndex() > 0) dl << m_comboChannels->currentText();
            if (m_sliderPitch && m_sliderPitch->value() != 0) dl << tr("Pitch %1%2 semitones").arg(m_sliderPitch->value() > 0 ? "+" : "").arg(m_sliderPitch->value());
            if (m_sliderSpeed && m_sliderSpeed->value() != 100) dl << tr("Speed %1%").arg(m_sliderSpeed->value());
            if (m_chkReverse && m_chkReverse->isChecked()) dl << tr("Reverse");
            if (m_chkRemoveSilence && m_chkRemoveSilence->isChecked()) dl << tr("Silence Removal");
            m_lblSummaryDspText->setText(tr("Channels & Pitch: %1").arg(dl.join(", ")));
        }
    }

    // EQ row
    if (m_rowSummaryEq) {
        m_rowSummaryEq->setVisible(eqActive);
        if (eqActive) {
            QString eqTxt = tr("Equalizer: Active processing");
            if (m_equalizerWidget) {
                EqualizerPreset p = m_equalizerWidget->currentPreset();
                if (!p.name.isEmpty()) {
                    eqTxt = tr("Equalizer: '%1'").arg(p.name);
                }
            }
            m_lblSummaryEqText->setText(eqTxt);
        }
    }

    if (m_lblSummaryNoChanges) {
        m_lblSummaryNoChanges->setVisible(!anyActive);
    }

    // Disable in-place overwrite when converting to a different container format
    if (m_btnSummaryOverwrite) {
        const bool isCopyFormat = (!m_comboFormat || m_comboFormat->currentData().toString() == QLatin1String("copy"));
        m_btnSummaryOverwrite->setEnabled(isCopyFormat);
        m_btnSummaryOverwrite->setToolTip(isCopyFormat
            ? tr("Replace the original audio file with the edited version")
            : tr("Use 'Save Audio File As...' when converting to a different format"));
    }
}

void AudioTrimDialog::onPresetSelected(int index)
{
    if (index == 6) {
        return; // Manual mode — keep user's current settings intact
    }

    m_updatingPresetUI = true;

    // Block individual control signals so MPV filter chain is rebuilt only once
    QSignalBlocker bLow(m_sliderLowCut), bHigh(m_sliderHighCut), bDen(m_sliderDenoise),
                   bHum(m_comboDehum), bDecl(m_chkDeclick), bDeess(m_chkDeesser),
                   bVoice(m_chkVoiceEnhance), bGate(m_chkNoiseGate), bNorm(m_chkNormalize),
                   bVF(m_sliderVoiceFreq), bVG(m_sliderVoiceGain),
                   bDF(m_sliderDeessFreq), bDD(m_sliderDeessDepth);

    // Baseline defaults shared by presets
    if (m_sliderHighCut) m_sliderHighCut->setValue(20000);
    if (m_chkNormalize) m_chkNormalize->setChecked(false);
    if (m_sliderVoiceFreq) m_sliderVoiceFreq->setValue(3000);
    if (m_sliderVoiceGain) m_sliderVoiceGain->setValue(35);
    if (m_sliderDeessFreq) m_sliderDeessFreq->setValue(6500);
    if (m_sliderDeessDepth) m_sliderDeessDepth->setValue(-60);

    switch (index) {
    case 0: // None
        m_sliderLowCut->setValue(0);
        m_sliderDenoise->setValue(0);
        m_comboDehum->setCurrentIndex(0);
        m_chkDeclick->setChecked(false);
        m_chkDeesser->setChecked(false);
        m_chkVoiceEnhance->setChecked(false);
        m_chkNoiseGate->setChecked(false);
        break;
    case 1: // Traffic, Wind & Low Rumble
        m_sliderLowCut->setValue(110);
        m_sliderDenoise->setValue(0);
        m_comboDehum->setCurrentIndex(0);
        m_chkDeclick->setChecked(false);
        m_chkDeesser->setChecked(false);
        m_chkVoiceEnhance->setChecked(false);
        m_chkNoiseGate->setChecked(false);
        break;
    case 2: // PC Fan & Microphone Hiss
        m_sliderLowCut->setValue(80);
        m_sliderDenoise->setValue(14);
        m_comboDehum->setCurrentIndex(0);
        m_chkDeclick->setChecked(false);
        m_chkDeesser->setChecked(false);
        m_chkVoiceEnhance->setChecked(false);
        m_chkNoiseGate->setChecked(false);
        break;
    case 3: // Electrical Mains Hum
        m_sliderLowCut->setValue(60);
        m_sliderDenoise->setValue(0);
        m_comboDehum->setCurrentIndex(1); // 50 Hz
        m_chkDeclick->setChecked(false);
        m_chkDeesser->setChecked(false);
        m_chkVoiceEnhance->setChecked(false);
        m_chkNoiseGate->setChecked(false);
        break;
    case 4: // Voice & Clear Podcast
        m_sliderLowCut->setValue(100);
        m_sliderDenoise->setValue(12);
        m_comboDehum->setCurrentIndex(1); // 50 Hz
        m_chkDeclick->setChecked(false);
        m_chkDeesser->setChecked(true);
        m_chkVoiceEnhance->setChecked(true);
        m_chkNoiseGate->setChecked(true);
        break;
    case 5: // Vinyl Restoration & Clean
        m_sliderLowCut->setValue(50);
        m_sliderDenoise->setValue(10);
        m_comboDehum->setCurrentIndex(1); // 50 Hz
        m_chkDeclick->setChecked(true);
        m_chkDeesser->setChecked(false);
        m_chkVoiceEnhance->setChecked(false);
        m_chkNoiseGate->setChecked(false);
        break;
    default:
        break;
    }

    m_lastUndoTimer.invalidate(); // Make each preset change a distinct Undo step
    onManualControlChanged();
    m_updatingPresetUI = false;
}

void AudioTrimDialog::onManualControlChanged()
{
    int lowCut = m_sliderLowCut ? m_sliderLowCut->value() : 0;
    if (m_lblLowCutVal) m_lblLowCutVal->setText(lowCut > 0 ? QString("%1 Hz").arg(lowCut) : tr("Off"));

    int highCut = m_sliderHighCut ? m_sliderHighCut->value() : 20000;
    if (m_lblHighCutVal) m_lblHighCutVal->setText((highCut > 0 && highCut < 20000) ? QString("%1 kHz").arg(highCut / 1000.0, 0, 'f', 1) : tr("Off"));

    int denoise = m_sliderDenoise ? m_sliderDenoise->value() : 0;
    if (m_lblDenoiseVal) m_lblDenoiseVal->setText(denoise > 0 ? QString("%1 dB").arg(denoise) : tr("Off"));

    int vFreq = m_sliderVoiceFreq ? m_sliderVoiceFreq->value() : 3000;
    double vGain = m_sliderVoiceGain ? (m_sliderVoiceGain->value() / 10.0) : 3.5;
    if (m_lblVoiceVal) m_lblVoiceVal->setText(QString("+%1 dB @ %2 kHz").arg(vGain, 0, 'f', 1).arg(vFreq / 1000.0, 0, 'f', 1));

    int dFreq = m_sliderDeessFreq ? m_sliderDeessFreq->value() : 6500;
    double dDepth = m_sliderDeessDepth ? (m_sliderDeessDepth->value() / 10.0) : -6.0;
    if (m_lblDeessVal) m_lblDeessVal->setText(QString("%1 dB @ %2 kHz").arg(dDepth, 0, 'f', 1).arg(dFreq / 1000.0, 0, 'f', 1));

    if (!m_updatingPresetUI && m_comboPresets) {
        m_comboPresets->blockSignals(true);
        m_comboPresets->setCurrentIndex(6); // Manual
        m_comboPresets->blockSignals(false);
    }

    applyPreviewFilters();
}

void AudioTrimDialog::onBypassToggled(bool checked)
{
    m_isBypassActive = checked;
    if (m_btnBypass) {
        m_btnBypass->setText(checked ? tr("⚡ BYPASS ACTIVE (Original Sound)") : tr("🎧 A/B Bypass (Compare Original)"));
    }
    applyPreviewFilters();
}

void AudioTrimDialog::onPlayFiltersClicked()
{
    if (m_isPreviewPlaying) {
        stopPreview();
    } else {
        startPreview();
    }
}

void AudioTrimDialog::onFiltersSeek(int val)
{
    if (m_meta.durationMs <= 0) return;
    const double frac = static_cast<double>(val) / 1000.0;
    const double sec = (frac * m_meta.durationMs) / 1000.0;
    if (m_lblTimeFilters) {
        m_lblTimeFilters->setText(QString("%1 / %2")
            .arg(formatTime(static_cast<qint64>(sec * 1000.0)), formatTime(m_meta.durationMs)));
    }
    if (m_previewMpv) {
        mpv_command_string(m_previewMpv, QString("seek %1 absolute").arg(sec).toUtf8().constData());
    }
}

void AudioTrimDialog::updateTimeLabels()
{
    m_lblStart->setText(tr("Start [A]: %1").arg(formatTime(m_startMs)));
    m_lblEnd->setText(tr("End [B]: %1").arg(formatTime(m_endMs)));
    qint64 diff = qMax<qint64>(0, m_endMs - m_startMs);
    m_lblDuration->setText(tr("Clip Duration: %1").arg(formatTime(diff)));
}

QString AudioTrimDialog::formatTime(qint64 ms) const
{
    qint64 totalSeconds = ms / 1000;
    qint64 minutes = totalSeconds / 60;
    qint64 seconds = totalSeconds % 60;
    qint64 milli = (ms % 1000) / 100;
    return QString("%1:%2.%3")
        .arg(minutes, 2, 10, QChar('0'))
        .arg(seconds, 2, 10, QChar('0'))
        .arg(milli);
}

void AudioTrimDialog::onRangeChangedFromWaveform(qint64 startMs, qint64 endMs)
{
    m_startMs = startMs;
    m_endMs = endMs;
    updateTimeLabels();
    if (m_isPreviewPlaying) {
        startPreview();
    } else {
        applyPreviewFilters();
    }
}

void AudioTrimDialog::onWaveformSeek(qint64 posMs)
{
    if (!m_previewMpv) return;

    // Clicking outside [A, B] lets the user audition freely without snapping back to A
    m_loopSelectionOnly = (posMs >= m_startMs && posMs <= m_endMs);

    if (m_isPreviewPlaying) {
        double sec = static_cast<double>(posMs) / 1000.0;
        mpv_command_string(m_previewMpv, QString("seek %1 absolute").arg(sec, 0, 'f', 3).toUtf8().constData());
        if (m_waveform) m_waveform->setCurrentPlayPosition(posMs, m_meta.durationMs);
    } else {
        startPreview(posMs);
    }
}

void AudioTrimDialog::onSetStartCurrent()
{
    if (m_previewMpv) {
        double pos = 0.0;
        mpv_get_property(m_previewMpv, "time-pos", MPV_FORMAT_DOUBLE, &pos);
        qint64 currentMs = static_cast<qint64>(pos * 1000.0);
        if (currentMs < m_endMs) {
            m_startMs = currentMs;
            m_waveform->setSelection(m_startMs, m_endMs, m_meta.durationMs);
            updateTimeLabels();
            applyPreviewFilters();
        }
    }
}

void AudioTrimDialog::onSetEndCurrent()
{
    if (m_previewMpv) {
        double pos = 0.0;
        mpv_get_property(m_previewMpv, "time-pos", MPV_FORMAT_DOUBLE, &pos);
        qint64 currentMs = static_cast<qint64>(pos * 1000.0);
        if (currentMs > m_startMs) {
            m_endMs = currentMs;
            m_waveform->setSelection(m_startMs, m_endMs, m_meta.durationMs);
            updateTimeLabels();
            applyPreviewFilters();
        }
    }
}

void AudioTrimDialog::onPlayPreviewClicked()
{
    if (m_isPreviewPlaying) {
        stopPreview();
    } else {
        startPreview();
    }
}

void AudioTrimDialog::applyPreviewFilters()
{
    if (!m_previewMpv) return;

    QStringList filters;
    double startSec = static_cast<double>(m_startMs) / 1000.0;
    double durationSec = (m_endMs > m_startMs) ? static_cast<double>(m_endMs - m_startMs) / 1000.0 : 0.0;
    double fadeIn = m_spinFadeIn ? m_spinFadeIn->value() : 0.0;
    double fadeOut = m_spinFadeOut ? m_spinFadeOut->value() : 0.0;

    if (fadeIn > 0.0) {
        filters << QString("lavfi=[afade=t=in:st=%1:d=%2]").arg(QString::number(startSec, 'f', 3), QString::number(fadeIn, 'f', 2));
    }
    if (fadeOut > 0.0 && durationSec > fadeOut) {
        double fadeStart = startSec + durationSec - fadeOut;
        filters << QString("lavfi=[afade=t=out:st=%1:d=%2]").arg(QString::number(fadeStart, 'f', 3), QString::number(fadeOut, 'f', 2));
    }

    int lowCut = m_sliderLowCut ? m_sliderLowCut->value() : 0;
    if (lowCut > 0) {
        filters << QString("lavfi=[highpass=f=%1]").arg(lowCut);
    }

    int highCut = m_sliderHighCut ? m_sliderHighCut->value() : 20000;
    if (highCut > 0 && highCut < 20000) {
        filters << QString("lavfi=[lowpass=f=%1]").arg(highCut);
    }

    int dehum = m_comboDehum ? m_comboDehum->currentData().toInt() : 0;
    if (dehum > 0) {
        filters << QString("lavfi=[bandreject=f=%1:w=5]").arg(dehum);
    }

    if (m_chkDeclick && m_chkDeclick->isChecked()) {
        filters << "lavfi=[adeclick=w=55:o=75:a=2:m=a]";
    }

    int denoise = m_sliderDenoise ? m_sliderDenoise->value() : 0;
    if (denoise > 0) {
        filters << QString("lavfi=[afftdn=nr=%1:nf=-25:tn=1]").arg(denoise);
    }

    int deessFreq = m_sliderDeessFreq ? m_sliderDeessFreq->value() : 6500;
    double deessDepth = m_sliderDeessDepth ? (m_sliderDeessDepth->value() / 10.0) : -6.0;
    if (m_chkDeesser && m_chkDeesser->isChecked()) {
        filters << QString("lavfi=[equalizer=f=%1:width_type=q:w=1.5:g=%2]").arg(deessFreq).arg(deessDepth, 0, 'f', 1);
    }

    if (m_chkNoiseGate && m_chkNoiseGate->isChecked()) {
        // FFmpeg agate expects linear 0..1 amplitude values (-35 dB ~= 0.0178, -40 dB = 0.01)
        filters << "lavfi=[agate=threshold=0.0178:ratio=3:range=0.01:attack=10:release=150]";
    }

    int voiceFreq = m_sliderVoiceFreq ? m_sliderVoiceFreq->value() : 3000;
    double voiceGain = m_sliderVoiceGain ? (m_sliderVoiceGain->value() / 10.0) : 3.5;
    if (m_chkVoiceEnhance && m_chkVoiceEnhance->isChecked()) {
        // Pure parametric vocal presence boost matching the interactive spectrum curve
        filters << QString("lavfi=[equalizer=f=%1:width_type=q:w=1:g=%2]").arg(voiceFreq).arg(voiceGain, 0, 'f', 1);
    }

    if (m_chkNormalize && m_chkNormalize->isChecked()) {
        filters << "lavfi=[loudnorm=I=-16:TP=-1.5:LRA=11]";
    }

    // Spatial & Channel Modes
    int chMode = m_comboChannels ? m_comboChannels->currentData().toInt() : 0;
    switch (static_cast<ChannelMode>(chMode)) {
    case ChannelMode::StereoToMono:
        filters << "lavfi=[pan=mono|c0=0.5*c0+0.5*c1]";
        break;
    case ChannelMode::SwapChannels:
        filters << "lavfi=[pan=stereo|c0=c1|c1=c0]";
        break;
    case ChannelMode::LeftOnly:
        filters << "lavfi=[pan=stereo|c0=c0|c1=c0]";
        break;
    case ChannelMode::RightOnly:
        filters << "lavfi=[pan=stereo|c0=c1|c1=c1]";
        break;
    case ChannelMode::VocalRemover:
        filters << "lavfi=[pan=stereo|c0=c0-c1|c1=c1-c0]";
        break;
    default:
        break;
    }

    // Pitch Shift in semitones
    int pitchSemitones = m_sliderPitch ? m_sliderPitch->value() : 0;
    if (pitchSemitones != 0) {
        double scale = std::pow(2.0, static_cast<double>(pitchSemitones) / 12.0);
        filters << QString("lavfi=[rubberband=pitch=%1]").arg(scale, 0, 'f', 4);
    }

    // Time Stretch / Speed
    int speedVal = m_sliderSpeed ? m_sliderSpeed->value() : 100;
    if (speedVal != 100) {
        double speed = std::clamp(speedVal / 100.0, 0.5, 2.0);
        filters << QString("lavfi=[atempo=%1]").arg(speed, 0, 'f', 2);
    }

    // Audio Reverse
    if (m_chkReverse && m_chkReverse->isChecked()) {
        filters << "lavfi=[areverse]";
    }

    // Intelligent internal silence removal (stop_periods=-1 trims ALL pauses, not just the first)
    if (m_chkRemoveSilence && m_chkRemoveSilence->isChecked()) {
        const int gapDb = m_sliderGapSilenceDb ? m_sliderGapSilenceDb->value() : -50;
        const double gapSec = m_spinGapSilenceSec ? m_spinGapSilenceSec->value() : 0.5;
        filters << QString("lavfi=[silenceremove=start_periods=1:start_duration=0.1:start_threshold=%1dB:stop_periods=-1:stop_duration=%2:stop_threshold=%1dB]")
                       .arg(gapDb).arg(gapSec, 0, 'f', 2);
    }

    // 10-Band Graphic Equalizer, Pre-Amp, Limiter, Stereo Width
    bool hasActiveEq = false;
    if (m_equalizerWidget && !m_equalizerWidget->isBypassed()) {
        const EqualizerPreset eq = m_equalizerWidget->currentPreset();
        if (std::abs(eq.preAmpDb) > 0.05 || std::abs(eq.stereoWidth - 1.0) > 0.01) {
            hasActiveEq = true;
        } else {
            for (double g : eq.bandGainsDb) {
                if (std::abs(g) > 0.05) {
                    hasActiveEq = true;
                    break;
                }
            }
        }
        if (hasActiveEq) {
            QString eqMpv = EqualizerManager::buildMpvAfString(eq);
            if (!eqMpv.isEmpty()) {
                filters << eqMpv;
            }
        }
    }

    // When A/B Bypass is active, send an empty filter chain to mpv so user hears raw original audio
    // while keeping spectrum visualization, summary state, and Undo history fully synchronized.
    const QString afStr = m_isBypassActive ? QString() : filters.join(",");
    mpv_set_property_string(m_previewMpv, "af", afStr.toUtf8().constData());

    if (m_spectrumWidget) {
        m_spectrumWidget->setFilterParameters(lowCut, denoise, dehum,
                                              m_chkVoiceEnhance && m_chkVoiceEnhance->isChecked(),
                                              m_chkDeesser && m_chkDeesser->isChecked(),
                                              voiceFreq, voiceGain,
                                              deessFreq, deessDepth,
                                              highCut);
    }

    emit studioModificationsChanged(hasActiveTrim(), hasActiveFilters(), hasActiveDsp(), hasActiveEq);
    updateSummaryTab();
    recordUndoSnapshot();
}

