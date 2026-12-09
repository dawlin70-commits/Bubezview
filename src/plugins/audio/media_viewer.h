#pragma once

#include <QWidget>
#include <QSlider>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMenu>
#include <QPointer>
#include <QDialog>
#include <mpv/client.h>
#include "core/audio/audio_processor.h"
#include <QListWidget>
#include <QLineEdit>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QCheckBox>

/**
 * @brief High-performance audio-only playback & Audio Studio widget utilizing libmpv.
 *
 * Provides high-fidelity 64-bit float audio playback with 28-bit libsoxr resampling,
 * vinyl cover art, waveform scrubber, tracklist drawer, and the integrated Audio Studio
 * (Trim, Filters, Pitch/Channels, 10-band Equalizer, Export & Save).
 */
#include "core/interfaces/i_media_viewer.h"

class StereoOscilloscopeWidget;
class AudioTrimDialog;
class AudioTagDialog;

#include "vinyl_sleeve_widget.h"
#include "smooth_waveform_scrubber.h"

class MediaViewer : public QWidget, public IMediaViewer
{
    Q_OBJECT

public:
    explicit MediaViewer(QWidget *parent = nullptr);
    ~MediaViewer() override;

    QWidget *widget() override { return this; }

    /**
     * @brief Loads and starts playback of a media file via libmpv.
     * @param filePath Absolute path to the media file.
     * @return True if media file exists and playback started; false otherwise.
     */
    bool loadFile(const QString &filePath);

    /**
     * @brief Stops playback, clears media source, and resets metadata.
     */
    void clear();

    /**
     * @brief Toggles between playing and paused states.
     */
    void togglePlayPause();

    /**
     * @brief Stops playback and rewinds to the beginning.
     */
    void stop();

    /**
     * @brief Toggles repeat/loop playback mode.
     */
    void toggleLoop();

    /**
     * @brief Updates widget and control stylesheets to match current theme preset.
     */
    void updateTheme();

    /**
     * @brief Sets playback speed rate.
     * @param rate Playback speed multiplier (e.g., 0.5, 1.0, 1.5, 2.0).
     */
    void setPlaybackSpeed(double rate);

    /**
     * @brief Checks if media is audio-only.
     * @return True if audio-only, false if video stream.
     */
    bool isAudioOnly() const { return m_isAudioOnly; }

    /**
     * @brief Checks if loop playback is enabled.
     * @return True if looping infinitely, false otherwise.
     */
    bool isLooping() const { return m_isLooping; }

    /**
     * @brief Checks if media is currently playing.
     * @return True if actively playing, false if paused or stopped.
     */
    bool isPlaying() const override { return m_isPlaying; }

    /**
     * @brief Sets whether the next loadFile() call should start playback automatically.
     * @param autoPlay True to start playing on the next load; false to load paused.
     */
    void setAutoPlayNextLoad(bool autoPlay) override { m_autoPlayNextLoad = autoPlay; }

    /**
     * @brief Gets the audio title currently displayed in the audio cover widget.
     * @return Displayed title string.
     */
    QString audioTitle() const { return m_audioTitleLabel ? m_audioTitleLabel->text() : QString(); }

    /**
     * @brief Gets the artist name currently displayed in the audio cover widget.
     * @return Displayed artist string.
     */
    QString audioArtist() const { return m_audioArtistLabel ? m_audioArtistLabel->text() : QString(); }

    /**
     * @brief Gets current playback speed multiplier.
     * @return Playback speed rate.
     */
    double playbackSpeed() const { return m_playbackRate; }

    /**
     * @brief Gets current media duration in milliseconds.
     * @return Total duration in milliseconds.
     */
    qint64 duration() const { return m_durationMs; }

    /**
     * @brief Current media file path loaded in the viewer.
     */
    QString currentFilePath() const { return m_currentFilePath; }

public slots:
    /**
     * @brief Sets the list of sibling files in the current folder for batch tools.
     */
    void setSiblingFiles(const QStringList &files);

    /**
     * @brief Switches the active audio workspace page (0=Preview Player, 1=Trim, 2=Filters, 3=Pitch & Ch., 4=Equalizer, 5=Tags).
     * @param targetIndex Target workspace index (0..5).
     */
    void switchAudioWorkspace(int targetIndex) override;

    /**
     * @brief Gets current active audio workspace page index (0..5).
     */
    int audioWorkspaceIndex() const override;

    /**
     * @brief Toggles editing capabilities on the media viewer.
     */
    void setEditMode(bool editMode) override;
    bool isEditMode() const override { return m_isEditMode; }

    /**
     * @brief Opens the Audio Cutter / Trim dialog for the current media.
     */
    void openAudioTrimDialog() override;

    /**
     * @brief Toggles between Vinyl Turntable Player and full in-place Audio Studio workspace.
     */
    void toggleAudioStudio() override;
    bool isAudioStudioActive() const override;

    /**
     * @brief Toggles the audio equalizer dialog or switches to Equalizer workspace.
     */
    void toggleEqualizerDialog() override;

    /**
     * @brief Opens the Audio Tag & Metadata editor dialog or switches to Tags workspace.
     */
    void openAudioTagDialog() override;
    void undoActiveWorkspace() override;
    void resetAudioStudioEdits() override;
    bool hasAudioStudioModifications() const override;
    bool saveAudioStudio() override;
    bool saveAsAudioStudio() override;

    /**
     * @brief Toggles the collapsible audio tracklist drawer.
     */
    void toggleTracklistDrawer();

    /**
     * @brief Refreshes the audio tracklist drawer with sibling files in the current folder.
     */
    void updateTracklistDrawer();

    /**
     * @brief Extracts audio track from the current video file.
     */
    void extractAudioTrack() override {}

    /**
     * @brief Requests a seek to target position with optional throttling during drags.
     * @param targetMs Target position in milliseconds.
     * @param exact True if exact frame seek should be executed (on release/click).
     */
    void requestSeek(qint64 targetMs, bool exact = false);

    /**
     * @brief Returns whether the audio player is currently in compact stacked responsive layout.
     */
    bool isCompactAudioLayout() const { return m_isCompactAudioLayout; }

    /**
     * @brief Returns the inner vinyl sleeve artwork widget.
     */
    VinylSleeveWidget *vinylSleeveWidget() const { return m_vinylSleeveWidget; }

    /**
     * @brief Returns the metadata container card widget.
     */
    QWidget *metaCardWidget() const { return m_metaCard; }

    /**
     * @brief Returns the title label widget.
     */
    QLabel *audioTitleLabelWidget() const { return m_audioTitleLabel; }

    /**
     * @brief Dynamically adjusts audio player elements between wide and compact modes.
     * @param forceW Optional width override (e.g. pre-edit target width).
     * @param forceH Optional height override.
     */
    void updateAudioResponsiveLayout(int forceW = 0, int forceH = 0) override;

signals:
    /**
     * @brief Emitted when media duration or status is updated.
     * @param info Status information description.
     */
    void mediaStatusChanged(const QString &info);

    /**
     * @brief Emitted when an audio track change is requested (Next, Prev, Shuffle, or Auto-Advance).
     * @param filePath Absolute path of the next track to play.
     */
    void trackChangeRequested(const QString &filePath);

    /**
     * @brief Emitted when active audio workspace page changes (0..6).
     * @param index Target workspace page index.
     */
    void audioWorkspaceChanged(int index);

    /**
     * @brief Emitted when an audio workspace's modification state changes.
     * @param workspaceIndex Target workspace index (1..5).
     * @param modified True if changes are active.
     */
    void audioWorkspaceModified(int workspaceIndex, bool modified);

private slots:
    void onPositionChanged(qint64 position);
    void onDurationChanged(qint64 duration);
    void setPosition(int position);
    void applyVolume(int sliderValue);
    void showSpeedMenu();
    void processMpvEvents();

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void setupUi();
    QString formatTime(qint64 ms) const;
    void executeSeek(qint64 targetMs, bool exact = false);
    void updateLoopButtonStyle();
    void updateAutoAdvanceUi();
    void updatePlaybackStateUi(bool playing);
    void handleMpvPropertyChange(mpv_event_property *prop);
    void updateAudioBadgeAndCover();
    void scanAudioSiblings();

    void playNextTrack();
    void playPreviousTrack();
    void toggleShuffle();
    void toggleAutoAdvance();

    void loadWorkspaceMetadata(const QString &filePath);

    mpv_handle *m_mpv;

    class QStackedWidget *m_audioStackedWidget = nullptr;
    QLabel *m_workspaceOverlay = nullptr;
    class QPropertyAnimation *m_audioTransitionAnim = nullptr;
    int m_currentWorkspaceIndex = 0;

    // Page 0: Vinyl Player
    QWidget *m_audioCoverWidget = nullptr;
    QBoxLayout *m_audioTopLayout = nullptr;
    VinylSleeveWidget *m_vinylSleeveWidget = nullptr;
    QLabel *m_audioCoverImageLabel = nullptr;
    QFrame *m_metaCard = nullptr;
    QVBoxLayout *m_metaLayout = nullptr;
    QHBoxLayout *m_badgeLayout = nullptr;
    QLabel *m_audioTitleLabel = nullptr;
    QLabel *m_audioArtistLabel = nullptr;
    QLabel *m_audioAlbumLabel = nullptr;
    QLabel *m_audioYearLabel = nullptr;
    QLabel *m_audioQualityBadge = nullptr;
    QLabel *m_audioSpecsLabel = nullptr;
    QLabel *m_audioFileDetailsLabel = nullptr;
    QWidget *m_tagsBadgeContainer = nullptr;
    QVBoxLayout *m_tagsBadgeLayout = nullptr;
    QHBoxLayout *m_tagsBadgeRow1Layout = nullptr;
    QHBoxLayout *m_tagsBadgeRow2Layout = nullptr;
    QLabel *m_badgeTitle = nullptr;
    QLabel *m_badgeArtist = nullptr;
    QLabel *m_badgeAlbumArtist = nullptr;
    QLabel *m_badgeGenre = nullptr;
    QLabel *m_badgeTrack = nullptr;
    QLabel *m_badgeDate = nullptr;
    QLabel *m_badgeTech = nullptr;
    StereoOscilloscopeWidget *m_audioOscilloscope = nullptr;
    bool m_isCompactAudioLayout = false;

    // Embedded Full Audio Studio (Page 1: Trim, Filters, Pitch & Ch., Equalizer, Summary)
    AudioTrimDialog *m_embeddedTrimDialog = nullptr;

    QWidget *m_controlsWidget;
    QFrame *m_waveformContainer;
    SmoothWaveformScrubber *m_waveformScrubber;
    QLabel *m_waveTimeLeftLabel;
    QLabel *m_waveTimeRightLabel;
    QLabel *m_bottomTitleLabel;
    QLabel *m_bottomFileLabel;
    QPushButton *m_btnShuffle;
    QPushButton *m_btnPrev;
    QPushButton *m_btnPlayPause;
    QPushButton *m_btnNext;
    QPushButton *m_btnLoop;
    QPushButton *m_btnAutoAdvance;
    QLabel *m_volumePercentLabel;
    QPushButton *m_btnVolume;
    QSlider *m_sliderVolume;
    QPushButton *m_btnSpeed;
    QPushButton *m_btnTrim;
    QPushButton *m_btnTags;
    QPushButton *m_btnEqualizer;
    QPushButton *m_btnTracklist = nullptr;
    QFrame *m_tracklistDrawer = nullptr;
    QListWidget *m_tracklistWidget = nullptr;

    QString m_currentFilePath;
    QStringList m_siblingFiles;
    QStringList m_audioSiblingFiles;
    double m_playbackRate;
    qint64 m_durationMs;
    qint64 m_positionMs;
    qint64 m_lastSliderPos;
    qint64 m_lastReportedSec;
    bool m_isAudioOnly;
    bool m_isLooping;
    bool m_isAutoAdvance;
    bool m_isShuffle;
    bool m_isPlaying;
    bool m_isUserSeeking;
    qint64 m_pendingSeekMs;
    QTimer *m_seekThrottleTimer;
    bool m_isEditMode = false;
    bool m_autoPlayNextLoad = false;
    bool m_desiredPlayOnLoad = false;
};
