/**
 * @file image_viewer.h
 * @brief Hardware-accelerated OpenGL photo viewer and non-destructive grading host widget.
 */

#pragma once

#include "core/interfaces/i_pdf_viewer.h"
#include "core/services/image_adjustments.h"
#include "core/services/image_processor.h"

#include <QAbstractScrollArea>
#include <QImage>
#include <QPixmap>
#include <QResizeEvent>
#include <QWheelEvent>
#include <QWidget>

class ImageStageScrollArea;
class IImageStudioWidget;

/**
 * @brief High-performance hardware-accelerated photo viewer and editing canvas.
 *
 * Uses a viewport-sized OpenGL surface (GpuImageViewport) inside a virtualized QAbstractScrollArea
 * when hardware GPU acceleration is enabled, with automatic live fallback to a virtualized QPainter
 * viewport when GPU acceleration is disabled or running in headless offscreen tests.
 * Uploads full-resolution photos to VRAM once (with trilinear mipmaps and crisp high-zoom pixel
 * grids), eliminating CPU QImage::scaled() allocations on zoom and window resize.
 */
class ImageViewer : public QWidget {
    Q_OBJECT

public:
    explicit ImageViewer(QWidget *parent = nullptr);
    ~ImageViewer() override;

    /**
     * @brief Loads an image from disk into memory and uploads it once to the active canvas.
     * @param filePath Absolute path of the image file.
     * @return True if loaded successfully; false otherwise.
     */
    bool loadFile(const QString &filePath);

    /**
     * @brief Loads an already decoded QImage directly (e.g. from prefetch cache).
     * @param image Decoded QImage.
     * @return True if image is valid; false otherwise.
     */
    bool loadImage(const QImage &image);

    /**
     * @brief Clears currently loaded image and frees GPU/CPU backing resources.
     */
    void clear();

    QSize imageSize() const { return m_originalImage.size(); }

    /**
     * @brief Returns the current working image (automatically committing any unbaked live adjustments
     *        when queried by external save/export/clipboard callers if needed via renderedImage()).
     */
    const QImage &originalImage() const;

    double zoomFactor() const { return m_zoomFactor; }

    void resetZoom();
    void fitToWindow();
    bool isFitToWindow() const { return m_fitToWindow; }
    void zoomIn();
    void zoomOut();
    void setZoomFactor(double factor);

    /**
     * @brief Zooms into or out of the image anchored at a specific viewport position.
     * Keeps the image coordinate beneath viewportPos pinned with sub-pixel precision.
     * @param viewportPos Target focus point in viewport coordinates.
     * @param factor Zoom multiplier factor (e.g. 1.25 for zoom-in, 0.8 for zoom-out).
     */
    void zoomAt(const QPoint &viewportPos, double factor);

    void setZoomToolActive(bool active);
    bool isZoomToolActive() const { return m_zoomToolActive; }

    /**
     * @brief Returns the inner virtualized QAbstractScrollArea hosting the GPU/CPU viewport.
     */
    QAbstractScrollArea *scrollArea() const;

    /**
     * @brief Returns the active inner viewport widget rendering the photo.
     */
    QWidget *canvasWidget() const;

    /**
     * @brief Returns the coordinated background color matching the active theme preset.
     */
    QColor canvasBackgroundColor() const;

    /**
     * @brief Transparency background rendering mode for images with an alpha channel.
     */
    enum class TransparencyMode {
        White = 0,        ///< Solid pure white background.
        Checkerboard = 1, ///< Subtle checkerboard pattern (Photoshop / GIMP style). Default.
        Theme = 2,        ///< Theme coordinated background color.
        Black = 3         ///< Solid black background.
    };

    /**
     * @brief Gets the current transparency background mode of this viewer.
     */
    TransparencyMode transparencyMode() const;

    /**
     * @brief Sets transparency background mode for this viewer and refreshes canvas.
     */
    void setTransparencyMode(TransparencyMode mode);

    /**
     * @brief Permanently flattens image transparency onto a solid color (with full Undo/Redo support).
     * @param fillColor Color to replace transparent pixels with (defaults to pure white).
     */
    void removeTransparency(const QColor &fillColor = Qt::white);

    /**
     * @brief Helper indicating if the currently active theme is a dark theme.
     */
    bool isDarkTheme() const;

    /**
     * @brief Toggles editing capabilities on the image viewer.
     */
    void setEditMode(bool editMode);
    bool isEditMode() const { return m_isEditMode; }

    /**
     * @brief Updates real-time non-destructive GPU/CPU photo grading parameters (120+ Hz live preview).
     * @param adjustments Normalized parametric grading state.
     */
    void setLiveAdjustments(const ImageAdjustments &adjustments);

    /**
     * @brief Returns the active non-destructive grading parameter state.
     */
    const ImageAdjustments &liveAdjustments() const { return m_liveAdjustments; }

    /**
     * @brief Returns true if non-identity live grading parameters are currently active.
     */
    bool hasLiveAdjustments() const { return !m_liveAdjustments.isIdentity(); }

    /**
     * @brief Permanently bakes active non-destructive live adjustments onto m_originalImage with Undo tracking.
     */
    void commitLiveAdjustments();

    /**
     * @brief Discards any unbaked live grading adjustments without altering m_originalImage.
     */
    void resetLiveAdjustments();

    /**
     * @brief Attaches a modular Image Studio panel loaded from bubez_image.so.
     * @param studioWidget Newly created IImageStudioWidget instance (owned by ImageViewer).
     */
    void attachStudioWidget(IImageStudioWidget *studioWidget);

    /**
     * @brief Synchronously detaches and destroys the attached Image Studio panel (safe before plugin unload).
     */
    void detachStudioWidget();

    /**
     * @brief Builds visual timeline steps from the image undo/redo stacks for the History dialog.
     * @return Ordered list of history snapshots with thumbnails.
     */
    QList<PdfHistoryStep> historySteps() const;

    /**
     * @brief Restores the image to a specific snapshot index from historySteps().
     * @param index Target timeline index.
     */
    void restoreHistoryStep(int index);

    /**
     * @brief Returns whether a modular Image Studio panel is currently attached.
     */
    bool hasStudioWidget() const { return m_studioWidget != nullptr; }

    /**
     * @brief Selects the active tool page displayed in the Image Studio side panel.
     * @param toolIndex Integer value of ImageStudioTool (0..4).
     */
    void setStudioTool(int toolIndex);

    /**
     * @brief Supplies the active image file path on disk to the viewer and attached Image Studio panel.
     * @param filePath Absolute path to the loaded image file.
     */
    void setSourceFilePath(const QString &filePath);

    /**
     * @brief Returns the currently selected Image Studio tool page index.
     */
    int activeStudioTool() const { return m_activeStudioTool; }

    // Geometric & visual transformations
    void rotateClockwise();
    void rotateCounterClockwise();
    void flipHorizontal();
    void flipVertical();
    void invertColors();

    // Undo / Redo support
    bool canUndo() const { return !m_undoStack.isEmpty() || hasLiveAdjustments(); }
    bool canRedo() const { return !m_redoStack.isEmpty(); }
    void undo();
    void redo();
    void clearUndoRedo();

    /**
     * @brief Rescales the original image to target dimensions with full Undo/Redo tracking.
     */
    void resizeImage(int newWidth, int newHeight, Qt::TransformationMode mode = Qt::SmoothTransformation);

    /**
     * @brief Replaces the current image with a modified version with full Undo/Redo tracking.
     */
    void applyModifiedImage(const QImage &newImage);

    /**
     * @brief Applies Light, Contrast, Saturation, Hue, Temperature, and RGB adjustments with Undo/Redo tracking.
     */
    void adjustImage(int brightness, int contrast, int saturation,
                     int hue = 0, int temperature = 0,
                     int red = 0, int green = 0, int blue = 0);

    /**
     * @brief Crops the original image to the specified rectangle in image pixel coordinates.
     */
    void applyCrop(const QRect &cropRect);

    /**
     * @brief Toggles interactive visual cropping mode on the canvas.
     */
    void setCropModeActive(bool active);
    bool isCropModeActive() const;
    void confirmCrop();
    void cancelCropMode();

    bool isModified() const { return m_isModified || hasLiveAdjustments(); }
    void setModified(bool mod);

    /**
     * @brief Refreshes scrollbar styles and stage gradient based on active theme preset.
     */
    void updateTheme();

    /**
     * @brief Handles wheel zoom, pan, and scrollbar navigation.
     */
    void handleWheel(QWheelEvent *event);

signals:
    void undoAvailabilityChanged(bool canUndo, bool canRedo);
    void cropModeChanged(bool active);
    void modificationChanged(bool modified);
    void zoomChanged(double factor);
    void contextMenuRequested(const QPoint &globalPos);
    void resizeRequested();
    void metadataStatusChanged(const QString &message);

protected:
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    friend class ImageStageScrollArea;

    void syncStageImage();
    void syncStageView();
    void pushUndoState();

    ImageStageScrollArea *m_stage = nullptr;
    IImageStudioWidget *m_studioWidget = nullptr;

    QImage m_originalImage;
    mutable QImage m_bakedReadbackCache;
    mutable bool m_bakedCacheValid = false;
    ImageAdjustments m_liveAdjustments;

    QList<QImage> m_undoStack;
    QList<QImage> m_redoStack;
    double m_zoomFactor = 1.0;
    bool m_fitToWindow = true;
    bool m_zoomToolActive = false;
    bool m_isModified = false;
    TransparencyMode m_transparencyMode = TransparencyMode::Checkerboard;

    bool m_isEditMode = true;
    int m_activeStudioTool = 0;
    QString m_sourceFilePath;
};
