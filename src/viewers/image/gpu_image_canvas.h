/**
 * @file gpu_image_canvas.h
 * @brief Hardware-accelerated OpenGL photo viewport with trilinear mipmaps, crisp pixel-grid
 *        inspection, procedural alpha checkerboard, and real-time non-destructive GLSL grading.
 */

#pragma once

#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QOpenGLBuffer>
#include <QOpenGLVertexArrayObject>
#include <QColor>
#include <QImage>
#include <QRectF>
#include <QSize>
#include <memory>

#include "core/services/image_adjustments.h"

class QOpenGLShaderProgram;

/**
 * @class GpuImageViewport
 * @brief Viewport-sized OpenGL surface mounted inside ImageViewer's QAbstractScrollArea.
 *
 * Unlike traditional QScrollArea child widgets that allocate gigantic scaled pixmaps at high zoom,
 * GpuImageViewport maintains a window-sized framebuffer (constant ~4-8 MB VRAM) and uploads the
 * full-resolution source QImage once as a premultiplied-alpha GPU texture with hardware mipmaps.
 * Panning, cursor-anchored zooming (2% to 3200%), window resizing, and studio grading sliders
 * execute in 0 ms on the CPU at native VSync refresh rates (60/120/144/240 Hz).
 */
class GpuImageViewport : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT

public:
    /**
     * @brief Constructs the OpenGL photo viewport.
     * @param parent Enclosing QAbstractScrollArea.
     */
    explicit GpuImageViewport(QWidget *parent = nullptr);

    /**
     * @brief Destructor; releases GPU textures, buffers, and shader program safely.
     */
    ~GpuImageViewport() override;

    /**
     * @brief Returns whether OpenGL context and shader initialization succeeded.
     */
    bool isGpuOperational() const { return !m_gpuFailed; }

    /**
     * @brief Queues or uploads a new source image to VRAM (replacing any previous texture).
     * @param image Decoded source QImage (null clears the GPU texture).
     */
    void setImage(const QImage &image);

    /**
     * @brief Updates the virtual image placement rectangle in viewport logical coordinates.
     * @param imgRect Target destination rect in viewport logical pixels.
     * @param zoomFactor Current logical zoom scale factor (1.0 = 100%).
     */
    void setViewTransform(const QRectF &imgRect, double zoomFactor);

    /**
     * @brief Configures stage gradient colors, theme polarity, and alpha transparency mode.
     * @param gradTop Top-left stage gradient stop.
     * @param gradMid Midpoint stage gradient stop.
     * @param gradBot Bottom-right stage gradient stop.
     * @param stageFlat Solid theme stage color (used for Theme transparency mode).
     * @param isDark True when an active dark theme preset is selected.
     * @param transparencyMode 0=White, 1=Checkerboard, 2=Theme, 3=Black.
     */
    void setStageStyle(const QColor &gradTop,
                       const QColor &gradMid,
                       const QColor &gradBot,
                       const QColor &stageFlat,
                       bool isDark,
                       int transparencyMode);

    /**
     * @brief Updates real-time non-destructive photo grading parameters (120+ Hz zero-copy preview).
     * @param adjustments Parametric grading state.
     */
    void setAdjustments(const ImageAdjustments &adjustments);

    /**
     * @brief Updates the interactive crop overlay geometry in viewport logical coordinates.
     * @param cropActive True when interactive crop mode is enabled.
     * @param cropVpRect Current crop selection rect in viewport coordinates (empty if awaiting drag).
     */
    void setCropOverlay(bool cropActive, const QRectF &cropVpRect);

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;

private:
    bool buildShaderProgram();
    void uploadPendingImageInCurrentContext();
    void destroyTextureInCurrentContext();

    bool m_glInitialized = false;
    bool m_gpuFailed = false;
    bool m_supportsMipmaps = false;
    bool m_supportsUnpackRowLength = false;
    bool m_supportsBgra = false;
    int m_maxTextureSize = 8192;

    std::unique_ptr<QOpenGLShaderProgram> m_program;
    QOpenGLVertexArrayObject m_vao;
    QOpenGLBuffer m_vbo;

    GLuint m_texImage = 0;
    QSize m_texPixelSize;
    bool m_hasAlpha = false;

    bool m_pendingDirty = false;
    QImage m_pendingImage;

    QRectF m_imgRect;
    double m_zoomFactor = 1.0;

    QColor m_gradTop = QColor("#1e2538");
    QColor m_gradMid = QColor("#151a28");
    QColor m_gradBot = QColor("#0e121c");
    QColor m_stageFlat = QColor("#151a28");
    bool m_isDark = true;
    int m_transparencyMode = 1; // Checkerboard

    ImageAdjustments m_adjustments;

    bool m_cropActive = false;
    QRectF m_cropVpRect;
};
