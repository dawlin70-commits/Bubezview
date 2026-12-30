/**
 * @file gpu_transition_overlay.h
 * @brief Hardware-accelerated OpenGL transition engine for file switches and gallery morphing.
 *
 * Implements VSync-locked (`QOpenGLWidget::frameSwapped` + monotonic `QElapsedTimer`) GLSL shader
 * animations for both sibling file transitions (`ZoomFade`, `ParallaxSlide`, `CrossFade`) and
 * Folder Gallery card morphing (`ZoomInToViewer`, `ZoomOutToGallery`). Keeps a 1x1 warm idle surface
 * when GPU acceleration is active so transitions launch on frame 0 without GL context creation stalls,
 * while freeing full-resolution snapshot textures immediately upon completion.
 */

#pragma once

#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QOpenGLBuffer>
#include <QOpenGLVertexArrayObject>
#include <QColor>
#include <QEasingCurve>
#include <QElapsedTimer>
#include <QPixmap>
#include <QRect>
#include <QSizeF>
#include <memory>

#include "gallery_zoom_transition.h"
#include "theme_manager.h"

class QOpenGLShaderProgram;
class QTimer;

/**
 * @class GpuTransitionOverlay
 * @brief Unified VSync-locked OpenGL transition overlay widget with analytical SDF clipping.
 */
class GpuTransitionOverlay : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT

public:
    /**
     * @brief Active transition rendering mode.
     */
    enum class Mode {
        Idle = 0,         ///< Inactive 1x1 transparent warm state (0% GPU/CPU usage)
        FileSwitch = 1,   ///< Sibling file switch (ZoomFade, ParallaxSlide, CrossFade)
        GalleryMorph = 2, ///< Morphing card zoom between Folder Gallery and full viewer
        FrozenFrame = 3   ///< Static freeze-frame shield covering m_stackedWidget during synchronous load
    };

    /**
     * @brief Constructs the hardware-accelerated OpenGL transition overlay.
     * @param parent Container widget (typically m_centralContainer in BaseSkin).
     */
    explicit GpuTransitionOverlay(QWidget *parent = nullptr);

    /**
     * @brief Destructor; releases OpenGL textures, buffers, and shader program safely.
     */
    ~GpuTransitionOverlay() override;

    /**
     * @brief Returns whether the OpenGL context and GLSL shader program compiled without error.
     *
     * Before the first `initializeGL()` call, returns true optimistically if `GpuAccelerationManager`
     * detected a valid OpenGL driver; becomes false automatically if shader compilation fails.
     * @return True if GPU transitions can run; false if caller should fall back to software QPainter.
     */
    bool isGpuOperational() const { return !m_gpuFailed; }

    /**
     * @brief Returns whether any transition animation is currently active.
     */
    bool isRunning() const { return m_mode != Mode::Idle; }

    /**
     * @brief Returns whether a sibling file transition is currently active.
     */
    bool isFileTransitionRunning() const { return m_mode == Mode::FileSwitch; }

    /**
     * @brief Returns whether a gallery morph transition is currently active.
     */
    bool isGalleryMorphRunning() const { return m_mode == Mode::GalleryMorph; }

    /**
     * @brief Enables or suspends the warm 1x1 idle surface when the user toggles GPU acceleration.
     * @param enabled True to warm/enable the OpenGL surface; false to stop and hide completely.
     */
    void setGpuEnabled(bool enabled);

    /**
     * @brief Displays a static frozen snapshot over m_stackedWidget while a viewer loads underneath,
     * preventing any intermediate full-window flash before the morph animation begins.
     * @param framePix Pre-transition snapshot to hold on screen.
     * @param overlayGeom Overlay geometry matching m_stackedWidget.
     */
    void holdFrozenFrame(const QPixmap &framePix, const QRect &overlayGeom);

    /**
     * @brief Starts a VSync-locked sibling file transition (ZoomFade, ParallaxSlide, CrossFade).
     * @param oldPix Snapshot of the outgoing viewer before loading the new file.
     * @param bgColor Viewer canvas background color used outside scaled/shifted bounds.
     * @param effect Chosen transition style.
     * @param forward True when navigating to next file; false when navigating to previous.
     * @param durationMs Animation duration in milliseconds.
     * @param easing Easing curve type.
     * @param overlayGeom Target overlay geometry matching m_stackedWidget.
     */
    void startFileTransition(const QPixmap &oldPix,
                             const QColor &bgColor,
                             TransitionEffect effect,
                             bool forward,
                             int durationMs,
                             QEasingCurve::Type easing,
                             const QRect &overlayGeom);

    /**
     * @brief Starts a VSync-locked two-texture file switch transition (Slide push or Card Stack).
     * @param oldPix Snapshot of the outgoing viewer before switching files.
     * @param newPix Snapshot of the incoming viewer after switching files.
     * @param bgColor Canvas background color used for gaps or recessed deck background.
     * @param effect TransitionEffect::ParallaxSlide (Slide) or TransitionEffect::ZoomFade (Card Stack).
     * @param forward True when advancing to the next file; false for previous.
     * @param durationMs Animation duration in milliseconds.
     * @param easing Easing curve type.
     * @param overlayGeom Target overlay geometry matching m_stackedWidget.
     */
    void startFileSlide(const QPixmap &oldPix,
                        const QPixmap &newPix,
                        const QColor &bgColor,
                        TransitionEffect effect,
                        bool forward,
                        int durationMs,
                        QEasingCurve::Type easing,
                        const QRect &overlayGeom);

    /**
     * @brief Starts a VSync-locked morphing zoom transition between Folder Gallery and a viewer.
     * @param sourcePix Snapshot of the view before the transition (masked gallery or outgoing viewer).
     * @param targetPix Snapshot of the view after the transition (incoming viewer or masked gallery).
     * @param cardRect Geometry of the clicked/target gallery card in overlay logical coordinates.
     * @param direction ZoomInToViewer or ZoomOutToGallery.
     * @param durationMs Animation duration in milliseconds.
     * @param cardThumbnail Isolated pixmap of the full card frame and label.
     * @param thumbRect Exact thumbnail/icon geometry inside cardRect in overlay logical coordinates.
     * @param thumbPixmap Isolated pixmap of the thumbnail/icon region.
     * @param viewerRect Full viewer bounds within the overlay.
     * @param backdropColor Solid backdrop color used for opaque ZoomIn dimming.
     * @param overlayGeom Target overlay geometry matching m_stackedWidget.
     */
    void startGalleryMorph(const QPixmap &sourcePix,
                           const QPixmap &targetPix,
                           const QRect &cardRect,
                           GalleryZoomTransition::Direction direction,
                           int durationMs,
                           const QPixmap &cardThumbnail,
                           const QRect &thumbRect,
                           const QPixmap &thumbPixmap,
                           const QRect &viewerRect,
                           const QColor &backdropColor,
                           const QRect &overlayGeom);

    /**
     * @brief Immediately stops any running transition, frees snapshot textures, and parks at 1x1 idle.
     */
    void stop();

signals:
    /**
     * @brief Emitted when a gallery morph transition finishes naturally.
     */
    void galleryMorphFinished();

    /**
     * @brief Emitted when a sibling file switch transition finishes naturally.
     */
    void fileTransitionFinished();

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;

private slots:
    void onFrameSwapped();
    void onWatchdogTick();

private:
    struct PendingTextures {
        bool dirty = false;
        QPixmap source;
        QPixmap target;
        QPixmap card;
        QPixmap thumb;
    };

    bool buildShaderProgram();
    GLuint uploadPixmapTexture(const QPixmap &pix, bool generateMipmaps, QSizeF *outLogicalSize = nullptr);
    void uploadPendingTexturesInCurrentContext();
    void destroyTexturesInCurrentContext();
    void parkIdleSurface();
    void finishActiveTransition();
    qreal currentEasedProgress() const;

    Mode m_mode = Mode::Idle;
    bool m_glInitialized = false;
    bool m_gpuFailed = false;
    bool m_gpuEnabled = true;
    bool m_supportsMipmaps = false;
    bool m_supportsUnpackRowLength = false;
    bool m_supportsBgra = false;

    std::unique_ptr<QOpenGLShaderProgram> m_program;
    QOpenGLVertexArrayObject m_vao;
    QOpenGLBuffer m_vbo;

    GLuint m_texSource = 0;
    GLuint m_texTarget = 0;
    GLuint m_texCard = 0;
    GLuint m_texThumb = 0;
    bool m_ownsTexThumb = false;

    QSizeF m_sourceLogicalSize;
    QSizeF m_targetLogicalSize;

    PendingTextures m_pending;

    // Timing & VSync pacing
    QElapsedTimer m_elapsed;
    qint64 m_durationNs = 140000000LL;
    qint64 m_lastSwapNs = 0;
    QEasingCurve m_easing;
    QTimer *m_watchdogTimer = nullptr;

    // FileSwitch uniforms
    TransitionEffect m_fileEffect = TransitionEffect::ZoomFade;
    bool m_fileForward = true;
    bool m_fileHasTargetTex = false;
    QColor m_bgColor = QColor(0x22, 0x26, 0x2b);

    // GalleryMorph uniforms
    GalleryZoomTransition::Direction m_morphDirection = GalleryZoomTransition::Direction::ZoomInToViewer;
    QRect m_cardRect;
    QRect m_startRect;
    QRect m_endRect;
    qreal m_targetRadius = 10.0;
    bool m_hasCardTex = false;
    QColor m_backdropColor = QColor(0x17, 0x19, 0x1c);
};
