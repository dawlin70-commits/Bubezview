#include "base_skin.h"
#include "dialogs/frameless_dialog.h"
#include <QAbstractSlider>
#include <QComboBox>
#include <QKeyEvent>
#include <QStatusBar>
#include "image_viewer.h"
#include "text_viewer.h"
#ifdef HAVE_POPPLER_QT6
#include "pdf_base_viewer.h"
#endif
#include "core/interfaces/i_pdf_viewer.h"
#include "core/interfaces/i_archive_viewer.h"
#include "core/interfaces/i_media_viewer.h"
#include "core/interfaces/i_image_studio_plugin.h"
#include "core/interfaces/i_video_studio_plugin.h"
#include "viewers/media/system_media_viewer.h"
#include "engine_prompt_card.h"
#include "build_options_dialog.h"
#include "office_viewer.h"
#include "folder_viewer.h"
#include "gallery_zoom_transition.h"
#include "gpu_transition_overlay.h"
#include "gpu_acceleration_manager.h"
#include "theme_manager.h"
#include "settings_dialog.h"
#include "search_bar_widget.h"
#include "open_with_dialog.h"
#include "app_launcher.h"
#include "preload_cache_manager.h"
#include "exif_parser.h"
#include "update_manager.h"
#include "update_dialog.h"
#include "ocr_manager.h"
#include "ocr_dialog.h"
#include "fallback_notice_dialog.h"
#include "build_config.h"
#include "package_manager_helper.h"
#include "ui/pdf/pdf_image_extract_dialog.h"
#include "ui/pdf/pdf_repair_dialog.h"
#include <QProgressDialog>
#include <QCheckBox>
#include <QFileIconProvider>
#include <QMimeDatabase>
#include <QMimeType>

#include <QVBoxLayout>
#include <QTextStream>
#include <QDir>
#include <QCollator>
#include <algorithm>
#include <numeric>
#include <cmath>
#include <QTemporaryFile>
#include <QApplication>
#include <QToolTip>
#include <QScrollBar>
#include <QAbstractScrollArea>
#include <QClipboard>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QParallelAnimationGroup>
#include <QDateTime>
#include <QDesktopServices>
#include <QUrl>
#include <QFileDialog>
#include <QProcess>
#include <QStandardPaths>
#include <QPainter>
#include <QPrinter>
#include <QPrintDialog>
#include <QEventLoop>

namespace {

QPixmap copyLogicalRect(const QPixmap &source, const QRect &logicalRect)
{
    if (source.isNull() || !logicalRect.isValid() || logicalRect.isEmpty()) {
        return QPixmap();
    }
    const qreal dpr = source.devicePixelRatio();
    const QRect physicalRect(
        qRound(logicalRect.x() * dpr),
        qRound(logicalRect.y() * dpr),
        qRound(logicalRect.width() * dpr),
        qRound(logicalRect.height() * dpr)
    );
    const QRect bounded = physicalRect.intersected(source.rect());
    if (bounded.isEmpty()) {
        return QPixmap();
    }
    QPixmap cropped = source.copy(bounded);
    cropped.setDevicePixelRatio(dpr);
    return cropped;
}

/**
 * @brief Produces a copy of a captured gallery pixmap with the specified card slot
 * masked out using the gallery canvas background color, avoiding a second full-window grab().
 */
QPixmap makeEmptySlotGalleryPixmap(const QPixmap &galleryPix,
                                   const QRect &cardRect,
                                   const QRect &viewportRect,
                                   const QColor &canvasBg)
{
    if (galleryPix.isNull() || !cardRect.isValid() || cardRect.isEmpty()) {
        return galleryPix;
    }
    const QRect fillRect = cardRect.intersected(viewportRect);
    if (fillRect.isEmpty()) {
        return galleryPix;
    }
    QPixmap masked = galleryPix;
    QPainter p(&masked);
    p.fillRect(fillRect, canvasBg);
    return masked;
}

/**
 * @brief Dynamic stacked widget whose minimum size hint only reflects the active viewer,
 * preventing inactive engine cards or unsupported file inspectors from forcing large minimum sizes.
 */
class DynamicStackedWidget : public QStackedWidget {
public:
    using QStackedWidget::QStackedWidget;

    QSize sizeHint() const override {
        if (QWidget *w = currentWidget()) {
            return w->sizeHint();
        }
        return QStackedWidget::sizeHint();
    }

    QSize minimumSizeHint() const override {
        // Keep minimum size modest so inner viewer layouts never force the window to expand
        return QSize(320, 240);
    }
};
} // namespace
#include <QTimer>
#include <QInputDialog>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTableWidget>
#include <QHeaderView>
#include <QPushButton>
#include <QLineEdit>
#include <QLabel>
#include <QContextMenuEvent>
#include <QMenu>
#include <QSettings>
#include <QScreen>
#include <QWindow>
#include "goto_folder_dialog.h"
#include "share_dialog.h"
#include "share_manager.h"
#include "filmstrip_widget.h"
#include "dialogs/unified_export_dialog.h"
#include "image_inspector_dialog.h"
#include "image_resize_dialog.h"
#include <QVariantAnimation>
#include <QPainterPath>
#include <QThread>
#include <atomic>
#include <thread>
#ifdef HAVE_POPPLER_QT6
#include <poppler/qt6/poppler-qt6.h>
#endif

/**
 * @brief Tear-free, single-pass transition overlay widget.
 *
 * Renders file switch transitions (Zoom & Fade, Parallax Slide, Cross Fade)
 * directly via QPainter opacity and transforms within a fixed geometry, avoiding
 * QGraphicsOpacityEffect offscreen FBO reallocations and layout overflow glitches.
 */
class TransitionOverlayWidget : public QWidget {
public:
    explicit TransitionOverlayWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        hide();
    }

    void holdFrozenFrame(const QPixmap &pixmap)
    {
        m_pixmap = pixmap;
        m_newPixmap = QPixmap();
        m_holdingFrozen = true;
        m_isSlidePush = false;
        m_progress = 0.0;
        show();
        raise();
        update();
    }

    void begin(const QPixmap &pixmap, const QColor &bgColor, TransitionEffect effect, bool forward)
    {
        m_pixmap = pixmap;
        m_newPixmap = QPixmap();
        m_bgColor = bgColor;
        m_effect = effect;
        m_forward = forward;
        m_holdingFrozen = false;
        m_isSlidePush = false;
        m_progress = 0.0;
        show();
        raise();
        update();
    }

    void beginSlide(const QPixmap &oldPix, const QPixmap &newPix, const QColor &bgColor, TransitionEffect effect, bool forward)
    {
        m_pixmap = oldPix;
        m_newPixmap = newPix;
        m_bgColor = bgColor;
        m_effect = effect;
        m_forward = forward;
        m_holdingFrozen = false;
        m_isSlidePush = !newPix.isNull();
        m_progress = 0.0;
        show();
        raise();
        update();
    }

    void setProgress(qreal progress)
    {
        m_progress = qBound(0.0, progress, 1.0);
        update();
    }

    void resetOverlay()
    {
        m_pixmap = QPixmap();
        m_newPixmap = QPixmap();
        m_holdingFrozen = false;
        m_isSlidePush = false;
        m_progress = 0.0;
        hide();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (m_pixmap.isNull()) return;

        QPainter p(this);
        const QRect bounds = rect();

        if (m_holdingFrozen) {
            p.drawPixmap(bounds, m_pixmap);
            return;
        }

        if (m_progress >= 1.0) return;

        if (m_isSlidePush && !m_newPixmap.isNull()) {
            const qreal w = static_cast<qreal>(bounds.width());
            const qreal h = static_cast<qreal>(bounds.height());

            if (m_effect == TransitionEffect::ZoomFade) {
                // Card Stack (CPU fallback)
                const qreal underScale = m_forward ? (0.94 + 0.06 * m_progress) : (1.0 - 0.06 * m_progress);
                const qreal underDim = m_forward ? (0.28 * (1.0 - m_progress)) : (0.28 * m_progress);
                const QPixmap &underPix = m_forward ? m_newPixmap : m_pixmap;
                const QPixmap &topPix   = m_forward ? m_pixmap : m_newPixmap;

                QColor darkBg(qRound(m_bgColor.red() * 0.45),
                              qRound(m_bgColor.green() * 0.45),
                              qRound(m_bgColor.blue() * 0.45));
                p.fillRect(bounds, darkBg);

                p.save();
                p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                const qreal uw = w * underScale;
                const qreal uh = h * underScale;
                p.drawPixmap(QRectF((w - uw) * 0.5, (h - uh) * 0.5, uw, uh), underPix, QRectF(underPix.rect()));
                p.fillRect(bounds, QColor(0, 0, 0, qBound(0, qRound(underDim * 255.0), 255)));
                p.restore();

                const qreal topX = m_forward ? (-w * m_progress) : (-w * (1.0 - m_progress));
                const qreal edgeX = topX + w;
                if (edgeX > 0.0 && edgeX < w) {
                    QLinearGradient shGrad(edgeX, 0.0, edgeX + 36.0, 0.0);
                    const int maxA = qRound(107.0 * (1.0 - qBound(0.0, (m_progress - 0.85) / 0.15, 1.0)));
                    shGrad.setColorAt(0.0, QColor(0, 0, 0, maxA));
                    shGrad.setColorAt(1.0, QColor(0, 0, 0, 0));
                    p.fillRect(QRectF(edgeX, 0.0, 36.0, h), shGrad);
                }
                p.drawPixmap(QRectF(topX, 0.0, w, h), topPix, QRectF(topPix.rect()));
                return;
            }

            // Full-width two-texture Slide-Projector push (CPU fallback)
            const qreal gap = 18.0;
            const qreal travel = w + gap;
            const qreal dir = m_forward ? 1.0 : -1.0;

            const qreal oldX = -dir * travel * m_progress;
            const qreal newX =  dir * travel * (1.0 - m_progress);

            QColor gapColor(qRound(m_bgColor.red() * 0.42),
                            qRound(m_bgColor.green() * 0.42),
                            qRound(m_bgColor.blue() * 0.42));
            p.fillRect(bounds, gapColor);
            p.drawPixmap(QRectF(oldX, 0.0, w, h), m_pixmap, QRectF(m_pixmap.rect()));
            p.drawPixmap(QRectF(newX, 0.0, w, h), m_newPixmap, QRectF(m_newPixmap.rect()));
            return;
        }

        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.setOpacity(1.0 - m_progress);

        QTransform tx;
        switch (m_effect) {
        case TransitionEffect::ZoomFade: {
            const qreal deltaScale = (m_forward ? 0.035 : -0.035) * m_progress;
            const qreal scale = 1.0 + deltaScale;
            const QPointF center = QRectF(bounds).center();
            tx.translate(center.x(), center.y());
            tx.scale(scale, scale);
            tx.translate(-center.x(), -center.y());
            break;
        }
        case TransitionEffect::ParallaxSlide: {
            const qreal slideOffset = (m_forward ? -64.0 : 64.0) * m_progress;
            tx.translate(slideOffset, 0.0);
            break;
        }
        case TransitionEffect::CrossFade:
        default:
            break;
        }

        p.fillRect(bounds, m_bgColor);
        p.setTransform(tx);
        p.drawPixmap(bounds, m_pixmap);
    }

private:
    QPixmap m_pixmap;
    QPixmap m_newPixmap;
    QColor m_bgColor = QColor("#22262b");
    TransitionEffect m_effect = TransitionEffect::ZoomFade;
    bool m_forward = true;
    bool m_holdingFrozen = false;
    bool m_isSlidePush = false;
    qreal m_progress = 0.0;
};


BaseSkin::BaseSkin(QWidget *parent)
    : QMainWindow(parent)
    , m_centralContainer(nullptr)
    , m_stackedWidget(nullptr)
    , m_searchBar(nullptr)
    , m_filmstrip(nullptr)
    , m_imageViewer(nullptr)
    , m_textViewer(nullptr)
    , m_pdfViewer(nullptr)
    , m_archiveViewer(nullptr)
    , m_mediaViewer(nullptr)
    , m_officeViewer(nullptr)
    , m_folderViewer(nullptr)
    , m_filmstripWanted(false)
    , m_currentIndex(-1)
    , m_currentCategory(FileCategory::Unknown)
    , m_transitionOverlay(nullptr)
    , m_galleryTransition(nullptr)
    , m_animGroup(nullptr)
    , m_lastSwitchTimeMs(0)
    , m_slideshowTimer(nullptr)
{
    setWindowIcon(QIcon::fromTheme("bubezview", QIcon(":/icons/bubezview.png")));

    m_geometrySaveTimer = new QTimer(this);
    m_geometrySaveTimer->setSingleShot(true);
    connect(m_geometrySaveTimer, &QTimer::timeout, this, &BaseSkin::saveWindowGeometry);

    restoreWindowGeometry();

    QSettings settings("Bubez", "BubezView");
    if (!settings.contains("ui/filmstrip")) {
        QSettings legacySettings("BubezView", "BubezView");
        if (legacySettings.contains("ui/filmstrip")) {
            settings.setValue("ui/filmstrip", legacySettings.value("ui/filmstrip"));
        }
    }
    m_filmstripWanted = settings.value("ui/filmstrip", false).toBool();

    m_centralContainer = new QWidget(this);
    m_centralContainer->setObjectName("centralContainer");
    m_centralContainer->setAutoFillBackground(false);
    QVBoxLayout *centralLayout = new QVBoxLayout(m_centralContainer);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);

    m_stackedWidget = new DynamicStackedWidget(m_centralContainer);
    m_stackedWidget->setAutoFillBackground(true);

    m_imageViewer = new ImageViewer(this);
    m_textViewer = new TextViewer(this);
    connect(m_textViewer, &TextViewer::modificationChanged, this, [this](bool) {
        updateWindowTitle();
        updateStatusBar();
    });
    m_enginePromptCard = new EnginePromptCard(this);
    connect(m_enginePromptCard, &EnginePromptCard::engineActivated, this, [this](const QString &path) {
        openFile(path);
    });
    connect(m_enginePromptCard, &EnginePromptCard::compileRequested, this, [this]() {
        BuildOptionsDialog dlg(this);
        if (dlg.exec() == QDialog::Accepted) {
            PluginManager::instance().discoverPlugins();
            if (!m_currentFilePath.isEmpty()) {
                openFile(m_currentFilePath);
            }
        }
    });

    // Synchronously tear down any live plugin widgets/viewers before dlclose()
    connect(&PluginManager::instance(), &PluginManager::aboutToUnloadPlugin,
            this, &BaseSkin::onPluginAboutToUnload, Qt::DirectConnection);

    // 7. Unsupported File Technical Inspection Card
    m_unsupportedViewer = new QWidget(this);
    QVBoxLayout *unsupLay = new QVBoxLayout(m_unsupportedViewer);
    unsupLay->setAlignment(Qt::AlignCenter);
    unsupLay->setSpacing(14);

    m_unsupportedCardFrame = new QFrame(m_unsupportedViewer);
    m_unsupportedCardFrame->setObjectName("unsupportedCard");
    m_unsupportedCardFrame->setMaximumWidth(540);
    m_unsupportedCardFrame->setMinimumWidth(320);

    QVBoxLayout *cardLay = new QVBoxLayout(m_unsupportedCardFrame);
    cardLay->setSpacing(14);
    cardLay->setAlignment(Qt::AlignCenter);

    m_lblUnsupportedIcon = new QLabel(m_unsupportedCardFrame);
    m_lblUnsupportedIcon->setAlignment(Qt::AlignCenter);
    cardLay->addWidget(m_lblUnsupportedIcon);

    m_lblUnsupportedName = new QLabel(m_unsupportedCardFrame);
    m_lblUnsupportedName->setAlignment(Qt::AlignCenter);
    m_lblUnsupportedName->setWordWrap(true);
    cardLay->addWidget(m_lblUnsupportedName);

    m_lblUnsupportedDetails = new QLabel(m_unsupportedCardFrame);
    m_lblUnsupportedDetails->setAlignment(Qt::AlignLeft);
    m_lblUnsupportedDetails->setWordWrap(true);
    cardLay->addWidget(m_lblUnsupportedDetails);

    QHBoxLayout *unsupBtnLay = new QHBoxLayout();
    unsupBtnLay->setSpacing(12);

    m_btnUnsupportedOpenWith = new QPushButton(tr("Open with another application..."), m_unsupportedCardFrame);
    m_btnUnsupportedOpenWith->setCursor(Qt::PointingHandCursor);
    connect(m_btnUnsupportedOpenWith, &QPushButton::clicked, this, &BaseSkin::openCurrentWithExternal);

    m_btnUnsupportedHexDump = new QPushButton(tr("View Hex Dump"), m_unsupportedCardFrame);
    m_btnUnsupportedHexDump->setCursor(Qt::PointingHandCursor);
    connect(m_btnUnsupportedHexDump, &QPushButton::clicked, this, &BaseSkin::showCurrentHexDump);

    unsupBtnLay->addWidget(m_btnUnsupportedOpenWith);
    unsupBtnLay->addWidget(m_btnUnsupportedHexDump);
    cardLay->addLayout(unsupBtnLay);

    unsupLay->addWidget(m_unsupportedCardFrame);
    updateUnsupportedCardTheme();

    m_stackedWidget->addWidget(m_imageViewer);       // 0
    m_stackedWidget->addWidget(m_textViewer);        // 1
    m_stackedWidget->addWidget(new QWidget(this));   // 2 (Lazy IPdfViewer)
    m_stackedWidget->addWidget(new QWidget(this));   // 3 (Lazy IArchiveViewer)
    m_stackedWidget->addWidget(new QWidget(this));   // 4 (Lazy IMediaViewer)
    m_stackedWidget->addWidget(new QWidget(this));   // 5 (Lazy OfficeViewer)
    m_stackedWidget->addWidget(new QWidget(this));   // 6 (Lazy FolderViewer)
    m_stackedWidget->addWidget(m_unsupportedViewer); // 7
    m_stackedWidget->addWidget(m_enginePromptCard);  // 8

    centralLayout->addWidget(m_stackedWidget, 1);

    m_filmstrip = new FilmstripWidget(m_centralContainer);
    m_filmstrip->hide();
    centralLayout->addWidget(m_filmstrip, 0);

    connect(m_filmstrip, &FilmstripWidget::fileSelected, this, [this](const QString &path) {
        if (path != m_currentFilePath) {
            int newIdx = m_siblingFiles.indexOf(path);
            bool forward = (newIdx >= m_currentIndex);
            startTransitionAnimation(forward);
            if (newIdx >= 0) m_currentIndex = newIdx;
        }
        openFile(path);
    });

    m_searchBar = new SearchBarWidget(m_centralContainer);
    m_searchBar->hide();

    setCentralWidget(m_centralContainer);


    // Search bar connections
    connect(m_searchBar, &SearchBarWidget::findNextRequested, this, [this](const QString &text, bool matchCase) {
        if (text.isEmpty()) return;
        bool wrapped = false;
        bool found = false;
        if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
            found = m_textViewer->findNext(text, matchCase, &wrapped);
        } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
            found = m_pdfViewer->findNext(text, matchCase, &wrapped);
        } else if (m_stackedWidget->currentIndex() == 3 && m_archiveViewer) {
            m_archiveViewer->filterEntries(text);
            found = true;
        }
        m_searchBar->updateStatus(found, wrapped);
    });

    connect(m_searchBar, &SearchBarWidget::findPreviousRequested, this, [this](const QString &text, bool matchCase) {
        if (text.isEmpty()) return;
        bool wrapped = false;
        bool found = false;
        if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
            found = m_textViewer->findPrev(text, matchCase, &wrapped);
        } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
            found = m_pdfViewer->findPrev(text, matchCase, &wrapped);
        }
        m_searchBar->updateStatus(found, wrapped);
    });

    connect(m_searchBar, &SearchBarWidget::replaceRequested, this, [this](const QString &findText, const QString &replaceText, bool matchCase) {
        if (findText.isEmpty()) return;
        if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
            bool found = m_textViewer->replaceNext(findText, replaceText, matchCase);
            m_searchBar->updateStatus(found, false);
            updateStatusBar();
            updateWindowTitle();
        }
    });

    connect(m_searchBar, &SearchBarWidget::replaceAllRequested, this, [this](const QString &findText, const QString &replaceText, bool matchCase) {
        if (findText.isEmpty()) return;
        if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
            int count = m_textViewer->replaceAll(findText, replaceText, matchCase);
            m_searchBar->setStatus(tr("Replaced %n occurrence(s)", "", count));
            updateStatusBar();
            updateWindowTitle();
        }
    });

    connect(m_searchBar, &SearchBarWidget::searchClosed, this, [this]() {
        m_searchBar->hide();
    });

    // Transitions (VSync-locked OpenGL primary engine + optimized QPainter software fallback)
    m_transitionOverlay = new TransitionOverlayWidget(m_centralContainer);
    m_galleryTransition = new GalleryZoomTransition(m_centralContainer);
    if (GpuAccelerationManager::instance().shouldUseGpu()) {
        m_gpuTransition = new GpuTransitionOverlay(m_centralContainer);
    }
    connect(&GpuAccelerationManager::instance(), &GpuAccelerationManager::gpuAccelerationChanged,
            this, [this](bool enabled) {
        if (enabled && GpuAccelerationManager::instance().isGpuAvailable()) {
            if (!m_gpuTransition && m_centralContainer) {
                m_gpuTransition = new GpuTransitionOverlay(m_centralContainer);
                m_gpuTransition->show();
            } else if (m_gpuTransition) {
                m_gpuTransition->setGpuEnabled(true);
            }
        } else if (m_gpuTransition) {
            m_gpuTransition->setGpuEnabled(false);
        }
    });

    m_animGroup = new QParallelAnimationGroup(this);
    connect(m_animGroup, &QParallelAnimationGroup::finished, this, [this]() {
        if (m_transitionOverlay) {
            m_transitionOverlay->resetOverlay();
            if (m_stackedWidget) {
                m_transitionOverlay->setGeometry(m_stackedWidget->geometry());
            }
        }
    });

    ShareManager::setFolderCompressor([this](const QString &folderPath, const QString &destZipPath, QWidget *parentWidget) -> bool {
        if (!ensureArchiveViewerCreated()) return false;
        return m_archiveViewer->createArchive({folderPath}, destZipPath, QStringLiteral("zip"), QString(), parentWidget);
    });

    // Theme will be applied once on the fully-constructed MainWindow derived instance
    // applyCurrentTheme();

    setEditMode(false);

    if (qApp) {
        qApp->installEventFilter(this);
    }
}

BaseSkin::~BaseSkin()
{
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    if (m_geometrySaveTimer) {
        m_geometrySaveTimer->stop();
    }
    if (m_slideshowTimer) {
        m_slideshowTimer->stop();
    }
    if (m_animGroup) {
        m_animGroup->stop();
    }
    if (m_galleryTransition) {
        m_galleryTransition->stop();
    }
    if (m_gpuTransition) {
        m_gpuTransition->stop();
    }
    if (m_mediaViewer) {
        m_mediaViewer->stop();
    }
    if (m_folderViewer) {
        m_folderViewer->clear();
    }
    if (m_officeViewer) {
        m_officeViewer->clear();
    }
}

IPdfViewer *BaseSkin::ensurePdfViewerCreated()
{
    if (m_pdfViewer) {
        return m_pdfViewer;
    }
#ifdef HAVE_POPPLER_QT6
    // Open PDFs in lightweight Core PdfBaseViewer in View Mode;
    // bubez_pdf.so (PDF Studio) is promoted lazily only when entering Edit Mode.
    m_pdfViewer = new PdfBaseViewer(this);
#else
    // Qt6-only Core build: load PDF engine on-demand from bubez_pdf.so if installed
    if (IViewerWidget *vw = PluginManager::instance().createViewer(FileCategory::Pdf, this)) {
        m_pdfViewer = dynamic_cast<IPdfViewer*>(vw);
        if (!m_pdfViewer) {
            delete vw;
        }
    }
#endif

    if (m_pdfViewer) {
        safeReplaceStackedWidget(2, m_pdfViewer->widget());
        m_pdfViewer->updateTheme();
        if (auto *qobj = dynamic_cast<QObject*>(m_pdfViewer)) {
            connect(qobj, SIGNAL(scanTextRequested()), this, SLOT(extractOcrCurrentFile()));
            connect(qobj, SIGNAL(scanSnippetRequested(QImage)), this, SLOT(extractOcrSnippet(QImage)));
            if (qobj->metaObject()->indexOfSignal("quickSignRequested()") >= 0) {
                connect(qobj, SIGNAL(quickSignRequested()), this, SLOT(quickSignCurrentPdf()));
            }
            if (qobj->metaObject()->indexOfSignal("quickSignSessionEnded()") >= 0) {
                connect(qobj, SIGNAL(quickSignSessionEnded()), this, SLOT(onQuickSignSessionEnded()));
            }
        }
#ifdef HAVE_POPPLER_QT6
        if (auto *basePdf = dynamic_cast<PdfBaseViewer*>(m_pdfViewer)) {
            connectBasePdfViewerSignals(basePdf);
        }
#endif
        onViewerInitialized(FileCategory::Pdf);
    }
    return m_pdfViewer;
}

void BaseSkin::connectBasePdfViewerSignals(QObject *baseObj)
{
#ifdef HAVE_POPPLER_QT6
    auto *basePdf = qobject_cast<PdfBaseViewer*>(baseObj);
    if (!basePdf) return;

    connect(basePdf, &PdfBaseViewer::requestStudio, this, [this]() {
        setEditMode(!isEditMode());
    });
    connect(basePdf, &PdfBaseViewer::signDocumentRequested, this, [this, basePdf]() {
        if (basePdf) {
            basePdf->flushPendingEdits();
            if (basePdf->isModified() && !basePdf->save()) {
                if (!promptAndSaveIfModified()) return;
            }
        }
        const bool wasView = !isEditMode();
        if (wasView) {
            m_returnToViewAfterSign = true;
            setEditMode(true);
            if (!isEditMode()) {
                m_returnToViewAfterSign = false;
                return;
            }
        }
        QTimer::singleShot(0, this, [this]() {
            if (m_pdfViewer && isEditMode()) m_pdfViewer->openSignatureDialog();
        });
    });
    connect(basePdf, &PdfBaseViewer::cryptoSignatureRequested, this, [this, basePdf]() {
        if (basePdf) {
            basePdf->flushPendingEdits();
            if (basePdf->isModified() && !basePdf->save()) {
                if (!promptAndSaveIfModified()) return;
            }
        }
        const bool wasView = !isEditMode();
        if (wasView) {
            m_returnToViewAfterSign = true;
            setEditMode(true);
            if (!isEditMode()) {
                m_returnToViewAfterSign = false;
                return;
            }
        }
        QTimer::singleShot(0, this, [this]() {
            if (m_pdfViewer && isEditMode()) m_pdfViewer->openCryptoSignatureDialog(0);
        });
    });
    connect(basePdf, &PdfBaseViewer::signatureFieldClicked, this, [this, basePdf](int pageIndex, const QRectF &normRect) {
        if (basePdf) {
            basePdf->flushPendingEdits();
            if (basePdf->isModified() && !basePdf->save()) {
                if (!promptAndSaveIfModified()) return;
            }
        }
        const bool wasView = !isEditMode();
        if (wasView) {
            m_returnToViewAfterSign = true;
            setEditMode(true);
            if (!isEditMode()) {
                m_returnToViewAfterSign = false;
                return;
            }
        }
        QTimer::singleShot(0, this, [this, pageIndex, normRect]() {
            if (m_pdfViewer && isEditMode()) m_pdfViewer->openSignatureDialogAt(pageIndex, normRect);
        });
    });
    connect(basePdf, &PdfBaseViewer::savePageAsImageRequested, this, &BaseSkin::saveCurrentPageAsImage);
    connect(basePdf, &PdfBaseViewer::scanTextRequested, this, &BaseSkin::extractOcrCurrentFile);
    connect(basePdf, &PdfBaseViewer::scanSnippetRequested, this, &BaseSkin::extractOcrSnippet);
#else
    Q_UNUSED(baseObj);
#endif
}

bool BaseSkin::ensureBasePdfViewerActive(bool loadCurrentFile)
{
#ifdef HAVE_POPPLER_QT6
    if (m_pdfViewer && dynamic_cast<PdfBaseViewer*>(m_pdfViewer)) {
        return true;
    }

    const int curPage = m_pdfViewer ? m_pdfViewer->currentPage() : 0;
    const double curZoom = m_pdfViewer ? m_pdfViewer->zoomFactor() : 1.0;
    const QString curPwd = m_pdfViewer ? m_pdfViewer->activePassword() : QString();
    const QString curPath = m_currentFilePath;

    if (m_pdfViewer) {
        m_pdfViewer->clear();
    }

    auto *basePdf = new PdfBaseViewer(this);
    m_pdfViewer = basePdf;
    safeReplaceStackedWidget(2, m_pdfViewer->widget());
    if (m_currentCategory == FileCategory::Pdf) {
        m_stackedWidget->setCurrentIndex(2);
    }
    m_pdfViewer->updateTheme();
    connectBasePdfViewerSignals(basePdf);
    onViewerInitialized(FileCategory::Pdf);

    if (loadCurrentFile && !curPath.isEmpty() && QFile::exists(curPath)) {
        if (!curPwd.isEmpty()) {
            m_pdfViewer->setNextLoadPassword(curPwd);
        }
        m_pdfViewer->loadFile(curPath);
        if (curZoom > 0.05 && !qFuzzyCompare(curZoom, 1.0)) {
            m_pdfViewer->setZoomFactor(curZoom);
        }
        if (curPage > 0) {
            m_pdfViewer->goToPage(curPage);
        }
    }
    return true;
#else
    Q_UNUSED(loadCurrentFile);
    return false;
#endif
}

void BaseSkin::safeReplaceStackedWidget(int index, QWidget *newWidget, bool synchronousDelete)
{
    if (!m_stackedWidget || !newWidget) return;

    QWidget *oldW = m_stackedWidget->widget(index);
    const bool wasCurrent = (m_stackedWidget->currentWidget() == oldW);

    m_stackedWidget->insertWidget(index, newWidget);
    if (wasCurrent) {
        m_stackedWidget->setCurrentWidget(newWidget);
        newWidget->show();
    }
    if (oldW && oldW != newWidget) {
        oldW->hide();
        m_stackedWidget->removeWidget(oldW);
        oldW->setParent(nullptr);
        if (synchronousDelete) {
            delete oldW;
        } else {
            oldW->deleteLater();
        }
    }
}

void BaseSkin::onPluginAboutToUnload(const QString &pluginId)
{
    const QString id = pluginId.trimmed().toLower();
    if (id == QLatin1String("image")) {
        if (m_imageViewer) {
            m_imageViewer->detachStudioWidget();
        }
        if (m_isEditMode && m_currentCategory == FileCategory::Image) {
            setEditMode(false);
        }
    } else if (id == QLatin1String("video")) {
        if (auto *sysMv = dynamic_cast<SystemMediaViewer*>(m_mediaViewer)) {
            sysMv->detachVideoStudioWidget();
        }
        if (m_isEditMode && m_currentCategory == FileCategory::Media
            && m_mediaViewer && !m_mediaViewer->isAudioOnly()) {
            setEditMode(false);
        }
    } else if (id == QLatin1String("folder")) {
        if (m_folderViewer) {
            m_folderViewer->detachStudioWidget();
        }
        if (m_isEditMode && m_currentCategory == FileCategory::Folder) {
            setEditMode(false);
        }
    } else if (id == QLatin1String("audio") || id == QLatin1String("media")) {
        // If m_mediaViewer is the plugin MPV MediaViewer (not built-in SystemMediaViewer),
        // synchronously replace it with SystemMediaViewer before bubez_audio.so is unloaded
        if (m_mediaViewer && !dynamic_cast<SystemMediaViewer*>(m_mediaViewer)) {
            m_mediaViewer->clear();
            auto *fallback = new SystemMediaViewer(this);
            m_mediaViewer = fallback;
            safeReplaceStackedWidget(4, m_mediaViewer->widget(), true);
            m_mediaViewer->setOnTrackChangeRequested([this](const QString &path) {
                openFile(path);
            });
            m_mediaViewer->setOnUpgradeToProRequested([this]() {
                promoteMediaViewerToStudio();
            });
            m_mediaViewer->updateTheme();
            if (m_isEditMode && m_currentCategory == FileCategory::Media) {
                setEditMode(false);
            }
        }
    } else if (id == QLatin1String("pdf")) {
        // If m_pdfViewer is the plugin PdfViewer (not built-in PdfBaseViewer),
        // synchronously replace it with a lightweight placeholder before bubez_pdf.so is unloaded
#ifdef HAVE_POPPLER_QT6
        const bool isPluginPdf = (m_pdfViewer && !dynamic_cast<PdfBaseViewer*>(m_pdfViewer));
#else
        const bool isPluginPdf = (m_pdfViewer != nullptr);
#endif
        if (isPluginPdf) {
            m_pdfViewer->clear();
            m_pdfViewer = nullptr;
            safeReplaceStackedWidget(2, new QWidget(this), true);
            if (m_isEditMode && m_currentCategory == FileCategory::Pdf) {
                setEditMode(false);
            }
        }
    } else if (id == QLatin1String("archive")) {
        if (m_archiveViewer) {
            m_archiveViewer->clear();
            m_archiveViewer = nullptr;
            safeReplaceStackedWidget(3, new QWidget(this), true);
            if (m_isEditMode && m_currentCategory == FileCategory::Archive) {
                setEditMode(false);
            }
        }
    }
}

bool BaseSkin::promotePdfViewerToStudio()
{
    if (!m_pdfViewer) {
        ensurePdfViewerCreated();
    }
#ifdef HAVE_POPPLER_QT6
    if (!m_pdfViewer) return false;

    // If it's already the studio plugin viewer (not PdfBaseViewer), nothing to do
    if (!dynamic_cast<PdfBaseViewer*>(m_pdfViewer)) {
        return true;
    }
#else
    if (m_pdfViewer) {
        return true;
    }
#endif

    // Check if the PDF Studio plugin is available; if missing, prompt user to activate & compile on demand
    if (!PluginManager::instance().isEngineAvailable(FileCategory::Pdf)) {
        if (!PluginManager::instance().activateStudioModuleInteractive(QStringLiteral("pdf"), this)) {
            return false;
        }
    }

    int curPage = m_pdfViewer ? m_pdfViewer->currentPage() : 0;
    double curZoom = m_pdfViewer ? m_pdfViewer->zoomFactor() : 1.0;
    QString curPath = m_currentFilePath;
    const QString curPwd = m_pdfViewer ? m_pdfViewer->activePassword() : QString();
    int curRot = 0;
#ifdef HAVE_POPPLER_QT6
    if (auto *baseVw = dynamic_cast<PdfBaseViewer*>(m_pdfViewer)) {
        // Ensure any in-progress View-mode AcroForm edits are saved or confirmed before reloading from disk
        baseVw->flushPendingEdits();
        if (baseVw->isModified() && !promptAndSaveIfModified()) {
            return false;
        }
        curRot = baseVw->rotationDegrees();
    }
#endif

    IViewerWidget *vw = PluginManager::instance().createViewer(FileCategory::Pdf, this);
    IPdfViewer *studioPdf = dynamic_cast<IPdfViewer*>(vw);
    if (!studioPdf) {
        delete vw;
        return false;
    }

    QPixmap preSnap;
    const bool useCrossFade = (ThemeManager::currentTransition() != TransitionEffect::None &&
                               m_stackedWidget && m_stackedWidget->isVisible() &&
                               QGuiApplication::platformName() != QLatin1String("offscreen"));
    if (useCrossFade) {
        preSnap = m_stackedWidget->grab();
    }

    if (m_stackedWidget) {
        m_stackedWidget->setUpdatesEnabled(false);
    }

    m_pdfViewer = studioPdf;
    safeReplaceStackedWidget(2, m_pdfViewer->widget());
    if (m_currentCategory == FileCategory::Pdf) {
        m_stackedWidget->setCurrentIndex(2);
    }
    m_pdfViewer->updateTheme();
    onViewerInitialized(FileCategory::Pdf);

    if (auto *qobj = dynamic_cast<QObject*>(m_pdfViewer)) {
        connect(qobj, SIGNAL(scanTextRequested()), this, SLOT(extractOcrCurrentFile()));
        if (qobj->metaObject()->indexOfSignal("quickSignRequested()") >= 0) {
            connect(qobj, SIGNAL(quickSignRequested()), this, SLOT(quickSignCurrentPdf()));
        }
        if (qobj->metaObject()->indexOfSignal("quickSignSessionEnded()") >= 0) {
            connect(qobj, SIGNAL(quickSignSessionEnded()), this, SLOT(onQuickSignSessionEnded()));
        }
        connect(qobj, SIGNAL(scanSnippetRequested(QImage)), this, SLOT(extractOcrSnippet(QImage)));
    }

    if (!curPath.isEmpty() && QFile::exists(curPath)) {
        if (!curPwd.isEmpty()) {
            m_pdfViewer->setNextLoadPassword(curPwd);
        }
        m_pdfViewer->loadFile(curPath);
        if (curRot != 0) {
            if (curRot == 90) m_pdfViewer->rotateClockwise();
            else if (curRot == 180) { m_pdfViewer->rotateClockwise(); m_pdfViewer->rotateClockwise(); }
            else if (curRot == 270) m_pdfViewer->rotateCounterClockwise();
        }
        // Only apply explicit zoom if user had customized it away from fit-to-width default
        if (curZoom > 0.05 && !qFuzzyCompare(curZoom, 1.0)) {
            m_pdfViewer->setZoomFactor(curZoom);
        }
        if (curPage > 0) {
            m_pdfViewer->goToPage(curPage);
        }
    }

    if (m_stackedWidget) {
        m_stackedWidget->setUpdatesEnabled(true);
    }

    if (useCrossFade && !preSnap.isNull()) {
        if (m_animGroup && m_animGroup->state() == QAbstractAnimation::Running) {
            m_animGroup->stop();
            m_animGroup->clear();
        }
        if (m_transitionOverlay) {
            m_transitionOverlay->resetOverlay();
        }
        const QColor bgColor = m_imageViewer ? m_imageViewer->canvasBackgroundColor() : palette().window().color();
        if (useGpuTransitions()) {
            m_gpuTransition->startFileTransition(preSnap, bgColor, TransitionEffect::CrossFade, true,
                                                 150, QEasingCurve::InOutQuad, m_stackedWidget->geometry());
        } else if (m_transitionOverlay && m_animGroup) {
            m_transitionOverlay->setGeometry(m_stackedWidget->geometry());
            m_transitionOverlay->begin(preSnap, bgColor, TransitionEffect::CrossFade, true);

            auto *progressAnim = new QVariantAnimation(m_animGroup);
            progressAnim->setDuration(150);
            progressAnim->setStartValue(0.0);
            progressAnim->setEndValue(1.0);
            progressAnim->setEasingCurve(QEasingCurve::InOutQuad);
            connect(progressAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant &val) {
                if (m_transitionOverlay) {
                    m_transitionOverlay->setProgress(val.toReal());
                }
            });
            m_animGroup->addAnimation(progressAnim);
            m_animGroup->start();
        }
    }
    return true;
}

IArchiveViewer *BaseSkin::ensureArchiveViewerCreated()
{
    if (m_archiveViewer) {
        return m_archiveViewer;
    }
    auto *av = PluginManager::instance().createViewer(FileCategory::Archive, this);
    m_archiveViewer = dynamic_cast<IArchiveViewer*>(av);
    if (m_archiveViewer) {
        safeReplaceStackedWidget(3, m_archiveViewer->widget());
        m_archiveViewer->setOnFilePreviewRequested([this](const QString &extractedFilePath, const QString &archiveOriginPath, const QString &internalEntryPath) {
            m_archiveOriginPath = archiveOriginPath;
            m_archiveIsolatedMode = true;
            if (m_archiveViewer) {
                m_archiveEntries = m_archiveViewer->previewableEntries();
            }
            m_archiveCurrentEntryIndex = m_archiveEntries.indexOf(internalEntryPath);
            if (m_archiveCurrentEntryIndex < 0 && !m_archiveEntries.isEmpty()) {
                m_archiveCurrentEntryIndex = 0;
            }
            openArchiveFile(extractedFilePath, internalEntryPath);
        });
        m_archiveViewer->updateTheme();
        onViewerInitialized(FileCategory::Archive);
    }
    return m_archiveViewer;
}

IMediaViewer *BaseSkin::ensureMediaViewerCreated()
{
    // Always open Audio & Video in lightweight Core SystemMediaViewer in View Mode;
    // bubez_audio.so (Audio Studio) and bubez_video.so (Video Studio) load lazily on Edit Mode.
    if (!m_mediaViewer) {
        m_mediaViewer = new SystemMediaViewer(this);
        safeReplaceStackedWidget(4, m_mediaViewer->widget());
        m_mediaViewer->setOnTrackChangeRequested([this](const QString &path) {
            openFile(path);
        });
        m_mediaViewer->setOnUpgradeToProRequested([this]() {
            promoteMediaViewerToStudio();
        });
        m_mediaViewer->updateTheme();
        onViewerInitialized(FileCategory::Media);
    }
    return m_mediaViewer;
}

SystemMediaViewer *BaseSkin::ensureSystemMediaViewerActive(bool loadCurrentFile)
{
    if (auto *sysMv = dynamic_cast<SystemMediaViewer*>(m_mediaViewer)) {
        return sysMv;
    }

    const QString curPath = m_currentFilePath;
    if (m_mediaViewer) {
        m_mediaViewer->clear();
    }
    auto *sysMv = new SystemMediaViewer(this);
    m_mediaViewer = sysMv;
    safeReplaceStackedWidget(4, m_mediaViewer->widget());
    if (m_currentCategory == FileCategory::Media) {
        m_stackedWidget->setCurrentIndex(4);
    }
    m_mediaViewer->setOnTrackChangeRequested([this](const QString &path) {
        openFile(path);
    });
    m_mediaViewer->setOnUpgradeToProRequested([this]() {
        promoteMediaViewerToStudio();
    });
    m_mediaViewer->updateTheme();
    onViewerInitialized(FileCategory::Media);

    if (loadCurrentFile && !curPath.isEmpty() && QFile::exists(curPath)) {
        m_mediaViewer->loadFile(curPath);
    }
    return sysMv;
}

bool BaseSkin::promoteMediaViewerToStudio(bool loadCurrentFile)
{
    if (!m_mediaViewer) {
        ensureMediaViewerCreated();
    }
    if (!m_mediaViewer) return false;

    // If it's already the MPV Audio Studio plugin (not SystemMediaViewer), nothing to do
    if (!dynamic_cast<SystemMediaViewer*>(m_mediaViewer)) {
        return true;
    }

    // Check if the Audio Studio plugin (bubez_audio.so) is available; refresh discovery once first
    // in case it was installed after startup, and only prompt/build if genuinely missing.
    if (!PluginManager::instance().isEngineAvailable(FileCategory::Media)) {
        PluginManager::instance().discoverPlugins();
    }
    if (!PluginManager::instance().isEngineAvailable(FileCategory::Media)) {
        if (!PluginManager::instance().activateStudioModuleInteractive(QStringLiteral("audio"), this)) {
            return false;
        }
    }

    QString curPath = m_currentFilePath;
    const bool wasPlaying = m_mediaViewer->isPlaying();

    IViewerWidget *vw = PluginManager::instance().createViewer(FileCategory::Media, this);
    IMediaViewer *studioMv = dynamic_cast<IMediaViewer*>(vw);
    if (!studioMv) {
        delete vw;
        return false;
    }

    m_mediaViewer->clear();
    m_mediaViewer = studioMv;
    safeReplaceStackedWidget(4, m_mediaViewer->widget());
    if (m_currentCategory == FileCategory::Media) {
        m_stackedWidget->setCurrentIndex(4);
    }
    m_mediaViewer->setSiblingFiles(m_siblingFiles);
    m_mediaViewer->setOnTrackChangeRequested([this](const QString &path) {
        openFile(path);
    });
    m_mediaViewer->setOnUpgradeToProRequested([this]() {
        promoteMediaViewerToStudio();
    });
    m_mediaViewer->updateTheme();
    onViewerInitialized(FileCategory::Media);

    if (loadCurrentFile && !curPath.isEmpty() && QFile::exists(curPath)) {
        m_mediaViewer->setAutoPlayNextLoad(wasPlaying);
        m_mediaViewer->loadFile(curPath);
    }
    return true;
}

OfficeViewer *BaseSkin::ensureOfficeViewerCreated()
{
    if (m_officeViewer) {
        return m_officeViewer;
    }
    m_officeViewer = new OfficeViewer(this);
    safeReplaceStackedWidget(5, m_officeViewer);
    onViewerInitialized(FileCategory::Office);
    return m_officeViewer;
}

FolderViewer *BaseSkin::ensureFolderViewerCreated()
{
    if (m_folderViewer) {
        return m_folderViewer;
    }
    m_folderViewer = new FolderViewer(this);
    safeReplaceStackedWidget(6, m_folderViewer);

    connect(m_folderViewer, &FolderViewer::folderLoaded, this, [this](const QString &folderPath, int, qint64) {
        if (m_currentCategory == FileCategory::Folder && !folderPath.isEmpty()) {
            const bool pathChanged = (QDir::cleanPath(m_currentFilePath) != QDir::cleanPath(folderPath));
            m_currentFilePath = folderPath;
            updateWindowTitle();
            if (!m_isEditMode && pathChanged) {
                scanDirectory(folderPath);
                onFileLoaded(folderPath, FileCategory::Folder);
            }
        }
    });
    connect(m_folderViewer, &FolderViewer::studioOpenFolderRequested, this, [this](const QString &folderPath) {
        if (folderPath.isEmpty() || !QDir(folderPath).exists()) return;
        const bool sameFolder = m_folderViewer &&
            (QDir::cleanPath(m_folderViewer->currentFolder()) == QDir::cleanPath(folderPath));
        if (m_isEditMode) {
            if (!sameFolder && m_folderViewer) {
                // Suppress redundant reload of the old folder before opening the new target
                m_folderViewer->setEditMode(false, true);
            }
            setEditMode(false);
        }
        if (!sameFolder) {
            openFile(folderPath);
        } else if (m_folderViewer) {
            m_folderViewer->loadFolder(folderPath, true);
            scanDirectory(folderPath);
            updateWindowTitle();
            onFileLoaded(folderPath, FileCategory::Folder);
        }
    });
    connect(m_folderViewer, &FolderViewer::filePreviewRequested, this,
            [this](const QString &path, const QStringList &contextFiles) {
        openFileFromGalleryWithZoom(path, contextFiles);
    });
    connect(m_folderViewer, &FolderViewer::itemContextMenuRequested, this, [this](const QPoint &globalPos, const QString &) {
        showContextMenuAt(globalPos);
    });
    connect(m_folderViewer, &FolderViewer::trashSelectedRequested, this, &BaseSkin::deleteCurrentFile);
    connect(m_folderViewer, &FolderViewer::propertiesRequested, this, &BaseSkin::showFileInfo);

    onViewerInitialized(FileCategory::Folder);
    return m_folderViewer;
}

BaseSkin::OpenResult BaseSkin::openFile(const QString &filePath)
{
    cancelStandbyTimer();

    // Refresh system theme dynamically if the OS light/dark preference changed while in RAM standby
    if (ThemeManager::currentPreset() == ThemePreset::System &&
        ThemeManager::effectivePreset(ThemePreset::System) != ThemeManager::lastAppliedEffectivePreset()) {
        applyCurrentTheme();
    }

    QFileInfo info(filePath);
    if (!info.exists()) {
        return OpenResult::Failed;
    }

    // Flush any pending debounced View-mode rotation before switching to another file
    if (!m_currentFilePath.isEmpty() && info.canonicalFilePath() != QFileInfo(m_currentFilePath).canonicalFilePath()) {
        flushPendingViewRotation();
        m_viewRotationUndoSteps.clear();
        m_viewRotationRedoSteps.clear();
    }

    // Check for unsaved changes (in Edit Mode or View-mode AcroForm filling) before opening another file
    if (!m_currentFilePath.isEmpty() && info.canonicalFilePath() != QFileInfo(m_currentFilePath).canonicalFilePath()) {
        if (m_stackedWidget && m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
            m_pdfViewer->flushPendingEdits();
        }
        const bool hasViewPdfEdits = (m_stackedWidget && m_stackedWidget->currentIndex() == 2 && m_pdfViewer && m_pdfViewer->isModified());
        if (m_isEditMode || hasViewPdfEdits) {
            if (!promptAndSaveIfModified()) {
                return OpenResult::Failed;
            }
            if (m_isEditMode) {
                // If the current and incoming files are both audio files (Audio Studio active),
                // preserve edit mode so workspace page and studio session remain intact.
                FileCategory nextCat = PluginManager::categorizeFile(info.absoluteFilePath());
                if (m_currentCategory != FileCategory::Media || nextCat != FileCategory::Media) {
                    setEditMode(false);
                }
            }
        }
    }

    if (!m_isLoadingArchivePreview) {
        m_archiveOriginPath.clear();
        m_archiveEntries.clear();
        m_archiveCurrentEntryIndex = -1;
        m_archiveIsolatedMode = false;
    }

    if (m_backgroundTimer && m_backgroundTimer->isActive()) {
        m_backgroundTimer->stop();
    }
    const bool wakingFromStandby = !isVisible();
    if (wakingFromStandby) {
        // Drop RAM image cache on standby wake so externally edited files are always read fresh from disk;
        // actual show()/raise()/activateWindow() runs AFTER the new file loads to avoid flashing the previous file.
        PreloadCacheManager::instance().clear();
    }

    // Capture whether media playback was active before stopping so media-to-media
    // navigation preserves the user's current play/pause state.
    const bool wasMediaPlaying = (m_currentCategory == FileCategory::Media && m_mediaViewer && m_mediaViewer->isPlaying());

    if (m_mediaViewer) {
        m_mediaViewer->stop();
    }
    m_currentFilePath = info.absoluteFilePath();
    updateWindowTitle();

    const bool deferSiblingScan = !m_isLoadingArchivePreview && (wakingFromStandby || m_siblingFiles.isEmpty());
    if (!m_isLoadingArchivePreview && !deferSiblingScan) {
        scanDirectory(m_currentFilePath);
    }

    m_currentCategory = PluginManager::categorizeFile(m_currentFilePath);
    if (m_currentCategory != FileCategory::Media && m_mediaViewer) {
        m_mediaViewer->setAutoPlayNextLoad(false);
    }

    bool opened = false;
    if (m_currentCategory == FileCategory::Image) {
        m_stackedWidget->setCurrentIndex(0);
        QImage cachedImg;
        if (PreloadCacheManager::instance().tryGet(m_currentFilePath, cachedImg)) {
            opened = m_imageViewer->loadImage(cachedImg);
        } else {
            opened = m_imageViewer->loadFile(m_currentFilePath);
            if (opened) {
                PreloadCacheManager::instance().insert(m_currentFilePath, m_imageViewer->originalImage());
            }
        }
        if (opened) {
            m_imageViewer->setSourceFilePath(m_currentFilePath);
        }
    } else if (m_currentCategory == FileCategory::Text) {
        m_stackedWidget->setCurrentIndex(1);
        opened = m_textViewer->loadFile(m_currentFilePath);
    } else if (m_currentCategory == FileCategory::Pdf) {
        if (!ensurePdfViewerCreated()) {
            m_enginePromptCard->setTargetFile(FileCategory::Pdf, m_currentFilePath);
            m_stackedWidget->setCurrentWidget(m_enginePromptCard);
            return OpenResult::Success;
        }
        m_stackedWidget->setCurrentIndex(2);
        opened = m_pdfViewer->loadFile(m_currentFilePath);

        if (!opened && !m_pdfViewer->wasLastLoadCancelledByUser() && QFile::exists(m_currentFilePath)) {
            QMessageBox::StandardButton ask = QMessageBox::question(
                this,
                tr("Corrupted PDF Detected"),
                tr("<p>Failed to open <b>%1</b>.</p>"
                   "<p>The document structure appears damaged or incomplete.</p>"
                   "<p>Would you like to repair it using QPDF?</p>").arg(QFileInfo(m_currentFilePath).fileName()),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::Yes
            );
            if (ask == QMessageBox::Yes) {
                openPdfRepairDialog(m_currentFilePath);
                return OpenResult::Success;
            }
        }
    } else if (m_currentCategory == FileCategory::Archive) {
        if (!ensureArchiveViewerCreated()) {
            m_enginePromptCard->setTargetFile(FileCategory::Archive, m_currentFilePath);
            m_stackedWidget->setCurrentWidget(m_enginePromptCard);
            return OpenResult::Success;
        }
        m_stackedWidget->setCurrentIndex(3);
        opened = m_archiveViewer->loadFile(m_currentFilePath);
    } else if (m_currentCategory == FileCategory::Media) {
        const QString ext = QFileInfo(m_currentFilePath).suffix().toLower();
        static const QSet<QString> s_exoticMediaExtensions = {
            QStringLiteral("dsf"), QStringLiteral("dff"), QStringLiteral("dsd"),
            QStringLiteral("ape"), QStringLiteral("mac"),
            QStringLiteral("wv"),
            QStringLiteral("xm"), QStringLiteral("it"), QStringLiteral("s3m"),
            QStringLiteral("med"), QStringLiteral("okt"), QStringLiteral("669"), QStringLiteral("mtm"),
            QStringLiteral("ac3"), QStringLiteral("eac3"), QStringLiteral("dts"), QStringLiteral("dtshd"),
            QStringLiteral("mpc"), QStringLiteral("mp+"), QStringLiteral("mpp"),
            QStringLiteral("tta"), QStringLiteral("tak")
        };
        static const QSet<QString> s_audioExtensions = {
            QStringLiteral("mp3"), QStringLiteral("wav"), QStringLiteral("flac"), QStringLiteral("ogg"),
            QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("wma"), QStringLiteral("opus"),
            QStringLiteral("aiff"), QStringLiteral("ape"), QStringLiteral("mac"), QStringLiteral("wv"),
            QStringLiteral("dsf"), QStringLiteral("dff"), QStringLiteral("dsd"), QStringLiteral("mpc"),
            QStringLiteral("mp+"), QStringLiteral("mpp"), QStringLiteral("xm"),
            QStringLiteral("it"), QStringLiteral("s3m"), QStringLiteral("med"), QStringLiteral("okt"),
            QStringLiteral("669"), QStringLiteral("mtm"), QStringLiteral("ac3"), QStringLiteral("eac3"),
            QStringLiteral("dts"), QStringLiteral("dtshd"), QStringLiteral("tta"), QStringLiteral("tak")
        };
        const bool isExotic = s_exoticMediaExtensions.contains(ext);
        const bool isAudioFile = s_audioExtensions.contains(ext);
        const bool hasMpv = PluginManager::instance().isEngineAvailable(FileCategory::Media);

        if (isExotic) {
            if (!hasMpv) {
                if (!PluginManager::instance().activateStudioModuleInteractive(QStringLiteral("audio"), this)) {
                    return OpenResult::Failed;
                }
            }
            promoteMediaViewerToStudio(false);
        } else if (isAudioFile && hasMpv) {
            // Audio Studio plugin (bubez_audio.so) is already compiled & loaded:
            // open audio files directly in the libmpv studio viewer without requiring a manual Pro Mode click.
            promoteMediaViewerToStudio(false);
        } else if (!isAudioFile) {
            // Video files always use Core SystemMediaViewer (+ bubez_video.so in Edit Mode),
            // never routing video into the audio-only bubez_audio.so plugin.
            ensureSystemMediaViewerActive(false);
        }

        ensureMediaViewerCreated();
        m_stackedWidget->setCurrentIndex(4);
        m_mediaViewer->setSiblingFiles(m_siblingFiles);
        if (wasMediaPlaying) {
            m_mediaViewer->setAutoPlayNextLoad(true);
        }
        opened = m_mediaViewer->loadFile(m_currentFilePath);
    } else if (m_currentCategory == FileCategory::Office) {
        ensureOfficeViewerCreated();
        m_stackedWidget->setCurrentIndex(5);
        opened = m_officeViewer->loadFile(m_currentFilePath);
    } else if (m_currentCategory == FileCategory::Folder) {
        ensureFolderViewerCreated();
        m_stackedWidget->setCurrentIndex(6);
        opened = m_folderViewer->loadFolder(m_currentFilePath, wakingFromStandby);
    } else if (m_currentCategory == FileCategory::Unknown || !PluginManager::isNativeSupported(m_currentFilePath)) {
        m_stackedWidget->setCurrentIndex(7);
        opened = loadUnsupportedFileInfo(m_currentFilePath);
    }

    if (opened) {
        if (m_searchBar && m_searchBar->isVisible() && m_currentCategory != FileCategory::Text && m_currentCategory != FileCategory::Pdf) {
            m_searchBar->hide();
        }

        if (m_currentCategory == FileCategory::Folder || m_archiveIsolatedMode) {
            m_filmstrip->hide();
        } else if (m_filmstripWanted && !m_siblingFiles.isEmpty()) {
            m_filmstrip->setFiles(m_siblingFiles, m_currentIndex);
            m_filmstrip->show();
        } else {
            m_filmstrip->hide();
        }

        onFileLoaded(m_currentFilePath, m_currentCategory);

        if (wakingFromStandby) {
            // Reveal the window only after the target viewer has loaded its new content
            if (isMinimized()) {
                showNormal();
            } else {
                show();
            }
            raise();
            activateWindow();
        }

        if (deferSiblingScan) {
            // Defer directory enumeration and neighbor prefetch until after the first frame is painted
            const QString targetPath = m_currentFilePath;
            QTimer::singleShot(0, this, [this, targetPath]() {
                if (m_currentFilePath != targetPath || m_isLoadingArchivePreview || m_archiveIsolatedMode) {
                    return;
                }
                scanDirectory(targetPath);
                onSiblingFilesUpdated();
                if (m_currentCategory == FileCategory::Media && m_mediaViewer) {
                    m_mediaViewer->setSiblingFiles(m_siblingFiles);
                }
                if (m_filmstrip && m_currentCategory != FileCategory::Folder) {
                    if (m_filmstripWanted && !m_siblingFiles.isEmpty()) {
                        m_filmstrip->setFiles(m_siblingFiles, m_currentIndex);
                        m_filmstrip->show();
                    }
                }
                if (!m_siblingFiles.isEmpty() && m_currentIndex >= 0) {
                    PreloadCacheManager::instance().requestPrefetchNeighbors(m_siblingFiles, m_currentIndex);
                    OfficeViewer::prefetchAdjacentOfficeFiles(m_siblingFiles, m_currentIndex);
                }
            });
        } else if (!m_isLoadingArchivePreview && !m_archiveIsolatedMode && !m_siblingFiles.isEmpty() && m_currentIndex >= 0) {
            // Asynchronously prefetch adjacent candidate files into memory (skip when isolated inside an archive)
            PreloadCacheManager::instance().requestPrefetchNeighbors(m_siblingFiles, m_currentIndex);
            OfficeViewer::prefetchAdjacentOfficeFiles(m_siblingFiles, m_currentIndex);
        }

        setEditMode(m_isEditMode);

        if (m_pendingFileSlide.active) {
            commitPendingFileSlide();
        } else if (m_gpuTransition && m_gpuTransition->isFileTransitionRunning()) {
            m_gpuTransition->raise();
        } else if (m_transitionOverlay && m_animGroup && m_animGroup->state() == QAbstractAnimation::Running) {
            m_transitionOverlay->raise();
        }

        return OpenResult::Success;
    }

    cancelPendingFileSlide();
    return OpenResult::Failed;
}

void BaseSkin::openArchiveFile(const QString &extractedFilePath, const QString &internalEntryPath)
{
    m_isLoadingArchivePreview = true;
    OpenResult res = openFile(extractedFilePath);
    m_isLoadingArchivePreview = false;

    if (res == OpenResult::Success) {
        updateWindowTitle();
        onFileLoaded(extractedFilePath, m_currentCategory);
    }
}

void BaseSkin::returnToArchiveList()
{
    if (!m_archiveIsolatedMode || m_archiveOriginPath.isEmpty() || !m_archiveViewer) {
        return;
    }

    if (m_mediaViewer) {
        m_mediaViewer->stop();
    }
    if (m_isEditMode) {
        setEditMode(false);
    }

    // Switch back instantaneously to the already-populated ArchiveViewer without re-parsing the archive
    m_currentFilePath = m_archiveOriginPath;
    m_currentCategory = FileCategory::Archive;
    m_stackedWidget->setCurrentIndex(3);
    if (m_filmstrip) {
        m_filmstrip->hide();
    }
    updateWindowTitle();
    onFileLoaded(m_currentFilePath, FileCategory::Archive);
}

void BaseSkin::exitArchiveMode()
{
    if (!m_archiveIsolatedMode) {
        return;
    }

    const QString origin = m_archiveOriginPath;
    m_archiveIsolatedMode = false;
    m_archiveOriginPath.clear();
    m_archiveEntries.clear();
    m_archiveCurrentEntryIndex = -1;

    if (m_mediaViewer) {
        m_mediaViewer->stop();
    }
    if (m_isEditMode) {
        setEditMode(false);
    }

    // Stay on the already-loaded ArchiveViewer as a normal file in its disk folder (restoring normal navigation)
    if (!origin.isEmpty() && m_archiveViewer) {
        m_archiveViewer->setGridViewMode(false);
        m_currentFilePath = origin;
        m_currentCategory = FileCategory::Archive;
        m_stackedWidget->setCurrentIndex(3);
        scanDirectory(origin);
        if (m_filmstrip) {
            if (m_filmstripWanted && !m_siblingFiles.isEmpty()) {
                m_filmstrip->setFiles(m_siblingFiles, m_currentIndex);
                m_filmstrip->show();
            } else {
                m_filmstrip->hide();
            }
        }
        updateWindowTitle();
        onFileLoaded(m_currentFilePath, FileCategory::Archive);
    }
}

void BaseSkin::onFileLoaded(const QString &filePath, FileCategory category)
{
    Q_UNUSED(filePath);
    Q_UNUSED(category);
    // Base implementation does nothing; overridden by derived skins
}

void BaseSkin::onSiblingFilesUpdated()
{
    // Base implementation does nothing; overridden by derived skins
}

void BaseSkin::scanDirectory(const QString &currentFilePath)
{
    QFileInfo info(currentFilePath);
    const QString absPath = QDir::cleanPath(info.absoluteFilePath());

    // Fast path: if file is already present in sibling list (including scoped filter/studio playlists),
    // avoid redundant disk scan and preserve the active navigation scope
    if (!info.isDir()) {
        const int existingIdx = m_siblingFiles.indexOf(absPath);
        if (existingIdx != -1) {
            m_currentIndex = existingIdx;
            return;
        }
    }

    m_scopedNavigationActive = false;
    QDir dir = info.dir();

    const bool isDirTarget = info.isDir();
    QDir::Filters filters = isDirTarget ? (QDir::Dirs | QDir::NoDotAndDotDot) : QDir::Files;
    QStringList entries = dir.entryList(filters, QDir::NoSort);

    // Natural numeric sorting identical to Dolphin / KDE Plasma and terminal (ls -v)
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(entries.begin(), entries.end(), collator);

    m_siblingFiles.clear();
    m_siblingFiles.reserve(entries.size());

    // Read setting once outside the loop instead of creating QSettings per sibling file
    const bool showUnsupported = isDirTarget ? true : BuildConfig::showUnsupportedFiles();

    for (const QString &f : entries) {
        if (f.startsWith('.')) continue;
        const QString entryAbsPath = dir.absoluteFilePath(f);
        if (isDirTarget || showUnsupported || entryAbsPath == absPath) {
            m_siblingFiles.append(entryAbsPath);
        } else {
            const QString ext = QFileInfo(f).suffix().toLower();
            if (PluginManager::isExtensionNativeSupportedFast(ext)) {
                m_siblingFiles.append(entryAbsPath);
            }
        }
    }

    m_currentIndex = m_siblingFiles.indexOf(info.absoluteFilePath());
    if (m_currentIndex == -1 && !m_siblingFiles.isEmpty()) {
        m_currentIndex = 0;
    }
}

bool BaseSkin::useGpuTransitions() const
{
    return m_gpuTransition &&
           m_gpuTransition->isGpuOperational() &&
           GpuAccelerationManager::instance().shouldUseGpu();
}

void BaseSkin::cancelPendingFileSlide()
{
    if (!m_pendingFileSlide.active) {
        return;
    }
    m_pendingFileSlide = PendingFileSlide{};
    if (m_gpuTransition && m_gpuTransition->isRunning()) {
        m_gpuTransition->stop();
    }
    if (m_transitionOverlay) {
        m_transitionOverlay->resetOverlay();
    }
}

void BaseSkin::commitPendingFileSlide()
{
    if (!m_pendingFileSlide.active || !m_stackedWidget) {
        cancelPendingFileSlide();
        return;
    }

    const QPixmap oldPix = m_pendingFileSlide.oldPix;
    const QColor bgColor = m_pendingFileSlide.bgColor;
    const TransitionEffect effect = static_cast<TransitionEffect>(m_pendingFileSlide.effect);
    const bool forward = m_pendingFileSlide.forward;
    const bool wantGpu = m_pendingFileSlide.useGpu;
    m_pendingFileSlide = PendingFileSlide{};

    // Synchronously activate layouts so the incoming viewer renders at exact target size before grab()
    if (layout()) {
        layout()->activate();
    }
    if (m_centralContainer && m_centralContainer->layout()) {
        m_centralContainer->layout()->activate();
    }
    if (m_stackedWidget->layout()) {
        m_stackedWidget->layout()->activate();
    }
    if (QWidget *cur = m_stackedWidget->currentWidget()) {
        if (cur->layout()) {
            cur->layout()->activate();
        }
    }

    const QRect widgetRect = m_stackedWidget->geometry();
    const QPixmap newPix = m_stackedWidget->grab();
    if (oldPix.isNull() || newPix.isNull() || widgetRect.isEmpty()) {
        if (m_gpuTransition) m_gpuTransition->stop();
        if (m_transitionOverlay) m_transitionOverlay->resetOverlay();
        return;
    }

    constexpr int kSlideDurationMs = 285;
    constexpr QEasingCurve::Type kSlideCurve = QEasingCurve::OutQuart;

    if (wantGpu && useGpuTransitions()) {
        m_gpuTransition->startFileSlide(oldPix, newPix, bgColor, effect, forward,
                                        kSlideDurationMs, kSlideCurve, widgetRect);
        return;
    }

    if (m_gpuTransition && m_gpuTransition->isRunning()) {
        m_gpuTransition->stop();
    }
    if (!m_transitionOverlay || !m_animGroup) return;

    m_transitionOverlay->setGeometry(widgetRect);
    m_transitionOverlay->beginSlide(oldPix, newPix, bgColor, effect, forward);

    auto *progressAnim = new QVariantAnimation(m_animGroup);
    progressAnim->setDuration(kSlideDurationMs);
    progressAnim->setStartValue(0.0);
    progressAnim->setEndValue(1.0);
    progressAnim->setEasingCurve(kSlideCurve);
    connect(progressAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant &val) {
        if (m_transitionOverlay) {
            m_transitionOverlay->setProgress(val.toReal());
        }
    });
    m_animGroup->addAnimation(progressAnim);
    m_animGroup->start();
}

void BaseSkin::startTransitionAnimation(bool forward)
{
    TransitionEffect effect = ThemeManager::currentTransition();
    if (effect == TransitionEffect::None) return;

    if (!m_stackedWidget || !m_stackedWidget->isVisible() || m_stackedWidget->width() <= 0) return;

    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastSwitchTimeMs < 80) {
        m_lastSwitchTimeMs = now;
        m_pendingFileSlide = PendingFileSlide{};
        if (m_animGroup && m_animGroup->state() == QAbstractAnimation::Running) {
            m_animGroup->stop();
        }
        if (m_transitionOverlay) m_transitionOverlay->resetOverlay();
        if (m_gpuTransition && m_gpuTransition->isRunning()) {
            m_gpuTransition->stop();
        }
        return;
    }
    m_lastSwitchTimeMs = now;

    m_pendingFileSlide = PendingFileSlide{};
    if (m_animGroup && m_animGroup->state() == QAbstractAnimation::Running) {
        m_animGroup->stop();
        m_animGroup->clear();
    }
    if (m_transitionOverlay) {
        m_transitionOverlay->resetOverlay();
    }
    if (m_galleryTransition && m_galleryTransition->isRunning()) {
        m_galleryTransition->stop();
    }
    if (m_gpuTransition && m_gpuTransition->isRunning()) {
        m_gpuTransition->stop();
    }

    QPixmap oldPix = m_stackedWidget->grab();
    if (oldPix.isNull()) return;

    const QRect widgetRect = m_stackedWidget->geometry();
    const QColor bgColor = m_imageViewer ? m_imageViewer->canvasBackgroundColor() : palette().window().color();

    // Both Card Stack (ZoomFade) and Slide (ParallaxSlide) use the full-width two-texture pipeline:
    // shield m_stackedWidget immediately with oldPix, then commit the 2-texture animation right after openFile().
    if (effect == TransitionEffect::ParallaxSlide || effect == TransitionEffect::ZoomFade) {
        const bool useGpu = useGpuTransitions();
        m_pendingFileSlide.active = true;
        m_pendingFileSlide.oldPix = oldPix;
        m_pendingFileSlide.bgColor = bgColor;
        m_pendingFileSlide.effect = static_cast<int>(effect);
        m_pendingFileSlide.forward = forward;
        m_pendingFileSlide.useGpu = useGpu;
        if (useGpu) {
            m_gpuTransition->holdFrozenFrame(oldPix, widgetRect);
        } else if (m_transitionOverlay) {
            m_transitionOverlay->setGeometry(widgetRect);
            m_transitionOverlay->holdFrozenFrame(oldPix);
        }
        return;
    }

    int durationMs = 260;
    QEasingCurve::Type curve = QEasingCurve::OutCubic;
    if (effect == TransitionEffect::CrossFade) {
        durationMs = 230;
        curve = QEasingCurve::InOutCubic;
    }

    if (useGpuTransitions()) {
        m_gpuTransition->startFileTransition(oldPix, bgColor, effect, forward, durationMs, curve, widgetRect);
        return;
    }

    if (!m_transitionOverlay || !m_animGroup) return;

    m_transitionOverlay->setGeometry(widgetRect);
    m_transitionOverlay->begin(oldPix, bgColor, effect, forward);

    auto *progressAnim = new QVariantAnimation(m_animGroup);
    progressAnim->setDuration(durationMs);
    progressAnim->setStartValue(0.0);
    progressAnim->setEndValue(1.0);
    progressAnim->setEasingCurve(curve);
    connect(progressAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant &val) {
        if (m_transitionOverlay) {
            m_transitionOverlay->setProgress(val.toReal());
        }
    });
    m_animGroup->addAnimation(progressAnim);
    m_animGroup->start();
}

void BaseSkin::nextFile()
{
    // Categorically disallow sibling file navigation when in Edit Mode or Folder Gallery
    if (m_isEditMode || m_currentCategory == FileCategory::Folder) {
        return;
    }

    if (m_archiveIsolatedMode) {
        // When isolated inside an archive virtual disk:
        // - If viewing an internal file, wrap circularly strictly among archive entries
        // - If viewing the archive list itself, never jump to external disk files
        if (m_stackedWidget && m_stackedWidget->currentIndex() != 3 &&
            !m_archiveOriginPath.isEmpty() && m_archiveEntries.size() > 1 && m_archiveViewer) {
            startTransitionAnimation(true);
            m_archiveCurrentEntryIndex = (m_archiveCurrentEntryIndex + 1) % m_archiveEntries.size();
            const QString nextEntry = m_archiveEntries.at(m_archiveCurrentEntryIndex);
            const QString extracted = m_archiveViewer->extractSingleFile(m_archiveOriginPath, nextEntry);
            if (!extracted.isEmpty() && QFile::exists(extracted)) {
                openArchiveFile(extracted, nextEntry);
            } else {
                cancelPendingFileSlide();
            }
        }
        return;
    }

    if (m_siblingFiles.size() <= 1 || m_currentIndex < 0) return;
    startTransitionAnimation(true);
    m_currentIndex = (m_currentIndex + 1) % m_siblingFiles.size();
    openFile(m_siblingFiles[m_currentIndex]);
}

void BaseSkin::prevFile()
{
    // Categorically disallow sibling file navigation when in Edit Mode or Folder Gallery
    if (m_isEditMode || m_currentCategory == FileCategory::Folder) {
        return;
    }

    if (m_archiveIsolatedMode) {
        // When isolated inside an archive virtual disk:
        // - If viewing an internal file, wrap circularly strictly among archive entries
        // - If viewing the archive list itself, never jump to external disk files
        if (m_stackedWidget && m_stackedWidget->currentIndex() != 3 &&
            !m_archiveOriginPath.isEmpty() && m_archiveEntries.size() > 1 && m_archiveViewer) {
            startTransitionAnimation(false);
            m_archiveCurrentEntryIndex = (m_archiveCurrentEntryIndex - 1 + m_archiveEntries.size()) % m_archiveEntries.size();
            const QString prevEntry = m_archiveEntries.at(m_archiveCurrentEntryIndex);
            const QString extracted = m_archiveViewer->extractSingleFile(m_archiveOriginPath, prevEntry);
            if (!extracted.isEmpty() && QFile::exists(extracted)) {
                openArchiveFile(extracted, prevEntry);
            } else {
                cancelPendingFileSlide();
            }
        }
        return;
    }

    if (m_siblingFiles.size() <= 1 || m_currentIndex < 0) return;
    startTransitionAnimation(false);
    m_currentIndex = (m_currentIndex - 1 + m_siblingFiles.size()) % m_siblingFiles.size();
    openFile(m_siblingFiles[m_currentIndex]);
}

void BaseSkin::toggleFullscreen()
{
    if (isFullScreen()) {
        showNormal();
    } else {
        showFullScreen();
    }
}

void BaseSkin::cutToClipboard()
{
    if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        m_textViewer->cut();
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->cutSelectedText();
    }
}

void BaseSkin::copyToClipboard()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        QApplication::clipboard()->setImage(m_imageViewer->originalImage());
    } else if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        if (m_textViewer->textCursor().hasSelection()) {
            m_textViewer->copy();
        } else {
            QApplication::clipboard()->setText(m_textViewer->toPlainText());
        }
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        if (m_pdfViewer->hasTextSelection()) {
            m_pdfViewer->copySelectedText();
        } else {
            QApplication::clipboard()->setText(m_pdfViewer->extractAllText());
        }
    } else if (m_stackedWidget->currentIndex() == 6 && m_folderViewer) {
        QString sel = m_folderViewer->selectedFilePath();
        if (!sel.isEmpty()) {
            QApplication::clipboard()->setText(sel);
        }
    }
}

void BaseSkin::pasteFromClipboard()
{
    if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        m_textViewer->paste();
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->paste();
    }
}

void BaseSkin::copyPathToClipboard()
{
    if (!m_currentFilePath.isEmpty()) {
        QApplication::clipboard()->setText(m_currentFilePath);
    }
}

void BaseSkin::openWithDefault()
{
    if (!m_currentFilePath.isEmpty() && QFile::exists(m_currentFilePath)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_currentFilePath));
    }
}

void BaseSkin::openWithOther()
{
    if (m_currentFilePath.isEmpty() || !QFile::exists(m_currentFilePath)) return;
    OpenWithDialog dlg(m_currentFilePath, this);
    if (dlg.exec() == QDialog::Accepted) {
        AppInfo app = dlg.selectedApp();
        if (!app.execCmd.isEmpty()) {
            AppLauncher::launchApp(app, m_currentFilePath);
        } else if (!dlg.customCommand().isEmpty()) {
            QProcess::startDetached(dlg.customCommand(), QStringList() << m_currentFilePath);
        }
    }
}

void BaseSkin::showFileInfo()
{
    QString targetPath = currentShareFilePath();
    if (targetPath.isEmpty()) {
        targetPath = m_currentFilePath;
    }
    if (targetPath.isEmpty()) return;

    if (m_stackedWidget && m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        ImageInspectorDialog dlg(targetPath, m_imageViewer->originalImage(), this);
        dlg.exec();
        return;
    }

    if (m_stackedWidget && m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        const QList<QPair<QString, QString>> pdfFields = m_pdfViewer->documentInfoFields();
        ImageInspectorDialog dlg(targetPath, QImage(), this, pdfFields);
        dlg.exec();
        return;
    }

    QList<QPair<QString, QString>> extraFields;
    if (m_stackedWidget && m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        extraFields.append({tr("Text Lines:"), QString::number(m_textViewer->lineCount())});
        extraFields.append({tr("Characters:"), QString::number(m_textViewer->charCount())});
    }

    ImageInspectorDialog dlg(targetPath, QImage(), this, extraFields);
    dlg.exec();
}

void BaseSkin::searchInDocument()
{
    if (m_stackedWidget->currentIndex() == 1 || m_stackedWidget->currentIndex() == 2 || m_stackedWidget->currentIndex() == 3) {
        if (m_searchBar) {
            repositionSearchBar();
            m_searchBar->showAndFocus();
            m_searchBar->raise();
        }
    } else {
        QMessageBox::information(this, tr("Find in Document"), tr("In-document text search is available for Text, PDF, and Archive documents."));
    }
}

void BaseSkin::showFindReplace()
{
    if (m_stackedWidget->currentIndex() == 1) { // Text viewer
        if (m_searchBar) {
            m_searchBar->showReplaceAndFocus();
            repositionSearchBar();
            m_searchBar->raise();
        }
    } else {
        searchInDocument();
    }
}

void BaseSkin::gotoLineInDocument()
{
    if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        m_textViewer->gotoLineDialog();
    }
}

void BaseSkin::exportCurrentFileAs()
{
    if (m_currentFilePath.isEmpty() || !QFile::exists(m_currentFilePath)) return;

    int curPage = 0;
    int totalPages = 1;
    if (m_currentCategory == FileCategory::Pdf && m_pdfViewer) {
        curPage = m_pdfViewer->currentPage();
        totalPages = m_pdfViewer->pageCount();
    }

    UnifiedExportDialog dlg(m_currentCategory, m_currentFilePath, curPage, totalPages, this);
    int res = dlg.exec();
    if (res == UnifiedExportDialog::ExtractImages) {
        extractPdfImages(m_currentFilePath);
        return;
    }
    if (res != QDialog::Accepted) {
        return;
    }

    QString targetPath = dlg.targetPath();
    if (targetPath.isEmpty()) return;

    QString ext = dlg.selectedFormat();
    bool allPages = dlg.isAllPages();
    bool success = false;

    // Dispatch export transformation based on active viewer category and requested destination extension
    if (m_currentCategory == FileCategory::Image && m_imageViewer) {
        if (ext == "pdf") {
            // Render bitmap directly into PDF canvas with crisp pixel coordinates
            QPrinter printer(QPrinter::HighResolution);
            printer.setOutputFormat(QPrinter::PdfFormat);
            printer.setOutputFileName(targetPath);
            QPainter painter(&printer);
            QRect targetRect = printer.pageRect(QPrinter::DevicePixel).toRect();
            QImage scaled = m_imageViewer->originalImage().scaled(targetRect.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            int x = targetRect.x() + (targetRect.width() - scaled.width()) / 2;
            int y = targetRect.y() + (targetRect.height() - scaled.height()) / 2;
            painter.drawImage(x, y, scaled);
            painter.end();
            success = true;
        } else {
            success = saveImageWithMetadata(m_imageViewer->originalImage(), m_currentFilePath, targetPath);
        }
    } else if (m_currentCategory == FileCategory::Text && m_textViewer) {
        if (ext == "pdf") {
            QPrinter printer(QPrinter::HighResolution);
            printer.setOutputFormat(QPrinter::PdfFormat);
            printer.setOutputFileName(targetPath);
            m_textViewer->print(&printer);
            success = true;
        } else {
            QFile outFile(targetPath);
            if (outFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&outFile);
                out << m_textViewer->toPlainText();
                outFile.close();
                success = true;
            }
        }
    } else if (m_currentCategory == FileCategory::Pdf && m_pdfViewer) {
        if (ext == "txt") {
            QFile outFile(targetPath);
            if (outFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&outFile);
                out << m_pdfViewer->extractAllText();
                outFile.close();
                success = true;
            }
        } else if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" || ext == "tiff" || ext == "bmp") {
            if (!allPages) {
                QImage pageImg = m_pdfViewer->renderPageForOcr(curPage, 300);
                if (!pageImg.isNull()) {
                    success = pageImg.save(targetPath);
                }
            } else {
                // Export all PDF pages into a dedicated subfolder (page_01.<ext>, page_02.<ext>, ...)
                QString outDir = targetPath;
                if (outDir.endsWith(QStringLiteral(".") + ext, Qt::CaseInsensitive)) {
                    QFileInfo fi(outDir);
                    outDir = fi.dir().filePath(fi.completeBaseName() + QStringLiteral("_pages"));
                }
                if (!QDir().mkpath(outDir)) {
                    QMessageBox::warning(this, tr("Export Error"),
                                         tr("Could not create destination folder:\n%1").arg(outDir));
                    return;
                }

                const int padWidth = (totalPages >= 100) ? 3 : 2;
                QProgressDialog progress(
                    tr("Exporting PDF pages (0 / %1)...").arg(totalPages),
                    tr("Cancel"), 0, totalPages, this);
                progress.setWindowTitle(tr("Exporting Pages"));
                progress.setWindowModality(Qt::WindowModal);
                progress.setMinimumDuration(150);
                progress.setValue(0);

                std::atomic<int> exportedCount{0};
                std::atomic<bool> cancelled{false};
                bool usedMulticore = false;

#ifdef HAVE_POPPLER_QT6
                // Multi-core parallel rendering when PDF is unmodified on disk and unlocked
                if (!m_pdfViewer->isModified() && totalPages > 1) {
                    std::unique_ptr<Poppler::Document> probe(Poppler::Document::load(m_currentFilePath));
                    if (probe && !probe->isLocked() && probe->numPages() == totalPages) {
                        probe.reset();
                        usedMulticore = true;

                        const int workerCount = std::min(totalPages, std::max(1, QThread::idealThreadCount()));
                        std::atomic<int> nextPage{0};
                        std::atomic<int> finishedPages{0};
                        const QString srcPath = m_currentFilePath;
                        const QString imgExt = ext;

                        std::vector<std::thread> workers;
                        workers.reserve(static_cast<size_t>(workerCount));
                        for (int w = 0; w < workerCount; ++w) {
                            workers.emplace_back([&]() {
                                std::unique_ptr<Poppler::Document> localDoc(Poppler::Document::load(srcPath));
                                if (!localDoc || localDoc->isLocked()) return;
                                localDoc->setRenderHint(Poppler::Document::Antialiasing, true);
                                localDoc->setRenderHint(Poppler::Document::TextAntialiasing, true);
                                localDoc->setRenderHint(Poppler::Document::ThinLineSolid, true);

                                while (!cancelled.load(std::memory_order_relaxed)) {
                                    const int p = nextPage.fetch_add(1, std::memory_order_relaxed);
                                    if (p >= totalPages) break;

                                    std::unique_ptr<Poppler::Page> page(localDoc->page(p));
                                    if (page) {
                                        const QImage pageImg = page->renderToImage(300.0, 300.0);
                                        if (!pageImg.isNull()) {
                                            const QString pageFilePath = QStringLiteral("%1/page_%2.%3")
                                                .arg(outDir)
                                                .arg(p + 1, padWidth, 10, QChar('0'))
                                                .arg(imgExt);
                                            if (pageImg.save(pageFilePath)) {
                                                exportedCount.fetch_add(1, std::memory_order_relaxed);
                                            }
                                        }
                                    }
                                    finishedPages.fetch_add(1, std::memory_order_relaxed);
                                }
                            });
                        }

                        while (finishedPages.load(std::memory_order_relaxed) < totalPages &&
                               !cancelled.load(std::memory_order_relaxed)) {
                            const int done = finishedPages.load(std::memory_order_relaxed);
                            progress.setValue(done);
                            progress.setLabelText(tr("Exporting PDF pages (%1 / %2)...").arg(done).arg(totalPages));
                            QCoreApplication::processEvents();
                            if (progress.wasCanceled()) {
                                cancelled.store(true, std::memory_order_relaxed);
                                break;
                            }
                            QThread::msleep(25);
                        }

                        for (auto &t : workers) {
                            if (t.joinable()) t.join();
                        }
                        progress.setValue(finishedPages.load(std::memory_order_relaxed));
                    }
                }
#endif

                if (!usedMulticore) {
                    for (int p = 0; p < totalPages; ++p) {
                        if (progress.wasCanceled()) {
                            cancelled.store(true, std::memory_order_relaxed);
                            break;
                        }
                        progress.setValue(p);
                        progress.setLabelText(tr("Exporting PDF pages (%1 / %2)...").arg(p + 1).arg(totalPages));
                        QCoreApplication::processEvents();

                        const QImage pageImg = m_pdfViewer->renderPageForOcr(p, 300);
                        if (!pageImg.isNull()) {
                            const QString pageFilePath = QStringLiteral("%1/page_%2.%3")
                                .arg(outDir)
                                .arg(p + 1, padWidth, 10, QChar('0'))
                                .arg(ext);
                            if (pageImg.save(pageFilePath)) {
                                exportedCount.fetch_add(1, std::memory_order_relaxed);
                            }
                        }
                    }
                    progress.setValue(totalPages);
                }

                progress.close();
                const int totalExported = exportedCount.load(std::memory_order_relaxed);
                if (cancelled.load(std::memory_order_relaxed)) {
                    QMessageBox::information(this, tr("Export Cancelled"),
                        tr("Export cancelled (%1 of %2 pages saved in:\n%3)")
                            .arg(totalExported).arg(totalPages).arg(outDir));
                    return;
                }
                if (totalExported > 0) {
                    QMessageBox box(QMessageBox::Information, tr("Export Successful"),
                                    tr("Exported %1 pages to folder:\n%2").arg(totalExported).arg(outDir),
                                    QMessageBox::NoButton, this);
                    QPushButton *btnOpenFolder = box.addButton(tr("📂 Open Folder"), QMessageBox::AcceptRole);
                    box.addButton(tr("Close"), QMessageBox::RejectRole);
                    box.exec();
                    if (box.clickedButton() == btnOpenFolder) {
                        openFile(outDir);
                    }
                } else {
                    QMessageBox::warning(this, tr("Export Error"),
                                         tr("Failed to export PDF pages to:\n%1").arg(outDir));
                }
                return;
            }
        } else if (ext == "pdf") {
            if (!allPages) {
                QString err;
                success = m_pdfViewer->saveCurrentPageAsPdf(targetPath, &err);
            } else {
                success = m_pdfViewer->saveAs(targetPath);
            }
        } else {
            if (QFile::exists(targetPath)) QFile::remove(targetPath);
            success = QFile::copy(m_currentFilePath, targetPath);
        }
    } else if (m_currentCategory == FileCategory::Office && m_officeViewer) {
        if (ext == "pdf") {
            if (m_officeViewer->isPdfMode() && !m_officeViewer->convertedPdfPath().isEmpty() && QFile::exists(m_officeViewer->convertedPdfPath())) {
                if (QFile::exists(targetPath)) QFile::remove(targetPath);
                success = QFile::copy(m_officeViewer->convertedPdfPath(), targetPath);
            } else if (m_officeViewer->textBrowser()) {
                QPrinter printer(QPrinter::HighResolution);
                printer.setOutputFormat(QPrinter::PdfFormat);
                printer.setOutputFileName(targetPath);
                m_officeViewer->textBrowser()->print(&printer);
                success = true;
            }
        } else if (ext == "txt") {
            QFile outFile(targetPath);
            if (outFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&outFile);
                if (m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
                    out << m_officeViewer->pdfViewer()->extractAllText();
                } else if (m_officeViewer->textBrowser()) {
                    out << m_officeViewer->textBrowser()->toPlainText();
                }
                outFile.close();
                success = true;
            }
        } else if (ext == "html" && !m_officeViewer->isPdfMode() && m_officeViewer->textBrowser()) {
            QFile outFile(targetPath);
            if (outFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&outFile);
                out << m_officeViewer->textBrowser()->toHtml();
                outFile.close();
                success = true;
            }
        } else {
            if (QFile::exists(targetPath)) QFile::remove(targetPath);
            success = QFile::copy(m_currentFilePath, targetPath);
        }
    } else if (m_currentCategory == FileCategory::Media) {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
            if (!PackageManagerHelper::installComponentInteractive(QStringLiteral("ffmpeg"), this)) {
                return;
            }
        }
        QStringList args = {QStringLiteral("-y"), QStringLiteral("-i"), m_currentFilePath, QStringLiteral("-vn")};
        if (ext == QLatin1String("mp3")) {
            args << QStringLiteral("-c:a") << QStringLiteral("libmp3lame") << QStringLiteral("-b:a") << QStringLiteral("320k");
        } else if (ext == QLatin1String("flac")) {
            args << QStringLiteral("-c:a") << QStringLiteral("flac");
        } else if (ext == QLatin1String("wav")) {
            args << QStringLiteral("-c:a") << QStringLiteral("pcm_s16le");
        } else if (ext == QLatin1String("ogg")) {
            args << QStringLiteral("-c:a") << QStringLiteral("libvorbis") << QStringLiteral("-q:a") << QStringLiteral("6");
        } else if (ext == QLatin1String("opus")) {
            args << QStringLiteral("-c:a") << QStringLiteral("libopus") << QStringLiteral("-b:a") << QStringLiteral("160k");
        }
        args << targetPath;
        QProcess proc;
        proc.start(QStringLiteral("ffmpeg"), args);
        success = proc.waitForFinished(120000)
                  && proc.exitStatus() == QProcess::NormalExit
                  && proc.exitCode() == 0
                  && QFile::exists(targetPath);
    } else {
        if (QFile::exists(targetPath)) QFile::remove(targetPath);
        success = QFile::copy(m_currentFilePath, targetPath);
    }

    if (success) {
        QMessageBox::information(this, tr("Export Successful"),
            tr("File exported successfully to:\n%1").arg(targetPath));
    } else {
        QMessageBox::warning(this, tr("Export Error"),
            tr("Failed to export file to:\n%1").arg(targetPath));
    }
}

void BaseSkin::deleteCurrentFile()
{
    // Folder gallery has its own item-selection deletion handling
    if (m_currentCategory == FileCategory::Folder) {
        deleteCurrentFolderItem();
        return;
    }

    if (m_currentFilePath.isEmpty() || !QFile::exists(m_currentFilePath)) return;

    QFileInfo fi(m_currentFilePath);
    auto res = QMessageBox::question(this, tr("Delete File"),
                                     tr("Are you sure you want to move '%1' to trash?").arg(fi.fileName()),
                                     QMessageBox::Yes | QMessageBox::No);
    if (res != QMessageBox::Yes) return;

    QString fileToDelete = m_currentFilePath;
    int indexToRemove = m_currentIndex;

    // Utilize FreeDesktop trash spec via QFile::moveToTrash for safe recovery
    if (QFile::moveToTrash(fileToDelete)) {
        PreloadCacheManager::instance().remove(fileToDelete);
        if (m_folderViewer) {
            m_folderViewer->notifyStudioFileRemoved(fileToDelete);
        }
        if (!m_siblingFiles.isEmpty() && indexToRemove >= 0 && indexToRemove < m_siblingFiles.size()) {
            m_siblingFiles.removeAt(indexToRemove);
            if (m_siblingFiles.isEmpty()) {
                if (m_returnToFolderStudio && !m_returnStudioFolder.isEmpty() && QDir(m_returnStudioFolder).exists()) {
                    returnToFolderStudio();
                    return;
                }
                m_currentIndex = -1;
                m_currentFilePath.clear();
                updateWindowTitle();
                updateStatusBar();
                if (m_imageViewer) m_imageViewer->clear();
                if (m_textViewer) m_textViewer->clear();
                if (m_pdfViewer) m_pdfViewer->clear();
                if (m_archiveViewer) m_archiveViewer->clear();
                if (m_mediaViewer) m_mediaViewer->clear();
                if (m_officeViewer) m_officeViewer->clear();
                if (m_folderViewer) m_folderViewer->clear();
                if (m_filmstrip) {
                    m_filmstrip->clear();
                    m_filmstrip->hide();
                }
            } else {
                // Navigate seamlessly to adjacent sibling file
                if (indexToRemove >= m_siblingFiles.size()) {
                    indexToRemove = m_siblingFiles.size() - 1;
                }
                m_currentIndex = indexToRemove;
                openFile(m_siblingFiles.at(m_currentIndex));
            }
        }
    } else {
        QMessageBox::warning(this, tr("Error"), tr("Unable to move file to trash."));
    }
}


void BaseSkin::quickSignCurrentPdf()
{
    if (!m_pdfViewer) return;
    if (!isEditMode()) {
        m_returnToViewAfterSign = true;
        setEditMode(true);
        if (!isEditMode()) {
            m_returnToViewAfterSign = false;
            return;
        }
    }
    QTimer::singleShot(0, this, [this]() {
        if (m_pdfViewer && isEditMode()) {
            m_pdfViewer->openSignatureDialog();
        }
    });
}

void BaseSkin::onQuickSignSessionEnded()
{
    if (!m_returnToViewAfterSign) return;
    m_returnToViewAfterSign = false;

    // Defer teardown to the next event-loop tick so PdfPageWidget/PdfViewer finishes
    // its current signal stack cleanly before saving and switching back to PdfBaseViewer.
    QTimer::singleShot(0, this, [this]() {
        if (m_pdfViewer) {
            m_pdfViewer->flushPendingEdits();
            if (m_pdfViewer->isModified()) {
                if (!m_pdfViewer->save()) {
                    saveAsCurrentFile();
                }
                updateWindowTitle();
                updateStatusBar();
            }
        }
        if (isEditMode()) {
            setEditMode(false);
        }
    });
}

void BaseSkin::extractOcrCurrentFile()
{
    if (!OcrManager::instance().isTesseractInstalled()) {
        if (!PackageManagerHelper::installComponentInteractive("tesseract", this)) {
            return;
        }
        if (!OcrManager::instance().isTesseractInstalled()) {
            return;
        }
    } else {
        // If High-Performance profile is active and system tesseract is used, notify user
        QString exePath = OcrManager::instance().tesseractExecutablePath();
        FallbackNoticeDialog::checkAndPrompt("tesseract", tr("Tesseract OCR"), exePath, this);
    }

    if (m_currentFilePath.isEmpty() || !QFile::exists(m_currentFilePath)) return;

    // Ensure system locale language and English are available (download without root if missing)
    QString sysLang = OcrManager::instance().detectSystemLanguageCode();
    if (!OcrManager::instance().isLanguageInstalled(sysLang)) {
        QProgressDialog progress(tr("Downloading OCR language model for '%1' from repository...").arg(sysLang),
                                 tr("Cancel"), 0, 100, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.show();
        QString err;
        OcrManager::instance().downloadLanguageBlocking(sysLang, [&](qint64 rec, qint64 tot) {
            if (tot > 0) progress.setValue(static_cast<int>((rec * 100) / tot));
            QApplication::processEvents();
        }, &err);
        progress.close();
    }

    if (sysLang != "eng" && !OcrManager::instance().isLanguageInstalled("eng")) {
        QProgressDialog progress(tr("Downloading English OCR model (eng)..."), tr("Cancel"), 0, 100, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.show();
        QString err;
        OcrManager::instance().downloadLanguageBlocking("eng", [&](qint64 rec, qint64 tot) {
            if (tot > 0) progress.setValue(static_cast<int>((rec * 100) / tot));
            QApplication::processEvents();
        }, &err);
        progress.close();
    }

    const QStringList installedLangs = OcrManager::instance().installedLanguages();
    QString chosenLang;
    if (installedLangs.contains("ita") && installedLangs.contains("eng")) {
        chosenLang = "ita+eng";
    } else if (installedLangs.contains(sysLang)) {
        chosenLang = sysLang;
    } else if (installedLangs.contains("eng")) {
        chosenLang = "eng";
    } else if (!installedLangs.isEmpty()) {
        chosenLang = installedLangs.first();
    } else {
        chosenLang = "eng";
    }

    // Prepare input image file:
    QString inputImagePath;
    std::unique_ptr<QTemporaryFile> tempFile;
    bool isPdf = false;
    int currentPage = 0;
    int totalPages = 1;
    std::function<QImage(int)> pageRenderer = nullptr;

    if (m_currentCategory == FileCategory::Pdf && m_pdfViewer) {
        isPdf = true;
        currentPage = m_pdfViewer->currentPage();
        totalPages = m_pdfViewer->pageCount();
        pageRenderer = [this](int pageIdx) -> QImage {
            return m_pdfViewer ? m_pdfViewer->renderPageForOcr(pageIdx, 300) : QImage();
        };

        QImage pageImg = m_pdfViewer->renderCurrentPageForOcr(300);
        if (pageImg.isNull()) {
            QMessageBox::warning(this, tr("OCR"), tr("Unable to render PDF page for OCR."));
            return;
        }
        tempFile = std::make_unique<QTemporaryFile>(QDir::tempPath() + "/bubez_ocr_XXXXXX.png");
        tempFile->setAutoRemove(true);
        if (tempFile->open()) {
            pageImg.save(tempFile->fileName(), "PNG");
            inputImagePath = tempFile->fileName();
            tempFile->close();
        }
    } else if (m_currentCategory == FileCategory::Image) {
        if (m_imageViewer && m_imageViewer->isModified()) {
            tempFile = std::make_unique<QTemporaryFile>(QDir::tempPath() + "/bubez_ocr_XXXXXX.png");
            tempFile->setAutoRemove(true);
            if (tempFile->open()) {
                m_imageViewer->originalImage().save(tempFile->fileName(), "PNG");
                inputImagePath = tempFile->fileName();
                tempFile->close();
            }
        } else {
            inputImagePath = m_currentFilePath;
        }
    } else {
        inputImagePath = m_currentFilePath;
    }

    if (inputImagePath.isEmpty()) {
        QMessageBox::warning(this, tr("OCR"), tr("Unable to prepare input image for OCR."));
        return;
    }

    // Run OCR on active page/image
    QString text, err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    bool ok = OcrManager::instance().runOcr(inputImagePath, chosenLang, text, err);
    QApplication::restoreOverrideCursor();

    if (!ok && text.isEmpty()) {
        QMessageBox::warning(this, tr("OCR Tesseract"),
            tr("Tesseract encountered an error:<br><code>%1</code>").arg(err.toHtmlEscaped()));
        return;
    }

    // Open dedicated OCR inspection dialog modelessly to prevent modal deadlock during area snipping
    OcrDialog *dlg = new OcrDialog(text,
                                   QFileInfo(m_currentFilePath).fileName(),
                                   inputImagePath,
                                   isPdf,
                                   currentPage,
                                   totalPages,
                                   pageRenderer,
                                   this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void BaseSkin::extractOcrSnippet(const QImage &snippetImage)
{
    if (snippetImage.isNull() || snippetImage.width() < 4 || snippetImage.height() < 4) return;

    if (!OcrManager::instance().isTesseractInstalled()) {
        if (!PackageManagerHelper::installComponentInteractive("tesseract", this)) {
            return;
        }
        if (!OcrManager::instance().isTesseractInstalled()) {
            return;
        }
    }

    auto tempFile = std::make_unique<QTemporaryFile>(QDir::tempPath() + "/bubez_ocr_snippet_XXXXXX.png");
    tempFile->setAutoRemove(false);
    if (!tempFile->open()) return;
    QString snippetPath = tempFile->fileName();
    snippetImage.save(snippetPath, "PNG");
    tempFile->close();

    const QStringList installedLangs = OcrManager::instance().installedLanguages();
    QString sysLang = OcrManager::instance().detectSystemLanguageCode();
    QString chosenLang;
    if (installedLangs.contains("ita") && installedLangs.contains("eng")) {
        chosenLang = "ita+eng";
    } else if (installedLangs.contains(sysLang)) {
        chosenLang = sysLang;
    } else if (installedLangs.contains("eng")) {
        chosenLang = "eng";
    } else if (!installedLangs.isEmpty()) {
        chosenLang = installedLangs.first();
    } else {
        chosenLang = "eng";
    }

    QString text, err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    bool ok = OcrManager::instance().runOcr(snippetPath, chosenLang, text, err);
    QApplication::restoreOverrideCursor();

    if (!ok && text.isEmpty()) {
        QMessageBox::warning(this, tr("OCR Tesseract"),
            tr("Tesseract encountered an error on snippet:<br><code>%1</code>").arg(err.toHtmlEscaped()));
        QFile::remove(snippetPath);
        return;
    }

    QString trimmedText = text.trimmed();
    QApplication::clipboard()->setText(trimmedText);
    int wordCount = trimmedText.isEmpty() ? 0 : trimmedText.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts).count();
    QToolTip::showText(QCursor::pos(), tr("✓ OCR Text copied to clipboard (%1 words)").arg(wordCount));

    OcrDialog *dlg = new OcrDialog(trimmedText,
                                   QFileInfo(m_currentFilePath).fileName() + tr(" (Area)"),
                                   snippetPath,
                                   false,
                                   0,
                                   1,
                                   nullptr,
                                   this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

bool BaseSkin::saveImageWithMetadata(const QImage &image, const QString &sourcePath, const QString &targetPath)
{
    if (image.isNull() || targetPath.isEmpty()) {
        return false;
    }

    // 1. Capture original timestamps and EXIF payload BEFORE overwriting targetPath
    QDateTime origMtime;
    QDateTime oldestDate;
    if (!sourcePath.isEmpty() && QFileInfo::exists(sourcePath)) {
        origMtime = QFileInfo(sourcePath).lastModified();
        oldestDate = ExifParser::oldestFileTimestamp(sourcePath);
    }

    const bool wantExif = ExifParser::isPhotoExifFormat(targetPath);
    QByteArray tiffExif;
    QByteArray rawXmp;
    if (wantExif && !sourcePath.isEmpty() && QFileInfo::exists(sourcePath)) {
        rawXmp = ExifParser::extractRawXmp(sourcePath);
        tiffExif = ExifParser::extractRawTiffExif(sourcePath);
        if (!tiffExif.isEmpty()) {
            const ExifData parsed = ExifParser::parseData(tiffExif);
            if (!parsed.dateTimeOriginal.isEmpty() || parsed.gps.hasGps || !parsed.model.isEmpty()) {
                // Preserve full existing EXIF metadata, resetting Orientation to 1 (pixels already rotated)
                ExifParser::normalizeOrientation(tiffExif);
            } else if (oldestDate.isValid()) {
                // Existing EXIF lacked date, camera model, and GPS: synthesize minimal EXIF from oldest file date
                tiffExif = ExifParser::buildMinimalExif(oldestDate);
            } else {
                ExifParser::normalizeOrientation(tiffExif);
            }
        } else if (oldestDate.isValid()) {
            // Source photo had no EXIF at all: synthesize minimal EXIF from the oldest filesystem date
            tiffExif = ExifParser::buildMinimalExif(oldestDate);
        }
    }

    // 2. Write pixel data using Qt's image writer
    const QFileInfo targetFi(targetPath);
    const QByteArray ext = targetFi.suffix().toLower().toUtf8();
    const char *fmt = ext.isEmpty() ? nullptr : ext.constData();
    const int quality = (ext == "jpg" || ext == "jpeg" || ext == "webp") ? 95 : -1;

    if (!image.save(targetPath, fmt, quality)) {
        return false;
    }

    // 3. Re-inject preserved or synthesized EXIF & XMP payloads for photo formats (JPEG / WebP)
    if (wantExif && !tiffExif.isEmpty()) {
        ExifParser::injectExifToFile(targetPath, tiffExif);
    }
    if (wantExif && !rawXmp.isEmpty()) {
        ExifParser::injectXmpToFile(targetPath, rawXmp);
    }

    // 4. Restore original filesystem modification timestamp (must occur after EXIF injection)
    if (origMtime.isValid()) {
        QFile savedFile(targetPath);
        if (savedFile.open(QIODevice::ReadWrite)) {
            savedFile.setFileTime(origMtime, QFileDevice::FileModificationTime);
            savedFile.close();
        }
    }

    return true;
}

bool BaseSkin::saveCurrentImage(bool silent)
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer && m_imageViewer->isModified()) {
        if (m_currentFilePath.isEmpty()) {
            if (!silent) {
                QMessageBox::warning(this, tr("Save Error"), tr("No active image file to save."));
            }
            return false;
        }

        if (saveImageWithMetadata(m_imageViewer->originalImage(), m_currentFilePath, m_currentFilePath)) {
            m_imageViewer->setModified(false);

            // Invalidate/refresh PreloadCacheManager so cache stays in sync
            PreloadCacheManager::instance().remove(m_currentFilePath);
            PreloadCacheManager::instance().insert(m_currentFilePath, m_imageViewer->originalImage());

            // Update filmstrip and folder gallery thumbnails
            if (m_filmstrip) {
                m_filmstrip->updateThumbnail(m_currentFilePath, m_imageViewer->originalImage());
            }
            if (m_folderViewer) {
                m_folderViewer->updateThumbnail(m_currentFilePath, m_imageViewer->originalImage());
            }
            updateWindowTitle();
            updateStatusBar();
            if (!silent) {
                QMessageBox::information(this, tr("Save"), tr("Image modifications saved successfully!"));
            } else if (statusBar()) {
                statusBar()->showMessage(tr("Image rotated and saved"), 2500);
            }
            return true;
        } else {
            if (!silent) {
                QMessageBox::warning(this, tr("Save Error"), tr("Failed to save image changes to:\n%1\n\nPlease check write permissions or disk space.").arg(m_currentFilePath));
            }
            return false;
        }
    }
    return false;
}

void BaseSkin::saveCurrentFile()
{
    flushPendingViewRotation();
    if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->flushPendingEdits();
    }
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer && m_imageViewer->isModified()) {
        saveCurrentImage(false);
    } else if (m_stackedWidget->currentIndex() == 1 && m_textViewer && m_textViewer->document()->isModified()) {
        if (m_textViewer->saveFile()) {
            QMessageBox::information(this, tr("Save"), tr("Text file saved successfully!"));
        } else {
            QMessageBox::warning(this, tr("Save Error"), tr("Failed to save changes to text file."));
        }
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer && m_pdfViewer->isModified()) {
        if (m_pdfViewer->save()) {
            QMessageBox::information(this, tr("Save"), tr("PDF modifications saved successfully!"));
        } else {
            QMessageBox::warning(this, tr("Save Error"), tr("Failed to save modifications to PDF."));
        }
    } else if (m_stackedWidget->currentIndex() == 4 && m_mediaViewer && m_mediaViewer->hasAudioStudioModifications()) {
        m_mediaViewer->saveAudioStudio();
    }
    updateWindowTitle();
    updateStatusBar();
}

void BaseSkin::saveAsCurrentFile()
{
    flushPendingViewRotation();
    if (m_currentFilePath.isEmpty()) return;

    // Delegate Audio Studio Save As directly to Audio Studio's export pipeline
    if (m_stackedWidget->currentIndex() == 4 && m_mediaViewer && m_mediaViewer->isAudioOnly() && m_isEditMode) {
        m_mediaViewer->saveAsAudioStudio();
        updateWindowTitle();
        updateStatusBar();
        return;
    }

    QFileInfo fi(m_currentFilePath);
    QString target = QFileDialog::getSaveFileName(this, tr("Save As"), fi.dir().filePath(tr("copy_") + fi.fileName()));
    if (!target.isEmpty()) {
        bool saved = false;
        if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
            if (saveImageWithMetadata(m_imageViewer->originalImage(), m_currentFilePath, target)) {
                m_imageViewer->setModified(false);
                PreloadCacheManager::instance().remove(target);
                PreloadCacheManager::instance().insert(target, m_imageViewer->originalImage());
                saved = true;
            } else {
                QMessageBox::warning(this, tr("Save As Error"), tr("Failed to save image to:\n%1").arg(target));
            }
        } else if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
            if (m_textViewer->saveFile(target)) {
                saved = true;
            } else {
                QMessageBox::warning(this, tr("Save As Error"), tr("Failed to save text file to:\n%1").arg(target));
            }
        } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
            if (m_pdfViewer->saveAs(target)) {
                saved = true;
            } else {
                QMessageBox::warning(this, tr("Save As Error"), tr("Failed to save PDF to:\n%1").arg(target));
            }
        } else {
            if (QFile::copy(m_currentFilePath, target)) {
                saved = true;
            } else {
                QMessageBox::warning(this, tr("Save As Error"), tr("Failed to copy file to:\n%1").arg(target));
            }
        }

        if (saved) {
            m_currentFilePath = target;
            scanDirectory(target);
            if (m_filmstrip) {
                m_filmstrip->setFiles(m_siblingFiles, m_currentIndex);
            }
            if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) m_imageViewer->setModified(false);
            if (m_stackedWidget->currentIndex() == 1 && m_textViewer) m_textViewer->document()->setModified(false);
            if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) m_pdfViewer->setModified(false);
            updateWindowTitle();
            updateStatusBar();
            QMessageBox::information(this, tr("Save As"), tr("File saved successfully to:\n%1").arg(target));
        }
    }
}

void BaseSkin::saveCurrentPageAsPdf()
{
    if (m_currentCategory != FileCategory::Pdf || !m_pdfViewer) return;

    QFileInfo fi(m_currentFilePath);
    int curPage = m_pdfViewer->currentPage() + 1;
    QString defaultName = fi.dir().filePath(QString("%1_p%2.pdf").arg(fi.completeBaseName()).arg(curPage));

    QString target = QFileDialog::getSaveFileName(this, tr("Save Current Page as PDF"), defaultName, tr("PDF Document (*.pdf)"));
    if (target.isEmpty()) return;

    if (!target.endsWith(".pdf", Qt::CaseInsensitive)) {
        target += ".pdf";
    }

    QString err;
    if (m_pdfViewer->saveCurrentPageAsPdf(target, &err)) {
        QMessageBox::information(this, tr("Page Saved"), tr("Current page successfully saved to:\n%1").arg(target));
    } else {
        QMessageBox::warning(this, tr("Error Saving Page"), tr("Failed to save current page as PDF:\n%1").arg(err));
    }
}

void BaseSkin::saveCurrentPageAsImage()
{
    if (m_currentCategory != FileCategory::Pdf || !m_pdfViewer) return;

    QFileInfo fi(m_currentFilePath);
    int curPage = m_pdfViewer->currentPage() + 1;
    QString defaultName = fi.dir().filePath(QString("%1_p%2.png").arg(fi.completeBaseName()).arg(curPage));

    QString filter = tr("PNG Image (*.png);;JPEG Image (*.jpg *.jpeg);;WebP Image (*.webp);;All Files (*)");
    QString selectedFilter;
    QString target = QFileDialog::getSaveFileName(this, tr("Save Current Page as Image"), defaultName, filter, &selectedFilter);
    if (target.isEmpty()) return;

    QImage img = m_pdfViewer->renderPageForOcr(curPage - 1, 300);
    if (!img.isNull() && img.save(target)) {
        QMessageBox::information(this, tr("Page Saved"), tr("Current page successfully saved to:\n%1").arg(target));
    } else {
        QMessageBox::warning(this, tr("Error Saving Page"), tr("Failed to save current page as image."));
    }
}

void BaseSkin::printCurrentFile()
{
    if (m_currentFilePath.isEmpty()) return;
    QPrinter printer(QPrinter::HighResolution);
    QPrintDialog dlg(&printer, this);
    dlg.setWindowTitle(tr("Print Document"));

    // Apply BubezView's active theme styling cleanly to Qt's QPrintDialog
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDarkTheme();
    const QString winBg = (preset == ThemePreset::ZincGray)
        ? QStringLiteral("#26272a")
        : (isDark ? QStringLiteral("#1c1f24") : QStringLiteral("#eef1f5"));
    const QString textCol = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString inputBg = isDark ? QStringLiteral("#12161e") : QStringLiteral("#ffffff");
    const QString btnBg = isDark ? QStringLiteral("#2c3342") : QStringLiteral("#ffffff");
    const QString borderCol = isDark ? QStringLiteral("rgba(255, 255, 255, 0.14)") : QStringLiteral("rgba(15, 23, 42, 0.16)");
    dlg.setStyleSheet(QStringLiteral(
        "QPrintDialog, QDialog { background-color: %1; color: %2; }"
        "QLabel, QCheckBox, QRadioButton, QGroupBox { color: %2; background: transparent; }"
        "QGroupBox { border: 1px solid %5; border-radius: 8px; margin-top: 10px; padding-top: 8px; font-weight: 600; }"
        "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }"
        "QLineEdit, QSpinBox, QComboBox, QTreeView, QListView { background-color: %3; color: %2; border: 1px solid %5; border-radius: 6px; padding: 4px 8px; }"
        "QPushButton { background-color: %4; color: %2; border: 1px solid %5; border-radius: 8px; padding: 6px 14px; font-weight: 600; }"
        "QPushButton:hover { border-color: #38bdf8; }"
        "QPushButton:default { background-color: #0284c7; color: #ffffff; border-color: #38bdf8; }"
        "QTabWidget::pane { border: 1px solid %5; border-radius: 8px; background: %1; }"
        "QTabBar::tab { background: %4; color: %2; border: 1px solid %5; border-top-left-radius: 6px; border-top-right-radius: 6px; padding: 6px 12px; }"
        "QTabBar::tab:selected { background: #0284c7; color: #ffffff; border-color: #38bdf8; }"
    ).arg(winBg, textCol, inputBg, btnBg, borderCol));

    if (dlg.exec() == QDialog::Accepted) {
        if (m_stackedWidget->currentIndex() == 0) {
            QPainter painter(&printer);
            painter.drawImage(printer.pageRect(QPrinter::DevicePixel).toRect(), m_imageViewer->originalImage());
        } else if (m_stackedWidget->currentIndex() == 1) {
            m_textViewer->print(&printer);
        }
    }
}

void BaseSkin::openFileDialog()
{
    QString startDir = m_currentFilePath.isEmpty() ? QDir::homePath() : QFileInfo(m_currentFilePath).dir().absolutePath();
    QString filter = tr("All Supported Files (*.png *.jpg *.jpeg *.webp *.svg *.bmp *.gif *.ico *.tiff *.tif *.avif "
                        "*.pdf *.epub *.docx *.odt *.ods *.xlsx *.xltx *.xlsm *.doc *.xls *.rtf "
                        "*.txt *.md *.csv *.json *.xml *.py *.cpp *.h *.c *.js *.ts *.html *.css *.sh "
                        "*.zip *.tar *.gz *.bz2 *.xz *.7z *.rar *.iso "
                        "*.mp4 *.mkv *.avi *.webm *.mov *.mp3 *.ogg *.flac *.wav *.m4a);;"
                        "All Files (*)");
    QString chosen = QFileDialog::getOpenFileName(this, tr("Open File"), startDir, filter);
    if (!chosen.isEmpty()) {
        openFile(chosen);
    }
    activateWindow();
    raise();
}

void BaseSkin::openFolderDialog()
{
    QString startDir = m_currentFilePath.isEmpty() ? QDir::homePath() : QFileInfo(m_currentFilePath).dir().absolutePath();
    QString chosen = QFileDialog::getExistingDirectory(this, tr("Open Folder"), startDir);
    if (!chosen.isEmpty()) {
        openFile(chosen);
    }
    activateWindow();
    raise();
}

void BaseSkin::setDaemonMode(bool daemon)
{
    m_isDaemonMode = daemon;
}

bool BaseSkin::isDaemonMode() const
{
    return m_isDaemonMode;
}

void BaseSkin::cancelStandbyTimer()
{
    if (m_backgroundTimer && m_backgroundTimer->isActive()) {
        m_backgroundTimer->stop();
    }
}

bool BaseSkin::promptAndSaveIfModified()
{
    if (m_stackedWidget && m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->flushPendingEdits();
    }
    bool isImgMod = (m_stackedWidget->currentIndex() == 0 && m_imageViewer && m_imageViewer->isModified());
    bool isTextMod = (m_stackedWidget->currentIndex() == 1 && m_textViewer && m_textViewer->document()->isModified());
    bool isPdfMod = (m_stackedWidget->currentIndex() == 2 && m_pdfViewer && m_pdfViewer->isModified());
    bool isAudMod = (m_stackedWidget->currentIndex() == 4 && m_mediaViewer && m_mediaViewer->hasAudioStudioModifications());

    if (!isImgMod && !isTextMod && !isPdfMod && !isAudMod) {
        return true;
    }

    QString docName = QFileInfo(m_currentFilePath).fileName();
    QMessageBox msgBox(this);
    msgBox.setWindowTitle(tr("Unsaved Changes"));
    msgBox.setIcon(QMessageBox::Question);
    msgBox.setText(tr("The document \"%1\" has unsaved changes.\nDo you want to save them before proceeding?").arg(docName));

    QPushButton *btnSave = msgBox.addButton(tr("Save"), QMessageBox::AcceptRole);
    QPushButton *btnDiscard = msgBox.addButton(tr("Don't Save"), QMessageBox::DestructiveRole);
    msgBox.addButton(tr("Cancel"), QMessageBox::RejectRole);
    msgBox.setDefaultButton(btnSave);

    msgBox.exec();

    QAbstractButton *clicked = msgBox.clickedButton();

    if (clicked == btnSave) {
        if (isImgMod) {
            if (!m_currentFilePath.isEmpty()) {
                if (saveImageWithMetadata(m_imageViewer->originalImage(), m_currentFilePath, m_currentFilePath)) {
                    m_imageViewer->setModified(false);
                    PreloadCacheManager::instance().remove(m_currentFilePath);
                    PreloadCacheManager::instance().insert(m_currentFilePath, m_imageViewer->originalImage());
                    if (m_filmstrip) {
                        m_filmstrip->updateThumbnail(m_currentFilePath, m_imageViewer->originalImage());
                    }
                    if (m_folderViewer) {
                        m_folderViewer->updateThumbnail(m_currentFilePath, m_imageViewer->originalImage());
                    }
                    return true;
                }
            }
            QMessageBox::warning(this, tr("Save Error"), tr("Failed to save image changes."));
            return false;
        } else if (isTextMod) {
            if (m_textViewer->saveFile()) {
                return true;
            } else {
                QMessageBox::warning(this, tr("Save Error"), tr("Failed to save text file changes."));
                return false;
            }
        } else if (isPdfMod) {
            if (m_pdfViewer->save()) {
                return true;
            } else {
                QMessageBox::warning(this, tr("Save Error"), tr("Failed to save PDF changes."));
                return false;
            }
        } else if (isAudMod) {
            return m_mediaViewer->saveAudioStudio();
        }
    } else if (clicked == btnDiscard) {
        if (isImgMod) {
            m_imageViewer->loadFile(m_currentFilePath);
            m_imageViewer->setModified(false);
        }
        if (isTextMod) {
            m_textViewer->loadFile(m_currentFilePath);
            m_textViewer->document()->setModified(false);
        }
        if (isPdfMod) {
            m_pdfViewer->loadFile(m_currentFilePath);
            m_pdfViewer->setModified(false);
        }
        if (isAudMod) {
            m_mediaViewer->resetAudioStudioEdits();
        }
        return true;
    }

    // Cancel
    return false;
}

void BaseSkin::repositionSearchBar()
{
    if (m_searchBar && m_centralContainer) {
        m_searchBar->adjustSize();
        int x = m_centralContainer->width() - m_searchBar->width() - 20;
        // Float below the header bar (inside the stacked document viewport) so top controls are never occluded
        int y = (m_stackedWidget ? m_stackedWidget->y() : 54) + 12;
        m_searchBar->move(qMax(10, x), y);
        m_searchBar->raise();
    }
}

void BaseSkin::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    repositionSearchBar();
    if (m_transitionOverlay && m_stackedWidget && (!m_animGroup || m_animGroup->state() != QAbstractAnimation::Running)) {
        m_transitionOverlay->setGeometry(m_stackedWidget->geometry());
    }
    if (m_galleryTransition && m_stackedWidget && !m_galleryTransition->isRunning()) {
        m_galleryTransition->setGeometry(m_stackedWidget->geometry());
    }
    if (m_gpuTransition && m_stackedWidget && m_gpuTransition->isRunning()) {
        m_gpuTransition->setGeometry(m_stackedWidget->geometry());
    }

    if (m_geometrySaveTimer && isVisible() && !isMinimized()) {
        m_geometrySaveTimer->start(350);
    }
}

void BaseSkin::closeEvent(QCloseEvent *event)
{
    flushPendingViewRotation();

    if (m_stackedWidget && m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->flushPendingEdits();
    }
    const bool hasViewPdfEdits = (m_stackedWidget && m_stackedWidget->currentIndex() == 2 && m_pdfViewer && m_pdfViewer->isModified());
    if ((m_isEditMode || hasViewPdfEdits) && !promptAndSaveIfModified()) {
        event->ignore();
        return;
    }

    if (m_geometrySaveTimer && m_geometrySaveTimer->isActive()) {
        m_geometrySaveTimer->stop();
    }
    saveWindowGeometry();

    // 1. Immediately stop media playback and cancel any background Folder Studio scans
    if (m_mediaViewer) {
        m_mediaViewer->stop();
    }
    if (m_folderViewer && m_folderViewer->isEditMode()) {
        m_folderViewer->setEditMode(false);
    }

    QMainWindow::closeEvent(event);
    if (!event->isAccepted()) return;

    QSettings settings("Bubez", "BubezView");
    int keepAliveMin = settings.value("background_keep_alive_minutes", 0).toInt();

    if (keepAliveMin != 0) {
        // Always clear active Zoom & Pan mode, release all open viewer file handles/workers,
        // and drop stale folder/RAM caches before hiding to standby so removable drives can be
        // safely unmounted and reopening always shows fresh content.
        toggleZoomTool(false);
        PreloadCacheManager::instance().clear();
        m_siblingFiles.clear();
        m_currentIndex = -1;
        if (m_mediaViewer) {
            m_mediaViewer->clear();
        }
        if (m_pdfViewer) {
            m_pdfViewer->clear();
        }
        if (m_archiveViewer) {
            m_archiveViewer->clear();
        }
        if (m_officeViewer) {
            m_officeViewer->clear();
        }
        if (m_imageViewer) {
            m_imageViewer->clear();
        }
        if (m_textViewer) {
            m_textViewer->clear();
        }
        if (m_folderViewer) {
            m_folderViewer->clear();
        }
        event->ignore();
        hide();
        m_isDaemonMode = true;

        if (keepAliveMin > 0) {
            if (!m_backgroundTimer) {
                m_backgroundTimer = new QTimer(this);
                m_backgroundTimer->setSingleShot(true);
                connect(m_backgroundTimer, &QTimer::timeout, this, []() {
                    qApp->quit();
                });
            }
            m_backgroundTimer->start(keepAliveMin * 60 * 1000);
        } else if (m_backgroundTimer && m_backgroundTimer->isActive()) {
            m_backgroundTimer->stop();
        }
    } else {
        if (!m_isDaemonMode) {
            // Ensure process exits completely and does not leave zombie background processes
            qApp->quit();
        }
    }
}

void BaseSkin::saveWindowGeometry()
{
    // Do not save geometry while window is minimized
    if (isMinimized()) {
        return;
    }

    // Do not overwrite normal preview geometry when temporarily in edit mode or page organizer
    if (m_isEditMode || (m_pdfViewer && m_pdfViewer->isPageGridOrganizerActive())) {
        return;
    }

    QSettings settings("Bubez", "BubezView");
    if (!settings.value("remember_geometry", false).toBool()) {
        return;
    }

    // Save full Qt geometry state (preserves screen position on X11, maximized state, etc.)
    settings.setValue("window/geometry", saveGeometry());

    // Also persist width & height separately to ensure accurate window dimensions on Wayland compositors
    const QRect r = (isMaximized() || isFullScreen()) ? normalGeometry() : geometry();
    if (r.isValid() && r.width() >= 320 && r.height() >= 240) {
        settings.setValue("window/width", r.width());
        settings.setValue("window/height", r.height());
    }
    settings.sync();
}

void BaseSkin::restoreWindowGeometry()
{
    // Default initial preview dimensions (compact Quick Look style)
    const QSize defaultSize(780, 540);

    QSettings settings("Bubez", "BubezView");
    const bool remember = settings.value("remember_geometry", false).toBool();

    bool restored = false;
    if (remember) {
        if (settings.contains("window/geometry")) {
            const QByteArray geom = settings.value("window/geometry").toByteArray();
            if (!geom.isEmpty() && restoreGeometry(geom)) {
                restored = true;
            }
        }

        // On Wayland compositors or if restoreGeometry didn't apply sizing, enforce saved width and height
        if (settings.contains("window/width") && settings.contains("window/height")) {
            int w = settings.value("window/width").toInt();
            int h = settings.value("window/height").toInt();
            if (w >= 320 && h >= 240) {
                resize(w, h);
                restored = true;
            }
        }
    }

    if (!restored) {
        resize(defaultSize);
    }

    // In preview mode, ensure window starts in normal compact mode (not maximized or fullscreen)
    if (!m_isEditMode && (isMaximized() || isFullScreen())) {
        showNormal();
    }

    // Screen boundary safety: ensure window fits within the active screen geometry
    QScreen *targetScreen = screen();
    if (!targetScreen) {
        targetScreen = QGuiApplication::primaryScreen();
    }
    if (targetScreen) {
        const QRect avail = targetScreen->availableGeometry();
        if (avail.isValid() && avail.width() > 0 && avail.height() > 0) {
            int maxW = avail.width();
            int maxH = avail.height();
            int targetW = qMin(width(), maxW);
            int targetH = qMin(height(), maxH);
            if (targetW != width() || targetH != height()) {
                resize(targetW, targetH);
            }

            // Center on screen if newly launched or if outside visible screen bounds
            if (!restored || !avail.intersects(frameGeometry())) {
                move(avail.center().x() - width() / 2, avail.center().y() - height() / 2);
            }
        }
    }
}


QString BaseSkin::currentShareFilePath() const
{
    if (m_currentCategory == FileCategory::Folder && m_folderViewer) {
        QString sel = m_folderViewer->selectedFilePath();
        if (!sel.isEmpty() && QFile::exists(sel)) {
            return sel;
        }
    }
    return m_currentFilePath;
}

void BaseSkin::showShareDialog()
{
    const QString path = currentShareFilePath();
    if (path.isEmpty()) return;

    const bool isFolder = QFileInfo(path).isDir();
    const FileCategory cat = m_currentCategory;
    const bool isPaged = !isFolder && (cat == FileCategory::Pdf || cat == FileCategory::Office);

    auto imageProvider = [this, cat, isFolder]() -> QImage {
        if (isFolder) return QImage();
        if (cat == FileCategory::Image && m_imageViewer) {
            return m_imageViewer->originalImage();
        }
        if (cat == FileCategory::Pdf && m_pdfViewer) {
            return m_pdfViewer->renderPageForOcr(m_pdfViewer->currentPage(), 200);
        }
        if (cat == FileCategory::Office && m_officeViewer && m_officeViewer->pdfViewer()) {
            IPdfViewer *ovPdf = m_officeViewer->pdfViewer();
            return ovPdf->renderPageForOcr(ovPdf->currentPage(), 200);
        }
        return QImage();
    };

    ShareDialog dlg(path, this, imageProvider, isPaged);
    dlg.exec();
}

void BaseSkin::openSettings()
{
    SettingsDialog dlg(this, SettingsDialog::TabIndex::DesktopIntegration);
    connect(&dlg, &SettingsDialog::themeChanged, this, &BaseSkin::applyCurrentTheme);
    dlg.exec();
}

void BaseSkin::openAppearanceSettings()
{
    SettingsDialog dlg(this, SettingsDialog::TabIndex::Appearance);
    connect(&dlg, &SettingsDialog::themeChanged, this, &BaseSkin::applyCurrentTheme);
    if (dlg.exec() == QDialog::Accepted) {
        if (m_stackedWidget->currentIndex() == 5 && !m_currentFilePath.isEmpty()) {
            openFile(m_currentFilePath);
        }
    }
}

void BaseSkin::applyCurrentTheme()
{
    ThemeManager::applyTheme(qobject_cast<QApplication*>(QApplication::instance()), this);
    if (m_filmstrip) m_filmstrip->updateTheme();
    if (m_searchBar) m_searchBar->updateTheme();
    updateUnsupportedCardTheme();
    if (m_imageViewer) m_imageViewer->updateTheme();
    if (m_archiveViewer) m_archiveViewer->updateTheme();
    if (m_folderViewer) m_folderViewer->updateTheme();
    if (m_pdfViewer) m_pdfViewer->updateTheme();
    if (m_textViewer) m_textViewer->updateTheme();
    if (m_officeViewer) m_officeViewer->updateTheme();
    if (m_mediaViewer) m_mediaViewer->updateTheme();
}

void BaseSkin::updateUnsupportedCardTheme()
{
    if (!m_unsupportedCardFrame) return;
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isLight = ThemeManager::isLight(preset);
    const bool isZinc = (preset == ThemePreset::ZincGray);

    if (isLight) {
        m_unsupportedCardFrame->setStyleSheet("#unsupportedCard { background-color: rgba(255, 255, 255, 0.82); border: 1px solid rgba(15, 23, 42, 0.14); border-radius: 12px; padding: 24px; }");
        if (m_lblUnsupportedName) m_lblUnsupportedName->setStyleSheet("font-size: 16px; font-weight: bold; color: #0f172a;");
        if (m_lblUnsupportedDetails) m_lblUnsupportedDetails->setStyleSheet("font-size: 12px; color: #334155; line-height: 1.6; padding: 12px; background-color: rgba(241, 245, 249, 0.85); border-radius: 8px; border: 1px solid rgba(15, 23, 42, 0.10);");
        if (m_btnUnsupportedOpenWith) m_btnUnsupportedOpenWith->setStyleSheet("QPushButton { background-color: #0284c7; color: white; font-weight: bold; padding: 8px 16px; border-radius: 6px; font-size: 12px; border: none; } QPushButton:hover { background-color: #0369a1; }");
        if (m_btnUnsupportedHexDump) m_btnUnsupportedHexDump->setStyleSheet("QPushButton { background-color: rgba(15, 23, 42, 0.06); color: #1e293b; padding: 8px 16px; border-radius: 6px; font-size: 12px; border: 1px solid rgba(15, 23, 42, 0.16); } QPushButton:hover { background-color: rgba(15, 23, 42, 0.12); }");
    } else if (isZinc) {
        m_unsupportedCardFrame->setStyleSheet("#unsupportedCard { background-color: rgba(54, 55, 60, 0.85); border: 1px solid rgba(255, 255, 255, 0.16); border-radius: 12px; padding: 24px; }");
        if (m_lblUnsupportedName) m_lblUnsupportedName->setStyleSheet("font-size: 16px; font-weight: bold; color: #ffffff;");
        if (m_lblUnsupportedDetails) m_lblUnsupportedDetails->setStyleSheet("font-size: 12px; color: #e5e7eb; line-height: 1.6; padding: 12px; background-color: rgba(38, 39, 43, 0.80); border-radius: 8px; border: 1px solid rgba(255, 255, 255, 0.12);");
        if (m_btnUnsupportedOpenWith) m_btnUnsupportedOpenWith->setStyleSheet("QPushButton { background-color: #585960; color: white; font-weight: bold; padding: 8px 16px; border-radius: 6px; font-size: 12px; border: 1px solid rgba(255, 255, 255, 0.25); } QPushButton:hover { background-color: #6b6c74; }");
        if (m_btnUnsupportedHexDump) m_btnUnsupportedHexDump->setStyleSheet("QPushButton { background-color: rgba(255, 255, 255, 0.08); color: #f3f4f6; padding: 8px 16px; border-radius: 6px; font-size: 12px; border: 1px solid rgba(255, 255, 255, 0.16); } QPushButton:hover { background-color: rgba(255, 255, 255, 0.16); color: white; }");
    } else {
        m_unsupportedCardFrame->setStyleSheet("#unsupportedCard { background-color: rgba(30, 41, 59, 0.7); border: 1px solid rgba(148, 163, 184, 0.25); border-radius: 12px; padding: 24px; }");
        if (m_lblUnsupportedName) m_lblUnsupportedName->setStyleSheet("font-size: 16px; font-weight: bold; color: #f8fafc;");
        if (m_lblUnsupportedDetails) m_lblUnsupportedDetails->setStyleSheet("font-size: 12px; color: #cbd5e1; line-height: 1.6; padding: 12px; background-color: rgba(15, 23, 42, 0.5); border-radius: 8px; border: 1px solid rgba(148, 163, 184, 0.15);");
        if (m_btnUnsupportedOpenWith) m_btnUnsupportedOpenWith->setStyleSheet("QPushButton { background-color: #0284c7; color: white; font-weight: bold; padding: 8px 16px; border-radius: 6px; font-size: 12px; border: none; } QPushButton:hover { background-color: #0369a1; }");
        if (m_btnUnsupportedHexDump) m_btnUnsupportedHexDump->setStyleSheet("QPushButton { background-color: rgba(100, 116, 139, 0.25); color: #f1f5f9; padding: 8px 16px; border-radius: 6px; font-size: 12px; border: 1px solid rgba(100, 116, 139, 0.35); } QPushButton:hover { background-color: rgba(100, 116, 139, 0.4); color: white; }");
    }
}

QString BaseSkin::fileIndexText() const
{
    if (m_currentCategory == FileCategory::Folder) {
        return QString();
    }
    if (m_archiveIsolatedMode) {
        // On the archive list/grid itself or single-entry archives, disable Prev/Next header buttons
        if ((m_stackedWidget && m_stackedWidget->currentIndex() == 3) ||
            m_archiveEntries.size() <= 1 || m_archiveCurrentEntryIndex < 0) {
            return QString();
        }
        return QString("[%1/%2]").arg(m_archiveCurrentEntryIndex + 1).arg(m_archiveEntries.size());
    }
    if (m_siblingFiles.isEmpty() || m_currentIndex < 0) return QString();
    return QString("[%1/%2]").arg(m_currentIndex + 1).arg(m_siblingFiles.size());
}

/**
 * @brief Computes a standardized human-readable aspect ratio string from pixel dimensions.
 *
 * Checks exact integer ratios using std::gcd (standardizing 8:5 to industry-standard 16:10),
 * and matches close photography/cinematic display ratios (e.g. 16:9, 4:3, 3:2, 21:9)
 * within a small tolerance for slightly cropped images.
 *
 * @param w Width in pixels.
 * @param h Height in pixels.
 * @return Formatted aspect ratio string (e.g. "16:9", "4:3", "3:2"), or empty string if invalid.
 */
static QString formatAspectRatio(int w, int h)
{
    if (w <= 0 || h <= 0) {
        return QString();
    }

    // Check exact integer ratio via greatest common divisor
    const int g = std::gcd(w, h);
    const int rw = w / g;
    const int rh = h / g;

    // Check if directly reducible to standard small integer ratio (<= 25)
    if (rw <= 25 && rh <= 25) {
        // Standardize 8:5 to industry-standard 16:10 display ratio
        if (rw == 8 && rh == 5) return QStringLiteral("16:10");
        if (rw == 5 && rh == 8) return QStringLiteral("10:16");
        return QString("%1:%2").arg(rw).arg(rh);
    }

    // Handle common ultra-wide / cinema or slight sensor crop ratios
    const double ratio = static_cast<double>(w) / static_cast<double>(h);
    static const struct { double val; const char *name; } s_standards[] = {
        {1.0,           "1:1"},
        {4.0 / 3.0,     "4:3"},
        {3.0 / 4.0,     "3:4"},
        {3.0 / 2.0,     "3:2"},
        {2.0 / 3.0,     "2:3"},
        {16.0 / 9.0,    "16:9"},
        {9.0 / 16.0,    "9:16"},
        {16.0 / 10.0,   "16:10"},
        {10.0 / 16.0,   "10:16"},
        {5.0 / 4.0,     "5:4"},
        {4.0 / 5.0,     "4:5"},
        {64.0 / 27.0,   "21:9"},
        {27.0 / 64.0,   "9:21"},
        {43.0 / 18.0,   "21:9"},
        {18.0 / 43.0,   "9:21"}
    };

    for (const auto &stdRatio : s_standards) {
        if (std::abs(ratio - stdRatio.val) < 0.02) {
            return QString::fromLatin1(stdRatio.name);
        }
    }

    // Fallback: decimal ratio format (e.g. "2.35:1")
    return QString("%1:1").arg(ratio, 0, 'f', 2);
}

QString BaseSkin::fileInfoText() const
{
    if (m_currentFilePath.isEmpty()) return QString();
    QFileInfo info(m_currentFilePath);

    int idx = m_stackedWidget->currentIndex();
    if (idx == 0) { // Image
        QSize sz = m_imageViewer->imageSize();
        int zoomPercent = qRound(m_imageViewer->zoomFactor() * 100.0);
        int w = sz.width();
        int h = sz.height();

        QString dimStr;
        if (w > 0 && h > 0) {
            double mp = (static_cast<double>(w) * h) / 1000000.0;
            QString mpStr = (mp >= 0.1) ? QString("%1 MP").arg(mp, 0, 'f', 1) : QStringLiteral("<0.1 MP");
            QString aspectStr = formatAspectRatio(w, h);
            if (!aspectStr.isEmpty()) {
                dimStr = QString("%1x%2 px (%3 • %4)").arg(w).arg(h).arg(mpStr, aspectStr);
            } else {
                dimStr = QString("%1x%2 px (%3)").arg(w).arg(h).arg(mpStr);
            }
        } else {
            dimStr = QString("%1x%2 px").arg(w).arg(h);
        }

        return QString("%1 • %2 • %3%")
            .arg(dimStr)
            .arg(formatFileSize(info.size()))
            .arg(zoomPercent);
    } else if (idx == 1) { // Text
        return tr("%1 lines • %2 words • %3 characters • %4")
            .arg(m_textViewer->lineCount())
            .arg(m_textViewer->wordCount())
            .arg(m_textViewer->charCount())
            .arg(formatFileSize(info.size()));
    } else if (idx == 2) { // PDF
        int cur = m_pdfViewer->currentPage() + 1;
        int total = m_pdfViewer->pageCount();
        return tr("Page %1 of %2 • %3")
            .arg(cur).arg(total)
            .arg(formatFileSize(info.size()));
    } else if (idx == 3) { // Archive
        return tr("📦 %1 items • Uncompressed: %2 • Archive size: %3")
            .arg(m_archiveViewer->entryCount())
            .arg(formatFileSize(m_archiveViewer->totalUncompressedSize()))
            .arg(formatFileSize(info.size()));
    } else if (idx == 4) { // Media
        return tr("Media • %1").arg(formatFileSize(info.size()));
    } else if (idx == 5 && m_officeViewer) { // Office
        if (m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
            int cur = m_officeViewer->pdfViewer()->currentPage() + 1;
            int total = m_officeViewer->pdfViewer()->pageCount();
            return tr("Page %1 of %2 • %3 (LibreOffice HD)")
                .arg(cur).arg(total)
                .arg(formatFileSize(info.size()));
        } else {
            return tr("%1 estimated words • %2 (Fast C++ Viewer)")
                .arg(m_officeViewer->wordCount())
                .arg(formatFileSize(info.size()));
        }
    } else if (idx == 6) { // Folder
        return tr("📁 %1 items • %2")
            .arg(m_folderViewer->itemCount())
            .arg(formatFileSize(m_folderViewer->totalSize()));
    }
    return formatFileSize(info.size());
}

QString BaseSkin::formatFileSize(qint64 bytes) const
{
    if (bytes < 1024) return QString("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QString("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    if (bytes < 1024 * 1024 * 1024) return QString("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    return QString("%1 GB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

void BaseSkin::setEditMode(bool editMode)
{
    flushPendingViewRotation();

    // Stop any running gallery zoom transition and unhide cards before switching Edit Mode
    if (m_galleryTransition && m_galleryTransition->isRunning()) {
        m_galleryTransition->stop();
    }
    if (m_gpuTransition && (m_gpuTransition->isGalleryMorphRunning() || editMode)) {
        m_gpuTransition->stop();
    }
    if (m_folderViewer) {
        m_folderViewer->setCardHiddenForTransition(QString(), false);
    }

    if (editMode && m_currentCategory == FileCategory::Pdf) {
        if (!promotePdfViewerToStudio()) {
            return;
        }
    }
    if (editMode && m_currentCategory == FileCategory::Media) {
        const bool isAudio = (m_mediaViewer && m_mediaViewer->isAudioOnly());
        if (isAudio) {
            if (!promoteMediaViewerToStudio()) {
                return;
            }
        } else {
            // Video Edit Mode -> activate modular Video Studio (bubez_video.so)
            if (!PluginManager::instance().videoStudioPlugin()) {
                if (!PluginManager::instance().activateStudioModuleInteractive(QStringLiteral("video"), this)) {
                    return;
                }
            }
            // Ensure SystemMediaViewer hosts the Video Studio side panel cleanly
            auto *sysMv = ensureSystemMediaViewerActive(true);
            if (sysMv && !sysMv->hasVideoStudioWidget()) {
                if (auto *vidPlugin = PluginManager::instance().videoStudioPlugin()) {
                    sysMv->attachVideoStudioWidget(vidPlugin->createStudioWidget(sysMv));
                }
            }
        }
    }
    if (editMode && m_currentCategory == FileCategory::Folder) {
        if (!PluginManager::instance().folderStudioPlugin()) {
            if (!PluginManager::instance().activateStudioModuleInteractive(QStringLiteral("folder"), this)) {
                return;
            }
        }
    }
    if (editMode && m_currentCategory == FileCategory::Image) {
        if (!PluginManager::instance().imageStudioPlugin()) {
            if (!PluginManager::instance().activateStudioModuleInteractive(QStringLiteral("image"), this)) {
                return;
            }
        }
        if (m_imageViewer && !m_imageViewer->hasStudioWidget()) {
            if (auto *imgPlugin = PluginManager::instance().imageStudioPlugin()) {
                m_imageViewer->attachStudioWidget(imgPlugin->createStudioWidget(m_imageViewer));
            }
        }
    }

    m_isEditMode = editMode;
    if (!editMode) {
        m_returnToViewAfterSign = false;
        if (m_currentCategory == FileCategory::Pdf) {
            // Return to lightweight core PdfBaseViewer in View Mode (restoring links, HUD filmstrip, and AcroForm banner)
            ensureBasePdfViewerActive(true);
        }
    }
    // Propagate editMode=true only to the active category's viewer so inactive viewers
    // never show background studio panels or grab edit state
    if (m_imageViewer) {
        m_imageViewer->setEditMode(editMode && m_currentCategory == FileCategory::Image);
    }
    if (m_textViewer) {
        m_textViewer->setEditMode(editMode && m_currentCategory == FileCategory::Text);
    }
    if (m_pdfViewer) {
        m_pdfViewer->setEditMode(editMode && m_currentCategory == FileCategory::Pdf);
    }
    if (m_archiveViewer) {
        m_archiveViewer->setEditMode(editMode && m_currentCategory == FileCategory::Archive);
    }
    if (m_mediaViewer) {
        m_mediaViewer->setEditMode(editMode && m_currentCategory == FileCategory::Media);
    }
    if (m_officeViewer) {
        m_officeViewer->setEditMode(editMode && m_currentCategory == FileCategory::Office);
    }
    if (m_folderViewer) {
        m_folderViewer->setEditMode(editMode && m_currentCategory == FileCategory::Folder, m_returnToFolderStudio);
    }
}

void BaseSkin::handleEscapeAction()
{
    if (isZoomToolActive()) {
        toggleZoomTool(false);
        return;
    }
    if (m_pdfViewer && m_pdfViewer->isPageGridOrganizerActive()) {
        m_pdfViewer->hidePageGridOrganizer();
        return;
    }
    if (m_isEditMode) {
        setEditMode(false);
        return;
    }
    if (m_archiveIsolatedMode && !m_archiveOriginPath.isEmpty()) {
        if (m_stackedWidget && m_stackedWidget->currentIndex() != 3) {
            // Previewing an internal archive file: return instantaneously to the archive list
            returnToArchiveList();
        } else {
            // Already on the archive list in isolated mode: exit isolated archive mode
            exitArchiveMode();
        }
        return;
    }
    if (m_returnToFolderStudio && !m_returnStudioFolder.isEmpty() && QDir(m_returnStudioFolder).exists()) {
        returnToFolderStudio();
        return;
    }
    close();
}

void BaseSkin::keyPressEvent(QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_Escape:
        handleEscapeAction();
        event->accept();
        break;
    case Qt::Key_Q:
        if (m_isEditMode) {
            QMainWindow::keyPressEvent(event);
            return;
        }
        close();
        event->accept();
        break;
    case Qt::Key_Space:
        if (m_isEditMode) {
            QMainWindow::keyPressEvent(event);
            return;
        }
        // In macOS Quick Look preview mode, pressing Spacebar closes the preview
        close();
        event->accept();
        break;
    case Qt::Key_Right:
        if (m_isEditMode) {
            QMainWindow::keyPressEvent(event);
        } else {
            nextFile();
            event->accept();
        }
        break;
    case Qt::Key_Left:
        if (m_isEditMode) {
            QMainWindow::keyPressEvent(event);
        } else {
            prevFile();
            event->accept();
        }
        break;
    case Qt::Key_Down:
        if (m_isEditMode) {
            QMainWindow::keyPressEvent(event);
        } else {
            scrollCurrentView(1);
            event->accept();
        }
        break;
    case Qt::Key_Up:
        if (m_isEditMode) {
            QMainWindow::keyPressEvent(event);
        } else {
            scrollCurrentView(-1);
            event->accept();
        }
        break;
    case Qt::Key_Backspace:
        if (m_archiveIsolatedMode && !m_archiveOriginPath.isEmpty()) {
            if (m_stackedWidget && m_stackedWidget->currentIndex() != 3) {
                returnToArchiveList();
            } else if (m_archiveViewer && m_archiveViewer->navigateGridUp()) {
                // Navigated up one subfolder inside the archive grid view
            } else {
                exitArchiveMode();
            }
            event->accept();
            return;
        }
        if (m_stackedWidget->currentIndex() == 6) {
            m_folderViewer->goUpDirectory();
            event->accept();
            return;
        }
        break;
    case Qt::Key_Delete:
        if (!m_isEditMode || m_currentCategory != FileCategory::Text) {
            deleteCurrentFile();
            event->accept();
            return;
        }
        break;
    case Qt::Key_F11:
        toggleFullscreen();
        event->accept();
        break;
    case Qt::Key_F5:
        toggleSlideshow();
        event->accept();
        break;
    default:
        QMainWindow::keyPressEvent(event);
        break;
    }
}

bool BaseSkin::eventFilter(QObject *watched, QEvent *event)
{
    // In Edit mode, navigation shortcuts (Left/Right = previous/next file) must not
    // steal arrow keys from focused sliders or combo boxes (e.g. the equalizer bands).
    if (event->type() == QEvent::ShortcutOverride && m_isEditMode) {
        auto *w = qobject_cast<QWidget*>(watched);
        if (w && w->window() == this && (qobject_cast<QAbstractSlider*>(w) || qobject_cast<QComboBox*>(w))) {
            switch (static_cast<QKeyEvent*>(event)->key()) {
            case Qt::Key_Left:
            case Qt::Key_Right:
            case Qt::Key_Up:
            case Qt::Key_Down:
            case Qt::Key_Home:
            case Qt::Key_End:
            case Qt::Key_PageUp:
            case Qt::Key_PageDown:
                event->accept();
                break;
            default:
                break;
            }
        }
    }

    if (event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent*>(event);
        auto *widget = qobject_cast<QWidget*>(watched);

        // Only enforce preview rules on this window and its embedded viewers
        // (Never intercept events from separate modal/sub-dialogs, or when in Edit Mode)
        if (widget && widget->window() == this && !m_isEditMode) {
            // Never intercept typing or navigation within text input fields or search bars
            QWidget *w = widget;
            bool isInput = false;
            while (w) {
                if (qobject_cast<QLineEdit*>(w) ||
                    qobject_cast<QAbstractSpinBox*>(w) ||
                    (m_searchBar && (w == m_searchBar || m_searchBar->isAncestorOf(w)))) {
                    isInput = true;
                    break;
                }
                if (auto *te = qobject_cast<QTextEdit*>(w)) {
                    if (!te->isReadOnly()) {
                        isInput = true;
                        break;
                    }
                }
                if (auto *pte = qobject_cast<QPlainTextEdit*>(w)) {
                    if (!pte->isReadOnly()) {
                        isInput = true;
                        break;
                    }
                }
                w = w->parentWidget();
            }

            if (!isInput) {
                int key = keyEvent->key();
                const bool isFolderActive = (m_stackedWidget && m_stackedWidget->currentIndex() == 6);
                const bool isArchiveListActive = (m_stackedWidget && m_stackedWidget->currentIndex() == 3);

                switch (key) {
                case Qt::Key_Space:
                    if (!isFolderActive) {
                        close();
                        return true;
                    }
                    break;
                case Qt::Key_Escape:
                    handleEscapeAction();
                    return true;
                case Qt::Key_Right:
                    if (!isFolderActive && !(isArchiveListActive && m_archiveIsolatedMode)) {
                        nextFile();
                        return true;
                    }
                    break;
                case Qt::Key_Left:
                    if (!isFolderActive && !(isArchiveListActive && m_archiveIsolatedMode)) {
                        prevFile();
                        return true;
                    }
                    break;
                case Qt::Key_Down:
                    if (!isFolderActive && !isArchiveListActive) {
                        scrollCurrentView(1);
                        return true;
                    }
                    break;
                case Qt::Key_Up:
                    if (!isFolderActive && !isArchiveListActive) {
                        scrollCurrentView(-1);
                        return true;
                    }
                    break;
                default:
                    break;
                }
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void BaseSkin::scrollCurrentView(int direction)
{
    QWidget *curr = m_stackedWidget ? m_stackedWidget->currentWidget() : nullptr;
    if (!curr) return;

    auto doScroll = [direction](QScrollBar *vbar) -> bool {
        if (!vbar || vbar->maximum() <= 0) return false;
        int step = vbar->singleStep();
        if (step <= 0) step = 40;
        else step = qMax(40, step * 3);
        int oldVal = vbar->value();
        vbar->setValue(oldVal + direction * step);
        return vbar->value() != oldVal;
    };

    // 1. Current widget is directly a QAbstractScrollArea (e.g. TextViewer, ArchiveViewer)
    if (auto *scrollArea = qobject_cast<QAbstractScrollArea*>(curr)) {
        if (doScroll(scrollArea->verticalScrollBar())) {
            return;
        }
    }

    // 2. Search child QAbstractScrollArea widgets (e.g. ImageViewer, PdfViewer, OfficeViewer, FolderViewer)
    const auto scrollAreas = curr->findChildren<QAbstractScrollArea*>();
    for (auto *sa : scrollAreas) {
        if (sa->isVisible() && doScroll(sa->verticalScrollBar())) {
            return;
        }
    }

    // 3. Fallback: visible vertical QScrollBar children
    const auto scrollBars = curr->findChildren<QScrollBar*>();
    for (auto *bar : scrollBars) {
        if (bar->isVisible() && bar->orientation() == Qt::Vertical && doScroll(bar)) {
            return;
        }
    }

    // 4. Fallback for PDF viewer single-page mode or page transitions
    if (m_stackedWidget && m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        if (direction > 0) {
            m_pdfViewer->nextPage();
        } else {
            m_pdfViewer->prevPage();
        }
    }
}

void BaseSkin::scheduleViewRotationSave(int deltaStepsCW)
{
    if (m_currentFilePath.isEmpty() || !m_imageViewer) {
        return;
    }

    // Read-only formats (RAW, SVG, GIF): rotate in-memory only without touching disk or flagging dirty
    if (ExifParser::isReadOnlyImageFormat(m_currentFilePath)) {
        m_imageViewer->setModified(false);
        if (statusBar()) {
            statusBar()->showMessage(tr("Rotated in view (read-only format)"), 2000);
        }
        return;
    }

    if (!m_pendingViewRotationPath.isEmpty() && m_pendingViewRotationPath != m_currentFilePath) {
        flushPendingViewRotation();
    }

    m_pendingViewRotationPath = m_currentFilePath;
    m_pendingViewRotationSteps = ((m_pendingViewRotationSteps + deltaStepsCW) % 4 + 4) % 4;

    if (!m_viewRotationSaveTimer) {
        m_viewRotationSaveTimer = new QTimer(this);
        m_viewRotationSaveTimer->setSingleShot(true);
        connect(m_viewRotationSaveTimer, &QTimer::timeout, this, &BaseSkin::flushPendingViewRotation);
    }
    m_viewRotationSaveTimer->start(700);
}

void BaseSkin::flushPendingViewRotation()
{
    if (m_viewRotationSaveTimer && m_viewRotationSaveTimer->isActive()) {
        m_viewRotationSaveTimer->stop();
    }

    const QString targetPath = m_pendingViewRotationPath;
    const int steps = ((m_pendingViewRotationSteps % 4) + 4) % 4;
    m_pendingViewRotationPath.clear();
    m_pendingViewRotationSteps = 0;

    if (targetPath.isEmpty()) {
        return;
    }

    // Full 360-degree rotation or undone back to original: no disk write needed
    if (steps == 0) {
        if (m_imageViewer && targetPath == m_currentFilePath) {
            m_imageViewer->setModified(false);
            updateWindowTitle();
            updateStatusBar();
        }
        return;
    }

    // Lossless EXIF Orientation update for JPEG/WebP photos (pixels are never re-encoded)
    if (ExifParser::isPhotoExifFormat(targetPath)) {
        if (ExifParser::rotateLosslessExif(targetPath, steps)) {
            if (m_imageViewer && targetPath == m_currentFilePath) {
                m_imageViewer->setModified(false);
                PreloadCacheManager::instance().remove(targetPath);
                PreloadCacheManager::instance().insert(targetPath, m_imageViewer->originalImage());
                if (m_filmstrip) {
                    m_filmstrip->updateThumbnail(targetPath, m_imageViewer->originalImage());
                }
                if (m_folderViewer) {
                    m_folderViewer->updateThumbnail(targetPath, m_imageViewer->originalImage());
                }
                updateWindowTitle();
                updateStatusBar();
                if (statusBar()) {
                    statusBar()->showMessage(tr("Image rotated losslessly"), 2500);
                }
            }
            return;
        }
    }

    // Fallback for lossless pixel formats (PNG/BMP) or rare EXIF stubs without Orientation tag
    if (m_imageViewer && targetPath == m_currentFilePath) {
        saveCurrentImage(true);
    }
}

void BaseSkin::rotateCurrentRight()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->rotateClockwise();
        if (!m_isEditMode) {
            if (!ExifParser::isReadOnlyImageFormat(m_currentFilePath)) {
                m_viewRotationUndoSteps.append(1);
                m_viewRotationRedoSteps.clear();
            }
            scheduleViewRotationSave(1);
        }
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->rotateClockwise();
    }
    updateWindowTitle();
    updateStatusBar();
}

void BaseSkin::rotateCurrentLeft()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->rotateCounterClockwise();
        if (!m_isEditMode) {
            if (!ExifParser::isReadOnlyImageFormat(m_currentFilePath)) {
                m_viewRotationUndoSteps.append(-1);
                m_viewRotationRedoSteps.clear();
            }
            scheduleViewRotationSave(-1);
        }
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->rotateCounterClockwise();
    }
    updateWindowTitle();
    updateStatusBar();
}

void BaseSkin::flipCurrentHorizontal()
{
    if (!m_isEditMode) return;
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->flipHorizontal();
    }
    updateWindowTitle();
    updateStatusBar();
}

void BaseSkin::flipCurrentVertical()
{
    if (!m_isEditMode) return;
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->flipVertical();
    }
    updateWindowTitle();
    updateStatusBar();
}

void BaseSkin::openResizeImageDialog()
{
    if (!m_imageViewer || m_stackedWidget->currentIndex() != 0) return;
    const QImage &img = m_imageViewer->originalImage();
    if (img.isNull()) return;

    ImageResizeDialog dlg(img.width(), img.height(), this);
    if (dlg.exec() == QDialog::Accepted) {
        m_imageViewer->resizeImage(dlg.targetWidth(), dlg.targetHeight(), dlg.transformationMode());
        updateWindowTitle();
        updateStatusBar();
    }
}

void BaseSkin::togglePdfToc()
{
    if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->toggleTocSidebar();
    }
}

void BaseSkin::extractPdfImages(const QString &filePath)
{
    QString target = filePath;
    if (target.isEmpty()) {
        if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
            target = m_currentFilePath;
        } else if (m_stackedWidget->currentIndex() == 6 && m_folderViewer) {
            QString sel = m_folderViewer->selectedFilePath();
            if (!sel.isEmpty() && PluginManager::categorizeFile(sel) == FileCategory::Pdf) {
                target = sel;
            }
        }
    }
    if (target.isEmpty()) {
        target = m_currentFilePath;
    }
    if (target.isEmpty() || !QFile::exists(target)) return;

    PdfImageExtractDialog dlg(target, this);
    dlg.exec();
}

void BaseSkin::openPdfRepairDialog(const QString &filePath)
{
    QString target = filePath;
    if (target.isEmpty()) {
        if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
            target = m_currentFilePath;
        } else if (m_folderViewer) {
            QString sel = m_folderViewer->selectedFilePath();
            if (!sel.isEmpty() && PluginManager::categorizeFile(sel) == FileCategory::Pdf) {
                target = sel;
            }
        }
    }
    if (target.isEmpty() && m_currentCategory == FileCategory::Pdf) {
        target = m_currentFilePath;
    }
    if (target.isEmpty() || !QFile::exists(target)) return;

    PdfRepairDialog dlg(target, this);
    if (dlg.exec() == QDialog::Accepted) {
        QString repPath = dlg.repairedFilePath();
        if (!repPath.isEmpty() && QFile::exists(repPath)) {
            openFile(repPath);
        }
    }
}

void BaseSkin::openPdfPageOrganizer(const QString &filePath)
{
    QString target = filePath;
    if (target.isEmpty()) {
        if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
            target = m_currentFilePath;
        } else if (m_stackedWidget->currentIndex() == 6 && m_folderViewer) {
            QString sel = m_folderViewer->selectedFilePath();
            if (!sel.isEmpty() && PluginManager::categorizeFile(sel) == FileCategory::Pdf) {
                target = sel;
            }
        }
    }
    if (target.isEmpty() || !QFile::exists(target)) return;

    if (ensurePdfViewerCreated() && promotePdfViewerToStudio() && m_pdfViewer) {
        m_pdfViewer->openPageOrganizer(target, this);
    }
}



void BaseSkin::zoomInCurrent()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->zoomIn();
    } else if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        m_textViewer->zoomInText(1);
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->zoomIn();
    } else if (m_stackedWidget->currentIndex() == 5 && m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        m_officeViewer->pdfViewer()->zoomIn();
    }
}

void BaseSkin::zoomOutCurrent()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->zoomOut();
    } else if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        m_textViewer->zoomOutText(1);
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->zoomOut();
    } else if (m_stackedWidget->currentIndex() == 5 && m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        m_officeViewer->pdfViewer()->zoomOut();
    }
}

void BaseSkin::resetZoomCurrent()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->resetZoom();
    } else if (m_stackedWidget->currentIndex() == 1 && m_textViewer) {
        m_textViewer->resetTextZoom();
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->resetZoom();
    } else if (m_stackedWidget->currentIndex() == 5 && m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        m_officeViewer->pdfViewer()->resetZoom();
    }
}

void BaseSkin::fitCurrent()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->fitToWindow();
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->fitToWidth();
    } else if (m_stackedWidget->currentIndex() == 5 && m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        m_officeViewer->pdfViewer()->fitToWidth();
    }
}

void BaseSkin::fitWidthCurrent()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->fitToWindow();
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->fitToWidth();
    } else if (m_stackedWidget->currentIndex() == 5 && m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        m_officeViewer->pdfViewer()->fitToWidth();
    }
}

void BaseSkin::fitPageCurrent()
{
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        m_imageViewer->fitToWindow();
    } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        m_pdfViewer->fitToPage();
    } else if (m_stackedWidget->currentIndex() == 5 && m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        m_officeViewer->pdfViewer()->fitToPage();
    }
}

void BaseSkin::toggleZoomTool(bool active)
{
    if (m_pdfViewer) {
        m_pdfViewer->toggleZoomTool(active);
    }
    if (m_imageViewer) {
        m_imageViewer->setZoomToolActive(active);
    }
    if (m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        m_officeViewer->pdfViewer()->toggleZoomTool(active);
    }
    onZoomToolStateChanged(active);
}

bool BaseSkin::isZoomToolActive() const
{
    if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer) {
        return m_pdfViewer->isZoomToolActive();
    }
    if (m_stackedWidget->currentIndex() == 0 && m_imageViewer) {
        return m_imageViewer->isZoomToolActive();
    }
    if (m_stackedWidget->currentIndex() == 5 && m_officeViewer && m_officeViewer->isPdfMode() && m_officeViewer->pdfViewer()) {
        return m_officeViewer->pdfViewer()->isZoomToolActive();
    }
    return false;
}

void BaseSkin::nextImageFile()
{
    if (m_siblingFiles.size() <= 1 || m_currentIndex < 0) return;

    // Find next sibling file that is strictly an image
    int count = m_siblingFiles.size();
    for (int step = 1; step < count; ++step) {
        int nextIdx = (m_currentIndex + step) % count;
        if (PluginManager::categorizeFile(m_siblingFiles[nextIdx]) == FileCategory::Image) {
            startTransitionAnimation(true);
            m_currentIndex = nextIdx;
            openFile(m_siblingFiles[m_currentIndex]);
            return;
        }
    }
}

void BaseSkin::toggleSlideshow()
{
    // Photo Slideshow is strictly for images
    if (m_currentCategory != FileCategory::Image) {
        if (m_slideshowTimer && m_slideshowTimer->isActive()) {
            m_slideshowTimer->stop();
        }
        return;
    }

    if (!m_slideshowTimer) {
        m_slideshowTimer = new QTimer(this);
        connect(m_slideshowTimer, &QTimer::timeout, this, &BaseSkin::nextImageFile);
    }
    if (m_slideshowTimer->isActive()) {
        m_slideshowTimer->stop();
    } else {
        m_slideshowTimer->start(3000); // 3 seconds per photo
    }
}

bool BaseSkin::isSlideshowActive() const
{
    return m_slideshowTimer && m_slideshowTimer->isActive();
}

void BaseSkin::openCurrentFolderInGallery()
{
    // Categorically disallow switching to folder gallery when in Edit Mode
    if (m_isEditMode) {
        return;
    }

    if (m_currentFilePath.isEmpty()) return;

    // Toggle behavior: if already inside Folder Gallery, return to active file or selected item
    if (m_currentCategory == FileCategory::Folder) {
        QString targetPath;
        QStringList contextFiles;
        if (m_folderViewer) {
            contextFiles = m_folderViewer->visibleFilePaths();
            QString selected = m_folderViewer->selectedFilePath();
            if (!selected.isEmpty() && !QFileInfo(selected).isDir()) {
                targetPath = selected;
            }
        }
        if (targetPath.isEmpty() && !m_previousFilePathBeforeGallery.isEmpty() && QFileInfo::exists(m_previousFilePathBeforeGallery)) {
            const QString cleanPrev = QDir::cleanPath(QFileInfo(m_previousFilePathBeforeGallery).absoluteFilePath());
            if (!m_folderViewer || contextFiles.contains(cleanPrev)) {
                targetPath = m_previousFilePathBeforeGallery;
            }
        }
        if (targetPath.isEmpty() && !contextFiles.isEmpty()) {
            targetPath = contextFiles.first();
        }

        if (!targetPath.isEmpty()) {
            openFileFromGalleryWithZoom(targetPath, contextFiles);
            return;
        }
        return;
    }

    if (m_archiveIsolatedMode && !m_archiveOriginPath.isEmpty()) {
        // When isolated inside an archive, Gallery switches to the Folder-style Grid view
        // of the archive (or toggles between Grid and List view if already on the archive).
        if (m_stackedWidget && m_stackedWidget->currentIndex() != 3) {
            returnToArchiveList();
            if (m_archiveViewer) {
                m_archiveViewer->setGridViewMode(true);
            }
        } else if (m_archiveViewer) {
            m_archiveViewer->setGridViewMode(!m_archiveViewer->isGridViewMode());
        }
        return;
    }

    if (m_currentCategory == FileCategory::Archive && m_stackedWidget &&
        m_stackedWidget->currentIndex() == 3 && !m_archiveIsolatedMode && m_archiveViewer) {
        // Clicking Gallery while previewing an archive enters isolated Folder-style Grid view immediately
        m_archiveIsolatedMode = true;
        m_archiveOriginPath = m_currentFilePath;
        m_archiveEntries = m_archiveViewer->previewableEntries();
        m_archiveCurrentEntryIndex = -1;
        m_archiveViewer->setGridViewMode(true);
        if (m_filmstrip) {
            m_filmstrip->hide();
        }
        updateWindowTitle();
        onFileLoaded(m_currentFilePath, FileCategory::Archive);
        return;
    }

    if (m_returnToFolderStudio && !m_returnStudioFolder.isEmpty() && QDir(m_returnStudioFolder).exists()) {
        returnToFolderStudio();
        return;
    }

    m_previousFilePathBeforeGallery = m_currentFilePath;
    QString dir;
    if (!m_archiveOriginPath.isEmpty()) {
        dir = QFileInfo(m_archiveOriginPath).absolutePath();
    } else {
        QFileInfo fi(m_currentFilePath);
        dir = fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
    }

    returnToFolderWithZoom(dir, m_previousFilePathBeforeGallery);
}

void BaseSkin::returnToFolderStudio()
{
    const QString targetDir = m_returnStudioFolder;
    const int targetTool = m_returnStudioTool;
    m_returnToFolderStudio = false;
    m_returnStudioFolder.clear();
    m_scopedNavigationActive = false;

    if (targetDir.isEmpty() || !QDir(targetDir).exists()) {
        return;
    }

    // Fast path: if FolderViewer already has targetDir loaded in memory, switch back
    // instantaneously (just like returnToArchiveList) without re-reading the directory,
    // re-building gallery cards, or waiting on background thumbnail threads.
    if (m_folderViewer &&
        QDir::cleanPath(m_folderViewer->currentFolder()) == QDir::cleanPath(targetDir)) {
        flushPendingViewRotation();
        m_viewRotationUndoSteps.clear();
        m_viewRotationRedoSteps.clear();

        if (m_mediaViewer) {
            m_mediaViewer->stop();
        }
        if (m_isEditMode) {
            setEditMode(false);
        }
        if (m_searchBar && m_searchBar->isVisible()) {
            m_searchBar->hide();
        }
        if (m_filmstrip) {
            m_filmstrip->hide();
        }

        m_currentFilePath = QFileInfo(targetDir).absoluteFilePath();
        m_currentCategory = FileCategory::Folder;
        m_stackedWidget->setCurrentIndex(6);
        scanDirectory(m_currentFilePath);
        updateWindowTitle();
        onFileLoaded(m_currentFilePath, FileCategory::Folder);
        m_folderViewer->setStudioTool(targetTool);
        m_resumingStudioFromPreview = true;
        setEditMode(true);
        m_resumingStudioFromPreview = false;
        return;
    }

    openFile(targetDir);
    if (m_folderViewer) {
        m_folderViewer->setStudioTool(targetTool);
    }
    m_resumingStudioFromPreview = true;
    setEditMode(true);
    m_resumingStudioFromPreview = false;
}

void BaseSkin::openFileFromGalleryWithZoom(const QString &filePath, const QStringList &contextFiles)
{
    // Remember if we are launching preview from Folder Studio so Esc/Back returns right to the scan results
    const bool fromStudio = (m_folderViewer && m_folderViewer->isEditMode());
    if (fromStudio) {
        m_returnToFolderStudio = true;
        m_returnStudioFolder = m_folderViewer->currentFolder();
        m_returnStudioTool = m_folderViewer->activeStudioTool();
    } else {
        m_returnToFolderStudio = false;
        m_returnStudioFolder.clear();
    }

    // Apply scoped Prev/Next navigation list when provided (duplicate group, recovery list, or filtered gallery)
    // Use O(1) QSet deduplication and cleanPath to avoid O(N^2) / stat-storm UI freezes on large folders
    const QString absTarget = QDir::cleanPath(QFileInfo(filePath).absoluteFilePath());
    QStringList validContext;
    validContext.reserve(contextFiles.size());
    QSet<QString> seenContext;
    seenContext.reserve(contextFiles.size());
    for (const QString &p : contextFiles) {
        if (p.isEmpty()) continue;
        const QString abs = QDir::cleanPath(p);
        if (!seenContext.contains(abs)) {
            seenContext.insert(abs);
            validContext.append(abs);
        }
    }
    const int targetIdx = validContext.indexOf(absTarget);
    if (!validContext.isEmpty() && targetIdx >= 0) {
        m_siblingFiles = std::move(validContext);
        m_currentIndex = targetIdx;
        m_scopedNavigationActive = true;
    } else {
        m_scopedNavigationActive = false;
    }

    if (fromStudio || ThemeManager::currentTransition() == TransitionEffect::None ||
        (!m_galleryTransition && !useGpuTransitions()) || !m_folderViewer) {
        openFile(filePath);
        return;
    }

    if (m_animGroup && m_animGroup->state() == QAbstractAnimation::Running) {
        m_animGroup->stop();
        m_animGroup->clear();
    }
    if (m_transitionOverlay) m_transitionOverlay->resetOverlay();
    if (m_galleryTransition && m_galleryTransition->isRunning()) m_galleryTransition->stop();
    if (m_gpuTransition && m_gpuTransition->isRunning()) m_gpuTransition->stop();

    m_folderViewer->ensureThumbnailForPath(filePath);
    const QRect oldStackGeom = m_stackedWidget->geometry();
    QRect cardRect = m_folderViewer->cardRectForPath(filePath);
    QRect thumbRect = m_folderViewer->thumbnailRectForPath(filePath);
    const QPoint fvOffset = m_folderViewer->mapTo(m_stackedWidget, QPoint(0, 0));
    cardRect.translate(fvOffset);
    thumbRect.translate(fvOffset);

    const QPixmap galleryPix = m_stackedWidget->grab();
    const QRect stackLocal = m_stackedWidget->rect();
    const QPixmap cardThumb = copyLogicalRect(galleryPix, cardRect.intersected(stackLocal));
    const QPixmap thumbPix = copyLogicalRect(galleryPix, thumbRect.intersected(stackLocal));

    // Mask out the card slot directly on the captured pixmap instead of a second full-window grab()
    QRect fvViewportRect = m_folderViewer->galleryViewportRect();
    fvViewportRect.translate(fvOffset);
    const QColor galleryBg = m_folderViewer->canvasBackgroundColor();
    const QPixmap emptySlotGalleryPix = makeEmptySlotGalleryPixmap(galleryPix, cardRect, fvViewportRect.intersected(stackLocal), galleryBg);

    // Shield m_stackedWidget with the frozen gallery snapshot BEFORE openFile() so no intermediate
    // full-window viewer frame can ever be swapped to the screen before t=0.0 of the morph animation.
    const bool useGpu = useGpuTransitions();
    if (useGpu) {
        m_gpuTransition->holdFrozenFrame(galleryPix, oldStackGeom);
    } else if (m_galleryTransition) {
        m_galleryTransition->holdFrozenFrame(galleryPix, oldStackGeom);
    }

    openFile(filePath);

    // Synchronously activate layouts without processEvents() so child viewers receive ResizeEvents
    // and compute exact fit-to-window geometry without flushing an uncovered frame to the display.
    if (layout()) {
        layout()->activate();
    }
    if (m_centralContainer && m_centralContainer->layout()) {
        m_centralContainer->layout()->activate();
    }
    if (m_stackedWidget) {
        if (m_stackedWidget->layout()) {
            m_stackedWidget->layout()->activate();
        }
        if (QWidget *cur = m_stackedWidget->currentWidget()) {
            if (cur->layout()) {
                cur->layout()->activate();
            }
        }
    }

    const QRect newStackGeom = m_stackedWidget->geometry();
    const QPixmap viewerPix = m_stackedWidget->grab();
    const QPoint stackShift = oldStackGeom.topLeft() - newStackGeom.topLeft();
    cardRect.translate(stackShift);
    thumbRect.translate(stackShift);

    const QColor viewerBg = m_imageViewer ? m_imageViewer->canvasBackgroundColor() : palette().window().color();
    if (useGpu && useGpuTransitions()) {
        m_gpuTransition->startGalleryMorph(emptySlotGalleryPix, viewerPix, cardRect,
                                           GalleryZoomTransition::Direction::ZoomInToViewer, 220,
                                           cardThumb, thumbRect, thumbPix, m_stackedWidget->rect(),
                                           viewerBg, newStackGeom);
    } else if (m_galleryTransition) {
        if (m_gpuTransition) m_gpuTransition->stop();
        m_galleryTransition->setGeometry(newStackGeom);
        m_galleryTransition->start(emptySlotGalleryPix, viewerPix, cardRect,
                                   GalleryZoomTransition::Direction::ZoomInToViewer, 220,
                                   cardThumb, thumbRect, thumbPix, m_stackedWidget->rect(), viewerBg);
    }
}

void BaseSkin::returnToFolderWithZoom(const QString &dir, const QString &targetFilePath)
{
    if (ThemeManager::currentTransition() == TransitionEffect::None ||
        (!m_galleryTransition && !useGpuTransitions())) {
        openFile(dir);
        if (!targetFilePath.isEmpty() && m_folderViewer) {
            m_folderViewer->selectItemByPath(targetFilePath, true);
        }
        return;
    }

    if (m_animGroup && m_animGroup->state() == QAbstractAnimation::Running) {
        m_animGroup->stop();
        m_animGroup->clear();
    }
    if (m_transitionOverlay) m_transitionOverlay->resetOverlay();
    if (m_galleryTransition && m_galleryTransition->isRunning()) m_galleryTransition->stop();
    if (m_gpuTransition && m_gpuTransition->isRunning()) m_gpuTransition->stop();

    const QRect oldStackGeom = m_stackedWidget->geometry();
    const QPixmap viewerPix = m_stackedWidget->grab();

    // Shield m_stackedWidget with the frozen viewer snapshot BEFORE switching back to FolderViewer
    // so the full gallery never flashes for 1 frame before ZoomOutToGallery starts.
    const bool useGpu = useGpuTransitions();
    if (useGpu) {
        m_gpuTransition->holdFrozenFrame(viewerPix, oldStackGeom);
    } else if (m_galleryTransition) {
        m_galleryTransition->holdFrozenFrame(viewerPix, oldStackGeom);
    }

    openFile(dir);

    if (!m_folderViewer) {
        if (m_gpuTransition) m_gpuTransition->stop();
        if (m_galleryTransition) m_galleryTransition->stop();
        return;
    }

    if (layout()) {
        layout()->activate();
    }
    if (m_centralContainer && m_centralContainer->layout()) {
        m_centralContainer->layout()->activate();
    }
    if (m_stackedWidget && m_stackedWidget->layout()) {
        m_stackedWidget->layout()->activate();
    }
    if (m_folderViewer->layout()) {
        m_folderViewer->layout()->activate();
    }

    if (!targetFilePath.isEmpty()) {
        m_folderViewer->ensureThumbnailForPath(targetFilePath);
        m_folderViewer->selectItemByPath(targetFilePath, true);
    }
    // Single items layout pass after selection/scroll adjustment
    if (m_folderViewer->listWidget()) {
        m_folderViewer->listWidget()->doItemsLayout();
    }

    const QRect newStackGeom = m_stackedWidget->geometry();
    QRect cardRect = m_folderViewer->cardRectForPath(targetFilePath);
    QRect thumbRect = m_folderViewer->thumbnailRectForPath(targetFilePath);
    const QPoint fvOffset = m_folderViewer->mapTo(m_stackedWidget, QPoint(0, 0));
    cardRect.translate(fvOffset);
    thumbRect.translate(fvOffset);

    const QPixmap normalGalleryPix = m_stackedWidget->grab();
    const QRect stackLocal = m_stackedWidget->rect();
    const QPixmap cardThumb = copyLogicalRect(normalGalleryPix, cardRect.intersected(stackLocal));
    const QPixmap thumbPix = copyLogicalRect(normalGalleryPix, thumbRect.intersected(stackLocal));

    // Mask out the target slot directly on the captured pixmap instead of hiding & re-grabbing the whole gallery
    QRect fvViewportRect = m_folderViewer->galleryViewportRect();
    fvViewportRect.translate(fvOffset);
    const QColor galleryBg = m_folderViewer->canvasBackgroundColor();
    const QPixmap emptySlotGalleryPix = makeEmptySlotGalleryPixmap(normalGalleryPix, cardRect, fvViewportRect.intersected(stackLocal), galleryBg);

    const QRect viewerRectInOverlay(oldStackGeom.topLeft() - newStackGeom.topLeft(), oldStackGeom.size());

    if (useGpu && useGpuTransitions()) {
        m_gpuTransition->startGalleryMorph(viewerPix, emptySlotGalleryPix, cardRect,
                                           GalleryZoomTransition::Direction::ZoomOutToGallery, 220,
                                           cardThumb, thumbRect, thumbPix, viewerRectInOverlay,
                                           galleryBg, newStackGeom);
    } else if (m_galleryTransition) {
        if (m_gpuTransition) m_gpuTransition->stop();
        m_galleryTransition->setGeometry(newStackGeom);
        m_galleryTransition->start(viewerPix, emptySlotGalleryPix, cardRect,
                                   GalleryZoomTransition::Direction::ZoomOutToGallery, 220,
                                   cardThumb, thumbRect, thumbPix, viewerRectInOverlay, galleryBg);
    }
}

void BaseSkin::renameCurrentFolderItem()
{
    if (m_currentCategory != FileCategory::Folder || !m_folderViewer) return;
    QString selected = m_folderViewer->selectedFilePath();
    if (selected.isEmpty()) return;

    QFileInfo fi(selected);
    bool ok = false;
    QString newName = QInputDialog::getText(this, tr("Rename Item"), tr("New name:"), QLineEdit::Normal, fi.fileName(), &ok);
    if (ok && !newName.isEmpty() && newName != fi.fileName()) {
        QString newPath = fi.dir().filePath(newName);
        if (QFile::rename(selected, newPath)) {
            m_folderViewer->loadFolder(m_folderViewer->currentFolder(), true);
        } else {
            QMessageBox::warning(this, tr("Error"), tr("Unable to rename item."));
        }
    }
}

void BaseSkin::deleteCurrentFolderItem()
{
    if (m_currentCategory != FileCategory::Folder || !m_folderViewer) return;
    QString selected = m_folderViewer->selectedFilePath();
    if (selected.isEmpty()) return;

    QFileInfo fi(selected);
    auto res = QMessageBox::question(this, tr("Delete Item"), tr("Move '%1' to trash?").arg(fi.fileName()),
                                     QMessageBox::Yes | QMessageBox::No);
    if (res == QMessageBox::Yes) {
        if (QFile::moveToTrash(selected)) {
            m_folderViewer->loadFolder(m_folderViewer->currentFolder(), true);
        } else {
            QMessageBox::warning(this, tr("Error"), tr("Unable to move item to trash."));
        }
    }
}

void BaseSkin::createFolderInCurrentFolder()
{
    if (m_currentCategory != FileCategory::Folder || !m_folderViewer) return;
    QString currentDir = m_folderViewer->currentFolder();
    if (currentDir.isEmpty()) return;

    bool ok = false;
    QString name = QInputDialog::getText(this, tr("New Folder"), tr("Folder name:"), QLineEdit::Normal, tr("New Folder"), &ok);
    if (ok && !name.isEmpty()) {
        QDir dir(currentDir);
        if (dir.mkdir(name)) {
            m_folderViewer->loadFolder(currentDir, true);
        } else {
            QMessageBox::warning(this, tr("Error"), tr("Unable to create folder."));
        }
    }
}

void BaseSkin::openCreateArchiveDialog()
{
    ensureArchiveViewerCreated();
    if (!m_archiveViewer) {
        QMessageBox::information(this, tr("Create Archive"),
                                 tr("The Archive Engine plugin (libarchive) is not currently active."));
        return;
    }

    QString activeFile;
    QString activeFolder;
    if (m_currentCategory == FileCategory::Folder && m_folderViewer) {
        activeFolder = m_folderViewer->currentFolder();
        QString sel = m_folderViewer->selectedFilePath();
        if (!sel.isEmpty() && QFileInfo::exists(sel)) {
            if (QFileInfo(sel).isDir()) {
                activeFolder = sel;
            } else {
                activeFile = sel;
            }
        }
    } else if (!m_currentFilePath.isEmpty()) {
        QFileInfo fi(m_currentFilePath);
        if (fi.isDir()) {
            activeFolder = fi.absoluteFilePath();
        } else if (fi.isFile()) {
            activeFile = fi.absoluteFilePath();
            activeFolder = fi.absolutePath();
        }
    }

    bool sendLocalSend = false;
    bool openWhenDone = false;
    QString createdPath = m_archiveViewer->openCreateArchiveDialog(
        activeFile, activeFolder, this, &sendLocalSend, &openWhenDone
    );
    if (createdPath.isEmpty() || !QFile::exists(createdPath)) {
        return;
    }

    if (m_currentCategory == FileCategory::Folder && m_folderViewer && !m_folderViewer->currentFolder().isEmpty()) {
        m_folderViewer->loadFolder(m_folderViewer->currentFolder(), true);
    }

    if (sendLocalSend) {
        ShareManager::shareLocalSend(createdPath, this);
    }

    if (openWhenDone) {
        openFile(createdPath);
    }
}

void BaseSkin::addFilesToCurrentArchive()
{
    if (m_currentCategory == FileCategory::Archive && m_archiveViewer) {
        m_archiveViewer->addFilesToArchive();
    }
}

void BaseSkin::addFolderToCurrentArchive()
{
    if (m_currentCategory == FileCategory::Archive && m_archiveViewer) {
        m_archiveViewer->addFolderToArchive();
    }
}

void BaseSkin::removeSelectedFromCurrentArchive()
{
    if (m_currentCategory == FileCategory::Archive && m_archiveViewer) {
        m_archiveViewer->removeSelectedFromArchive();
    }
}

void BaseSkin::showAboutDialog()
{
    QMessageBox aboutBox(this);
    aboutBox.setWindowTitle(tr("About BubezView"));
    aboutBox.setTextFormat(Qt::RichText);
    aboutBox.setIconPixmap(QIcon::fromTheme("bubezview", windowIcon()).pixmap(64, 64));
    const bool isDev = (QCoreApplication::applicationDirPath().contains("build_deb") ||
                        QCoreApplication::applicationDirPath().contains("Progetti/BubezView"));
    aboutBox.setText(
        QString("<h3>BubezView v%1%2</h3>").arg(QApplication::applicationVersion(), isDev ? (QStringLiteral(" <span style='color: #38bdf8;'>[") + tr("Dev Build") + QStringLiteral("]</span>")) : QString()) +
        "<p><b>" + tr("Native C++ / Qt6 Universal Viewer for Linux") + "</b>" +
        (isDev ? ("<br><small style='color: #a855f7;'>" + tr("Path:") + " " + QCoreApplication::applicationFilePath() + "</small>") : QString()) + "</p>"
        "<p>" + tr("Developed by <b>Davide (Bubez)</b>.<br>Designed to be ultra-fast, responsive, and well integrated into the Linux desktop ecosystem.") + "</p>"
        "<hr>"
        "<p><b>" + tr("Active engines and libraries:") + "</b><br>"
        "• <b>Qt 6.11</b> — " + tr("Core, Widgets, Network, PrintSupport") + "<br>"
        "• <b>Poppler-Qt6</b> — " + tr("Ultra-HD PDF vector rendering") + "<br>"
        "• <b>LibArchive</b> — " + tr("ZIP, 7Z, TAR, RAR, ISO archive manager") + "<br>"
        "• <b>LibRevenge / LibreOffice</b> — " + tr("Office document processing and conversion") + "<br>"
        "• <b>libmpv</b> — " + tr("Studio audio and hardware GPU video playback") + "<br>"
        "• <b>LibQrencode</b> — " + tr("Instant Wi-Fi / local network sharing") + "</p>"
        "<p><small>" + tr("© 2026 Davide / Bubez — Released under Open Source license.") + "</small></p>"
    );
    aboutBox.setStandardButtons(QMessageBox::Ok);
    aboutBox.exec();
}

void BaseSkin::showShortcutsDialog()
{
    FramelessDialog dlg(this);
    dlg.setWindowTitle(tr("Keyboard Shortcuts — BubezView"));
    dlg.resize(580, 560);
    QVBoxLayout *lay = dlg.contentLayout();
    lay->setContentsMargins(16, 12, 16, 16);
    lay->setSpacing(10);

    QLabel *title = new QLabel("<b>" + tr("Keyboard Shortcuts Guide") + "</b>", &dlg);
    title->setStyleSheet("font-size: 15px;");
    lay->addWidget(title);

    QLineEdit *searchEdit = new QLineEdit(&dlg);
    searchEdit->setPlaceholderText(tr("Search shortcut or action..."));
    searchEdit->setClearButtonEnabled(true);
    lay->addWidget(searchEdit);

    struct ShortcutRow { QString category; QString action; QString key; };
    const std::vector<ShortcutRow> rows = {
        // Navigation
        {tr("Navigation"), tr("Previous File"), tr("Left / Backspace")},
        {tr("Navigation"), tr("Next File"), tr("Right / Space")},
        {tr("Navigation"), tr("Previous Page (PDF)"), tr("Page Up (or Wheel Up at top)")},
        {tr("Navigation"), tr("Next Page (PDF)"), tr("Page Down (or Wheel Down at bottom)")},
        {tr("Navigation"), tr("Folder Gallery View"), "Alt+Up"},

        // View & Zoom
        {tr("View"), tr("Toggle Fullscreen"), "F11"},
        {tr("View"), tr("Photo Slideshow"), "F5"},
        {tr("View"), tr("Zoom In"), tr("Ctrl++ (or Ctrl+Wheel Up)")},
        {tr("View"), tr("Zoom Out"), tr("Ctrl+- (or Ctrl+Wheel Down)")},
        {tr("View"), tr("Zoom 100% (Original Size)"), "Ctrl+0"},
        {tr("View"), tr("Fit to Window"), "Ctrl+9"},
        {tr("View"), tr("Thumbnail Strip (Filmstrip)"), "F4"},
        {tr("View"), tr("Document Outline (TOC)"), "F3"},
        {tr("View"), tr("File Metadata & Properties"), "Ctrl+I / I"},
        {tr("View"), tr("Show / Hide Menu Bar"), "Ctrl+M"},
        {tr("View"), tr("Show / Hide Toolbar"), "Ctrl+T"},

        // File & Clipboard
        {tr("File"), tr("Open File..."), "Ctrl+O"},
        {tr("File"), tr("Open Folder..."), "Ctrl+Shift+O / Ctrl+G"},
        {tr("File"), tr("Open with Default Application"), "Ctrl+Return"},
        {tr("File"), tr("Save Changes"), "Ctrl+S"},
        {tr("File"), tr("Save Copy As..."), "Ctrl+Shift+S"},
        {tr("File"), tr("Export As..."), "Ctrl+E"},
        {tr("File"), tr("Print Document"), "Ctrl+P"},
        {tr("File"), tr("Copy Content / Text"), "Ctrl+C"},
        {tr("File"), tr("Copy File Path"), "Ctrl+Shift+C"},
        {tr("File"), tr("Cut Text"), "Ctrl+X"},
        {tr("File"), tr("Paste Text"), "Ctrl+V"},
        {tr("File"), tr("Move to Trash"), "Delete"},
        {tr("File"), tr("Rename Item (Folder)"), "F2"},
        {tr("File"), tr("Create New Folder"), "F7"},
        {tr("File"), tr("Exit Application"), "Ctrl+Q"},

        // Transformations
        {tr("Transform"), tr("Rotate 90° Clockwise"), "R"},
        {tr("Transform"), tr("Rotate 90° Counterclockwise"), "L"},
        {tr("Transform"), tr("Flip Horizontally"), "H"},
        {tr("Transform"), tr("Flip Vertically"), "V"},

        // Tools & Media
        {tr("Tools"), tr("Find in Document"), "Ctrl+F"},
        {tr("Tools"), tr("Undo"), "Ctrl+Z"},
        {tr("Tools"), tr("Redo"), "Ctrl+Y"},
        {tr("Tools"), tr("Trim Audio Clip"), "Ctrl+Shift+T"},
        {tr("Tools"), tr("Play / Pause Media"), tr("Space")},

        // Text & Code
        {tr("Text"), tr("Toggle Text Editing"), "F4"},
        {tr("Text"), tr("Find and Replace"), "Ctrl+H"},
        {tr("Text"), tr("Toggle Word Wrap"), "Alt+Z"},
        {tr("Text"), tr("Toggle Line Numbers"), "F8"},
        {tr("Text"), tr("Toggle Syntax Highlighting"), "F9"},

        // PDF Tools
        {tr("PDF"), tr("PDF Tools Hub"), "Ctrl+Shift+M"},
        {tr("PDF"), tr("Text Highlighter"), "Ctrl+Shift+H"},
        {tr("PDF"), tr("Insert Blank Page"), "Ctrl+Shift+N"},
        {tr("PDF"), tr("Snapshot / Area Select"), "Ctrl+Shift+A"},

        {tr("Help"), tr("Keyboard Shortcuts Guide"), "F1"}
    };

    QTableWidget *table = new QTableWidget(static_cast<int>(rows.size()), 3, &dlg);
    table->setHorizontalHeaderLabels(QStringList() << tr("Category") << tr("Action") << tr("Shortcut"));
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->verticalHeader()->setVisible(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);

    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        QTableWidgetItem *catItem = new QTableWidgetItem(rows[r].category);
        catItem->setForeground(QBrush(QColor(130, 140, 155)));
        table->setItem(r, 0, catItem);

        table->setItem(r, 1, new QTableWidgetItem(rows[r].action));

        QTableWidgetItem *keyItem = new QTableWidgetItem(rows[r].key);
        keyItem->setTextAlignment(Qt::AlignCenter);
        table->setItem(r, 2, keyItem);
    }
    lay->addWidget(table);

    connect(searchEdit, &QLineEdit::textChanged, [table, rows](const QString &text) {
        QString q = text.trimmed();
        for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
            bool match = q.isEmpty()
                      || rows[r].category.contains(q, Qt::CaseInsensitive)
                      || rows[r].action.contains(q, Qt::CaseInsensitive)
                      || rows[r].key.contains(q, Qt::CaseInsensitive);
            table->setRowHidden(r, !match);
        }
    });

    QHBoxLayout *btnLay = new QHBoxLayout();
    btnLay->addStretch();
    QPushButton *btnClose = new QPushButton(tr("Close"), &dlg);
    btnClose->setDefault(true);
    connect(btnClose, &QPushButton::clicked, &dlg, &QDialog::accept);
    btnLay->addWidget(btnClose);
    lay->addLayout(btnLay);

    dlg.exec();
}

void BaseSkin::checkForUpdates()
{
    UpdateManager &mgr = UpdateManager::instance();

    // Disconnect any previous temporary slots
    disconnect(&mgr, &UpdateManager::updateAvailable, this, nullptr);
    disconnect(&mgr, &UpdateManager::alreadyUpToDate, this, nullptr);
    disconnect(&mgr, &UpdateManager::checkFailed, this, nullptr);

    connect(&mgr, &UpdateManager::updateAvailable, this, [this](const ReleaseInfo &info) {
        UpdateDialog dlg(info, this);
        dlg.exec();
    });

    connect(&mgr, &UpdateManager::alreadyUpToDate, this, [this, &mgr]() {
        QMessageBox::information(
            this,
            tr("Check for Updates"),
            "<h3>" + tr("✅ BubezView is up to date!") + "</h3>"
            "<p>" + tr("Installed version: <b>v%1 (Native C++)</b>").arg(mgr.currentVersion()) + "</p>"
            "<p>" + tr("There are no updates available at this time.") + "</p>"
        );
    });

    connect(&mgr, &UpdateManager::checkFailed, this, [this](const QString &err) {
        QMessageBox::warning(
            this,
            tr("Check for Updates"),
            tr("Could not check for updates: %1").arg(err)
        );
    });

    mgr.checkForUpdates(false);
}

void BaseSkin::toggleFilmstrip()
{
    setFilmstripVisible(!m_filmstripWanted);
}

void BaseSkin::setFilmstripVisible(bool visible)
{
    m_filmstripWanted = visible;
    QSettings settings("Bubez", "BubezView");
    settings.setValue("ui/filmstrip", visible);

    if (m_currentCategory != FileCategory::Folder && m_filmstripWanted && !m_siblingFiles.isEmpty()) {
        m_filmstrip->setFiles(m_siblingFiles, m_currentIndex);
        m_filmstrip->show();
    } else {
        m_filmstrip->hide();
    }
}

bool BaseSkin::isFilmstripVisible() const
{
    return m_filmstripWanted;
}

void BaseSkin::contextMenuEvent(QContextMenuEvent *event)
{
    showContextMenuAt(event->globalPos());
}

void BaseSkin::showContextMenuAt(const QPoint &globalPos)
{
    QString targetPath = currentShareFilePath();
    if (targetPath.isEmpty()) {
        targetPath = m_currentFilePath;
    }
    if (targetPath.isEmpty()) {
        return;
    }

    FileCategory activeCategory = m_currentCategory;
    if (m_currentCategory == FileCategory::Folder && !targetPath.isEmpty() && targetPath != m_currentFilePath) {
        activeCategory = PluginManager::categorizeFile(targetPath);
    }
    bool isFolder = (m_currentCategory == FileCategory::Folder && (targetPath == m_currentFilePath || QFileInfo(targetPath).isDir()));

    QMenu menu(this);
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    if (preset == ThemePreset::ZincGray) {
        menu.setStyleSheet(
            "QMenu {"
            "   background-color: #343539;"
            "   color: #ffffff;"
            "   border: 1px solid rgba(255, 255, 255, 0.16);"
            "   border-radius: 8px;"
            "   padding: 4px 0px;"
            "}"
            "QMenu::item {"
            "   padding: 6px 24px 6px 12px;"
            "}"
            "QMenu::item:selected {"
            "   background-color: #585960;"
            "   color: #ffffff;"
            "}"
            "QMenu::separator {"
            "   height: 1px;"
            "   background: rgba(255, 255, 255, 0.14);"
            "   margin: 4px 8px;"
            "}"
        );
    } else if (ThemeManager::isDark(preset)) {
        menu.setStyleSheet(
            "QMenu {"
            "   background-color: #21252b;"
            "   color: #e2e8f0;"
            "   border: 1px solid #3e4451;"
            "   border-radius: 6px;"
            "   padding: 4px 0px;"
            "}"
            "QMenu::item {"
            "   padding: 6px 24px 6px 12px;"
            "}"
            "QMenu::item:selected {"
            "   background-color: #38bdf8;"
            "   color: #ffffff;"
            "}"
            "QMenu::separator {"
            "   height: 1px;"
            "   background: #3e4451;"
            "   margin: 4px 8px;"
            "}"
        );
    } else {
        menu.setStyleSheet(
            "QMenu {"
            "   background-color: #ffffff;"
            "   color: #1d1d1f;"
            "   border: 1px solid #d2d2d7;"
            "   border-radius: 6px;"
            "   padding: 4px 0px;"
            "}"
            "QMenu::item {"
            "   padding: 6px 24px 6px 12px;"
            "}"
            "QMenu::item:selected {"
            "   background-color: #007aff;"
            "   color: #ffffff;"
            "}"
            "QMenu::separator {"
            "   height: 1px;"
            "   background: #e5e5ea;"
            "   margin: 4px 8px;"
            "}"
        );
    }

    // If browsing in folder view and a file card is selected, add direct Open action
    if (m_currentCategory == FileCategory::Folder && !isFolder && !targetPath.isEmpty()) {
        menu.addAction(QIcon::fromTheme("document-open"), tr("Open"), this, [this, targetPath]() {
            openFile(targetPath);
        });
        menu.addSeparator();
    }

    // 1. Standard actions: Copy (only for active file viewers, not Folder view)
    if (m_currentCategory != FileCategory::Folder) {
        QAction *actCopy = menu.addAction(QIcon::fromTheme("edit-copy"), tr("Copy"), this, &BaseSkin::copyToClipboard);
        actCopy->setShortcut(QKeySequence("Ctrl+C"));
        menu.addSeparator();
    }

    // In Folder Edit Mode (Folder Studio), gallery-level Share/Compress/Show Folders actions are not applicable
    if (m_isEditMode && m_currentCategory == FileCategory::Folder) {
        return;
    }

    // 2. Share submenu

    QMenu *menuShare = menu.addMenu(QIcon::fromTheme("document-share"), tr("Share"));
    QAction *actCopyPath = menuShare->addAction(QIcon::fromTheme("edit-copy-path"), tr("Copy File Path"), this, [targetPath]() {
        QApplication::clipboard()->setText(targetPath);
    });
    actCopyPath->setShortcut(QKeySequence("Ctrl+Shift+C"));
    menuShare->addSeparator();

    if (m_currentCategory != FileCategory::Folder) {
        QMenu *menuOpenWithApp = menuShare->addMenu(QIcon::fromTheme("system-run"), tr("Share with Application..."));
        QList<AppInfo> apps = AppLauncher::getAssociatedApps(targetPath);
        if (!apps.isEmpty()) {
            for (const AppInfo &app : apps) {
                QIcon icon = app.iconName.isEmpty() ? QIcon::fromTheme("application-x-executable") : QIcon::fromTheme(app.iconName);
                menuOpenWithApp->addAction(icon, app.name, this, [targetPath, app]() {
                    AppLauncher::launchApp(app, targetPath);
                });
            }
            menuOpenWithApp->addSeparator();
        }
        menuOpenWithApp->addAction(QIcon::fromTheme("applications-other"), tr("Other Application..."), this, &BaseSkin::openWithOther);
        menuShare->addSeparator();
    }

    ShareManager shareMgr(this, [targetPath]() { return targetPath; });
    shareMgr.setImageProvider([this, activeCategory, isFolder]() -> QImage {
        if (isFolder) return QImage();
        if (activeCategory == FileCategory::Image && m_imageViewer) {
            return m_imageViewer->originalImage();
        }
        if (activeCategory == FileCategory::Pdf && m_pdfViewer) {
            return m_pdfViewer->renderPageForOcr(m_pdfViewer->currentPage(), 200);
        }
        if (activeCategory == FileCategory::Office && m_officeViewer && m_officeViewer->pdfViewer()) {
            IPdfViewer *ovPdf = m_officeViewer->pdfViewer();
            return ovPdf->renderPageForOcr(ovPdf->currentPage(), 200);
        }
        return QImage();
    }, !isFolder && (activeCategory == FileCategory::Pdf || activeCategory == FileCategory::Office));
    shareMgr.populateMenu(menuShare);

    if (m_currentCategory == FileCategory::Folder) {
        menu.addAction(QIcon::fromTheme("package-x-generic"), tr("Compress / Create Archive..."), this, &BaseSkin::openCreateArchiveDialog);
    }

    if (m_currentCategory == FileCategory::Folder && m_folderViewer) {
        QAction *actShowFolders = menu.addAction(tr("Show Folders"));
        actShowFolders->setCheckable(true);
        actShowFolders->setChecked(m_folderViewer->showFolders());
        connect(actShowFolders, &QAction::toggled, m_folderViewer, &FolderViewer::setShowFolders);
    }

    menu.addSeparator();

    // 3. Category Specific Actions
    if (activeCategory == FileCategory::Image && !isFolder) {
        if (m_currentCategory != FileCategory::Folder) {
            if (m_isEditMode) {
                menu.addAction(QIcon::fromTheme("object-rotate-right"), tr("Rotate 90° Right"), this, &BaseSkin::rotateCurrentRight);
                menu.addAction(QIcon::fromTheme("object-rotate-left"), tr("Rotate 90° Left"), this, &BaseSkin::rotateCurrentLeft);
                menu.addAction(QIcon::fromTheme("object-flip-horizontal"), tr("Flip Horizontally"), this, &BaseSkin::flipCurrentHorizontal);
                menu.addSeparator();
            }
            menu.addAction(QIcon::fromTheme("document-save-as"), tr("Save As..."), this, &BaseSkin::saveAsCurrentFile);
            menu.addAction(QIcon::fromTheme("document-export"), tr("Convert / Export in Other Formats..."), this, &BaseSkin::exportCurrentFileAs);
            menu.addSeparator();
        }
    } else if (activeCategory == FileCategory::Pdf) {
        if (m_currentCategory != FileCategory::Folder) {
            menu.addAction(QIcon::fromTheme("document-save-as"), tr("Save As..."), this, &BaseSkin::saveAsCurrentFile);
            menu.addAction(QIcon::fromTheme("document-export"), tr("Export in Other Formats..."), this, &BaseSkin::exportCurrentFileAs);
            menu.addSeparator();
        } else {
            // PDF Tools when selecting a PDF card in Folder view
            if (BuildConfig::isQpdfAvailable()) {
                menu.addAction(QIcon::fromTheme("document-edit"), tr("Organize PDF Pages..."), this, [this, targetPath]() {
                    openPdfPageOrganizer(targetPath);
                });
                menu.addAction(QIcon::fromTheme("tools-check"), tr("Repair PDF..."), this, [this, targetPath]() {
                    openPdfRepairDialog(targetPath);
                });
            }
            if (BuildConfig::isPdfimagesAvailable()) {
                menu.addAction(QIcon::fromTheme("image-x-generic"), tr("Extract Images from PDF..."), this, [this, targetPath]() {
                    extractPdfImages(targetPath);
                });
            }
            menu.addSeparator();
        }
    } else if (activeCategory == FileCategory::Text && !isFolder) {
        if (m_currentCategory != FileCategory::Folder) {
            menu.addAction(QIcon::fromTheme("edit-find"), tr("Find in Document..."), this, &BaseSkin::searchInDocument);
            menu.addAction(QIcon::fromTheme("document-save-as"), tr("Save As..."), this, &BaseSkin::saveAsCurrentFile);
            menu.addAction(QIcon::fromTheme("document-export"), tr("Export in Other Formats..."), this, &BaseSkin::exportCurrentFileAs);
            menu.addSeparator();
        }
    } else if (activeCategory == FileCategory::Media && !isFolder) {
        if (m_currentCategory != FileCategory::Folder && m_mediaViewer) {
            menu.addAction(QIcon::fromTheme("media-playback-start"), tr("Play / Pause"), this, [this]() {
                if (m_mediaViewer) m_mediaViewer->togglePlayPause();
            });
            menu.addAction(QIcon::fromTheme("media-playback-stop"), tr("Stop"), this, [this]() {
                if (m_mediaViewer) m_mediaViewer->stop();
            });
            menu.addSeparator();
        }
    }

    // 4. Thumbnail Filmstrip Toggle
    if (m_currentCategory != FileCategory::Folder) {
        QAction *actFilmstrip = menu.addAction(QIcon::fromTheme("view-preview"), tr("Thumbnail Strip"), this, &BaseSkin::toggleFilmstrip);
        actFilmstrip->setCheckable(true);
        actFilmstrip->setChecked(m_filmstripWanted);
        menu.addSeparator();
    }

    // 5. File Operations & Properties
    menu.addAction(QIcon::fromTheme("user-trash"), tr("Move to Trash"), this, &BaseSkin::deleteCurrentFile);
    menu.addAction(QIcon::fromTheme("dialog-information"), tr("File Properties & Metadata..."), this, &BaseSkin::showFileInfo);

    menu.exec(globalPos);
}

bool BaseSkin::loadUnsupportedFileInfo(const QString &filePath)
{
    QFileInfo info(filePath);
    if (!info.exists()) return false;

    QFileIconProvider iconProvider;
    QIcon icon = iconProvider.icon(info);
    if (icon.isNull()) {
        icon = QIcon::fromTheme("application-octet-stream", QIcon::fromTheme("unknown"));
    }
    m_lblUnsupportedIcon->setPixmap(icon.pixmap(96, 96));
    m_lblUnsupportedName->setText(info.fileName());

    QMimeDatabase mimeDb;
    QMimeType mimeType = mimeDb.mimeTypeForFile(filePath);

    QString details = QString(
        "<b>%1:</b> %2<br>"
        "<b>%3:</b> %4 (%5 byte)<br>"
        "<b>%6:</b> %7<br>"
        "<b>%8:</b> %9<br>"
        "<b>%10:</b> %11"
    ).arg(tr("MIME Type"), mimeType.name().isEmpty() ? tr("Unknown") : mimeType.name())
     .arg(tr("Size"), formatFileSize(info.size()), QString::number(info.size()))
     .arg(tr("Last modified"), info.lastModified().toString("yyyy-MM-dd hh:mm:ss"))
     .arg(tr("Permissions"), QString("%1%2%3")
          .arg(info.isReadable() ? "r" : "-")
          .arg(info.isWritable() ? "w" : "-")
          .arg(info.isExecutable() ? "x" : "-"))
     .arg(tr("Path"), info.absoluteFilePath());

    m_lblUnsupportedDetails->setText(details);
    return true;
}

void BaseSkin::openCurrentWithExternal()
{
    if (m_currentFilePath.isEmpty()) return;
    OpenWithDialog dlg(m_currentFilePath, this);
    if (dlg.exec() == QDialog::Accepted) {
        AppLauncher::launchApp(dlg.selectedApp(), m_currentFilePath);
    }
}

void BaseSkin::showCurrentHexDump()
{
    if (m_currentFilePath.isEmpty()) return;
    QFile file(m_currentFilePath);
    if (!file.open(QIODevice::ReadOnly)) return;

    QByteArray data = file.read(65536); // read up to 64KB
    file.close();

    QString hexView;
    hexView.reserve(data.size() * 5);
    hexView += tr("--- HEX DUMP (first %1 bytes of %2): %3 ---\n\n")
        .arg(data.size())
        .arg(formatFileSize(QFileInfo(m_currentFilePath).size()))
        .arg(QFileInfo(m_currentFilePath).fileName());

    for (int i = 0; i < data.size(); i += 16) {
        // Offset
        hexView += QString("%1  ").arg(i, 8, 16, QChar('0'));

        // Hex bytes
        QString hexBytes;
        QString asciiBytes;
        for (int j = 0; j < 16; ++j) {
            if (i + j < data.size()) {
                unsigned char c = static_cast<unsigned char>(data.at(i + j));
                hexBytes += QString("%1 ").arg(c, 2, 16, QChar('0'));
                if (c >= 32 && c <= 126) {
                    asciiBytes += QChar(c);
                } else {
                    asciiBytes += '.';
                }
            } else {
                hexBytes += "   ";
            }
            if (j == 7) hexBytes += " ";
        }

        hexView += hexBytes + " |" + asciiBytes + "|\n";
    }

    if (m_textViewer) {
        m_stackedWidget->setCurrentIndex(1);
        m_textViewer->setPlainText(hexView);
    }
}

void BaseSkin::updateWindowTitle()
{
    const QString devBadge = (QCoreApplication::applicationDirPath().contains("build_deb") ||
                              QCoreApplication::applicationDirPath().contains("Progetti/BubezView"))
                             ? (QStringLiteral(" [") + tr("Dev") + QStringLiteral("]")) : QString();

    if (m_currentFilePath.isEmpty()) {
        setWindowTitle(tr("BubezView") + devBadge);
        return;
    }
    QFileInfo info(m_currentFilePath);
    QString mod;
    if (m_isEditMode) {
        if (m_stackedWidget->currentIndex() == 1 && m_textViewer && m_textViewer->document()->isModified()) {
            mod = "* ";
        } else if (m_stackedWidget->currentIndex() == 0 && m_imageViewer && m_imageViewer->isModified()) {
            mod = "* ";
        } else if (m_stackedWidget->currentIndex() == 2 && m_pdfViewer && m_pdfViewer->isModified()) {
            mod = "* ";
        }
    }

    if (!m_archiveOriginPath.isEmpty() && m_currentFilePath != m_archiveOriginPath) {
        QFileInfo originInfo(m_archiveOriginPath);
        setWindowTitle(QString("%1%2 (📦 %3) — BubezView%4").arg(mod, info.fileName(), originInfo.fileName(), devBadge));
    } else {
        setWindowTitle(QString("%1%2 — BubezView%3").arg(mod, info.fileName(), devBadge));
    }
}

