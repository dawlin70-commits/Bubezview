/**
 * @file waveform_widget.cpp
 * @brief Interactive zoomable waveform canvas for Audio Studio trimming.
 */

#include "waveform_widget.h"
#include "theme_manager.h"
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

// ============================================================================
// WaveformWidget Implementation
// ============================================================================
WaveformWidget::WaveformWidget(QWidget *parent)
    : QWidget(parent)
    , m_startMs(0)
    , m_endMs(0)
    , m_totalMs(1)
    , m_currentMs(0)
    , m_viewStartMs(0)
    , m_viewEndMs(1)
    , m_draggingStart(false)
    , m_draggingEnd(false)
    , m_draggingPan(false)
    , m_dragOriginX(0)
    , m_panOriginViewStartMs(0)
{
    setFixedHeight(132);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setToolTip(tr("Click anywhere to play from that point • Drag [A]/[B] markers to trim • Mouse wheel to zoom • Shift+drag to pan"));
}

void WaveformWidget::setPeaks(const QVector<float> &peaks)
{
    m_peaks = peaks;
    update();
}

void WaveformWidget::setSelection(qint64 startMs, qint64 endMs, qint64 totalMs)
{
    const bool totalChanged = (m_totalMs != qMax<qint64>(1, totalMs));
    m_totalMs = qMax<qint64>(1, totalMs);
    m_startMs = qBound<qint64>(0, startMs, m_totalMs);
    m_endMs = qBound<qint64>(m_startMs, endMs, m_totalMs);
    if (totalChanged || m_viewEndMs <= m_viewStartMs || m_viewEndMs > m_totalMs) {
        m_viewStartMs = 0;
        m_viewEndMs = m_totalMs;
        emit viewRangeChanged(m_viewStartMs, m_viewEndMs, m_totalMs);
    }
    update();
}

void WaveformWidget::setCurrentPlayPosition(qint64 currentMs, qint64 totalMs)
{
    m_currentMs = currentMs;
    m_totalMs = qMax<qint64>(1, totalMs);
    update();
}

void WaveformWidget::zoomIn(qint64 anchorMs)
{
    const qint64 viewSpan = qMax<qint64>(1, m_viewEndMs - m_viewStartMs);
    const qint64 minSpan = qMin<qint64>(m_totalMs, 500); // Down to 0.5s window
    const qint64 newSpan = qMax<qint64>(minSpan, viewSpan / 2);
    if (newSpan >= viewSpan) return;

    qint64 anchor = anchorMs;
    if (anchor < 0) {
        anchor = (m_currentMs >= m_viewStartMs && m_currentMs <= m_viewEndMs)
                     ? m_currentMs
                     : (m_viewStartMs + viewSpan / 2);
    }
    const double ratio = static_cast<double>(anchor - m_viewStartMs) / static_cast<double>(viewSpan);
    qint64 newStart = anchor - static_cast<qint64>(ratio * newSpan);
    newStart = qBound<qint64>(0, newStart, qMax<qint64>(0, m_totalMs - newSpan));
    setViewRange(newStart, newStart + newSpan);
}

void WaveformWidget::zoomOut(qint64 anchorMs)
{
    const qint64 viewSpan = qMax<qint64>(1, m_viewEndMs - m_viewStartMs);
    if (viewSpan >= m_totalMs) return;
    const qint64 newSpan = qMin<qint64>(m_totalMs, viewSpan * 2);

    qint64 anchor = (anchorMs >= 0) ? anchorMs : (m_viewStartMs + viewSpan / 2);
    const double ratio = static_cast<double>(anchor - m_viewStartMs) / static_cast<double>(viewSpan);
    qint64 newStart = anchor - static_cast<qint64>(ratio * newSpan);
    newStart = qBound<qint64>(0, newStart, qMax<qint64>(0, m_totalMs - newSpan));
    setViewRange(newStart, newStart + newSpan);
}

void WaveformWidget::zoomToSelection()
{
    if (m_totalMs <= 1) return;
    const qint64 selSpan = qMax<qint64>(500, m_endMs - m_startMs);
    const qint64 pad = qMax<qint64>(200, selSpan / 12);
    qint64 newStart = qMax<qint64>(0, m_startMs - pad);
    qint64 newEnd = qMin<qint64>(m_totalMs, m_endMs + pad);
    setViewRange(newStart, newEnd);
}

void WaveformWidget::resetZoom()
{
    setViewRange(0, m_totalMs);
}

void WaveformWidget::setViewRange(qint64 viewStartMs, qint64 viewEndMs)
{
    qint64 s = qBound<qint64>(0, viewStartMs, m_totalMs);
    qint64 e = qBound<qint64>(s + 1, viewEndMs, m_totalMs);
    if (e - s < qMin<qint64>(m_totalMs, 500)) {
        e = qMin<qint64>(m_totalMs, s + qMin<qint64>(m_totalMs, 500));
        s = qMax<qint64>(0, e - qMin<qint64>(m_totalMs, 500));
    }
    if (s == m_viewStartMs && e == m_viewEndMs) return;
    m_viewStartMs = s;
    m_viewEndMs = e;
    emit viewRangeChanged(m_viewStartMs, m_viewEndMs, m_totalMs);
    update();
}

qint64 WaveformWidget::pixelToMs(int x) const
{
    if (width() <= 0) return m_viewStartMs;
    const double fraction = static_cast<double>(qBound(0, x, width())) / static_cast<double>(width());
    const qint64 viewSpan = qMax<qint64>(1, m_viewEndMs - m_viewStartMs);
    return m_viewStartMs + static_cast<qint64>(fraction * viewSpan);
}

int WaveformWidget::msToPixel(qint64 ms) const
{
    const qint64 viewSpan = qMax<qint64>(1, m_viewEndMs - m_viewStartMs);
    const double fraction = static_cast<double>(ms - m_viewStartMs) / static_cast<double>(viewSpan);
    return static_cast<int>(fraction * width());
}

void WaveformWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    int w = width();
    int h = height();
    int cy = h / 2;

    ThemePreset preset = ThemeManager::currentPreset();
    QColor canvasBg("#1a1d21");
    QColor canvasBorder("#2a2f35");
    QColor baselineColor("#2a2f35");
    QColor barInactive("#47515f");
    QColor barActive("#61afef");
    QColor regionColor(97, 175, 239, 40);
    QColor rulerText("#94a3b8");

    if (preset == ThemePreset::BreezeDark) {
        canvasBg = QColor("#151719");
        canvasBorder = QColor("#23272b");
        baselineColor = QColor("#23272b");
        barInactive = QColor("#3e444b");
        barActive = QColor("#3daee9");
        regionColor = QColor(61, 174, 233, 40);
    } else if (preset == ThemePreset::ModernLight) {
        canvasBg = QColor("#ffffff");
        canvasBorder = QColor("#d2d2d7");
        baselineColor = QColor("#e5e5ea");
        barInactive = QColor("#c7c7cc");
        barActive = QColor("#007aff");
        regionColor = QColor(0, 122, 255, 40);
        rulerText = QColor("#64748b");
    } else if (preset == ThemePreset::BreezeLight) {
        canvasBg = QColor("#fcfcfc");
        canvasBorder = QColor("#bdc3c7");
        baselineColor = QColor("#d8dbde");
        barInactive = QColor("#bdc3c7");
        barActive = QColor("#3daee9");
        regionColor = QColor(61, 174, 233, 40);
        rulerText = QColor("#64748b");
    }

    // Background canvas with subtle rounded border
    p.setPen(QPen(canvasBorder, 1));
    p.setBrush(canvasBg);
    p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 6, 6);

    int startX = msToPixel(m_startMs);
    int endX = msToPixel(m_endMs);

    // Selected region highlight clamped to visible viewport
    int clampedStart = qBound(1, startX, w - 1);
    int clampedEnd = qBound(1, endX, w - 1);
    if (clampedEnd > clampedStart) {
        p.fillRect(QRect(clampedStart, 1, clampedEnd - clampedStart, h - 2), regionColor);
    }

    // Center baseline
    p.setPen(QPen(baselineColor, 1));
    p.drawLine(0, cy, w, cy);

    // Render high-resolution visible slice of waveform peaks
    if (!m_peaks.isEmpty() && m_totalMs > 0 && w > 4) {
        const int totalPeaks = m_peaks.size();
        const double startFrac = static_cast<double>(m_viewStartMs) / static_cast<double>(m_totalMs);
        const double endFrac = static_cast<double>(m_viewEndMs) / static_cast<double>(m_totalMs);
        const int drawCols = qMax(1, w / 2); // 2px crisp bars
        const double colWidth = static_cast<double>(w) / static_cast<double>(drawCols);

        for (int c = 0; c < drawCols; ++c) {
            const double f0 = startFrac + (static_cast<double>(c) / drawCols) * (endFrac - startFrac);
            const double f1 = startFrac + (static_cast<double>(c + 1) / drawCols) * (endFrac - startFrac);
            const int idx0 = qBound(0, static_cast<int>(f0 * totalPeaks), totalPeaks - 1);
            const int idx1 = qBound(idx0, static_cast<int>(f1 * totalPeaks), totalPeaks - 1);

            float peakVal = 0.0f;
            for (int k = idx0; k <= idx1; ++k) {
                if (m_peaks[k] > peakVal) peakVal = m_peaks[k];
            }

            const double bx = c * colWidth + colWidth * 0.5;
            const double barH = peakVal * (h - 26);
            const double y1 = cy - barH / 2.0;
            const double y2 = cy + barH / 2.0;

            const bool inRange = (bx >= startX && bx <= endX);
            p.setPen(QPen(inRange ? barActive : barInactive, qMax(1.0, colWidth - 0.8)));
            p.drawLine(QPointF(bx, y1), QPointF(bx, y2));
        }
    }

    // Current playhead line (visible when inside viewport)
    if (m_currentMs >= m_viewStartMs && m_currentMs <= m_viewEndMs && m_currentMs <= m_totalMs) {
        int playX = msToPixel(m_currentMs);
        p.setPen(QPen(QColor("#ef4444"), 2));
        p.drawLine(playX, 2, playX, h - 2);
    }

    // Marker [A (only draw if inside visible viewport)
    if (startX >= -12 && startX <= w + 12) {
        p.setPen(QPen(QColor("#10b981"), 2));
        p.drawLine(startX, 0, startX, h);
        p.setBrush(QColor("#10b981"));
        QPolygon headA;
        headA << QPoint(startX, 0) << QPoint(startX + 12, 0) << QPoint(startX, 16);
        p.drawPolygon(headA);
    }

    // Marker B] (only draw if inside visible viewport)
    if (endX >= -12 && endX <= w + 12) {
        p.setPen(QPen(QColor("#f59e0b"), 2));
        p.drawLine(endX, 0, endX, h);
        p.setBrush(QColor("#f59e0b"));
        QPolygon headB;
        headB << QPoint(endX, 0) << QPoint(endX - 12, 0) << QPoint(endX, 16);
        p.drawPolygon(headB);
    }

    // Subtle zoom indicator badge in bottom-right corner when zoomed in
    const qint64 viewSpan = qMax<qint64>(1, m_viewEndMs - m_viewStartMs);
    if (viewSpan < m_totalMs) {
        const double zoomMult = static_cast<double>(m_totalMs) / static_cast<double>(viewSpan);
        QFont f = font();
        f.setPixelSize(10);
        f.setBold(true);
        p.setFont(f);
        p.setPen(rulerText);
        p.drawText(QRect(w - 64, h - 18, 58, 15), Qt::AlignRight | Qt::AlignVCenter,
                   QString("%1x").arg(zoomMult, 0, 'f', 1));
    }
}

void WaveformWidget::mousePressEvent(QMouseEvent *event)
{
    int x = event->pos().x();
    int startX = msToPixel(m_startMs);
    int endX = msToPixel(m_endMs);

    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && (event->modifiers() & Qt::ShiftModifier))) {
        m_draggingPan = true;
        m_dragOriginX = x;
        m_panOriginViewStartMs = m_viewStartMs;
        setCursor(Qt::ClosedHandCursor);
        return;
    }

    if (std::abs(x - startX) <= 10) {
        m_draggingStart = true;
    } else if (std::abs(x - endX) <= 10) {
        m_draggingEnd = true;
    } else if (event->button() == Qt::LeftButton) {
        qint64 clickedMs = pixelToMs(x);
        m_currentMs = clickedMs;
        update();
        emit seekRequested(clickedMs);
    }
}

void WaveformWidget::mouseMoveEvent(QMouseEvent *event)
{
    int x = event->pos().x();
    int startX = msToPixel(m_startMs);
    int endX = msToPixel(m_endMs);

    if (m_draggingPan && width() > 0) {
        const qint64 viewSpan = qMax<qint64>(1, m_viewEndMs - m_viewStartMs);
        const qint64 deltaMs = static_cast<qint64>(
            (static_cast<double>(m_dragOriginX - x) / static_cast<double>(width())) * viewSpan);
        qint64 newStart = qBound<qint64>(0, m_panOriginViewStartMs + deltaMs, qMax<qint64>(0, m_totalMs - viewSpan));
        setViewRange(newStart, newStart + viewSpan);
        return;
    }

    if (m_draggingStart) {
        qint64 newStart = qBound<qint64>(0, pixelToMs(x), m_endMs - 100);
        m_startMs = newStart;
        emit rangeSelected(m_startMs, m_endMs);
        update();
    } else if (m_draggingEnd) {
        qint64 newEnd = qBound<qint64>(m_startMs + 100, pixelToMs(x), m_totalMs);
        m_endMs = newEnd;
        emit rangeSelected(m_startMs, m_endMs);
        update();
    } else {
        if (std::abs(x - startX) <= 10 || std::abs(x - endX) <= 10) {
            setCursor(Qt::SizeHorCursor);
        } else {
            setCursor(Qt::PointingHandCursor);
        }
    }
}

void WaveformWidget::mouseReleaseEvent(QMouseEvent *)
{
    m_draggingStart = false;
    m_draggingEnd = false;
    m_draggingPan = false;
    setCursor(Qt::PointingHandCursor);
}

void WaveformWidget::wheelEvent(QWheelEvent *event)
{
    const qint64 anchorMs = pixelToMs(static_cast<int>(event->position().x()));
    if (event->angleDelta().y() > 0) {
        zoomIn(anchorMs);
    } else if (event->angleDelta().y() < 0) {
        zoomOut(anchorMs);
    }
    event->accept();
}

