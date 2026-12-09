/**
 * @file pdf_page_widget.cpp
 * @brief Core layout, page rendering cache, zoom/rescale, and paintEvent for PdfPageWidget.
 */

#include "pdf_page_widget.h"
#include "pdf_acroform_controller.h"
#include "pdf_canvas_tools.h"
#include "pdf_document_ops.h"
#include "theme_manager.h"
#include "pdf_watermark_dialog.h"
#include "pdf_signature_dialog.h"
#include <QFileDialog>
#include <poppler/qt6/poppler-qt6.h>
#include <poppler/qt6/poppler-form.h>

#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QApplication>
#include <QClipboard>
#include <QSettings>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QPushButton>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QLineEdit>
#include <QTextEdit>
#include <QToolTip>
#include <QStandardPaths>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QJsonObject>
#include <QJsonDocument>
#include <QFontInfo>
#include <QFontDatabase>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstdint>


PdfPageWidget::PdfPageWidget(QWidget *parent)
    : QWidget(parent)
    , m_scaleX(1.0)
    , m_scaleY(1.0)
    , m_toolMode(PdfToolMode::SelectText)
    , m_transformBox(nullptr)
    , m_isSelecting(false)
    , m_isPanning(false)
    , m_isDraggingTool(false)
    , m_hasAreaSelection(false)
    , m_shapeType(0)
    , m_shapeStrokeWidth(2)
    , m_shapeStrokeColor(Qt::red)
    , m_shapeFillColor(Qt::transparent)
    , m_highlighterColor(QColor(255, 235, 59))
    , m_highlighterOpacity(0.40)
    , m_continuousMode(false)
{
    m_acroForm = new PdfAcroFormController(this);
    m_acroForm->setOnPageModified([this](int pageIndex) {
        m_pageCache.remove(pageIndex);
        emit formFieldModified();
        update();
    });
    m_acroForm->setOnSignatureFieldClicked([this](int pageIndex, const QRectF &normRect) {
        emit signatureFieldClicked(pageIndex, normRect);
    });
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::IBeamCursor);
    setAcceptDrops(true);

    // Initialize hardware profile page cache limit and RAM budget
    refreshCacheLimits();

    // Debounced crisp re-render timer for smooth 60 FPS wheel/pinch zoom gestures
    m_zoomDebounceTimer = new QTimer(this);
    m_zoomDebounceTimer->setSingleShot(true);
    m_zoomDebounceTimer->setInterval(110);
    connect(m_zoomDebounceTimer, &QTimer::timeout, this, [this]() {
        if (!m_doc || m_pageLayouts.isEmpty()) return;
        m_needsCrispRerender = false;
        m_pageCache.clear();
        refreshActivePageData();
        update();
    });

    // Idle adjacent-page pre-render timer: warms +1, -1, +2 pages one per tick after paint settles
    m_prerenderTimer = new QTimer(this);
    m_prerenderTimer->setSingleShot(true);
    m_prerenderTimer->setInterval(45);
    connect(m_prerenderTimer, &QTimer::timeout, this, [this]() {
        if (!m_doc || m_pageLayouts.isEmpty() || (m_zoomDebounceTimer && m_zoomDebounceTimer->isActive())) {
            return;
        }
        const int total = m_pageLayouts.size();
        const int candidates[3] = { m_activePageIndex + 1, m_activePageIndex - 1, m_activePageIndex + 2 };
        for (int idx : candidates) {
            if (idx >= 0 && idx < total && !m_pageCache.contains(idx)) {
                renderPageIntoCache(idx);
                m_prerenderTimer->start();
                break;
            }
        }
    });

    // Initialize 8-handle transformation box overlay
    m_transformBox = new PdfTransformBox(this);
    m_transformBox->hide();

    connect(m_transformBox, &PdfTransformBox::applied, this, &PdfPageWidget::onTransformBoxApplied);
    connect(m_transformBox, &PdfTransformBox::applyAndContinue, this, &PdfPageWidget::onTransformBoxApplyAndContinue);
    connect(m_transformBox, &PdfTransformBox::cancelled, this, &PdfPageWidget::onTransformBoxCancelled);
    connect(m_transformBox, &PdfTransformBox::editRequested, this, &PdfPageWidget::onTransformBoxEditRequested);
    connect(m_transformBox, &PdfTransformBox::copyAreaTextRequested, this, &PdfPageWidget::copySelectedAreaText);
    connect(m_transformBox, &PdfTransformBox::copyAreaRequested, this, &PdfPageWidget::copySelectedAreaImage);
    connect(m_transformBox, &PdfTransformBox::ocrAreaRequested, this, &PdfPageWidget::ocrSelectedArea);
    connect(m_transformBox, &PdfTransformBox::undoRequested, this, &PdfPageWidget::undoRequested);
    connect(m_transformBox, &PdfTransformBox::redoRequested, this, &PdfPageWidget::redoRequested);
    connect(m_transformBox, &PdfTransformBox::geometryChanged, this, &PdfPageWidget::updateTransformBoxCollision);
    connect(m_transformBox, &PdfTransformBox::imageScaleChanged, this, &PdfPageWidget::imageEditScaleChanged);
    connect(m_transformBox, &PdfTransformBox::placementModeChanged, this, [this](bool isPlacement) {
        if (isPlacement) {
            emit inPlaceTextEditFinished();
        } else {
            emit inPlaceTextEditStarted(m_transformBox->text(), m_transformBox->textFont(),
                                        m_transformBox->textColor(), m_transformBox->textBgMode(),
                                        m_pendingErasedBgColor);
        }
    });
}

PdfPageWidget::~PdfPageWidget() = default;

void PdfPageWidget::commitActiveFormField()
{
    if (m_acroForm) {
        m_acroForm->closeEditor(true);
    }
}

void PdfPageWidget::clear()
{
    if (m_acroForm) m_acroForm->clear(false);
    m_textBoxes.clear();
    m_selectedIndices.clear();
    m_isSelecting = false;
    m_isDraggingTool = false;
    m_hasAreaSelection = false;
    m_selectedAreaRect = QRect();

    if (m_transformBox) {
        m_transformBox->dismiss();
    }

    if (m_zoomDebounceTimer) m_zoomDebounceTimer->stop();
    if (m_prerenderTimer) m_prerenderTimer->stop();
    m_pageBaseSizes.clear();
    m_pageLayouts.clear();
    m_pageCache.clear();
    m_searchHighlightPage = -1;
    m_searchHighlightPointRect = QRectF();
    clearPendingErasedState();
    m_permanentlyErasedBoxIndices.clear();
    m_doc = nullptr;
    setFixedSize(0, 0);
    update();
    emit selectionChanged(false);
}

void PdfPageWidget::setDocument(Poppler::Document *doc, double zoomFactor, bool fitToWidth, int rotationDegrees, int availWidth)
{
    const bool sameParams = (!m_needsCrispRerender &&
                             m_doc == doc &&
                             qFuzzyCompare(m_zoomFactor, zoomFactor) &&
                             m_fitToWidth == fitToWidth &&
                             m_rotationDegrees == rotationDegrees &&
                             m_availWidth == availWidth &&
                             !m_pageLayouts.isEmpty());
    if (sameParams) {
        return;
    }

    if (m_acroForm) {
        if (m_doc != doc) {
            m_acroForm->clear(false);
        } else {
            m_acroForm->closeEditor(true);
        }
    }

    if (m_zoomDebounceTimer) m_zoomDebounceTimer->stop();
    if (m_prerenderTimer) m_prerenderTimer->stop();

    const bool docChanged = (m_doc != doc);
    m_doc = doc;
    m_zoomFactor = zoomFactor;
    m_fitToWidth = fitToWidth;
    m_rotationDegrees = rotationDegrees;
    m_availWidth = availWidth;
    m_needsCrispRerender = false;

    m_pageLayouts.clear();
    m_pageCache.clear();

    if (!m_doc || m_doc->numPages() == 0) {
        m_pageBaseSizes.clear();
        setFixedSize(0, 0);
        update();
        return;
    }

    int numPages = m_doc->numPages();
    if (docChanged || m_pageBaseSizes.size() != numPages) {
        refreshCacheLimits();
        m_pageBaseSizes.clear();
        m_pageBaseSizes.reserve(numPages);
        for (int i = 0; i < numPages; ++i) {
            std::unique_ptr<Poppler::Page> p(m_doc->page(i));
            m_pageBaseSizes.append(p ? p->pageSize() : QSize(595, 842));
        }
    }

    m_pageLayouts.reserve(numPages);

    int maxPageW = 0;
    int currentY = 12;
    const int pageSpacing = 16;

    for (int i = 0; i < numPages; ++i) {
        QSize origSize = m_pageBaseSizes[i];
        if (m_rotationDegrees == 90 || m_rotationDegrees == 270) {
            origSize.transpose();
        }

        double dpiX = 96.0 * m_zoomFactor;
        double dpiY = 96.0 * m_zoomFactor;

        if (m_fitToWidth && availWidth >= 80 && origSize.width() > 0) {
            double targetDpi = (static_cast<double>(availWidth) / origSize.width()) * 72.0;
            dpiX = targetDpi * m_zoomFactor;
            dpiY = targetDpi * m_zoomFactor;
        }

        dpiX = std::max(20.0, std::min(400.0, dpiX));
        dpiY = std::max(20.0, std::min(400.0, dpiY));

        double scaleX = dpiX / 72.0;
        double scaleY = dpiY / 72.0;

        int pw = qRound(origSize.width() * scaleX);
        int ph = qRound(origSize.height() * scaleY);

        if (pw > maxPageW) {
            maxPageW = pw;
        }

        PageLayout pl;
        pl.pageIndex = i;
        pl.rect = QRect(0, currentY, pw, ph);
        pl.origSize = origSize;
        pl.scaleX = scaleX;
        pl.scaleY = scaleY;

        m_pageLayouts.append(pl);
        currentY += ph + pageSpacing;
    }

    int totalW = std::max(maxPageW + 24, availWidth);
    for (auto &pl : m_pageLayouts) {
        int x = (totalW - pl.rect.width()) / 2;
        pl.rect.moveLeft(std::max(12, x));
    }

    int totalH = currentY + 16;
    setFixedSize(totalW, totalH);

    if (m_activePageIndex < 0 || m_activePageIndex >= numPages) {
        m_activePageIndex = 0;
    }

    refreshActivePageData();
    update();
}

void PdfPageWidget::fastRescaleForWidth(int availWidth)
{
    if (!m_doc || !m_fitToWidth || m_pageLayouts.isEmpty() || availWidth < 80 || m_availWidth == availWidth) {
        return;
    }

    m_availWidth = availWidth;
    m_needsCrispRerender = true;

    int maxPageW = 0;
    int currentY = 12;
    const int pageSpacing = 16;

    for (auto &pl : m_pageLayouts) {
        if (pl.origSize.width() <= 0 || pl.origSize.height() <= 0) continue;

        double targetDpi = (static_cast<double>(availWidth) / pl.origSize.width()) * 72.0;
        double dpi = std::max(20.0, std::min(400.0, targetDpi * m_zoomFactor));
        double scale = dpi / 72.0;

        int pw = qRound(pl.origSize.width() * scale);
        int ph = qRound(pl.origSize.height() * scale);
        if (pw > maxPageW) maxPageW = pw;

        pl.rect = QRect(0, currentY, pw, ph);
        pl.scaleX = scale;
        pl.scaleY = scale;
        currentY += ph + pageSpacing;
    }

    int totalW = std::max(maxPageW + 24, availWidth);
    for (auto &pl : m_pageLayouts) {
        int x = (totalW - pl.rect.width()) / 2;
        pl.rect.moveLeft(std::max(12, x));
    }

    int totalH = currentY + 16;
    setFixedSize(totalW, totalH);
    update();
}

bool PdfPageWidget::fastRescaleForZoom(double zoomFactor, bool fitToWidth, int availWidth)
{
    if (!m_doc || m_pageLayouts.isEmpty()) {
        return false;
    }

    m_zoomFactor = zoomFactor;
    m_fitToWidth = fitToWidth;
    m_availWidth = std::max(80, availWidth);
    m_needsCrispRerender = true;
    if (m_prerenderTimer) m_prerenderTimer->stop();

    int maxPageW = 0;
    int currentY = 12;
    const int pageSpacing = 16;

    for (auto &pl : m_pageLayouts) {
        if (pl.origSize.width() <= 0 || pl.origSize.height() <= 0) continue;

        double dpi = 96.0 * m_zoomFactor;
        if (m_fitToWidth && m_availWidth >= 80) {
            double targetDpi = (static_cast<double>(m_availWidth) / pl.origSize.width()) * 72.0;
            dpi = targetDpi * m_zoomFactor;
        }
        dpi = std::clamp(dpi, 20.0, 480.0);
        double scale = dpi / 72.0;

        int pw = qRound(pl.origSize.width() * scale);
        int ph = qRound(pl.origSize.height() * scale);
        if (pw > maxPageW) maxPageW = pw;

        pl.rect = QRect(0, currentY, pw, ph);
        pl.scaleX = scale;
        pl.scaleY = scale;
        currentY += ph + pageSpacing;
    }

    int totalW = std::max(maxPageW + 24, m_availWidth);
    for (auto &pl : m_pageLayouts) {
        int x = (totalW - pl.rect.width()) / 2;
        pl.rect.moveLeft(std::max(12, x));
    }

    int totalH = currentY + 16;
    setFixedSize(totalW, totalH);

    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        m_scaleX = m_pageLayouts[m_activePageIndex].scaleX;
        m_scaleY = m_pageLayouts[m_activePageIndex].scaleY;
    }

    // Keep cached pixmaps visible while zooming, then trigger crisp Poppler re-render after 110 ms
    if (m_zoomDebounceTimer) {
        m_zoomDebounceTimer->start();
    }
    update();
    return true;
}

QPixmap PdfPageWidget::renderPageIntoCache(int pageIndex) const
{
    if (!m_doc || pageIndex < 0 || pageIndex >= m_pageLayouts.size() || pageIndex >= m_doc->numPages()) {
        return QPixmap();
    }

    std::unique_ptr<Poppler::Page> p(m_doc->page(pageIndex));
    if (!p) {
        return QPixmap();
    }

    Poppler::Page::Rotation popplerRot = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) popplerRot = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) popplerRot = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) popplerRot = Poppler::Page::Rotate270;

    const auto &pl = m_pageLayouts[pageIndex];
    const double dpr = (devicePixelRatioF() > 0.0) ? devicePixelRatioF() : 1.0;
    const double baseDpi = pl.scaleX * 72.0;
    const QSizeF ptSize = p->pageSizeF();
    const double maxPt = std::max(ptSize.width(), ptSize.height());
    const double maxDpiForPage = (maxPt > 1.0) ? (4096.0 * 72.0 / maxPt) : 360.0;

    // Render at native display pixel density with a subtle 1.15x supersample for crisp Splash text,
    // capped at 360 DPI and 4096px max side so large posters/high zoom never stall RAM or CPU.
    const double targetDpi = std::clamp(baseDpi * dpr * 1.15, 72.0, std::min(360.0, maxDpiForPage));
    const double effectiveDpr = targetDpi / std::max(1.0, baseDpi);

    QImage img = p->renderToImage(targetDpi, targetDpi, -1, -1, -1, -1, popplerRot);
    if (img.isNull()) {
        return QPixmap();
    }

    img.setDevicePixelRatio(effectiveDpr);
    QPixmap px = QPixmap::fromImage(img);
    m_pageCache.insert(pageIndex, px);

    // Bounded LRU + RAM budget eviction respecting Performance settings
    auto totalCacheBytes = [this]() -> qsizetype {
        qsizetype total = 0;
        for (auto it = m_pageCache.constBegin(); it != m_pageCache.constEnd(); ++it) {
            const QPixmap &pm = it.value();
            total += static_cast<qsizetype>(pm.width()) * pm.height() * 4;
        }
        return total;
    };

    while (m_pageCache.size() > 1 &&
           (m_pageCache.size() > m_maxCachePages || totalCacheBytes() > m_maxCacheBytes)) {
        int furthest = -1;
        int maxDist = -1;
        for (auto it = m_pageCache.constBegin(); it != m_pageCache.constEnd(); ++it) {
            if (it.key() == pageIndex) continue;
            int dist = std::abs(it.key() - m_activePageIndex);
            if (dist > maxDist) {
                maxDist = dist;
                furthest = it.key();
            }
        }
        if (furthest < 0) break;
        m_pageCache.remove(furthest);
    }

    return px;
}

void PdfPageWidget::scheduleAdjacentPrerender() const
{
    if (m_prerenderTimer && m_doc && m_pageLayouts.size() > 1) {
        if (!m_zoomDebounceTimer || !m_zoomDebounceTimer->isActive()) {
            m_prerenderTimer->start();
        }
    }
}

void PdfPageWidget::refreshActivePageData()
{
    m_textBoxes.clear();
    m_selectedIndices.clear();

    if (!m_doc || m_activePageIndex < 0 || m_activePageIndex >= m_doc->numPages()) {
        return;
    }

    std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
    if (p) {
        m_textBoxes = p->textList();
    }
    if (m_acroForm) {
        m_acroForm->ensurePageLoaded(m_doc, m_activePageIndex);
    }

    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        m_scaleX = m_pageLayouts[m_activePageIndex].scaleX;
        m_scaleY = m_pageLayouts[m_activePageIndex].scaleY;
        if (m_transformBox) {
            m_transformBox->setScaleFactor(m_scaleX);
            m_transformBox->setGeometry(m_pageLayouts[m_activePageIndex].rect);
        }
    }
}

void PdfPageWidget::setActivePage(int pageIndex)
{
    if (pageIndex < 0 || pageIndex >= m_pageLayouts.size()) return;
    if (m_activePageIndex == pageIndex) return;

    if (m_acroForm) m_acroForm->closeEditor(true);
    clearPendingErasedState();
    m_permanentlyErasedBoxIndices.clear();
    m_activePageIndex = pageIndex;
    refreshActivePageData();
    update();
    emit activePageChanged(m_activePageIndex);
}

int PdfPageWidget::pageIndexAtY(int y) const
{
    for (int i = 0; i < m_pageLayouts.size(); ++i) {
        const auto &pl = m_pageLayouts[i];
        if (y >= pl.rect.top() && y <= pl.rect.bottom() + 16) {
            return i;
        }
    }
    if (!m_pageLayouts.isEmpty()) {
        if (y < m_pageLayouts.first().rect.top()) return 0;
        if (y > m_pageLayouts.last().rect.bottom()) return m_pageLayouts.size() - 1;
    }
    return -1;
}

int PdfPageWidget::pageIndexAtPos(const QPoint &pos) const
{
    if (m_pageLayouts.isEmpty()) return -1;

    for (int i = 0; i < m_pageLayouts.size(); ++i) {
        if (m_pageLayouts[i].rect.contains(pos)) {
            return i;
        }
    }

    // If not strictly inside (e.g. user clicked in side margins or padding between pages),
    // find the page whose vertical range covers pos.y(), or the closest page
    int closest = -1;
    int minDistance = 1e9;
    for (int i = 0; i < m_pageLayouts.size(); ++i) {
        const QRect &r = m_pageLayouts[i].rect;
        if (pos.y() >= r.top() && pos.y() <= r.bottom()) {
            return i;
        }
        int dist = std::min(std::abs(pos.y() - r.top()), std::abs(pos.y() - r.bottom()));
        if (dist < minDistance) {
            minDistance = dist;
            closest = i;
        }
    }
    return closest;
}

int PdfPageWidget::pageTopY(int pageIndex) const
{
    if (pageIndex >= 0 && pageIndex < m_pageLayouts.size()) {
        return std::max(0, m_pageLayouts[pageIndex].rect.top() - 8);
    }
    return 0;
}

QRect PdfPageWidget::pageRect(int pageIndex) const
{
    if (pageIndex >= 0 && pageIndex < m_pageLayouts.size()) {
        return m_pageLayouts[pageIndex].rect;
    }
    return QRect();
}

void PdfPageWidget::refreshCacheLimits()
{
    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    const QString hw = settings.value(QStringLiteral("hardware_profile"), QStringLiteral("missing_only")).toString();
    const int prefetch = settings.value(QStringLiteral("prefetch_distance"), 1).toInt();
    const int budgetMb = settings.value(QStringLiteral("cache_budget_mb"), 128).toInt();

    if (prefetch <= 0 || budgetMb <= 0) {
        m_maxCachePages = 4;
        m_maxCacheBytes = 48LL * 1024 * 1024;
    } else if (hw == QLatin1String("all_stable") || hw == QLatin1String("all_source")) {
        m_maxCachePages = 20;
        m_maxCacheBytes = static_cast<qsizetype>(std::clamp(budgetMb, 128, 512)) * 1024LL * 1024LL;
    } else {
        m_maxCachePages = 10;
        m_maxCacheBytes = static_cast<qsizetype>(std::clamp(budgetMb, 64, 256)) * 1024LL * 1024LL;
    }
}

void PdfPageWidget::invalidatePages()
{
    if (m_prerenderTimer) m_prerenderTimer->stop();
    m_pageCache.clear();
    m_pageBaseSizes.clear();
    update();
}

void PdfPageWidget::setSearchHighlight(int pageIndex, const QRectF &pointRect)
{
    m_searchHighlightPage = pageIndex;
    m_searchHighlightPointRect = pointRect;
    update();
}

void PdfPageWidget::clearSearchHighlight()
{
    m_searchHighlightPage = -1;
    m_searchHighlightPointRect = QRectF();
    update();
}

void PdfPageWidget::updateTheme()
{
    refreshCacheLimits();
    update();
}

void PdfPageWidget::setEditMode(bool editMode)
{
    m_isEditMode = editMode;
    if (!editMode) {
        if (m_acroForm) m_acroForm->closeEditor(true);
        if (m_transformBox) {
            m_transformBox->dismiss();
        }
        setToolMode(PdfToolMode::Hand);
    } else {
        setToolMode(PdfToolMode::SelectText);
    }
    update();
}

void PdfPageWidget::setToolMode(PdfToolMode mode)
{
    if (!m_isEditMode && mode != PdfToolMode::SelectText && mode != PdfToolMode::Hand && mode != PdfToolMode::Zoom && mode != PdfToolMode::Snapshot) {
        return;
    }
    if (m_toolMode == mode) {
        // Ensure cursor is strictly synchronized with mode even if unchanged
        switch (m_toolMode) {
        case PdfToolMode::Hand:
            setCursor(Qt::OpenHandCursor);
            break;
        case PdfToolMode::SelectText:
            setCursor(Qt::IBeamCursor);
            break;
        case PdfToolMode::Zoom: {
            QPixmap zoomPix = QIcon::fromTheme("zoom-in").pixmap(24, 24);
            if (!zoomPix.isNull()) {
                setCursor(QCursor(zoomPix, 8, 8));
            } else {
                setCursor(Qt::CrossCursor);
            }
            break;
        }
        case PdfToolMode::SelectArea:
        case PdfToolMode::Snapshot:
        case PdfToolMode::Redaction:
        case PdfToolMode::Shape:
        case PdfToolMode::Highlight:
        case PdfToolMode::Watermark:
            setCursor(Qt::CrossCursor);
            break;
        case PdfToolMode::Typewriter:
        case PdfToolMode::Signature:
        case PdfToolMode::InsertImage:
            setCursor(Qt::ArrowCursor);
            break;
        }
        return;
    }

    if (m_acroForm) m_acroForm->closeEditor(true);

    m_toolMode = mode;

    switch (m_toolMode) {
    case PdfToolMode::Hand:
        setCursor(Qt::OpenHandCursor);
        break;
    case PdfToolMode::SelectText:
        setCursor(Qt::IBeamCursor);
        break;
    case PdfToolMode::Zoom: {
        QPixmap zoomPix = QIcon::fromTheme("zoom-in").pixmap(24, 24);
        if (!zoomPix.isNull()) {
            setCursor(QCursor(zoomPix, 8, 8));
        } else {
            setCursor(Qt::CrossCursor);
        }
        break;
    }
    case PdfToolMode::SelectArea:
    case PdfToolMode::Snapshot:
    case PdfToolMode::Redaction:
    case PdfToolMode::Shape:
    case PdfToolMode::Highlight:
    case PdfToolMode::Watermark:
        setCursor(Qt::CrossCursor);
        break;
    case PdfToolMode::Typewriter:
    case PdfToolMode::Signature:
    case PdfToolMode::InsertImage:
        setCursor(Qt::ArrowCursor);
        break;
    }

    emit toolModeChanged(m_toolMode);
    update();
}

void PdfPageWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_transformBox) {
        if (!m_pageLayouts.isEmpty() && m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
            m_transformBox->setGeometry(m_pageLayouts[m_activePageIndex].rect);
        } else {
            m_transformBox->setGeometry(rect());
        }
    }
}


void PdfPageWidget::paintEvent(QPaintEvent *event)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    QRect clip = event->rect();

    // 1. Fast solid canvas background matching active theme (avoids per-frame software gradient over 200k+ px)
    ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    QColor canvasBgColor(QStringLiteral("#e2e6eb"));
    if (preset == ThemePreset::ZincGray) {
        canvasBgColor = QColor(QStringLiteral("#343539"));
    } else if (preset == ThemePreset::DarkSlate) {
        canvasBgColor = QColor(QStringLiteral("#151a28"));
    } else if (preset == ThemePreset::BreezeDark) {
        canvasBgColor = QColor(QStringLiteral("#131620"));
    }
    painter.fillRect(clip, canvasBgColor);

    if (!m_doc || m_pageLayouts.isEmpty()) return;

    // 2. Render each visible page with 12px rounded corners & soft drop shadow
    for (const auto &pl : m_pageLayouts) {
        if (!pl.rect.intersects(clip)) {
            continue;
        }

        QRect pageR = pl.rect;
        const qreal pageRadius = 12.0;
        const QRectF pageF(pageR);

        // Soft multi-layer rounded drop shadow around page
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 14));
        painter.drawRoundedRect(pageF.adjusted(-4, -1, 4, 7), pageRadius + 3.0, pageRadius + 3.0);
        painter.setBrush(QColor(0, 0, 0, 26));
        painter.drawRoundedRect(pageF.adjusted(-2, 1, 2, 4), pageRadius + 1.5, pageRadius + 1.5);

        // Fetch or render page image from bounded LRU cache
        QPixmap px = m_pageCache.value(pl.pageIndex);
        if (px.isNull()) {
            px = renderPageIntoCache(pl.pageIndex);
        }

        // Clip page paper and rendered content to 12px rounded corners
        painter.save();
        QPainterPath pageClipPath;
        pageClipPath.addRoundedRect(pageF, pageRadius, pageRadius);
        painter.setClipPath(pageClipPath);
        painter.fillRect(pageR, Qt::white);
        if (!px.isNull()) {
            painter.drawPixmap(pageR, px);
        }
        painter.restore();

        // Crisp rounded inner rim
        painter.setPen(QPen(QColor(148, 163, 184, 75), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(pageF.adjusted(0.5, 0.5, -0.5, -0.5), pageRadius, pageRadius);

        // AcroForms, pending background wipe, collision highlights & selection for active page
        if (pl.pageIndex == m_activePageIndex) {
            painter.save();
            painter.translate(pageR.topLeft());
            if (m_pendingErasedPtRect.isValid() && !m_pendingErasedPtRect.isEmpty()) {
                QRect wipedPix(qRound(m_pendingErasedPtRect.x() * pl.scaleX),
                               qRound(m_pendingErasedPtRect.y() * pl.scaleY),
                               qRound(m_pendingErasedPtRect.width() * pl.scaleX),
                               qRound(m_pendingErasedPtRect.height() * pl.scaleY));
                if (!m_transformBox || m_transformBox->textBgMode() != PdfTextBgMode::Transparent) {
                    painter.fillRect(wipedPix, m_pendingErasedBgColor);
                } else if (!m_pendingErasedPreviewPatch.isNull()) {
                    painter.drawImage(wipedPix, m_pendingErasedPreviewPatch);
                }
            }
            if (!m_collidingTextPtRects.isEmpty()) {
                painter.setPen(QPen(QColor(239, 68, 68), 1.5));
                painter.setBrush(QColor(239, 68, 68, 65));
                for (const QRectF &colPt : m_collidingTextPtRects) {
                    QRect colPix(qRound(colPt.x() * pl.scaleX),
                                 qRound(colPt.y() * pl.scaleY),
                                 qRound(colPt.width() * pl.scaleX),
                                 qRound(colPt.height() * pl.scaleY));
                    painter.drawRect(colPix);
                }
            }
            if (m_isEditMode && m_acroForm) {
                m_acroForm->ensurePageLoaded(m_doc, pl.pageIndex);
                m_acroForm->paintHighlights(painter, pl.pageIndex, pl.rect.size(), m_rotationDegrees);
            }
            PdfCanvasTools::drawTextSelection(painter, m_textBoxes, m_selectedIndices, pl.scaleX, pl.scaleY);
            painter.restore();
        }

        // Exact search match highlight (semi-transparent yellow)
        if (m_searchHighlightPage == pl.pageIndex && !m_searchHighlightPointRect.isEmpty()) {
            const QRect matchPix(pageR.left() + qRound(m_searchHighlightPointRect.x() * pl.scaleX),
                                 pageR.top() + qRound(m_searchHighlightPointRect.y() * pl.scaleY),
                                 std::max(4, qRound(m_searchHighlightPointRect.width() * pl.scaleX)),
                                 std::max(4, qRound(m_searchHighlightPointRect.height() * pl.scaleY)));
            painter.fillRect(matchPix.adjusted(-2, -2, 2, 2), QColor(250, 204, 21, 160));
            painter.setPen(QPen(QColor(234, 179, 8), 1.5));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(matchPix.adjusted(-2, -2, 2, 2));
        }
    }

    // 3. Active Tool Rubber-band
    if (m_isDraggingTool && m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        const auto &pl = m_pageLayouts[m_activePageIndex];
        painter.save();
        painter.translate(pl.rect.topLeft());
        if (m_toolMode == PdfToolMode::Shape && (m_shapeType == 9 || m_shapeType == 10)) {
            // Draw smooth live freehand stroke (Smart Shape or Freehand Pen)
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setPen(QPen(m_shapeStrokeColor, m_shapeStrokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            if (m_smartShapePoints.size() == 1) {
                painter.drawPoint(m_smartShapePoints.first());
            } else if (m_smartShapePoints.size() >= 2) {
                QPainterPath strokePath;
                strokePath.moveTo(m_smartShapePoints.first());
                for (int k = 1; k < m_smartShapePoints.size() - 1; ++k) {
                    const QPointF mid(
                        (m_smartShapePoints[k].x() + m_smartShapePoints[k + 1].x()) * 0.5,
                        (m_smartShapePoints[k].y() + m_smartShapePoints[k + 1].y()) * 0.5);
                    strokePath.quadTo(m_smartShapePoints[k], mid);
                }
                strokePath.lineTo(m_smartShapePoints.last());
                painter.drawPath(strokePath);
            }
        } else {
            QPoint currentPt = m_dragCurrent;
            if (m_toolMode == PdfToolMode::Shape &&
                (m_shapeType == 2 || m_shapeType == 3 || m_shapeType == 8) &&
                (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier)) {
                int dx = currentPt.x() - m_dragStart.x();
                int dy = currentPt.y() - m_dragStart.y();
                double dist = std::hypot(dx, dy);
                if (dist > 1.0) {
                    double angle = std::atan2(dy, dx);
                    double snappedAngle = std::round(angle / (M_PI / 4.0)) * (M_PI / 4.0);
                    currentPt = m_dragStart + QPoint(qRound(dist * std::cos(snappedAngle)),
                                                     qRound(dist * std::sin(snappedAngle)));
                }
            }
            QRect r = PdfCanvasTools::normalizeRect(m_dragStart, currentPt);
            int snapW = qRound(r.width() * 200.0 / (72.0 * pl.scaleX));
            int snapH = qRound(r.height() * 200.0 / (72.0 * pl.scaleY));
            int modeCode = (m_toolMode == PdfToolMode::Snapshot || m_toolMode == PdfToolMode::SelectArea) ? 1
                         : (m_toolMode == PdfToolMode::Redaction) ? 3
                         : (m_toolMode == PdfToolMode::Shape) ? 4
                         : (m_toolMode == PdfToolMode::Highlight) ? (m_highlighterSpotlight ? 6 : 5) : 0;
            QColor hlColor = m_highlighterColor;
            hlColor.setAlphaF(m_highlighterOpacity);
            PdfCanvasTools::drawRubberBand(painter, r, modeCode, snapW, snapH,
                                           m_shapeType, m_shapeStrokeWidth, m_shapeStrokeColor,
                                           (m_toolMode == PdfToolMode::Highlight ? hlColor : m_shapeFillColor),
                                           m_dragStart, currentPt);
        }
        painter.restore();
    }

    scheduleAdjacentPrerender();
}

