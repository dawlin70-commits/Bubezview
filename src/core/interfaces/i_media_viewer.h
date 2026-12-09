/**
 * @file i_media_viewer.h
 * @brief Abstract interface for the Audio/Video Playback engine in BubezView.
 *
 * Exposes media playback, audio trimming, tag editing, and hardware device routing
 * without coupling the host to libmpv headers.
 */

#pragma once

#include "i_viewer_widget.h"
#include <QStringList>
#include <functional>

/**
 * @class IMediaViewer
 * @brief Abstract interface implemented by the Media viewer plugin.
 */
class IMediaViewer : public IViewerWidget {
public:
    virtual ~IMediaViewer() = default;

    /**
     * @brief Stops media playback and releases hardware audio/video resources.
     */
    virtual void stop() = 0;

    /**
     * @brief Toggles between playback and pause states.
     */
    virtual void togglePlayPause() = 0;

    /**
     * @brief Checks whether media playback is currently active.
     * @return True if actively playing, false if paused or stopped.
     */
    virtual bool isPlaying() const { return false; }

    /**
     * @brief Sets a one-shot flag controlling whether the next loadFile() starts playback immediately.
     *
     * Consumed and reset to false on the next loadFile() call so initial opens stay paused
     * while track-to-track transitions can preserve an active playing state.
     *
     * @param autoPlay True to start playback automatically on the next loadFile(); false to load paused.
     */
    virtual void setAutoPlayNextLoad(bool autoPlay) { Q_UNUSED(autoPlay); }

    /**
     * @brief Determines whether current track is purely audio (no video stream).
     * @return True if audio-only.
     */
    virtual bool isAudioOnly() const = 0;

    /**
     * @brief Sets playlist of sibling media files in current folder.
     * @param files List of absolute file paths.
     */
    virtual void setSiblingFiles(const QStringList &files) = 0;

    /**
     * @brief Opens interactive lossless Audio Trimmer and waveform cutter dialog.
     */
    virtual void openAudioTrimDialog() = 0;

    /**
     * @brief Switches the active audio workspace page (0=Player, 1=Equalizer, 2=Tags, 3=Trim, 4=Restore).
     * @param index Target 0-based workspace page index.
     */
    virtual void switchAudioWorkspace(int index) { Q_UNUSED(index); }
    virtual int audioWorkspaceIndex() const { return 0; }

    /**
     * @brief Toggles between the Vinyl Turntable Player and the in-place Audio Studio workspace.
     */
    virtual void toggleAudioStudio() {}
    virtual bool isAudioStudioActive() const { return false; }

    /**
     * @brief Toggles the audio equalizer dialog.
     */
    virtual void toggleEqualizerDialog() {}

    /**
     * @brief Opens ID3 metadata, album cover, and tag editing dialog.
     */
    virtual void openAudioTagDialog() = 0;

    /**
     * @brief Reverts/undoes the most recent edit in the active Audio Studio workspace.
     */
    virtual void undoActiveWorkspace() {}

    /**
     * @brief Discards all uncommitted edits in Audio Studio (trim, filters, DSP, EQ).
     */
    virtual void resetAudioStudioEdits() {}

    /**
     * @brief Returns true if Audio Studio currently holds uncommitted edits.
     */
    virtual bool hasAudioStudioModifications() const { return false; }

    /**
     * @brief Saves active Audio Studio edits (overwrites original or prompts Save As if transcoding).
     * @return True if the audio was saved successfully, false if cancelled or failed.
     */
    virtual bool saveAudioStudio() { return false; }

    /**
     * @brief Opens Save As dialog to export active Audio Studio edits to a new file.
     * @return True if the audio was exported successfully, false if cancelled or failed.
     */
    virtual bool saveAsAudioStudio() { return false; }

    /**
     * @brief Extracts audio stream from currently playing video into standalone audio file.
     */
    virtual void extractAudioTrack() = 0;

    /**
     * @brief Registers callback invoked when track change is requested.
     * @param callback Function receiving new track path.
     */
    virtual void setOnTrackChangeRequested(std::function<void(const QString &trackPath)> callback) {
        m_trackChangeCallback = callback;
    }

    /**
     * @brief Registers callback invoked when active audio workspace page changes.
     * @param callback Function receiving new 0-based workspace index.
     */
    virtual void setOnAudioWorkspaceChanged(std::function<void(int workspaceIndex)> callback) {
        m_audioWorkspaceChangedCallback = callback;
    }

    /**
     * @brief Registers callback invoked when an audio workspace's modification state changes.
     * @param callback Function receiving workspace index and modified bool.
     */
    virtual void setOnAudioWorkspaceModified(std::function<void(int workspaceIndex, bool modified)> callback) {
        m_audioWorkspaceModifiedCallback = callback;
    }

    /**
     * @brief Registers callback invoked when user requests upgrade to full Pro (MPV) mode.
     * @param callback Function to trigger Pro mode activation / installation.
     */
    virtual void setOnUpgradeToProRequested(std::function<void()> callback) {
        m_upgradeToProCallback = callback;
    }

    /**
     * @brief Updates the audio player responsive layout to match target dimensions.
     * @param forceW Target width override or 0 to use current width.
     * @param forceH Target height override or 0 to use current height.
     */
    virtual void updateAudioResponsiveLayout(int forceW = 0, int forceH = 0) {
        Q_UNUSED(forceW);
        Q_UNUSED(forceH);
    }

protected:
    std::function<void(const QString&)> m_trackChangeCallback;
    std::function<void(int)> m_audioWorkspaceChangedCallback;
    std::function<void(int, bool)> m_audioWorkspaceModifiedCallback;
    std::function<void()> m_upgradeToProCallback;
};
