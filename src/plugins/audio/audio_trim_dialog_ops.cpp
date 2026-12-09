/**
 * @file audio_trim_dialog_ops.cpp
 * @brief AudioTrimDialog state checks, Undo/Reset, Auto-Silence, format options, preview loop, CUE split & export.
 */

#include "audio_trim_dialog.h"
#include "audio_tag_dialog.h"
#include "vector_icons.h"
#include <QApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QPointer>
#include <QSignalBlocker>
#include <algorithm>
#include <cmath>

bool AudioTrimDialog::hasActiveTrim() const
{
    bool rangeModified = (m_startMs > 50) || (m_meta.durationMs > 0 && m_endMs < m_meta.durationMs - 50);
    bool fadesModified = (m_spinFadeIn && m_spinFadeIn->value() > 0.0) || (m_spinFadeOut && m_spinFadeOut->value() > 0.0);
    return rangeModified || fadesModified;
}

bool AudioTrimDialog::hasActiveFilters() const
{
    return (m_sliderLowCut && m_sliderLowCut->value() > 0) ||
           (m_sliderHighCut && m_sliderHighCut->value() < 20000) ||
           (m_sliderDenoise && m_sliderDenoise->value() > 0) ||
           (m_comboDehum && m_comboDehum->currentIndex() > 0) ||
           (m_chkDeclick && m_chkDeclick->isChecked()) ||
           (m_chkDeesser && m_chkDeesser->isChecked()) ||
           (m_chkVoiceEnhance && m_chkVoiceEnhance->isChecked()) ||
           (m_chkNormalize && m_chkNormalize->isChecked()) ||
           (m_chkNoiseGate && m_chkNoiseGate->isChecked());
}

bool AudioTrimDialog::hasActiveDsp() const
{
    return (m_comboChannels && m_comboChannels->currentIndex() > 0) ||
           (m_sliderPitch && m_sliderPitch->value() != 0) ||
           (m_sliderSpeed && m_sliderSpeed->value() != 100) ||
           (m_chkReverse && m_chkReverse->isChecked()) ||
           (m_chkRemoveSilence && m_chkRemoveSilence->isChecked());
}

bool AudioTrimDialog::hasActiveEq() const
{
    if (!m_equalizerWidget || m_equalizerWidget->isBypassed()) return false;
    const EqualizerPreset eq = m_equalizerWidget->currentPreset();
    if (std::abs(eq.preAmpDb) > 0.05 || std::abs(eq.stereoWidth - 1.0) > 0.01) return true;
    for (double g : eq.bandGainsDb) {
        if (std::abs(g) > 0.05) return true;
    }
    return false;
}

void AudioTrimDialog::resetTrim()
{
    m_startMs = 0;
    m_endMs = m_meta.durationMs > 0 ? m_meta.durationMs : 10000;
    if (m_waveform) {
        m_waveform->setSelection(m_startMs, m_endMs, m_meta.durationMs);
    }
    if (m_spinFadeIn) m_spinFadeIn->setValue(0.0);
    if (m_spinFadeOut) m_spinFadeOut->setValue(0.0);
    updateTimeLabels();
    applyPreviewFilters();
}

void AudioTrimDialog::resetFilters()
{
    if (m_comboPresets) m_comboPresets->setCurrentIndex(0);
    if (m_sliderLowCut) m_sliderLowCut->setValue(0);
    if (m_sliderHighCut) m_sliderHighCut->setValue(20000);
    if (m_sliderDenoise) m_sliderDenoise->setValue(0);
    if (m_comboDehum) m_comboDehum->setCurrentIndex(0);
    if (m_chkDeclick) m_chkDeclick->setChecked(false);
    if (m_chkDeesser) m_chkDeesser->setChecked(false);
    if (m_chkVoiceEnhance) m_chkVoiceEnhance->setChecked(false);
    if (m_chkNormalize) m_chkNormalize->setChecked(false);
    if (m_chkNoiseGate) m_chkNoiseGate->setChecked(false);
    applyPreviewFilters();
}

void AudioTrimDialog::resetDsp()
{
    if (m_comboChannels) m_comboChannels->setCurrentIndex(0);
    if (m_sliderPitch) m_sliderPitch->setValue(0);
    if (m_sliderSpeed) m_sliderSpeed->setValue(100);
    if (m_chkReverse) m_chkReverse->setChecked(false);
    if (m_chkRemoveSilence) m_chkRemoveSilence->setChecked(false);
    if (m_sliderGapSilenceDb) m_sliderGapSilenceDb->setValue(-50);
    if (m_spinGapSilenceSec) m_spinGapSilenceSec->setValue(0.5);
    applyPreviewFilters();
}

void AudioTrimDialog::resetEqualizer()
{
    if (m_equalizerWidget) {
        m_equalizerWidget->resetToFlat();
    }
    applyPreviewFilters();
}

void AudioTrimDialog::resetAll()
{
    m_restoringUndo = true;
    resetTrim();
    resetFilters();
    resetDsp();
    resetEqualizer();
    m_restoringUndo = false;
    m_undoStack.clear();
    m_undoStack.append(captureSnapshot());
    m_lastUndoTimer.invalidate();
}

bool AudioTrimDialog::hasAnyModifications() const
{
    return hasActiveTrim() || hasActiveFilters() || hasActiveDsp() || hasActiveEq();
}

bool AudioTrimDialog::AudioEditSnapshot::operator==(const AudioEditSnapshot &o) const
{
    if (startMs != o.startMs || endMs != o.endMs ||
        std::abs(fadeInSec - o.fadeInSec) > 1e-4 || std::abs(fadeOutSec - o.fadeOutSec) > 1e-4 ||
        presetIdx != o.presetIdx || lowCutHz != o.lowCutHz || highCutHz != o.highCutHz ||
        denoiseVal != o.denoiseVal || dehumIdx != o.dehumIdx || declick != o.declick ||
        voiceEnhance != o.voiceEnhance || voiceFreq != o.voiceFreq || voiceGain != o.voiceGain ||
        deesser != o.deesser || deessFreq != o.deessFreq || deessDepth != o.deessDepth ||
        noiseGate != o.noiseGate || normalize != o.normalize ||
        channelIdx != o.channelIdx || pitchVal != o.pitchVal || speedVal != o.speedVal ||
        reverseAudio != o.reverseAudio || removeSilence != o.removeSilence ||
        removeSilenceDb != o.removeSilenceDb || std::abs(removeSilenceMinSec - o.removeSilenceMinSec) > 1e-3 ||
        eqBypassed != o.eqBypassed) {
        return false;
    }
    if (std::abs(eqPreset.preAmpDb - o.eqPreset.preAmpDb) > 1e-3 ||
        std::abs(eqPreset.stereoWidth - o.eqPreset.stereoWidth) > 1e-3 ||
        eqPreset.limiterEnabled != o.eqPreset.limiterEnabled ||
        eqPreset.bandGainsDb.size() != o.eqPreset.bandGainsDb.size()) {
        return false;
    }
    for (int i = 0; i < eqPreset.bandGainsDb.size(); ++i) {
        if (std::abs(eqPreset.bandGainsDb[i] - o.eqPreset.bandGainsDb[i]) > 1e-3) {
            return false;
        }
    }
    return true;
}

AudioTrimDialog::AudioEditSnapshot AudioTrimDialog::captureSnapshot() const
{
    AudioEditSnapshot s;
    s.startMs = m_startMs;
    s.endMs = m_endMs;
    s.fadeInSec = m_spinFadeIn ? m_spinFadeIn->value() : 0.0;
    s.fadeOutSec = m_spinFadeOut ? m_spinFadeOut->value() : 0.0;
    s.presetIdx = m_comboPresets ? m_comboPresets->currentIndex() : 0;
    s.lowCutHz = m_sliderLowCut ? m_sliderLowCut->value() : 0;
    s.highCutHz = m_sliderHighCut ? m_sliderHighCut->value() : 20000;
    s.denoiseVal = m_sliderDenoise ? m_sliderDenoise->value() : 0;
    s.dehumIdx = m_comboDehum ? m_comboDehum->currentIndex() : 0;
    s.declick = m_chkDeclick ? m_chkDeclick->isChecked() : false;
    s.voiceEnhance = m_chkVoiceEnhance ? m_chkVoiceEnhance->isChecked() : false;
    s.voiceFreq = m_sliderVoiceFreq ? m_sliderVoiceFreq->value() : 3000;
    s.voiceGain = m_sliderVoiceGain ? m_sliderVoiceGain->value() : 35;
    s.deesser = m_chkDeesser ? m_chkDeesser->isChecked() : false;
    s.deessFreq = m_sliderDeessFreq ? m_sliderDeessFreq->value() : 6500;
    s.deessDepth = m_sliderDeessDepth ? m_sliderDeessDepth->value() : -60;
    s.noiseGate = m_chkNoiseGate ? m_chkNoiseGate->isChecked() : false;
    s.normalize = m_chkNormalize ? m_chkNormalize->isChecked() : false;
    s.channelIdx = m_comboChannels ? m_comboChannels->currentIndex() : 0;
    s.pitchVal = m_sliderPitch ? m_sliderPitch->value() : 0;
    s.speedVal = m_sliderSpeed ? m_sliderSpeed->value() : 100;
    s.reverseAudio = m_chkReverse ? m_chkReverse->isChecked() : false;
    s.removeSilence = m_chkRemoveSilence ? m_chkRemoveSilence->isChecked() : false;
    s.removeSilenceDb = m_sliderGapSilenceDb ? m_sliderGapSilenceDb->value() : -50;
    s.removeSilenceMinSec = m_spinGapSilenceSec ? m_spinGapSilenceSec->value() : 0.5;
    if (m_equalizerWidget) {
        s.eqPreset = m_equalizerWidget->currentPreset();
        s.eqBypassed = m_equalizerWidget->isBypassed();
    }
    return s;
}

void AudioTrimDialog::recordUndoSnapshot(bool forceNewStep)
{
    if (m_restoringUndo || m_undoStack.isEmpty()) return;

    const AudioEditSnapshot cur = captureSnapshot();
    if (cur == m_undoStack.last()) return;

    // Coalesce rapid slider drags (< 350ms) into one undo step while preserving the baseline at index 0
    if (!forceNewStep && m_undoStack.size() > 1 && m_lastUndoTimer.isValid() && m_lastUndoTimer.elapsed() < 350) {
        m_undoStack.last() = cur;
    } else {
        constexpr int kMaxUndoSteps = 50;
        if (m_undoStack.size() >= kMaxUndoSteps) {
            m_undoStack.remove(1); // Keep baseline at index 0
        }
        m_undoStack.append(cur);
    }
    m_lastUndoTimer.restart();
}

void AudioTrimDialog::applySnapshot(const AudioEditSnapshot &s)
{
    m_restoringUndo = true;

    m_startMs = s.startMs;
    m_endMs = s.endMs;
    if (m_waveform) {
        m_waveform->setSelection(m_startMs, m_endMs, m_meta.durationMs);
    }
    if (m_spinFadeIn) {
        QSignalBlocker b(m_spinFadeIn);
        m_spinFadeIn->setValue(s.fadeInSec);
    }
    if (m_spinFadeOut) {
        QSignalBlocker b(m_spinFadeOut);
        m_spinFadeOut->setValue(s.fadeOutSec);
    }

    m_updatingPresetUI = true;
    if (m_comboPresets) {
        QSignalBlocker b(m_comboPresets);
        m_comboPresets->setCurrentIndex(s.presetIdx);
    }
    if (m_sliderLowCut) { QSignalBlocker b(m_sliderLowCut); m_sliderLowCut->setValue(s.lowCutHz); }
    if (m_sliderHighCut) { QSignalBlocker b(m_sliderHighCut); m_sliderHighCut->setValue(s.highCutHz); }
    if (m_sliderDenoise) { QSignalBlocker b(m_sliderDenoise); m_sliderDenoise->setValue(s.denoiseVal); }
    if (m_comboDehum) { QSignalBlocker b(m_comboDehum); m_comboDehum->setCurrentIndex(s.dehumIdx); }
    if (m_chkDeclick) { QSignalBlocker b(m_chkDeclick); m_chkDeclick->setChecked(s.declick); }
    if (m_chkVoiceEnhance) { QSignalBlocker b(m_chkVoiceEnhance); m_chkVoiceEnhance->setChecked(s.voiceEnhance); }
    if (m_sliderVoiceFreq) { QSignalBlocker b(m_sliderVoiceFreq); m_sliderVoiceFreq->setValue(s.voiceFreq); }
    if (m_sliderVoiceGain) { QSignalBlocker b(m_sliderVoiceGain); m_sliderVoiceGain->setValue(s.voiceGain); }
    if (m_chkDeesser) { QSignalBlocker b(m_chkDeesser); m_chkDeesser->setChecked(s.deesser); }
    if (m_sliderDeessFreq) { QSignalBlocker b(m_sliderDeessFreq); m_sliderDeessFreq->setValue(s.deessFreq); }
    if (m_sliderDeessDepth) { QSignalBlocker b(m_sliderDeessDepth); m_sliderDeessDepth->setValue(s.deessDepth); }
    if (m_chkNoiseGate) { QSignalBlocker b(m_chkNoiseGate); m_chkNoiseGate->setChecked(s.noiseGate); }
    if (m_chkNormalize) { QSignalBlocker b(m_chkNormalize); m_chkNormalize->setChecked(s.normalize); }
    m_updatingPresetUI = false;

    if (m_comboChannels) { QSignalBlocker b(m_comboChannels); m_comboChannels->setCurrentIndex(s.channelIdx); }
    if (m_sliderPitch) { QSignalBlocker b(m_sliderPitch); m_sliderPitch->setValue(s.pitchVal); }
    if (m_sliderSpeed) { QSignalBlocker b(m_sliderSpeed); m_sliderSpeed->setValue(s.speedVal); }
    if (m_chkReverse) { QSignalBlocker b(m_chkReverse); m_chkReverse->setChecked(s.reverseAudio); }
    if (m_chkRemoveSilence) { QSignalBlocker b(m_chkRemoveSilence); m_chkRemoveSilence->setChecked(s.removeSilence); }
    if (m_removeSilenceOptsWidget) { m_removeSilenceOptsWidget->setVisible(s.removeSilence); }
    if (m_sliderGapSilenceDb) { QSignalBlocker b(m_sliderGapSilenceDb); m_sliderGapSilenceDb->setValue(s.removeSilenceDb); }
    if (m_lblGapSilenceDbVal) { m_lblGapSilenceDbVal->setText(QString("%1 dB").arg(s.removeSilenceDb)); }
    if (m_spinGapSilenceSec) { QSignalBlocker b(m_spinGapSilenceSec); m_spinGapSilenceSec->setValue(s.removeSilenceMinSec); }
    if (m_equalizerWidget) {
        QSignalBlocker b(m_equalizerWidget);
        m_equalizerWidget->applyPreset(s.eqPreset);
        m_equalizerWidget->setBypassed(s.eqBypassed);
    }

    updateTimeLabels();
    onManualControlChanged();
    applyPreviewFilters();

    m_restoringUndo = false;
    m_lastUndoTimer.invalidate();
}

bool AudioTrimDialog::undoLastEdit()
{
    if (m_undoStack.size() <= 1) {
        return false;
    }
    m_undoStack.removeLast();
    applySnapshot(m_undoStack.last());
    return true;
}

void AudioTrimDialog::updateAutoSilenceTooltip()
{
    if (!m_btnAutoDetectSilence) return;
    m_btnAutoDetectSilence->setToolTip(
        tr("Trim leading and trailing silence (%1 dB)").arg(m_autoSilenceDb));
}

void AudioTrimDialog::setAutoSilencePanelOpen(bool open)
{
    if (m_trimContextStack) {
        m_trimContextStack->setCurrentIndex(open ? 1 : 0);
    }
    if (open) {
        onAutoDetectSilenceClicked();
    } else if (m_autoSilenceTimer) {
        m_autoSilenceTimer->stop();
    }
}

void AudioTrimDialog::scheduleAutoSilenceRun()
{
    if (!m_autoSilenceTimer) return;
    if (m_trimContextStack && m_trimContextStack->currentIndex() == 1) {
        m_autoSilenceTimer->start(250);
    }
}

void AudioTrimDialog::updateFormatOptions()
{
    if (!m_comboFormat || !m_comboBitrate || !m_comboSampleRate) return;

    QString fmt = m_comboFormat->currentData().toString();

    m_comboBitrate->blockSignals(true);
    m_comboSampleRate->blockSignals(true);

    int prevBr = m_comboBitrate->currentData().toInt();
    int prevSr = m_comboSampleRate->currentData().toInt();

    m_comboBitrate->clear();
    m_comboSampleRate->clear();

    if (fmt == "copy") {
        m_comboBitrate->addItem(tr("Auto (Original)"), 0);
        m_comboBitrate->setEnabled(false);

        m_comboSampleRate->addItem(tr("Auto (Original)"), 0);
        m_comboSampleRate->setEnabled(false);
    } else if (fmt == "mp3") {
        m_comboBitrate->setEnabled(true);
        m_comboBitrate->addItem(tr("Auto (Preserve)"), 0);
        m_comboBitrate->addItem("128 kbps", 128);
        m_comboBitrate->addItem("192 kbps", 192);
        m_comboBitrate->addItem("256 kbps", 256);
        m_comboBitrate->addItem("320 kbps", 320);

        m_comboSampleRate->setEnabled(true);
        m_comboSampleRate->addItem(tr("Auto (Original)"), 0);
        m_comboSampleRate->addItem("44.1 kHz", 44100);
        m_comboSampleRate->addItem("48.0 kHz", 48000);
    } else if (fmt == "aac") {
        m_comboBitrate->setEnabled(true);
        m_comboBitrate->addItem(tr("Auto (Preserve)"), 0);
        m_comboBitrate->addItem("128 kbps", 128);
        m_comboBitrate->addItem("192 kbps", 192);
        m_comboBitrate->addItem("256 kbps (Apple Standard)", 256);

        m_comboSampleRate->setEnabled(true);
        m_comboSampleRate->addItem(tr("Auto (Original)"), 0);
        m_comboSampleRate->addItem("44.1 kHz", 44100);
        m_comboSampleRate->addItem("48.0 kHz", 48000);
    } else if (fmt == "ogg") {
        m_comboBitrate->setEnabled(true);
        m_comboBitrate->addItem(tr("Auto (Preserve)"), 0);
        m_comboBitrate->addItem("128 kbps (Q4)", 128);
        m_comboBitrate->addItem("192 kbps (Q6)", 192);
        m_comboBitrate->addItem("256 kbps (Q8)", 256);
        m_comboBitrate->addItem("320 kbps (Q9)", 320);

        m_comboSampleRate->setEnabled(true);
        m_comboSampleRate->addItem(tr("Auto (Original)"), 0);
        m_comboSampleRate->addItem("44.1 kHz", 44100);
        m_comboSampleRate->addItem("48.0 kHz", 48000);
    } else if (fmt == "opus") {
        m_comboBitrate->setEnabled(true);
        m_comboBitrate->addItem(tr("Auto (Preserve)"), 0);
        m_comboBitrate->addItem("96 kbps", 96);
        m_comboBitrate->addItem("128 kbps", 128);
        m_comboBitrate->addItem("192 kbps", 192);
        m_comboBitrate->addItem("256 kbps", 256);

        m_comboSampleRate->setEnabled(true);
        m_comboSampleRate->addItem(tr("Auto (48 kHz Native)"), 0);
        m_comboSampleRate->addItem("48.0 kHz", 48000);
    } else if (fmt == "flac") {
        m_comboBitrate->addItem(tr("N/A (Lossless VBR)"), 0);
        m_comboBitrate->setEnabled(false);

        m_comboSampleRate->setEnabled(true);
        m_comboSampleRate->addItem(tr("Auto (Original)"), 0);
        m_comboSampleRate->addItem("44.1 kHz", 44100);
        m_comboSampleRate->addItem("48.0 kHz", 48000);
        m_comboSampleRate->addItem("96.0 kHz (Hi-Res)", 96000);
    } else if (fmt == "wav") {
        m_comboBitrate->addItem(tr("N/A (16-bit PCM)"), 0);
        m_comboBitrate->setEnabled(false);

        m_comboSampleRate->setEnabled(true);
        m_comboSampleRate->addItem(tr("Auto (Original)"), 0);
        m_comboSampleRate->addItem("44.1 kHz", 44100);
        m_comboSampleRate->addItem("48.0 kHz", 48000);
        m_comboSampleRate->addItem("96.0 kHz (Hi-Res)", 96000);
    }

    int brIdx = m_comboBitrate->findData(prevBr);
    m_comboBitrate->setCurrentIndex(brIdx >= 0 ? brIdx : 0);

    int srIdx = m_comboSampleRate->findData(prevSr);
    m_comboSampleRate->setCurrentIndex(srIdx >= 0 ? srIdx : 0);

    m_comboBitrate->blockSignals(false);
    m_comboSampleRate->blockSignals(false);
}

void AudioTrimDialog::onFilterChanged()
{
    applyPreviewFilters();
}

void AudioTrimDialog::startPreview(qint64 overrideStartMs)
{
    if (!m_previewMpv) return;

    applyPreviewFilters();

    // Determine starting timestamp: explicit waveform click > Tab 0 selection [A] > Filters slider
    double startSec = static_cast<double>(m_startMs) / 1000.0;
    if (overrideStartMs >= 0) {
        startSec = static_cast<double>(overrideStartMs) / 1000.0;
        m_loopSelectionOnly = (overrideStartMs >= m_startMs && overrideStartMs <= m_endMs);
    } else {
        m_loopSelectionOnly = true;
        if (m_tabWidget && m_tabWidget->currentIndex() != 0 && m_sliderSeekFilters && m_meta.durationMs > 0) {
            startSec = (static_cast<double>(m_sliderSeekFilters->value()) / 1000.0) * (static_cast<double>(m_meta.durationMs) / 1000.0);
        }
    }
    const QByteArray startStr = QString::number(startSec, 'f', 3).toUtf8();
    mpv_set_property_string(m_previewMpv, "start", startStr.constData());

    int pause = 0;
    mpv_set_property(m_previewMpv, "pause", MPV_FORMAT_FLAG, &pause);

    QByteArray pathBytes = m_filePath.toUtf8();
    const char *cmd[] = {"loadfile", pathBytes.constData(), "replace", nullptr};
    mpv_command(m_previewMpv, cmd);

    applyPreviewFilters();
    mpv_set_property(m_previewMpv, "pause", MPV_FORMAT_FLAG, &pause);

    m_isPreviewPlaying = true;
    if (m_btnPlayPreview) {
        m_btnPlayPreview->setText(tr("Pause"));
        m_btnPlayPreview->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Pause, Qt::white, 15));
    }
    if (m_btnPlayFilters) {
        m_btnPlayFilters->setText(tr("Pause"));
        m_btnPlayFilters->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Pause, Qt::white, 15));
    }
    if (m_spectrumWidget) m_spectrumWidget->setPlaying(true);
    m_playbackTimer->start(50);
}

void AudioTrimDialog::stopPreview()
{
    if (!m_previewMpv) return;
    const char *cmd[] = {"stop", nullptr};
    mpv_command(m_previewMpv, cmd);
    m_isPreviewPlaying = false;
    if (m_btnPlayPreview) {
        m_btnPlayPreview->setText(tr("Play"));
        m_btnPlayPreview->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Play, Qt::white, 15));
    }
    if (m_btnPlayFilters) {
        m_btnPlayFilters->setText(tr("Play Preview"));
        m_btnPlayFilters->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Play, Qt::white, 15));
    }
    if (m_spectrumWidget) m_spectrumWidget->setPlaying(false);
    if (m_equalizerWidget) m_equalizerWidget->updateVuMeter(0.0f, 0.0f);
    m_playbackTimer->stop();
    if (m_waveform) m_waveform->setCurrentPlayPosition(0, m_meta.durationMs);
}

void AudioTrimDialog::updatePreviewTimer()
{
    if (!m_previewMpv || !m_isPreviewPlaying) return;

    // Drain mpv event queue so internal events do not accumulate during preview playback
    while (mpv_wait_event(m_previewMpv, 0)->event_id != MPV_EVENT_NONE) {}

    double pos = 0.0;
    if (mpv_get_property(m_previewMpv, "time-pos", MPV_FORMAT_DOUBLE, &pos) == 0) {
        qint64 currentMs = static_cast<qint64>(pos * 1000.0);
        if (m_waveform) m_waveform->setCurrentPlayPosition(currentMs, m_meta.durationMs);

        // Compute and pass real FFT magnitudes to SpectrumWidget and peaks to Equalizer VU meter
        if (!m_pcmData.isEmpty() && m_pcmSampleRate > 0) {
            int centerIdx = static_cast<int>((static_cast<double>(currentMs) / 1000.0) * m_pcmSampleRate);
            int windowSize = 1024;
            int startIdx = std::max(0, centerIdx - windowSize / 2);
            int endIdx = std::min(static_cast<int>(m_pcmData.size()), startIdx + windowSize);

            if (endIdx - startIdx >= 256) {
                QVector<float> slice;
                slice.reserve(endIdx - startIdx);
                for (int i = startIdx; i < endIdx; ++i) {
                    slice.append(m_pcmData[i]);
                }

                // Feed real-time peaks to Equalizer VU meter
                if (m_equalizerWidget) {
                    float peak = 0.0f;
                    for (float s : slice) {
                        float a = std::abs(s);
                        if (a > peak) peak = a;
                    }
                    float eqGain = 1.0f;
                    if (!m_equalizerWidget->isBypassed()) {
                        eqGain = std::pow(10.0f, m_equalizerWidget->currentPreset().preAmpDb / 20.0f);
                    }
                    float peakL = std::clamp(peak * eqGain, 0.0f, 1.0f);
                    float peakR = std::clamp(peak * eqGain * 0.95f, 0.0f, 1.0f);
                    m_equalizerWidget->updateVuMeter(peakL, peakR);
                }

                if (m_spectrumWidget) {
                    QVector<float> fftBands = AudioProcessor::computeFftMagnitudes(slice, m_pcmSampleRate, 36);

                    // Modulate FFT bands by active filters (if not bypassed)
                    if (!m_isBypassActive) {
                        const int lowCut = m_sliderLowCut ? m_sliderLowCut->value() : 0;
                        const int highCut = m_sliderHighCut ? m_sliderHighCut->value() : 20000;
                        const int denoise = m_sliderDenoise ? m_sliderDenoise->value() : 0;
                        const bool voiceEnhance = m_chkVoiceEnhance && m_chkVoiceEnhance->isChecked();
                        const double voiceFreq = m_sliderVoiceFreq ? m_sliderVoiceFreq->value() : 3000.0;
                        const double voiceGainDb = m_sliderVoiceGain ? (m_sliderVoiceGain->value() / 10.0) : 3.5;
                        const bool deesser = m_chkDeesser && m_chkDeesser->isChecked();
                        const double deessFreq = m_sliderDeessFreq ? m_sliderDeessFreq->value() : 6500.0;
                        const double deessDepthDb = m_sliderDeessDepth ? (m_sliderDeessDepth->value() / 10.0) : -6.0;

                        // Apply filter attenuation/boost directly onto display bands
                        double minLog = std::log10(20.0);
                        double maxLog = std::log10(20000.0);
                        for (int b = 0; b < fftBands.size(); ++b) {
                            double frac = (static_cast<double>(b) + 0.5) / fftBands.size();
                            double freq = std::pow(10.0, minLog + frac * (maxLog - minLog));

                            if (lowCut > 0 && freq < lowCut) {
                                double att = std::pow(freq / lowCut, 2.0);
                                fftBands[b] *= static_cast<float>(att);
                            }
                            if (highCut > 0 && highCut < 20000 && freq > highCut) {
                                double att = std::pow(static_cast<double>(highCut) / freq, 2.0);
                                fftBands[b] *= static_cast<float>(att);
                            }
                            if (denoise > 0) {
                                fftBands[b] = std::max(0.0f, fftBands[b] - (denoise * 0.012f));
                            }
                            if (deesser && std::abs(freq - deessFreq) < 2200.0) {
                                const float att = static_cast<float>(std::pow(10.0, deessDepthDb / 20.0));
                                fftBands[b] *= std::clamp(att, 0.25f, 1.0f);
                            }
                            if (voiceEnhance && std::abs(freq - voiceFreq) < 1500.0) {
                                const float boost = static_cast<float>(std::pow(10.0, voiceGainDb / 20.0));
                                fftBands[b] = std::min(1.0f, fftBands[b] * std::clamp(boost, 1.0f, 1.8f));
                            }
                        }
                    }

                    m_spectrumWidget->setSpectrumFftData(fftBands);
                }
            }
        }

        // Update Filters Tab mini-player
        if (m_sliderSeekFilters && m_meta.durationMs > 0) {
            int sliderVal = static_cast<int>((static_cast<double>(currentMs) / m_meta.durationMs) * 1000.0);
            m_sliderSeekFilters->blockSignals(true);
            m_sliderSeekFilters->setValue(std::min(1000, std::max(0, sliderVal)));
            m_sliderSeekFilters->blockSignals(false);
        }
        if (m_lblTimeFilters) {
            m_lblTimeFilters->setText(QString("%1 / %2").arg(formatTime(currentMs), formatTime(m_meta.durationMs)));
        }

        // Loop behavior: in Tab 0 loop selection [startMs - endMs] when playing inside it,
        // or play through freely when auditioning outside [A, B]
        if (m_tabWidget && m_tabWidget->currentIndex() == 0 && m_loopSelectionOnly) {
            if (currentMs >= m_endMs || currentMs < m_startMs - 500) {
                double startSec = static_cast<double>(m_startMs) / 1000.0;
                mpv_command_string(m_previewMpv, QString("seek %1 absolute").arg(startSec).toUtf8().constData());
                applyPreviewFilters();
            }
        } else {
            if (m_meta.durationMs > 0 && currentMs >= m_meta.durationMs) {
                mpv_command_string(m_previewMpv, "seek 0 absolute");
                applyPreviewFilters();
            }
        }
    }
}

void AudioTrimDialog::onFormatChanged(int)
{
    updateFormatOptions();
    applyPreviewFilters();
}

void AudioTrimDialog::onSaveClicked()
{
    triggerSaveAs();
}

void AudioTrimDialog::onOverwriteClicked()
{
    triggerOverwrite(false);
}

bool AudioTrimDialog::triggerSaveAs()
{
    stopPreview();

    QFileInfo fi(m_filePath);
    QString fmt = m_comboFormat ? m_comboFormat->currentData().toString() : QStringLiteral("copy");
    QString ext = fmt;
    if (ext == "copy") {
        ext = fi.suffix();
    } else if (ext == "aac") {
        ext = QStringLiteral("m4a");
    }

    QString defaultName = fi.dir().filePath(QString("%1_processed.%2").arg(fi.completeBaseName(), ext));
    QString dest = QFileDialog::getSaveFileName(this, tr("Save Audio"), defaultName, QString("Audio (*.%1)").arg(ext));
    if (dest.isEmpty()) return false;

    return processAndSaveAudio(dest);
}

bool AudioTrimDialog::triggerOverwrite(bool skipConfirm)
{
    stopPreview();
    if (m_filePath.isEmpty()) return false;

    // If the user selected a different target format/container, route to Save As
    // so we never write a mismatched container under the original file extension.
    QString fmt = m_comboFormat ? m_comboFormat->currentData().toString() : QStringLiteral("copy");
    if (fmt != "copy") {
        const QString origExt = QFileInfo(m_filePath).suffix().toLower();
        const bool sameContainer = (fmt == origExt) || (fmt == "aac" && (origExt == "m4a" || origExt == "aac"));
        if (!sameContainer) {
            return triggerSaveAs();
        }
    }

    if (!skipConfirm) {
        if (!FramelessDialog::askConfirmation(
                this,
                tr("Overwrite Original File"),
                tr("Are you sure you want to overwrite the original audio file?\n\n%1\n\nA temporary backup is created on disk during processing to protect your data.").arg(m_filePath),
                tr("Overwrite"),
                tr("Cancel"),
                true)) {
            return false;
        }
    }

    return processAndSaveAudio(m_filePath);
}

bool AudioTrimDialog::processAndSaveAudio(const QString &dest)
{
    stopPreview();

    AudioTrimOptions opts;
    opts.startMs = m_startMs;
    opts.endMs = m_endMs;
    opts.fadeInSec = m_spinFadeIn->value();
    opts.fadeOutSec = m_spinFadeOut->value();
    opts.lowCutHz = m_sliderLowCut->value();
    opts.highCutHz = m_sliderHighCut ? m_sliderHighCut->value() : 20000;
    opts.denoiseDb = m_sliderDenoise->value();
    opts.dehumHz = m_comboDehum->currentData().toInt();
    opts.declick = m_chkDeclick->isChecked();
    opts.deesser = m_chkDeesser->isChecked();
    opts.deessFreqHz = m_sliderDeessFreq ? m_sliderDeessFreq->value() : 6500;
    opts.deessDepthDb = m_sliderDeessDepth ? (m_sliderDeessDepth->value() / 10.0) : -6.0;
    opts.voiceEnhancer = m_chkVoiceEnhance->isChecked();
    opts.voiceFreqHz = m_sliderVoiceFreq ? m_sliderVoiceFreq->value() : 3000;
    opts.voiceGainDb = m_sliderVoiceGain ? (m_sliderVoiceGain->value() / 10.0) : 3.5;
    opts.normalizeLoudness = m_chkNormalize->isChecked();
    opts.noiseGate = m_chkNoiseGate->isChecked();
    opts.outputFormat = m_comboFormat ? m_comboFormat->currentData().toString() : QStringLiteral("copy");
    opts.channelMode = static_cast<ChannelMode>(m_comboChannels ? m_comboChannels->currentData().toInt() : 0);
    opts.pitchSemitones = m_sliderPitch ? m_sliderPitch->value() : 0;
    opts.timeStretch = m_sliderSpeed ? (m_sliderSpeed->value() / 100.0) : 1.0;
    opts.reverseAudio = m_chkReverse && m_chkReverse->isChecked();
    opts.removeSilence = m_chkRemoveSilence && m_chkRemoveSilence->isChecked();
    opts.removeSilenceDb = m_sliderGapSilenceDb ? m_sliderGapSilenceDb->value() : -50;
    opts.removeSilenceMinSec = m_spinGapSilenceSec ? m_spinGapSilenceSec->value() : 0.5;
    opts.targetBitrateKbps = (m_comboBitrate && m_comboBitrate->isEnabled()) ? m_comboBitrate->currentData().toInt() : 0;
    opts.targetSampleRate = (m_comboSampleRate && m_comboSampleRate->isEnabled()) ? m_comboSampleRate->currentData().toInt() : 0;

    if (m_equalizerWidget && !m_equalizerWidget->isBypassed()) {
        const EqualizerPreset eq = m_equalizerWidget->currentPreset();
        bool hasActiveEq = (std::abs(eq.preAmpDb) > 0.05 || std::abs(eq.stereoWidth - 1.0) > 0.01);
        if (!hasActiveEq) {
            for (double g : eq.bandGainsDb) {
                if (std::abs(g) > 0.05) {
                    hasActiveEq = true;
                    break;
                }
            }
        }
        opts.equalizerEnabled = hasActiveEq;
        opts.equalizerPreset = eq;
    }

    opts.losslessCopy = (opts.outputFormat == "copy") &&
                        (opts.fadeInSec == 0.0) && (opts.fadeOutSec == 0.0) &&
                        (opts.lowCutHz == 0) && (opts.highCutHz >= 20000) &&
                        (opts.denoiseDb == 0) && (opts.dehumHz == 0) &&
                        !opts.declick && !opts.deesser &&
                        !opts.voiceEnhancer && !opts.normalizeLoudness && !opts.noiseGate &&
                        (opts.channelMode == ChannelMode::Original) &&
                        (opts.pitchSemitones == 0) && (opts.timeStretch == 1.0) &&
                        !opts.reverseAudio && !opts.removeSilence &&
                        !opts.equalizerEnabled &&
                        (opts.targetSampleRate == 0) && (opts.targetBitrateKbps == 0);

    m_progressBar->setVisible(true);
    m_progressBar->setValue(30);
    if (m_btnSummarySave) m_btnSummarySave->setEnabled(false);
    if (m_btnSummaryOverwrite) m_btnSummaryOverwrite->setEnabled(false);
    qApp->processEvents();

    bool success = AudioProcessor::trimAudio(m_filePath, dest, opts, [this](int prog) {
        m_progressBar->setValue(prog);
        qApp->processEvents();
    });

    m_progressBar->setVisible(false);
    if (m_btnSummarySave) m_btnSummarySave->setEnabled(true);
    updateSummaryTab();

    if (success) {
        m_savedPath = dest;
        if (QFileInfo(dest).canonicalFilePath() == QFileInfo(m_filePath).canonicalFilePath()) {
            // Reload the overwritten file so duration, waveform, and dirty state reflect the saved audio
            loadAudioFile(m_filePath);
        }
        FramelessDialog::showMessage(
            this,
            tr("Success"),
            tr("Audio saved successfully!\n%1").arg(dest),
            FramelessDialog::MessageSeverity::Info
        );
        if (!m_isEmbedded) {
            accept();
        }
        return true;
    } else {
        FramelessDialog::showMessage(
            this,
            tr("Error"),
            tr("Failed to process or export audio file. Please check permissions or format compatibility."),
            FramelessDialog::MessageSeverity::Error
        );
        return false;
    }
}

void AudioTrimDialog::onAutoDetectSilenceClicked()
{
    qint64 startMs = 0;
    qint64 endMs = m_meta.durationMs;
    const bool ok = AudioProcessor::detectAudioBoundaries(
        m_filePath, startMs, endMs, m_autoSilenceDb, 0.5, 100);
    if (ok) {
        m_startMs = startMs;
        m_endMs = endMs;
        if (m_waveform) {
            m_waveform->setSelection(m_startMs, m_endMs, m_meta.durationMs);
        }
        updateTimeLabels();
        m_lastUndoTimer.invalidate(); // Ensure Auto-Silence is always its own distinct Undo step
        applyPreviewFilters();
    } else if (m_btnAutoDetectSilence) {
        // Non-blocking feedback when no leading/trailing silence is detected
        const QString origText = tr("Auto-Silence");
        m_btnAutoDetectSilence->setText(tr("No Edge Silence"));
        QPointer<QPushButton> btn(m_btnAutoDetectSilence);
        QTimer::singleShot(1800, this, [btn, origText]() {
            if (btn) btn->setText(origText);
        });
    }
}

void AudioTrimDialog::onSplitCueClicked()
{
    stopPreview();
    QFileInfo fi(m_filePath);
    QString autoCuePath = fi.dir().filePath(fi.completeBaseName() + ".cue");
    QString cuePath = autoCuePath;

    if (!QFileInfo::exists(cuePath)) {
        cuePath = QFileDialog::getOpenFileName(this, tr("Select CUE Sheet File"), fi.dir().path(), tr("CUE Sheet (*.cue)"));
        if (cuePath.isEmpty()) return;
    }

    QList<CueTrack> tracks = AudioProcessor::parseCueSheet(cuePath, m_meta.durationMs);
    if (tracks.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("CUE Sheet Error"),
            tr("No valid tracks found in CUE file:\n%1").arg(cuePath),
            FramelessDialog::MessageSeverity::Warning
        );
        return;
    }

    if (!FramelessDialog::askConfirmation(
            this,
            tr("Split CUE Tracks"),
            tr("Found %1 tracks in CUE file.\nProceed with splitting into audio folder?").arg(tracks.size()))) {
        return;
    }

    QString outputDir = QFileDialog::getExistingDirectory(this, tr("Destination Directory"), fi.dir().path());
    if (outputDir.isEmpty()) return;

    m_progressBar->setVisible(true);
    m_progressBar->setValue(0);
    qApp->processEvents();

    bool success = AudioProcessor::splitCueSheet(m_filePath, cuePath, outputDir, [this](int cur, int tot, const QString &) {
        int pct = static_cast<int>((static_cast<double>(cur) / tot) * 100.0);
        m_progressBar->setValue(pct);
        qApp->processEvents();
    });

    m_progressBar->setVisible(false);

    if (success) {
        FramelessDialog::showMessage(
            this,
            tr("Success"),
            tr("Successfully split %1 tracks into destination folder:\n%2").arg(tracks.size()).arg(outputDir),
            FramelessDialog::MessageSeverity::Info
        );
    } else {
        FramelessDialog::showMessage(
            this,
            tr("Error"),
            tr("An error occurred while splitting tracks."),
            FramelessDialog::MessageSeverity::Error
        );
    }
}

void AudioTrimDialog::onResetPitchClicked()
{
    if (m_sliderPitch) {
        m_sliderPitch->setValue(0);
    }
}

void AudioTrimDialog::onResetSpeedClicked()
{
    if (m_sliderSpeed) {
        m_sliderSpeed->setValue(100);
    }
}
