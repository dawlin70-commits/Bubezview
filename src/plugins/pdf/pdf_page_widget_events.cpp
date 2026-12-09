/**
 * @file pdf_page_widget_events.cpp
 * @brief Mouse, wheel, keyboard, and context-menu event handling for PdfPageWidget.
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


void PdfPageWidget::mousePressEvent(QMouseEvent *event)
{
    setFocus();

    // Commit any open AcroForm inline editor when clicking outside it
    if (m_acroForm && m_acroForm->hasOpenEditor() && !m_acroForm->editorGeometry().contains(event->pos())) {
        m_acroForm->closeEditor(true);
    }

    // Zoom Tool click handling
    if (m_toolMode == PdfToolMode::Zoom) {
        if (event->button() == Qt::LeftButton) {
            emit zoomWheelRequested(event->pos(), 1.25);
            event->accept();
            return;
        } else if (event->button() == Qt::RightButton) {
            emit zoomWheelRequested(event->pos(), 1.0 / 1.25);
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::LeftButton) {
        // Detect clicked page in multi-page mode
        int clickedPage = pageIndexAtPos(event->pos());
        if (clickedPage >= 0 && clickedPage != m_activePageIndex) {
            setActivePage(clickedPage);
        }

        QRect activePR = pageRect(m_activePageIndex);
        QPoint localPos = event->pos() - activePR.topLeft();

        // Area Selection: clear selection if clicked outside active area
        if (m_hasAreaSelection) {
            if (!m_selectedAreaRect.contains(localPos)) {
                clearAreaSelection();
            }
        }

        // 0. Typewriter / Inline Text Insertion
        if (m_toolMode == PdfToolMode::Typewriter) {
            clearAreaSelection();
            if (m_transformBox) {
                if (m_transformBox->isVisible()) {
                    if (m_transformBox->boxRect().contains(localPos)) {
                        event->accept();
                        return;
                    }
                    if (!m_transformBox->text().trimmed().isEmpty()) {
                        onTransformBoxApplied();
                        // If collision guardrail blocked the commit, keep placement box active
                        if (m_transformBox->isVisible()) {
                            event->accept();
                            return;
                        }
                        if (!m_continuousMode) {
                            setToolMode(PdfToolMode::SelectText);
                            event->accept();
                            return;
                        }
                    }
                }
                m_transformBox->setGeometry(activePR);
                m_transformBox->showText(QString(), m_typewriterFont, m_typewriterColor, m_typewriterWhiteout, localPos);
                updateTransformBoxCollision();
            }
            event->accept();
            return;
        }

        // 0a-1. Modular Transform Box click-to-place: if clicking on a page outside the transform box
        if (m_transformBox && m_transformBox->isVisible()) {
            if (clickedPage >= 0 && clickedPage != m_activePageIndex) {
                setActivePage(clickedPage);
                activePR = pageRect(m_activePageIndex);
                localPos = event->pos() - activePR.topLeft();
                m_transformBox->setGeometry(activePR);
            }
            if (!m_transformBox->boxRect().adjusted(-16, -16, 16, 16).contains(localPos)) {
                if (m_toolMode == PdfToolMode::Shape || m_transformBox->itemType() == PdfTransformItemType::Shape) {
                    m_transformBox->dismiss();
                    m_toolMode = PdfToolMode::Shape;
                    // Fall through to block 0b to immediately begin dragging the new shape
                } else if (m_toolMode == PdfToolMode::Highlight && m_transformBox->itemType() == PdfTransformItemType::Highlight) {
                    // Auto-commit the previous live highlight and immediately start dragging the next one
                    onTransformBoxApplied();
                    m_toolMode = PdfToolMode::Highlight;
                } else {
                    QRect bRect = m_transformBox->boxRect();
                    bRect.moveCenter(localPos);
                    int pw = activePR.width();
                    int ph = activePR.height();
                    if (pw > bRect.width()) {
                        if (bRect.left() < 4) bRect.moveLeft(4);
                        if (bRect.right() > pw - 4) bRect.moveRight(pw - 4);
                    }
                    if (ph > bRect.height()) {
                        if (bRect.top() < 4) bRect.moveTop(4);
                        if (bRect.bottom() > ph - 4) bRect.moveBottom(ph - 4);
                    }
                    m_transformBox->setBoxRect(bRect);
                    update();
                    event->accept();
                    return;
                }
            } else {
                QWidget::mousePressEvent(event);
                return;
            }
        }

        // 0b. Tool Drag Modes for Shapes & Gestures (Smart Shape, Vector Shapes, Arrows, Lines)
        if (m_toolMode == PdfToolMode::Shape) {
            clearAreaSelection();
            m_isDraggingTool = true;
            m_dragStart = localPos;
            m_dragCurrent = localPos;
            m_smartShapePoints.clear();
            if (m_shapeType == 9 || m_shapeType == 10) {
                m_smartShapePoints.append(localPos);
            }
            update();
            event->accept();
            return;
        }

        if (m_toolMode == PdfToolMode::Watermark) {
            clearAreaSelection();
            startWatermark(m_watermarkText, m_watermarkAngle, m_watermarkOpacity,
                           m_watermarkColor, localPos, m_watermarkStyle, m_watermarkSize);
            event->accept();
            return;
        }

        // 1. Tool Drag Modes (SelectArea, Snapshot, Redaction, Highlight)
        if (m_toolMode == PdfToolMode::SelectArea ||
            m_toolMode == PdfToolMode::Snapshot ||
            m_toolMode == PdfToolMode::Redaction ||
            m_toolMode == PdfToolMode::Highlight) {
            clearAreaSelection();
            m_isDraggingTool = true;
            m_dragStart = localPos;
            m_dragCurrent = localPos;
            update();
            event->accept();
            return;
        }

        // 2. AcroForms Interactive Field Interaction
        if (m_isEditMode && m_toolMode == PdfToolMode::SelectText && m_acroForm) {
            m_acroForm->ensurePageLoaded(m_doc, m_activePageIndex);
            if (m_acroForm->handleMousePress(m_activePageIndex, localPos, activePR, m_rotationDegrees, m_scaleY)) {
                event->accept();
                return;
            }
        }

        // Hand / Pan Tool
        if (m_toolMode == PdfToolMode::Hand) {
            m_isPanning = true;
            m_panStartPos = event->globalPosition().toPoint();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }

        // 3. Standard Text Selection
        if (m_toolMode == PdfToolMode::SelectText) {
            m_isSelecting = true;
            m_selectionStart = localPos;
            m_selectionEnd = localPos;
            m_selectedIndices.clear();
            update();
            emit selectionChanged(false);
            event->accept();
            return;
        }

    } else if (event->button() == Qt::MiddleButton || (m_spacePressed && event->button() == Qt::LeftButton)) {
        m_isPanning = true;
        m_panStartPos = event->globalPosition().toPoint();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }

    QWidget::mousePressEvent(event);
}

void PdfPageWidget::mouseMoveEvent(QMouseEvent *event)
{
    QRect activePR = pageRect(m_activePageIndex);
    QPoint localPos = event->pos() - activePR.topLeft();

    if (m_isDraggingTool) {
        m_dragCurrent = localPos;
        if (m_toolMode == PdfToolMode::Shape && (m_shapeType == 9 || m_shapeType == 10)) {
            if (m_smartShapePoints.isEmpty() || m_smartShapePoints.last() != localPos) {
                m_smartShapePoints.append(localPos);
            }
        }

        // Autoscroll viewport when dragging near top/bottom edges of the scroll area
        QScrollArea *sa = nullptr;
        QWidget *p = parentWidget();
        while (p) {
            if ((sa = qobject_cast<QScrollArea *>(p))) break;
            p = p->parentWidget();
        }
        if (sa && sa->verticalScrollBar()) {
            QPoint vpPt = sa->viewport()->mapFromGlobal(event->globalPosition().toPoint());
            int margin = 30;
            if (vpPt.y() < margin) {
                int scrollStep = qBound(5, (margin - vpPt.y()) / 2, 25);
                sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->value() - scrollStep);
            } else if (vpPt.y() > sa->viewport()->height() - margin) {
                int scrollStep = qBound(5, (vpPt.y() - (sa->viewport()->height() - margin)) / 2, 25);
                sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->value() + scrollStep);
            }
        }

        update();
        event->accept();
        return;
    }

    if (m_isSelecting) {
        m_selectionEnd = localPos;
        updateSelection(m_selectionStart, m_selectionEnd);
        event->accept();
        return;
    }

    if (m_isPanning) {
        QPoint currentPos = event->globalPosition().toPoint();
        QPoint delta = currentPos - m_panStartPos;
        m_panStartPos = currentPos;

        QScrollArea *sa = nullptr;
        QWidget *p = parentWidget();
        while (p) {
            if ((sa = qobject_cast<QScrollArea *>(p))) break;
            p = p->parentWidget();
        }
        if (sa) {
            if (sa->horizontalScrollBar()) {
                sa->horizontalScrollBar()->setValue(sa->horizontalScrollBar()->value() - delta.x());
            }
            if (sa->verticalScrollBar()) {
                sa->verticalScrollBar()->setValue(sa->verticalScrollBar()->value() - delta.y());
            }
        }
        event->accept();
        return;
    }

    if (m_toolMode == PdfToolMode::SelectText) {
        if (m_isEditMode && m_acroForm) {
            m_acroForm->ensurePageLoaded(m_doc, m_activePageIndex);
            Qt::CursorShape formCursor = Qt::ArrowCursor;
            if (m_acroForm->cursorForPos(m_activePageIndex, localPos, activePR.size(), m_rotationDegrees, formCursor)) {
                setCursor(formCursor);
                QWidget::mouseMoveEvent(event);
                return;
            }
        }
        setCursor(Qt::IBeamCursor);
    } else if (m_toolMode == PdfToolMode::SelectArea || m_toolMode == PdfToolMode::Snapshot ||
               m_toolMode == PdfToolMode::Redaction || m_toolMode == PdfToolMode::Highlight ||
               m_toolMode == PdfToolMode::Shape) {
        setCursor(Qt::CrossCursor);
    }

    QWidget::mouseMoveEvent(event);
}

void PdfPageWidget::mouseReleaseEvent(QMouseEvent *event)
{
    QRect activePR = pageRect(m_activePageIndex);
    QPoint localPos = event->pos() - activePR.topLeft();

    if (event->button() == Qt::LeftButton && m_isDraggingTool) {
        m_isDraggingTool = false;
        QRect r = normalizeRect(m_dragStart, m_dragCurrent);

        if (m_toolMode == PdfToolMode::SelectArea) {
            if (r.width() >= 8 && r.height() >= 8) {
                if (m_transformBox) {
                    m_transformBox->setGeometry(activePR);
                    m_transformBox->showAreaSelection(r);
                }
                m_hasAreaSelection = true;
                m_selectedAreaRect = r;
                emit selectionChanged(true);
            } else {
                clearAreaSelection();
            }
            setToolMode(PdfToolMode::SelectText);

        } else if (m_toolMode == PdfToolMode::Snapshot) {
            if (r.width() >= 6 && r.height() >= 6) {
                // Convert pixel coordinates to 72 DPI point coordinates
                QRectF pointRect(r.x() / m_scaleX, r.y() / m_scaleY,
                                r.width() / m_scaleX, r.height() / m_scaleY);
                emit snapshotAreaSelected(pointRect);
            }
            setToolMode(PdfToolMode::SelectText);

        } else if (m_toolMode == PdfToolMode::Redaction) {
            if (r.width() >= 4 && r.height() >= 4) {
                int pageW = activePR.width();
                int pageH = activePR.height();
                if (pageW > 0 && pageH > 0) {
                    QRectF normRect(static_cast<double>(r.x()) / pageW,
                                   static_cast<double>(r.y()) / pageH,
                                   static_cast<double>(r.width()) / pageW,
                                   static_cast<double>(r.height()) / pageH);

                    QImage redactImg(r.size(), QImage::Format_ARGB32_Premultiplied);
                    redactImg.fill(m_redactionColor);

                    if (m_redactionPermanent) {
                        for (auto it = m_textBoxes.begin(); it != m_textBoxes.end();) {
                            QRectF b = (*it)->boundingBox();
                            QRect boxPix(qRound(b.x() * m_scaleX),
                                         qRound(b.y() * m_scaleY),
                                         qRound(b.width() * m_scaleX),
                                         qRound(b.height() * m_scaleY));
                            if (r.intersects(boxPix)) {
                                it = m_textBoxes.erase(it);
                            } else {
                                ++it;
                            }
                        }
                        QRectF ptRect(r.x() / m_scaleX, r.y() / m_scaleY,
                                      r.width() / m_scaleX, r.height() / m_scaleY);
                        emit eraseOriginalTextRequested(m_activePageIndex, ptRect, normRect);
                    }

                    emit addStampAnnotationRequested(redactImg, normRect);
                    update();
                }
            }
            if (!m_continuousMode) {
                setToolMode(PdfToolMode::SelectText);
            }

        } else if (m_toolMode == PdfToolMode::Highlight) {
            if (r.width() >= 4 && r.height() >= 4) {
                if (m_transformBox) {
                    m_transformBox->setGeometry(activePR);
                    m_transformBox->showHighlight(r, m_highlighterColor, m_highlighterOpacity);
                } else {
                    commitHighlightDrawing(r);
                }
            }

        } else if (m_toolMode == PdfToolMode::Shape) {
            // Freehand Pen (shapeType == 10): commit smooth anti-aliased stroke directly as PDF stamp annotation
            if (m_shapeType == 10) {
                const int pageW = activePR.width();
                const int pageH = activePR.height();
                if (!m_smartShapePoints.isEmpty() && pageW > 0 && pageH > 0) {
                    int minX = m_smartShapePoints.first().x();
                    int maxX = minX;
                    int minY = m_smartShapePoints.first().y();
                    int maxY = minY;
                    for (const QPoint &pt : std::as_const(m_smartShapePoints)) {
                        if (pt.x() < minX) minX = pt.x();
                        if (pt.x() > maxX) maxX = pt.x();
                        if (pt.y() < minY) minY = pt.y();
                        if (pt.y() > maxY) maxY = pt.y();
                    }

                    const int pad = std::max(4, m_shapeStrokeWidth + 2);
                    const QRect strokeBox = QRect(minX - pad, minY - pad,
                                                  (maxX - minX) + pad * 2,
                                                  (maxY - minY) + pad * 2)
                                                .intersected(QRect(0, 0, pageW, pageH));

                    if (strokeBox.width() >= 2 && strokeBox.height() >= 2) {
                        // Supersample 3x (capped at 4096px) for crisp vector-like strokes on zoom/print
                        const double maxDim = static_cast<double>(std::max(strokeBox.width(), strokeBox.height()));
                        const double superScale = std::min(3.0, 4096.0 / std::max(1.0, maxDim));
                        const int imgW = std::max(2, qRound(strokeBox.width() * superScale));
                        const int imgH = std::max(2, qRound(strokeBox.height() * superScale));

                        QImage strokeImg(imgW, imgH, QImage::Format_ARGB32_Premultiplied);
                        strokeImg.fill(Qt::transparent);

                        QPainter p(&strokeImg);
                        p.setRenderHint(QPainter::Antialiasing, true);
                        p.scale(superScale, superScale);
                        p.translate(-strokeBox.topLeft());
                        p.setPen(QPen(m_shapeStrokeColor, m_shapeStrokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        p.setBrush(Qt::NoBrush);

                        if (m_smartShapePoints.size() == 1) {
                            p.drawPoint(m_smartShapePoints.first());
                        } else {
                            QPainterPath strokePath;
                            strokePath.moveTo(m_smartShapePoints.first());
                            for (int k = 1; k < m_smartShapePoints.size() - 1; ++k) {
                                const QPointF mid(
                                    (m_smartShapePoints[k].x() + m_smartShapePoints[k + 1].x()) * 0.5,
                                    (m_smartShapePoints[k].y() + m_smartShapePoints[k + 1].y()) * 0.5);
                                strokePath.quadTo(m_smartShapePoints[k], mid);
                            }
                            strokePath.lineTo(m_smartShapePoints.last());
                            p.drawPath(strokePath);
                        }
                        p.end();

                        const QRectF normRect(
                            static_cast<double>(strokeBox.x()) / pageW,
                            static_cast<double>(strokeBox.y()) / pageH,
                            static_cast<double>(strokeBox.width()) / pageW,
                            static_cast<double>(strokeBox.height()) / pageH);
                        emit addStampAnnotationRequested(strokeImg, normRect);
                    }
                }
                m_smartShapePoints.clear();
                update();
                event->accept();
                return;
            }

            int finalShapeType = m_shapeType;
            QRect shapeRect = r;
            QPoint startPt = m_dragStart;
            QPoint endPt = m_dragCurrent;

            if (m_shapeType == 9) { // Smart Shape gesture recognition
                RecognizedShapeResult rec = PdfCanvasTools::recognizeSmartShape(m_smartShapePoints);
                finalShapeType = rec.shapeType;
                shapeRect = rec.boundingBox;
                startPt = rec.startPt;
                endPt = rec.endPt;
                m_smartShapePoints.clear();
                if (!rec.name.isEmpty()) {
                    QToolTip::showText(mapToGlobal(localPos), tr("✨ Recognized shape: %1").arg(rec.name));
                }
            }

            if ((event->modifiers() & Qt::ShiftModifier) &&
                (finalShapeType == 2 || finalShapeType == 3 || finalShapeType == 8)) {
                int dx = endPt.x() - startPt.x();
                int dy = endPt.y() - startPt.y();
                double dist = std::hypot(dx, dy);
                if (dist > 1.0) {
                    double angle = std::atan2(dy, dx);
                    double snappedAngle = std::round(angle / (M_PI / 4.0)) * (M_PI / 4.0);
                    endPt = startPt + QPoint(qRound(dist * std::cos(snappedAngle)),
                                             qRound(dist * std::sin(snappedAngle)));
                }
            }

            if (finalShapeType == 2 || finalShapeType == 3 || finalShapeType == 8) { // Arrow, Line, Double Arrow
                int dragDist = (endPt - startPt).manhattanLength();
                if (dragDist < 10) {
                    // Clic singolo senza trascinamento: linea/freccia orizzontale da 160px
                    startPt = m_dragStart;
                    endPt = m_dragStart + QPoint(160, 0);
                }

                int padding = std::max(16, m_shapeStrokeWidth * 4);
                int minX = std::min(startPt.x(), endPt.x()) - padding;
                int maxX = std::max(startPt.x(), endPt.x()) + padding;
                int minY = std::min(startPt.y(), endPt.y()) - padding;
                int maxY = std::max(startPt.y(), endPt.y()) + padding;
                QRect box(minX, minY, std::max(30, maxX - minX), std::max(30, maxY - minY));

                QPoint localStart = startPt - box.topLeft();
                QPoint localEnd = endPt - box.topLeft();

                if (m_transformBox) {
                    m_transformBox->setGeometry(activePR);
                    m_transformBox->showShape(finalShapeType, m_shapeStrokeWidth, m_shapeStrokeColor, m_shapeFillColor, box, localStart, localEnd);
                }
            } else {
                if (shapeRect.width() < 12 && shapeRect.height() < 12) {
                    shapeRect = QRect(m_dragStart.x() - 80, m_dragStart.y() - 50, 160, 100);
                }
                if (m_transformBox) {
                    m_transformBox->setGeometry(activePR);
                    m_transformBox->showShape(finalShapeType, m_shapeStrokeWidth, m_shapeStrokeColor, m_shapeFillColor, shapeRect);
                }
            }
        }

        update();
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton && m_isSelecting) {
        m_isSelecting = false;
        m_selectionEnd = localPos;
        updateSelection(m_selectionStart, m_selectionEnd);
        if (hasSelection()) {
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
            if (!unionPtRect.isNull() && unionPtRect.width() > 0 && unionPtRect.height() > 0) {
                m_selectedTextPtRect = unionPtRect;
                m_selectedTextPageIndex = m_activePageIndex;

                double pageWPt = width() / m_scaleX;
                double pageHPt = height() / m_scaleY;
                if (m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
                    std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
                    if (p) {
                        pageWPt = p->pageSize().width();
                        pageHPt = p->pageSize().height();
                    }
                }
                if (pageWPt > 0 && pageHPt > 0) {
                    m_selectedTextNormRect = QRectF(m_selectedTextPtRect.x() / pageWPt,
                                                    m_selectedTextPtRect.y() / pageHPt,
                                                    m_selectedTextPtRect.width() / pageWPt,
                                                    m_selectedTextPtRect.height() / pageHPt);
                }
            }
            captureSelectedTextFormat();
        }
        event->accept();
        return;
    }

    if ((event->button() == Qt::MiddleButton || event->button() == Qt::LeftButton) && m_isPanning) {
        m_isPanning = false;
        setCursor((m_toolMode == PdfToolMode::Hand || m_spacePressed) ? Qt::OpenHandCursor : (m_toolMode == PdfToolMode::SelectText ? Qt::IBeamCursor : Qt::ArrowCursor));
        event->accept();
        return;
    }

    QWidget::mouseReleaseEvent(event);
}

void PdfPageWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_toolMode == PdfToolMode::SelectText) {
        int clickedPage = pageIndexAtPos(event->pos());
        if (clickedPage >= 0 && clickedPage != m_activePageIndex) {
            setActivePage(clickedPage);
        }

        QRect activePR = pageRect(m_activePageIndex);
        QPoint localPos = event->pos() - activePR.topLeft();

        // Never trigger PDF text-editing on double-clicks over AcroForm fields (including read-only)
        if (m_isEditMode && m_acroForm) {
            m_acroForm->ensurePageLoaded(m_doc, m_activePageIndex);
            if (m_acroForm->handleDoubleClick(m_activePageIndex, localPos, activePR, m_rotationDegrees, m_scaleY)) {
                event->accept();
                return;
            }
        }

        int idx = findClosestBox(localPos);
        if (idx >= 0 && idx < static_cast<int>(m_textBoxes.size())) {
            const auto &box = m_textBoxes[idx];
            QRectF pixelRect(box->boundingBox().x() * m_scaleX,
                             box->boundingBox().y() * m_scaleY,
                             box->boundingBox().width() * m_scaleX,
                             box->boundingBox().height() * m_scaleY);
            if (pixelRect.adjusted(-5, -5, 5, 5).contains(localPos)) {
                // If there's already a multi-word selection containing this idx, keep it; otherwise select this word
                bool isPartOfExisting = false;
                for (int s : m_selectedIndices) {
                    if (s == idx) { isPartOfExisting = true; break; }
                }
                if (!isPartOfExisting) {
                    m_selectedIndices = {idx};
                }
                update();
                emit selectionChanged(true);

                // If currently in Edit Mode, double-click immediately activates direct In-Place text editing!
                if (m_isEditMode) {
                    startInPlaceTextEdit();
                }

                event->accept();
                return;
            }
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void PdfPageWidget::wheelEvent(QWheelEvent *event)
{
    if (m_toolMode == PdfToolMode::Zoom || (event->modifiers() & Qt::ControlModifier)) {
        double factor = (event->angleDelta().y() > 0) ? 1.25 : (1.0 / 1.25);
        emit zoomWheelRequested(event->position().toPoint(), factor);
        event->accept();
        return;
    }

    // Apply responsive viewport-proportional wheel scrolling (bypassing QScrollArea's tiny 20px step reset)
    QScrollArea *sa = nullptr;
    for (QWidget *p = parentWidget(); p; p = p->parentWidget()) {
        if ((sa = qobject_cast<QScrollArea *>(p))) break;
    }
    if (sa && sa->viewport()) {
        const int viewW = sa->viewport()->width();
        const int viewH = sa->viewport()->height();
        bool handled = false;

        if (event->modifiers() & Qt::ShiftModifier) {
            if (QScrollBar *hbar = sa->horizontalScrollBar()) {
                const int rawDelta = (event->angleDelta().y() != 0) ? event->angleDelta().y() : event->angleDelta().x();
                const int deltaPx = !event->pixelDelta().isNull()
                                        ? qRound((event->pixelDelta().y() != 0 ? event->pixelDelta().y() : event->pixelDelta().x()) * 1.4)
                                        : qRound((rawDelta / 120.0) * std::max(140, viewW / 4));
                if (deltaPx != 0) {
                    hbar->setValue(hbar->value() - deltaPx);
                    event->accept();
                    return;
                }
            }
        }

        if (QScrollBar *vbar = sa->verticalScrollBar()) {
            int dy = 0;
            if (!event->pixelDelta().isNull() && event->pixelDelta().y() != 0) {
                dy = qRound(event->pixelDelta().y() * 1.4);
            } else if (event->angleDelta().y() != 0) {
                dy = qRound((event->angleDelta().y() / 120.0) * std::max(150, viewH / 4));
            }
            if (dy != 0) {
                vbar->setValue(vbar->value() - dy);
                handled = true;
            }
        }
        if (QScrollBar *hbar = sa->horizontalScrollBar()) {
            int dx = 0;
            if (!event->pixelDelta().isNull() && event->pixelDelta().x() != 0) {
                dx = qRound(event->pixelDelta().x() * 1.4);
            } else if (event->angleDelta().x() != 0) {
                dx = qRound((event->angleDelta().x() / 120.0) * std::max(140, viewW / 4));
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

    // Fallback propagation to parent scroll area
    event->ignore();
}

void PdfPageWidget::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        if (m_toolMode != PdfToolMode::SelectText || m_continuousMode || m_hasAreaSelection) {
            cancelActiveTool();
            clearAreaSelection();
            emit continuousModeExited();
            event->accept();
            return;
        }
    }

    if (event->matches(QKeySequence::Undo)) {
        if (m_transformBox && m_transformBox->isVisible()) {
            onTransformBoxCancelled();
            event->accept();
            return;
        }
        if (m_hasAreaSelection) {
            clearAreaSelection();
            event->accept();
            return;
        }
        m_permanentlyErasedBoxIndices.clear();
        emit undoRequested();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Redo)) {
        emit redoRequested();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Copy)) {
        if (m_hasAreaSelection) {
            copySelectedArea();
        } else if (hasSelection()) {
            copySelectionToClipboard();
        } else {
            copyPageTextToClipboard();
        }
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Cut)) {
        if (!m_isEditMode) {
            event->ignore();
            return;
        }
        if (m_hasAreaSelection) {
            cutSelectedArea();
        } else if (hasSelection()) {
            cutSelection();
        }
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Paste)) {
        if (!m_isEditMode) {
            event->ignore();
            return;
        }
        pasteFromClipboard(mapFromGlobal(QCursor::pos()));
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::SelectAll)) {
        selectAll();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        m_spacePressed = true;
        setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void PdfPageWidget::keyReleaseEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space && !event->isAutoRepeat()) {
        m_spacePressed = false;
        if (!m_isPanning) {
            setCursor(m_toolMode == PdfToolMode::SelectText ? Qt::IBeamCursor : Qt::ArrowCursor);
        }
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void PdfPageWidget::contextMenuEvent(QContextMenuEvent *event)
{
    int clickedPage = pageIndexAtPos(event->pos());
    if (clickedPage >= 0 && clickedPage != m_activePageIndex) {
        setActivePage(clickedPage);
    }
    QRect activePR = pageRect(m_activePageIndex);
    QPoint localPos = event->pos() - activePR.topLeft();

    if (!m_hasAreaSelection && m_selectedIndices.empty()) {
        int clickedIdx = findClosestBox(localPos);
        if (clickedIdx >= 0 && clickedIdx < static_cast<int>(m_textBoxes.size())) {
            const auto &box = m_textBoxes[clickedIdx];
            QRectF pixelRect(box->boundingBox().x() * m_scaleX,
                             box->boundingBox().y() * m_scaleY,
                             box->boundingBox().width() * m_scaleX,
                             box->boundingBox().height() * m_scaleY);
            if (pixelRect.adjusted(-6, -4, 6, 4).contains(localPos)) {
                m_selectedIndices = {clickedIdx};
                update();
                emit selectionChanged(true);
            }
        }
    }

    if (hasSelection()) {
        captureSelectedTextFormat();
    }

    QMenu menu(this);
    ThemePreset preset = ThemeManager::currentPreset();
    if (ThemeManager::isDark(preset)) {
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

    if (m_hasAreaSelection) {
        menu.addAction(QIcon::fromTheme("edit-copy"), tr("📋 Copy Text from Area"), this, &PdfPageWidget::copySelectedAreaText);
        menu.addAction(QIcon::fromTheme("image-x-generic"), tr("🖼️ Copy Area as Image"), this, &PdfPageWidget::copySelectedAreaImage);
        menu.addAction(QIcon::fromTheme("system-search"), tr("🔍 Scan Area Text (OCR)..."), this, &PdfPageWidget::ocrSelectedArea);
        menu.addSeparator();
        menu.addAction(tr("Clear Area Selection"), this, &PdfPageWidget::clearAreaSelection);
        menu.addSeparator();
    } else if (hasSelection()) {
        if (m_isEditMode) {
            menu.addAction(tr("✏️ Edit / Replace Text..."), this, &PdfPageWidget::editSelectedTextWithWhiteout);
            menu.addAction(tr("✥ Move Selected Text..."), this, &PdfPageWidget::moveSelectedText);
            menu.addSeparator();

            QAction *actCut = menu.addAction(QIcon::fromTheme("edit-cut"), tr("Cut Text"), this, &PdfPageWidget::cutSelection);
            actCut->setShortcut(QKeySequence::Cut);

            QAction *actCopy = menu.addAction(QIcon::fromTheme("edit-copy"), tr("Copy Text"), this, &PdfPageWidget::copySelectionToClipboard);
            actCopy->setShortcut(QKeySequence::Copy);
        } else {
            QAction *actCopy = menu.addAction(QIcon::fromTheme("edit-copy"), tr("Copy Text"), this, &PdfPageWidget::copySelectionToClipboard);
            actCopy->setShortcut(QKeySequence::Copy);
        }
        menu.addSeparator();
    }

    if (m_isEditMode) {
        const QClipboard *clipboard = QApplication::clipboard();
        bool hasImg = !clipboard->image().isNull() && clipboard->image().width() > 0;
        bool hasTxt = !clipboard->text().trimmed().isEmpty();
        if (hasImg || hasTxt) {
            QPoint clickPos = event->pos();
            QAction *actPaste = menu.addAction(QIcon::fromTheme("edit-paste"), tr("Paste"), this, [this, clickPos]() {
                pasteFromClipboard(clickPos);
            });
            actPaste->setShortcut(QKeySequence::Paste);
            menu.addSeparator();
        }
    }

    if (!m_hasAreaSelection) {
        menu.addAction(QIcon::fromTheme("edit-select"), tr("Select Area..."), this, &PdfPageWidget::startSelectArea);
    }

    menu.addSeparator();
    menu.addAction(tr("✍️ Sign Document..."), this, &PdfPageWidget::signDocumentRequested);
    menu.addAction(tr("🔒 Verify / Digital Signature..."), this, &PdfPageWidget::cryptoSignatureRequested);
    menu.addSeparator();

    menu.addAction(tr("🔍 Scan Text (OCR)..."), this, &PdfPageWidget::scanPageRequested);

    menu.addSeparator();

    QAction *actCopyPage = menu.addAction(QIcon::fromTheme("edit-copy"), tr("📋 Copy Page Text"), this, &PdfPageWidget::copyPageTextToClipboard);
    actCopyPage->setEnabled(!m_textBoxes.empty());

    menu.exec(event->globalPos());
}

