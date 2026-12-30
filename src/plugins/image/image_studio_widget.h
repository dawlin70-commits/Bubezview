/**
 * @file image_studio_widget.h
 * @brief Embedded Image Studio side panel implemented inside bubez_image.so.
 */

#pragma once

#include "core/interfaces/i_image_studio_plugin.h"
#include "core/services/image_processor.h"

#include <QSlider>
#include <QComboBox>
#include <QScrollArea>
#include <QStackedWidget>
#include <QLineEdit>
#include <QDateTimeEdit>
#include <QListWidget>
#include <QLabel>
#include <QPushButton>

/**
 * @class ImageStudioWidget
 * @brief Docked right-hand photo editing workspace hosted inside ImageViewer Edit Mode.
 */
class ImageStudioWidget : public IImageStudioWidget {
    Q_OBJECT

public:
    /**
     * @brief Constructs the modular Image Studio side panel.
     * @param parent Optional parent widget.
     */
    explicit ImageStudioWidget(QWidget *parent = nullptr);
    ~ImageStudioWidget() override = default;

    /** @copydoc IImageStudioWidget::setSourceImage */
    void setSourceImage(const QImage &image) override;

    /** @copydoc IImageStudioWidget::setSourceFilePath */
    void setSourceFilePath(const QString &filePath) override;

    /** @copydoc IImageStudioWidget::setOnMetadataStatus */
    void setOnMetadataStatus(std::function<void(const QString &statusMsg)> cb) override;

    /** @copydoc IImageStudioWidget::updateTheme */
    void updateTheme() override;

    /** @copydoc IImageStudioWidget::setActiveTool */
    void setActiveTool(int toolIndex) override;

    /** @copydoc IImageStudioWidget::activeTool */
    int activeTool() const override;

    /** @copydoc IImageStudioWidget::setOnApplyImage */
    void setOnApplyImage(std::function<void(const QImage &)> cb) override;

    /** @copydoc IImageStudioWidget::setOnRequestCrop */
    void setOnRequestCrop(std::function<void()> cb) override;

    /** @copydoc IImageStudioWidget::setOnRequestRotate */
    void setOnRequestRotate(std::function<void(bool clockwise)> cb) override;

    /** @copydoc IImageStudioWidget::setOnRequestFlip */
    void setOnRequestFlip(std::function<void(bool horizontal)> cb) override;

    /** @copydoc IImageStudioWidget::setOnRequestRemoveTransparency */
    void setOnRequestRemoveTransparency(std::function<void()> cb) override;

    /** @copydoc IImageStudioWidget::setOnRequestResize */
    void setOnRequestResize(std::function<void()> cb) override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void setupUi();
    void resetColorSliders();
    void resetEffectSliders();
    void resetAllSliders();
    void applyColorAdjustments();
    void applyAutoEnhance();
    void applySelectedPreset();
    void applyEffects();
    void refreshMetadataFields();
    void onCitySearchTextChanged(const QString &text);
    void applySelectedCityItem(QListWidgetItem *item);
    void hideCityPopup();
    void identifyLocationWithGemini();
    void searchLocationWithGoogleLens();
    void saveMetadataLossless();
    void stripMetadataLossless();

    QImage m_sourceImage;
    QString m_sourceFilePath;

    std::function<void(const QImage &)> m_onApplyImage;
    std::function<void()> m_onRequestCrop;
    std::function<void(bool)> m_onRequestRotate;
    std::function<void(bool)> m_onRequestFlip;
    std::function<void()> m_onRequestRemoveTransparency;
    std::function<void()> m_onRequestResize;
    std::function<void(const QString &)> m_onMetadataStatus;

    QScrollArea *m_scrollArea = nullptr;
    QStackedWidget *m_toolStack = nullptr;

    // Auto enhance
    QComboBox *m_comboEnhanceProfile = nullptr;

    // Light & color sliders
    QSlider *m_sliderBrightness = nullptr;
    QSlider *m_sliderContrast = nullptr;
    QSlider *m_sliderSaturation = nullptr;
    QSlider *m_sliderTemperature = nullptr;
    QSlider *m_sliderHue = nullptr;

    // Presets
    QComboBox *m_comboPresets = nullptr;
    QSlider *m_sliderPresetStrength = nullptr;

    // Effects
    QSlider *m_sliderSharpen = nullptr;
    QSlider *m_sliderBlur = nullptr;
    QSlider *m_sliderVignette = nullptr;

    // EXIF / XMP Metadata page
    QDateTimeEdit *m_editMetaDate = nullptr;
    QListWidget *m_listCityResults = nullptr;
    QLineEdit *m_editMetaCity = nullptr;
    QLineEdit *m_editMetaCountry = nullptr;
    QLineEdit *m_editMetaLocation = nullptr;
    QLineEdit *m_editMetaGps = nullptr;
    QLineEdit *m_editMetaAuthor = nullptr;
    QLineEdit *m_editMetaDescription = nullptr;
    QPushButton *m_btnGeminiLocate = nullptr;
    QLabel *m_lblGeminiStatus = nullptr;
    QPushButton *m_btnGoogleLens = nullptr;
    QPushButton *m_btnDownloadCityDb = nullptr;
    QPushButton *m_btnMetaSave = nullptr;
    QPushButton *m_btnMetaStrip = nullptr;
    QLabel *m_lblMetaNotice = nullptr;
};
