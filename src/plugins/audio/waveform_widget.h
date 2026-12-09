#pragma once

#include <QWidget>
#include <QVector>
#include <QPaintEvent>

/**
 * @class WaveformWidget
 * @brief Interactive zoomable waveform canvas displaying amplitude peaks and [A - B] cut markers.
 */
class WaveformWidget : public QWidget {
    Q_OBJECT

public:
    explicit WaveformWidget(QWidget *parent = nullptr);

    void setPeaks(const QVector<float> &peaks);
    void setSelection(qint64 startMs, qint64 endMs, qint64 totalMs);
    void setCurrentPlayPosition(qint64 currentMs, qint64 totalMs);

    /**
     * @brief Zooms into the waveform by 2x around the given anchor timestamp (or playhead/center).
     * @param anchorMs Timestamp in milliseconds to keep anchored, or -1 for playhead/center.
     */
    void zoomIn(qint64 anchorMs = -1);

    /**
     * @brief Zooms out of the waveform by 2x around the given anchor timestamp (or center).
     * @param anchorMs Timestamp in milliseconds to keep anchored, or -1 for center.
     */
    void zoomOut(qint64 anchorMs = -1);

    /**
     * @brief Zooms the viewport tightly around the current [A - B] selection with small padding.
     */
    void zoomToSelection();

    /**
     * @brief Resets zoom to show the entire audio track (100%).
     */
    void resetZoom();

    /**
     * @brief Sets the visible time window [viewStartMs, viewEndMs].
     * @param viewStartMs Left edge timestamp in milliseconds.
     * @param viewEndMs Right edge timestamp in milliseconds.
     */
    void setViewRange(qint64 viewStartMs, qint64 viewEndMs);

    /**
     * @brief Returns the current visible viewport start timestamp in milliseconds.
     */
    qint64 viewStartMs() const { return m_viewStartMs; }

    /**
     * @brief Returns the current visible viewport end timestamp in milliseconds.
     */
    qint64 viewEndMs() const { return m_viewEndMs; }

signals:
    void rangeSelected(qint64 startMs, qint64 endMs);
    void seekRequested(qint64 posMs);
    void viewRangeChanged(qint64 viewStartMs, qint64 viewEndMs, qint64 totalMs);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    qint64 pixelToMs(int x) const;
    int msToPixel(qint64 ms) const;

    QVector<float> m_peaks;
    qint64 m_startMs;
    qint64 m_endMs;
    qint64 m_totalMs;
    qint64 m_currentMs;
    qint64 m_viewStartMs;
    qint64 m_viewEndMs;
    bool m_draggingStart;
    bool m_draggingEnd;
    bool m_draggingPan;
    int m_dragOriginX;
    qint64 m_panOriginViewStartMs;
};

