/**
 * @file pdf_signature_dialog.h
 * @brief Modern tabbed dialog for managing, importing, and drawing PDF signatures and emblems.
 */

#pragma once

#include "dialogs/frameless_dialog.h"
#include <QImage>
#include <QPainterPath>
#include <vector>
#include "core/services/image_processor.h"

class QButtonGroup;
class QStackedWidget;
class QListWidget;
class QSlider;
class QCheckBox;
class QPushButton;
class QLabel;

/**
 * @brief Interactive drawing canvas widget for capturing freehand signatures.
 */
class SignatureCanvasWidget : public QWidget
{
    Q_OBJECT

public:
    /** @brief Constructs the freehand signature drawing canvas. */
    explicit SignatureCanvasWidget(QWidget *parent = nullptr);

    /** @brief Clears all drawn signature strokes from the canvas. */
    void clearCanvas();
    /** @brief Returns true if no strokes have been drawn yet. */
    bool isEmpty() const { return m_paths.empty(); }
    /** @brief Sets the active ink stroke color. */
    void setStrokeColor(const QColor &color);
    /** @brief Sets the active ink stroke thickness in pixels. */
    void setStrokeWidth(int width);
    /** @brief Renders the drawn strokes cropped to their bounding box on a transparent QImage. */
    QImage renderSignatureImage() const;

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    struct Stroke {
        QPainterPath path;
        QColor color;
        int width;
    };

    std::vector<Stroke> m_paths;
    QPainterPath m_currentPath;
    QColor m_currentColor;
    int m_currentWidth;
    bool m_isDrawing;
};

/**
 * @brief Unified dialog for Signatures & Emblems supporting saved library, image/emblem import
 *        with Instant Alpha background removal, freehand drawing, and digital certificate hub access.
 */
class PdfSignatureDialog : public FramelessDialog
{
    Q_OBJECT

public:
    explicit PdfSignatureDialog(QWidget *parent = nullptr);
    ~PdfSignatureDialog() override;

    /**
     * @brief Returns the final transparent signature or emblem image selected or created.
     * @return Transparent QImage.
     */
    QImage signatureImage() const { return m_finalSignature; }

    /**
     * @brief Returns true if the user requested to open the Cryptographic Digital Signature Hub.
     */
    bool isCryptoSignatureRequested() const { return m_cryptoSigRequested; }

private slots:
    void onTabChanged(int index);
    void onColorChanged(const QColor &color);
    void onBrowseImageClicked();
    void onThresholdSliderChanged(int value);
    void onSavedItemSelectionChanged();
    void onDeleteSavedClicked();
    void onAcceptClicked();

private:
    void setupUi();
    void setupSavedTab();
    void setupImageTab();
    void setupDrawTab();
    void setupDigitalTab();
    void selectTab(int index);
    void loadSavedSignatures();
    void processImportedImage();
    QString signaturesDirPath() const;

    QButtonGroup *m_tabGroup = nullptr;
    QStackedWidget *m_stack = nullptr;

    // Pages
    QWidget *m_tabSaved = nullptr;
    QWidget *m_tabImage = nullptr;
    QWidget *m_tabDraw = nullptr;
    QWidget *m_tabDigital = nullptr;

    // Saved Tab
    QListWidget *m_listSaved = nullptr;
    QPushButton *m_btnAddFromImage = nullptr;
    QPushButton *m_btnAddFreehand = nullptr;
    QPushButton *m_btnDeleteSaved = nullptr;
    QLabel *m_lblEmptySaved = nullptr;

    // Draw Tab
    SignatureCanvasWidget *m_canvas = nullptr;
    QPushButton *m_btnColorBlack = nullptr;
    QPushButton *m_btnColorBlue = nullptr;
    QSlider *m_sliderWidth = nullptr;
    QPushButton *m_btnClearCanvas = nullptr;

    // Image / Emblem Import Tab
    QString m_importedSourcePath;
    QImage m_rawImportedImage;
    QImage m_processedImportedImage;
    QLabel *m_lblImagePreview = nullptr;
    QSlider *m_sliderThreshold = nullptr;
    QLabel *m_lblToleranceVal = nullptr;
    QCheckBox *m_chkAutoRemoveWhite = nullptr;
    QCheckBox *m_chkContiguousOnly = nullptr;
    QPushButton *m_btnBrowseImage = nullptr;
    QPushButton *m_btnResetKeyColor = nullptr;
    QColor m_targetKeyColor = Qt::white;
    QPoint m_seedPoint = QPoint(-1, -1);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    // Common Footer
    QCheckBox *m_chkSaveToLibrary = nullptr;
    QPushButton *m_btnOk = nullptr;
    QPushButton *m_btnCancel = nullptr;

    QImage m_finalSignature;
    bool m_cryptoSigRequested = false;
};
