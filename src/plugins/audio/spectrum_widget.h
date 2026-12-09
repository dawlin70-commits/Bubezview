#pragma once

#include <QWidget>
#include <QVector>
#include <QPaintEvent>

/**
 * @class SpectrumWidget
 * @brief Interactive frequency response curve and audio spectrum visualizer (20Hz - 20kHz).
 */
class SpectrumWidget : public QWidget {
    Q_OBJECT

public:
    explicit SpectrumWidget(QWidget *parent = nullptr);

    /**
     * @brief Updates filter parameters to dynamically draw the frequency response curve.
     * @param lowCutHz Cutoff frequency for highpass filter in Hz.
     * @param denoiseDb Spectral noise reduction attenuation in dB.
     * @param dehumHz Mains hum notch filter frequency (0, 50, 60).
     * @param voiceEnhance True if 3kHz voice presence boost is active.
     * @param deesser True if high-frequency sibilance dip (5-8kHz) is active.
     */
    void setFilterParameters(int lowCutHz, int denoiseDb, int dehumHz,
                             bool voiceEnhance, bool deesser = false,
                             int voiceFreqHz = 3000, double voiceGainDb = 3.5,
                             int deessFreqHz = 6500, double deessDepthDb = -6.0,
                             int highCutHz = 0);

    /**
     * @brief Sets live FFT spectrum band magnitudes computed from actual audio playback.
     * @param bands Normalized energy magnitudes (0.0 to 1.0) for each frequency band.
     */
    void setSpectrumFftData(const QVector<float> &bands);

    /**
     * @brief Toggles live animated audio activity bars.
     * @param playing True if audio preview is playing.
     */
    void setPlaying(bool playing);

signals:
    void lowCutChanged(int hz);
    void voiceParamChanged(int freqHz, double gainDb);
    void deessParamChanged(int freqHz, double depthDb);
    void highCutChanged(int hz);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    double freqToX(double freq) const;
    double xToFreq(double x) const;

    enum class DragNode { None, LowCut, Voice, DeEsser, HighCut };

    int m_lowCutHz;
    int m_denoiseDb;
    int m_dehumHz;
    bool m_voiceEnhance;
    bool m_deesser;
    int m_voiceFreqHz;
    double m_voiceGainDb;
    int m_deessFreqHz;
    double m_deessDepthDb;
    int m_highCutHz;
    bool m_isPlaying;
    DragNode m_activeDragNode;
    QVector<float> m_realBands;
};

