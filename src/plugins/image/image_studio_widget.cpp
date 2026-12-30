/**
 * @file image_studio_widget.cpp
 * @brief Implementation of the modular Image Studio side panel inside bubez_image.so.
 */

#include "image_studio_widget.h"
#include "core/services/theme_manager.h"
#include "core/services/exif_parser.h"
#include "core/services/gemini_location_service.h"
#include "core/services/geo_locator.h"
#include "ui/dialogs/frameless_dialog.h"
#include "ui/dialogs/gemini_api_key_dialog.h"
#include "ui/vector_icons.h"

#include <QAction>
#include <QMenu>

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QFrame>
#include <QLabel>
#include <QListView>
#include <QPushButton>
#include <QScrollBar>
#include <QGuiApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QMessageBox>
#include <QUrl>
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QHideEvent>
#include <QRegularExpression>
#include <QApplication>
#include <cmath>

namespace {

/**
 * @brief Scoped wait-cursor guard for synchronous CPU-bound image processing steps.
 */
struct ScopedWaitCursor {
    ScopedWaitCursor() { QGuiApplication::setOverrideCursor(Qt::WaitCursor); }
    ~ScopedWaitCursor() { QGuiApplication::restoreOverrideCursor(); }
};

} // namespace

ImageStudioWidget::ImageStudioWidget(QWidget *parent)
    : IImageStudioWidget(parent)
{
    setObjectName(QStringLiteral("ImageStudioWidget"));
    // Slightly wider sidebar to avoid clipping localized 2-column button labels
    setFixedWidth(292);
    setupUi();
    updateTheme();
}

void ImageStudioWidget::setSourceImage(const QImage &image)
{
    m_sourceImage = image;
    resetAllSliders();
}

void ImageStudioWidget::setSourceFilePath(const QString &filePath)
{
    m_sourceFilePath = filePath;
    refreshMetadataFields();
}

void ImageStudioWidget::setOnMetadataStatus(std::function<void(const QString &statusMsg)> cb)
{
    m_onMetadataStatus = std::move(cb);
}

void ImageStudioWidget::setOnApplyImage(std::function<void(const QImage &)> cb)
{
    m_onApplyImage = std::move(cb);
}

void ImageStudioWidget::setOnRequestCrop(std::function<void()> cb)
{
    m_onRequestCrop = std::move(cb);
}

void ImageStudioWidget::setOnRequestRotate(std::function<void(bool clockwise)> cb)
{
    m_onRequestRotate = std::move(cb);
}

void ImageStudioWidget::setOnRequestFlip(std::function<void(bool horizontal)> cb)
{
    m_onRequestFlip = std::move(cb);
}

void ImageStudioWidget::setOnRequestRemoveTransparency(std::function<void()> cb)
{
    m_onRequestRemoveTransparency = std::move(cb);
}

void ImageStudioWidget::setOnRequestResize(std::function<void()> cb)
{
    m_onRequestResize = std::move(cb);
}

void ImageStudioWidget::setActiveTool(int toolIndex)
{
    if (!m_toolStack || m_toolStack->count() == 0) return;
    hideCityPopup();
    const int clamped = qBound(0, toolIndex, m_toolStack->count() - 1);
    m_toolStack->setCurrentIndex(clamped);
    if (clamped == static_cast<int>(ImageStudioTool::Metadata)) {
        refreshMetadataFields();
    }
    if (m_scrollArea && m_scrollArea->verticalScrollBar()) {
        m_scrollArea->verticalScrollBar()->setValue(0);
    }
}

int ImageStudioWidget::activeTool() const
{
    return m_toolStack ? m_toolStack->currentIndex() : 0;
}

void ImageStudioWidget::setupUi()
{
    auto *outerLay = new QVBoxLayout(this);
    outerLay->setContentsMargins(0, 0, 0, 0);
    outerLay->setSpacing(0);

    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setObjectName(QStringLiteral("ImageStudioScroll"));
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_toolStack = new QStackedWidget(m_scrollArea);
    m_toolStack->setObjectName(QStringLiteral("ImageStudioCanvas"));

    auto makePage = [&]() -> std::pair<QWidget *, QVBoxLayout *> {
        auto *page = new QWidget(m_toolStack);
        page->setObjectName(QStringLiteral("ImageStudioCanvas"));
        auto *lay = new QVBoxLayout(page);
        lay->setContentsMargins(12, 12, 12, 16);
        lay->setSpacing(12);
        return {page, lay};
    };

    auto makeSectionCard = [&](QWidget *parent, QVBoxLayout *parentLay, const QString &title) -> std::pair<QFrame *, QVBoxLayout *> {
        auto *card = new QFrame(parent);
        card->setObjectName(QStringLiteral("ImageStudioCard"));
        auto *cardLay = new QVBoxLayout(card);
        cardLay->setContentsMargins(12, 10, 12, 12);
        cardLay->setSpacing(8);
        auto *hdr = new QLabel(title, card);
        hdr->setObjectName(QStringLiteral("ImageStudioSectionTitle"));
        cardLay->addWidget(hdr);
        parentLay->addWidget(card);
        return {card, cardLay};
    };

    auto makeSliderRow = [](QWidget *parent, const QString &label, int minV, int maxV, int defV,
                            QSlider **outSlider, const QString &suffix = QString()) -> QWidget * {
        auto *rowW = new QWidget(parent);
        auto *vLay = new QVBoxLayout(rowW);
        vLay->setContentsMargins(0, 0, 0, 0);
        vLay->setSpacing(2);

        auto *top = new QHBoxLayout();
        top->setContentsMargins(0, 0, 0, 0);
        auto *lbl = new QLabel(label, rowW);
        auto *val = new QLabel(QString::number(defV) + suffix, rowW);
        val->setObjectName(QStringLiteral("ImageStudioValLabel"));
        top->addWidget(lbl);
        top->addStretch(1);
        top->addWidget(val);
        vLay->addLayout(top);

        auto *slider = new QSlider(Qt::Horizontal, rowW);
        slider->setRange(minV, maxV);
        slider->setValue(defV);
        QObject::connect(slider, &QSlider::valueChanged, val, [val, suffix](int v) {
            val->setText(QString::number(v) + suffix);
        });
        vLay->addWidget(slider);

        *outSlider = slider;
        return rowW;
    };

    // --- Page 0: Transform & Geometry ---
    {
        auto [page, pageLay] = makePage();
        auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Transform"));
        auto *grid = new QGridLayout();
        grid->setSpacing(6);

        auto makeBtn = [&](const QString &text, std::function<void()> cb) {
            auto *b = new QPushButton(text, card);
            b->setObjectName(QStringLiteral("ImageStudioSecBtn"));
            b->setCursor(Qt::PointingHandCursor);
            b->setMinimumHeight(28);
            connect(b, &QPushButton::clicked, this, [cb = std::move(cb)]() {
                if (cb) cb();
            });
            return b;
        };

        grid->addWidget(makeBtn(tr("Rotate Left"), [this]() { if (m_onRequestRotate) m_onRequestRotate(false); }), 0, 0);
        grid->addWidget(makeBtn(tr("Rotate Right"), [this]() { if (m_onRequestRotate) m_onRequestRotate(true); }), 0, 1);
        grid->addWidget(makeBtn(tr("Flip H"), [this]() { if (m_onRequestFlip) m_onRequestFlip(true); }), 1, 0);
        grid->addWidget(makeBtn(tr("Flip V"), [this]() { if (m_onRequestFlip) m_onRequestFlip(false); }), 1, 1);
        grid->addWidget(makeBtn(tr("Crop"), [this]() { if (m_onRequestCrop) m_onRequestCrop(); }), 2, 0);
        grid->addWidget(makeBtn(tr("Resize..."), [this]() { if (m_onRequestResize) m_onRequestResize(); }), 2, 1);
        grid->addWidget(makeBtn(tr("Flatten Alpha"), [this]() { if (m_onRequestRemoveTransparency) m_onRequestRemoveTransparency(); }), 3, 0, 1, 2);

        cardLay->addLayout(grid);
        pageLay->addStretch(1);
        m_toolStack->addWidget(page);
    }

    // --- Page 1: Light & Color (Auto Enhance + Adjustments) ---
    {
        auto [page, pageLay] = makePage();

        // Auto Enhance
        {
            auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Auto Enhance"));
            m_comboEnhanceProfile = new QComboBox(card);
            m_comboEnhanceProfile->setView(new QListView(m_comboEnhanceProfile));
            m_comboEnhanceProfile->addItem(tr("Natural"), static_cast<int>(ImageProcessor::AutoEnhanceOptions::Profile::Natural));
            m_comboEnhanceProfile->addItem(tr("Vivid"), static_cast<int>(ImageProcessor::AutoEnhanceOptions::Profile::Vivid));
            m_comboEnhanceProfile->addItem(tr("Backlight Shadows"), static_cast<int>(ImageProcessor::AutoEnhanceOptions::Profile::BacklightShadows));
            m_comboEnhanceProfile->addItem(tr("Dehaze & Clear"), static_cast<int>(ImageProcessor::AutoEnhanceOptions::Profile::DehazeClear));
            m_comboEnhanceProfile->setMinimumHeight(30);
            cardLay->addWidget(m_comboEnhanceProfile);

            auto *btnEnhance = new QPushButton(tr("Apply Auto Enhance"), card);
            btnEnhance->setObjectName(QStringLiteral("ImageStudioPrimaryBtn"));
            btnEnhance->setCursor(Qt::PointingHandCursor);
            btnEnhance->setMinimumHeight(30);
            connect(btnEnhance, &QPushButton::clicked, this, &ImageStudioWidget::applyAutoEnhance);
            cardLay->addWidget(btnEnhance);
        }

        // Light & Color Adjustments
        {
            auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Light & Color"));
            cardLay->addWidget(makeSliderRow(card, tr("Brightness"), -100, 100, 0, &m_sliderBrightness));
            cardLay->addWidget(makeSliderRow(card, tr("Contrast"), -100, 100, 0, &m_sliderContrast));
            cardLay->addWidget(makeSliderRow(card, tr("Saturation"), -100, 100, 0, &m_sliderSaturation));
            cardLay->addWidget(makeSliderRow(card, tr("Temperature"), -100, 100, 0, &m_sliderTemperature));
            cardLay->addWidget(makeSliderRow(card, tr("Hue"), -180, 180, 0, &m_sliderHue, QStringLiteral("°")));

            auto *btnRow = new QHBoxLayout();
            btnRow->setSpacing(6);
            auto *btnReset = new QPushButton(tr("Reset"), card);
            btnReset->setObjectName(QStringLiteral("ImageStudioSecBtn"));
            btnReset->setCursor(Qt::PointingHandCursor);
            btnReset->setMinimumHeight(28);
            connect(btnReset, &QPushButton::clicked, this, &ImageStudioWidget::resetColorSliders);

            auto *btnApply = new QPushButton(tr("Apply"), card);
            btnApply->setObjectName(QStringLiteral("ImageStudioPrimaryBtn"));
            btnApply->setCursor(Qt::PointingHandCursor);
            btnApply->setMinimumHeight(28);
            connect(btnApply, &QPushButton::clicked, this, &ImageStudioWidget::applyColorAdjustments);

            btnRow->addWidget(btnReset);
            btnRow->addWidget(btnApply, 1);
            cardLay->addLayout(btnRow);
        }

        pageLay->addStretch(1);
        m_toolStack->addWidget(page);
    }

    // --- Page 2: Color Presets ---
    {
        auto [page, pageLay] = makePage();
        auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Color Presets"));
        m_comboPresets = new QComboBox(card);
        m_comboPresets->setView(new QListView(m_comboPresets));
        const QList<ImageProcessor::FilterPreset> presets = {
            ImageProcessor::FilterPreset::TealAndOrange,
            ImageProcessor::FilterPreset::VintageSepia,
            ImageProcessor::FilterPreset::RetroFilm,
            ImageProcessor::FilterPreset::FilmNoir,
            ImageProcessor::FilterPreset::RedFilterBW,
            ImageProcessor::FilterPreset::OrangeFilterBW,
            ImageProcessor::FilterPreset::GoldenHour,
            ImageProcessor::FilterPreset::NordicCool,
            ImageProcessor::FilterPreset::CrossProcess,
            ImageProcessor::FilterPreset::Cyberpunk,
            ImageProcessor::FilterPreset::DocumentEnhance
        };
        for (auto p : presets) {
            m_comboPresets->addItem(ImageProcessor::presetDisplayName(p), static_cast<int>(p));
        }
        m_comboPresets->setMinimumHeight(30);
        cardLay->addWidget(m_comboPresets);

        cardLay->addWidget(makeSliderRow(card, tr("Intensity"), 10, 100, 100,
                                         &m_sliderPresetStrength, QStringLiteral("%")));

        auto *btnPreset = new QPushButton(tr("Apply Preset"), card);
        btnPreset->setObjectName(QStringLiteral("ImageStudioPrimaryBtn"));
        btnPreset->setCursor(Qt::PointingHandCursor);
        btnPreset->setMinimumHeight(30);
        connect(btnPreset, &QPushButton::clicked, this, &ImageStudioWidget::applySelectedPreset);
        cardLay->addWidget(btnPreset);

        pageLay->addStretch(1);
        m_toolStack->addWidget(page);
    }

    // --- Page 3: Details & Effects ---
    {
        auto [page, pageLay] = makePage();
        auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Details & Effects"));
        cardLay->addWidget(makeSliderRow(card, tr("Sharpen"), 0, 100, 0, &m_sliderSharpen));
        cardLay->addWidget(makeSliderRow(card, tr("Blur"), 0, 20, 0, &m_sliderBlur));
        cardLay->addWidget(makeSliderRow(card, tr("Vignette"), 0, 100, 0, &m_sliderVignette));

        auto *btnRow = new QHBoxLayout();
        btnRow->setSpacing(6);
        auto *btnInvert = new QPushButton(tr("Invert"), card);
        btnInvert->setObjectName(QStringLiteral("ImageStudioSecBtn"));
        btnInvert->setCursor(Qt::PointingHandCursor);
        btnInvert->setMinimumHeight(28);
        connect(btnInvert, &QPushButton::clicked, this, [this]() {
            if (m_sourceImage.isNull() || !m_onApplyImage) return;
            ScopedWaitCursor waitCursor;
            QImage out = ImageProcessor::applyInvert(m_sourceImage);
            if (!out.isNull()) {
                m_sourceImage = out;
                m_onApplyImage(out);
            }
        });

        auto *btnFx = new QPushButton(tr("Apply Effects"), card);
        btnFx->setObjectName(QStringLiteral("ImageStudioPrimaryBtn"));
        btnFx->setCursor(Qt::PointingHandCursor);
        btnFx->setMinimumHeight(28);
        connect(btnFx, &QPushButton::clicked, this, &ImageStudioWidget::applyEffects);

        btnRow->addWidget(btnInvert);
        btnRow->addWidget(btnFx, 1);
        cardLay->addLayout(btnRow);

        pageLay->addStretch(1);
        m_toolStack->addWidget(page);
    }

    // --- Page 4: EXIF & XMP Metadata (100% Lossless) ---
    {
        auto [page, pageLay] = makePage();
        pageLay->setContentsMargins(10, 10, 10, 12);
        pageLay->setSpacing(8);

        // Card 1: Location & GPS (Offline GeoLocator integrated in City field + Google Lens)
        {
            auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Location & GPS"));
            cardLay->setContentsMargins(10, 8, 10, 10);
            cardLay->setSpacing(6);

            auto *lblCityRow = new QLabel(tr("City & Country"), card);
            lblCityRow->setObjectName(QStringLiteral("ImageStudioValLabel"));
            cardLay->addWidget(lblCityRow);

            auto *cityRow = new QHBoxLayout();
            cityRow->setSpacing(6);

            m_editMetaCity = new QLineEdit(card);
            m_editMetaCity->setPlaceholderText(tr("City (e.g. Roma)"));
            m_editMetaCity->setToolTip(tr("Type at least 2 letters to search cities offline"));
            m_editMetaCity->setClearButtonEnabled(true);
            m_editMetaCity->setMinimumHeight(26);
            m_editMetaCity->installEventFilter(this);
            // Use textEdited so programmatic setText() never re-opens the suggestion list
            connect(m_editMetaCity, &QLineEdit::textEdited, this, &ImageStudioWidget::onCitySearchTextChanged);

            m_editMetaCountry = new QLineEdit(card);
            m_editMetaCountry->setPlaceholderText(tr("IT"));
            m_editMetaCountry->setFixedWidth(56);
            m_editMetaCountry->setMinimumHeight(26);
            m_editMetaCountry->setToolTip(tr("Country code or name (e.g. IT, Italy)"));

            cityRow->addWidget(m_editMetaCity, 1);
            cityRow->addWidget(m_editMetaCountry);
            cardLay->addLayout(cityRow);

            // Floating child overlay list inside ImageStudioWidget (not in any QLayout):
            // never shifts layout, never steals focus, and positions reliably on both Wayland and X11
            m_listCityResults = new QListWidget(this);
            m_listCityResults->setObjectName(QStringLiteral("ImageStudioCityList"));
            m_listCityResults->setFocusPolicy(Qt::NoFocus);
            m_listCityResults->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            m_listCityResults->setVisible(false);
            connect(m_listCityResults, &QListWidget::itemClicked, this, &ImageStudioWidget::applySelectedCityItem);
            if (m_scrollArea && m_scrollArea->verticalScrollBar()) {
                connect(m_scrollArea->verticalScrollBar(), &QScrollBar::valueChanged, this, [this]() {
                    hideCityPopup();
                });
            }

            auto addLabeledInput = [&](const QString &label, QLineEdit *&field, const QString &placeholder) {
                auto *lbl = new QLabel(label, card);
                lbl->setObjectName(QStringLiteral("ImageStudioValLabel"));
                cardLay->addWidget(lbl);
                field = new QLineEdit(card);
                field->setPlaceholderText(placeholder);
                field->setMinimumHeight(26);
                cardLay->addWidget(field);
            };

            addLabeledInput(tr("Place / Landmark"), m_editMetaLocation, tr("e.g. Piazza Garibaldi"));
            addLabeledInput(tr("GPS Coordinates (lat, lon)"), m_editMetaGps, tr("e.g. 41.891930, 12.511330"));

            m_btnGeminiLocate = new QPushButton(tr("Identify Place with Gemini AI"), card);
            m_btnGeminiLocate->setObjectName(QStringLiteral("ImageStudioPrimaryBtn"));
            m_btnGeminiLocate->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Sparkles, QColor("#ffffff"), 14));
            m_btnGeminiLocate->setIconSize(QSize(14, 14));
            m_btnGeminiLocate->setCursor(Qt::PointingHandCursor);
            m_btnGeminiLocate->setMinimumHeight(28);
            m_btnGeminiLocate->setToolTip(
                tr("Automatically recognizes city, country, landmark, and GPS coordinates via Google Gemini AI (requires your free personal API key). Right-click to change saved API key."));
            m_btnGeminiLocate->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(m_btnGeminiLocate, &QPushButton::clicked, this, &ImageStudioWidget::identifyLocationWithGemini);
            connect(m_btnGeminiLocate, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
                if (!m_btnGeminiLocate) return;
                QMenu menu(this);
                QAction *actKey = menu.addAction(tr("Configure Gemini API Key..."));
                connect(actKey, &QAction::triggered, this, [this]() {
                    if (GeminiApiKeyDialog::promptApiKey(this->window())) {
                        if (m_onMetadataStatus) {
                            m_onMetadataStatus(tr("Gemini API key saved"));
                        }
                    }
                });
                menu.exec(m_btnGeminiLocate->mapToGlobal(pos));
            });
            cardLay->addWidget(m_btnGeminiLocate);

            m_lblGeminiStatus = new QLabel(card);
            m_lblGeminiStatus->setObjectName(QStringLiteral("ImageStudioValLabel"));
            m_lblGeminiStatus->setWordWrap(true);
            m_lblGeminiStatus->hide();
            cardLay->addWidget(m_lblGeminiStatus);

            m_btnGoogleLens = new QPushButton(tr("Search Place with Google Lens"), card);
            m_btnGoogleLens->setObjectName(QStringLiteral("ImageStudioSecBtn"));
            m_btnGoogleLens->setCursor(Qt::PointingHandCursor);
            m_btnGoogleLens->setMinimumHeight(28);
            m_btnGoogleLens->setToolTip(tr("Copies a fast preview to clipboard and opens Google Lens — press Ctrl+V there to identify the place"));
            connect(m_btnGoogleLens, &QPushButton::clicked, this, &ImageStudioWidget::searchLocationWithGoogleLens);
            cardLay->addWidget(m_btnGoogleLens);

            m_btnDownloadCityDb = new QPushButton(tr("Download Offline Cities DB (~3 MB)"), card);
            m_btnDownloadCityDb->setObjectName(QStringLiteral("ImageStudioSecBtn"));
            m_btnDownloadCityDb->setCursor(Qt::PointingHandCursor);
            m_btnDownloadCityDb->setMinimumHeight(26);
            m_btnDownloadCityDb->setVisible(!GeoLocator::instance().isDatabaseAvailable());
            connect(m_btnDownloadCityDb, &QPushButton::clicked, this, [this]() {
                if (!m_btnDownloadCityDb) return;
                m_btnDownloadCityDb->setEnabled(false);
                m_btnDownloadCityDb->setText(tr("Downloading... 0%"));
                GeoLocator::instance().downloadOrUpdateDatabaseAsync(
                    this,
                    [this](int pct, const QString &) {
                        if (m_btnDownloadCityDb) {
                            m_btnDownloadCityDb->setText(tr("Downloading... %1%").arg(pct));
                        }
                    },
                    [this](bool ok, const QString &msg) {
                        if (m_btnDownloadCityDb) {
                            m_btnDownloadCityDb->setEnabled(true);
                            m_btnDownloadCityDb->setText(tr("Download Offline Cities DB (~3 MB)"));
                            m_btnDownloadCityDb->setVisible(!ok || !GeoLocator::instance().isDatabaseAvailable());
                        }
                        if (ok) {
                            refreshMetadataFields();
                            if (m_onMetadataStatus) {
                                m_onMetadataStatus(tr("Offline cities database ready"));
                            }
                        } else {
                            QMessageBox::warning(this, tr("Download Error"), msg);
                        }
                    });
            });
            cardLay->addWidget(m_btnDownloadCityDb);
        }

        // Card 2: Capture Date & Time
        {
            auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Date & Time (EXIF)"));
            cardLay->setContentsMargins(10, 8, 10, 10);
            cardLay->setSpacing(6);

            m_editMetaDate = new QDateTimeEdit(QDateTime::currentDateTime(), card);
            m_editMetaDate->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            m_editMetaDate->setCalendarPopup(true);
            m_editMetaDate->setMinimumHeight(28);
            cardLay->addWidget(m_editMetaDate);

            auto *btnOldest = new QPushButton(tr("Use Oldest File Date"), card);
            btnOldest->setObjectName(QStringLiteral("ImageStudioSecBtn"));
            btnOldest->setCursor(Qt::PointingHandCursor);
            btnOldest->setMinimumHeight(26);
            connect(btnOldest, &QPushButton::clicked, this, [this]() {
                const QDateTime dt = ExifParser::oldestFileTimestamp(m_sourceFilePath);
                if (dt.isValid() && m_editMetaDate) {
                    m_editMetaDate->setDateTime(dt);
                }
            });
            cardLay->addWidget(btnOldest);
        }

        // Card 3: Details & Lossless Actions
        {
            auto [card, cardLay] = makeSectionCard(page, pageLay, tr("Details & Privacy"));
            cardLay->setContentsMargins(10, 8, 10, 10);
            cardLay->setSpacing(6);

            m_editMetaAuthor = new QLineEdit(card);
            m_editMetaAuthor->setPlaceholderText(tr("Author / photographer"));
            m_editMetaAuthor->setMinimumHeight(26);
            cardLay->addWidget(m_editMetaAuthor);

            m_editMetaDescription = new QLineEdit(card);
            m_editMetaDescription->setPlaceholderText(tr("Description / notes"));
            m_editMetaDescription->setMinimumHeight(26);
            cardLay->addWidget(m_editMetaDescription);

            m_lblMetaNotice = new QLabel(tr("Lossless EXIF/XMP editing is supported for JPEG and WebP photos."), card);
            m_lblMetaNotice->setObjectName(QStringLiteral("ImageStudioValLabel"));
            m_lblMetaNotice->setWordWrap(true);
            m_lblMetaNotice->setVisible(false);
            cardLay->addWidget(m_lblMetaNotice);

            m_btnMetaSave = new QPushButton(tr("Save Metadata (Lossless)"), card);
            m_btnMetaSave->setObjectName(QStringLiteral("ImageStudioPrimaryBtn"));
            m_btnMetaSave->setCursor(Qt::PointingHandCursor);
            m_btnMetaSave->setMinimumHeight(28);
            connect(m_btnMetaSave, &QPushButton::clicked, this, &ImageStudioWidget::saveMetadataLossless);
            cardLay->addWidget(m_btnMetaSave);

            m_btnMetaStrip = new QPushButton(tr("Strip All Metadata (Privacy)"), card);
            m_btnMetaStrip->setObjectName(QStringLiteral("ImageStudioSecBtn"));
            m_btnMetaStrip->setCursor(Qt::PointingHandCursor);
            m_btnMetaStrip->setMinimumHeight(26);
            connect(m_btnMetaStrip, &QPushButton::clicked, this, &ImageStudioWidget::stripMetadataLossless);
            cardLay->addWidget(m_btnMetaStrip);
        }

        pageLay->addStretch(1);
        m_toolStack->addWidget(page);
    }

    m_scrollArea->setWidget(m_toolStack);
    outerLay->addWidget(m_scrollArea);
}

void ImageStudioWidget::resetColorSliders()
{
    // Reset only the Light & Color card sliders without disturbing pending effects
    if (m_sliderBrightness) m_sliderBrightness->setValue(0);
    if (m_sliderContrast) m_sliderContrast->setValue(0);
    if (m_sliderSaturation) m_sliderSaturation->setValue(0);
    if (m_sliderTemperature) m_sliderTemperature->setValue(0);
    if (m_sliderHue) m_sliderHue->setValue(0);
}

void ImageStudioWidget::resetEffectSliders()
{
    // Reset only the Details & Effects card sliders without disturbing pending color tweaks
    if (m_sliderSharpen) m_sliderSharpen->setValue(0);
    if (m_sliderBlur) m_sliderBlur->setValue(0);
    if (m_sliderVignette) m_sliderVignette->setValue(0);
}

void ImageStudioWidget::resetAllSliders()
{
    resetColorSliders();
    resetEffectSliders();
    if (m_sliderPresetStrength) m_sliderPresetStrength->setValue(100);
}

void ImageStudioWidget::applyColorAdjustments()
{
    if (m_sourceImage.isNull() || !m_onApplyImage) return;
    const int br = m_sliderBrightness ? m_sliderBrightness->value() : 0;
    const int ct = m_sliderContrast ? m_sliderContrast->value() : 0;
    const int sat = m_sliderSaturation ? m_sliderSaturation->value() : 0;
    const int temp = m_sliderTemperature ? m_sliderTemperature->value() : 0;
    const int hue = m_sliderHue ? m_sliderHue->value() : 0;
    if (br == 0 && ct == 0 && sat == 0 && temp == 0 && hue == 0) return;

    ScopedWaitCursor waitCursor;
    QImage out = ImageProcessor::adjust(m_sourceImage, br, ct, sat, hue, temp);
    if (!out.isNull()) {
        m_sourceImage = out;
        resetColorSliders();
        m_onApplyImage(out);
    }
}

void ImageStudioWidget::applyAutoEnhance()
{
    if (m_sourceImage.isNull() || !m_onApplyImage) return;
    ImageProcessor::AutoEnhanceOptions opts;
    if (m_comboEnhanceProfile) {
        opts.profile = static_cast<ImageProcessor::AutoEnhanceOptions::Profile>(
            m_comboEnhanceProfile->currentData().toInt());
    }
    ScopedWaitCursor waitCursor;
    QImage out = ImageProcessor::autoEnhance(m_sourceImage, opts);
    if (!out.isNull()) {
        m_sourceImage = out;
        m_onApplyImage(out);
    }
}

void ImageStudioWidget::applySelectedPreset()
{
    if (m_sourceImage.isNull() || !m_onApplyImage || !m_comboPresets) return;
    const auto preset = static_cast<ImageProcessor::FilterPreset>(m_comboPresets->currentData().toInt());
    ScopedWaitCursor waitCursor;
    QImage styled = ImageProcessor::applyPreset(m_sourceImage, preset);
    if (styled.isNull()) return;

    // Blend with the base image only when the user requested partial strength (< 100%)
    const int strengthPct = m_sliderPresetStrength ? m_sliderPresetStrength->value() : 100;
    QImage out = (strengthPct < 100)
                     ? ImageProcessor::blend(m_sourceImage, styled, strengthPct / 100.0)
                     : styled;
    if (!out.isNull()) {
        m_sourceImage = out;
        m_onApplyImage(out);
    }
}

void ImageStudioWidget::applyEffects()
{
    if (m_sourceImage.isNull() || !m_onApplyImage) return;
    const int sharp = m_sliderSharpen ? m_sliderSharpen->value() : 0;
    const int blur = m_sliderBlur ? m_sliderBlur->value() : 0;
    const int vig = m_sliderVignette ? m_sliderVignette->value() : 0;
    if (sharp == 0 && blur == 0 && vig == 0) return;

    // Apply effects sequentially (sharpen -> blur -> vignette) on a single working copy
    ScopedWaitCursor waitCursor;
    QImage out = m_sourceImage;
    if (sharp > 0) out = ImageProcessor::applySharpen(out, sharp);
    if (blur > 0) out = ImageProcessor::applyBlur(out, blur);
    if (vig > 0) out = ImageProcessor::applyVignette(out, vig, 45);
    if (!out.isNull()) {
        m_sourceImage = out;
        resetEffectSliders();
        m_onApplyImage(out);
    }
}

void ImageStudioWidget::refreshMetadataFields()
{
    if (!m_editMetaDate) return;

    const bool supported = !m_sourceFilePath.isEmpty() && ExifParser::isPhotoExifFormat(m_sourceFilePath);
    if (m_lblMetaNotice) m_lblMetaNotice->setVisible(!supported);
    if (m_btnMetaSave) m_btnMetaSave->setEnabled(supported);
    if (m_btnMetaStrip) m_btnMetaStrip->setEnabled(supported);
    if (m_listCityResults) {
        m_listCityResults->clear();
        m_listCityResults->setVisible(false);
    }
    if (m_lblGeminiStatus) {
        m_lblGeminiStatus->clear();
        m_lblGeminiStatus->hide();
    }
    const bool dbAvailable = GeoLocator::instance().isDatabaseAvailable();
    if (m_btnDownloadCityDb) {
        m_btnDownloadCityDb->setVisible(!dbAvailable);
    }
    if (m_editMetaCity) {
        m_editMetaCity->setPlaceholderText(tr("City (e.g. Roma)"));
        if (!dbAvailable) {
            m_editMetaCity->setToolTip(tr("Offline city DB not installed — click Download below"));
        } else {
            m_editMetaCity->setToolTip(tr("Type at least 2 letters to search cities offline"));
        }
    }

    if (m_sourceFilePath.isEmpty()) return;

    const ExifData exif = ExifParser::parseFile(m_sourceFilePath);

    QDateTime dt;
    if (!exif.dateTimeOriginal.isEmpty()) {
        dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
        if (!dt.isValid()) {
            dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        }
    }
    if (!dt.isValid()) {
        dt = ExifParser::oldestFileTimestamp(m_sourceFilePath);
    }
    if (!dt.isValid()) {
        dt = QDateTime::currentDateTime();
    }
    m_editMetaDate->setDateTime(dt);

    QString city = exif.city;
    QString country = exif.country;
    if (city.isEmpty() && exif.gps.hasGps) {
        const QString resolved = GeoLocator::instance().resolveLocation(exif.gps.latitude, exif.gps.longitude);
        if (!resolved.isEmpty()) {
            // Split "Trieste (IT)" into City="Trieste" and Country="IT" so City never gets polluted with "(XX)"
            static const QRegularExpression kSuffixRe(QStringLiteral("^(.+?)\\s*\\(([A-Za-z]{2})\\)$"));
            const QRegularExpressionMatch m = kSuffixRe.match(resolved.trimmed());
            if (m.hasMatch()) {
                city = m.captured(1).trimmed();
                if (country.isEmpty()) {
                    country = m.captured(2).toUpper();
                }
            } else {
                city = resolved.trimmed();
            }
        }
    }
    if (m_editMetaCity) m_editMetaCity->setText(city);
    if (m_editMetaCountry) m_editMetaCountry->setText(country);
    if (m_editMetaLocation) m_editMetaLocation->setText(exif.location);
    if (m_editMetaAuthor) m_editMetaAuthor->setText(exif.author);
    if (m_editMetaDescription) m_editMetaDescription->setText(exif.description);

    if (m_editMetaGps) {
        if (exif.gps.hasGps) {
            m_editMetaGps->setText(QStringLiteral("%1, %2")
                                       .arg(QString::number(exif.gps.latitude, 'f', 6),
                                            QString::number(exif.gps.longitude, 'f', 6)));
        } else {
            m_editMetaGps->clear();
        }
    }
}

void ImageStudioWidget::applySelectedCityItem(QListWidgetItem *item)
{
    if (!item) return;
    const QString city = item->data(Qt::UserRole).toString();
    const QString country = item->data(Qt::UserRole + 1).toString();
    const double lat = item->data(Qt::UserRole + 2).toDouble();
    const double lon = item->data(Qt::UserRole + 3).toDouble();
    if (m_editMetaCity) m_editMetaCity->setText(city);
    if (m_editMetaCountry) m_editMetaCountry->setText(country);
    if (m_editMetaGps) {
        m_editMetaGps->setText(QStringLiteral("%1, %2")
                                   .arg(QString::number(lat, 'f', 6),
                                        QString::number(lon, 'f', 6)));
    }
    hideCityPopup();
}

void ImageStudioWidget::hideCityPopup()
{
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    if (m_listCityResults && m_listCityResults->isVisible()) {
        m_listCityResults->hide();
    }
}

void ImageStudioWidget::hideEvent(QHideEvent *event)
{
    hideCityPopup();
    IImageStudioWidget::hideEvent(event);
}

void ImageStudioWidget::onCitySearchTextChanged(const QString &text)
{
    if (!m_listCityResults) return;
    m_listCityResults->clear();

    const QString q = text.trimmed();
    if (q.size() < 2) {
        hideCityPopup();
        return;
    }

    const QString prefCountry = m_editMetaCountry ? m_editMetaCountry->text().trimmed() : QString();
    const QVector<GeoLocator::CityMatch> matches = GeoLocator::instance().searchCities(q, 10, prefCountry);
    if (matches.isEmpty()) {
        hideCityPopup();
        return;
    }

    for (const auto &m : matches) {
        auto *item = new QListWidgetItem(
            QStringLiteral("%1  (%2, %3)")
                .arg(m.displayName(),
                     QString::number(m.latitude, 'f', 3),
                     QString::number(m.longitude, 'f', 3)),
            m_listCityResults);
        item->setData(Qt::UserRole, m.name);
        item->setData(Qt::UserRole + 1, m.countryCode);
        item->setData(Qt::UserRole + 2, m.latitude);
        item->setData(Qt::UserRole + 3, m.longitude);
    }
    m_listCityResults->setCurrentRow(0);

    if (m_editMetaCity) {
        const int popupWidth = m_editMetaCity->width() + (m_editMetaCountry ? (m_editMetaCountry->width() + 6) : 0);
        const int rowH = qMax(22, m_listCityResults->sizeHintForRow(0));
        const int popupHeight = qMin(156, static_cast<int>(matches.size()) * rowH + 6);
        const QPoint localPos = m_editMetaCity->mapTo(this, QPoint(0, m_editMetaCity->height() + 2));
        const int clampedX = qBound(4, localPos.x(), qMax(4, width() - popupWidth - 4));
        const int clampedY = qBound(4, localPos.y(), qMax(4, height() - popupHeight - 4));
        m_listCityResults->setGeometry(clampedX, clampedY, popupWidth, popupHeight);
        m_listCityResults->show();
        m_listCityResults->raise();
        if (qApp) {
            qApp->removeEventFilter(this);
            qApp->installEventFilter(this);
        }
    }
}

bool ImageStudioWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (m_listCityResults && m_listCityResults->isVisible()) {
        if (watched == m_editMetaCity && event->type() == QEvent::KeyPress) {
            auto *ke = static_cast<QKeyEvent *>(event);
            const int count = m_listCityResults->count();
            if (ke->key() == Qt::Key_Escape) {
                hideCityPopup();
                return true;
            } else if (ke->key() == Qt::Key_Down && count > 0) {
                const int next = (m_listCityResults->currentRow() + 1) % count;
                m_listCityResults->setCurrentRow(next);
                return true;
            } else if (ke->key() == Qt::Key_Up && count > 0) {
                const int prev = (m_listCityResults->currentRow() - 1 + count) % count;
                m_listCityResults->setCurrentRow(prev);
                return true;
            } else if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) && count > 0) {
                applySelectedCityItem(m_listCityResults->currentItem());
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(event);
            const QPoint gPos = me->globalPosition().toPoint();
            const bool insideList = QRect(m_listCityResults->mapToGlobal(QPoint(0, 0)), m_listCityResults->size()).contains(gPos);
            const bool insideEdit = m_editMetaCity &&
                                    QRect(m_editMetaCity->mapToGlobal(QPoint(0, 0)), m_editMetaCity->size()).contains(gPos);
            if (!insideList && !insideEdit) {
                hideCityPopup();
            }
        } else if (event->type() == QEvent::WindowDeactivate) {
            hideCityPopup();
        }
    }
    return IImageStudioWidget::eventFilter(watched, event);
}

void ImageStudioWidget::identifyLocationWithGemini()
{
    if (m_sourceImage.isNull() && m_sourceFilePath.isEmpty()) {
        return;
    }

    if (!GeminiLocationService::instance().hasApiKey()) {
        if (!GeminiApiKeyDialog::promptApiKey(this->window())) {
            return;
        }
    }

    hideCityPopup();
    if (m_btnGeminiLocate) {
        m_btnGeminiLocate->setEnabled(false);
    }
    if (m_lblGeminiStatus) {
        m_lblGeminiStatus->setText(tr("⏳ Analyzing photo with Gemini AI..."));
        m_lblGeminiStatus->show();
    }
    if (m_onMetadataStatus) {
        m_onMetadataStatus(tr("Analyzing photo with Gemini AI..."));
    }

    const QString requestedPath = m_sourceFilePath;
    auto handleResult = [this, requestedPath](const GeminiLocationService::LocationResult &res) {
        if (m_btnGeminiLocate) {
            m_btnGeminiLocate->setEnabled(true);
        }
        // Ignore stale callback if the user switched to a different image while in flight
        if (!requestedPath.isEmpty() && !m_sourceFilePath.isEmpty() && m_sourceFilePath != requestedPath) {
            return;
        }

        if (!res.ok) {
            if (res.authError) {
                GeminiLocationService::instance().setApiKey(QString());
                FramelessDialog::showMessage(
                    this->window(),
                    tr("Invalid Gemini API Key"),
                    tr("Google Gemini rejected the API key:\n\n%1\n\nPlease enter a valid personal key.")
                        .arg(res.errorMessage),
                    FramelessDialog::MessageSeverity::Warning);
            }
            if (m_lblGeminiStatus) {
                m_lblGeminiStatus->setText(QStringLiteral("⚠ ") + res.errorMessage);
                m_lblGeminiStatus->show();
            }
            if (m_onMetadataStatus) {
                m_onMetadataStatus(res.errorMessage);
            }
            return;
        }

        if (m_editMetaCity && !res.city.isEmpty()) {
            m_editMetaCity->setText(res.city);
        }
        if (m_editMetaCountry && !res.countryCode.isEmpty()) {
            m_editMetaCountry->setText(res.countryCode);
        }
        if (m_editMetaLocation && !res.landmark.isEmpty()) {
            m_editMetaLocation->setText(res.landmark);
        }
        if (m_editMetaGps && res.hasGps) {
            m_editMetaGps->setText(QStringLiteral("%1, %2")
                                       .arg(QString::number(res.latitude, 'f', 6),
                                            QString::number(res.longitude, 'f', 6)));
        }

        const QString summary = (!res.displayCity().isEmpty() && !res.landmark.isEmpty())
            ? QStringLiteral("%1 — %2").arg(res.displayCity(), res.landmark)
            : (!res.displayCity().isEmpty() ? res.displayCity() : res.landmark);

        if (m_lblGeminiStatus) {
            m_lblGeminiStatus->setText(tr("✓ Identified: %1").arg(summary));
            m_lblGeminiStatus->show();
        }
        if (m_onMetadataStatus) {
            m_onMetadataStatus(tr("Gemini AI identified: %1").arg(summary));
        }
    };

    if (!m_sourceImage.isNull()) {
        GeminiLocationService::instance().identifyLocationFromImageAsync(this, m_sourceImage, std::move(handleResult));
    } else {
        GeminiLocationService::instance().identifyLocationFromFileAsync(this, m_sourceFilePath, std::move(handleResult));
    }
}

void ImageStudioWidget::searchLocationWithGoogleLens()
{
    if (!m_sourceImage.isNull()) {
        // Scale down large photos to max 1600 px so clipboard Ctrl+V in the browser is instant
        QImage preview = m_sourceImage;
        if (preview.width() > 1600 || preview.height() > 1600) {
            preview = preview.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        if (QClipboard *cb = QGuiApplication::clipboard()) {
            cb->setImage(preview);
        }
    }
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.google.com/?olud")));
    if (m_onMetadataStatus) {
        m_onMetadataStatus(tr("Image copied! Press Ctrl+V in Google Lens to identify the place."));
    }
}

void ImageStudioWidget::saveMetadataLossless()
{
    if (m_sourceFilePath.isEmpty() || !ExifParser::isPhotoExifFormat(m_sourceFilePath)) {
        return;
    }

    PhotoMetadataUpdate meta;
    if (m_editMetaDate) meta.dateTimeOriginal = m_editMetaDate->dateTime();
    if (m_editMetaCity) meta.city = m_editMetaCity->text().trimmed();
    if (m_editMetaCountry) meta.country = m_editMetaCountry->text().trimmed();
    if (m_editMetaLocation) meta.location = m_editMetaLocation->text().trimmed();
    if (m_editMetaAuthor) meta.author = m_editMetaAuthor->text().trimmed();
    if (m_editMetaDescription) meta.description = m_editMetaDescription->text().trimmed();

    if (m_editMetaGps) {
        const QString gpsText = m_editMetaGps->text().trimmed();
        if (!gpsText.isEmpty()) {
            // Flexible parser: accepts "41.8919, 12.5113", "41.8919 12.5113", "41.8919; 12.5113",
            // and compass-annotated coordinates like "41.8919° N, 12.5113° E"
            static const QRegularExpression kCoordRe(
                QStringLiteral("^\\s*([+-]?\\d+(?:[\\.,]\\d+)?)\\s*°?\\s*([NnSs])?\\s*[,;\\s]+\\s*([+-]?\\d+(?:[\\.,]\\d+)?)\\s*°?\\s*([EeWw])?\\s*$"));
            const QRegularExpressionMatch m = kCoordRe.match(gpsText);
            if (m.hasMatch()) {
                bool okLat = false, okLon = false;
                double lat = m.captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&okLat);
                double lon = m.captured(3).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&okLon);
                const QString latRef = m.captured(2).toUpper();
                const QString lonRef = m.captured(4).toUpper();
                if (latRef == QLatin1String("S")) lat = -std::abs(lat);
                else if (latRef == QLatin1String("N")) lat = std::abs(lat);
                if (lonRef == QLatin1String("W")) lon = -std::abs(lon);
                else if (lonRef == QLatin1String("E")) lon = std::abs(lon);

                if (okLat && okLon && lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0) {
                    meta.hasGps = true;
                    meta.latitude = lat;
                    meta.longitude = lon;
                }
            }
            if (!meta.hasGps) {
                QMessageBox::warning(this, tr("Invalid GPS Coordinates"),
                                     tr("Please enter GPS coordinates as \"latitude, longitude\" (e.g. 41.891930, 12.511330)."));
                return;
            }
        }
    }

    ScopedWaitCursor waitCursor;
    if (ExifParser::writeMetadataLossless(m_sourceFilePath, meta)) {
        if (meta.hasGps && !meta.city.isEmpty()) {
            const QString label = meta.country.isEmpty()
                ? meta.city
                : QStringLiteral("%1 (%2)").arg(meta.city, meta.country);
            GeoLocator::instance().setCachedLocation(meta.latitude, meta.longitude, label);
        }
        refreshMetadataFields();
        if (m_onMetadataStatus) {
            m_onMetadataStatus(tr("EXIF & XMP metadata saved losslessly"));
        }
    } else {
        QMessageBox::warning(this, tr("Metadata Error"),
                             tr("Failed to write metadata to this file. Check write permissions."));
    }
}

void ImageStudioWidget::stripMetadataLossless()
{
    if (m_sourceFilePath.isEmpty() || !ExifParser::isPhotoExifFormat(m_sourceFilePath)) {
        return;
    }

    const auto reply = QMessageBox::question(
        this,
        tr("Strip All Metadata"),
        tr("Remove all EXIF, XMP, GPS, and camera metadata from this photo?\n\n"
           "Image pixels and color profile will not be modified."),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) {
        return;
    }

    ScopedWaitCursor waitCursor;
    if (ExifParser::stripMetadataLossless(m_sourceFilePath)) {
        refreshMetadataFields();
        if (m_onMetadataStatus) {
            m_onMetadataStatus(tr("All EXIF/XMP/GPS metadata removed losslessly"));
        }
    } else {
        QMessageBox::warning(this, tr("Metadata Error"),
                             tr("Failed to strip metadata from this file. Check write permissions."));
    }
}

void ImageStudioWidget::updateTheme()
{
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isLight = !ThemeManager::isDark(preset);
    const bool isZinc = (preset == ThemePreset::ZincGray);

    const QString bg = isLight ? QStringLiteral("#eef1f5")
                               : (isZinc ? QStringLiteral("#494a4f") : QStringLiteral("#181a1f"));
    const QString cardBg = isLight ? QStringLiteral("#ffffff")
                                   : (isZinc ? QStringLiteral("#3c3d42") : QStringLiteral("#1e232e"));
    const QString border = isLight ? QStringLiteral("rgba(15, 23, 42, 0.12)")
                                   : (isZinc ? QStringLiteral("rgba(255, 255, 255, 0.18)") : QStringLiteral("rgba(255, 255, 255, 0.09)"));
    const QString text = isLight ? QStringLiteral("#0f172a") : QStringLiteral("#f1f5f9");
    const QString subText = isLight ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8");
    const QString inputBg = isLight ? QStringLiteral("#f1f5f9")
                                    : (isZinc ? QStringLiteral("#333438") : QStringLiteral("#141820"));
    const QString secBtnBg = isLight ? QStringLiteral("#e2e8f0")
                                     : (isZinc ? QStringLiteral("#56575e") : QStringLiteral("#283040"));
    const QString secBtnHover = isLight ? QStringLiteral("#cbd5e1")
                                        : (isZinc ? QStringLiteral("#63646c") : QStringLiteral("#334155"));

    const QString css = QStringLiteral(
        "QWidget#ImageStudioWidget, QScrollArea#ImageStudioScroll, QWidget#ImageStudioCanvas {"
        "   background-color: %1; color: %2; border: none;"
        "}"
        "QWidget#ImageStudioWidget { border-left: 1px solid %4; }"
        "QFrame#ImageStudioCard {"
        "   background-color: %3; border: 1px solid %4; border-radius: 12px;"
        "}"
        "QLabel { color: %2; background: transparent; border: none; font-size: 11.5px; }"
        "QLabel#ImageStudioSectionTitle { font-weight: 700; font-size: 12px; color: #38bdf8; }"
        "QLabel#ImageStudioValLabel { color: %5; font-size: 11px; }"
        "QComboBox, QLineEdit, QDateTimeEdit {"
        "   background-color: %6; color: %2; border: 1px solid %4; border-radius: 8px; padding: 3px 8px; font-size: 11.5px;"
        "}"
        "QListWidget#ImageStudioCityList {"
        "   background-color: %6; color: %2; border: 1px solid %4; border-radius: 8px; font-size: 11px; outline: none;"
        "}"
        "QListWidget#ImageStudioCityList::item { padding: 4px 6px; }"
        "QListWidget#ImageStudioCityList::item:selected, QListWidget#ImageStudioCityList::item:hover {"
        "   background-color: #0284c7; color: #ffffff;"
        "}"
        "QComboBox::drop-down, QDateTimeEdit::drop-down { border: none; width: 22px; }"
        "QComboBox QAbstractItemView {"
        "   background-color: %3; color: %2; border: 1px solid %4; selection-background-color: #0284c7; selection-color: #ffffff; outline: none;"
        "}"
        "QPushButton#ImageStudioPrimaryBtn {"
        "   background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #38bdf8, stop:1 #2563eb);"
        "   color: #ffffff; border: none; border-radius: 8px; padding: 0px 10px; font-weight: 600; font-size: 11.5px;"
        "}"
        "QPushButton#ImageStudioPrimaryBtn:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #7dd3fc, stop:1 #3b82f6); }"
        "QPushButton#ImageStudioPrimaryBtn:disabled {"
        "   background: %7; color: %5; border: 1px solid %4;"
        "}"
        "QPushButton#ImageStudioSecBtn {"
        "   background-color: %7; color: %2; border: 1px solid %4; border-radius: 8px; padding: 0px 8px; font-weight: 600; font-size: 11px;"
        "}"
        "QPushButton#ImageStudioSecBtn:hover { background-color: %8; }"
        "QMenu { background-color: %3; color: %2; border: 1px solid %4; border-radius: 8px; padding: 4px; }"
        "QMenu::item { padding: 5px 12px; border-radius: 5px; font-size: 11.5px; }"
        "QMenu::item:selected { background-color: #0284c7; color: #ffffff; }"
    ).arg(bg, text, cardBg, border, subText, inputBg, secBtnBg, secBtnHover);

    const QString scrollCss = ThemeManager::scrollBarStyleSheet(preset);
    setStyleSheet(css + scrollCss);

    // Apply explicit styling to the top-level Qt::Tool city suggestion popup
    if (m_listCityResults) {
        const QString popupCss = QStringLiteral(
            "QListWidget#ImageStudioCityList {"
            "   background-color: %1; color: %2; border: 1px solid %3; border-radius: 8px; font-size: 11.5px; outline: none; padding: 2px;"
            "}"
            "QListWidget#ImageStudioCityList::item { padding: 4px 8px; border-radius: 5px; }"
            "QListWidget#ImageStudioCityList::item:selected, QListWidget#ImageStudioCityList::item:hover {"
            "   background-color: #0284c7; color: #ffffff;"
            "}"
        ).arg(cardBg, text, border);
        m_listCityResults->setStyleSheet(popupCss + scrollCss);
    }
}
