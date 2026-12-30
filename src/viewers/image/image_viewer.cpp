/**
 * @file image_viewer.cpp
 * @brief Implementation of ImageViewer with virtualized QAbstractScrollArea and OpenGL GPU viewport.
 */

#include "image_viewer.h"
#include "gpu_image_canvas.h"
#include "core/interfaces/i_image_studio_plugin.h"
#include "gpu_acceleration_manager.h"
#include "theme_manager.h"

#include <QColorSpace>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImageReader>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QTransform>

#include <algorithm>
#include <cmath>

/**
 * @class ImageStageScrollArea
 * @brief Virtualized photo stage hosting either GpuImageViewport (OpenGL) or a zero-bloat QPainter fallback.
 *
 * Keeps the physical viewport strictly bounded to window dimensions while simulating arbitrary
 * virtual canvas sizes (2% to 3200% zoom) via QScrollBar ranges, completely eliminating gigantic
 * scaled QPixmap allocations and CPU resize freezes.
 */
class ImageStageScrollArea : public QAbstractScrollArea
{
public:
    explicit ImageStageScrollArea(ImageViewer *viewer, QWidget *parent = nullptr)
        : QAbstractScrollArea(parent)
        , m_viewer(viewer)
    {
        setFrameShape(QFrame::NoFrame);
        setFocusPolicy(Qt::StrongFocus);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

        m_cropBadge = new QLabel(this);
        m_cropBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_cropBadge->setAlignment(Qt::AlignCenter);
        m_cropBadge->setStyleSheet(QStringLiteral(
            "QLabel {"
            "  background-color: rgba(15, 23, 42, 224);"
            "  color: #ffffff;"
            "  border: 1px solid rgba(255, 255, 255, 72);"
            "  border-radius: 5px;"
            "  padding: 4px 9px;"
            "  font-size: 9pt;"
            "  font-weight: 700;"
            "}"));
        m_cropBadge->hide();

        syncBackendWithSettings();
    }

    void syncBackendWithSettings()
    {
        const bool wantGpu = GpuAccelerationManager::instance().shouldUseGpu();
        if (wantGpu && !m_usingGpu) {
            auto *glVp = new GpuImageViewport(this);
            m_gpuViewport = glVp;
            m_usingGpu = true;
            setViewport(glVp);
            glVp->installEventFilter(this);
            applyCursorState();
            pushAllStateToGpu();
            if (m_cropBadge) m_cropBadge->raise();
        } else if (!wantGpu && (m_usingGpu || !viewport())) {
            m_gpuViewport = nullptr;
            m_usingGpu = false;
            auto *swVp = new QWidget(this);
            swVp->setAttribute(Qt::WA_OpaquePaintEvent, true);
            setViewport(swVp);
            swVp->installEventFilter(this);
            applyCursorState();
            if (m_cropBadge) m_cropBadge->raise();
            viewport()->update();
        } else if (viewport()) {
            viewport()->installEventFilter(this);
            applyCursorState();
        }
    }

    void setSourceImage(const QImage &img)
    {
        m_cpuPreviewCache = QImage();
        m_cpuSmoothCache = QImage();
        m_cpuSmoothKey = 0;
        m_cpuPreviewDirty = true;
        if (m_usingGpu && m_gpuViewport && m_gpuViewport->isGpuOperational()) {
            m_gpuViewport->setImage(img);
        } else if (m_usingGpu && m_gpuViewport && !m_gpuViewport->isGpuOperational()) {
            // Automatic runtime fallback if driver failed shader compilation
            m_gpuViewport = nullptr;
            m_usingGpu = false;
            auto *swVp = new QWidget(this);
            swVp->setAttribute(Qt::WA_OpaquePaintEvent, true);
            setViewport(swVp);
            swVp->installEventFilter(this);
            applyCursorState();
        }
        if (viewport()) {
            viewport()->update();
        }
    }

    void setAdjustments(const ImageAdjustments &adj)
    {
        m_cpuPreviewDirty = true;
        m_cpuSmoothCache = QImage();
        m_cpuSmoothKey = 0;
        if (m_usingGpu && m_gpuViewport) {
            m_gpuViewport->setAdjustments(adj);
        } else if (viewport()) {
            viewport()->update();
        }
    }

    void setStageStyle(const QColor &gradTop,
                       const QColor &gradMid,
                       const QColor &gradBot,
                       const QColor &stageFlat,
                       bool isDark,
                       int transparencyMode)
    {
        m_gradTop = gradTop;
        m_gradMid = gradMid;
        m_gradBot = gradBot;
        m_stageFlat = stageFlat;
        m_isDark = isDark;
        m_transparencyMode = transparencyMode;
        if (m_usingGpu && m_gpuViewport) {
            m_gpuViewport->setStageStyle(gradTop, gradMid, gradBot, stageFlat, isDark, transparencyMode);
        } else if (viewport()) {
            viewport()->update();
        }
    }

    QSize effectiveViewportSize() const
    {
        if (viewport() && viewport()->width() > 50 && viewport()->height() > 50) {
            return viewport()->size();
        }
        if (width() > 50 && height() > 50) {
            return size();
        }
        return QSize(800, 600);
    }

    void updateLayoutAndScrollBars()
    {
        if (!m_viewer || m_viewer->m_originalImage.isNull()) {
            horizontalScrollBar()->setRange(0, 0);
            verticalScrollBar()->setRange(0, 0);
            m_imgRect = QRectF();
            syncViewTransform();
            updateCropOverlayVisuals();
            return;
        }

        const QSize imgSz = m_viewer->m_originalImage.size();
        if (m_viewer->m_fitToWindow) {
            horizontalScrollBar()->setRange(0, 0);
            verticalScrollBar()->setRange(0, 0);
            const QSize vpSz = effectiveViewportSize();
            const double zx = static_cast<double>(vpSz.width()) / std::max(1, imgSz.width());
            const double zy = static_cast<double>(vpSz.height()) / std::max(1, imgSz.height());
            m_viewer->m_zoomFactor = std::max(0.005, std::min(zx, zy));
        } else {
            const QSize vpSz = effectiveViewportSize();
            const qint64 drawW = std::max<qint64>(1, qRound64(imgSz.width() * m_viewer->m_zoomFactor));
            const qint64 drawH = std::max<qint64>(1, qRound64(imgSz.height() * m_viewer->m_zoomFactor));
            const int maxH = static_cast<int>(std::clamp<qint64>(drawW - vpSz.width(), 0, 100000000LL));
            const int maxV = static_cast<int>(std::clamp<qint64>(drawH - vpSz.height(), 0, 100000000LL));

            horizontalScrollBar()->setPageStep(vpSz.width());
            horizontalScrollBar()->setSingleStep(std::max(16, vpSz.width() / 12));
            horizontalScrollBar()->setRange(0, maxH);

            verticalScrollBar()->setPageStep(vpSz.height());
            verticalScrollBar()->setSingleStep(std::max(16, vpSz.height() / 12));
            verticalScrollBar()->setRange(0, maxV);
        }

        recomputeImageRect();
        syncViewTransform();
        updateCropOverlayVisuals();
    }

    QRectF imageRectInViewport() const { return m_imgRect; }

    void setCropActive(bool active)
    {
        if (m_cropActive != active) {
            m_cropActive = active;
            m_isSelectingCrop = false;
            m_cropImgRect = QRectF();
            applyCursorState();
            if (m_cropActive) {
                setFocus();
            }
            updateCropOverlayVisuals();
        }
    }

    bool isCropActive() const { return m_cropActive; }

    QRect selectedImageCropRect() const
    {
        if (!m_viewer || m_viewer->m_originalImage.isNull() || m_cropImgRect.isEmpty()) {
            return QRect();
        }
        const QSize sz = m_viewer->m_originalImage.size();
        const int x0 = std::clamp(qRound(m_cropImgRect.left()), 0, sz.width() - 1);
        const int y0 = std::clamp(qRound(m_cropImgRect.top()), 0, sz.height() - 1);
        const int x1 = std::clamp(qRound(m_cropImgRect.right()), x0 + 1, sz.width());
        const int y1 = std::clamp(qRound(m_cropImgRect.bottom()), y0 + 1, sz.height());
        return QRect(x0, y0, x1 - x0, y1 - y0);
    }

    void applyCursorState()
    {
        Qt::CursorShape shape = Qt::OpenHandCursor;
        if (m_cropActive) {
            shape = Qt::CrossCursor;
        } else if (m_isDragging) {
            shape = Qt::ClosedHandCursor;
        } else if (m_viewer && !m_viewer->isEditMode()) {
            shape = Qt::OpenHandCursor;
        } else if (m_viewer && !m_viewer->isZoomToolActive()) {
            shape = Qt::ArrowCursor;
        }
        if (viewport()) {
            viewport()->setCursor(shape);
        }
        setCursor(shape);
    }

protected:
    bool viewportEvent(QEvent *event) override
    {
        if (m_usingGpu && event) {
            if (event->type() == QEvent::Resize) {
                if (!m_inResizeSync) {
                    m_inResizeSync = true;
                    updateLayoutAndScrollBars();
                    m_inResizeSync = false;
                }
                // Let QOpenGLWidget handle its own resize/FBO reallocation directly
                return false;
            }
            if (event->type() == QEvent::Paint) {
                // Critical for Qt6: prevent QAbstractScrollArea from swallowing Paint events
                // so QOpenGLWidget::paintEvent() -> initializeGL()/paintGL() executes normally.
                return false;
            }
        }
        return QAbstractScrollArea::viewportEvent(event);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (!m_usingGpu && watched == viewport() && event->type() == QEvent::Resize) {
            if (!m_inResizeSync) {
                m_inResizeSync = true;
                updateLayoutAndScrollBars();
                m_inResizeSync = false;
            }
        }
        return QAbstractScrollArea::eventFilter(watched, event);
    }

    void scrollContentsBy(int, int) override
    {
        recomputeImageRect();
        syncViewTransform();
        updateCropOverlayVisuals();
    }

    void paintEvent(QPaintEvent *) override
    {
        // Only invoked when using the software QWidget fallback viewport (GPU mode renders in GpuImageViewport::paintGL)
        if (m_usingGpu || !viewport()) {
            return;
        }

        QPainter painter(viewport());
        const QRect vpRect = viewport()->rect();

        QLinearGradient stageGrad(0, 0, vpRect.width(), vpRect.height());
        stageGrad.setColorAt(0.0, m_gradTop);
        stageGrad.setColorAt(0.5, m_gradMid);
        stageGrad.setColorAt(1.0, m_gradBot);
        painter.fillRect(vpRect, stageGrad);

        if (!m_viewer || m_viewer->m_originalImage.isNull() || m_imgRect.width() < 1.0 || m_imgRect.height() < 1.0) {
            return;
        }

        const QImage &srcImg = currentCpuPreviewImage();
        if (srcImg.isNull()) {
            return;
        }

        painter.setRenderHint(QPainter::Antialiasing, true);
        const bool crispPixels = (m_viewer->m_zoomFactor * devicePixelRatioF() >= 3.5);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, !crispPixels);

        const qreal cornerRadius = 12.0;
        const QRectF visibleDest = m_imgRect.intersected(QRectF(vpRect));
        if (!visibleDest.isEmpty()) {
            painter.save();
            QPainterPath clipPath;
            clipPath.addRoundedRect(m_imgRect, cornerRadius, cornerRadius);
            painter.setClipPath(clipPath);

            if (srcImg.hasAlphaChannel()) {
                switch (m_viewer->transparencyMode()) {
                case ImageViewer::TransparencyMode::White:
                    painter.fillRect(visibleDest, Qt::white);
                    break;
                case ImageViewer::TransparencyMode::Checkerboard: {
                    static QPixmap s_checkerTile;
                    if (s_checkerTile.isNull()) {
                        QImage tile(16, 16, QImage::Format_RGB32);
                        tile.fill(QColor(240, 240, 240));
                        QPainter pt(&tile);
                        pt.fillRect(0, 0, 8, 8, QColor(205, 205, 205));
                        pt.fillRect(8, 8, 8, 8, QColor(205, 205, 205));
                        pt.end();
                        s_checkerTile = QPixmap::fromImage(tile);
                    }
                    painter.drawTiledPixmap(visibleDest, s_checkerTile);
                    break;
                }
                case ImageViewer::TransparencyMode::Theme:
                    painter.fillRect(visibleDest, m_stageFlat);
                    break;
                case ImageViewer::TransparencyMode::Black:
                    painter.fillRect(visibleDest, Qt::black);
                    break;
                }
            }

            // Virtualized sub-rect blit: use cached SmoothTransformation downscale below 75% zoom
            // (capped to reasonable window sizes) so CPU fallback stays sharp without high-zoom bloat.
            const QImage *drawSource = &srcImg;
            const QSize targetDrawSz(qRound(m_imgRect.width()), qRound(m_imgRect.height()));
            if (m_viewer->m_zoomFactor < 0.75 &&
                targetDrawSz.width() >= 2 && targetDrawSz.height() >= 2 &&
                targetDrawSz.width() <= 2560 && targetDrawSz.height() <= 2560) {
                if (m_cpuSmoothCache.isNull() || m_cpuSmoothCache.size() != targetDrawSz ||
                    m_cpuSmoothKey != srcImg.cacheKey()) {
                    m_cpuSmoothCache = srcImg.scaled(targetDrawSz, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                    m_cpuSmoothKey = srcImg.cacheKey();
                }
                if (!m_cpuSmoothCache.isNull()) {
                    drawSource = &m_cpuSmoothCache;
                }
            }

            const double sx = drawSource->width() / std::max(1.0, m_imgRect.width());
            const double sy = drawSource->height() / std::max(1.0, m_imgRect.height());
            const QRectF srcSlice((visibleDest.x() - m_imgRect.x()) * sx,
                                  (visibleDest.y() - m_imgRect.y()) * sy,
                                  visibleDest.width() * sx,
                                  visibleDest.height() * sy);

            if (!m_viewer->m_liveAdjustments.bypassAll &&
                !m_viewer->m_liveAdjustments.isIdentity() &&
                m_viewer->m_liveAdjustments.splitCompare) {
                const qreal splitX = m_imgRect.x() + m_viewer->m_liveAdjustments.splitPosition * m_imgRect.width();
                const QRectF leftDest = visibleDest.intersected(QRectF(vpRect.left(), vpRect.top(), splitX - vpRect.left(), vpRect.height()));
                const QRectF rightDest = visibleDest.intersected(QRectF(splitX, vpRect.top(), vpRect.right() - splitX + 1.0, vpRect.height()));
                if (!leftDest.isEmpty()) {
                    const QImage &orig = m_viewer->m_originalImage;
                    const QRectF origSlice((leftDest.x() - m_imgRect.x()) * (orig.width() / m_imgRect.width()),
                                           (leftDest.y() - m_imgRect.y()) * (orig.height() / m_imgRect.height()),
                                           leftDest.width() * (orig.width() / m_imgRect.width()),
                                           leftDest.height() * (orig.height() / m_imgRect.height()));
                    painter.drawImage(leftDest, orig, origSlice);
                }
                if (!rightDest.isEmpty()) {
                    const QRectF rightSlice((rightDest.x() - m_imgRect.x()) * sx,
                                            (rightDest.y() - m_imgRect.y()) * sy,
                                            rightDest.width() * sx,
                                            rightDest.height() * sy);
                    painter.drawImage(rightDest, *drawSource, rightSlice);
                }
                painter.setPen(QPen(QColor(255, 255, 255, 235), 1.5));
                painter.drawLine(QPointF(splitX, visibleDest.top()), QPointF(splitX, visibleDest.bottom()));
            } else {
                painter.drawImage(visibleDest, *drawSource, srcSlice);
            }
            painter.restore();

            painter.setPen(QPen(m_isDark ? QColor(255, 255, 255, 32) : QColor(15, 23, 42, 32), 1.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(m_imgRect.adjusted(0.5, 0.5, -0.5, -0.5), cornerRadius, cornerRadius);
        }

        if (m_cropActive && !visibleDest.isEmpty()) {
            const QRectF vpCrop = cropViewportRect();
            if (vpCrop.width() > 1.5 && vpCrop.height() > 1.5) {
                QPainterPath outer;
                outer.addRoundedRect(m_imgRect, cornerRadius, cornerRadius);
                QPainterPath inner;
                inner.addRect(vpCrop);
                painter.fillPath(outer.subtracted(inner), QColor(0, 0, 0, 140));

                painter.setPen(QPen(QColor(255, 255, 255, 72), 1.0));
                painter.drawLine(QPointF(vpCrop.left() + vpCrop.width() / 3.0, vpCrop.top()),
                                 QPointF(vpCrop.left() + vpCrop.width() / 3.0, vpCrop.bottom()));
                painter.drawLine(QPointF(vpCrop.left() + 2.0 * vpCrop.width() / 3.0, vpCrop.top()),
                                 QPointF(vpCrop.left() + 2.0 * vpCrop.width() / 3.0, vpCrop.bottom()));
                painter.drawLine(QPointF(vpCrop.left(), vpCrop.top() + vpCrop.height() / 3.0),
                                 QPointF(vpCrop.right(), vpCrop.top() + vpCrop.height() / 3.0));
                painter.drawLine(QPointF(vpCrop.left(), vpCrop.top() + 2.0 * vpCrop.height() / 3.0),
                                 QPointF(vpCrop.right(), vpCrop.top() + 2.0 * vpCrop.height() / 3.0));

                painter.setPen(QPen(Qt::white, 1.0, Qt::DashLine));
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(vpCrop);

                painter.setBrush(Qt::white);
                painter.setPen(QPen(Qt::black, 1.0));
                constexpr qreal hsz = 6.0;
                painter.drawRect(QRectF(vpCrop.left() - hsz * 0.5, vpCrop.top() - hsz * 0.5, hsz, hsz));
                painter.drawRect(QRectF(vpCrop.right() - hsz * 0.5, vpCrop.top() - hsz * 0.5, hsz, hsz));
                painter.drawRect(QRectF(vpCrop.left() - hsz * 0.5, vpCrop.bottom() - hsz * 0.5, hsz, hsz));
                painter.drawRect(QRectF(vpCrop.right() - hsz * 0.5, vpCrop.bottom() - hsz * 0.5, hsz, hsz));
            } else {
                QPainterPath outer;
                outer.addRoundedRect(m_imgRect, cornerRadius, cornerRadius);
                painter.fillPath(outer, QColor(0, 0, 0, 75));
            }
        }
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (m_cropActive) {
            if (event->button() == Qt::LeftButton) {
                m_isSelectingCrop = true;
                m_cropStartImgPt = mapViewportToImage(event->position());
                m_cropImgRect = QRectF(m_cropStartImgPt, m_cropStartImgPt);
                updateCropOverlayVisuals();
                event->accept();
                return;
            }
            if (event->button() == Qt::RightButton) {
                if (m_viewer) m_viewer->cancelCropMode();
                event->accept();
                return;
            }
        }

        if (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton) {
            m_isDragging = true;
            m_lastGlobalPos = event->globalPosition().toPoint();
            applyCursorState();
            event->accept();
            return;
        }
        QAbstractScrollArea::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (m_cropActive && m_isSelectingCrop) {
            const QPointF curImgPt = mapViewportToImage(event->position());
            m_cropImgRect = QRectF(m_cropStartImgPt, curImgPt).normalized();
            updateCropOverlayVisuals();
            event->accept();
            return;
        }

        if (m_isDragging) {
            const QPoint currentGlobalPos = event->globalPosition().toPoint();
            const QPoint delta = currentGlobalPos - m_lastGlobalPos;
            m_lastGlobalPos = currentGlobalPos;

            if (horizontalScrollBar()) {
                horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
            }
            if (verticalScrollBar()) {
                verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
            }
            event->accept();
            return;
        }
        QAbstractScrollArea::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (m_cropActive && m_isSelectingCrop && event->button() == Qt::LeftButton) {
            m_isSelectingCrop = false;
            const QPointF curImgPt = mapViewportToImage(event->position());
            m_cropImgRect = QRectF(m_cropStartImgPt, curImgPt).normalized();
            updateCropOverlayVisuals();
            event->accept();
            return;
        }

        if (m_isDragging && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
            m_isDragging = false;
            applyCursorState();
            event->accept();
            return;
        }
        QAbstractScrollArea::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (m_cropActive) {
            const QRectF vpCrop = cropViewportRect();
            if (!vpCrop.isEmpty() && vpCrop.contains(event->position())) {
                if (m_viewer) m_viewer->confirmCrop();
                event->accept();
                return;
            }
        }
        QAbstractScrollArea::mouseDoubleClickEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent *event) override
    {
        if (m_cropActive) {
            event->ignore();
            return;
        }
        if (m_viewer) {
            emit m_viewer->contextMenuRequested(event->globalPos());
            event->accept();
            return;
        }
        QAbstractScrollArea::contextMenuEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (m_cropActive) {
            if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
                if (m_viewer) m_viewer->confirmCrop();
                event->accept();
                return;
            }
            if (event->key() == Qt::Key_Escape) {
                if (m_viewer) m_viewer->cancelCropMode();
                event->accept();
                return;
            }
        }
        QAbstractScrollArea::keyPressEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (m_viewer) {
            m_viewer->handleWheel(event);
        } else {
            event->ignore();
        }
    }

private:
    void recomputeImageRect()
    {
        if (!m_viewer || m_viewer->m_originalImage.isNull()) {
            m_imgRect = QRectF();
            return;
        }
        const QSize vpSz = effectiveViewportSize();
        const QSize imgSz = m_viewer->m_originalImage.size();
        const double drawW = std::max(1.0, imgSz.width() * m_viewer->m_zoomFactor);
        const double drawH = std::max(1.0, imgSz.height() * m_viewer->m_zoomFactor);

        const double x = (drawW <= vpSz.width())
                             ? (vpSz.width() - drawW) * 0.5
                             : -static_cast<double>(horizontalScrollBar()->value());
        const double y = (drawH <= vpSz.height())
                             ? (vpSz.height() - drawH) * 0.5
                             : -static_cast<double>(verticalScrollBar()->value());
        m_imgRect = QRectF(x, y, drawW, drawH);
    }

    void syncViewTransform()
    {
        const double z = m_viewer ? m_viewer->m_zoomFactor : 1.0;
        if (m_usingGpu && m_gpuViewport) {
            m_gpuViewport->setViewTransform(m_imgRect, z);
        } else if (viewport()) {
            viewport()->update();
        }
    }

    void pushAllStateToGpu()
    {
        if (!m_usingGpu || !m_gpuViewport || !m_viewer) {
            return;
        }
        m_gpuViewport->setStageStyle(m_gradTop, m_gradMid, m_gradBot, m_stageFlat, m_isDark, m_transparencyMode);
        m_gpuViewport->setImage(m_viewer->m_originalImage);
        m_gpuViewport->setAdjustments(m_viewer->m_liveAdjustments);
        m_gpuViewport->setViewTransform(m_imgRect, m_viewer->m_zoomFactor);
        m_gpuViewport->setCropOverlay(m_cropActive, cropViewportRect());
    }

    QPointF mapViewportToImage(const QPointF &vpPos) const
    {
        if (!m_viewer || m_viewer->m_originalImage.isNull() || m_imgRect.width() <= 0.0 || m_imgRect.height() <= 0.0) {
            return QPointF(0.0, 0.0);
        }
        const QSize sz = m_viewer->m_originalImage.size();
        const double ix = std::clamp((vpPos.x() - m_imgRect.x()) / m_imgRect.width() * sz.width(), 0.0, static_cast<double>(sz.width()));
        const double iy = std::clamp((vpPos.y() - m_imgRect.y()) / m_imgRect.height() * sz.height(), 0.0, static_cast<double>(sz.height()));
        return QPointF(ix, iy);
    }

    QRectF cropViewportRect() const
    {
        if (!m_cropActive || !m_viewer || m_viewer->m_originalImage.isNull() || m_cropImgRect.isEmpty() ||
            m_imgRect.width() <= 0.0 || m_imgRect.height() <= 0.0) {
            return QRectF();
        }
        const QSize sz = m_viewer->m_originalImage.size();
        const double sx = m_imgRect.width() / std::max(1, sz.width());
        const double sy = m_imgRect.height() / std::max(1, sz.height());
        return QRectF(m_imgRect.x() + m_cropImgRect.x() * sx,
                      m_imgRect.y() + m_cropImgRect.y() * sy,
                      m_cropImgRect.width() * sx,
                      m_cropImgRect.height() * sy);
    }

    void updateCropOverlayVisuals()
    {
        const QRectF vpCrop = cropViewportRect();
        if (m_usingGpu && m_gpuViewport) {
            m_gpuViewport->setCropOverlay(m_cropActive, vpCrop);
        } else if (viewport()) {
            viewport()->update();
        }

        if (!m_cropBadge) {
            return;
        }
        const QRect selPx = selectedImageCropRect();
        if (m_cropActive && !vpCrop.isEmpty() && vpCrop.width() > 3.0 && vpCrop.height() > 3.0 && !selPx.isEmpty() && viewport()) {
            m_cropBadge->setText(ImageViewer::tr("%1 × %2 px (Enter = Crop, Esc = Cancel)")
                                     .arg(selPx.width())
                                     .arg(selPx.height()));
            m_cropBadge->adjustSize();
            const QPoint vpOffset = viewport()->pos();
            const int tw = m_cropBadge->width();
            const int th = m_cropBadge->height();
            int bx = vpOffset.x() + qRound(vpCrop.center().x()) - tw / 2;
            int by = vpOffset.y() + qRound(vpCrop.bottom()) + 10;
            if (by + th > vpOffset.y() + viewport()->height()) {
                by = vpOffset.y() + qRound(vpCrop.top()) - th - 10;
            }
            if (by < vpOffset.y() + 4) {
                by = vpOffset.y() + qRound(vpCrop.top()) + 10;
            }
            bx = std::clamp(bx, vpOffset.x() + 5, std::max(vpOffset.x() + 5, vpOffset.x() + viewport()->width() - tw - 5));
            m_cropBadge->move(bx, by);
            m_cropBadge->raise();
            m_cropBadge->show();
        } else {
            m_cropBadge->hide();
        }
    }

    const QImage &currentCpuPreviewImage()
    {
        if (!m_viewer || m_viewer->m_originalImage.isNull()) {
            return m_cpuPreviewCache;
        }
        if (m_viewer->m_liveAdjustments.bypassAll || m_viewer->m_liveAdjustments.isIdentity()) {
            return m_viewer->m_originalImage;
        }
        if (m_cpuPreviewDirty || m_cpuPreviewCache.isNull()) {
            m_cpuPreviewCache = ImageProcessor::applyStudioAdjustments(m_viewer->m_originalImage, m_viewer->m_liveAdjustments);
            m_cpuPreviewDirty = false;
        }
        return m_cpuPreviewCache;
    }

    ImageViewer *m_viewer = nullptr;
    GpuImageViewport *m_gpuViewport = nullptr;
    QLabel *m_cropBadge = nullptr;
    bool m_usingGpu = false;
    bool m_inResizeSync = false;

    QRectF m_imgRect;
    bool m_isDragging = false;
    QPoint m_lastGlobalPos;

    bool m_cropActive = false;
    bool m_isSelectingCrop = false;
    QPointF m_cropStartImgPt;
    QRectF m_cropImgRect;

    QColor m_gradTop = QColor("#1e2538");
    QColor m_gradMid = QColor("#151a28");
    QColor m_gradBot = QColor("#0e121c");
    QColor m_stageFlat = QColor("#151a28");
    bool m_isDark = true;
    int m_transparencyMode = 1;

    QImage m_cpuPreviewCache;
    QImage m_cpuSmoothCache;
    qint64 m_cpuSmoothKey = 0;
    bool m_cpuPreviewDirty = true;
};

ImageViewer::ImageViewer(QWidget *parent)
    : QWidget(parent)
{
    auto *mainLayout = new QHBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    m_stage = new ImageStageScrollArea(this, this);
    mainLayout->addWidget(m_stage, 1);

    connect(&GpuAccelerationManager::instance(), &GpuAccelerationManager::gpuAccelerationChanged,
            this, [this](bool) {
        if (m_stage) {
            m_stage->syncBackendWithSettings();
            m_stage->updateLayoutAndScrollBars();
        }
    });

    updateTheme();
}

ImageViewer::~ImageViewer()
{
    clear();
}

QAbstractScrollArea *ImageViewer::scrollArea() const
{
    return m_stage;
}

QWidget *ImageViewer::canvasWidget() const
{
    return m_stage ? m_stage->viewport() : nullptr;
}

const QImage &ImageViewer::originalImage() const
{
    if (!m_liveAdjustments.isIdentity() && !m_originalImage.isNull()) {
        if (!m_bakedCacheValid) {
            m_bakedReadbackCache = ImageProcessor::applyStudioAdjustments(m_originalImage, m_liveAdjustments);
            m_bakedCacheValid = true;
        }
        return m_bakedReadbackCache;
    }
    return m_originalImage;
}

QColor ImageViewer::canvasBackgroundColor() const
{
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    switch (preset) {
    case ThemePreset::System:
    case ThemePreset::DarkSlate:   return QColor("#151a28");
    case ThemePreset::ZincGray:    return QColor("#36373b");
    case ThemePreset::BreezeDark:  return QColor("#131824");
    case ThemePreset::ModernLight: return QColor("#e2e5ea");
    case ThemePreset::BreezeLight: return QColor("#eaeff5");
    }
    return QColor("#151a28");
}

bool ImageViewer::isDarkTheme() const
{
    return ThemeManager::isDark(ThemeManager::currentPreset());
}

ImageViewer::TransparencyMode ImageViewer::transparencyMode() const
{
    return m_transparencyMode;
}

void ImageViewer::setTransparencyMode(TransparencyMode mode)
{
    m_transparencyMode = mode;
    updateTheme();
}

void ImageViewer::removeTransparency(const QColor &fillColor)
{
    if (m_originalImage.isNull() || !m_originalImage.hasAlphaChannel()) {
        return;
    }
    commitLiveAdjustments();
    pushUndoState();

    QImage opaqueImg(m_originalImage.size(), QImage::Format_RGB32);
    opaqueImg.fill(fillColor);
    QPainter p(&opaqueImg);
    p.drawImage(0, 0, m_originalImage);
    p.end();

    m_originalImage = opaqueImg;
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) {
        m_studioWidget->setSourceImage(m_originalImage);
    }
    emit undoAvailabilityChanged(canUndo(), canRedo());
}

void ImageViewer::updateTheme()
{
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool dark = ThemeManager::isDark(preset);

    QColor gradTop, gradMid, gradBot;
    if (preset == ThemePreset::ZincGray) {
        gradTop = QColor("#5a5b61");
        gradMid = QColor("#505156");
        gradBot = QColor("#444549");
    } else if (dark) {
        gradTop = QColor("#1e2538");
        gradMid = QColor("#151a28");
        gradBot = QColor("#0e121c");
    } else {
        gradTop = QColor("#f8fafc");
        gradMid = QColor("#eef2f6");
        gradBot = QColor("#e2e8f0");
    }

    if (m_stage) {
        m_stage->setStyleSheet(
            QStringLiteral("QAbstractScrollArea { border: none; background: transparent; }\n") +
            ThemeManager::scrollBarStyleSheet(preset));
        m_stage->setStageStyle(gradTop, gradMid, gradBot, canvasBackgroundColor(), dark,
                               static_cast<int>(m_transparencyMode));
    }
    if (m_studioWidget) {
        m_studioWidget->updateTheme();
    }
}

void ImageViewer::setModified(bool mod)
{
    if (!mod && hasLiveAdjustments()) {
        // After a successful file save, bake live adjustments into the clean baseline
        m_originalImage = originalImage();
        m_liveAdjustments = ImageAdjustments{};
        m_bakedReadbackCache = QImage();
        m_bakedCacheValid = false;
        syncStageImage();
        if (m_stage) m_stage->setAdjustments(m_liveAdjustments);
    }

    if (m_isModified != mod) {
        m_isModified = mod;
        emit modificationChanged(isModified());
    }
}

void ImageViewer::setLiveAdjustments(const ImageAdjustments &adjustments)
{
    const bool prevActive = hasLiveAdjustments();
    const bool prevMod = isModified();

    m_liveAdjustments = adjustments;
    m_bakedCacheValid = false;
    if (m_stage) {
        m_stage->setAdjustments(m_liveAdjustments);
    }

    if (hasLiveAdjustments() != prevActive) {
        emit undoAvailabilityChanged(canUndo(), canRedo());
    }
    if (isModified() != prevMod) {
        emit modificationChanged(isModified());
    }
}

void ImageViewer::commitLiveAdjustments()
{
    if (m_originalImage.isNull() || m_liveAdjustments.isIdentity()) {
        return;
    }
    pushUndoState();
    m_originalImage = ImageProcessor::applyStudioAdjustments(m_originalImage, m_liveAdjustments);
    m_liveAdjustments = ImageAdjustments{};
    m_bakedReadbackCache = QImage();
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    if (m_stage) {
        m_stage->setAdjustments(m_liveAdjustments);
    }
    if (m_studioWidget) {
        m_studioWidget->setSourceImage(m_originalImage);
    }
    emit undoAvailabilityChanged(canUndo(), canRedo());
}

void ImageViewer::resetLiveAdjustments()
{
    if (m_liveAdjustments.isIdentity() && !m_liveAdjustments.splitCompare && !m_liveAdjustments.bypassAll) {
        return;
    }
    const bool prevMod = isModified();
    m_liveAdjustments = ImageAdjustments{};
    m_bakedReadbackCache = QImage();
    m_bakedCacheValid = false;
    if (m_stage) {
        m_stage->setAdjustments(m_liveAdjustments);
    }
    emit undoAvailabilityChanged(canUndo(), canRedo());
    if (isModified() != prevMod) {
        emit modificationChanged(isModified());
    }
}

void ImageViewer::syncStageImage()
{
    if (m_stage) {
        m_stage->setSourceImage(m_originalImage);
    }
}

void ImageViewer::syncStageView()
{
    if (m_stage) {
        m_stage->updateLayoutAndScrollBars();
    }
}

bool ImageViewer::loadFile(const QString &filePath)
{
    if (QImageReader::allocationLimit() > 0 && QImageReader::allocationLimit() < 512) {
        QImageReader::setAllocationLimit(512);
    }

    QImageReader reader(filePath);
    reader.setAutoTransform(true);
    QImage decoded = reader.read();
    if (decoded.isNull()) {
        return false;
    }

    // Convert wide-gamut embedded ICC profiles (e.g. Display P3, Adobe RGB) to sRGB for accurate display
    if (decoded.colorSpace().isValid() && decoded.colorSpace().primaries() != QColorSpace::Primaries::SRgb) {
        decoded.convertToColorSpace(QColorSpace(QColorSpace::SRgb));
    }

    return loadImage(decoded);
}

bool ImageViewer::loadImage(const QImage &image)
{
    if (image.isNull()) {
        return false;
    }

    m_liveAdjustments = ImageAdjustments{};
    m_bakedReadbackCache = QImage();
    m_bakedCacheValid = false;
    clearUndoRedo();

    m_originalImage = image;
    m_zoomFactor = 1.0;
    m_fitToWindow = true;
    setModified(false);

    if (m_stage) {
        m_stage->setAdjustments(m_liveAdjustments);
    }
    syncStageImage();
    syncStageView();

    if (m_studioWidget) {
        m_studioWidget->setSourceImage(m_originalImage);
    }
    return true;
}

void ImageViewer::clear()
{
    m_liveAdjustments = ImageAdjustments{};
    m_bakedReadbackCache = QImage();
    m_bakedCacheValid = false;
    clearUndoRedo();
    m_originalImage = QImage();
    if (m_stage) {
        m_stage->setAdjustments(m_liveAdjustments);
        m_stage->setSourceImage(QImage());
        m_stage->updateLayoutAndScrollBars();
    }
    if (m_studioWidget) {
        m_studioWidget->setSourceImage(QImage());
    }
    setModified(false);
}

void ImageViewer::resetZoom()
{
    m_fitToWindow = false;
    m_zoomFactor = 1.0;
    syncStageView();
    emit zoomChanged(m_zoomFactor);
}

void ImageViewer::fitToWindow()
{
    m_fitToWindow = true;
    syncStageView();
    emit zoomChanged(m_zoomFactor);
}

void ImageViewer::setZoomToolActive(bool active)
{
    m_zoomToolActive = active;
    if (m_stage) {
        m_stage->applyCursorState();
    }
}

void ImageViewer::zoomIn()
{
    const QSize vpSz = m_stage ? m_stage->effectiveViewportSize() : size();
    zoomAt(QPoint(vpSz.width() / 2, vpSz.height() / 2), 1.25);
}

void ImageViewer::zoomOut()
{
    const QSize vpSz = m_stage ? m_stage->effectiveViewportSize() : size();
    zoomAt(QPoint(vpSz.width() / 2, vpSz.height() / 2), 1.0 / 1.25);
}

void ImageViewer::setZoomFactor(double factor)
{
    if (m_originalImage.isNull() || !m_stage) return;
    m_fitToWindow = false;
    m_zoomFactor = std::clamp(factor, 0.02, 32.0);
    syncStageView();
    emit zoomChanged(m_zoomFactor);
}

void ImageViewer::zoomAt(const QPoint &viewportPos, double factor)
{
    if (m_originalImage.isNull() || !m_stage) return;

    const QRectF oldRect = m_stage->imageRectInViewport();
    double relX = 0.5;
    double relY = 0.5;
    if (oldRect.width() > 0.0 && oldRect.height() > 0.0) {
        relX = std::clamp((viewportPos.x() - oldRect.x()) / oldRect.width(), 0.0, 1.0);
        relY = std::clamp((viewportPos.y() - oldRect.y()) / oldRect.height(), 0.0, 1.0);
    }

    m_fitToWindow = false;
    m_zoomFactor = std::clamp(m_zoomFactor * factor, 0.02, 32.0);
    m_stage->updateLayoutAndScrollBars();

    const QSize vpSz = m_stage->effectiveViewportSize();
    const double newDrawW = std::max(1.0, m_originalImage.width() * m_zoomFactor);
    const double newDrawH = std::max(1.0, m_originalImage.height() * m_zoomFactor);

    if (newDrawW > vpSz.width() && m_stage->horizontalScrollBar()) {
        m_stage->horizontalScrollBar()->setValue(qRound(relX * newDrawW - viewportPos.x()));
    }
    if (newDrawH > vpSz.height() && m_stage->verticalScrollBar()) {
        m_stage->verticalScrollBar()->setValue(qRound(relY * newDrawH - viewportPos.y()));
    }

    emit zoomChanged(m_zoomFactor);
}

void ImageViewer::attachStudioWidget(IImageStudioWidget *studioWidget)
{
    if (!studioWidget || m_studioWidget == studioWidget) return;

    if (m_studioWidget) {
        if (auto *hLay = qobject_cast<QHBoxLayout *>(layout())) {
            hLay->removeWidget(m_studioWidget);
        }
        m_studioWidget->hide();
        m_studioWidget->deleteLater();
        m_studioWidget = nullptr;
    }

    m_studioWidget = studioWidget;
    m_studioWidget->setParent(this);
    m_studioWidget->setOnApplyImage([this](const QImage &img) {
        applyModifiedImage(img);
    });
    m_studioWidget->setOnRequestCrop([this]() {
        setCropModeActive(!isCropModeActive());
    });
    m_studioWidget->setOnRequestRotate([this](bool cw) {
        if (cw) rotateClockwise();
        else rotateCounterClockwise();
    });
    m_studioWidget->setOnRequestFlip([this](bool horizontal) {
        if (horizontal) flipHorizontal();
        else flipVertical();
    });
    m_studioWidget->setOnRequestRemoveTransparency([this]() {
        removeTransparency(Qt::white);
    });
    m_studioWidget->setOnRequestResize([this]() {
        emit resizeRequested();
    });
    m_studioWidget->setOnMetadataStatus([this](const QString &msg) {
        emit metadataStatusChanged(msg);
    });
    if (auto *hLay = qobject_cast<QHBoxLayout *>(layout())) {
        hLay->addWidget(m_studioWidget);
    }
    m_studioWidget->updateTheme();
    m_studioWidget->setSourceImage(m_originalImage);
    m_studioWidget->setSourceFilePath(m_sourceFilePath);
    m_studioWidget->setActiveTool(m_activeStudioTool);
    m_studioWidget->setVisible(m_isEditMode);
}

void ImageViewer::setStudioTool(int toolIndex)
{
    m_activeStudioTool = toolIndex;
    if (m_studioWidget) {
        m_studioWidget->setActiveTool(toolIndex);
    }
}

void ImageViewer::setSourceFilePath(const QString &filePath)
{
    m_sourceFilePath = filePath;
    if (m_studioWidget) {
        m_studioWidget->setSourceFilePath(filePath);
    }
}

void ImageViewer::detachStudioWidget()
{
    if (!m_studioWidget) return;
    if (auto *hLay = qobject_cast<QHBoxLayout *>(layout())) {
        hLay->removeWidget(m_studioWidget);
    }
    m_studioWidget->hide();
    delete m_studioWidget;
    m_studioWidget = nullptr;
}

void ImageViewer::setEditMode(bool editMode)
{
    m_isEditMode = editMode;
    if (m_studioWidget) {
        if (editMode) {
            m_studioWidget->setSourceImage(m_originalImage);
            m_studioWidget->setSourceFilePath(m_sourceFilePath);
            m_studioWidget->updateTheme();
        }
        m_studioWidget->setVisible(editMode);
    }
    if (!editMode) {
        cancelCropMode();
    }
    if (m_stage) {
        m_stage->applyCursorState();
    }
}

void ImageViewer::rotateClockwise()
{
    if (m_originalImage.isNull()) return;
    commitLiveAdjustments();
    pushUndoState();
    QTransform t;
    t.rotate(90);
    m_originalImage = m_originalImage.transformed(t);
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
}

void ImageViewer::rotateCounterClockwise()
{
    if (m_originalImage.isNull()) return;
    commitLiveAdjustments();
    pushUndoState();
    QTransform t;
    t.rotate(-90);
    m_originalImage = m_originalImage.transformed(t);
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
}

void ImageViewer::flipHorizontal()
{
    if (m_originalImage.isNull()) return;
    commitLiveAdjustments();
    pushUndoState();
    m_originalImage = m_originalImage.mirrored(true, false);
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
}

void ImageViewer::flipVertical()
{
    if (m_originalImage.isNull()) return;
    commitLiveAdjustments();
    pushUndoState();
    m_originalImage = m_originalImage.mirrored(false, true);
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
}

void ImageViewer::invertColors()
{
    if (!m_isEditMode || m_originalImage.isNull()) return;
    commitLiveAdjustments();
    pushUndoState();
    m_originalImage.invertPixels();
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
}

void ImageViewer::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    syncStageView();
}

void ImageViewer::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (layout()) {
        layout()->activate();
    }
    syncStageView();
}

void ImageViewer::handleWheel(QWheelEvent *event)
{
    if (m_zoomToolActive || (event->modifiers() & Qt::ControlModifier)) {
        const int deltaY = event->angleDelta().y();
        if (deltaY != 0) {
            const double factor = (deltaY > 0) ? 1.25 : (1.0 / 1.25);
            const QPoint vpPos = (m_stage && m_stage->viewport())
                                     ? m_stage->viewport()->mapFromGlobal(event->globalPosition().toPoint())
                                     : QPoint(width() / 2, height() / 2);
            zoomAt(vpPos, factor);
            event->accept();
            return;
        }
        return;
    }

    if ((event->modifiers() & Qt::ShiftModifier) || event->angleDelta().x() != 0) {
        const int delta = (event->modifiers() & Qt::ShiftModifier) ? event->angleDelta().y() : event->angleDelta().x();
        QScrollBar *hbar = m_stage ? m_stage->horizontalScrollBar() : nullptr;
        if (hbar && hbar->maximum() > hbar->minimum()) {
            int step = (event->pixelDelta().x() != 0) ? event->pixelDelta().x() : qRound(delta * 0.75);
            if (step == 0 && delta != 0) step = (delta > 0 ? 1 : -1);
            hbar->setValue(hbar->value() - step);
            event->accept();
            return;
        }
    }

    const int deltaY = event->angleDelta().y();
    if (deltaY != 0) {
        QScrollBar *vbar = m_stage ? m_stage->verticalScrollBar() : nullptr;
        if (vbar && vbar->maximum() > vbar->minimum()) {
            int step = (event->pixelDelta().y() != 0) ? event->pixelDelta().y() : qRound(deltaY * 0.75);
            if (step == 0 && deltaY != 0) step = (deltaY > 0 ? 1 : -1);
            vbar->setValue(vbar->value() - step);
            event->accept();
            return;
        }
        event->accept();
        return;
    }

    event->ignore();
}

void ImageViewer::wheelEvent(QWheelEvent *event)
{
    handleWheel(event);
    if (!event->isAccepted()) {
        QWidget::wheelEvent(event);
    }
}

void ImageViewer::clearUndoRedo()
{
    m_undoStack.clear();
    m_redoStack.clear();
    emit undoAvailabilityChanged(canUndo(), canRedo());
}

void ImageViewer::pushUndoState()
{
    if (m_originalImage.isNull()) return;
    if (m_undoStack.size() >= 20) {
        m_undoStack.removeFirst();
    }
    m_undoStack.append(m_originalImage);
    m_redoStack.clear();
    emit undoAvailabilityChanged(canUndo(), canRedo());
}

void ImageViewer::undo()
{
    if (hasLiveAdjustments()) {
        resetLiveAdjustments();
        return;
    }
    if (m_undoStack.isEmpty()) return;
    m_redoStack.append(m_originalImage);
    m_originalImage = m_undoStack.takeLast();
    m_bakedCacheValid = false;
    setModified(!m_undoStack.isEmpty());
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
    emit undoAvailabilityChanged(canUndo(), canRedo());
}

void ImageViewer::redo()
{
    if (m_redoStack.isEmpty()) return;
    commitLiveAdjustments();
    m_undoStack.append(m_originalImage);
    m_originalImage = m_redoStack.takeLast();
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
    emit undoAvailabilityChanged(canUndo(), canRedo());
}

QList<PdfHistoryStep> ImageViewer::historySteps() const
{
    QList<PdfHistoryStep> steps;
    if (m_originalImage.isNull()) return steps;

    auto makeThumb = [](const QImage &img) -> QPixmap {
        if (img.isNull()) return QPixmap();
        return QPixmap::fromImage(img.scaled(320, 380, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    };

    const QDateTime now = QDateTime::currentDateTime();
    int idx = 0;

    for (int i = 0; i < m_undoStack.size(); ++i) {
        PdfHistoryStep st;
        st.index = idx++;
        st.description = (i == 0) ? tr("Original Image") : tr("Edit #%1").arg(i);
        st.timestamp = now;
        st.thumbnail = makeThumb(m_undoStack.at(i));
        st.isCurrent = false;
        steps.append(st);
    }

    {
        PdfHistoryStep cur;
        cur.index = idx++;
        cur.description = (m_undoStack.isEmpty() && !hasLiveAdjustments()) ? tr("Original Image") : tr("Current State");
        cur.timestamp = now;
        cur.thumbnail = makeThumb(originalImage());
        cur.isCurrent = true;
        steps.append(cur);
    }

    for (int i = m_redoStack.size() - 1; i >= 0; --i) {
        PdfHistoryStep st;
        st.index = idx++;
        st.description = tr("Redo #%1").arg(m_undoStack.size() + (m_redoStack.size() - i));
        st.timestamp = now;
        st.thumbnail = makeThumb(m_redoStack.at(i));
        st.isCurrent = false;
        steps.append(st);
    }

    return steps;
}

void ImageViewer::restoreHistoryStep(int index)
{
    if (m_originalImage.isNull()) return;
    resetLiveAdjustments();

    const int curIdx = m_undoStack.size();
    const int total = m_undoStack.size() + 1 + m_redoStack.size();
    if (index < 0 || index >= total || index == curIdx) return;

    QList<QImage> timeline;
    timeline.reserve(total);
    for (const QImage &img : m_undoStack) timeline.append(img);
    timeline.append(m_originalImage);
    for (int i = m_redoStack.size() - 1; i >= 0; --i) timeline.append(m_redoStack.at(i));

    m_undoStack.clear();
    for (int i = 0; i < index; ++i) {
        m_undoStack.append(timeline.at(i));
    }
    m_originalImage = timeline.at(index);
    m_redoStack.clear();
    for (int i = total - 1; i > index; --i) {
        m_redoStack.append(timeline.at(i));
    }

    m_bakedCacheValid = false;
    setModified(index != 0);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
    emit undoAvailabilityChanged(canUndo(), canRedo());
}

void ImageViewer::resizeImage(int newWidth, int newHeight, Qt::TransformationMode mode)
{
    if (!m_isEditMode || m_originalImage.isNull() || newWidth <= 0 || newHeight <= 0) return;
    if (m_originalImage.width() == newWidth && m_originalImage.height() == newHeight) return;

    commitLiveAdjustments();
    pushUndoState();
    m_originalImage = m_originalImage.scaled(newWidth, newHeight, Qt::IgnoreAspectRatio, mode);
    m_bakedCacheValid = false;

    m_fitToWindow = false;
    m_zoomFactor = 1.0;

    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
    emit zoomChanged(m_zoomFactor);
}

void ImageViewer::applyModifiedImage(const QImage &newImage)
{
    if (!m_isEditMode || newImage.isNull()) return;

    m_liveAdjustments = ImageAdjustments{};
    m_bakedReadbackCache = QImage();
    m_bakedCacheValid = false;
    if (m_stage) {
        m_stage->setAdjustments(m_liveAdjustments);
    }

    pushUndoState();
    m_originalImage = newImage;
    setModified(true);
    syncStageImage();
    syncStageView();
}

void ImageViewer::adjustImage(int brightness, int contrast, int saturation,
                             int hue, int temperature,
                             int red, int green, int blue)
{
    if (!m_isEditMode || m_originalImage.isNull()) return;
    if (brightness == 0 && contrast == 0 && saturation == 0 &&
        hue == 0 && temperature == 0 && red == 0 && green == 0 && blue == 0) {
        return;
    }

    commitLiveAdjustments();
    pushUndoState();
    m_originalImage = ImageProcessor::adjust(m_originalImage, brightness, contrast, saturation,
                                             hue, temperature, red, green, blue);
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
}

void ImageViewer::applyCrop(const QRect &cropRect)
{
    if (!m_isEditMode || m_originalImage.isNull()) return;
    const QRect validRect = cropRect.intersected(m_originalImage.rect());
    if (validRect.width() < 1 || validRect.height() < 1) return;

    commitLiveAdjustments();
    pushUndoState();
    m_originalImage = m_originalImage.copy(validRect);
    m_bakedCacheValid = false;
    setModified(true);
    syncStageImage();
    syncStageView();
    if (m_studioWidget) m_studioWidget->setSourceImage(m_originalImage);
}

void ImageViewer::setCropModeActive(bool active)
{
    if (active && !m_isEditMode) {
        return;
    }
    if (m_stage) {
        m_stage->setCropActive(active);
    }
    emit cropModeChanged(active);
}

bool ImageViewer::isCropModeActive() const
{
    return m_stage && m_stage->isCropActive();
}

void ImageViewer::confirmCrop()
{
    if (!m_isEditMode) {
        cancelCropMode();
        return;
    }
    if (!m_stage || !m_stage->isCropActive()) {
        setCropModeActive(false);
        return;
    }
    const QRect targetRect = m_stage->selectedImageCropRect();
    setCropModeActive(false);
    if (!targetRect.isEmpty()) {
        applyCrop(targetRect);
    }
}

void ImageViewer::cancelCropMode()
{
    setCropModeActive(false);
}
