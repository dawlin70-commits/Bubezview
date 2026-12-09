/**
 * @file spectrum_widget.cpp
 * @brief Interactive frequency response and spectrum visualizer for Audio Studio filters.
 */

#include "spectrum_widget.h"
#include "theme_manager.h"
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <algorithm>
#include <cmath>

// ============================================================================
// SpectrumWidget Implementation
// ============================================================================
SpectrumWidget::SpectrumWidget(QWidget *parent)
    : QWidget(parent)
    , m_lowCutHz(0)
    , m_denoiseDb(0)
    , m_dehumHz(0)
    , m_voiceEnhance(false)
    , m_deesser(false)
    , m_voiceFreqHz(3000)
    , m_voiceGainDb(3.5)
    , m_deessFreqHz(6500)
    , m_deessDepthDb(-6.0)
    , m_highCutHz(0)
    , m_isPlaying(false)
    , m_activeDragNode(DragNode::None)
{
    m_realBands.fill(0.0f, 36);
    setFixedHeight(112);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);
    setToolTip(tr("Interactive 4-Node Acoustic Curve:\n• Drag Low-Cut (Blue) / High-Cut (Purple) horizontally\n• Drag Voice Presence (Green) and De-Esser (Yellow) in 2D (Frequency & Gain/Cut)"));
}

void SpectrumWidget::setFilterParameters(int lowCutHz, int denoiseDb, int dehumHz,
                                         bool voiceEnhance, bool deesser,
                                         int voiceFreqHz, double voiceGainDb,
                                         int deessFreqHz, double deessDepthDb,
                                         int highCutHz)
{
    m_lowCutHz = lowCutHz;
    m_denoiseDb = denoiseDb;
    m_dehumHz = dehumHz;
    m_voiceEnhance = voiceEnhance;
    m_deesser = deesser;
    m_voiceFreqHz = voiceFreqHz;
    m_voiceGainDb = voiceGainDb;
    m_deessFreqHz = deessFreqHz;
    m_deessDepthDb = deessDepthDb;
    m_highCutHz = highCutHz;
    update();
}

void SpectrumWidget::setSpectrumFftData(const QVector<float> &bands)
{
    if (bands.size() != m_realBands.size()) {
        m_realBands.resize(bands.size());
    }

    // Apply smooth attack and gentle decay per band
    for (int i = 0; i < bands.size(); ++i) {
        float target = bands[i];
        if (target > m_realBands[i]) {
            m_realBands[i] = m_realBands[i] * 0.35f + target * 0.65f; // Fast attack
        } else {
            m_realBands[i] = m_realBands[i] * 0.72f; // Smooth decay
        }
    }
    update();
}

void SpectrumWidget::setPlaying(bool playing)
{
    m_isPlaying = playing;
    if (!m_isPlaying) {
        m_realBands.fill(0.0f);
    }
    update();
}

double SpectrumWidget::freqToX(double freq) const
{
    if (freq <= 20.0) return 4.0;
    if (freq >= 20000.0) return static_cast<double>(width() - 4);
    double minLog = std::log10(20.0);
    double maxLog = std::log10(20000.0);
    double curLog = std::log10(freq);
    double frac = (curLog - minLog) / (maxLog - minLog);
    return 4.0 + frac * static_cast<double>(width() - 8);
}

double SpectrumWidget::xToFreq(double x) const
{
    if (x <= 4.0) return 20.0;
    if (x >= width() - 4) return 20000.0;
    double frac = (x - 4.0) / static_cast<double>(width() - 8);
    double minLog = std::log10(20.0);
    double maxLog = std::log10(20000.0);
    double curLog = minLog + frac * (maxLog - minLog);
    return std::pow(10.0, curLog);
}

void SpectrumWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    int w = width();
    int h = height();

    bool isDark = palette().window().color().lightness() < 128;

    // Theme palette colors
    QColor canvasBg = isDark ? QColor("#181b1f") : QColor("#ffffff");
    QColor canvasBorder = isDark ? QColor("#2a2f35") : QColor("#cbd5e1");
    QColor gridLineColor = isDark ? QColor("#24282f") : QColor("#e2e8f0");
    QColor gridTextColor = isDark ? QColor("#64748b") : QColor("#475569");
    QColor zeroDbLine = isDark ? QColor("#2d333b") : QColor("#cbd5e1");
    QColor zeroDbText = isDark ? QColor("#475569") : QColor("#64748b");
    QColor curveColor = isDark ? QColor("#61afef") : QColor("#0284c7");
    QColor curveFillStart = isDark ? QColor(97, 175, 239, 45) : QColor(2, 132, 199, 45);
    QColor curveFillEnd = isDark ? QColor(97, 175, 239, 5) : QColor(2, 132, 199, 5);
    QColor barGradTop = isDark ? QColor(97, 175, 239, 90) : QColor(2, 132, 199, 95);
    QColor barGradBottom = isDark ? QColor(16, 185, 129, 25) : QColor(16, 185, 129, 30);

    // 1. Canvas background
    QRect bgRect(0, 0, w, h);
    p.setPen(QPen(canvasBorder, 1));
    p.setBrush(canvasBg);
    p.drawRoundedRect(bgRect.adjusted(0, 0, -1, -1), 6, 6);

    // 2. Frequency grid lines (logarithmic scale)
    const struct GridFreq {
        double freq;
        const char *label;
    } gridFreqs[] = {
        {50.0, "50"}, {100.0, "100"}, {250.0, "250"}, {500.0, "500"},
        {1000.0, "1k"}, {2000.0, "2k"}, {5000.0, "5k"}, {10000.0, "10k"}
    };

    p.setFont(QFont("sans-serif", 8));
    for (const auto &gf : gridFreqs) {
        int x = static_cast<int>(freqToX(gf.freq));
        p.setPen(QPen(gridLineColor, 1, Qt::DotLine));
        p.drawLine(x, 4, x, h - 18);
        p.setPen(gridTextColor);
        p.drawText(x - 14, h - 4, QString::fromLatin1(gf.label));
    }

    // 3. dB Reference Lines (0 dB at y = 48)
    int y0db = 48;
    p.setPen(QPen(zeroDbLine, 1, Qt::DashLine));
    p.drawLine(4, y0db, w - 4, y0db);
    p.setPen(zeroDbText);
    p.drawText(6, y0db - 3, "0 dB");

    // 4. Real FFT Spectrum Bars
    if (m_isPlaying && !m_realBands.isEmpty()) {
        int numBars = m_realBands.size();
        double barWidth = static_cast<double>(w - 8) / numBars;
        for (int i = 0; i < numBars; ++i) {
            double barX = 4.0 + i * barWidth;
            float energy = m_realBands[i];
            if (energy > 0.015f) {
                int barH = static_cast<int>(energy * (h - 52));
                barH = std::clamp(barH, 2, h - 52);
                QRectF barRect(barX + 1, h - 18 - barH, barWidth - 2, barH);

                QLinearGradient grad(barRect.topLeft(), barRect.bottomLeft());
                grad.setColorAt(0.0, barGradTop);
                grad.setColorAt(1.0, barGradBottom);
                p.fillRect(barRect, grad);
            }
        }
    }

    // 5. Frequency Response Curve
    QPainterPath curvePath;
    QPainterPath fillPath;
    bool pathStarted = false;

    for (int x = 4; x <= w - 4; x += 2) {
        double freq = xToFreq(x);
        double gainDb = 0.0;

        // Low-cut rolloff (-24 dB / octave below cutoff)
        if (m_lowCutHz > 0 && freq < m_lowCutHz) {
            double octaves = std::log2(static_cast<double>(m_lowCutHz) / std::max(10.0, freq));
            gainDb -= octaves * 24.0;
        }

        // High-cut rolloff (-24 dB / octave above cutoff)
        if (m_highCutHz > 0 && m_highCutHz < 20000 && freq > m_highCutHz) {
            double octaves = std::log2(freq / static_cast<double>(m_highCutHz));
            gainDb -= octaves * 24.0;
        }

        // De-hum notch at 50Hz / 60Hz
        if (m_dehumHz > 0) {
            double diff = std::abs(freq - m_dehumHz);
            if (diff < 15.0) {
                gainDb -= 20.0 * (1.0 - diff / 15.0);
            }
        }

        // Parametric Voice presence boost (bell curve)
        if (m_voiceEnhance && m_voiceGainDb > 0.05) {
            double octDist = std::log2(freq / std::max(20, m_voiceFreqHz));
            gainDb += m_voiceGainDb * std::exp(-0.5 * std::pow(octDist / 0.5, 2));
        }

        // Parametric De-esser sibilance attenuation (bell dip)
        if (m_deesser && m_deessDepthDb < -0.05) {
            double octDist = std::log2(freq / std::max(20, m_deessFreqHz));
            gainDb += m_deessDepthDb * std::exp(-0.5 * std::pow(octDist / 0.45, 2));
        }

        // Noise floor attenuation indicator
        if (m_denoiseDb > 0) {
            gainDb -= (m_denoiseDb * 0.1);
        }

        gainDb = std::max(-30.0, std::min(14.0, gainDb));
        int y = y0db - static_cast<int>(gainDb * 2.6);
        y = std::max(6, std::min(h - 20, y));

        if (!pathStarted) {
            curvePath.moveTo(x, y);
            fillPath.moveTo(x, h - 18);
            fillPath.lineTo(x, y);
            pathStarted = true;
        } else {
            curvePath.lineTo(x, y);
            fillPath.lineTo(x, y);
        }
    }

    fillPath.lineTo(w - 4, h - 18);
    fillPath.closeSubpath();

    // Fill under curve
    QLinearGradient fillGrad(0, 0, 0, h);
    fillGrad.setColorAt(0.0, curveFillStart);
    fillGrad.setColorAt(1.0, curveFillEnd);
    p.fillPath(fillPath, fillGrad);

    // Draw main curve line
    p.setPen(QPen(curveColor, 2.2));
    p.drawPath(curvePath);

    // 6. Draw 4 Interactive Parametric Nodes

    // --- Node 1: Low-Cut Filter ---
    if (m_lowCutHz > 0) {
        int cutX = static_cast<int>(freqToX(m_lowCutHz));
        p.setPen(QPen(QColor("#38bdf8"), 1.8, Qt::DashLine));
        p.drawLine(cutX, 4, cutX, h - 18);

        // Handle
        p.setBrush(QColor("#0284c7"));
        p.setPen(QPen(QColor("#ffffff"), 1.8));
        p.drawEllipse(QPoint(cutX, y0db), 6, 6);

        QRect markerRect(cutX - 28, 6, 56, 16);
        p.setPen(QColor("#0284c7"));
        p.setBrush(isDark ? QColor("#0f172a") : QColor("#e0f2fe"));
        p.drawRoundedRect(markerRect, 3, 3);
        p.setPen(QColor("#38bdf8"));
        p.setFont(QFont("sans-serif", 7, QFont::Bold));
        p.drawText(markerRect, Qt::AlignCenter, QString("%1 Hz").arg(m_lowCutHz));
    }

    // --- Node 2: Voice Presence Bell ---
    if (m_voiceEnhance) {
        int vx = static_cast<int>(freqToX(m_voiceFreqHz));
        int vy = y0db - static_cast<int>(m_voiceGainDb * 2.6);
        vy = std::clamp(vy, 10, h - 24);

        // Glowing outer halo
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(16, 185, 129, 60));
        p.drawEllipse(QPoint(vx, vy), 10, 10);

        // Node handle
        p.setPen(QPen(QColor("#ffffff"), 2));
        p.setBrush(QColor("#10b981"));
        p.drawEllipse(QPoint(vx, vy), 6, 6);

        // Floating badge
        QRect voiceBadge(vx - 36, vy - 20, 72, 16);
        p.setPen(QColor("#059669"));
        p.setBrush(isDark ? QColor("#064e3b") : QColor("#d1fae5"));
        p.drawRoundedRect(voiceBadge, 3, 3);
        p.setPen(QColor("#10b981"));
        p.setFont(QFont("sans-serif", 7, QFont::Bold));
        p.drawText(voiceBadge, Qt::AlignCenter, QString("+%1dB @ %2k").arg(m_voiceGainDb, 0, 'f', 1).arg(m_voiceFreqHz / 1000.0, 0, 'f', 1));
    }

    // --- Node 3: De-Esser Notch ---
    if (m_deesser) {
        int dx = static_cast<int>(freqToX(m_deessFreqHz));
        int dy = y0db - static_cast<int>(m_deessDepthDb * 2.6);
        dy = std::clamp(dy, 10, h - 24);

        // Glowing outer halo
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(245, 158, 11, 60));
        p.drawEllipse(QPoint(dx, dy), 10, 10);

        // Node handle
        p.setPen(QPen(QColor("#ffffff"), 2));
        p.setBrush(QColor("#f59e0b"));
        p.drawEllipse(QPoint(dx, dy), 6, 6);

        // Floating badge
        QRect deessBadge(dx - 36, dy + 10, 72, 16);
        p.setPen(QColor("#d97706"));
        p.setBrush(isDark ? QColor("#451a03") : QColor("#fef3c7"));
        p.drawRoundedRect(deessBadge, 3, 3);
        p.setPen(QColor("#f59e0b"));
        p.setFont(QFont("sans-serif", 7, QFont::Bold));
        p.drawText(deessBadge, Qt::AlignCenter, QString("%1dB @ %2k").arg(m_deessDepthDb, 0, 'f', 1).arg(m_deessFreqHz / 1000.0, 0, 'f', 1));
    }

    // --- Node 4: High-Cut Filter ---
    if (m_highCutHz > 0 && m_highCutHz < 20000) {
        int hx = static_cast<int>(freqToX(m_highCutHz));
        p.setPen(QPen(QColor("#c084fc"), 1.8, Qt::DashLine));
        p.drawLine(hx, 4, hx, h - 18);

        // Handle
        p.setBrush(QColor("#9333ea"));
        p.setPen(QPen(QColor("#ffffff"), 1.8));
        p.drawEllipse(QPoint(hx, y0db), 6, 6);

        QRect markerRect(hx - 28, 6, 56, 16);
        p.setPen(QColor("#9333ea"));
        p.setBrush(isDark ? QColor("#3b0764") : QColor("#f3e8ff"));
        p.drawRoundedRect(markerRect, 3, 3);
        p.setPen(QColor("#c084fc"));
        p.setFont(QFont("sans-serif", 7, QFont::Bold));
        p.drawText(markerRect, Qt::AlignCenter, QString("%1 kHz").arg(m_highCutHz / 1000.0, 0, 'f', 1));
    }
}

void SpectrumWidget::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) return;

    QPoint pos = event->pos();
    int y0db = 48;

    // Check hit tests for the 4 nodes
    QPoint voicePt(static_cast<int>(freqToX(m_voiceFreqHz)), y0db - static_cast<int>(m_voiceGainDb * 2.6));
    QPoint deessPt(static_cast<int>(freqToX(m_deessFreqHz)), y0db - static_cast<int>(m_deessDepthDb * 2.6));
    int lowCutX = (m_lowCutHz > 0) ? static_cast<int>(freqToX(m_lowCutHz)) : static_cast<int>(freqToX(40));
    int highCutX = (m_highCutHz > 0 && m_highCutHz < 20000) ? static_cast<int>(freqToX(m_highCutHz)) : static_cast<int>(freqToX(18000));

    auto dist = [](const QPoint &a, const QPoint &b) {
        return std::sqrt(std::pow(a.x() - b.x(), 2) + std::pow(a.y() - b.y(), 2));
    };

    if (m_voiceEnhance && dist(pos, voicePt) <= 16.0) {
        m_activeDragNode = DragNode::Voice;
    } else if (m_deesser && dist(pos, deessPt) <= 16.0) {
        m_activeDragNode = DragNode::DeEsser;
    } else if (std::abs(pos.x() - lowCutX) <= 14) {
        m_activeDragNode = DragNode::LowCut;
    } else if (m_highCutHz > 0 && std::abs(pos.x() - highCutX) <= 14) {
        m_activeDragNode = DragNode::HighCut;
    } else {
        // Quick assign by region clicked
        double clickedFreq = xToFreq(pos.x());
        if (clickedFreq < 400.0) {
            m_activeDragNode = DragNode::LowCut;
            m_lowCutHz = std::clamp(static_cast<int>(clickedFreq), 0, 500);
            emit lowCutChanged(m_lowCutHz);
            update();
        } else if (clickedFreq > 12000.0) {
            m_activeDragNode = DragNode::HighCut;
            m_highCutHz = std::clamp(static_cast<int>(clickedFreq), 4000, 20000);
            emit highCutChanged(m_highCutHz);
            update();
        } else if (clickedFreq >= 800.0 && clickedFreq <= 4500.0) {
            m_activeDragNode = DragNode::Voice;
            m_voiceFreqHz = std::clamp(static_cast<int>(clickedFreq), 1000, 5000);
            m_voiceGainDb = std::clamp((y0db - pos.y()) / 2.6, 1.0, 12.0);
            m_voiceEnhance = true;
            emit voiceParamChanged(m_voiceFreqHz, m_voiceGainDb);
            update();
        } else {
            m_activeDragNode = DragNode::DeEsser;
            m_deessFreqHz = std::clamp(static_cast<int>(clickedFreq), 4000, 10000);
            m_deessDepthDb = std::clamp((y0db - pos.y()) / 2.6, -18.0, -1.0);
            m_deesser = true;
            emit deessParamChanged(m_deessFreqHz, m_deessDepthDb);
            update();
        }
    }
}

void SpectrumWidget::mouseMoveEvent(QMouseEvent *event)
{
    QPoint pos = event->pos();
    int y0db = 48;

    if (m_activeDragNode == DragNode::None) {
        // Update cursor icon on hover over nodes
        QPoint voicePt(static_cast<int>(freqToX(m_voiceFreqHz)), y0db - static_cast<int>(m_voiceGainDb * 2.6));
        QPoint deessPt(static_cast<int>(freqToX(m_deessFreqHz)), y0db - static_cast<int>(m_deessDepthDb * 2.6));
        int lowCutX = (m_lowCutHz > 0) ? static_cast<int>(freqToX(m_lowCutHz)) : -100;
        int highCutX = (m_highCutHz > 0 && m_highCutHz < 20000) ? static_cast<int>(freqToX(m_highCutHz)) : -100;

        auto dist = [](const QPoint &a, const QPoint &b) {
            return std::sqrt(std::pow(a.x() - b.x(), 2) + std::pow(a.y() - b.y(), 2));
        };

        if ((m_voiceEnhance && dist(pos, voicePt) <= 16.0) ||
            (m_deesser && dist(pos, deessPt) <= 16.0)) {
            setCursor(Qt::SizeAllCursor);
        } else if (std::abs(pos.x() - lowCutX) <= 12 || std::abs(pos.x() - highCutX) <= 12) {
            setCursor(Qt::SizeHorCursor);
        } else {
            setCursor(Qt::CrossCursor);
        }
        return;
    }

    if (m_activeDragNode == DragNode::LowCut) {
        int hz = std::clamp(static_cast<int>(xToFreq(pos.x())), 0, 500);
        m_lowCutHz = hz;
        emit lowCutChanged(hz);
        update();
    } else if (m_activeDragNode == DragNode::HighCut) {
        int hz = std::clamp(static_cast<int>(xToFreq(pos.x())), 4000, 20000);
        m_highCutHz = hz;
        emit highCutChanged(hz);
        update();
    } else if (m_activeDragNode == DragNode::Voice) {
        int freq = std::clamp(static_cast<int>(xToFreq(pos.x())), 1000, 5000);
        double gain = std::clamp((y0db - pos.y()) / 2.6, 0.5, 12.0);
        m_voiceFreqHz = freq;
        m_voiceGainDb = gain;
        m_voiceEnhance = true;
        emit voiceParamChanged(m_voiceFreqHz, m_voiceGainDb);
        update();
    } else if (m_activeDragNode == DragNode::DeEsser) {
        int freq = std::clamp(static_cast<int>(xToFreq(pos.x())), 4000, 10000);
        double depth = std::clamp((y0db - pos.y()) / 2.6, -18.0, -1.0);
        m_deessFreqHz = freq;
        m_deessDepthDb = depth;
        m_deesser = true;
        emit deessParamChanged(m_deessFreqHz, m_deessDepthDb);
        update();
    }
}

void SpectrumWidget::mouseReleaseEvent(QMouseEvent *)
{
    m_activeDragNode = DragNode::None;
    setCursor(Qt::CrossCursor);
}

