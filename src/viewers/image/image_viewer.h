#pragma once

#include "core/interfaces/i_pdf_viewer.h"
#include <QWidget>
#include <QImage>
#include <QPixmap>
#include <QScrollArea>
#include <QResizeEvent>
#include <QWheelEvent>
#include "core/services/image_processor.h"

class ImageCanvasWidget;
class IImageStudioWidget;
class QTimer;

/**
 * @brief High-performance hardware-accelerated image viewer widget.
 *
 * Supports smooth rendering, panning, zooming, 90-degree rotations,
 * horizontal/vertical flipping, and color inversion.
 * Features full QScrollArea support with high-contrast visible scrollbars
 * and mouse click-and-drag panning.
 */
class ImageViewer : public QWidget {
    Q_OBJECT

public:
    explicit ImageViewer(QWidget *parent = nullptr);
    ~ImageViewer() override;

    /**
     * @brief Loads an image from disk into memory.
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
     * @brief Clears currently loaded image and frees backing pixmap cache.
     */
    void clear();
    
    QSize imageSize() const { return m_originalImage.size(); }
    const QImage &originalImage() const { return m_originalImage; }
    double zoomFactor() const { return m_zoomFactor; }

    void resetZoom();
    void fitToWindow();
    bool isFitToWindow() const { return m_fitToWindow; }
    void zoomIn();
    void zoomOut();
    void setZoomFactor(double factor);

    /**
     * @brief Zooms into or out of the image anchored at a specific viewport position.
     * Keeps the pixel beneath the viewport coordinate fixed after scaling.
     * @param viewportPos Target focus point in viewport coordinates.
     * @param factor Zoom multiplier factor (e.g. 1.25 for zoom-in, 0.8 for zoom-out).
     */
    void zoomAt(const QPoint &viewportPos, double factor);

    void setZoomToolActive(bool active);
    bool isZoomToolActive() const { return m_zoomToolActive; }

    /**
     * @brief Returns the inner QScrollArea holding the image canvas.
     * @return Pointer to scroll area.
     */
    QScrollArea *scrollArea() const { return m_scrollArea; }

    /**
     * @brief Returns the canvas widget rendering the image and crop selection.
     * @return Pointer to inner canvas widget.
     */
    QWidget *canvasWidget() const { return reinterpret_cast<QWidget*>(m_canvas); }

    /**
     * @brief Returns the coordinated background color matching the active theme preset.
     */
    QColor canvasBackgroundColor() const;

    /**
     * @brief Transparency background rendering mode for images with an alpha channel.
     *
     * Checkerboard is the fixed application-wide default: the user-facing setting was
     * removed because it is the only mode that keeps every kind of transparent image
     * readable (dark signatures, white logos, soft shadows). The other modes are kept
     * for internal/programmatic use only.
     */
    enum class TransparencyMode {
        White,        ///< Solid pure white background.
        Checkerboard, ///< Subtle checkerboard pattern (Photoshop / GIMP style). Default.
        Theme,        ///< Theme coordinated background color (Dark Slate / Breeze Dark / Native).
        Black         ///< Solid black background.
    };

    /**
     * @brief Gets the current transparency background mode of this viewer.
     * @return Active mode (Checkerboard unless changed programmatically).
     */
    TransparencyMode transparencyMode() const;

    /**
     * @brief Sets transparency background mode for this viewer and refreshes canvas.
     * @param mode Mode to apply. Not persisted to settings.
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
     * @return Integer value of ImageStudioTool (0..3).
     */
    int activeStudioTool() const { return m_activeStudioTool; }

    // Geometric & visual transformations
    void rotateClockwise();
    void rotateCounterClockwise();
    void flipHorizontal();
    void flipVertical();
    void invertColors();

    // Undo / Redo support
    bool canUndo() const { return !m_undoStack.isEmpty(); }
    bool canRedo() const { return !m_redoStack.isEmpty(); }
    void undo();
    void redo();
    void clearUndoRedo();

    // Geometric cropping & visual tools
    /**
     * @brief Rescales the original image to target dimensions with full Undo/Redo tracking.
     * @param newWidth Target width in pixels.
     * @param newHeight Target height in pixels.
     * @param mode Resampling interpolation quality (SmoothTransformation or FastTransformation).
     */
    void resizeImage(int newWidth, int newHeight, Qt::TransformationMode mode = Qt::SmoothTransformation);

    /**
     * @brief Replaces the current image with a modified version (e.g. from Photo Studio) with full Undo/Redo tracking.
     * @param newImage The modified image.
     */
    void applyModifiedImage(const QImage &newImage);

    /**
     * @brief Applies Light, Contrast, Saturation, Hue, Temperature, and RGB adjustments with Undo/Redo tracking.
     * @param brightness Level in range [-100, 100].
     * @param contrast Level in range [-100, 100].
     * @param saturation Level in range [-100, 100].
     * @param hue Hue angle shift in degrees in range [-180, 180].
     * @param temperature Color temperature in range [-100, 100].
     * @param red Red channel adjustment in range [-100, 100].
     * @param green Green channel adjustment in range [-100, 100].
     * @param blue Blue channel adjustment in range [-100, 100].
     */
    void adjustImage(int brightness, int contrast, int saturation,
                     int hue = 0, int temperature = 0,
                     int red = 0, int green = 0, int blue = 0);

    /**
     * @brief Crops the original image to the specified rectangle.
     * @param cropRect Bounding rectangle in original image coordinates.
     */
    void applyCrop(const QRect &cropRect);

    /**
     * @brief Toggles interactive visual cropping mode on the canvas.
     * @param active True to activate crop selection; false to cancel.
     */
    void setCropModeActive(bool active);
    bool isCropModeActive() const;
    void confirmCrop();
    void cancelCropMode();

    bool isModified() const { return m_isModified; }
    void setModified(bool mod);

    /**
     * @brief Refreshes scrollbar styles and canvas background based on active theme preset.
     */
    void updateTheme();

    /**
     * @brief Handles wheel zoom, pan, and adjacent image file navigation.
     * @param event The wheel event.
     */
    void handleWheel(QWheelEvent *event);

signals:
    /**
     * @brief Emitted when the undo/redo availability changes.
     * @param canUndo True if undo actions are available.
     * @param canRedo True if redo actions are available.
     */
    void undoAvailabilityChanged(bool canUndo, bool canRedo);

    /**
     * @brief Emitted when interactive crop mode state changes.
     * @param active True if currently in crop selection mode.
     */
    void cropModeChanged(bool active);
    /**
     * @brief Emitted when the image dirty/modified state changes.
     * @param modified True if image has unsaved modifications; false otherwise.
     */
    void modificationChanged(bool modified);

    /**
     * @brief Emitted when the image zoom factor changes.
     * @param factor Current zoom scale factor.
     */
    void zoomChanged(double factor);

    /**
     * @brief Emitted when the user right-clicks on the canvas or viewport to request a context menu.
     * @param globalPos Mouse position in global screen coordinates.
     */
    void contextMenuRequested(const QPoint &globalPos);

    /**
     * @brief Emitted when the Image Studio panel requests opening the Resize Image dialog.
     */
    void resizeRequested();

    /**
     * @brief Emitted when the Image Studio EXIF/Metadata panel saves/strips metadata or copies to Google Lens.
     * @param message User-facing status notification message.
     */
    void metadataStatusChanged(const QString &message);

protected:
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updateScaledPixmap();
    void updateScaledPixmapFast();
    void pushUndoState();

    QScrollArea *m_scrollArea = nullptr;
    ImageCanvasWidget *m_canvas = nullptr;
    IImageStudioWidget *m_studioWidget = nullptr;
    QTimer *m_smoothResizeTimer = nullptr;

    QImage m_originalImage;
    QList<QImage> m_undoStack;
    QList<QImage> m_redoStack;
    QPixmap m_scaledPixmap;
    double m_zoomFactor;
    bool m_fitToWindow;
    bool m_zoomToolActive;
    bool m_isModified;
    TransparencyMode m_transparencyMode = TransparencyMode::Checkerboard;

    bool m_isEditMode = true;
    int m_activeStudioTool = 0;
    QString m_sourceFilePath;
};
