#pragma once

#include "dialogs/frameless_dialog.h"
#include <QSlider>
#include <QLabel>
#include <QPushButton>
#include <QDoubleSpinBox>
#include <QStackedWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QProgressBar>
#include <QVector>
#include <QPaintEvent>
#include <QWidget>
#include <QTimer>
#include <QElapsedTimer>
#include <QTabWidget>
#include <QScrollBar>
#include <mpv/client.h>
#include "core/audio/audio_processor.h"
#include "equalizer_widget.h"
#include "waveform_widget.h"
#include "spectrum_widget.h"

/**
 * @class AudioTrimDialog
 * @brief Unified audio trimming, sound filtering, noise reduction, and restoration suite.
 */
class AudioTrimDialog : public FramelessDialog {
    Q_OBJECT

public:
    explicit AudioTrimDialog(const QString &audioFilePath, QWidget *parent = nullptr, bool isEmbedded = false);
    ~AudioTrimDialog() override;

    QString savedFilePath() const { return m_savedPath; }
    QString currentFilePath() const { return m_filePath; }

    /**
     * @brief Loads or reloads an audio file into the studio suite.
     * @param audioFilePath Absolute path to the audio file.
     */
    void loadAudioFile(const QString &audioFilePath);

    /**
     * @brief Switches the active internal studio tab (0=Trim, 1=Filters, 2=Channels/Pitch, 3=Equalizer, 4=Summary).
     * @param index Target tab index (0..4).
     */
    void setCurrentTabIndex(int index);

    /**
     * @brief Returns the currently active internal studio tab index (0..4).
     */
    int currentTabIndex() const;

    /**
     * @brief Stops any active studio preview playback.
     */
    void stopStudioPreview();

    /**
     * @brief Re-applies the current theme palette and stylesheet.
     */
    void refreshTheme();

    /**
     * @brief Checks if a trim selection or fades are active.
     */
    bool hasActiveTrim() const;

    /**
     * @brief Checks if any sound filter (spectral, denoise, dehum, etc.) is active.
     */
    bool hasActiveFilters() const;

    /**
     * @brief Checks if pitch shift, speed stretch, or channel processing is active.
     */
    bool hasActiveDsp() const;

    /**
     * @brief Checks if the 10-band equalizer has an active curve or gain.
     */
    bool hasActiveEq() const;

    /**
     * @brief Resets trim range to whole track and clears fades.
     */
    void resetTrim();

    /**
     * @brief Resets all spectral and noise reduction filters.
     */
    void resetFilters();

    /**
     * @brief Resets pitch, speed stretch, and channel matrix to default.
     */
    void resetDsp();

    /**
     * @brief Flattens the equalizer to 0 dB and resets preamp.
     */
    void resetEqualizer();

    /**
     * @brief Resets all audio modifications (trim, filters, DSP, EQ) back to original.
     */
    void resetAll();

    /**
     * @brief Returns true if any audio studio modification (trim, filters, DSP, EQ) is active.
     */
    bool hasAnyModifications() const;

    /**
     * @brief Undoes the most recent edit in Audio Studio (trim, filters, DSP, EQ).
     * @return True if an earlier state was restored, false if already at the initial state.
     */
    bool undoLastEdit();

    /**
     * @brief Triggers the Save As export dialog and processes the audio with current studio settings.
     * @return True if exported successfully, false if cancelled or failed.
     */
    bool triggerSaveAs();

    /**
     * @brief Triggers an in-place overwrite (or Save As if a different target container format is selected).
     * @param skipConfirm If true, skips the overwrite confirmation prompt.
     * @return True if saved successfully, false if cancelled or failed.
     */
    bool triggerOverwrite(bool skipConfirm = false);

signals:
    /**
     * @brief Emitted when user clicks the Tag Editor button while embedded.
     */
    void openTagEditorRequested();

    /**
     * @brief Emitted whenever audio modifications (trim, filters, DSP, EQ) change.
     */
    void studioModificationsChanged(bool hasTrim, bool hasFilters, bool hasDsp, bool hasEq);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onPlayPreviewClicked();
    void onSetStartCurrent();
    void onSetEndCurrent();
    void onRangeChangedFromWaveform(qint64 startMs, qint64 endMs);
    void onWaveformSeek(qint64 posMs);
    void onSaveClicked();
    void onOverwriteClicked();
    void onFormatChanged(int index);
    void updatePreviewTimer();

    /**
     * @brief Triggered whenever any audio filter parameter changes.
     * Updates lossless state and dynamically refreshes real-time preview playback.
     */
    void onFilterChanged();

    /**
     * @brief Triggered when user selects a preset from the presets combo.
     * @param index Preset index.
     */
    void onPresetSelected(int index);

    /**
     * @brief Triggered when manual sliders or controls are adjusted by user.
     */
    void onManualControlChanged();

    /**
     * @brief Play/pause toggle specifically inside Tab 2 (Filters & Noise Reduction).
     */
    void onPlayFiltersClicked();

    /**
     * @brief Seek handler for Tab 2 mini-player slider.
     */
    void onFiltersSeek(int val);

    /**
     * @brief Instant A/B bypass toggle to compare raw vs filtered audio.
     * @param checked True if bypass is active (filters temporarily disabled).
     */
    void onBypassToggled(bool checked);

    void onAutoDetectSilenceClicked();
    void onSplitCueClicked();
    void onResetPitchClicked();
    void onResetSpeedClicked();

private:
    void setupUi();
    void applyTheme();
    void installWheelGuards();
    void updateTimeLabels();
    QString formatTime(qint64 ms) const;
    void startPreview(qint64 overrideStartMs = -1);
    void stopPreview();

    QWidget *createTrimTab();
    QWidget *createFiltersTab();
    QWidget *createDspTab();
    QWidget *createEqualizerTab();
    QWidget *createSummaryTab();

    /**
     * @brief Refreshes active items checklist and safety badges in the summary tab.
     */
    void updateSummaryTab();

    /**
     * @brief Updates available bitrate and sample rate choices dynamically based on selected format.
     */
    void updateFormatOptions();

    /**
     * @brief Executes export and processing of audio to the given destination file path.
     * @param dest Destination file path.
     * @return True if FFmpeg export succeeded, false otherwise.
     */
    bool processAndSaveAudio(const QString &dest);

    /**
     * @brief Applies active audio filters (fades, normalization, noise filters, DSP, channels) to the live preview instance.
     */
    void applyPreviewFilters();

    QString m_filePath;
    QString m_savedPath;
    AudioMetadata m_meta;
    bool m_isEmbedded = false;

    // Studio Preview Bar
    QWidget *m_studioPreviewBar = nullptr;

    // Tab Widget (Placed at the top)
    QTabWidget *m_tabWidget = nullptr;

    // Tab 1: Trimming & Fades
    WaveformWidget *m_waveform = nullptr;
    QScrollBar *m_waveformScrollBar = nullptr;
    QLabel *m_lblStart = nullptr;
    QLabel *m_lblEnd = nullptr;
    QLabel *m_lblDuration = nullptr;
    QPushButton *m_btnPlayPreview = nullptr;
    QPushButton *m_btnSetStart = nullptr;
    QPushButton *m_btnSetEnd = nullptr;
    QPushButton *m_btnAutoDetectSilence = nullptr;
    QPushButton *m_btnSplitCue = nullptr;
    QPushButton *m_btnZoomIn = nullptr;
    QPushButton *m_btnZoomOut = nullptr;
    QPushButton *m_btnZoomSelection = nullptr;
    QPushButton *m_btnZoomReset = nullptr;
    QDoubleSpinBox *m_spinFadeIn = nullptr;
    QDoubleSpinBox *m_spinFadeOut = nullptr;
    bool m_loopSelectionOnly = true;

    // Tab 2: Filters & Enhancement
    QComboBox *m_comboPresets = nullptr;
    QPushButton *m_btnPlayFilters = nullptr;
    QPushButton *m_btnBypass = nullptr;
    QSlider *m_sliderSeekFilters = nullptr;
    QLabel *m_lblTimeFilters = nullptr;
    SpectrumWidget *m_spectrumWidget = nullptr;
    QSlider *m_sliderLowCut = nullptr;
    QLabel *m_lblLowCutVal = nullptr;
    QSlider *m_sliderHighCut = nullptr;
    QLabel *m_lblHighCutVal = nullptr;
    QSlider *m_sliderDenoise = nullptr;
    QLabel *m_lblDenoiseVal = nullptr;
    QComboBox *m_comboDehum = nullptr;
    QCheckBox *m_chkDeclick = nullptr;
    QCheckBox *m_chkDeesser = nullptr;
    QSlider *m_sliderDeessFreq = nullptr;
    QSlider *m_sliderDeessDepth = nullptr;
    QLabel *m_lblDeessVal = nullptr;
    QCheckBox *m_chkVoiceEnhance = nullptr;
    QSlider *m_sliderVoiceFreq = nullptr;
    QSlider *m_sliderVoiceGain = nullptr;
    QLabel *m_lblVoiceVal = nullptr;
    QCheckBox *m_chkNormalize = nullptr;
    QCheckBox *m_chkNoiseGate = nullptr;

    // Tab 3: Canali & Tonalità (Spatial, Pitch, Speed, Reverse)
    QComboBox *m_comboChannels = nullptr;
    QSlider *m_sliderPitch = nullptr;
    QLabel *m_lblPitchVal = nullptr;
    QPushButton *m_btnResetPitch = nullptr;
    QSlider *m_sliderSpeed = nullptr;
    QLabel *m_lblSpeedVal = nullptr;
    QPushButton *m_btnResetSpeed = nullptr;
    QCheckBox *m_chkReverse = nullptr;
    QCheckBox *m_chkRemoveSilence = nullptr;
    QWidget *m_removeSilenceOptsWidget = nullptr;
    QSlider *m_sliderGapSilenceDb = nullptr;
    QLabel *m_lblGapSilenceDbVal = nullptr;
    QDoubleSpinBox *m_spinGapSilenceSec = nullptr;

    // Tab 4: Track Equalizer
    EqualizerWidget *m_equalizerWidget = nullptr;

    // Tab 5: Summary & Safety Checklist
    QWidget *m_summaryTab = nullptr;
    QFrame *m_cardSummaryStatus = nullptr;
    QLabel *m_lblSummaryIcon = nullptr;
    QLabel *m_lblSummaryTitle = nullptr;
    QLabel *m_lblSummaryDesc = nullptr;
    QPushButton *m_btnSummaryResetAll = nullptr;

    QFrame *m_rowSummaryTrim = nullptr;
    QLabel *m_lblSummaryTrimText = nullptr;
    QPushButton *m_btnSummaryResetTrim = nullptr;

    QFrame *m_rowSummaryFilters = nullptr;
    QLabel *m_lblSummaryFiltersText = nullptr;
    QPushButton *m_btnSummaryResetFilters = nullptr;

    QFrame *m_rowSummaryDsp = nullptr;
    QLabel *m_lblSummaryDspText = nullptr;
    QPushButton *m_btnSummaryResetDsp = nullptr;

    QFrame *m_rowSummaryEq = nullptr;
    QLabel *m_lblSummaryEqText = nullptr;
    QPushButton *m_btnSummaryResetEq = nullptr;

    QLabel *m_lblSummaryNoChanges = nullptr;
    QPushButton *m_btnSummarySave = nullptr;
    QPushButton *m_btnSummaryOverwrite = nullptr;

    // Export Controls (Tab 5: Export & Save)
    QComboBox *m_comboFormat = nullptr;
    QComboBox *m_comboBitrate = nullptr;
    QComboBox *m_comboSampleRate = nullptr;
    QProgressBar *m_progressBar = nullptr;

    // libmpv preview instance
    mpv_handle *m_previewMpv;
    QTimer *m_playbackTimer;
    qint64 m_startMs;
    qint64 m_endMs;
    bool m_isPreviewPlaying;
    bool m_updatingPresetUI;
    bool m_isFiltersPlaying;
    bool m_isBypassActive;
    /**
     * @brief Snapshot of all editable Audio Studio parameters for step-by-step Undo.
     */
    struct AudioEditSnapshot {
        qint64 startMs = 0;
        qint64 endMs = 0;
        double fadeInSec = 0.0;
        double fadeOutSec = 0.0;
        int presetIdx = 0;
        int lowCutHz = 0;
        int highCutHz = 20000;
        int denoiseVal = 0;
        int dehumIdx = 0;
        bool declick = false;
        bool voiceEnhance = false;
        int voiceFreq = 3000;
        int voiceGain = 35;
        bool deesser = false;
        int deessFreq = 6500;
        int deessDepth = -60;
        bool noiseGate = false;
        bool normalize = false;
        int channelIdx = 0;
        int pitchVal = 0;
        int speedVal = 100;
        bool reverseAudio = false;
        bool removeSilence = false;
        int removeSilenceDb = -50;
        double removeSilenceMinSec = 0.5;
        EqualizerPreset eqPreset;
        bool eqBypassed = false;

        bool operator==(const AudioEditSnapshot &o) const;
    };

    AudioEditSnapshot captureSnapshot() const;
    void recordUndoSnapshot(bool forceNewStep = false);
    void applySnapshot(const AudioEditSnapshot &snap);
    void setAutoSilencePanelOpen(bool open);
    void scheduleAutoSilenceRun();
    void updateAutoSilenceTooltip();

    QStackedWidget *m_trimContextStack = nullptr;
    QSlider *m_sliderSilenceDb = nullptr;
    QLabel *m_lblSilenceDbVal = nullptr;
    QPushButton *m_btnAutoSilenceDone = nullptr;
    QTimer *m_autoSilenceTimer = nullptr;
    int m_autoSilenceDb = -50;

    QVector<AudioEditSnapshot> m_undoStack;
    bool m_restoringUndo = false;
    QElapsedTimer m_lastUndoTimer;

    QVector<float> m_pcmData;
    int m_pcmSampleRate;
};
