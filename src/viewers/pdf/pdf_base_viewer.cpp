/**
 * @file pdf_base_viewer.cpp
 * @brief Implementation of PdfBaseViewer lightweight native PDF reading engine.
 */

#include "pdf_base_viewer.h"
#include "pdf_acroform_controller.h"
#include "pdf_document_ops.h"
#include "core/services/theme_manager.h"
#include "ui/dialogs/frameless_dialog.h"
#include "ui/pdf/pdf_password_dialog.h"
#include "vector_icons.h"

#include <poppler/qt6/poppler-qt6.h>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFrame>
#include <QFileDialog>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QSpinBox>
#include <QListWidget>
#include <QScrollBar>
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QApplication>
#include <QClipboard>
#include <QPrintDialog>
#include <QPrinter>
#include <QFileInfo>
#include <QDir>
#include <QTemporaryFile>
#include <QDateTime>
#include <QDialog>
#include <QFormLayout>
#include <QPdfWriter>
#include <QPageSize>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QTimer>
#include <QDebug>
#include <QLineEdit>
#include <QFile>
#include <cmath>

// ============================================================================
#include "pdf_base_canvas.h"
// PdfBaseViewer Main Engine Implementation
// ============================================================================
PdfBaseViewer::PdfBaseViewer(QWidget *parent)
    : QWidget(parent)
{
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    // 0. Okular-style Interactive AcroForm Banner (hidden for non-form PDFs and .p7m files)
    m_formBanner = new QFrame(this);
    m_formBanner->setObjectName(QStringLiteral("PdfFormBanner"));
    m_formBanner->setFixedHeight(40);
    QHBoxLayout *formBannerLay = new QHBoxLayout(m_formBanner);
    formBannerLay->setContentsMargins(12, 4, 10, 4);
    formBannerLay->setSpacing(8);

    m_lblFormBanner = new QLabel(tr("This document contains interactive form fields."), m_formBanner);
    m_lblFormBanner->setObjectName(QStringLiteral("PdfFormBannerLabel"));
    formBannerLay->addWidget(m_lblFormBanner, 1);

    m_btnFillForm = new QPushButton(tr("Fill Form"), m_formBanner);
    m_btnFillForm->setObjectName(QStringLiteral("PdfFormPrimaryBtn"));
    m_btnFillForm->setCursor(Qt::PointingHandCursor);
    m_btnFillForm->setFixedHeight(28);
    connect(m_btnFillForm, &QPushButton::clicked, this, [this]() { setFormFillingMode(true); });
    formBannerLay->addWidget(m_btnFillForm);

    m_btnSignForm = new QPushButton(tr("Sign..."), m_formBanner);
    m_btnSignForm->setObjectName(QStringLiteral("PdfFormPrimaryBtn"));
    m_btnSignForm->setCursor(Qt::PointingHandCursor);
    m_btnSignForm->setFixedHeight(28);
    connect(m_btnSignForm, &QPushButton::clicked, this, [this]() {
        int sigPage = -1;
        const QRectF sigRect = PdfAcroFormController::firstSignatureFieldRect(m_doc.get(), m_currentPage, sigPage);
        if (sigPage >= 0 && !sigRect.isEmpty()) {
            emit signatureFieldClicked(sigPage, sigRect);
        } else {
            emit signDocumentRequested();
        }
    });
    formBannerLay->addWidget(m_btnSignForm);

    m_btnVerifySigs = new QPushButton(tr("Verify Signatures"), m_formBanner);
    m_btnVerifySigs->setObjectName(QStringLiteral("PdfFormSecondaryBtn"));
    m_btnVerifySigs->setCursor(Qt::PointingHandCursor);
    m_btnVerifySigs->setFixedHeight(28);
    connect(m_btnVerifySigs, &QPushButton::clicked, this, &PdfBaseViewer::cryptoSignatureRequested);
    formBannerLay->addWidget(m_btnVerifySigs);

    m_btnSaveForm = new QPushButton(tr("Save"), m_formBanner);
    m_btnSaveForm->setObjectName(QStringLiteral("PdfFormPrimaryBtn"));
    m_btnSaveForm->setCursor(Qt::PointingHandCursor);
    m_btnSaveForm->setFixedHeight(28);
    connect(m_btnSaveForm, &QPushButton::clicked, this, &PdfBaseViewer::onSaveFormClicked);
    formBannerLay->addWidget(m_btnSaveForm);

    m_btnSaveFormAs = new QPushButton(tr("Save As..."), m_formBanner);
    m_btnSaveFormAs->setObjectName(QStringLiteral("PdfFormSecondaryBtn"));
    m_btnSaveFormAs->setCursor(Qt::PointingHandCursor);
    m_btnSaveFormAs->setFixedHeight(28);
    connect(m_btnSaveFormAs, &QPushButton::clicked, this, &PdfBaseViewer::onSaveFormAsClicked);
    formBannerLay->addWidget(m_btnSaveFormAs);

    m_btnCloseForm = new QPushButton(tr("Close"), m_formBanner);
    m_btnCloseForm->setObjectName(QStringLiteral("PdfFormSecondaryBtn"));
    m_btnCloseForm->setCursor(Qt::PointingHandCursor);
    m_btnCloseForm->setFixedHeight(28);
    connect(m_btnCloseForm, &QPushButton::clicked, this, &PdfBaseViewer::onCloseFormClicked);
    formBannerLay->addWidget(m_btnCloseForm);

    m_btnDismissFormBanner = new QToolButton(m_formBanner);
    m_btnDismissFormBanner->setObjectName(QStringLiteral("PdfFormDismissBtn"));
    m_btnDismissFormBanner->setText(QStringLiteral("✕"));
    m_btnDismissFormBanner->setToolTip(tr("Dismiss"));
    m_btnDismissFormBanner->setCursor(Qt::PointingHandCursor);
    m_btnDismissFormBanner->setFixedSize(26, 26);
    connect(m_btnDismissFormBanner, &QToolButton::clicked, this, [this]() {
        if (m_formBanner) m_formBanner->hide();
    });
    formBannerLay->addWidget(m_btnDismissFormBanner);

    m_formBanner->hide();
    mainLayout->addWidget(m_formBanner);

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setHandleWidth(1);

    // 1. Table of Contents (TOC) Sidebar
    m_tocContainer = new QWidget(m_splitter);
    QVBoxLayout *tocLayout = new QVBoxLayout(m_tocContainer);
    tocLayout->setContentsMargins(6, 6, 6, 6);
    tocLayout->setSpacing(6);

    QHBoxLayout *tocHeader = new QHBoxLayout();
    m_lblTocTitle = new QLabel(tr("📑 Document Outline"), m_tocContainer);
    m_lblTocTitle->setStyleSheet("font-weight: 700; font-size: 11px;");
    tocHeader->addWidget(m_lblTocTitle);
    tocHeader->addStretch(1);

    m_btnCloseToc = new QPushButton(QStringLiteral("✕"), m_tocContainer);
    m_btnCloseToc->setFixedSize(22, 22);
    m_btnCloseToc->setFlat(true);
    m_btnCloseToc->setCursor(Qt::PointingHandCursor);
    connect(m_btnCloseToc, &QPushButton::clicked, this, &PdfBaseViewer::toggleTocSidebar);
    tocHeader->addWidget(m_btnCloseToc);
    tocLayout->addLayout(tocHeader);

    m_tocView = new QTreeView(m_tocContainer);
    m_tocModel = new QStandardItemModel(this);
    m_tocView->setModel(m_tocModel);
    m_tocView->setHeaderHidden(true);
    m_tocView->setAnimated(true);
    m_tocView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    connect(m_tocView, &QTreeView::clicked, this, &PdfBaseViewer::onTocItemActivated);
    tocLayout->addWidget(m_tocView);

    m_splitter->addWidget(m_tocContainer);
    m_tocContainer->hide();

    // 2. Central Scroll Area & Canvas
    m_scrollArea = new QScrollArea(m_splitter);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setAlignment(Qt::AlignCenter);
    m_scrollArea->setMouseTracking(true);
    if (m_scrollArea->verticalScrollBar()) m_scrollArea->verticalScrollBar()->setSingleStep(48);
    if (m_scrollArea->horizontalScrollBar()) m_scrollArea->horizontalScrollBar()->setSingleStep(48);

    m_canvas = new PdfBaseCanvas(m_scrollArea);
    m_canvas->setScrollArea(m_scrollArea);
    m_scrollArea->setWidget(m_canvas);
    m_splitter->addWidget(m_scrollArea);

    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    mainLayout->addWidget(m_splitter);

    // Canvas signals
    connect(m_canvas, &PdfBaseCanvas::selectionChanged, this, &PdfBaseViewer::onCanvasSelectionChanged);
    connect(m_canvas, &PdfBaseCanvas::formFieldModified, this, [this]() {
        m_formModified = true;
        updateFormBannerState();
    });
    connect(m_canvas, &PdfBaseCanvas::zoomAtRequested, this, &PdfBaseViewer::zoomAt);
    connect(m_canvas, &PdfBaseCanvas::savePageAsImageRequested, this, &PdfBaseViewer::savePageAsImageRequested);
    connect(m_canvas, &PdfBaseCanvas::scanTextRequested, this, &PdfBaseViewer::scanTextRequested);
    connect(m_canvas, &PdfBaseCanvas::signDocumentRequested, this, &PdfBaseViewer::signDocumentRequested);
    connect(m_canvas, &PdfBaseCanvas::cryptoSignatureRequested, this, &PdfBaseViewer::cryptoSignatureRequested);
    connect(m_canvas, &PdfBaseCanvas::signatureFieldClicked, this, &PdfBaseViewer::signatureFieldClicked);
    connect(m_canvas, &PdfBaseCanvas::requestStudio, this, &PdfBaseViewer::requestStudio);
    connect(m_canvas, &PdfBaseCanvas::internalLinkActivated, this, [this](int pageIndex, double topNormalized) {
        scrollToPage(pageIndex, topNormalized);
    });

    connect(m_scrollArea->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (m_canvas && m_pageCount > 0 && m_scrollArea && m_scrollArea->viewport()) {
            int centerY = value + m_scrollArea->viewport()->height() / 2;
            int pageIdx = m_canvas->pageIndexAtY(centerY);
            if (pageIdx != m_currentPage) {
                onCanvasPageScrolled(pageIdx);
            }
        }
    });

    // 3. Floating HUD Capsule Pill (Overlay)
    m_hudPill = new QWidget(this);
    m_hudPill->setObjectName(QStringLiteral("PdfBaseHudPill"));
    m_hudPill->setFixedHeight(36);
    m_hudPill->setAttribute(Qt::WA_Hover, true);

    QHBoxLayout *hudLayout = new QHBoxLayout(m_hudPill);
    hudLayout->setContentsMargins(10, 3, 10, 3);
    hudLayout->setSpacing(6);

    auto createPillBtn = [this](const QString &text, const QString &tip, const QIcon &icon = QIcon()) -> QToolButton* {
        auto *b = new QToolButton(m_hudPill);
        if (!icon.isNull()) {
            b->setIcon(icon);
            b->setIconSize(QSize(16, 16));
        } else {
            b->setText(text);
        }
        b->setToolTip(tip);
        b->setAutoRaise(true);
        b->setFixedSize(28, 28);
        b->setCursor(Qt::PointingHandCursor);
        return b;
    };

    m_btnThumbnails = createPillBtn(QString(), tr("Page Thumbnails"),
                                    VectorIcons::createUiIcon(VectorIcons::UiIcon::Grid, QColor("#94a3b8"), 14));
    m_btnThumbnails->setCheckable(true);
    m_btnThumbnails->setVisible(false);
    connect(m_btnThumbnails, &QToolButton::clicked, this, &PdfBaseViewer::toggleThumbnailStrip);

    m_btnPrev = createPillBtn(QString(), tr("Previous Page (Page Up / Left Arrow)"),
                              VectorIcons::createUiIcon(VectorIcons::UiIcon::ChevronLeft, QColor("#94a3b8"), 14));
    connect(m_btnPrev, &QToolButton::clicked, this, &PdfBaseViewer::prevPage);

    m_lblPageText = new QLabel(tr("Page"), m_hudPill);
    m_spinPage = new QSpinBox(m_hudPill);
    m_spinPage->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_spinPage->setRange(1, 1);
    m_spinPage->setValue(1);
    m_spinPage->setAlignment(Qt::AlignCenter);
    m_spinPage->setFixedWidth(42);
    m_spinPage->setFixedHeight(24);
    connect(m_spinPage, &QSpinBox::valueChanged, this, [this](int val) {
        if (val - 1 != m_currentPage) {
            scrollToPage(val - 1);
        }
    });

    m_lblPageCount = new QLabel(tr("of 0"), m_hudPill);

    m_btnNext = createPillBtn(QString(), tr("Next Page (Page Down / Right Arrow)"),
                              VectorIcons::createUiIcon(VectorIcons::UiIcon::ChevronRight, QColor("#94a3b8"), 14));
    connect(m_btnNext, &QToolButton::clicked, this, &PdfBaseViewer::nextPage);

    hudLayout->addWidget(m_btnThumbnails);
    hudLayout->addWidget(m_btnPrev);
    hudLayout->addWidget(m_lblPageText);
    hudLayout->addWidget(m_spinPage);
    hudLayout->addWidget(m_lblPageCount);
    hudLayout->addWidget(m_btnNext);

    // 4. Floating Horizontal Page Thumbnail Strip (anchored above m_hudPill)
    m_thumbStripPanel = new QWidget(this);
    m_thumbStripPanel->setObjectName(QStringLiteral("PdfBaseThumbStrip"));
    m_thumbStripPanel->setFixedHeight(144);
    m_thumbStripPanel->hide();

    auto *stripLay = new QVBoxLayout(m_thumbStripPanel);
    stripLay->setContentsMargins(8, 8, 8, 6);
    stripLay->setSpacing(0);

    m_thumbList = new QListWidget(m_thumbStripPanel);
    m_thumbList->setObjectName(QStringLiteral("PdfBaseThumbList"));
    m_thumbList->setViewMode(QListView::IconMode);
    m_thumbList->setFlow(QListView::LeftToRight);
    m_thumbList->setWrapping(false);
    m_thumbList->setResizeMode(QListView::Fixed);
    m_thumbList->setMovement(QListView::Static);
    m_thumbList->setUniformItemSizes(true);
    m_thumbList->setIconSize(QSize(72, 94));
    m_thumbList->setGridSize(QSize(90, 122));
    m_thumbList->setSpacing(4);
    m_thumbList->setFrameShape(QFrame::NoFrame);
    m_thumbList->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_thumbList->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_thumbList->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_thumbList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_thumbList->setCursor(Qt::PointingHandCursor);
    connect(m_thumbList, &QListWidget::itemClicked, this, &PdfBaseViewer::onThumbnailClicked);
    if (m_thumbList->horizontalScrollBar()) {
        connect(m_thumbList->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this]() {
            renderVisibleThumbnails();
        });
    }
    m_thumbList->viewport()->installEventFilter(this);
    stripLay->addWidget(m_thumbList);

    m_hudOpacity = new QGraphicsOpacityEffect(m_hudPill);
    m_hudOpacity->setOpacity(0.0);
    m_hudPill->setGraphicsEffect(m_hudOpacity);

    m_hudAnim = new QPropertyAnimation(m_hudOpacity, "opacity", this);
    m_hudAnim->setDuration(180);

    m_hudTimer = new QTimer(this);
    m_hudTimer->setSingleShot(true);
    m_hudTimer->setInterval(2500);
    connect(m_hudTimer, &QTimer::timeout, this, &PdfBaseViewer::hideHud);

    installEventFilter(this);
    m_scrollArea->viewport()->installEventFilter(this);
    m_canvas->installEventFilter(this);

    updateTheme();
}

PdfBaseViewer::~PdfBaseViewer()
{
    clear();
}

bool PdfBaseViewer::loadFile(const QString &filePath)
{
    const QString preloadedPwd = m_nextLoadPassword;
    m_nextLoadPassword.clear();

    clear();
    m_lastLoadCancelledByUser = false;
    m_filePath = filePath;

    QString popplerLoadPath = filePath;
    // Unwrap CAdES .pdf.p7m / .p7m cryptographic envelopes into a temporary PDF for Poppler
    if (filePath.endsWith(QStringLiteral(".p7m"), Qt::CaseInsensitive)) {
        QTemporaryFile tmpPdf(QDir::tempPath() + QStringLiteral("/bubez_base_p7m_XXXXXX.pdf"));
        tmpPdf.setAutoRemove(false);
        if (!tmpPdf.open()) {
            clear();
            return false;
        }
        m_extractedP7mTempPath = tmpPdf.fileName();
        tmpPdf.close();

        QString errMsg;
        if (!PdfDocumentOps::extractPdfFromP7m(filePath, m_extractedP7mTempPath, &errMsg)) {
            clear();
            return false;
        }
        popplerLoadPath = m_extractedP7mTempPath;
    }

    m_doc = Poppler::Document::load(popplerLoadPath);
    if (!m_doc) {
        clear();
        return false;
    }

    auto tryUnlockWithPassword = [this](const QString &pwd) -> bool {
        // Note: Poppler::Document::unlock() returns false on success (true if still locked).
        const QByteArray pwdUtf8 = pwd.toUtf8();
        if (!m_doc->unlock(pwdUtf8, pwdUtf8) || !m_doc->isLocked()) {
            return true;
        }
        // Fallback to Latin-1 for legacy PDF 1.4/1.6 (RC4/AES-128) passwords with non-ASCII chars
        const QByteArray pwdLatin1 = pwd.toLatin1();
        if (pwdLatin1 != pwdUtf8 && (!m_doc->unlock(pwdLatin1, pwdLatin1) || !m_doc->isLocked())) {
            return true;
        }
        return false;
    };

    if (m_doc->isLocked() && !preloadedPwd.isEmpty()) {
        if (tryUnlockWithPassword(preloadedPwd)) {
            m_activePassword = preloadedPwd;
        }
    }

    if (m_doc->isLocked()) {
        PdfPasswordPromptDialog dlg(QFileInfo(filePath).fileName(), this);
        while (m_doc->isLocked()) {
            if (dlg.exec() != QDialog::Accepted) {
                // User cancelled password entry
                clear();
                m_lastLoadCancelledByUser = true;
                return false;
            }
            const QString password = dlg.password();
            if (tryUnlockWithPassword(password)) {
                m_activePassword = password;
                break;
            }
            dlg.setErrorMessage(tr("The password you entered is incorrect. Please try again."));
        }
    }

    m_doc->setRenderHint(Poppler::Document::Antialiasing, true);
    m_doc->setRenderHint(Poppler::Document::TextAntialiasing, true);
    m_doc->setRenderHint(Poppler::Document::ThinLineSolid, true);

    m_pageCount = m_doc->numPages();
    m_currentPage = 0;
    m_rotationDegrees = 0;
    m_zoomFactor = 1.0;
    m_fitToWidthMode = true;
    m_fitToPageMode = false;
    toggleZoomTool(false);

    populateOutline();
    fitToWidth();
    updateNavControls();

    // Detect interactive AcroForm fields and signature fields (skip form editing on .p7m or embedded previews)
    m_formFillingActive = false;
    m_formModified = false;
    m_hasInteractiveForms = !m_embeddedReadOnly && m_extractedP7mTempPath.isEmpty() &&
                            PdfAcroFormController::documentHasInteractiveForms(m_doc.get());
    m_hasSignatureFields = !m_embeddedReadOnly &&
                           PdfAcroFormController::documentHasSignatureFields(m_doc.get());
    if (m_canvas) {
        m_canvas->setSignatureFieldsInteractive(m_hasSignatureFields && m_extractedP7mTempPath.isEmpty());
    }
    updateFormBannerState();

    showHud(true);
    emit pageChanged(m_currentPage + 1, m_pageCount);
    if (m_pageChangedCallback) {
        m_pageChangedCallback(m_currentPage + 1, m_pageCount);
    }
    if (m_zoomChangedCallback) {
        m_zoomChangedCallback(m_zoomFactor);
    }
    return true;
}

void PdfBaseViewer::clear()
{
    m_filePath.clear();
    m_activePassword.clear();
    m_doc.reset();
    if (!m_extractedP7mTempPath.isEmpty()) {
        QFile::remove(m_extractedP7mTempPath);
        m_extractedP7mTempPath.clear();
    }
    m_currentPage = 0;
    m_pageCount = 0;
    m_rotationDegrees = 0;
    clearSearch();
    m_hasOutline = false;
    m_hasInteractiveForms = false;
    m_hasSignatureFields = false;
    m_formFillingActive = false;
    m_formModified = false;
    if (m_formBanner) m_formBanner->hide();
    hideThumbnailStrip();
    m_thumbnailsPopulated = false;
    if (m_thumbList) m_thumbList->clear();
    if (m_tocModel) m_tocModel->clear();
    if (m_tocContainer) m_tocContainer->hide();
    if (m_canvas) m_canvas->clear();
    updateNavControls();
    hideHud();
}

QSize PdfBaseViewer::pageSize() const
{
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) {
        return QSize();
    }
    std::unique_ptr<Poppler::Page> p(m_doc->page(m_currentPage));
    if (!p) return QSize();
    QSize sz = p->pageSize();
    if (m_rotationDegrees == 90 || m_rotationDegrees == 270) {
        sz.transpose();
    }
    return sz;
}

void PdfBaseViewer::nextPage()
{
    if (m_currentPage + 1 < m_pageCount) {
        scrollToPage(m_currentPage + 1);
    }
}

void PdfBaseViewer::prevPage()
{
    if (m_currentPage > 0) {
        scrollToPage(m_currentPage - 1);
    }
}

void PdfBaseViewer::goToPage(int page)
{
    scrollToPage(page);
}

void PdfBaseViewer::scrollToPage(int page, double topNormalized)
{
    if (!m_doc || page < 0 || page >= m_pageCount) return;

    m_currentPage = page;
    QRect pRect = m_canvas->pageRect(page);
    if (!pRect.isEmpty() && m_scrollArea && m_scrollArea->viewport()) {
        int viewH = m_scrollArea->viewport()->height();
        int targetY = pRect.top() - 16;
        if (m_rotationDegrees == 0 && topNormalized >= 0.0 && topNormalized <= 1.0) {
            targetY = pRect.top() + qRound(topNormalized * pRect.height()) - 16;
        } else if (m_fitToPageMode && pRect.height() < viewH) {
            targetY = pRect.top() - std::max(16, (viewH - pRect.height()) / 2);
        }
        m_scrollArea->verticalScrollBar()->setValue(targetY);
    }
    updateNavControls();
    showHud(true);
    emit pageChanged(m_currentPage + 1, m_pageCount);
    if (m_pageChangedCallback) {
        m_pageChangedCallback(m_currentPage + 1, m_pageCount);
    }
}

void PdfBaseViewer::zoomIn()
{
    if (m_scrollArea && m_scrollArea->viewport()) {
        QPoint center(m_scrollArea->viewport()->width() / 2, m_scrollArea->viewport()->height() / 2);
        zoomAt(center, 1.25);
    } else {
        setZoomFactor(m_zoomFactor * 1.25);
    }
}

void PdfBaseViewer::zoomOut()
{
    if (m_scrollArea && m_scrollArea->viewport()) {
        QPoint center(m_scrollArea->viewport()->width() / 2, m_scrollArea->viewport()->height() / 2);
        zoomAt(center, 1.0 / 1.25);
    } else {
        setZoomFactor(m_zoomFactor / 1.25);
    }
}

void PdfBaseViewer::resetZoom()
{
    m_fitToWidthMode = false;
    m_fitToPageMode = false;
    setZoomFactor(1.0);
}

void PdfBaseViewer::fitToWidth()
{
    if (!m_doc || m_pageCount <= 0 || !m_scrollArea) return;

    m_fitToWidthMode = true;
    m_fitToPageMode = false;
    updateCanvasLayout();
    showHud(true);
}

void PdfBaseViewer::fitToPage()
{
    if (!m_doc || m_pageCount <= 0 || !m_scrollArea) return;

    m_fitToWidthMode = false;
    m_fitToPageMode = true;
    updateCanvasLayout();
    showHud(true);
}

void PdfBaseViewer::setZoomFactor(double factor)
{
    const double clamped = std::clamp(factor, 0.15, 6.0);
    if (m_scrollArea && m_scrollArea->viewport() && m_zoomFactor > 0.01) {
        const QPoint center(m_scrollArea->viewport()->width() / 2, m_scrollArea->viewport()->height() / 2);
        zoomAt(center, clamped / m_zoomFactor);
        return;
    }
    m_fitToWidthMode = false;
    m_fitToPageMode = false;
    m_zoomFactor = clamped;
    updateCanvasLayout();
    showHud(true);
}

void PdfBaseViewer::zoomAt(const QPoint &viewportPos, double factor)
{
    if (!m_canvas || !m_scrollArea || !m_scrollArea->viewport() || !m_doc) return;

    QPoint canvasPos = m_canvas->mapFrom(m_scrollArea->viewport(), viewportPos);
    int pageIdx = m_canvas->pageIndexAtY(canvasPos.y());
    QRect pRect = m_canvas->pageRect(pageIdx);

    double normX = 0.5;
    double normY = 0.5;
    if (!pRect.isEmpty()) {
        normX = std::clamp((double)(canvasPos.x() - pRect.left()) / pRect.width(), 0.0, 1.0);
        normY = std::clamp((double)(canvasPos.y() - pRect.top()) / pRect.height(), 0.0, 1.0);
    }

    m_fitToWidthMode = false;
    m_fitToPageMode = false;
    m_zoomFactor = std::clamp(m_zoomFactor * factor, 0.15, 6.0);
    updateCanvasLayout();

    QRect newPRect = m_canvas->pageRect(pageIdx);
    if (!newPRect.isEmpty()) {
        int targetCanvasX = newPRect.left() + (int)std::round(normX * newPRect.width());
        int targetCanvasY = newPRect.top() + (int)std::round(normY * newPRect.height());

        int targetScrollX = targetCanvasX - viewportPos.x();
        int targetScrollY = targetCanvasY - viewportPos.y();

        if (m_scrollArea->horizontalScrollBar()) {
            m_scrollArea->horizontalScrollBar()->setValue(targetScrollX);
        }
        if (m_scrollArea->verticalScrollBar()) {
            m_scrollArea->verticalScrollBar()->setValue(targetScrollY);
        }
    }

    showHud(true);
}

void PdfBaseViewer::toggleZoomTool(bool active)
{
    if (m_canvas) {
        m_canvas->setHandToolActive(active);
    }
}

bool PdfBaseViewer::isZoomToolActive() const
{
    return m_canvas ? m_canvas->isHandToolActive() : false;
}

void PdfBaseViewer::rotateClockwise()
{
    m_rotationDegrees = (m_rotationDegrees + 90) % 360;
    updateCanvasLayout();
    m_thumbnailsPopulated = false;
    if (m_thumbStripPanel && m_thumbStripPanel->isVisible()) {
        rebuildThumbnailList();
        renderVisibleThumbnails();
    }
    showHud(true);
}

void PdfBaseViewer::rotateCounterClockwise()
{
    m_rotationDegrees = (m_rotationDegrees + 270) % 360;
    updateCanvasLayout();
    m_thumbnailsPopulated = false;
    if (m_thumbStripPanel && m_thumbStripPanel->isVisible()) {
        rebuildThumbnailList();
        renderVisibleThumbnails();
    }
    showHud(true);
}

void PdfBaseViewer::updateCanvasLayout()
{
    if (!m_canvas || !m_scrollArea) return;

    int availW = 800;
    int availH = 600;
    if (m_scrollArea->viewport() && m_scrollArea->viewport()->width() > 50 && m_scrollArea->viewport()->height() > 50) {
        availW = m_scrollArea->viewport()->width();
        availH = m_scrollArea->viewport()->height();
    } else if (width() > 50 && height() > 50) {
        availW = width();
        availH = height();
    }

    m_canvas->setDocument(m_doc.get(), m_zoomFactor, m_rotationDegrees, availW, availH, m_fitToPageMode, m_fitToWidthMode);

    if (m_currentPage >= 0 && m_currentPage < m_canvas->pageCount()) {
        m_zoomFactor = m_canvas->pageScale(m_currentPage);
    }
    if (m_zoomChangedCallback) {
        m_zoomChangedCallback(m_zoomFactor);
    }
}

void PdfBaseViewer::toggleTocSidebar()
{
    if (!m_hasOutline || !m_tocContainer) return;
    m_tocContainer->setVisible(!m_tocContainer->isVisible());
}

bool PdfBaseViewer::isTocVisible() const
{
    return m_tocContainer && m_tocContainer->isVisible();
}

bool PdfBaseViewer::findNext(const QString &text, bool matchCase, bool *wrapped)
{
    if (wrapped) *wrapped = false;
    if (!m_doc || text.isEmpty() || m_pageCount <= 0) return false;

    Poppler::Page::SearchFlags flags = Poppler::Page::NoSearchFlags;
    if (!matchCase) flags |= Poppler::Page::IgnoreCase;

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    bool sameQuery = (m_lastSearchText == text && m_lastSearchCase == matchCase);
    m_lastSearchText = text;
    m_lastSearchCase = matchCase;

    // Check if there are further matches on the current page
    if (sameQuery && m_searchHighlightPage >= 0 && m_searchHighlightPage < m_pageCount) {
        std::unique_ptr<Poppler::Page> curPage(m_doc->page(m_searchHighlightPage));
        if (curPage) {
            QList<QRectF> curMatches = curPage->search(text, flags, r);
            if (m_searchMatchIndex + 1 < curMatches.size()) {
                m_searchMatchIndex++;
                m_canvas->setSearchHighlight(m_searchHighlightPage, curMatches[m_searchMatchIndex]);
                scrollToPage(m_searchHighlightPage);
                return true;
            }
        }
    }

    // Search subsequent pages
    int startPage = (m_searchHighlightPage >= 0) ? (m_searchHighlightPage + 1) % m_pageCount : m_currentPage;
    for (int step = 0; step < m_pageCount; ++step) {
        int pageIdx = (startPage + step) % m_pageCount;
        std::unique_ptr<Poppler::Page> page(m_doc->page(pageIdx));
        if (!page) continue;

        QList<QRectF> matches = page->search(text, flags, r);
        if (!matches.isEmpty()) {
            if (wrapped && pageIdx <= m_currentPage && step > 0) {
                *wrapped = true;
            }
            m_searchHighlightPage = pageIdx;
            m_searchMatchIndex = 0;
            m_canvas->setSearchHighlight(pageIdx, matches.first());
            scrollToPage(pageIdx);
            return true;
        }
    }
    return false;
}

bool PdfBaseViewer::findPrev(const QString &text, bool matchCase, bool *wrapped)
{
    if (wrapped) *wrapped = false;
    if (!m_doc || text.isEmpty() || m_pageCount <= 0) return false;

    Poppler::Page::SearchFlags flags = Poppler::Page::NoSearchFlags;
    if (!matchCase) flags |= Poppler::Page::IgnoreCase;

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    bool sameQuery = (m_lastSearchText == text && m_lastSearchCase == matchCase);
    m_lastSearchText = text;
    m_lastSearchCase = matchCase;

    // Check if there are earlier matches on the current page
    if (sameQuery && m_searchHighlightPage >= 0 && m_searchHighlightPage < m_pageCount && m_searchMatchIndex > 0) {
        std::unique_ptr<Poppler::Page> curPage(m_doc->page(m_searchHighlightPage));
        if (curPage) {
            QList<QRectF> curMatches = curPage->search(text, flags, r);
            if (m_searchMatchIndex - 1 < curMatches.size()) {
                m_searchMatchIndex--;
                m_canvas->setSearchHighlight(m_searchHighlightPage, curMatches[m_searchMatchIndex]);
                scrollToPage(m_searchHighlightPage);
                return true;
            }
        }
    }

    // Search previous pages
    int startPage = (m_searchHighlightPage >= 0) ? (m_searchHighlightPage - 1 + m_pageCount) % m_pageCount : m_currentPage;
    for (int step = 0; step < m_pageCount; ++step) {
        int pageIdx = (startPage - step + m_pageCount) % m_pageCount;
        std::unique_ptr<Poppler::Page> page(m_doc->page(pageIdx));
        if (!page) continue;

        QList<QRectF> matches = page->search(text, flags, r);
        if (!matches.isEmpty()) {
            if (wrapped && pageIdx >= m_currentPage && step > 0) {
                *wrapped = true;
            }
            m_searchHighlightPage = pageIdx;
            m_searchMatchIndex = matches.size() - 1;
            m_canvas->setSearchHighlight(pageIdx, matches.last());
            scrollToPage(pageIdx);
            return true;
        }
    }
    return false;
}

void PdfBaseViewer::clearSearch()
{
    m_searchHighlightPage = -1;
    m_searchMatchIndex = -1;
    m_lastSearchText.clear();
    if (m_canvas) {
        m_canvas->clearSearchHighlight();
    }
}

bool PdfBaseViewer::hasTextSelection() const
{
    return m_canvas && m_canvas->hasTextSelection();
}

QString PdfBaseViewer::selectedText() const
{
    return m_canvas ? m_canvas->selectedText() : QString();
}

void PdfBaseViewer::copySelectedText()
{
    QString txt = selectedText();
    if (!txt.isEmpty()) {
        if (QClipboard *cb = QApplication::clipboard()) {
            cb->setText(txt);
        }
    }
}

QString PdfBaseViewer::extractAllText() const
{
    if (!m_doc || m_pageCount <= 0) return QString();

    QString result;
    for (int i = 0; i < m_pageCount; ++i) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(i));
        if (p) {
            result += p->text(QRectF()) + QStringLiteral("\n\n");
        }
    }
    return result;
}

QImage PdfBaseViewer::renderPageForOcr(int pageIndex, int dpi) const
{
    if (!m_doc || pageIndex < 0 || pageIndex >= m_pageCount) return QImage();

    std::unique_ptr<Poppler::Page> page(m_doc->page(pageIndex));
    if (!page) return QImage();

    return page->renderToImage(dpi, dpi, -1, -1, -1, -1, Poppler::Page::Rotate0);
}

QImage PdfBaseViewer::renderCurrentPageForOcr(int dpi) const
{
    return renderPageForOcr(m_currentPage, dpi);
}

QList<QPair<QString, QString>> PdfBaseViewer::documentInfoFields() const
{
    return PdfDocumentOps::collectDocumentMetadata(m_doc.get(), m_currentPage, m_pageCount);
}

void PdfBaseViewer::showDocumentInfo()
{
    if (m_showInfoCallback) {
        m_showInfoCallback();
    }
}

void PdfBaseViewer::flushPendingEdits()
{
    if (m_canvas) {
        m_canvas->commitActiveFormField();
    }
}

void PdfBaseViewer::setEmbeddedReadOnlyMode(bool readOnly)
{
    m_embeddedReadOnly = readOnly;
    if (m_canvas) {
        m_canvas->setEmbeddedReadOnlyMode(readOnly);
        if (readOnly) {
            m_canvas->setFormFillingActive(false);
            m_canvas->setSignatureFieldsInteractive(false);
        }
    }
    if (readOnly) {
        m_hasInteractiveForms = false;
        m_hasSignatureFields = false;
        m_formFillingActive = false;
        if (m_formBanner) m_formBanner->hide();
    }
}

bool PdfBaseViewer::save()
{
    if (!m_doc || m_filePath.isEmpty() || !m_extractedP7mTempPath.isEmpty()) {
        return false;
    }
    flushPendingEdits();
    const QFileInfo fi(m_filePath);
    if (!fi.isWritable()) {
        return false;
    }

    int rot = m_rotationDegrees;
    const bool ok = PdfDocumentOps::saveDocumentWithRotation(m_doc.get(), m_filePath, m_filePath, rot);
    if (ok) {
        // Reload cleanly from the updated file so Poppler drops the old unlinked inode
        // and any baked rotation is reflected accurately without double-rotation.
        const QString savedPath = m_filePath;
        const QString savedPwd = m_activePassword;
        const int savedPage = m_currentPage;
        const double savedZoom = m_zoomFactor;
        const bool savedFitW = m_fitToWidthMode;
        const bool savedFitP = m_fitToPageMode;
        const bool wasFormActive = m_formFillingActive;
        const int savedScrollY = (m_scrollArea && m_scrollArea->verticalScrollBar())
                                     ? m_scrollArea->verticalScrollBar()->value()
                                     : 0;

        m_formModified = false;
        if (!savedPwd.isEmpty()) {
            setNextLoadPassword(savedPwd);
        }
        if (loadFile(savedPath)) {
            m_rotationDegrees = rot;
            m_fitToWidthMode = savedFitW;
            m_fitToPageMode = savedFitP;
            m_zoomFactor = savedZoom;
            updateCanvasLayout();
            if (savedPage > 0 && savedPage < m_pageCount) {
                scrollToPage(savedPage);
            } else if (savedScrollY > 0 && m_scrollArea && m_scrollArea->verticalScrollBar()) {
                m_scrollArea->verticalScrollBar()->setValue(savedScrollY);
            }
            if (wasFormActive) {
                setFormFillingMode(true);
            }
            updateFormBannerState(tr("Form saved."));
        }
    }
    return ok;
}

bool PdfBaseViewer::saveAs(const QString &targetFilePath)
{
    if (m_filePath.isEmpty() || !QFile::exists(m_filePath) || targetFilePath.isEmpty()) {
        return false;
    }
    if (m_canvas) {
        m_canvas->commitActiveFormField();
    }
    // If interactive AcroForm fields were modified in memory, serialize via Poppler WithChanges
    if (m_formModified && m_doc && m_extractedP7mTempPath.isEmpty()) {
        int rot = m_rotationDegrees;
        const bool ok = PdfDocumentOps::saveDocumentWithRotation(m_doc.get(), m_filePath, targetFilePath, rot);
        if (ok) {
            if (QFileInfo(targetFilePath).canonicalFilePath() == QFileInfo(m_filePath).canonicalFilePath()) {
                m_formModified = false;
            }
            updateFormBannerState(tr("Form saved to %1.").arg(QFileInfo(targetFilePath).fileName()));
        }
        return ok;
    }

    // When saving a .p7m document as a plain .pdf, export the extracted inner PDF rather than raw CMS bytes
    const QString sourcePath = (!m_extractedP7mTempPath.isEmpty() &&
                                QFile::exists(m_extractedP7mTempPath) &&
                                targetFilePath.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive))
                                   ? m_extractedP7mTempPath
                                   : m_filePath;
    if (QFile::exists(targetFilePath)) {
        QFile::remove(targetFilePath);
    }
    return QFile::copy(sourcePath, targetFilePath);
}

void PdfBaseViewer::updateFormBannerState(const QString &statusOverride)
{
    if (!m_formBanner) return;
    if ((!m_hasInteractiveForms && !m_hasSignatureFields) || m_isEditMode) {
        m_formBanner->hide();
        return;
    }

    const bool isP7m = !m_extractedP7mTempPath.isEmpty();
    if (!m_formFillingActive) {
        if (!statusOverride.isEmpty()) {
            m_lblFormBanner->setText(statusOverride);
        } else if (m_hasInteractiveForms && m_hasSignatureFields) {
            m_lblFormBanner->setText(tr("This document contains interactive form and signature fields."));
        } else if (m_hasSignatureFields) {
            m_lblFormBanner->setText(tr("This document contains signature fields."));
        } else {
            m_lblFormBanner->setText(tr("This document contains interactive form fields."));
        }
        m_btnFillForm->setVisible(m_hasInteractiveForms);
        m_btnSignForm->setVisible(m_hasSignatureFields && !isP7m);
        m_btnVerifySigs->setVisible(m_hasSignatureFields);
        m_btnSaveForm->setVisible(false);
        m_btnSaveFormAs->setVisible(false);
        m_btnCloseForm->setVisible(false);
        m_btnDismissFormBanner->setVisible(true);
    } else {
        if (!statusOverride.isEmpty()) {
            m_lblFormBanner->setText(statusOverride);
        } else if (m_formModified) {
            m_lblFormBanner->setText(tr("Form modified — save your changes before closing."));
        } else {
            m_lblFormBanner->setText(tr("Form filling active — click a field to edit or press Tab to jump."));
        }
        m_btnFillForm->setVisible(false);
        m_btnSignForm->setVisible(m_hasSignatureFields && !isP7m);
        m_btnVerifySigs->setVisible(false);
        m_btnSaveForm->setVisible(true);
        m_btnSaveForm->setEnabled(m_formModified);
        m_btnSaveFormAs->setVisible(true);
        m_btnCloseForm->setVisible(true);
        m_btnDismissFormBanner->setVisible(false);
    }

    m_formBanner->show();
}

void PdfBaseViewer::setFormFillingMode(bool active)
{
    if (!m_hasInteractiveForms && active) return;
    m_formFillingActive = active;
    if (m_canvas) {
        m_canvas->setFormFillingActive(active);
    }
    updateFormBannerState();
}

void PdfBaseViewer::onSaveFormClicked()
{
    if (m_canvas) {
        m_canvas->commitActiveFormField();
    }
    const QFileInfo fi(m_filePath);
    if (!fi.isWritable() || !m_extractedP7mTempPath.isEmpty()) {
        onSaveFormAsClicked();
        return;
    }
    save();
}

bool PdfBaseViewer::onSaveFormAsClicked()
{
    flushPendingEdits();
    const QFileInfo fi(m_filePath);
    const QString suggested = fi.dir().filePath(fi.completeBaseName() + QStringLiteral("_filled.pdf"));
    const QString target = QFileDialog::getSaveFileName(
        this,
        tr("Save Filled Form"),
        suggested,
        tr("PDF Files (*.pdf)"));
    if (target.isEmpty()) return false;
    return saveAs(target);
}

void PdfBaseViewer::onCloseFormClicked()
{
    flushPendingEdits();
    if (!m_formModified) {
        setFormFillingMode(false);
        return;
    }

    // Native themed BubezView confirmation dialog (FramelessDialog + ThemeManager tokens)
    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString secBg = isDark ? QStringLiteral("#334155") : QStringLiteral("#e2e8f0");
    const QString secHover = isDark ? QStringLiteral("#475569") : QStringLiteral("#cbd5e1");
    const QString secBorder = isDark ? QStringLiteral("#475569") : QStringLiteral("#cbd5e1");
    const QString secStyle = QStringLiteral(
        "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 14px; font-weight: 500; min-height: 20px; }"
        "QPushButton:hover { background-color: %4; }")
        .arg(secBg, textCol, secBorder, secHover);

    FramelessDialog dlg(this);
    dlg.setWindowTitle(tr("Save Form Changes?"));
    dlg.setMinimumWidth(420);

    QVBoxLayout *lay = dlg.contentLayout();
    lay->setSpacing(14);
    auto *msg = new QLabel(
        tr("You have unsaved changes in this interactive form. What would you like to do?"), &dlg);
    msg->setWordWrap(true);
    msg->setStyleSheet(QStringLiteral("color: %1; font-size: 13px; background: transparent;").arg(textCol));
    lay->addWidget(msg);

    enum Choice { Cancel = 0, Save, SaveAs, Discard };
    int choice = Cancel;

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *btnDiscard = new QPushButton(tr("Discard"), &dlg);
    btnDiscard->setCursor(Qt::PointingHandCursor);
    btnDiscard->setStyleSheet(secStyle);
    connect(btnDiscard, &QPushButton::clicked, &dlg, [&]() { choice = Discard; dlg.accept(); });

    auto *btnSaveAs = new QPushButton(tr("Save As..."), &dlg);
    btnSaveAs->setCursor(Qt::PointingHandCursor);
    btnSaveAs->setStyleSheet(secStyle);
    connect(btnSaveAs, &QPushButton::clicked, &dlg, [&]() { choice = SaveAs; dlg.accept(); });

    auto *btnSave = new QPushButton(tr("Save"), &dlg);
    btnSave->setCursor(Qt::PointingHandCursor);
    btnSave->setDefault(true);
    btnSave->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: #2563eb; color: #ffffff; border: none; border-radius: 6px; padding: 6px 14px; font-weight: 600; min-height: 20px; }"
        "QPushButton:hover { background-color: #1d4ed8; }"));
    connect(btnSave, &QPushButton::clicked, &dlg, [&]() { choice = Save; dlg.accept(); });

    btnRow->addWidget(btnDiscard);
    btnRow->addWidget(btnSaveAs);
    btnRow->addWidget(btnSave);
    lay->addLayout(btnRow);

    if (dlg.exec() != QDialog::Accepted || choice == Cancel) {
        return;
    }

    if (choice == Save) {
        onSaveFormClicked();
        if (!m_formModified) {
            setFormFillingMode(false);
        }
    } else if (choice == SaveAs) {
        if (onSaveFormAsClicked()) {
            m_formModified = false;
            setFormFillingMode(false);
        }
    } else if (choice == Discard) {
        const QString path = m_filePath;
        const int savedPage = m_currentPage;
        m_formModified = false;
        setFormFillingMode(false);
        if (!path.isEmpty()) {
            if (!m_activePassword.isEmpty()) setNextLoadPassword(m_activePassword);
            loadFile(path);
            if (savedPage > 0 && savedPage < m_pageCount) {
                scrollToPage(savedPage);
            }
        }
    }
}

void PdfBaseViewer::printDocument()
{
    if (!m_doc || m_pageCount <= 0) return;

    QPrinter printer(QPrinter::HighResolution);
    printer.setDocName(QFileInfo(m_filePath).fileName());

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

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    QPainter painter(&printer);
    int fromPage = (printer.fromPage() > 0) ? printer.fromPage() - 1 : 0;
    int toPage = (printer.toPage() > 0 && printer.toPage() <= m_pageCount) ? printer.toPage() - 1 : m_pageCount - 1;

    for (int i = fromPage; i <= toPage; ++i) {
        if (i > fromPage) {
            printer.newPage();
        }
        std::unique_ptr<Poppler::Page> page(m_doc->page(i));
        if (!page) continue;

        QRect pageRect = printer.pageLayout().paintRectPixels(printer.resolution());
        double dpiX = (double)pageRect.width() / (page->pageSize().width() / 72.0);
        double dpiY = (double)pageRect.height() / (page->pageSize().height() / 72.0);
        double dpi = std::min(dpiX, dpiY);

        QImage img = page->renderToImage(dpi, dpi);
        if (!img.isNull()) {
            painter.drawImage(pageRect.topLeft(), img);
        }
    }
}

bool PdfBaseViewer::saveCurrentPageAsPdf(const QString &outputPath, QString *errorMsg)
{
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) {
        if (errorMsg) *errorMsg = tr("No active page to export.");
        return false;
    }

    const QString effectivePdfPath = (!m_extractedP7mTempPath.isEmpty() && QFile::exists(m_extractedP7mTempPath))
                                         ? m_extractedP7mTempPath
                                         : m_filePath;
    if (!effectivePdfPath.isEmpty() && QFile::exists(effectivePdfPath)) {
        QString qpdfErr;
        if (PdfDocumentOps::extractSinglePageToPdf(effectivePdfPath, m_currentPage, outputPath, qpdfErr, m_activePassword)) {
            return true;
        }
    }

    std::unique_ptr<Poppler::Page> page(m_doc->page(m_currentPage));
    if (!page) {
        if (errorMsg) *errorMsg = tr("Could not access current page.");
        return false;
    }

    QSizeF pSizePoints = page->pageSize();
    if (m_rotationDegrees == 90 || m_rotationDegrees == 270) {
        pSizePoints.transpose();
    }

    QPdfWriter writer(outputPath);
    writer.setPageSize(QPageSize(pSizePoints, QPageSize::Point));
    writer.setResolution(300);

    QPainter painter(&writer);
    if (!painter.isActive()) {
        if (errorMsg) *errorMsg = tr("Failed to initialize PDF writer.");
        return false;
    }

    QImage img = renderCurrentPageForOcr(300);
    if (img.isNull()) {
        if (errorMsg) *errorMsg = tr("Failed to render page image.");
        return false;
    }

    painter.drawImage(writer.pageLayout().paintRectPixels(300), img);
    painter.end();
    return true;
}

bool PdfBaseViewer::saveCurrentPageAsImage(const QString &outputPath, const QString &format, int dpi, QString *errorMsg)
{
    QImage img = renderCurrentPageForOcr(dpi);
    if (img.isNull()) {
        if (errorMsg) *errorMsg = tr("Failed to render page.");
        return false;
    }
    bool ok = img.save(outputPath, format.toLatin1().constData());
    if (!ok && errorMsg) {
        *errorMsg = tr("Failed to write image file.");
    }
    return ok;
}

void PdfBaseViewer::updateTheme()
{
    ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    bool isDark = ThemeManager::isDark(preset);
    QString bgCanvas;
    QString bgHud;
    QString borderHud;
    QString textHud;

    if (preset == ThemePreset::ZincGray) {
        bgCanvas = QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #3e3f44, stop:0.5 #343539, stop:1 #2b2c30)");
        bgHud = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(88, 89, 96, 0.94), stop:1 rgba(54, 55, 59, 0.96))");
        borderHud = QStringLiteral("rgba(255, 255, 255, 0.20)");
        textHud = QStringLiteral("#ffffff");
    } else if (isDark) {
        bgCanvas = QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #1e2538, stop:0.5 #151a28, stop:1 #0e121c)");
        bgHud = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(30, 41, 59, 0.94), stop:1 rgba(15, 23, 42, 0.96))");
        borderHud = QStringLiteral("rgba(255, 255, 255, 0.14)");
        textHud = QStringLiteral("#f8fafc");
    } else {
        bgCanvas = QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #edf0f4, stop:0.5 #e2e6eb, stop:1 #d6dbe2)");
        bgHud = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(255, 255, 255, 0.94), stop:1 rgba(235, 239, 245, 0.96))");
        borderHud = QStringLiteral("rgba(15, 23, 42, 0.12)");
        textHud = QStringLiteral("#1e293b");
    }

    if (m_formBanner) {
        const QString bannerBg = isDark ? QStringLiteral("rgba(30, 58, 138, 0.34)") : QStringLiteral("rgba(219, 234, 254, 0.92)");
        const QString bannerBorder = isDark ? QStringLiteral("rgba(96, 165, 250, 0.35)") : QStringLiteral("rgba(59, 130, 246, 0.35)");
        const QString secBg = isDark ? QStringLiteral("rgba(255, 255, 255, 0.08)") : QStringLiteral("rgba(15, 23, 42, 0.06)");
        const QString secHover = isDark ? QStringLiteral("rgba(255, 255, 255, 0.16)") : QStringLiteral("rgba(15, 23, 42, 0.12)");
        m_formBanner->setStyleSheet(QStringLiteral(
            "QFrame#PdfFormBanner { background: %1; border-bottom: 1px solid %2; }"
            "QLabel#PdfFormBannerLabel { color: %3; font-size: 12.5px; font-weight: 500; background: transparent; }"
            "QPushButton#PdfFormPrimaryBtn { background: #2563eb; color: #ffffff; border: none; border-radius: 6px; padding: 0 12px; font-size: 12px; font-weight: 600; }"
            "QPushButton#PdfFormPrimaryBtn:hover { background: #1d4ed8; }"
            "QPushButton#PdfFormPrimaryBtn:disabled { background: rgba(37, 99, 235, 0.42); color: rgba(255, 255, 255, 0.65); }"
            "QPushButton#PdfFormSecondaryBtn { background: %4; color: %3; border: 1px solid %2; border-radius: 6px; padding: 0 10px; font-size: 12px; font-weight: 500; }"
            "QPushButton#PdfFormSecondaryBtn:hover { background: %5; }"
            "QToolButton#PdfFormDismissBtn { background: transparent; color: %3; border: none; border-radius: 6px; font-size: 13px; }"
            "QToolButton#PdfFormDismissBtn:hover { background: %5; }")
            .arg(bannerBg, bannerBorder, textHud, secBg, secHover));
    }

    if (m_scrollArea) {
        m_scrollArea->setStyleSheet(
            QString("QScrollArea { background: %1; border: none; }\n").arg(bgCanvas) +
            ThemeManager::scrollBarStyleSheet(preset)
        );
    }

    if (m_hudPill) {
        m_hudPill->setStyleSheet(QString(
            "QWidget#PdfBaseHudPill {"
            "  background: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 18px;"
            "}"
            "QToolButton, QLabel {"
            "  color: %3;"
            "  border: none;"
            "  background: transparent;"
            "  font-size: 11px;"
            "}"
            "QToolButton:hover {"
            "  background-color: rgba(56, 189, 248, 0.22);"
            "  border-radius: 14px;"
            "}"
            "QToolButton:checked {"
            "  background-color: rgba(59, 130, 246, 0.30);"
            "  border-radius: 14px;"
            "}"
            "QSpinBox {"
            "  background-color: transparent;"
            "  color: %3;"
            "  border: 1px solid %2;"
            "  border-radius: 8px;"
            "  font-weight: 600;"
            "}"
        ).arg(bgHud, borderHud, textHud));

        if (m_btnThumbnails) {
            m_btnThumbnails->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Grid, QColor(textHud), 14));
            m_btnThumbnails->setIconSize(QSize(14, 14));
        }
        if (m_btnPrev) {
            m_btnPrev->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::ChevronLeft, QColor(textHud), 14));
            m_btnPrev->setIconSize(QSize(14, 14));
        }
        if (m_btnNext) {
            m_btnNext->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::ChevronRight, QColor(textHud), 14));
            m_btnNext->setIconSize(QSize(14, 14));
        }
    }

    if (m_thumbStripPanel) {
        m_thumbStripPanel->setStyleSheet(QString(
            "QWidget#PdfBaseThumbStrip {"
            "  background: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 14px;"
            "}"
            "QListWidget#PdfBaseThumbList {"
            "  background: transparent;"
            "  border: none;"
            "  color: %3;"
            "  font-size: 11px;"
            "  outline: none;"
            "}"
            "QListWidget#PdfBaseThumbList::item {"
            "  border-radius: 8px;"
            "  padding: 4px 2px;"
            "  color: %3;"
            "  border: 1.5px solid transparent;"
            "}"
            "QListWidget#PdfBaseThumbList::item:hover {"
            "  background: rgba(56, 189, 248, 0.16);"
            "}"
            "QListWidget#PdfBaseThumbList::item:selected {"
            "  background: rgba(59, 130, 246, 0.24);"
            "  border: 1.5px solid #3b82f6;"
            "  color: %3;"
            "}"
        ).arg(bgHud, borderHud, textHud) + ThemeManager::scrollBarStyleSheet(preset));
    }
}

void PdfBaseViewer::repositionHud()
{
    if (!m_hudPill) return;
    m_hudPill->raise();
    int hudW = m_hudPill->sizeHint().width() + 10;
    int x = std::max(20, (width() - hudW) / 2);
    int y = height() - m_hudPill->height() - 20;
    m_hudPill->setGeometry(x, y, hudW, m_hudPill->height());

    if (m_thumbStripPanel && m_thumbStripPanel->isVisible()) {
        const int stripH = m_thumbStripPanel->height();
        const int maxStripW = std::max(220, width() - 32);
        const int idealStripW = std::max(240, m_pageCount * 94 + 28);
        const int stripW = std::min(maxStripW, std::min(idealStripW, 920));
        const int sx = std::max(16, (width() - stripW) / 2);
        const int sy = std::max(12, y - stripH - 10);
        m_thumbStripPanel->setGeometry(sx, sy, stripW, stripH);
        m_thumbStripPanel->raise();
        renderVisibleThumbnails();
    }
}

void PdfBaseViewer::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    repositionHud();
}

void PdfBaseViewer::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (layout()) {
        layout()->activate();
    }
    if (m_fitToPageMode || m_fitToWidthMode) {
        updateCanvasLayout();
        scrollToPage(m_currentPage);
    }
    repositionHud();
}

bool PdfBaseViewer::eventFilter(QObject *watched, QEvent *event)
{
    // Convert vertical mouse wheel into smooth horizontal scrolling inside the thumbnail strip
    if (m_thumbList && watched == m_thumbList->viewport()) {
        if (event->type() == QEvent::Wheel) {
            auto *we = static_cast<QWheelEvent *>(event);
            if (QScrollBar *hbar = m_thumbList->horizontalScrollBar()) {
                const int delta = (we->angleDelta().y() != 0) ? we->angleDelta().y() : we->angleDelta().x();
                hbar->setValue(hbar->value() - delta);
                renderVisibleThumbnails();
            }
            return true;
        }
    }

    // Dismiss thumbnail strip on Escape or when clicking on the PDF canvas outside the strip
    if (m_thumbStripPanel && m_thumbStripPanel->isVisible()) {
        if (event->type() == QEvent::KeyPress) {
            auto *ke = static_cast<QKeyEvent *>(event);
            if (ke->key() == Qt::Key_Escape) {
                hideThumbnailStrip();
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonPress && watched == m_canvas) {
            hideThumbnailStrip();
        }
    }

    if (m_scrollArea && watched == m_scrollArea->viewport()) {
        if (event->type() == QEvent::Resize) {
            if (m_fitToPageMode || m_fitToWidthMode) {
                updateCanvasLayout();
            }
        }
    }
    if (event->type() == QEvent::MouseMove || event->type() == QEvent::Wheel) {
        if (m_hudPill && (m_hudOpacity->opacity() < 0.95 || (m_hudTimer && !m_hudTimer->isActive()))) {
            showHud(true);
        }
    }
    return QWidget::eventFilter(watched, event);
}

void PdfBaseViewer::onTocItemActivated(const QModelIndex &index)
{
    QVariant pageData = index.data(Qt::UserRole);
    if (pageData.isValid()) {
        int targetPage = pageData.toInt();
        if (targetPage >= 1 && targetPage <= m_pageCount) {
            scrollToPage(targetPage - 1);
        }
    }
}

void PdfBaseViewer::onCanvasPageScrolled(int pageIndex)
{
    if (pageIndex >= 0 && pageIndex < m_pageCount && pageIndex != m_currentPage) {
        m_currentPage = pageIndex;
        updateNavControls();
        emit pageChanged(m_currentPage + 1, m_pageCount);
        if (m_pageChangedCallback) {
            m_pageChangedCallback(m_currentPage + 1, m_pageCount);
        }
    }
}

void PdfBaseViewer::onCanvasSelectionChanged(bool hasSelection)
{
    emit selectionChanged(hasSelection);
    if (m_selectionChangedCallback) {
        m_selectionChangedCallback();
    }
}

void PdfBaseViewer::populateOutline()
{
    m_tocModel->clear();
    if (!m_doc) {
        m_hasOutline = false;
        m_tocContainer->hide();
        emit outlineAvailabilityChanged(false);
        return;
    }

    QVector<Poppler::OutlineItem> rootItems = m_doc->outline();
    if (rootItems.isEmpty()) {
        m_hasOutline = false;
        m_tocContainer->hide();
        emit outlineAvailabilityChanged(false);
        return;
    }

    m_hasOutline = true;
    buildOutlineBranch(m_tocModel->invisibleRootItem(), rootItems);
    emit outlineAvailabilityChanged(true);
}

void PdfBaseViewer::buildOutlineBranch(QStandardItem *parentItem, const QVector<Poppler::OutlineItem> &items)
{
    for (const auto &item : items) {
        if (item.isNull()) continue;

        QStandardItem *treeItem = new QStandardItem(item.name());
        auto dest = item.destination();
        if (dest) {
            treeItem->setData(dest->pageNumber(), Qt::UserRole);
        }
        parentItem->appendRow(treeItem);

        if (item.hasChildren()) {
            buildOutlineBranch(treeItem, item.children());
        }
    }
}

void PdfBaseViewer::updateNavControls()
{
    if (m_pageCount > 0) {
        QSignalBlocker b(m_spinPage);
        m_spinPage->setRange(1, m_pageCount);
        m_spinPage->setValue(m_currentPage + 1);
        m_lblPageCount->setText(tr("of %1").arg(m_pageCount));
        m_btnPrev->setEnabled(m_currentPage > 0);
        m_btnNext->setEnabled(m_currentPage + 1 < m_pageCount);
    } else {
        m_spinPage->setRange(1, 1);
        m_spinPage->setValue(1);
        m_lblPageCount->setText(tr("of 0"));
        m_btnPrev->setEnabled(false);
        m_btnNext->setEnabled(false);
    }

    if (m_btnThumbnails) {
        const bool showBtn = (m_pageCount > 1 && !m_isEditMode);
        m_btnThumbnails->setVisible(showBtn);
        if (!showBtn) {
            hideThumbnailStrip();
        }
    }
    syncThumbnailSelection(m_currentPage);
}

void PdfBaseViewer::showHud(bool autoHide)
{
    if (!m_hudPill) return;

    repositionHud();

    if (m_hudOpacity->opacity() < 0.95) {
        m_hudAnim->stop();
        m_hudAnim->setStartValue(m_hudOpacity->opacity());
        m_hudAnim->setEndValue(1.0);
        m_hudAnim->start();
    }

    if (autoHide && m_hudTimer && (!m_thumbStripPanel || !m_thumbStripPanel->isVisible())) {
        m_hudTimer->start();
    }
}

void PdfBaseViewer::hideHud()
{
    if (!m_hudPill || m_hudPill->underMouse()) return;
    if (m_thumbStripPanel && m_thumbStripPanel->isVisible()) return;

    m_hudAnim->stop();
    m_hudAnim->setStartValue(m_hudOpacity->opacity());
    m_hudAnim->setEndValue(0.0);
    m_hudAnim->start();
}

void PdfBaseViewer::toggleThumbnailStrip()
{
    if (!m_thumbStripPanel || !m_doc || m_pageCount <= 1) return;

    if (m_thumbStripPanel->isVisible()) {
        hideThumbnailStrip();
        return;
    }

    if (!m_thumbnailsPopulated) {
        rebuildThumbnailList();
    }

    m_thumbStripPanel->show();
    if (m_btnThumbnails) {
        QSignalBlocker b(m_btnThumbnails);
        m_btnThumbnails->setChecked(true);
    }
    if (m_hudTimer) m_hudTimer->stop();
    repositionHud();
    syncThumbnailSelection(m_currentPage);
    renderVisibleThumbnails();
}

void PdfBaseViewer::hideThumbnailStrip()
{
    if (m_thumbStripPanel && m_thumbStripPanel->isVisible()) {
        m_thumbStripPanel->hide();
    }
    if (m_btnThumbnails) {
        QSignalBlocker b(m_btnThumbnails);
        m_btnThumbnails->setChecked(false);
    }
    if (m_hudTimer && m_hudPill && m_hudOpacity && m_hudOpacity->opacity() > 0.1) {
        m_hudTimer->start();
    }
}

void PdfBaseViewer::rebuildThumbnailList()
{
    if (!m_thumbList || !m_doc) return;
    m_thumbList->clear();

    // Create a clean lightweight white page placeholder icon so populating hundreds of pages is O(N) instantaneous
    QPixmap placeholder(72, 94);
    placeholder.fill(Qt::white);
    {
        QPainter p(&placeholder);
        p.setPen(QColor(148, 163, 184, 140));
        p.drawRect(0, 0, placeholder.width() - 1, placeholder.height() - 1);
    }
    const QIcon placeholderIcon(placeholder);

    for (int i = 0; i < m_pageCount; ++i) {
        auto *item = new QListWidgetItem(placeholderIcon, QString::number(i + 1));
        item->setData(Qt::UserRole, i);
        item->setData(Qt::UserRole + 1, false); // Not yet rendered
        item->setTextAlignment(Qt::AlignHCenter | Qt::AlignBottom);
        m_thumbList->addItem(item);
    }
    m_thumbnailsPopulated = true;
}

void PdfBaseViewer::renderVisibleThumbnails()
{
    if (!m_doc || !m_thumbList || !m_thumbStripPanel || !m_thumbStripPanel->isVisible() || m_pageCount <= 0) {
        return;
    }

    const QRect vpRect = m_thumbList->viewport()->rect();
    if (vpRect.isEmpty()) return;

    // Determine visible horizontal range plus a small +/-2 page prefetch buffer
    int firstVis = -1;
    int lastVis = -1;
    for (int i = 0; i < m_thumbList->count(); ++i) {
        const QRect r = m_thumbList->visualItemRect(m_thumbList->item(i));
        if (r.right() >= vpRect.left() && r.left() <= vpRect.right()) {
            if (firstVis < 0) firstVis = i;
            lastVis = i;
        } else if (firstVis >= 0) {
            break;
        }
    }
    if (firstVis < 0) {
        firstVis = std::clamp(m_currentPage, 0, m_pageCount - 1);
        lastVis = firstVis;
    }

    const int startIdx = std::max(0, firstVis - 2);
    const int endIdx = std::min(m_thumbList->count() - 1, lastVis + 2);

    Poppler::Page::Rotation popplerRot = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) popplerRot = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) popplerRot = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) popplerRot = Poppler::Page::Rotate270;

    const double dpr = (devicePixelRatioF() > 0.0) ? devicePixelRatioF() : 1.0;

    for (int i = startIdx; i <= endIdx; ++i) {
        QListWidgetItem *item = m_thumbList->item(i);
        if (!item || item->data(Qt::UserRole + 1).toBool()) continue;

        std::unique_ptr<Poppler::Page> page(m_doc->page(i));
        if (!page) continue;

        QSizeF ptSize = page->pageSizeF();
        if (m_rotationDegrees == 90 || m_rotationDegrees == 270) {
            ptSize.transpose();
        }
        const double scaleW = (72.0 * dpr) / std::max(1.0, ptSize.width());
        const double scaleH = (94.0 * dpr) / std::max(1.0, ptSize.height());
        const double targetDpi = std::clamp(72.0 * std::min(scaleW, scaleH), 12.0, 96.0);

        QImage rendered = page->renderToImage(targetDpi, targetDpi, -1, -1, -1, -1, popplerRot);
        if (!rendered.isNull()) {
            rendered.setDevicePixelRatio(dpr);
            QPixmap pix = QPixmap::fromImage(rendered);
            item->setIcon(QIcon(pix));
            item->setData(Qt::UserRole + 1, true);
        }
    }
}

void PdfBaseViewer::syncThumbnailSelection(int pageIndex)
{
    if (!m_thumbList || !m_thumbnailsPopulated || pageIndex < 0 || pageIndex >= m_thumbList->count()) {
        return;
    }
    QSignalBlocker b(m_thumbList);
    QListWidgetItem *item = m_thumbList->item(pageIndex);
    if (item && m_thumbList->currentItem() != item) {
        m_thumbList->setCurrentItem(item);
        if (m_thumbStripPanel && m_thumbStripPanel->isVisible()) {
            m_thumbList->scrollToItem(item, QAbstractItemView::PositionAtCenter);
            renderVisibleThumbnails();
        }
    }
}

void PdfBaseViewer::onThumbnailClicked(QListWidgetItem *item)
{
    if (!item) return;
    const int pageIndex = item->data(Qt::UserRole).toInt();
    if (pageIndex >= 0 && pageIndex < m_pageCount) {
        scrollToPage(pageIndex);
    }
}

void PdfBaseViewer::setEditMode(bool editMode)
{
    m_isEditMode = editMode;
    if (editMode) {
        hideThumbnailStrip();
        if (m_canvas) {
            m_canvas->commitActiveFormField();
            m_canvas->setFormFillingActive(false);
        }
        m_formFillingActive = false;
    }
    if (m_canvas) {
        m_canvas->setEditMode(editMode);
    }
    if (m_editorOverlay) {
        m_editorOverlay->setVisible(editMode);
    }
    updateFormBannerState();
    updateNavControls();
}

void PdfBaseViewer::setEditorOverlay(QWidget *overlay)
{
    m_editorOverlay = overlay;
    if (m_canvas) {
        m_canvas->setEditorOverlay(overlay);
    }
}
