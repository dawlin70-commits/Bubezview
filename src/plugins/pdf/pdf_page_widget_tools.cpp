/**
 * @file pdf_page_widget_tools.cpp
 * @brief Interactive PDF editing tools and TransformBox lifecycle for PdfPageWidget.
 */

#include "pdf_page_widget.h"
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


QPoint PdfPageWidget::visibleCenter() const
{
    QWidget *vp = parentWidget(); // QScrollArea viewport
    if (vp && vp->isVisible() && !m_pageLayouts.isEmpty()) {
        QPoint centerInCanvas = mapFrom(vp, vp->rect().center());
        int pageIdx = pageIndexAtPos(centerInCanvas);
        if (pageIdx < 0) {
            int bestDist = 1e9;
            pageIdx = (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) ? m_activePageIndex : 0;
            for (int i = 0; i < m_pageLayouts.size(); ++i) {
                int dist = std::abs(m_pageLayouts[i].rect.center().y() - centerInCanvas.y());
                if (dist < bestDist) {
                    bestDist = dist;
                    pageIdx = i;
                }
            }
        }
        if (pageIdx >= 0 && pageIdx < m_pageLayouts.size()) {
            if (pageIdx != m_activePageIndex) {
                const_cast<PdfPageWidget*>(this)->setActivePage(pageIdx);
            }
            const auto &pl = m_pageLayouts[pageIdx];
            QPoint centerInPage = centerInCanvas - pl.rect.topLeft();
            int cx = qBound(30, centerInPage.x(), qMax(30, pl.rect.width() - 30));
            int cy = qBound(30, centerInPage.y(), qMax(30, pl.rect.height() - 30));
            return QPoint(cx, cy);
        }
    }
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        return QPoint(m_pageLayouts[m_activePageIndex].rect.width() / 2,
                      m_pageLayouts[m_activePageIndex].rect.height() / 2);
    }
    return rect().center();
}

void PdfPageWidget::startTypewriter(const QString &text, const QFont &font, const QColor &color,
                                    bool whiteout, const QPoint &initialPos)
{
    m_typewriterFont = font;
    m_typewriterColor = color;
    m_typewriterWhiteout = whiteout;

    setToolMode(PdfToolMode::Typewriter);

    QPoint targetPos = initialPos;
    if (targetPos.isNull()) {
        targetPos = visibleCenter();
    }

    if (m_transformBox) {
        m_transformBox->setScaleFactor(m_scaleX);
        m_transformBox->setGeometry(pageRect(m_activePageIndex));
        m_transformBox->showText(text, font, color, whiteout, targetPos);
    }
}

void PdfPageWidget::startSignature(const QImage &image, const QPoint &initialPos)
{
    setToolMode(PdfToolMode::Signature);

    QPoint targetPos = initialPos;
    if (targetPos.isNull()) {
        targetPos = visibleCenter();
    }

    if (m_transformBox) {
        m_transformBox->setScaleFactor(m_scaleX);
        m_transformBox->setGeometry(pageRect(m_activePageIndex));
        m_transformBox->showImage(image, targetPos);
        emit imageEditStarted(m_transformBox->imageScalePercent());
    }
}

void PdfPageWidget::startSignatureInRect(const QImage &image, int pageIndex, const QRectF &normalizedRect)
{
    if (pageIndex >= 0 && pageIndex < m_pageLayouts.size()) {
        setActivePage(pageIndex);
    }
    const QRect activePR = pageRect(m_activePageIndex);
    const QRect fieldPix = (!activePR.isEmpty() && !normalizedRect.isEmpty())
        ? PdfCanvasTools::mapNormalizedRectToPixels(normalizedRect, activePR.size(), m_rotationDegrees)
        : QRect();

    startSignature(image, fieldPix.isEmpty() ? QPoint() : fieldPix.center());

    if (!fieldPix.isEmpty() && m_transformBox && !image.isNull()) {
        const QSize fitted = image.size().scaled(
            qMax(40, fieldPix.width() - 6),
            qMax(24, fieldPix.height() - 6),
            Qt::KeepAspectRatio);
        QRect box(0, 0, fitted.width(), fitted.height());
        box.moveCenter(fieldPix.center());
        m_transformBox->setBoxRect(box);
        update();
    }
}

void PdfPageWidget::startInsertImage(const QImage &image, const QPoint &initialPos)
{
    setToolMode(PdfToolMode::InsertImage);

    QRect activePR = pageRect(m_activePageIndex);
    int pageW = activePR.width() > 0 ? activePR.width() : width();
    int pageH = activePR.height() > 0 ? activePR.height() : height();

    // Determine clean proportional display dimensions based on page bounds
    int maxW = (pageW > 100) ? qRound(pageW * 0.82) : 600;
    int maxH = (pageH > 100) ? qRound(pageH * 0.82) : 800;

    QSize defSize(280, 200);
    if (!image.isNull() && image.width() > 0 && image.height() > 0) {
        if (image.width() <= 320 && image.height() <= 320) {
            defSize = image.size();
        } else {
            defSize = image.size().scaled(maxW, maxH, Qt::KeepAspectRatio);
        }
    }

    QPoint targetPos = initialPos;
    if (targetPos.isNull()) {
        targetPos = activePR.isValid() ? (activePR.center() - activePR.topLeft()) : visibleCenter();
    }

    if (m_transformBox) {
        m_transformBox->setScaleFactor(m_scaleX);
        m_transformBox->setGeometry(pageRect(m_activePageIndex));
        m_transformBox->showImage(image, targetPos, defSize, PdfTransformItemType::Image);
        emit imageEditStarted(m_transformBox->imageScalePercent());
    }
}

void PdfPageWidget::setInsertedImageScale(int percent)
{
    if (m_transformBox && m_transformBox->isVisible() &&
        (m_transformBox->itemType() == PdfTransformItemType::Image ||
         m_transformBox->itemType() == PdfTransformItemType::Signature)) {
        m_transformBox->setImageScalePercent(percent);
    }
}

void PdfPageWidget::fitInsertedImageToPage()
{
    if (m_transformBox && m_transformBox->isVisible() &&
        (m_transformBox->itemType() == PdfTransformItemType::Image ||
         m_transformBox->itemType() == PdfTransformItemType::Signature)) {
        m_transformBox->fitToFullPage();
    }
}

void PdfPageWidget::smartFitInsertedImage()
{
    if (!m_transformBox || !m_transformBox->isVisible() ||
        (m_transformBox->itemType() != PdfTransformItemType::Image &&
         m_transformBox->itemType() != PdfTransformItemType::Signature)) {
        return;
    }

    const QRect activePR = pageRect(m_activePageIndex);
    const int pageW = activePR.width() > 0 ? activePR.width() : width();
    const int pageH = activePR.height() > 0 ? activePR.height() : height();
    if (pageW < 60 || pageH < 60) {
        m_transformBox->fitToFullPage();
        return;
    }

    // Collect obstacles (Poppler text boxes + existing annotations) in page-local pixel coordinates
    QVector<QRect> obstacles;
    const int pad = 8;
    for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
        if (m_permanentlyErasedBoxIndices.contains(i) || !m_textBoxes[i]) continue;
        const QRectF b = m_textBoxes[i]->boundingBox();
        QRect r(qRound(b.x() * m_scaleX) - pad,
                qRound(b.y() * m_scaleY) - pad,
                qRound(b.width() * m_scaleX) + pad * 2,
                qRound(b.height() * m_scaleY) + pad * 2);
        if (r.isValid()) obstacles.append(r);
    }

    if (m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
        if (p) {
            const auto annots = p->annotations();
            for (const auto &ann : annots) {
                if (!ann) continue;
                const QRectF bn = ann->boundary();
                if (!bn.isValid() || bn.isEmpty()) continue;
                QRect r(qRound(bn.x() * pageW) - pad,
                        qRound(bn.y() * pageH) - pad,
                        qRound(bn.width() * pageW) + pad * 2,
                        qRound(bn.height() * pageH) + pad * 2);
                if (r.isValid()) obstacles.append(r);
            }
        }
    }

    // Build a fast 48x64 occupancy grid inside safe page margins and find the largest empty rectangle
    // that maximizes the proportionally fitted image area.
    const int marginX = std::max(12, pageW / 32);
    const int marginY = std::max(12, pageH / 32);
    const QRect safeArea(marginX, marginY, std::max(24, pageW - marginX * 2), std::max(24, pageH - marginY * 2));

    constexpr int kCols = 48;
    constexpr int kRows = 64;
    const double cellW = static_cast<double>(safeArea.width()) / kCols;
    const double cellH = static_cast<double>(safeArea.height()) / kRows;

    std::vector<uint8_t> occ(kRows * kCols, 0);
    for (const QRect &obs : obstacles) {
        const QRect clipped = obs.intersected(safeArea);
        if (clipped.isEmpty()) continue;
        const int c0 = qBound(0, static_cast<int>((clipped.left() - safeArea.left()) / cellW), kCols - 1);
        const int c1 = qBound(0, static_cast<int>((clipped.right() - safeArea.left()) / cellW), kCols - 1);
        const int r0 = qBound(0, static_cast<int>((clipped.top() - safeArea.top()) / cellH), kRows - 1);
        const int r1 = qBound(0, static_cast<int>((clipped.bottom() - safeArea.top()) / cellH), kRows - 1);
        for (int r = r0; r <= r1; ++r) {
            for (int c = c0; c <= c1; ++c) {
                occ[r * kCols + c] = 1;
            }
        }
    }

    const QSize imgSize = m_transformBox->image().size();
    QRect bestRect;
    qint64 bestFittedArea = 0;

    std::vector<int> heights(kCols, 0);
    std::vector<int> st;
    st.reserve(kCols + 1);

    for (int r = 0; r < kRows; ++r) {
        for (int c = 0; c < kCols; ++c) {
            heights[c] = occ[r * kCols + c] ? 0 : (heights[c] + 1);
        }
        st.clear();
        for (int c = 0; c <= kCols; ++c) {
            const int curH = (c < kCols) ? heights[c] : 0;
            while (!st.empty() && heights[st.back()] > curH) {
                const int hCells = heights[st.back()];
                st.pop_back();
                const int leftCol = st.empty() ? 0 : (st.back() + 1);
                const int rightCol = c - 1;
                const int wCells = rightCol - leftCol + 1;

                const QRect cand(safeArea.left() + qRound(leftCol * cellW),
                                 safeArea.top() + qRound((r - hCells + 1) * cellH),
                                 qRound(wCells * cellW),
                                 qRound(hCells * cellH));
                if (cand.width() < 48 || cand.height() < 36) continue;

                const QSize fitted = imgSize.isValid()
                    ? imgSize.scaled(cand.size(), Qt::KeepAspectRatio)
                    : cand.size();
                const qint64 area = static_cast<qint64>(fitted.width()) * fitted.height();
                if (area > bestFittedArea) {
                    bestFittedArea = area;
                    bestRect = cand;
                }
            }
            st.push_back(c);
        }
    }

    if (bestRect.isValid() && bestFittedArea > 0) {
        m_transformBox->fitToTargetRect(bestRect);
    } else {
        m_transformBox->fitToFullPage();
        QToolTip::showText(QCursor::pos(), tr("Page has limited free space — fitted to page"));
    }
}

void PdfPageWidget::ocrInsertedImage()
{
    if (m_transformBox && m_transformBox->isVisible() &&
        (m_transformBox->itemType() == PdfTransformItemType::Image ||
         m_transformBox->itemType() == PdfTransformItemType::Signature)) {
        const QImage img = m_transformBox->image();
        if (!img.isNull()) {
            emit scanSnippetRequested(img);
        }
    }
}

void PdfPageWidget::clearPendingErasedState()
{
    m_pendingErasedPtRect = QRectF();
    m_pendingErasedNormRect = QRectF();
    m_pendingErasedBgColor = Qt::white;
    m_pendingErasedPreviewPatch = QImage();
    m_pendingErasedBoxIndices.clear();
    m_collidingTextPtRects.clear();
    if (m_transformBox) {
        m_transformBox->setHasCollision(false);
    }
}

void PdfPageWidget::updatePendingErasedPreviewPatch()
{
    m_pendingErasedPreviewPatch = QImage();
    if (!m_doc || m_activePageIndex < 0 || m_activePageIndex >= m_doc->numPages() ||
        !m_pendingErasedPtRect.isValid() || m_pendingErasedPtRect.isEmpty()) {
        return;
    }

    double scaleX = m_scaleX;
    double scaleY = m_scaleY;
    if (m_activePageIndex < m_pageLayouts.size()) {
        scaleX = m_pageLayouts[m_activePageIndex].scaleX;
        scaleY = m_pageLayouts[m_activePageIndex].scaleY;
    }
    if (scaleX <= 0.0 || scaleY <= 0.0) {
        return;
    }

    QRect wipedPix(qRound(m_pendingErasedPtRect.x() * scaleX),
                   qRound(m_pendingErasedPtRect.y() * scaleY),
                   qRound(m_pendingErasedPtRect.width() * scaleX),
                   qRound(m_pendingErasedPtRect.height() * scaleY));
    if (wipedPix.width() <= 0 || wipedPix.height() <= 0) {
        return;
    }

    // If the pending erased text is an existing annotation, the underlying vector stream
    // has already been redacted. Bypassing python vector redaction here avoids spurious redactions.
    if (m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
        std::unique_ptr<Poppler::Page> page(m_doc->page(m_activePageIndex));
        if (page) {
            auto annots = page->annotations();
            for (const auto &ann : annots) {
                if (ann && (ann->subType() == Poppler::Annotation::AText || ann->subType() == Poppler::Annotation::AStamp)) {
                    QRectF b = ann->boundary();
                    if (b.intersects(m_pendingErasedNormRect) || b.contains(m_pendingErasedNormRect.center())) {
                        return;
                    }
                }
            }
        }
    }

    QString srcPath = m_filePath;
    QString tempConvPath;
    QTemporaryFile tempFile(QDir::tempPath() + "/bubez_preview_src_XXXXXX.pdf");
    tempFile.setAutoRemove(false);
    if (tempFile.open()) {
        tempConvPath = tempFile.fileName();
        tempFile.close();
        QFile::remove(tempConvPath);

        std::unique_ptr<Poppler::PDFConverter> conv = m_doc->pdfConverter();
        if (conv) {
            conv->setPDFOptions(Poppler::PDFConverter::WithChanges);
            conv->setOutputFileName(tempConvPath);
            if (conv->convert() && QFile::exists(tempConvPath)) {
                srcPath = tempConvPath;
            }
        }
    }

    if (srcPath.isEmpty() || !QFile::exists(srcPath)) {
        if (!tempConvPath.isEmpty()) {
            QFile::remove(tempConvPath);
        }
        return;
    }

    QString outRedacted;
    QString errMsg;
    if (PdfDocumentOps::removeVectorTextFromPage(srcPath, m_activePageIndex, m_pendingErasedPtRect, outRedacted, errMsg)) {
        std::unique_ptr<Poppler::Document> redDoc = Poppler::Document::load(outRedacted);
        if (redDoc && !redDoc->isLocked() && m_activePageIndex < redDoc->numPages()) {
            redDoc->setRenderHint(Poppler::Document::Antialiasing, true);
            redDoc->setRenderHint(Poppler::Document::TextAntialiasing, true);
            redDoc->setRenderHint(Poppler::Document::ThinLineSolid, true);
            std::unique_ptr<Poppler::Page> redPage = redDoc->page(m_activePageIndex);
            if (redPage) {
                Poppler::Page::Rotation popplerRot = Poppler::Page::Rotate0;
                if (m_rotationDegrees == 90) popplerRot = Poppler::Page::Rotate90;
                else if (m_rotationDegrees == 180) popplerRot = Poppler::Page::Rotate180;
                else if (m_rotationDegrees == 270) popplerRot = Poppler::Page::Rotate270;
                double dpiX = scaleX * 72.0;
                double dpiY = scaleY * 72.0;
                m_pendingErasedPreviewPatch = redPage->renderToImage(
                    dpiX, dpiY,
                    wipedPix.x(), wipedPix.y(), wipedPix.width(), wipedPix.height(),
                    popplerRot);
            }
        }
        redDoc.reset();
        QFile::remove(outRedacted);
    }

    if (!tempConvPath.isEmpty()) {
        QFile::remove(tempConvPath);
    }
}

void PdfPageWidget::updateTransformBoxCollision()
{
    m_collidingTextPtRects.clear();

    if (!m_transformBox || !m_transformBox->isVisible() ||
        m_transformBox->itemType() != PdfTransformItemType::Text ||
        m_textBoxes.empty() || m_scaleX <= 0.0 || m_scaleY <= 0.0) {
        if (m_transformBox) {
            m_transformBox->setHasCollision(false);
        }
        update();
        return;
    }

    QRect boxPix = m_transformBox->boxRect();
    QRectF boxPt(boxPix.x() / m_scaleX,
                 boxPix.y() / m_scaleY,
                 boxPix.width() / m_scaleX,
                 boxPix.height() / m_scaleY);

    // Apply a slight inner tolerance on the placed box so touching baseline margins do not false-trigger
    QRectF shrunkBoxPt = boxPt.adjusted(0.8, 1.2, -0.8, -1.2);
    if (!shrunkBoxPt.isValid() || shrunkBoxPt.isEmpty()) {
        shrunkBoxPt = boxPt;
    }

    for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
        if (m_pendingErasedBoxIndices.contains(i) || m_permanentlyErasedBoxIndices.contains(i)) {
            continue;
        }
        if (!m_textBoxes[i] || m_textBoxes[i]->text().trimmed().isEmpty()) {
            continue;
        }
        QRectF wordPt = m_textBoxes[i]->boundingBox();
        if (!wordPt.isValid() || wordPt.isEmpty()) {
            continue;
        }
        // Ignore ghost text whose center lies inside the currently wiped block
        if (m_pendingErasedPtRect.isValid() && !m_pendingErasedPtRect.isEmpty() &&
            m_pendingErasedPtRect.contains(wordPt.center())) {
            continue;
        }

        // Shrink candidate word box by 1.2-1.5pt to exclude invisible font ascender/descender padding
        double tolX = std::min(1.2, wordPt.width() * 0.15);
        double tolY = std::min(1.5, wordPt.height() * 0.20);
        QRectF coreWordPt = wordPt.adjusted(tolX, tolY, -tolX, -tolY);
        if (!coreWordPt.isValid() || coreWordPt.isEmpty()) {
            coreWordPt = wordPt;
        }

        if (shrunkBoxPt.intersects(coreWordPt)) {
            m_collidingTextPtRects.append(wordPt);
        }
    }

    m_transformBox->setHasCollision(!m_collidingTextPtRects.isEmpty());
    update();
}

void PdfPageWidget::cutSelection()
{
    if (m_selectedIndices.empty() || m_textBoxes.empty()) return;

    // 1. Copy text to system clipboard
    copySelectionToClipboard();

    // 2. Identify unified bounding rectangle of the selected text boxes and sample background color
    QRectF unionPtRect;
    for (int idx : m_selectedIndices) {
        if (idx >= 0 && idx < static_cast<int>(m_textBoxes.size())) {
            m_permanentlyErasedBoxIndices.insert(idx);
            if (unionPtRect.isNull()) {
                unionPtRect = m_textBoxes[idx]->boundingBox();
            } else {
                unionPtRect = unionPtRect.united(m_textBoxes[idx]->boundingBox());
            }
        }
    }

    double pageWPt = width() / m_scaleX;
    double pageHPt = height() / m_scaleY;
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        pageWPt = m_pageLayouts[m_activePageIndex].rect.width() / m_scaleX;
        pageHPt = m_pageLayouts[m_activePageIndex].rect.height() / m_scaleY;
    }

    if (pageWPt > 0 && pageHPt > 0 && unionPtRect.isValid() && !unionPtRect.isEmpty()) {
        // Also mark any overlapping duplicate boxes inside unionPtRect as erased
        QRectF paddedUnion = unionPtRect.adjusted(-1.0, -1.0, 1.0, 1.0);
        for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
            if (m_textBoxes[i] && paddedUnion.contains(m_textBoxes[i]->boundingBox().center())) {
                m_permanentlyErasedBoxIndices.insert(i);
            }
        }

        QRectF normRect(std::max(0.0, (unionPtRect.x() - 1.0) / pageWPt),
                        std::max(0.0, (unionPtRect.y() - 1.0) / pageHPt),
                        std::min(1.0, (unionPtRect.width() + 2.0) / pageWPt),
                        std::min(1.0, (unionPtRect.height() + 2.0) / pageHPt));

        // Erase text cleanly via vector redaction / annotation removal without stamping opaque white
        emit eraseOriginalTextRequested(m_activePageIndex, unionPtRect, normRect);
    }

    // 3. Clear selection and update display
    m_selectedIndices.clear();
    update();
    emit selectionChanged(false);

    QToolTip::showText(QCursor::pos(), tr("✂️ Text cut and copied to clipboard"));
}

QColor PdfPageWidget::sampleBackgroundColorForRect(int pageIndex, const QRectF &ptRect) const
{
    if (pageIndex < 0 || !ptRect.isValid() || ptRect.isEmpty()) {
        return Qt::white;
    }

    QImage pageImg;
    if (m_pageCache.contains(pageIndex) && !m_pageCache[pageIndex].isNull()) {
        pageImg = m_pageCache[pageIndex].toImage();
    } else if (m_doc && pageIndex >= 0 && pageIndex < m_doc->numPages()) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(pageIndex));
        if (p) {
            double dpi = m_scaleX * 72.0;
            pageImg = p->renderToImage(dpi, dpi);
        }
    }

    if (pageImg.isNull()) return Qt::white;

    QRect pixelRect(qRound(ptRect.x() * m_scaleX),
                    qRound(ptRect.y() * m_scaleY),
                    qRound(ptRect.width() * m_scaleX),
                    qRound(ptRect.height() * m_scaleY));

    return PdfCanvasTools::sampleBackgroundColor(pageImg, pixelRect);
}

void PdfPageWidget::launchTextTransform(bool startInEditMode)
{
    if (m_selectedIndices.empty() || m_textBoxes.empty()) return;

    captureSelectedTextFormat(true);
    QString text = selectedText();

    clearPendingErasedState();

    QRectF unionPtRect;
    for (int idx : m_selectedIndices) {
        if (idx >= 0 && idx < static_cast<int>(m_textBoxes.size())) {
            m_pendingErasedBoxIndices.insert(idx);
            if (unionPtRect.isNull()) {
                unionPtRect = m_textBoxes[idx]->boundingBox();
            } else {
                unionPtRect = unionPtRect.united(m_textBoxes[idx]->boundingBox());
            }
        }
    }

    if (unionPtRect.isEmpty() || unionPtRect.width() <= 0.0 || unionPtRect.height() <= 0.0) return;

    // Also include any overlapping or duplicate text boxes inside the unified selection block
    QRectF paddedUnionPt = unionPtRect.adjusted(-1.0, -1.0, 1.0, 1.0);
    for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
        if (m_textBoxes[i] && paddedUnionPt.contains(m_textBoxes[i]->boundingBox().center())) {
            m_pendingErasedBoxIndices.insert(i);
        }
    }

    m_selectedTextPtRect = unionPtRect;
    m_selectedTextPageIndex = m_activePageIndex;

    double pageWPt = width() / m_scaleX;
    double pageHPt = height() / m_scaleY;
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        pageWPt = m_pageLayouts[m_activePageIndex].rect.width() / m_scaleX;
        pageHPt = m_pageLayouts[m_activePageIndex].rect.height() / m_scaleY;
    }

    if (pageWPt > 0.0 && pageHPt > 0.0) {
        m_pendingErasedPtRect = paddedUnionPt;
        m_pendingErasedNormRect = QRectF(std::max(0.0, paddedUnionPt.x() / pageWPt),
                                         std::max(0.0, paddedUnionPt.y() / pageHPt),
                                         std::min(1.0, paddedUnionPt.width() / pageWPt),
                                         std::min(1.0, paddedUnionPt.height() / pageHPt));
        m_selectedTextNormRect = m_pendingErasedNormRect;
        m_pendingErasedBgColor = sampleBackgroundColorForRect(m_activePageIndex, unionPtRect);
        updatePendingErasedPreviewPatch();
    }

    // Immediately clear text selection and repaint so the selected block is visually wiped on canvas
    m_selectedIndices.clear();
    emit selectionChanged(false);
    update();

    QFont font = m_lastCopiedTextFormat.valid ? m_lastCopiedTextFormat.font : m_typewriterFont;
    QColor color = m_lastCopiedTextFormat.valid ? m_lastCopiedTextFormat.color : m_typewriterColor;

    // Position the transform box directly over the wiped area with tight bounding box
    QRect origPixRect(qRound(unionPtRect.left() * m_scaleX),
                      qRound(unionPtRect.top() * m_scaleY),
                      qRound(unionPtRect.width() * m_scaleX),
                      qRound(unionPtRect.height() * m_scaleY));
    QPoint targetTopLeft(origPixRect.left(), origPixRect.top());
    int suggestedW = origPixRect.width() + 8;

    setToolMode(PdfToolMode::Typewriter);

    PdfTextBgMode bgMode = PdfTextBgMode::Transparent;
    QColor sampledBg = m_pendingErasedBgColor.isValid() ? m_pendingErasedBgColor : Qt::white;

    if (m_transformBox) {
        m_transformBox->setScaleFactor(m_scaleX);
        m_transformBox->setGeometry(pageRect(m_activePageIndex));
        m_transformBox->showText(text, font, color, bgMode, sampledBg,
                                 QRect(targetTopLeft.x(), targetTopLeft.y(), suggestedW, origPixRect.height()),
                                 targetTopLeft);
        m_transformBox->setTextModified(true);
        if (startInEditMode) {
            m_transformBox->setPlacementMode(false);
            if (m_transformBox->inlineTextEdit()) {
                m_transformBox->inlineTextEdit()->setFocus();
                m_transformBox->inlineTextEdit()->selectAll();
            }
        } else {
            m_transformBox->setPlacementMode(true, QPoint(), suggestedW, targetTopLeft);
        }
    }

    updateTransformBoxCollision();
    if (startInEditMode) {
        emit inPlaceTextEditStarted(text, font, color, bgMode, sampledBg);
    }
}

void PdfPageWidget::startInPlaceTextEdit()
{
    launchTextTransform(true);
}

void PdfPageWidget::updateTextBgProperties(PdfTextBgMode mode, const QColor &color)
{
    if (m_transformBox && m_transformBox->itemType() == PdfTransformItemType::Text) {
        m_transformBox->setTextBgColor(color);
        m_transformBox->setTextBgMode(mode);
    }
}

void PdfPageWidget::commitInPlaceTextEdit()
{
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Text) {
        onTransformBoxApplied();
    }
}

void PdfPageWidget::editSelectedTextWithWhiteout()
{
    startInPlaceTextEdit();
}

void PdfPageWidget::moveSelectedText()
{
    launchTextTransform(false);
}

void PdfPageWidget::redactSelectedText()
{
    if (m_selectedIndices.empty() || m_textBoxes.empty()) return;

    QRectF unionPtRect;
    for (int idx : m_selectedIndices) {
        if (idx >= 0 && idx < static_cast<int>(m_textBoxes.size())) {
            if (unionPtRect.isNull()) {
                unionPtRect = m_textBoxes[idx]->boundingBox();
            } else {
                unionPtRect = unionPtRect.united(m_textBoxes[idx]->boundingBox());
            }
        }
    }

    if (unionPtRect.isEmpty() || unionPtRect.width() <= 0.0 || unionPtRect.height() <= 0.0) return;

    double pageWPt = width() / m_scaleX;
    double pageHPt = height() / m_scaleY;
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        pageWPt = m_pageLayouts[m_activePageIndex].rect.width() / m_scaleX;
        pageHPt = m_pageLayouts[m_activePageIndex].rect.height() / m_scaleY;
    }

    if (pageWPt > 0.0 && pageHPt > 0.0) {
        QRectF normRect(std::max(0.0, (unionPtRect.x() - 1.0) / pageWPt),
                        std::max(0.0, (unionPtRect.y() - 1.0) / pageHPt),
                        std::min(1.0, (unionPtRect.width() + 2.0) / pageWPt),
                        std::min(1.0, (unionPtRect.height() + 2.0) / pageHPt));
        int pixW = std::max(4, qRound((unionPtRect.width() + 2.0) * m_scaleX));
        int pixH = std::max(4, qRound((unionPtRect.height() + 2.0) * m_scaleY));
        QImage blackImg(pixW, pixH, QImage::Format_ARGB32_Premultiplied);
        blackImg.fill(Qt::black);
        emit addStampAnnotationRequested(blackImg, normRect);
    }

    m_selectedIndices.clear();
    update();
    emit selectionChanged(false);

    QToolTip::showText(QCursor::pos(), tr("⬛ Text redacted"));
}

void PdfPageWidget::updateTypewriterProperties(const QFont &font, const QColor &color, bool whiteout)
{
    m_typewriterFont = font;
    m_typewriterColor = color;
    m_typewriterWhiteout = whiteout;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Text) {
        m_transformBox->updateTextFont(font);
        m_transformBox->updateTextColor(color);
        m_transformBox->updateTextWhiteout(whiteout);
    }
}

void PdfPageWidget::updateShapeProperties(int strokeWidth, const QColor &strokeColor, const QColor &fillColor)
{
    m_shapeStrokeWidth = strokeWidth;
    m_shapeStrokeColor = strokeColor;
    m_shapeFillColor = fillColor;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Shape) {
        m_transformBox->updateShape(m_shapeType, strokeWidth, strokeColor, fillColor);
    }
}

void PdfPageWidget::updateShapeProperties(int shapeType, int strokeWidth, const QColor &strokeColor, const QColor &fillColor)
{
    m_shapeType = shapeType;
    m_shapeStrokeWidth = strokeWidth;
    m_shapeStrokeColor = strokeColor;
    m_shapeFillColor = fillColor;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Shape) {
        if (shapeType == 10) {
            m_transformBox->dismiss();
        } else {
            m_transformBox->updateShape(shapeType, strokeWidth, strokeColor, fillColor);
        }
    }
}

void PdfPageWidget::updateSelectedStampProperties(const QString &text, const QColor &color, qreal angle, int style, int fontSize)
{
    m_watermarkText = text;
    m_watermarkColor = color.isValid() ? color : QColor(QStringLiteral("#dc2626"));
    m_watermarkAngle = angle;
    m_watermarkStyle = style;
    m_watermarkSize = (fontSize > 0) ? fontSize : 28;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Watermark) {
        m_transformBox->updateWatermark(text, angle, 0.90, m_watermarkColor, style, m_watermarkSize);
    }
}

void PdfPageWidget::commitActiveTransformBox()
{
    if (m_transformBox && m_transformBox->isVisible()) {
        onTransformBoxApplied();
    }
}

void PdfPageWidget::dragEnterEvent(QDragEnterEvent *event)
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

void PdfPageWidget::dropEvent(QDropEvent *event)
{
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        const auto urls = event->mimeData()->urls();
        for (const auto &url : urls) {
            QString path = url.toLocalFile();
            QImage img(path);
            if (!img.isNull()) {
                if (!m_isEditMode) {
                    emit editModeRequested();
                }
                int clickedPage = pageIndexAtPos(event->position().toPoint());
                if (clickedPage >= 0 && clickedPage != m_activePageIndex) {
                    setActivePage(clickedPage);
                }
                QRect activePR = pageRect(m_activePageIndex);
                QPoint localPos = event->position().toPoint() - activePR.topLeft();
                startInsertImage(img, localPos);
                event->acceptProposedAction();
                return;
            }
        }
    }
    QWidget::dropEvent(event);
}

void PdfPageWidget::startSelectArea()
{
    if (!m_selectedIndices.empty()) {
        m_selectedIndices.clear();
        emit selectionChanged(false);
    }
    clearAreaSelection();
    setToolMode(PdfToolMode::SelectArea);
}

bool PdfPageWidget::hasAreaSelection() const
{
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::AreaSelection) {
        return true;
    }
    return m_hasAreaSelection;
}

void PdfPageWidget::cutSelectedArea()
{
    m_lastClipType = LastClipType::AreaImage;
    m_lastCopiedTextFormat.valid = false;

    QRect r;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::AreaSelection) {
        r = m_transformBox->boxRect();
        m_transformBox->dismiss();
    } else if (m_hasAreaSelection && m_selectedAreaRect.width() >= 4 && m_selectedAreaRect.height() >= 4) {
        r = m_selectedAreaRect;
    }
    clearAreaSelection();

    if (r.width() < 4 || r.height() < 4) return;

    QRectF pointRect(r.x() / m_scaleX,
                    r.y() / m_scaleY,
                    r.width() / m_scaleX,
                    r.height() / m_scaleY);

    emit cutAreaRequested(pointRect);
}

void PdfPageWidget::copySelectedArea()
{
    copySelectedAreaImage();
}

void PdfPageWidget::copySelectedAreaImage()
{
    m_lastClipType = LastClipType::AreaImage;
    m_lastCopiedTextFormat.valid = false;

    QRect r;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::AreaSelection) {
        r = m_transformBox->boxRect();
    } else if (m_hasAreaSelection && m_selectedAreaRect.width() >= 4 && m_selectedAreaRect.height() >= 4) {
        r = m_selectedAreaRect;
    }

    if (r.width() < 4 || r.height() < 4 || m_scaleX <= 0.0 || m_scaleY <= 0.0) return;

    QRectF pointRect(r.x() / m_scaleX,
                    r.y() / m_scaleY,
                    r.width() / m_scaleX,
                    r.height() / m_scaleY);

    emit copyAreaRequested(pointRect);
}

void PdfPageWidget::copySelectedAreaText()
{
    QRect r;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::AreaSelection) {
        r = m_transformBox->boxRect();
    } else if (m_hasAreaSelection && m_selectedAreaRect.width() >= 4 && m_selectedAreaRect.height() >= 4) {
        r = m_selectedAreaRect;
    }

    if (r.width() < 4 || r.height() < 4 || m_scaleX <= 0.0 || m_scaleY <= 0.0) return;

    QRectF areaPtRect(r.x() / m_scaleX, r.y() / m_scaleY, r.width() / m_scaleX, r.height() / m_scaleY);

    QString extractedText;
    std::vector<int> containedIndices;
    for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
        if (!m_textBoxes[i]) continue;
        QRectF b = m_textBoxes[i]->boundingBox();
        if (areaPtRect.contains(b.center()) ||
            (areaPtRect.intersects(b) && areaPtRect.intersected(b).width() >= b.width() * 0.35)) {
            containedIndices.push_back(i);
        }
    }

    if (!containedIndices.empty()) {
        for (size_t k = 0; k < containedIndices.size(); ++k) {
            int idx = containedIndices[k];
            extractedText += m_textBoxes[idx]->text();
            if (k + 1 < containedIndices.size()) {
                int nextIdx = containedIndices[k + 1];
                QRectF currR = m_textBoxes[idx]->boundingBox();
                QRectF nextR = m_textBoxes[nextIdx]->boundingBox();
                double vertDiff = nextR.center().y() - currR.center().y();
                double lineH = std::max(6.0, currR.height());
                if (vertDiff > lineH * 0.45) {
                    extractedText += (vertDiff > lineH * 1.4) ? QStringLiteral("\n\n") : QStringLiteral("\n");
                } else if (m_textBoxes[idx]->hasSpaceAfter() || nextR.left() > currR.right() + 1.0) {
                    extractedText += QStringLiteral(" ");
                }
            } else if (m_textBoxes[idx]->hasSpaceAfter()) {
                extractedText += QStringLiteral(" ");
            }
        }
    }

    // Direct Poppler text extraction fallback in area rect
    if (extractedText.trimmed().isEmpty() && m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
        if (p) {
            extractedText = p->text(areaPtRect).trimmed();
        }
    }

    QString trimmed = extractedText.trimmed();
    if (!trimmed.isEmpty()) {
        m_lastClipType = LastClipType::Text;
        QApplication::clipboard()->setText(trimmed);
        QToolTip::showText(QCursor::pos(), tr("📋 Copied text from area (%1 characters)").arg(trimmed.length()));
    } else {
        // Fallback to image copy if area contains no selectable text
        copySelectedAreaImage();
    }
}

void PdfPageWidget::ocrSelectedArea()
{
    if (m_transformBox && m_transformBox->isVisible()) {
        if (m_transformBox->itemType() == PdfTransformItemType::Image && !m_transformBox->image().isNull()) {
            emit scanSnippetRequested(m_transformBox->image());
            return;
        }
        if (m_transformBox->itemType() == PdfTransformItemType::AreaSelection) {
            QRect r = m_transformBox->boxRect();
            if (r.width() >= 4 && r.height() >= 4 && m_scaleX > 0.0 && m_scaleY > 0.0) {
                QRectF pointRect(r.x() / m_scaleX,
                                r.y() / m_scaleY,
                                r.width() / m_scaleX,
                                r.height() / m_scaleY);
                emit ocrAreaRequested(pointRect);
                return;
            }
        }
    }

    if (m_hasAreaSelection && m_selectedAreaRect.width() >= 4 && m_selectedAreaRect.height() >= 4) {
        QRect r = m_selectedAreaRect;
        if (m_scaleX > 0.0 && m_scaleY > 0.0) {
            QRectF pointRect(r.x() / m_scaleX,
                            r.y() / m_scaleY,
                            r.width() / m_scaleX,
                            r.height() / m_scaleY);
            emit ocrAreaRequested(pointRect);
            return;
        }
    }
}

void PdfPageWidget::clearAreaSelection()
{
    if (m_transformBox && m_transformBox->itemType() == PdfTransformItemType::AreaSelection) {
        m_transformBox->dismiss();
    }
    if (m_hasAreaSelection) {
        m_hasAreaSelection = false;
        m_selectedAreaRect = QRect();
        update();
        emit selectionChanged(!m_selectedIndices.empty());
    }
}

void PdfPageWidget::pasteFromClipboard(const QPoint &targetPos)
{
    const QClipboard *clipboard = QApplication::clipboard();
    QImage img = clipboard->image();
    QString text = clipboard->text();

    bool hasImage = !img.isNull() && img.width() > 0 && img.height() > 0;
    bool hasText = !text.isEmpty();

    if (!hasImage && !hasText) {
        QToolTip::showText(QCursor::pos(), tr("📋 Clipboard is empty"));
        return;
    }

    // Determine target page and convert canvas coordinates to page-local coordinates
    QPoint localPos;
    if (targetPos.isNull()) {
        localPos = visibleCenter();
    } else {
        int pageIdx = pageIndexAtPos(targetPos);
        if (pageIdx >= 0 && pageIdx != m_activePageIndex) {
            setActivePage(pageIdx);
        }
        QRect pr = pageRect(m_activePageIndex);
        if (pr.isValid()) {
            if (pr.contains(targetPos)) {
                localPos = targetPos - pr.topLeft();
            } else if (targetPos.x() >= 0 && targetPos.x() <= pr.width() &&
                       targetPos.y() >= 0 && targetPos.y() <= pr.height()) {
                // targetPos is already in page-local coordinates
                localPos = targetPos;
            } else {
                localPos = targetPos - pr.topLeft();
                localPos.setX(qBound(30, localPos.x(), qMax(30, pr.width() - 30)));
                localPos.setY(qBound(30, localPos.y(), qMax(30, pr.height() - 30)));
            }
        } else {
            localPos = visibleCenter();
        }
    }

    auto extractFormatFromClipboard = [this, clipboard, &text](QFont &outFont, QColor &outColor) {
        bool hasCustomFormat = false;
        const QMimeData *mimeData = clipboard->mimeData();
        if (mimeData && mimeData->hasFormat(QStringLiteral("application/x-bubez-text-format"))) {
            QByteArray raw = mimeData->data(QStringLiteral("application/x-bubez-text-format"));
            QJsonDocument doc = QJsonDocument::fromJson(raw);
            if (!doc.isNull() && doc.isObject()) {
                QJsonObject obj = doc.object();
                QString fam = obj[QStringLiteral("family")].toString();
                double pt = obj[QStringLiteral("pointSize")].toDouble();
                QString col = obj[QStringLiteral("color")].toString();
                bool b = obj[QStringLiteral("bold")].toBool();
                bool it = obj[QStringLiteral("italic")].toBool();

                if (!fam.isEmpty()) outFont.setFamily(fam);
                if (pt > 0.0) outFont.setPointSizeF(pt);
                outFont.setBold(b);
                outFont.setItalic(it);
                if (b && it) outFont.setStyleName(QStringLiteral("Bold Italic"));
                else if (b) outFont.setStyleName(QStringLiteral("Bold"));
                else if (it) outFont.setStyleName(QStringLiteral("Italic"));
                if (!col.isEmpty()) outColor = QColor(col);
                hasCustomFormat = true;

                m_lastCopiedTextFormat.font = outFont;
                m_lastCopiedTextFormat.color = outColor;
                m_lastCopiedTextFormat.valid = true;
            }
        }

        if (!hasCustomFormat) {
            if (m_lastCopiedTextFormat.valid) {
                outFont = m_lastCopiedTextFormat.font;
                outColor = m_lastCopiedTextFormat.color;
            } else {
                detectTextFormatFromDocument(text);
                outFont = m_lastCopiedTextFormat.valid ? m_lastCopiedTextFormat.font : QFont(QStringLiteral("Sans Serif"), 12);
                outColor = m_lastCopiedTextFormat.valid ? m_lastCopiedTextFormat.color : Qt::black;
            }
        }
    };

    // 1. If an area or image was copied/cut:
    if (hasImage && (m_lastClipType == LastClipType::AreaImage || !hasText)) {
        startInsertImage(img, localPos);
        return;
    }

    // 2. If text was copied/cut:
    if (hasText && (m_lastClipType == LastClipType::Text || !hasImage)) {
        QFont pasteFont(QStringLiteral("Sans Serif"), 12);
        QColor pasteColor = Qt::black;
        extractFormatFromClipboard(pasteFont, pasteColor);

        startTypewriter(text, pasteFont, pasteColor, false, localPos);
        if (m_transformBox) {
            m_transformBox->setPlacementMode(true, QPoint(), 0, localPos);
        }
        updateTransformBoxCollision();
        emit inPlaceTextEditStarted(text, pasteFont, pasteColor, PdfTextBgMode::Transparent, Qt::white);
        return;
    }

    // 3. Fallbacks:
    if (hasImage) {
        startInsertImage(img, localPos);
        return;
    }

    if (hasText) {
        QFont defaultFont(QStringLiteral("Sans Serif"), 12);
        QColor defaultColor = Qt::black;
        extractFormatFromClipboard(defaultFont, defaultColor);

        startTypewriter(text, defaultFont, defaultColor, false, localPos);
        if (m_transformBox) {
            m_transformBox->setPlacementMode(true, QPoint(), 0, localPos);
        }
        updateTransformBoxCollision();
        emit inPlaceTextEditStarted(text, defaultFont, defaultColor, PdfTextBgMode::Transparent, Qt::white);
        return;
    }
}

void PdfPageWidget::startWatermark(const QString &text, qreal angle, qreal opacity,
                                   const QColor &color, const QPoint &initialPos, int style, int fontSize)
{
    m_watermarkText = text.isEmpty() ? tr("CONFIDENTIAL") : text;
    m_watermarkAngle = angle;
    m_watermarkOpacity = opacity;
    m_watermarkColor = color.isValid() ? color : QColor(QStringLiteral("#dc2626"));
    m_watermarkStyle = style;
    m_watermarkSize = (fontSize > 0) ? fontSize : 28;

    if (!m_transformBox) return;

    QPoint targetPos = initialPos.isNull() ? visibleCenter() : initialPos;
    QRect activePR = pageRect(m_activePageIndex);
    int pageW = activePR.width();
    int pageH = activePR.height();
    QRect stampRect = PdfCanvasTools::calculateStampRect(m_watermarkText, m_watermarkAngle,
                                                         m_watermarkSize, targetPos, pageW, pageH);
    m_transformBox->setGeometry(activePR);
    m_transformBox->showWatermark(m_watermarkText, m_watermarkAngle, m_watermarkOpacity,
                                  m_watermarkColor, stampRect.center(), m_watermarkStyle);
    setToolMode(PdfToolMode::Watermark);
    update();
}

void PdfPageWidget::startShape(int shapeType, int strokeWidth, const QColor &strokeColor, const QColor &fillColor)
{
    m_shapeType = shapeType;
    m_shapeStrokeWidth = std::max(1, strokeWidth);
    m_shapeStrokeColor = strokeColor.isValid() ? strokeColor : Qt::red;
    m_shapeFillColor = fillColor;

    setToolMode(PdfToolMode::Shape);

    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Shape) {
        if (m_shapeType == 10) {
            m_transformBox->dismiss();
        } else {
            m_transformBox->updateShape(m_shapeType, m_shapeStrokeWidth, m_shapeStrokeColor, m_shapeFillColor);
        }
    }
    update();
}

void PdfPageWidget::setShapeType(int type)
{
    m_shapeType = type;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Shape) {
        if (type == 10) {
            m_transformBox->dismiss();
        } else {
            m_transformBox->setShapeType(type);
        }
    }
}

void PdfPageWidget::setShapeStrokeWidth(int width)
{
    m_shapeStrokeWidth = std::max(1, width);
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Shape) {
        m_transformBox->setShapeStrokeWidth(width);
    }
}

void PdfPageWidget::setShapeStrokeColor(const QColor &color)
{
    m_shapeStrokeColor = color;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Shape) {
        m_transformBox->setShapeStrokeColor(color);
    }
}

void PdfPageWidget::setShapeFillColor(const QColor &color)
{
    m_shapeFillColor = color;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Shape) {
        m_transformBox->setShapeFillColor(color);
    }
}

void PdfPageWidget::setTypewriterFont(const QFont &font)
{
    m_typewriterFont = font;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Text) {
        m_transformBox->updateTextFont(font);
    }
}

void PdfPageWidget::setTypewriterColor(const QColor &color)
{
    m_typewriterColor = color;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Text) {
        m_transformBox->updateTextColor(color);
    }
}

void PdfPageWidget::setTypewriterWhiteout(bool whiteout)
{
    m_typewriterWhiteout = whiteout;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Text) {
        m_transformBox->updateTextWhiteout(whiteout);
    }
}

void PdfPageWidget::setTypewriterAlignment(Qt::Alignment alignment)
{
    m_typewriterAlignment = alignment;
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Text) {
        m_transformBox->updateTextAlignment(alignment);
    }
}

void PdfPageWidget::startSnapshot()
{
    setToolMode(PdfToolMode::Snapshot);
}

void PdfPageWidget::startRedaction(const QColor &color, bool permanent)
{
    m_redactionColor = color.isValid() ? color : Qt::black;
    m_redactionPermanent = permanent;
    setToolMode(PdfToolMode::Redaction);
}

void PdfPageWidget::startHighlighter(const QColor &color, double opacity, bool /*isSpotlight*/)
{
    m_highlighterColor = color.isValid() ? color : QColor(255, 235, 59);
    m_highlighterOpacity = qBound(0.05, opacity, 1.0);
    m_highlighterSpotlight = false; // Spotlight mode permanently removed
    setToolMode(PdfToolMode::Highlight);
}

void PdfPageWidget::commitHighlightDrawing(const QRect &rect)
{
    if (rect.width() <= 2 || rect.height() <= 2) return;

    int pageW = width();
    int pageH = height();
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        pageW = m_pageLayouts[m_activePageIndex].rect.width();
        pageH = m_pageLayouts[m_activePageIndex].rect.height();
    }

    if (pageW <= 0 || pageH <= 0) return;

    QRectF normRect(static_cast<double>(rect.x()) / pageW,
                    static_cast<double>(rect.y()) / pageH,
                    static_cast<double>(rect.width()) / pageW,
                    static_cast<double>(rect.height()) / pageH);

    int pixW = std::max(4, qRound(rect.width() * 2.0));
    int pixH = std::max(4, qRound(rect.height() * 2.0));
    QImage highlightImg(pixW, pixH, QImage::Format_ARGB32_Premultiplied);
    QColor c = m_highlighterColor;
    c.setAlphaF(qBound(0.05, m_highlighterOpacity, 1.0));
    highlightImg.fill(c);

    emit addStampAnnotationRequested(highlightImg, normRect);
    update();
}

void PdfPageWidget::highlightSelectedText(const QColor &color, double opacity)
{
    if (m_selectedIndices.empty() || m_textBoxes.empty()) return;

    QColor hlColor = color.isValid() ? color : m_highlighterColor;
    double hlOpacity = qBound(0.05, opacity, 1.0);

    double pageWPt = width() / m_scaleX;
    double pageHPt = height() / m_scaleY;
    if (m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
        if (p) {
            pageWPt = p->pageSize().width();
            pageHPt = p->pageSize().height();
        }
    }

    if (pageWPt <= 0 || pageHPt <= 0) return;

    QList<QPair<QImage, QRectF>> hlStamps;
    for (int idx : m_selectedIndices) {
        if (idx >= 0 && idx < static_cast<int>(m_textBoxes.size())) {
            const auto &box = m_textBoxes[idx];
            QRectF ptRect = box->boundingBox();

            QRectF normRect(std::max(0.0, ptRect.x() / pageWPt),
                            std::max(0.0, ptRect.y() / pageHPt),
                            std::min(1.0, ptRect.width() / pageWPt),
                            std::min(1.0, ptRect.height() / pageHPt));

            int pixW = std::max(4, qRound(ptRect.width() * m_scaleX * 2.0));
            int pixH = std::max(4, qRound(ptRect.height() * m_scaleY * 2.0));
            QImage hlImg(pixW, pixH, QImage::Format_ARGB32_Premultiplied);
            QColor c = hlColor;
            c.setAlphaF(hlOpacity);
            hlImg.fill(c);

            hlStamps.append({hlImg, normRect});
        }
    }

    if (!hlStamps.isEmpty()) {
        emit addStampAnnotationsRequested(hlStamps);
    }

    m_selectedIndices.clear();
    update();
    emit selectionChanged(false);
}

void PdfPageWidget::updateHighlighterProperties(const QColor &color, double opacity)
{
    m_highlighterColor = color.isValid() ? color : m_highlighterColor;
    m_highlighterOpacity = qBound(0.05, opacity, 1.0);
    if (m_transformBox && m_transformBox->isVisible() && m_transformBox->itemType() == PdfTransformItemType::Highlight) {
        m_transformBox->updateHighlight(m_highlighterColor, m_highlighterOpacity);
    }
    update();
}

void PdfPageWidget::clearActiveHighlightSelection()
{
    update();
}

void PdfPageWidget::replaceSelectedText(const QString &newText, const QFont &font, const QColor &color, bool whiteout)
{
    if (newText.isEmpty()) return;

    int pageIdx = (m_selectedTextPageIndex >= 0) ? m_selectedTextPageIndex : m_activePageIndex;
    if (pageIdx < 0) pageIdx = 0;
    double pageWPt = width() / m_scaleX;
    double pageHPt = height() / m_scaleY;
    if (m_doc && pageIdx >= 0 && pageIdx < m_doc->numPages()) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(pageIdx));
        if (p) {
            pageWPt = p->pageSize().width();
            pageHPt = p->pageSize().height();
        }
    }

    if (pageWPt <= 0 || pageHPt <= 0) return;

    // 1. Erase original text cleanly via vector redaction or annotation removal without whiteout stamps
    if (m_selectedTextPtRect.isValid() && m_selectedTextNormRect.isValid()) {
        emit eraseOriginalTextRequested(pageIdx, m_selectedTextPtRect, m_selectedTextNormRect);
    }

    // 2. Emit persistent text annotation to Poppler
    emit addTextAnnotationRequested(newText, font, color, m_selectedTextNormRect, whiteout);

    m_selectedIndices.clear();
    m_selectedTextPtRect = QRectF();
    m_selectedTextNormRect = QRectF();
    m_selectedTextPageIndex = -1;
    invalidatePages();
    update();
    emit selectionChanged(false);
}

void PdfPageWidget::cancelActiveTool()
{
    if (m_transformBox && m_transformBox->isVisible()) {
        commitActiveTransformBox();
    }
    clearPendingErasedState();
    m_isDraggingTool = false;
    m_selectedTextNormRect = QRectF();
    bool wasContinuous = m_continuousMode;
    m_continuousMode = false;
    setToolMode(PdfToolMode::SelectText);
    update();
    if (wasContinuous) {
        emit continuousModeExited();
    }
}

bool PdfPageWidget::commitTransformBoxItem(const QRect &box, int pageW, int pageH)
{
    if (!m_transformBox) {
        return false;
    }

    // Normalized coordinates [0.0, 1.0] across active page
    QRectF normRect(static_cast<double>(box.x()) / pageW,
                    static_cast<double>(box.y()) / pageH,
                    static_cast<double>(box.width()) / pageW,
                    static_cast<double>(box.height()) / pageH);

    QImage annImg;
    switch (m_transformBox->itemType()) {
    case PdfTransformItemType::Signature:
    case PdfTransformItemType::Image:
        annImg = m_transformBox->image();
        break;

    case PdfTransformItemType::Redaction: {
        annImg = QImage(box.size(), QImage::Format_ARGB32_Premultiplied);
        annImg.fill(m_transformBox->redactionColor());
        break;
    }

    case PdfTransformItemType::Highlight: {
        const int pixW = std::max(4, qRound(box.width() * 2.0));
        const int pixH = std::max(4, qRound(box.height() * 2.0));
        annImg = QImage(pixW, pixH, QImage::Format_ARGB32_Premultiplied);
        QColor c = m_transformBox->highlightColor();
        c.setAlphaF(qBound(0.05, m_transformBox->highlightOpacity(), 1.0));
        annImg.fill(c);
        break;
    }

    case PdfTransformItemType::Watermark: {
        annImg = QImage(box.size(), QImage::Format_ARGB32_Premultiplied);
        annImg.fill(Qt::transparent);
        QPainter p(&annImg);
        PdfTransformBox::drawWatermarkStamp(p, QRect(QPoint(0, 0), box.size()),
                                            m_transformBox->text(),
                                            m_transformBox->watermarkAngle(),
                                            m_transformBox->watermarkOpacity(),
                                            m_transformBox->textColor(),
                                            m_transformBox->watermarkStyle());
        break;
    }

    case PdfTransformItemType::Shape: {
        annImg = PdfCanvasTools::renderShapeStamp(m_transformBox->shapeType(),
                                                  m_transformBox->shapeStrokeWidth(),
                                                  m_transformBox->shapeStrokeColor(),
                                                  m_transformBox->shapeFillColor(),
                                                  box.size(),
                                                  m_transformBox->shapeLocalStart(),
                                                  m_transformBox->shapeLocalEnd());
        break;
    }

    case PdfTransformItemType::Text: {
        const QString text = m_transformBox->text();
        if (text.trimmed().isEmpty()) {
            if (m_transformBox->textBgMode() != PdfTextBgMode::Transparent) {
                if (m_pendingErasedNormRect.isValid() && !m_pendingErasedNormRect.isEmpty()) {
                    const int patchW = std::max(4, qRound(m_pendingErasedNormRect.width() * pageW));
                    const int patchH = std::max(4, qRound(m_pendingErasedNormRect.height() * pageH));
                    QImage patchImg(patchW, patchH, QImage::Format_ARGB32_Premultiplied);
                    patchImg.fill(m_pendingErasedBgColor);
                    m_permanentlyErasedBoxIndices.unite(m_pendingErasedBoxIndices);
                    emit addStampAnnotationRequested(patchImg, m_pendingErasedNormRect);
                }
            } else {
                if (m_pendingErasedPtRect.isValid() && !m_pendingErasedPtRect.isEmpty()) {
                    emit eraseOriginalTextRequested(m_activePageIndex, m_pendingErasedPtRect, m_pendingErasedNormRect);
                }
            }
            clearPendingErasedState();
            m_selectedTextNormRect = QRectF();
            return false;
        }

        // Real-time collision guardrail: inform user if borders overlap existing neighboring text, but allow placement
        updateTransformBoxCollision();
        if (m_transformBox->hasCollision()) {
            QToolTip::showText(QCursor::pos(), tr("⚠️ Text applied with overlap"));
        }

        m_permanentlyErasedBoxIndices.unite(m_pendingErasedBoxIndices);

        // 1. If modifying, replacing, or moving existing text:
        // When text background mode is NOT Transparent (e.g. Auto, Feathered, Custom),
        // apply the user-selected background patch to cleanly wipe out the original text area.
        if (m_transformBox->textBgMode() != PdfTextBgMode::Transparent) {
            if (m_pendingErasedNormRect.isValid() && !m_pendingErasedNormRect.isEmpty()) {
                const int origW = std::max(4, qRound(m_pendingErasedNormRect.width() * pageW));
                const int origH = std::max(4, qRound(m_pendingErasedNormRect.height() * pageH));
                QImage origWipeImg;
                const QColor wipeColor = m_transformBox->textBgColor().isValid() ? m_transformBox->textBgColor() : m_pendingErasedBgColor;
                if (m_transformBox->textBgMode() == PdfTextBgMode::Feathered) {
                    origWipeImg = PdfCanvasTools::createFeatheredPatch(QSize(origW, origH), wipeColor);
                } else {
                    origWipeImg = QImage(origW, origH, QImage::Format_ARGB32_Premultiplied);
                    origWipeImg.fill(wipeColor);
                }
                emit addStampAnnotationRequested(origWipeImg, m_pendingErasedNormRect);
            }
        } else {
            // When text background mode IS Transparent, preserve vector background graphics and request vector text removal.
            if (m_pendingErasedPtRect.isValid() && !m_pendingErasedPtRect.isEmpty()) {
                emit eraseOriginalTextRequested(m_activePageIndex, m_pendingErasedPtRect, m_pendingErasedNormRect);
            }
        }

        // 2. Generate background patch for the NEW text box ONLY if user explicitly requested a non-transparent background
        QImage bgImg;
        const bool needBgPatch = (m_transformBox->textBgMode() != PdfTextBgMode::Transparent);
        const QRectF bgNormRect = normRect;

        if (needBgPatch) {
            const QColor patchColor = m_transformBox->textBgColor().isValid() ? m_transformBox->textBgColor() : m_pendingErasedBgColor;
            const int patchW = std::max(4, qRound(bgNormRect.width() * pageW));
            const int patchH = std::max(4, qRound(bgNormRect.height() * pageH));
            if (m_transformBox->textBgMode() == PdfTextBgMode::Feathered) {
                bgImg = PdfCanvasTools::createFeatheredPatch(QSize(patchW, patchH), patchColor);
            } else {
                bgImg = QImage(patchW, patchH, QImage::Format_ARGB32_Premultiplied);
                bgImg.fill(patchColor);
            }
        }

        // Give FreeText annotations a generous width and height buffer
        // so Poppler's internal PDF font metrics and clipping rect never prematurely wrap or truncate words at line ends or descenders.
        QRectF textNormRect = normRect;
        if (pageW > 0 && pageH > 0) {
            const QFont annotFont = m_transformBox->textFont();
            const QFontMetricsF fmPt(annotFont);
            double fontPt = annotFont.pointSizeF() > 0.0 ? annotFont.pointSizeF() : annotFont.pointSize();
            if (fontPt <= 0.0) fontPt = 12.0;

            const double pageWPt = (m_scaleX > 0.001) ? (pageW / m_scaleX) : (pageW * 72.0 / 96.0);
            const double pageHPt = (m_scaleY > 0.001) ? (pageH / m_scaleY) : (pageH * 72.0 / 96.0);
            const double boxWPt = (m_scaleX > 0.001) ? (box.width() / m_scaleX) : box.width();
            const double boxHPt = (m_scaleY > 0.001) ? (box.height() / m_scaleY) : box.height();

            const QStringList textLines = text.split(QLatin1Char('\n'));
            double maxTextWPt = 0.0;
            for (const QString &line : textLines) {
                maxTextWPt = std::max(maxTextWPt, fmPt.horizontalAdvance(line));
            }
            const double neededHPt = std::max(boxHPt, static_cast<double>(textLines.size()) * fmPt.lineSpacing());

            const double bufferWPt = std::max(24.0, fontPt * 1.5);
            const double bufferHPt = std::max(12.0, fontPt * 0.8);

            const double finalWPt = std::max(boxWPt, maxTextWPt) + bufferWPt;
            const double finalHPt = std::max(boxHPt, neededHPt) + bufferHPt;

            textNormRect.setWidth(finalWPt / pageWPt);
            textNormRect.setHeight(finalHPt / pageHPt);

            if (textNormRect.right() > 1.0) {
                textNormRect.setWidth(std::max(normRect.width(), 1.0 - textNormRect.x()));
            }
            if (textNormRect.bottom() > 1.0) {
                textNormRect.setHeight(std::max(normRect.height(), 1.0 - textNormRect.y()));
            }
        }

        clearPendingErasedState();
        m_selectedTextNormRect = QRectF();

        emit addTextAnnotationRequested(text,
                                        m_transformBox->textFont(),
                                        m_transformBox->textColor(),
                                        textNormRect,
                                        needBgPatch,
                                        bgImg,
                                        bgNormRect);
        return true;
    }

    default:
        break;
    }

    if (!annImg.isNull()) {
        emit addStampAnnotationRequested(annImg, normRect);
    }
    return true;
}

void PdfPageWidget::onTransformBoxApplied()
{
    QRect box = m_transformBox->boxRect();
    if (box.width() <= 2 || box.height() <= 2) {
        clearPendingErasedState();
        m_transformBox->dismiss();
        setToolMode(PdfToolMode::SelectText);
        return;
    }

    int pageW = width();
    int pageH = height();
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        pageW = m_pageLayouts[m_activePageIndex].rect.width();
        pageH = m_pageLayouts[m_activePageIndex].rect.height();
    }

    const PdfTransformItemType itemType = m_transformBox->itemType();
    const bool wasText = (itemType == PdfTransformItemType::Text);
    const bool wasImage = (itemType == PdfTransformItemType::Image ||
                           itemType == PdfTransformItemType::Signature);

    commitTransformBoxItem(box, pageW, pageH);

    if (wasText) {
        m_transformBox->dismiss();
        setToolMode(PdfToolMode::SelectText);
        emit inPlaceTextEditFinished();
        update();
        return;
    }

    clearPendingErasedState();
    m_transformBox->dismiss();
    if (wasImage) {
        emit imageEditFinished();
    }
    if (!m_continuousMode) {
        setToolMode(PdfToolMode::SelectText);
    }
    update();
}

void PdfPageWidget::onTransformBoxApplyAndContinue()
{
    QRect box = m_transformBox->boxRect();
    if (box.width() <= 2 || box.height() <= 2) {
        return;
    }

    // Save parameters before committing so we can replicate the transform box
    const PdfTransformItemType itemType = m_transformBox->itemType();
    const QImage itemImg = m_transformBox->image();
    const QString itemText = m_transformBox->text();
    const QFont itemFont = m_transformBox->textFont();
    const QColor itemColor = m_transformBox->textColor();
    const bool itemWhiteout = m_transformBox->isWhiteout();
    const qreal itemAngle = m_transformBox->watermarkAngle();
    const qreal itemOpacity = m_transformBox->watermarkOpacity();
    const int itemShapeType = m_transformBox->shapeType();
    const int itemShapeWidth = m_transformBox->shapeStrokeWidth();
    const QColor itemShapeStroke = m_transformBox->shapeStrokeColor();
    const QColor itemShapeFill = m_transformBox->shapeFillColor();
    const QPoint itemShapeStart = m_transformBox->shapeLocalStart();
    const QPoint itemShapeEnd = m_transformBox->shapeLocalEnd();
    const int itemWatermarkStyle = m_transformBox->watermarkStyle();

    // 1. Commit current item to PDF document through unified item commit path
    int pageW = width();
    int pageH = height();
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        pageW = m_pageLayouts[m_activePageIndex].rect.width();
        pageH = m_pageLayouts[m_activePageIndex].rect.height();
    }

    if (!commitTransformBoxItem(box, pageW, pageH)) {
        m_transformBox->dismiss();
        setToolMode(PdfToolMode::SelectText);
        if (itemType == PdfTransformItemType::Text) {
            emit inPlaceTextEditFinished();
        }
        update();
        return;
    }

    // 2. Prepare next placement with a slight offset (+30, +30) so the user sees the new item ready
    QPoint nextPos = box.center() + QPoint(30, 30);
    // Keep inside page boundaries
    if (nextPos.x() > pageW - 40) nextPos.setX(box.width() / 2 + 20);
    if (nextPos.y() > pageH - 40) nextPos.setY(box.height() / 2 + 20);

    switch (itemType) {
    case PdfTransformItemType::Signature:
        startSignature(itemImg, nextPos);
        break;
    case PdfTransformItemType::Image:
        startInsertImage(itemImg, nextPos);
        break;
    case PdfTransformItemType::Watermark:
        startWatermark(itemText, itemAngle, itemOpacity, itemColor, nextPos, itemWatermarkStyle);
        break;
    case PdfTransformItemType::Redaction: {
        QRect nextRect(box.topLeft() + QPoint(30, 30), box.size());
        m_transformBox->showRedaction(nextRect);
        break;
    }
    case PdfTransformItemType::Shape: {
        QRect nextRect(box.topLeft() + QPoint(30, 30), box.size());
        m_transformBox->showShape(itemShapeType, itemShapeWidth, itemShapeStroke, itemShapeFill, nextRect, itemShapeStart, itemShapeEnd);
        break;
    }
    case PdfTransformItemType::Text:
        startTypewriter(itemText, itemFont, itemColor, itemWhiteout, nextPos);
        break;
    default:
        m_transformBox->dismiss();
        setToolMode(PdfToolMode::SelectText);
        break;
    }

    update();
}

void PdfPageWidget::onTransformBoxCancelled()
{
    clearPendingErasedState();
    m_selectedTextNormRect = QRectF();
    const bool wasImage = (m_transformBox &&
                           (m_transformBox->itemType() == PdfTransformItemType::Image ||
                            m_transformBox->itemType() == PdfTransformItemType::Signature));
    m_transformBox->dismiss();
    // Always exit back to normal selection mode and dismiss any active contextual bar
    // (Shape, Stamp, Highlight, Drawing, Text, Image) so the user is never stuck.
    setToolMode(PdfToolMode::SelectText);
    emit inPlaceTextEditFinished();
    if (wasImage) {
        emit imageEditFinished();
    }
    emit continuousModeExited();
    update();
}

void PdfPageWidget::onTransformBoxEditRequested()
{
    if (!m_transformBox) return;

    QPoint currentCenter = m_transformBox->boxRect().center();

    switch (m_transformBox->itemType()) {
    case PdfTransformItemType::Text: {
        m_transformBox->setPlacementMode(false);
        if (m_transformBox->inlineTextEdit()) {
            m_transformBox->inlineTextEdit()->show();
            m_transformBox->inlineTextEdit()->setFocus();
            m_transformBox->inlineTextEdit()->selectAll();
        }
        updateTransformBoxCollision();
        emit inPlaceTextEditStarted(m_transformBox->text(), m_transformBox->textFont(),
                                    m_transformBox->textColor(), m_transformBox->textBgMode(),
                                    m_pendingErasedBgColor);
        break;
    }

    case PdfTransformItemType::AreaSelection: {
        QRect r = m_transformBox->boxRect();
        if (r.width() < 4 || r.height() < 4) {
            r = m_selectedAreaRect;
        }
        clearAreaSelection();
        if (r.width() < 4 || r.height() < 4 || m_scaleX <= 0.0 || m_scaleY <= 0.0) {
            break;
        }

        QRectF areaPtRect(r.x() / m_scaleX, r.y() / m_scaleY, r.width() / m_scaleX, r.height() / m_scaleY);
        clearPendingErasedState();

        // Collect all text boxes whose center or majority area lies inside the selected area rectangle
        m_selectedIndices.clear();
        for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
            if (!m_textBoxes[i]) continue;
            QRectF b = m_textBoxes[i]->boundingBox();
            if (areaPtRect.contains(b.center()) ||
                (areaPtRect.intersects(b) && areaPtRect.intersected(b).width() >= b.width() * 0.35)) {
                m_selectedIndices.push_back(i);
                m_pendingErasedBoxIndices.insert(i);
            }
        }

        if (!m_selectedIndices.empty()) {
            captureSelectedTextFormat(true);
        }
        QString extractedText = selectedText();
        if (extractedText.isEmpty() && m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
            std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
            if (p) {
                extractedText = p->text(areaPtRect).trimmed();
            }
        }

        double pageWPt = width() / m_scaleX;
        double pageHPt = height() / m_scaleY;
        if (m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
            std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
            if (p) {
                pageWPt = p->pageSize().width();
                pageHPt = p->pageSize().height();
            }
        }

        m_selectedTextPtRect = areaPtRect;
        m_selectedTextPageIndex = m_activePageIndex;
        m_pendingErasedPtRect = areaPtRect;
        if (pageWPt > 0.0 && pageHPt > 0.0) {
            m_pendingErasedNormRect = QRectF(std::max(0.0, areaPtRect.x() / pageWPt),
                                             std::max(0.0, areaPtRect.y() / pageHPt),
                                             std::min(1.0, areaPtRect.width() / pageWPt),
                                             std::min(1.0, areaPtRect.height() / pageHPt));
            m_selectedTextNormRect = m_pendingErasedNormRect;
        }

        QColor sampledBg = sampleBackgroundColorForRect(m_activePageIndex, areaPtRect);
        m_pendingErasedBgColor = sampledBg;
        updatePendingErasedPreviewPatch();

        QFont font = (!m_selectedIndices.empty() && m_lastCopiedTextFormat.valid) ? m_lastCopiedTextFormat.font : m_typewriterFont;
        QColor color = (!m_selectedIndices.empty() && m_lastCopiedTextFormat.valid) ? m_lastCopiedTextFormat.color : m_typewriterColor;

        m_selectedIndices.clear();
        emit selectionChanged(false);
        update();

        QPoint targetTopLeft(r.left(), r.top());
        int suggestedW = r.width() + 8;
        setToolMode(PdfToolMode::Typewriter);
        PdfTextBgMode bgMode = PdfTextBgMode::Transparent;
        m_transformBox->setScaleFactor(m_scaleX);
        m_transformBox->setGeometry(pageRect(m_activePageIndex));
        m_transformBox->showText(extractedText, font, color, bgMode, sampledBg,
                                 QRect(targetTopLeft.x(), targetTopLeft.y(), suggestedW, r.height()),
                                 targetTopLeft);
        m_transformBox->setTextModified(true);
        if (m_transformBox->inlineTextEdit()) {
            m_transformBox->inlineTextEdit()->setFocus();
            m_transformBox->inlineTextEdit()->selectAll();
        }
        updateTransformBoxCollision();
        emit inPlaceTextEditStarted(extractedText, font, color, bgMode, sampledBg);
        break;
    }

    case PdfTransformItemType::Watermark: {
        PdfWatermarkDialog dlg(window());
        dlg.setWatermarkText(m_transformBox->text());
        dlg.setAngle(m_transformBox->watermarkAngle());
        dlg.setOpacity(m_transformBox->watermarkOpacity());
        dlg.setColor(m_transformBox->textColor());
        dlg.setStyle(m_transformBox->watermarkStyle());

        // Connect real-time update so user sees effects live on canvas!
        connect(&dlg, &PdfWatermarkDialog::watermarkChanged, m_transformBox,
                [box = m_transformBox](const QString &t, qreal a, qreal o, const QColor &c, int s) {
                    if (box) {
                        box->updateWatermark(t, a, o, c, s);
                    }
                });

        QString origText = m_transformBox->text();
        qreal origAngle = m_transformBox->watermarkAngle();
        qreal origOpacity = m_transformBox->watermarkOpacity();
        QColor origColor = m_transformBox->textColor();
        int origStyle = m_transformBox->watermarkStyle();

        if (dlg.exec() != QDialog::Accepted) {
            // Revert live preview if user cancels
            m_transformBox->updateWatermark(origText, origAngle, origOpacity, origColor, origStyle);
        }
        break;
    }

    case PdfTransformItemType::Signature: {
        PdfSignatureDialog dlg(window());
        if (dlg.exec() == QDialog::Accepted) {
            QImage sigImg = dlg.signatureImage();
            if (!sigImg.isNull()) {
                m_transformBox->showImage(sigImg, currentCenter);
            }
        }
        break;
    }

    case PdfTransformItemType::Image: {
        QString startDir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
        if (startDir.isEmpty() || !QDir(startDir).exists()) {
            const QString candidate = QDir::homePath() + "/Immagini";
            startDir = QDir(candidate).exists() ? candidate : QDir::homePath();
        }

        QString filePath = QFileDialog::getOpenFileName(
            window(),
            tr("Select Image to Insert"),
            startDir,
            tr("Images (*.png *.jpg *.jpeg *.webp *.bmp *.svg *.tiff);;All Files (*)")
        );
        if (!filePath.isEmpty()) {
            QImage img(filePath);
            if (!img.isNull()) {
                m_transformBox->showImage(img, currentCenter, QSize(200, 200), PdfTransformItemType::Image);
            }
        }
        break;
    }

    default:
        break;
    }
}

void PdfPageWidget::commitShapeDrawing(const QRect &rect, const QPoint &startPt, const QPoint &endPt, int overrideShapeType)
{
    int pageW = width();
    int pageH = height();
    if (m_activePageIndex >= 0 && m_activePageIndex < m_pageLayouts.size()) {
        pageW = m_pageLayouts[m_activePageIndex].rect.width();
        pageH = m_pageLayouts[m_activePageIndex].rect.height();
    }
    if (pageW <= 0 || pageH <= 0) return;

    int typeToUse = (overrideShapeType >= 0) ? overrideShapeType : m_shapeType;
    QRect targetRect = rect;
    QPoint localStart(-1, -1);
    QPoint localEnd(-1, -1);

    if (typeToUse == 2 || typeToUse == 3 || typeToUse == 8) {
        if (startPt == QPoint(-1, -1) || endPt == QPoint(-1, -1)) {
            if (rect.width() <= 2 || rect.height() <= 2) return;
        } else {
            // Line, Arrow, or Double Arrow: preserve exact direction, vector, and inclination
            int minX = std::min(startPt.x(), endPt.x());
            int maxX = std::max(startPt.x(), endPt.x());
            int minY = std::min(startPt.y(), endPt.y());
            int maxY = std::max(startPt.y(), endPt.y());

            int padding = static_cast<int>(std::ceil(std::max(12.0, static_cast<double>(m_shapeStrokeWidth) * 3.0)));
            int padLeft = std::clamp(padding, 0, minX);
            int padTop = std::clamp(padding, 0, minY);
            int padRight = std::clamp(padding, 0, std::max(0, pageW - 1 - maxX));
            int padBottom = std::clamp(padding, 0, std::max(0, pageH - 1 - maxY));

            targetRect = QRect(minX - padLeft, minY - padTop,
                               (maxX - minX) + padLeft + padRight,
                               (maxY - minY) + padTop + padBottom);

            if (targetRect.width() < 2 || targetRect.height() < 2) return;

            localStart = startPt - targetRect.topLeft();
            localEnd = endPt - targetRect.topLeft();
        }
    } else {
        targetRect = rect.intersected(QRect(0, 0, pageW, pageH));
        if (targetRect.width() <= 2 || targetRect.height() <= 2) return;
    }

    QImage shapeImg = PdfCanvasTools::renderShapeStamp(typeToUse, m_shapeStrokeWidth,
                                                       m_shapeStrokeColor, m_shapeFillColor,
                                                       targetRect.size(), localStart, localEnd);
    if (shapeImg.isNull()) return;

    double nx = std::clamp(static_cast<double>(targetRect.x()) / pageW, 0.0, 1.0);
    double ny = std::clamp(static_cast<double>(targetRect.y()) / pageH, 0.0, 1.0);
    double nw = std::clamp(static_cast<double>(targetRect.width()) / pageW, 0.0, 1.0 - nx);
    double nh = std::clamp(static_cast<double>(targetRect.height()) / pageH, 0.0, 1.0 - ny);
    QRectF normRect(nx, ny, nw, nh);

    emit addStampAnnotationRequested(shapeImg, normRect);
    update();
}

QRect PdfPageWidget::normalizeRect(const QPoint &p1, const QPoint &p2) const
{
    return PdfCanvasTools::normalizeRect(p1, p2);
}

