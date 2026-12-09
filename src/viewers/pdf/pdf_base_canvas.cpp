/**
 * @file pdf_base_canvas.cpp
 * @brief Implementation of PdfBaseCanvas continuous PDF rendering widget.
 */

#include "pdf_base_canvas.h"
#include "pdf_acroform_controller.h"
#include "pdf_canvas_tools.h"
#include "theme_manager.h"
#include <poppler/qt6/poppler-qt6.h>

#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QToolTip>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QFileInfo>
#include <cmath>
#include <algorithm>

PdfBaseCanvas::PdfBaseCanvas(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::IBeamCursor);
    setAcceptDrops(true);

    refreshCacheLimits();

    m_renderDebounceTimer = new QTimer(this);
    m_renderDebounceTimer->setSingleShot(true);
    m_renderDebounceTimer->setInterval(110);
    connect(m_renderDebounceTimer, &QTimer::timeout, this, [this]() {
        bool needsRepaint = false;
        for (auto it = m_cachedScales.begin(); it != m_cachedScales.end();) {
            int pageIdx = it.key();
            double cachedScale = it.value();
            double targetScale = pageScale(pageIdx);
            if (std::abs(cachedScale - targetScale) > 0.01) {
                m_pageCache.remove(pageIdx);
                it = m_cachedScales.erase(it);
                needsRepaint = true;
            } else {
                ++it;
            }
        }
        if (needsRepaint) {
            update();
        }
    });

    // Idle pre-render timer: warms +1, -1, +2 adjacent pages one per tick after visible paint settles
    m_prerenderTimer = new QTimer(this);
    m_prerenderTimer->setSingleShot(true);
    m_prerenderTimer->setInterval(45);
    connect(m_prerenderTimer, &QTimer::timeout, this, [this]() {
        if (!m_doc || m_pageRects.isEmpty() || (m_renderDebounceTimer && m_renderDebounceTimer->isActive())) {
            return;
        }
        const int total = m_pageRects.size();
        const int candidates[3] = { m_lastVisiblePage + 1, m_lastVisiblePage - 1, m_lastVisiblePage + 2 };
        for (int idx : candidates) {
            if (idx >= 0 && idx < total && !m_pageCache.contains(idx)) {
                renderPageIntoCache(idx, m_lastVisiblePage);
                // Check if another neighbor still needs pre-rendering on a subsequent idle tick
                m_prerenderTimer->start();
                break;
            }
        }
    });

    m_acroForm = new PdfAcroFormController(this);
    m_acroForm->setOnPageModified([this](int pageIndex) {
        m_pageCache.remove(pageIndex);
        emit formFieldModified();
        update();
    });
    m_acroForm->setOnSignatureFieldClicked([this](int pageIndex, const QRectF &normRect) {
        emit signatureFieldClicked(pageIndex, normRect);
    });
}

void PdfBaseCanvas::setFormFillingActive(bool active)
{
    if (m_formFillingActive == active) return;
    if (!active && m_acroForm) {
        m_acroForm->closeEditor(true);
    }
    m_formFillingActive = active;
    if (m_formFillingActive) {
        m_isSelecting = false;
        m_selectedIndices.clear();
        m_selectedText.clear();
        emit selectionChanged(false);
    }
    update();
}

void PdfBaseCanvas::commitActiveFormField()
{
    if (m_acroForm) {
        m_acroForm->closeEditor(true);
    }
}

void PdfBaseCanvas::setSignatureFieldsInteractive(bool enabled)
{
    if (m_signatureFieldsInteractive == enabled) return;
    m_signatureFieldsInteractive = enabled;
    update();
}

void PdfBaseCanvas::setHandToolActive(bool active)
{
    m_handToolActive = active;
    m_isPanning = false;
    m_hoveringLink = false;
    setToolTip(QString());
    setCursor(m_handToolActive ? Qt::OpenHandCursor : Qt::IBeamCursor);
    update();
}

void PdfBaseCanvas::setDocument(Poppler::Document *doc, double zoom, int rotation, int availWidth, int availHeight, bool fitToPage, bool fitToWidth)
{
    bool docChanged = (m_doc != doc);
    bool rotChanged = (m_rotation != rotation);

    if (m_acroForm) {
        if (docChanged) {
            m_acroForm->clear(false);
        } else {
            m_acroForm->closeEditor(true);
        }
    }

    m_doc = doc;
    m_zoomFactor = zoom;
    m_rotation = rotation;
    m_availWidth = availWidth;
    m_availHeight = availHeight;
    m_fitToPage = fitToPage;
    m_fitToWidth = fitToWidth;

    if (docChanged || rotChanged) {
        if (docChanged) {
            refreshCacheLimits();
            m_pageBaseSizes.clear();
            m_pageLinksCache.clear();
            m_hoveringLink = false;
            m_hasPressedLink = false;
            m_pressedLinkPage = -1;
            if (m_doc) {
                const int n = m_doc->numPages();
                m_pageBaseSizes.reserve(n);
                for (int i = 0; i < n; ++i) {
                    std::unique_ptr<Poppler::Page> p(m_doc->page(i));
                    m_pageBaseSizes.append(p ? p->pageSizeF() : QSizeF(595, 842));
                }
            }
        }
        m_pageCache.clear();
        m_cachedScales.clear();
        if (m_prerenderTimer) m_prerenderTimer->stop();
        m_activeTextBoxes.clear();
        m_selectedIndices.clear();
        m_selectedPageIndex = -1;
        m_selectedText.clear();
    }

    layoutPages();

    if (m_renderDebounceTimer) {
        m_renderDebounceTimer->start();
    }
    update();
}

double PdfBaseCanvas::pageScale(int pageIndex) const
{
    if (pageIndex >= 0 && pageIndex < m_pageScales.size()) {
        return m_pageScales[pageIndex];
    }
    return m_zoomFactor;
}

QSizeF PdfBaseCanvas::getRotatedPageSize(int pageIndex) const
{
    QSizeF sz(595, 842);
    if (pageIndex >= 0 && pageIndex < m_pageBaseSizes.size()) {
        sz = m_pageBaseSizes[pageIndex];
    } else if (m_doc && pageIndex >= 0 && pageIndex < m_doc->numPages()) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(pageIndex));
        if (p) sz = p->pageSizeF();
    }
    if (m_rotation == 90 || m_rotation == 270) {
        sz.transpose();
    }
    return sz;
}

void PdfBaseCanvas::clear()
{
    if (m_acroForm) {
        m_acroForm->clear(false);
    }
    m_formFillingActive = false;
    m_signatureFieldsInteractive = false;
    m_doc = nullptr;
    m_pageBaseSizes.clear();
    m_pageRects.clear();
    m_pageScales.clear();
    m_pageCache.clear();
    m_cachedScales.clear();
    m_pageLinksCache.clear();
    m_hoveringLink = false;
    m_hasPressedLink = false;
    m_pressedLinkPage = -1;
    if (m_renderDebounceTimer) {
        m_renderDebounceTimer->stop();
    }
    if (m_prerenderTimer) {
        m_prerenderTimer->stop();
    }
    m_activeTextBoxes.clear();
    m_selectedIndices.clear();
    m_selectedPageIndex = -1;
    m_selectedText.clear();
    m_searchHighlightPage = -1;
    m_searchHighlightPointRect = QRectF();
    updateGeometry();
    update();
}

QRect PdfBaseCanvas::pageRect(int pageIndex) const
{
    if (pageIndex >= 0 && pageIndex < m_pageRects.size()) {
        return m_pageRects[pageIndex];
    }
    return QRect();
}

int PdfBaseCanvas::pageIndexAtY(int y) const
{
    if (m_pageRects.isEmpty()) return 0;
    if (y < m_pageRects.first().top()) return 0;
    if (y > m_pageRects.last().bottom()) return m_pageRects.size() - 1;

    for (int i = 0; i < m_pageRects.size(); ++i) {
        const QRect &r = m_pageRects[i];
        if (y >= r.top() - 8 && y <= r.bottom() + 8) {
            return i;
        }
    }
    for (int i = 0; i < m_pageRects.size() - 1; ++i) {
        if (y > m_pageRects[i].bottom() && y < m_pageRects[i + 1].top()) {
            int distToCurrent = y - m_pageRects[i].bottom();
            int distToNext = m_pageRects[i + 1].top() - y;
            return (distToNext < distToCurrent) ? (i + 1) : i;
        }
    }
    return 0;
}

void PdfBaseCanvas::setSearchHighlight(int pageIndex, const QRectF &pointRect)
{
    m_searchHighlightPage = pageIndex;
    m_searchHighlightPointRect = pointRect;
    update();
}

void PdfBaseCanvas::clearSearchHighlight()
{
    m_searchHighlightPage = -1;
    m_searchHighlightPointRect = QRectF();
    update();
}

int PdfBaseCanvas::pageAtPos(const QPoint &pos) const
{
    for (int i = 0; i < m_pageRects.size(); ++i) {
        if (m_pageRects[i].contains(pos)) {
            return i;
        }
    }
    return -1;
}

QPointF PdfBaseCanvas::mapToPagePoint(int pageIndex, const QPoint &canvasPos) const
{
    if (pageIndex < 0 || pageIndex >= m_pageRects.size()) {
        return QPointF();
    }
    const QRect &pRect = m_pageRects[pageIndex];
    QSizeF pSize = getRotatedPageSize(pageIndex);
    double scaleX = (double)pRect.width() / std::max(1.0, pSize.width());
    double scaleY = (double)pRect.height() / std::max(1.0, pSize.height());

    double localX = canvasPos.x() - pRect.left();
    double localY = canvasPos.y() - pRect.top();

    return QPointF(localX / scaleX, localY / scaleY);
}

QPoint PdfBaseCanvas::mapFromPagePoint(int pageIndex, const QPointF &pagePt) const
{
    if (pageIndex < 0 || pageIndex >= m_pageRects.size()) {
        return QPoint();
    }
    const QRect &pRect = m_pageRects[pageIndex];
    QSizeF pSize = getRotatedPageSize(pageIndex);
    double scaleX = (double)pRect.width() / std::max(1.0, pSize.width());
    double scaleY = (double)pRect.height() / std::max(1.0, pSize.height());

    int x = pRect.left() + qRound(pagePt.x() * scaleX);
    int y = pRect.top() + qRound(pagePt.y() * scaleY);
    return QPoint(x, y);
}

QRect PdfBaseCanvas::mapFromPageRect(int pageIndex, const QRectF &pointRect) const
{
    if (pageIndex < 0 || pageIndex >= m_pageRects.size()) {
        return QRect();
    }
    const QRect &pRect = m_pageRects[pageIndex];
    QSizeF pSize = getRotatedPageSize(pageIndex);
    double scaleX = (double)pRect.width() / std::max(1.0, pSize.width());
    double scaleY = (double)pRect.height() / std::max(1.0, pSize.height());

    int x = pRect.left() + qRound(pointRect.left() * scaleX);
    int y = pRect.top() + qRound(pointRect.top() * scaleY);
    int w = qRound(pointRect.width() * scaleX);
    int h = qRound(pointRect.height() * scaleY);
    return QRect(x, y, w, h);
}

void PdfBaseCanvas::setEditMode(bool editMode)
{
    m_editMode = editMode;
    if (m_editorOverlay) {
        m_editorOverlay->setVisible(editMode);
        if (editMode) {
            m_editorOverlay->setGeometry(rect());
            m_editorOverlay->raise();
        }
    }
    if (!editMode) {
        setHandToolActive(true);
    } else {
        setHandToolActive(false);
    }
    update();
}

void PdfBaseCanvas::setEditorOverlay(QWidget *overlay)
{
    if (m_editorOverlay == overlay) return;
    if (m_editorOverlay && m_editorOverlay->parent() == this) {
        m_editorOverlay->hide();
    }
    m_editorOverlay = overlay;
    if (m_editorOverlay) {
        m_editorOverlay->setParent(this);
        m_editorOverlay->setGeometry(rect());
        m_editorOverlay->setVisible(m_editMode);
        if (m_editMode) {
            m_editorOverlay->raise();
        }
    }
}

void PdfBaseCanvas::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_editorOverlay) {
        m_editorOverlay->setGeometry(rect());
    }
}

void PdfBaseCanvas::loadTextBoxesForPage(int pageIndex)
{
    if (pageIndex == m_selectedPageIndex && !m_activeTextBoxes.empty()) return;

    m_selectedPageIndex = pageIndex;
    m_activeTextBoxes.clear();
    m_selectedIndices.clear();

    if (!m_doc || pageIndex < 0 || pageIndex >= m_doc->numPages()) return;

    std::unique_ptr<Poppler::Page> p(m_doc->page(pageIndex));
    if (p) {
        Poppler::Page::Rotation popplerRot = Poppler::Page::Rotate0;
        if (m_rotation == 90) popplerRot = Poppler::Page::Rotate90;
        else if (m_rotation == 180) popplerRot = Poppler::Page::Rotate180;
        else if (m_rotation == 270) popplerRot = Poppler::Page::Rotate270;

        m_activeTextBoxes = p->textList(popplerRot);
    }
}

void PdfBaseCanvas::updateSelection(const QPoint &startPt, const QPoint &endPt)
{
    if (m_activeTextBoxes.empty() || m_selectedPageIndex < 0 || m_selectedPageIndex >= m_pageRects.size()) {
        return;
    }

    QRect pRect = m_pageRects[m_selectedPageIndex];
    QSizeF pSize = getRotatedPageSize(m_selectedPageIndex);
    double scaleX = (double)pRect.width() / std::max(1.0, pSize.width());
    double scaleY = (double)pRect.height() / std::max(1.0, pSize.height());

    int startIdx = PdfCanvasTools::findClosestTextBox(startPt, m_activeTextBoxes, scaleX, scaleY);
    int endIdx = PdfCanvasTools::findClosestTextBox(endPt, m_activeTextBoxes, scaleX, scaleY);

    if (startIdx >= 0 && endIdx >= 0) {
        int fromIdx = std::min(startIdx, endIdx);
        int toIdx = std::max(startIdx, endIdx);

        std::vector<int> newSelection;
        newSelection.reserve(toIdx - fromIdx + 1);
        for (int i = fromIdx; i <= toIdx; ++i) {
            newSelection.push_back(i);
        }

        if (newSelection != m_selectedIndices) {
            m_selectedIndices = std::move(newSelection);

            QString result;
            for (size_t i = 0; i < m_selectedIndices.size(); ++i) {
                int idx = m_selectedIndices[i];
                if (idx >= 0 && idx < static_cast<int>(m_activeTextBoxes.size())) {
                    if (i > 0) result += QStringLiteral(" ");
                    result += m_activeTextBoxes[idx]->text();
                }
            }
            m_selectedText = result;
            emit selectionChanged(!m_selectedText.isEmpty());
            update();
        }
    }
}

void PdfBaseCanvas::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        const auto urls = event->mimeData()->urls();
        for (const auto &url : urls) {
            QString ext = QFileInfo(url.toLocalFile()).suffix().toLower();
            if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" || ext == "bmp" || ext == "svg" || ext == "tiff" || ext == "tif") {
                event->acceptProposedAction();
                return;
            }
        }
    }
    QWidget::dragEnterEvent(event);
}

void PdfBaseCanvas::dropEvent(QDropEvent *event)
{
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        const auto urls = event->mimeData()->urls();
        for (const auto &url : urls) {
            QString path = url.toLocalFile();
            QImage img(path);
            if (!img.isNull()) {
                emit requestStudio();
                event->acceptProposedAction();
                return;
            }
        }
    }
    QWidget::dropEvent(event);
}

QImage PdfBaseCanvas::renderPageIntoCache(int pageIndex, int activePage)
{
    if (!m_doc || pageIndex < 0 || pageIndex >= m_doc->numPages()) {
        return QImage();
    }

    std::unique_ptr<Poppler::Page> page(m_doc->page(pageIndex));
    if (!page) {
        return QImage();
    }

    Poppler::Page::Rotation popplerRot = Poppler::Page::Rotate0;
    if (m_rotation == 90) popplerRot = Poppler::Page::Rotate90;
    else if (m_rotation == 180) popplerRot = Poppler::Page::Rotate180;
    else if (m_rotation == 270) popplerRot = Poppler::Page::Rotate270;

    const double dpr = (devicePixelRatioF() > 0.0) ? devicePixelRatioF() : 1.0;
    const double effScale = pageScale(pageIndex);
    const double baseDpi = 72.0 * effScale;
    const QSizeF ptSize = page->pageSizeF();
    const double maxPt = std::max(ptSize.width(), ptSize.height());
    const double maxDpiForPage = (maxPt > 1.0) ? (4096.0 * 72.0 / maxPt) : 360.0;

    // Render at native display pixel density with a subtle 1.15x supersample for crisp Splash text,
    // capped at 360 DPI and 4096px max side so large posters/high zoom never stall RAM or CPU.
    const double targetDpi = std::clamp(baseDpi * dpr * 1.15, 72.0, std::min(360.0, maxDpiForPage));
    QImage img = page->renderToImage(targetDpi, targetDpi, -1, -1, -1, -1, popplerRot);
    if (img.isNull()) {
        return img;
    }

    m_pageCache.insert(pageIndex, img);
    m_cachedScales.insert(pageIndex, effScale);

    // Bounded LRU + RAM budget cache eviction respecting Performance settings
    auto totalCacheBytes = [this]() -> qsizetype {
        qsizetype total = 0;
        for (auto it = m_pageCache.constBegin(); it != m_pageCache.constEnd(); ++it) {
            total += it.value().sizeInBytes();
        }
        return total;
    };

    while (m_pageCache.size() > 1 &&
           (m_pageCache.size() > m_maxCachePages || totalCacheBytes() > m_maxCacheBytes)) {
        int furthest = -1;
        int maxDist = -1;
        for (auto it = m_pageCache.constBegin(); it != m_pageCache.constEnd(); ++it) {
            if (it.key() == pageIndex) continue;
            int dist = std::abs(it.key() - activePage);
            if (dist > maxDist) {
                maxDist = dist;
                furthest = it.key();
            }
        }
        if (furthest < 0) break;
        m_pageCache.remove(furthest);
        m_cachedScales.remove(furthest);
    }

    return img;
}

void PdfBaseCanvas::refreshCacheLimits()
{
    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    const QString hw = settings.value(QStringLiteral("hardware_profile"), QStringLiteral("missing_only")).toString();
    const int prefetch = settings.value(QStringLiteral("prefetch_distance"), 1).toInt();
    const int budgetMb = settings.value(QStringLiteral("cache_budget_mb"), 128).toInt();

    if (prefetch <= 0 || budgetMb <= 0) {
        m_maxCachePages = 4;
        m_maxCacheBytes = 48LL * 1024 * 1024;
    } else if (hw == QLatin1String("all_stable") || hw == QLatin1String("all_source")) {
        m_maxCachePages = 24;
        m_maxCacheBytes = static_cast<qsizetype>(std::clamp(budgetMb, 128, 512)) * 1024LL * 1024LL;
    } else {
        m_maxCachePages = 12;
        m_maxCacheBytes = static_cast<qsizetype>(std::clamp(budgetMb, 64, 256)) * 1024LL * 1024LL;
    }
}

void PdfBaseCanvas::scheduleAdjacentPrerender(int activePage)
{
    m_lastVisiblePage = activePage;
    if (m_prerenderTimer && m_doc && m_pageRects.size() > 1) {
        if (!m_renderDebounceTimer || !m_renderDebounceTimer->isActive()) {
            m_prerenderTimer->start();
        }
    }
}

void PdfBaseCanvas::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    if (!m_doc || m_pageRects.isEmpty()) {
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QRect visibleRect = visibleRegion().boundingRect();
    const int activePage = pageIndexAtY(visibleRect.center().y());

    for (int i = 0; i < m_pageRects.size(); ++i) {
        const QRect &pRect = m_pageRects[i];
        if (!pRect.intersects(visibleRect)) {
            continue;
        }

        // Draw soft multi-layer rounded drop shadow around page
        const qreal pageRadius = 12.0;
        const QRectF pageF(pRect);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 14));
        painter.drawRoundedRect(pageF.adjusted(-4, -1, 4, 7), pageRadius + 3.0, pageRadius + 3.0);
        painter.setBrush(QColor(0, 0, 0, 26));
        painter.drawRoundedRect(pageF.adjusted(-2, 1, 2, 4), pageRadius + 1.5, pageRadius + 1.5);

        // Render page image with bounded LRU caching
        QImage img = m_pageCache.value(i);
        if (img.isNull()) {
            img = renderPageIntoCache(i, activePage);
        }

        // Clip page paper and rendered content to 12px rounded corners
        painter.save();
        QPainterPath pageClipPath;
        pageClipPath.addRoundedRect(pageF, pageRadius, pageRadius);
        painter.setClipPath(pageClipPath);
        painter.fillRect(pRect, Qt::white);
        if (!img.isNull()) {
            painter.drawImage(pRect, img);
        }
        painter.restore();

        // Crisp rounded inner rim
        painter.setPen(QPen(QColor(148, 163, 184, 75), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(pageF.adjusted(0.5, 0.5, -0.5, -0.5), pageRadius, pageRadius);

        QSizeF pSize = getRotatedPageSize(i);
        double scaleX = (double)pRect.width() / std::max(1.0, pSize.width());
        double scaleY = (double)pRect.height() / std::max(1.0, pSize.height());

        // Draw interactive AcroForm / signature field boundaries when active in View mode
        if ((m_formFillingActive || m_signatureFieldsInteractive) && m_acroForm && !m_editMode && !m_embeddedReadOnly) {
            m_acroForm->ensurePageLoaded(m_doc, i);
            painter.save();
            painter.translate(pRect.topLeft());
            m_acroForm->paintHighlights(painter, i, pRect.size(), m_rotation);
            painter.restore();
        }

        // Draw character-level text selection (natural Poppler textList highlights)
        if (m_selectedPageIndex == i && !m_selectedIndices.empty() && !m_activeTextBoxes.empty()) {
            painter.save();
            painter.translate(pRect.topLeft());
            PdfCanvasTools::drawTextSelection(painter, m_activeTextBoxes, m_selectedIndices, scaleX, scaleY);
            painter.restore();
        }

        // Draw exact search match highlight (semi-transparent yellow)
        if (m_searchHighlightPage == i && !m_searchHighlightPointRect.isEmpty()) {
            QRect matchPix(pRect.left() + qRound(m_searchHighlightPointRect.x() * scaleX),
                           pRect.top() + qRound(m_searchHighlightPointRect.y() * scaleY),
                           std::max(4, qRound(m_searchHighlightPointRect.width() * scaleX)),
                           std::max(4, qRound(m_searchHighlightPointRect.height() * scaleY)));

            painter.fillRect(matchPix.adjusted(-2, -2, 2, 2), QColor(250, 204, 21, 160));
            painter.setPen(QPen(QColor(234, 179, 8), 1.5));
            painter.drawRect(matchPix.adjusted(-2, -2, 2, 2));
        }
    }

    scheduleAdjacentPrerender(activePage);
}

void PdfBaseCanvas::ensureLinksLoadedForPage(int pageIndex)
{
    if (!m_doc || pageIndex < 0 || pageIndex >= m_doc->numPages()) {
        return;
    }
    if (m_pageLinksCache.contains(pageIndex)) {
        return;
    }

    QVector<PdfLinkItem> items;
    std::unique_ptr<Poppler::Page> page(m_doc->page(pageIndex));
    if (page) {
        const auto popplerLinks = page->links();
        items.reserve(static_cast<int>(popplerLinks.size()));
        const int totalPages = m_doc->numPages();

        for (const auto &link : popplerLinks) {
            if (!link) continue;
            // Poppler linkArea() is in normalized [0..1] unrotated page space;
            // normalize() guards against inverted Y coordinates in some PDFs.
            const QRectF area = link->linkArea().normalized();
            if (area.isNull() || area.isEmpty()) continue;

            switch (link->linkType()) {
            case Poppler::Link::Browse: {
                const auto *browse = static_cast<const Poppler::LinkBrowse *>(link.get());
                QString rawUrl = browse->url().trimmed();
                if (rawUrl.isEmpty()) break;

                // Automatically add https:// for bare "www." links found in documents
                if (!rawUrl.contains(QStringLiteral("://")) &&
                    !rawUrl.startsWith(QStringLiteral("mailto:"), Qt::CaseInsensitive) &&
                    rawUrl.startsWith(QStringLiteral("www."), Qt::CaseInsensitive)) {
                    rawUrl.prepend(QStringLiteral("https://"));
                }

                const QUrl parsed(rawUrl, QUrl::TolerantMode);
                const QString scheme = parsed.scheme().toLower();
                // Restrict to safe external schemes only (block file://, javascript:, etc.)
                if (parsed.isValid() &&
                    (scheme == QLatin1String("http") || scheme == QLatin1String("https") ||
                     scheme == QLatin1String("mailto") || scheme == QLatin1String("ftp"))) {
                    PdfLinkItem item;
                    item.type = PdfLinkItem::Type::ExternalUrl;
                    item.normalizedArea = area;
                    item.url = parsed.toString();
                    items.append(std::move(item));
                }
                break;
            }
            case Poppler::Link::Goto: {
                const auto *gotoLink = static_cast<const Poppler::LinkGoto *>(link.get());
                if (gotoLink->isExternal()) break;

                Poppler::LinkDestination dest = gotoLink->destination();
                // Resolve named destinations through the document catalog when present
                if (!dest.destinationName().isEmpty()) {
                    if (auto resolved = m_doc->linkDestination(dest.destinationName())) {
                        dest = *resolved;
                    }
                }

                // Poppler LinkDestination::pageNumber() is 1-based
                const int targetIdx = dest.pageNumber() - 1;
                if (targetIdx >= 0 && targetIdx < totalPages) {
                    PdfLinkItem item;
                    item.type = PdfLinkItem::Type::InternalGoto;
                    item.normalizedArea = area;
                    item.targetPage = targetIdx;
                    item.hasTopOffset = dest.isChangeTop();
                    item.topNormalized = std::clamp(dest.top(), 0.0, 1.0);
                    items.append(std::move(item));
                }
                break;
            }
            case Poppler::Link::Action: {
                const auto *actLink = static_cast<const Poppler::LinkAction *>(link.get());
                const auto actType = actLink->actionType();
                if (actType == Poppler::LinkAction::PageFirst ||
                    actType == Poppler::LinkAction::PagePrev ||
                    actType == Poppler::LinkAction::PageNext ||
                    actType == Poppler::LinkAction::PageLast) {
                    PdfLinkItem item;
                    item.type = PdfLinkItem::Type::Action;
                    item.normalizedArea = area;
                    item.actionType = actType;
                    items.append(std::move(item));
                }
                break;
            }
            default:
                break;
            }
        }
    }

    m_pageLinksCache.insert(pageIndex, std::move(items));
}

const PdfBaseCanvas::PdfLinkItem *PdfBaseCanvas::findLinkAtPos(const QPoint &canvasPos, int *outPageIndex)
{
    if (!m_doc || m_editMode) {
        return nullptr;
    }

    const int pageIdx = pageAtPos(canvasPos);
    if (pageIdx < 0 || pageIdx >= m_pageRects.size()) {
        return nullptr;
    }

    ensureLinksLoadedForPage(pageIdx);
    const auto it = m_pageLinksCache.constFind(pageIdx);
    if (it == m_pageLinksCache.constEnd() || it->isEmpty()) {
        return nullptr;
    }

    const QRect &pRect = m_pageRects[pageIdx];
    const double rx = static_cast<double>(canvasPos.x() - pRect.left()) / std::max(1, pRect.width());
    const double ry = static_cast<double>(canvasPos.y() - pRect.top()) / std::max(1, pRect.height());

    // Map normalized rotated view coordinates back to unrotated Poppler [0..1] page space
    double ux = rx;
    double uy = ry;
    if (m_rotation == 90) {
        ux = ry;
        uy = 1.0 - rx;
    } else if (m_rotation == 180) {
        ux = 1.0 - rx;
        uy = 1.0 - ry;
    } else if (m_rotation == 270) {
        ux = 1.0 - ry;
        uy = rx;
    }

    const QPointF normPt(ux, uy);
    const QVector<PdfLinkItem> &links = it.value();
    for (int i = 0; i < links.size(); ++i) {
        if (links[i].normalizedArea.contains(normPt)) {
            if (outPageIndex) {
                *outPageIndex = pageIdx;
            }
            return &links[i];
        }
    }
    return nullptr;
}

QString PdfBaseCanvas::linkTooltipText(const PdfLinkItem &link) const
{
    switch (link.type) {
    case PdfLinkItem::Type::ExternalUrl:
        return link.url;
    case PdfLinkItem::Type::InternalGoto:
        return tr("Go to page %1").arg(link.targetPage + 1);
    case PdfLinkItem::Type::Action:
        switch (link.actionType) {
        case Poppler::LinkAction::PageFirst: return tr("Go to first page");
        case Poppler::LinkAction::PagePrev:  return tr("Go to previous page");
        case Poppler::LinkAction::PageNext:  return tr("Go to next page");
        case Poppler::LinkAction::PageLast:  return tr("Go to last page");
        default: break;
        }
        break;
    }
    return QString();
}

void PdfBaseCanvas::activateLink(const PdfLinkItem &link, int sourcePageIndex)
{
    switch (link.type) {
    case PdfLinkItem::Type::ExternalUrl: {
        const QUrl targetUrl(link.url);
        if (targetUrl.isValid()) {
            emit externalLinkActivated(targetUrl);
            QDesktopServices::openUrl(targetUrl);
        }
        break;
    }
    case PdfLinkItem::Type::InternalGoto: {
        if (link.targetPage >= 0 && link.targetPage < m_pageRects.size()) {
            emit internalLinkActivated(link.targetPage, link.hasTopOffset ? link.topNormalized : -1.0);
        }
        break;
    }
    case PdfLinkItem::Type::Action: {
        const int total = m_pageRects.size();
        if (total <= 0) break;
        int target = sourcePageIndex;
        if (link.actionType == Poppler::LinkAction::PageFirst) target = 0;
        else if (link.actionType == Poppler::LinkAction::PagePrev) target = std::max(0, sourcePageIndex - 1);
        else if (link.actionType == Poppler::LinkAction::PageNext) target = std::min(total - 1, sourcePageIndex + 1);
        else if (link.actionType == Poppler::LinkAction::PageLast) target = total - 1;
        emit internalLinkActivated(target, -1.0);
        break;
    }
    }
}

void PdfBaseCanvas::updateLinkHoverState(const QPoint &canvasPos)
{
    if (m_isPanning || m_isSelecting || m_spacePressed || m_editMode) {
        if (m_hoveringLink) {
            m_hoveringLink = false;
            setToolTip(QString());
        }
        return;
    }

    const PdfLinkItem *hit = findLinkAtPos(canvasPos);
    if (hit) {
        if (!m_hoveringLink) {
            m_hoveringLink = true;
            setCursor(Qt::PointingHandCursor);
        }
        const QString tip = linkTooltipText(*hit);
        if (toolTip() != tip) {
            setToolTip(tip);
        }
    } else if (m_hoveringLink) {
        m_hoveringLink = false;
        setCursor(m_handToolActive ? Qt::OpenHandCursor : Qt::IBeamCursor);
        setToolTip(QString());
        QToolTip::hideText();
    }
}

void PdfBaseCanvas::leaveEvent(QEvent *event)
{
    if (m_hoveringLink) {
        m_hoveringLink = false;
        setCursor((m_handToolActive || m_spacePressed) ? Qt::OpenHandCursor : Qt::IBeamCursor);
        setToolTip(QString());
    }
    QWidget::leaveEvent(event);
}

void PdfBaseCanvas::mousePressEvent(QMouseEvent *event)
{
    // Commit any open AcroForm inline editor when clicking outside it
    if (m_acroForm && m_acroForm->hasOpenEditor() && !m_acroForm->editorGeometry().contains(event->pos())) {
        m_acroForm->closeEditor(true);
    }

    // Direct AcroForm / signature field interaction in View mode takes priority over links and text selection
    if ((m_formFillingActive || m_signatureFieldsInteractive) && m_acroForm && !m_editMode && !m_embeddedReadOnly &&
        !m_spacePressed && !m_handToolActive && event->button() == Qt::LeftButton) {
        const int clickedPage = pageIndexAtY(event->pos().y());
        if (clickedPage >= 0 && clickedPage < m_pageRects.size()) {
            const QRect pRect = m_pageRects[clickedPage];
            if (pRect.contains(event->pos())) {
                m_acroForm->ensurePageLoaded(m_doc, clickedPage);
                const QSizeF pSize = getRotatedPageSize(clickedPage);
                const double scaleY = static_cast<double>(pRect.height()) / std::max(1.0, pSize.height());
                if (m_acroForm->handleMousePress(clickedPage, event->pos() - pRect.topLeft(), pRect, m_rotation, scaleY)) {
                    event->accept();
                    return;
                }
            }
        }
    }

    // Track whether the user pressed on a clickable link; activation happens on release
    // only if the pointer did not drag (so text selection and panning remain uninterrupted).
    m_hasPressedLink = false;
    m_pressedLinkPage = -1;
    if (event->button() == Qt::LeftButton && !m_spacePressed && !m_editMode) {
        int linkPage = -1;
        if (const PdfLinkItem *hit = findLinkAtPos(event->pos(), &linkPage)) {
            m_hasPressedLink = true;
            m_pressedLinkPage = linkPage;
            m_linkPressPos = event->pos();
            m_pressedLink = *hit;
        }
    }

    if (m_handToolActive || m_spacePressed) {
        if (event->button() == Qt::LeftButton) {
            m_isPanning = true;
            m_panStartPos = event->globalPosition().toPoint();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        } else if (event->button() == Qt::RightButton && m_handToolActive) {
            setHandToolActive(false);
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::MiddleButton) {
        m_isPanning = true;
        m_panStartPos = event->globalPosition().toPoint();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        int clickedPage = pageIndexAtY(event->pos().y());
        if (clickedPage >= 0 && clickedPage < m_pageRects.size()) {
            QRect pRect = m_pageRects[clickedPage];
            if (pRect.contains(event->pos())) {
                m_isSelecting = true;
                m_selectStartPos = event->pos();
                loadTextBoxesForPage(clickedPage);
                m_selectedIndices.clear();
                m_selectedText.clear();
                emit selectionChanged(false);
                update();
            }
        }
    }
    QWidget::mousePressEvent(event);
}

void PdfBaseCanvas::mouseMoveEvent(QMouseEvent *event)
{
    // Cancel pending link click as soon as the user drags beyond the system drag threshold
    if (m_hasPressedLink &&
        (event->pos() - m_linkPressPos).manhattanLength() >= QApplication::startDragDistance()) {
        m_hasPressedLink = false;
    }

    if (m_isPanning) {
        QPoint delta = event->globalPosition().toPoint() - m_panStartPos;
        m_panStartPos = event->globalPosition().toPoint();
        if (m_scrollArea) {
            if (m_scrollArea->horizontalScrollBar()) {
                m_scrollArea->horizontalScrollBar()->setValue(
                    m_scrollArea->horizontalScrollBar()->value() - delta.x()
                );
            }
            if (m_scrollArea->verticalScrollBar()) {
                m_scrollArea->verticalScrollBar()->setValue(
                    m_scrollArea->verticalScrollBar()->value() - delta.y()
                );
            }
        }
        event->accept();
        return;
    }

    if (m_isSelecting && m_selectedPageIndex >= 0 && m_selectedPageIndex < m_pageRects.size()) {
        QRect pageR = m_pageRects[m_selectedPageIndex];
        QPoint localStart = m_selectStartPos - pageR.topLeft();
        QPoint localCurrent = event->pos() - pageR.topLeft();
        updateSelection(localStart, localCurrent);
        QWidget::mouseMoveEvent(event);
        return;
    }

    if ((m_formFillingActive || m_signatureFieldsInteractive) && m_acroForm && !m_editMode && !m_embeddedReadOnly &&
        !m_handToolActive && !m_spacePressed) {
        const int hoverPage = pageIndexAtY(event->pos().y());
        if (hoverPage >= 0 && hoverPage < m_pageRects.size()) {
            const QRect pRect = m_pageRects[hoverPage];
            if (pRect.contains(event->pos())) {
                m_acroForm->ensurePageLoaded(m_doc, hoverPage);
                Qt::CursorShape formCursor = Qt::ArrowCursor;
                if (m_acroForm->cursorForPos(hoverPage, event->pos() - pRect.topLeft(), pRect.size(), m_rotation, formCursor)) {
                    setCursor(formCursor);
                    QWidget::mouseMoveEvent(event);
                    return;
                }
            }
        }
    }

    updateLinkHoverState(event->pos());
    QWidget::mouseMoveEvent(event);
}

void PdfBaseCanvas::mouseReleaseEvent(QMouseEvent *event)
{
    bool shouldActivateLink = false;
    PdfLinkItem linkToActivate;
    int linkSourcePage = -1;

    if (event->button() == Qt::LeftButton && m_hasPressedLink) {
        const bool isClick = (event->pos() - m_linkPressPos).manhattanLength() < QApplication::startDragDistance();
        if (isClick && m_selectedText.isEmpty()) {
            shouldActivateLink = true;
            linkToActivate = m_pressedLink;
            linkSourcePage = m_pressedLinkPage;
        }
        m_hasPressedLink = false;
        m_pressedLinkPage = -1;
    }

    if (m_isPanning && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        m_isPanning = false;
        setCursor((m_handToolActive || m_spacePressed) ? Qt::OpenHandCursor : Qt::IBeamCursor);
        if (shouldActivateLink) {
            activateLink(linkToActivate, linkSourcePage);
        } else {
            updateLinkHoverState(event->pos());
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_isSelecting) {
        m_isSelecting = false;
    }

    if (shouldActivateLink) {
        activateLink(linkToActivate, linkSourcePage);
        event->accept();
        return;
    }

    updateLinkHoverState(event->pos());
    QWidget::mouseReleaseEvent(event);
}

void PdfBaseCanvas::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::MiddleButton) {
        setHandToolActive(!m_handToolActive);
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        int clickedPage = pageIndexAtY(event->pos().y());
        if (clickedPage >= 0 && clickedPage < m_pageRects.size()) {
            QRect pRect = m_pageRects[clickedPage];
            if (pRect.contains(event->pos())) {
                if ((m_formFillingActive || m_signatureFieldsInteractive) && m_acroForm && !m_editMode && !m_embeddedReadOnly) {
                    m_acroForm->ensurePageLoaded(m_doc, clickedPage);
                    const QSizeF pSize = getRotatedPageSize(clickedPage);
                    const double scaleY = static_cast<double>(pRect.height()) / std::max(1.0, pSize.height());
                    if (m_acroForm->handleDoubleClick(clickedPage, event->pos() - pRect.topLeft(), pRect, m_rotation, scaleY)) {
                        event->accept();
                        return;
                    }
                }
                loadTextBoxesForPage(clickedPage);
                QSizeF pSize = getRotatedPageSize(clickedPage);
                double scaleX = (double)pRect.width() / std::max(1.0, pSize.width());
                double scaleY = (double)pRect.height() / std::max(1.0, pSize.height());
                QPoint localPt = event->pos() - pRect.topLeft();
                int idx = PdfCanvasTools::findClosestTextBox(localPt, m_activeTextBoxes, scaleX, scaleY);
                if (idx >= 0 && idx < static_cast<int>(m_activeTextBoxes.size())) {
                    m_selectedIndices = {idx};
                    m_selectedText = m_activeTextBoxes[idx]->text();
                    emit selectionChanged(true);
                    update();
                    event->accept();
                    return;
                }
            }
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void PdfBaseCanvas::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        m_spacePressed = true;
        setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    } else if (event->key() == Qt::Key_H) {
        setHandToolActive(!m_handToolActive);
        event->accept();
        return;
    } else if (event->key() == Qt::Key_V || event->key() == Qt::Key_Escape) {
        setHandToolActive(false);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void PdfBaseCanvas::keyReleaseEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        m_spacePressed = false;
        if (!m_isPanning) {
            setCursor(m_handToolActive ? Qt::OpenHandCursor : Qt::IBeamCursor);
        }
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void PdfBaseCanvas::wheelEvent(QWheelEvent *event)
{
    if (m_handToolActive || (event->modifiers() & Qt::ControlModifier)) {
        const int numDegrees = event->angleDelta().y();
        if (numDegrees != 0) {
            const double factor = (numDegrees > 0) ? 1.15 : (1.0 / 1.15);
            QPoint vpPos = (m_scrollArea && m_scrollArea->viewport())
                               ? m_scrollArea->viewport()->mapFromGlobal(event->globalPosition().toPoint())
                               : event->position().toPoint();
            emit zoomAtRequested(vpPos, factor);
            emit zoomWheelRequested(factor);
            event->accept();
            return;
        }
    }

    if (m_scrollArea && m_scrollArea->viewport()) {
        const int viewW = m_scrollArea->viewport()->width();
        const int viewH = m_scrollArea->viewport()->height();

        // Shift + wheel scrolls horizontally with a responsive step
        if (event->modifiers() & Qt::ShiftModifier) {
            if (QScrollBar *hbar = m_scrollArea->horizontalScrollBar()) {
                const int rawDelta = (event->angleDelta().y() != 0) ? event->angleDelta().y() : event->angleDelta().x();
                const int stepPx = std::max(140, viewW / 4);
                const int deltaPx = !event->pixelDelta().isNull()
                                        ? qRound((event->pixelDelta().y() != 0 ? event->pixelDelta().y() : event->pixelDelta().x()) * 1.4)
                                        : qRound((rawDelta / 120.0) * stepPx);
                if (deltaPx != 0) {
                    hbar->setValue(hbar->value() - deltaPx);
                    event->accept();
                    return;
                }
            }
        }

        // Standard mouse wheel / trackpad scroll: bypass Qt QScrollArea's tiny 20px singleStep reset
        // and scroll ~25% of the viewport height (min 150px) per standard 120-unit wheel notch.
        bool handled = false;
        if (QScrollBar *vbar = m_scrollArea->verticalScrollBar()) {
            int dy = 0;
            if (!event->pixelDelta().isNull() && event->pixelDelta().y() != 0) {
                dy = qRound(event->pixelDelta().y() * 1.4);
            } else if (event->angleDelta().y() != 0) {
                const int notchPx = std::max(150, viewH / 4);
                dy = qRound((event->angleDelta().y() / 120.0) * notchPx);
            }
            if (dy != 0) {
                vbar->setValue(vbar->value() - dy);
                handled = true;
            }
        }
        if (QScrollBar *hbar = m_scrollArea->horizontalScrollBar()) {
            int dx = 0;
            if (!event->pixelDelta().isNull() && event->pixelDelta().x() != 0) {
                dx = qRound(event->pixelDelta().x() * 1.4);
            } else if (event->angleDelta().x() != 0) {
                const int notchPx = std::max(140, viewW / 4);
                dx = qRound((event->angleDelta().x() / 120.0) * notchPx);
            }
            if (dx != 0) {
                hbar->setValue(hbar->value() - dx);
                handled = true;
            }
        }
        if (handled) {
            event->accept();
            return;
        }
    }

    QWidget::wheelEvent(event);
}

void PdfBaseCanvas::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);

    int linkPage = -1;
    if (const PdfLinkItem *hitLink = findLinkAtPos(event->pos(), &linkPage)) {
        const PdfLinkItem linkCopy = *hitLink;
        if (linkCopy.type == PdfLinkItem::Type::ExternalUrl) {
            QAction *actOpenLink = menu.addAction(tr("🔗 Open Link in Browser"));
            connect(actOpenLink, &QAction::triggered, this, [this, linkCopy, linkPage]() {
                activateLink(linkCopy, linkPage);
            });
            QAction *actCopyLink = menu.addAction(tr("📋 Copy Link Address"));
            connect(actCopyLink, &QAction::triggered, this, [url = linkCopy.url]() {
                if (QClipboard *cb = QApplication::clipboard()) {
                    cb->setText(url);
                }
            });
            menu.addSeparator();
        } else if (linkCopy.type == PdfLinkItem::Type::InternalGoto) {
            QAction *actGoto = menu.addAction(tr("↗ Go to Page %1").arg(linkCopy.targetPage + 1));
            connect(actGoto, &QAction::triggered, this, [this, linkCopy, linkPage]() {
                activateLink(linkCopy, linkPage);
            });
            menu.addSeparator();
        }
    }

    if (!m_selectedText.isEmpty()) {
        QAction *actCopy = menu.addAction(tr("📋 Copy Selected Text"));
        connect(actCopy, &QAction::triggered, this, [this]() {
            if (QClipboard *cb = QApplication::clipboard()) {
                cb->setText(m_selectedText);
            }
        });
        menu.addSeparator();
    }

    if (!m_embeddedReadOnly) {
        QAction *actSign = menu.addAction(tr("✍️ Sign Document..."));
        connect(actSign, &QAction::triggered, this, &PdfBaseCanvas::signDocumentRequested);

        QAction *actCryptoSign = menu.addAction(tr("🔒 Verify / Digital Signature..."));
        connect(actCryptoSign, &QAction::triggered, this, &PdfBaseCanvas::cryptoSignatureRequested);

        menu.addSeparator();
        QAction *actScan = menu.addAction(tr("🔍 Scan Text (OCR)..."));
        connect(actScan, &QAction::triggered, this, &PdfBaseCanvas::scanTextRequested);

        QAction *actSavePageImg = menu.addAction(tr("🖼️ Export Page as Image (PNG/JPEG)..."));
        connect(actSavePageImg, &QAction::triggered, this, &PdfBaseCanvas::savePageAsImageRequested);
    }

    if (!menu.isEmpty()) {
        menu.exec(event->globalPos());
    }
}

void PdfBaseCanvas::layoutPages()
{
    m_pageRects.clear();
    m_pageScales.clear();
    if (!m_doc) {
        setFixedSize(0, 0);
        return;
    }

    const int numPages = m_doc->numPages();
    const int spacing = 16;
    int currentY = 16;
    int maxWidth = 0;

    const int targetViewportW = std::max(200, m_availWidth - 32);
    const int targetViewportH = std::max(200, m_availHeight - 32);

    for (int i = 0; i < numPages; ++i) {
        QSizeF pSize = getRotatedPageSize(i);
        double pageScale = m_zoomFactor;

        if (m_fitToPage) {
            double scaleW = (double)targetViewportW / std::max(10.0, pSize.width());
            double scaleH = (double)targetViewportH / std::max(10.0, pSize.height());
            pageScale = std::min(scaleW, scaleH);
        } else if (m_fitToWidth) {
            pageScale = (double)targetViewportW / std::max(10.0, pSize.width());
        }

        pageScale = std::clamp(pageScale, 0.15, 6.0);
        m_pageScales.append(pageScale);

        int w = std::max(100, (int)std::round(pSize.width() * pageScale));
        int h = std::max(100, (int)std::round(pSize.height() * pageScale));

        maxWidth = std::max(maxWidth, w);
        m_pageRects.append(QRect(0, currentY, w, h));
        currentY += h + spacing;
    }

    int canvasW = std::max(maxWidth + 32, m_availWidth);
    for (int i = 0; i < m_pageRects.size(); ++i) {
        int x = std::max(16, (canvasW - m_pageRects[i].width()) / 2);
        m_pageRects[i].moveLeft(x);
    }

    setFixedSize(canvasW, currentY + 32);
    if (m_editorOverlay) {
        m_editorOverlay->setGeometry(0, 0, canvasW, currentY + 32);
    }
}
