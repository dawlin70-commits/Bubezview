/**
 * @file pdf_transform_box_interaction.cpp
 * @brief Resize handles, floating toolbar positioning, painting, and input events for PdfTransformBox.
 */

#include "pdf_transform_box.h"
#include "pdf_canvas_tools.h"
#include "font_resolution_helper.h"
#include "ui/dialogs/font_resolution_dialog.h"
#include <QPainter>
#include <QPainterPath>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QPushButton>
#include <QHBoxLayout>
#include <QGraphicsDropShadowEffect>
#include <QColorDialog>
#include <QLabel>
#include <QTextEdit>
#include <QtMath>
#include <cmath>


void PdfTransformBox::updateHandles()
{
    int half = HandleSize / 2;
    int left = m_boxRect.left();
    int right = m_boxRect.right();
    int top = m_boxRect.top();
    int bottom = m_boxRect.bottom();
    int midX = m_boxRect.center().x();
    int midY = m_boxRect.center().y();

    m_handles[0] = QRect(left - half, top - half, HandleSize, HandleSize);       // TopLeft
    m_handles[1] = QRect(midX - half, top - half, HandleSize, HandleSize);       // TopCenter
    m_handles[2] = QRect(right - half, top - half, HandleSize, HandleSize);      // TopRight
    m_handles[3] = QRect(right - half, midY - half, HandleSize, HandleSize);     // MidRight
    m_handles[4] = QRect(right - half, bottom - half, HandleSize, HandleSize);   // BottomRight
    m_handles[5] = QRect(midX - half, bottom - half, HandleSize, HandleSize);    // BottomCenter
    m_handles[6] = QRect(left - half, bottom - half, HandleSize, HandleSize);    // BottomLeft
    m_handles[7] = QRect(left - half, midY - half, HandleSize, HandleSize);      // MidLeft
}

void PdfTransformBox::updateRedactionColorButtons()
{
    if (!m_btnRedactBlack || !m_btnRedactWhite || !m_btnRedactGray || !m_btnRedactCustom) {
        return;
    }

    bool isBlack = (m_redactionColor == Qt::black);
    bool isWhite = (m_redactionColor == Qt::white);
    bool isGray = (m_redactionColor == QColor(128, 128, 128));
    bool isCustom = (!isBlack && !isWhite && !isGray);

    m_btnRedactBlack->setStyleSheet(isBlack
        ? QStringLiteral("QPushButton#BtnRedactBlack { background-color: #000000; border: 2px solid #38BDF8; border-radius: 9px; padding: 0px; }")
        : QStringLiteral("QPushButton#BtnRedactBlack { background-color: #000000; border: 1px solid #64748B; border-radius: 9px; padding: 0px; } QPushButton#BtnRedactBlack:hover { border: 1.5px solid #94A3B8; }"));

    m_btnRedactWhite->setStyleSheet(isWhite
        ? QStringLiteral("QPushButton#BtnRedactWhite { background-color: #FFFFFF; border: 2px solid #38BDF8; border-radius: 9px; padding: 0px; }")
        : QStringLiteral("QPushButton#BtnRedactWhite { background-color: #FFFFFF; border: 1px solid #64748B; border-radius: 9px; padding: 0px; } QPushButton#BtnRedactWhite:hover { border: 1.5px solid #94A3B8; }"));

    m_btnRedactGray->setStyleSheet(isGray
        ? QStringLiteral("QPushButton#BtnRedactGray { background-color: #808080; border: 2px solid #38BDF8; border-radius: 9px; padding: 0px; }")
        : QStringLiteral("QPushButton#BtnRedactGray { background-color: #808080; border: 1px solid #64748B; border-radius: 9px; padding: 0px; } QPushButton#BtnRedactGray:hover { border: 1.5px solid #94A3B8; }"));

    if (isCustom) {
        QString textColor = (m_redactionColor.lightness() < 128) ? QStringLiteral("#FFFFFF") : QStringLiteral("#000000");
        m_btnRedactCustom->setStyleSheet(QString(
            "QPushButton#BtnRedactCustom { background-color: %1; color: %2; border: 2px solid #38BDF8; border-radius: 10px; font-size: 11px; padding: 0px; }")
            .arg(m_redactionColor.name(), textColor));
    } else {
        m_btnRedactCustom->setStyleSheet(QStringLiteral(
            "QPushButton#BtnRedactCustom { background-color: #1E293B; color: #F1F5F9; border: 1px solid #64748B; border-radius: 10px; font-size: 11px; padding: 0px; } QPushButton#BtnRedactCustom:hover { border: 1.5px solid #94A3B8; }"));
    }
}

QRect PdfTransformBox::dragHandleRect() const
{
    int hw = qBound(80, m_boxRect.width() / 2, 140);
    int hh = 20;
    int hx = m_boxRect.center().x() - hw / 2;
    int hy = m_boxRect.top() - hh - 2;
    return QRect(hx, hy, hw, hh);
}

void PdfTransformBox::repositionToolbar()
{
    if (!m_toolbar) return;
    m_toolbar->adjustSize();
    const int tw = std::max(48, m_toolbar->sizeHint().width());
    const int th = std::max(24, m_toolbar->sizeHint().height());

    // 1. Calculate visible viewport rectangle in PdfTransformBox coordinates
    QRect visibleRect = rect();
    QWidget *pw = parentWidget();
    if (pw) {
        QWidget *vp = pw->parentWidget(); // QScrollArea viewport
        if (vp && vp->isVisible()) {
            QPoint vpTopLeftInThis = mapFrom(vp, QPoint(0, 0));
            QRect vpInThis(vpTopLeftInThis, vp->size());
            visibleRect = visibleRect.intersected(vpInThis);
        }
    }

    int minX = visibleRect.isValid() ? visibleRect.left() + 4 : 4;
    int maxX = visibleRect.isValid() ? std::max(minX, visibleRect.right() - tw - 4) : std::max(4, width() - tw - 4);
    int minY = visibleRect.isValid() ? visibleRect.top() + 4 : 4;
    int maxY = visibleRect.isValid() ? std::max(minY, visibleRect.bottom() - th - 4) : std::max(4, height() - th - 4);

    // 2. Horizontal placement: anchored neatly to top-right corner of m_boxRect
    int tx = qBound(minX, m_boxRect.right() - tw + 1, maxX);

    // 3. Vertical placement: just above m_boxRect (flip below if near top edge)
    int ty = m_boxRect.top() - th - 6;
    if (ty < minY) {
        ty = m_boxRect.bottom() + 6;
    }
    if (ty > maxY || ty < minY) {
        ty = maxY - 4;
    }

    m_toolbar->setGeometry(tx, ty, tw, th);
}

PdfTransformBox::Handle PdfTransformBox::handleAt(const QPoint &pos) const
{
    const bool showHorizMids = (m_boxRect.width() >= 60);
    const bool showVertMids = (m_boxRect.height() >= 48);
    for (int i = 0; i < 8; ++i) {
        if ((i == 1 || i == 5) && !showHorizMids) continue;
        if ((i == 3 || i == 7) && !showVertMids) continue;
        if (m_handles[i].adjusted(-2, -2, 2, 2).contains(pos)) {
            return static_cast<Handle>(i + 1);
        }
    }
    if (m_boxRect.adjusted(-6, -6, 6, 6).contains(pos)) {
        return Body;
    }
    return None;
}

void PdfTransformBox::paintEvent(QPaintEvent * /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    // 1. Render item content preview inside m_boxRect
    if (m_itemType == PdfTransformItemType::Text) {
        if (m_textBgMode != PdfTextBgMode::Transparent) {
            if (m_textBgMode == PdfTextBgMode::Feathered) {
                QImage patch = PdfCanvasTools::createFeatheredPatch(m_boxRect.size(), m_textBgColor);
                painter.drawImage(m_boxRect.topLeft(), patch);
            } else {
                painter.fillRect(m_boxRect, m_textBgColor);
            }
        }
        if (!m_inlineTextEdit || !m_inlineTextEdit->isVisible()) {
            painter.setFont(screenFont());
            painter.setPen(m_color);
            QRect drawRect = m_boxRect;
            drawRect.setWidth(drawRect.width() + 16);
            drawRect.setHeight(drawRect.height() + 6);
            painter.drawText(drawRect,
                             m_textAlignment | Qt::TextWordWrap,
                             m_text);
        }
        // Subtle red baseline guide shown only while actively repositioning
        if (m_activeHandle != None) {
            QFontMetrics fm(screenFont());
            int baseLineY = m_boxRect.top() + fm.ascent();
            painter.save();
            QPen basePen(QColor(239, 68, 68, 130), 1.0, Qt::DashLine);
            painter.setPen(basePen);
            painter.drawLine(m_boxRect.left(), baseLineY, m_boxRect.right(), baseLineY);
            painter.restore();
        }
    } else if (m_itemType == PdfTransformItemType::Signature || m_itemType == PdfTransformItemType::Image) {
        if (!m_cachedScaledPixmap.isNull()) {
            painter.drawPixmap(m_boxRect.topLeft(), m_cachedScaledPixmap);
        } else if (!m_image.isNull()) {
            painter.drawImage(m_boxRect, m_image);
        }
    } else if (m_itemType == PdfTransformItemType::Watermark) {
        drawWatermarkStamp(painter, m_boxRect, m_text, m_angle, m_opacity, m_color, m_watermarkStyle);
    } else if (m_itemType == PdfTransformItemType::Shape) {
        painter.save();
        painter.translate(m_boxRect.topLeft());
        int halfW = std::max(1, m_shapeStrokeWidth / 2);
        QRect localR(halfW, halfW, std::max(2, m_boxRect.width() - m_shapeStrokeWidth), std::max(2, m_boxRect.height() - m_shapeStrokeWidth));

        QPen pen(m_shapeStrokeColor, m_shapeStrokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        if (m_shapeFillColor.isValid() && m_shapeFillColor.alpha() > 0) {
            painter.setBrush(m_shapeFillColor);
        } else {
            painter.setBrush(Qt::NoBrush);
        }

        if (m_shapeType == 0) { // Rectangle
            painter.drawRect(localR);
        } else if (m_shapeType == 1) { // Ellipse / Circle
            painter.drawEllipse(localR);
        } else if (m_shapeType == 2) { // Arrow
            QPoint p1 = (m_shapeLocalStart != QPoint(-1, -1))
                            ? m_shapeLocalStart
                            : QPoint(halfW, halfW);
            QPoint p2 = (m_shapeLocalEnd != QPoint(-1, -1))
                            ? m_shapeLocalEnd
                            : QPoint(localR.right(), localR.bottom());
            painter.drawLine(p1, p2);

            double angle = std::atan2(static_cast<double>(p2.y() - p1.y()),
                                      static_cast<double>(p2.x() - p1.x()));
            double arrowSize = std::max(10.0, static_cast<double>(m_shapeStrokeWidth) * 3.0);
            QPointF head1 = QPointF(p2) - QPointF(arrowSize * std::cos(angle - M_PI / 6.0),
                                                  arrowSize * std::sin(angle - M_PI / 6.0));
            QPointF head2 = QPointF(p2) - QPointF(arrowSize * std::cos(angle + M_PI / 6.0),
                                                  arrowSize * std::sin(angle + M_PI / 6.0));
            QPolygonF arrowHead;
            arrowHead << QPointF(p2) << head1 << head2;
            painter.setBrush(m_shapeStrokeColor);
            painter.drawPolygon(arrowHead);
        } else if (m_shapeType == 3) { // Straight Line
            QPoint p1 = (m_shapeLocalStart != QPoint(-1, -1))
                            ? m_shapeLocalStart
                            : QPoint(halfW, halfW);
            QPoint p2 = (m_shapeLocalEnd != QPoint(-1, -1))
                            ? m_shapeLocalEnd
                            : QPoint(localR.right(), localR.bottom());
            painter.drawLine(p1, p2);
        } else if (m_shapeType == 4) { // Rounded Rectangle
            int r = std::min(14, std::min(localR.width(), localR.height()) / 4);
            painter.drawRoundedRect(localR, r, r);
        } else if (m_shapeType == 5) { // Triangle
            QPoint pTop(localR.center().x(), localR.top());
            QPoint pBR = localR.bottomRight();
            QPoint pBL = localR.bottomLeft();
            QPolygon poly;
            poly << pTop << pBR << pBL;
            painter.drawPolygon(poly);
        } else if (m_shapeType == 6) { // Diamond
            QPoint pTop(localR.center().x(), localR.top());
            QPoint pRight(localR.right(), localR.center().y());
            QPoint pBottom(localR.center().x(), localR.bottom());
            QPoint pLeft(localR.left(), localR.center().y());
            QPolygon poly;
            poly << pTop << pRight << pBottom << pLeft;
            painter.drawPolygon(poly);
        } else if (m_shapeType == 7) { // 5-Point Star
            double cx = localR.center().x();
            double cy = localR.center().y();
            double R = std::min(localR.width(), localR.height()) / 2.0;
            double r = R * 0.40;
            QPolygon starPoly;
            for (int i = 0; i < 10; ++i) {
                double angle = -M_PI / 2.0 + i * (M_PI / 5.0);
                double rad = (i % 2 == 0) ? R : r;
                starPoly << QPoint(qRound(cx + rad * std::cos(angle)), qRound(cy + rad * std::sin(angle)));
            }
            painter.drawPolygon(starPoly);
        } else if (m_shapeType == 8) { // Double Arrow
            QPoint p1 = (m_shapeLocalStart != QPoint(-1, -1))
                            ? m_shapeLocalStart
                            : QPoint(halfW, halfW);
            QPoint p2 = (m_shapeLocalEnd != QPoint(-1, -1))
                            ? m_shapeLocalEnd
                            : QPoint(localR.right(), localR.bottom());
            painter.drawLine(p1, p2);

            double angle = std::atan2(static_cast<double>(p2.y() - p1.y()),
                                      static_cast<double>(p2.x() - p1.x()));
            double arrowSize = std::max(10.0, static_cast<double>(m_shapeStrokeWidth) * 3.0);
            QPointF head1 = QPointF(p2) - QPointF(arrowSize * std::cos(angle - M_PI / 6.0),
                                                  arrowSize * std::sin(angle - M_PI / 6.0));
            QPointF head2 = QPointF(p2) - QPointF(arrowSize * std::cos(angle + M_PI / 6.0),
                                                  arrowSize * std::sin(angle + M_PI / 6.0));
            QPolygonF arrowHead2;
            arrowHead2 << QPointF(p2) << head1 << head2;

            QPointF head3 = QPointF(p1) + QPointF(arrowSize * std::cos(angle - M_PI / 6.0),
                                                  arrowSize * std::sin(angle - M_PI / 6.0));
            QPointF head4 = QPointF(p1) + QPointF(arrowSize * std::cos(angle + M_PI / 6.0),
                                                  arrowSize * std::sin(angle + M_PI / 6.0));
            QPolygonF arrowHead1;
            arrowHead1 << QPointF(p1) << head3 << head4;

            painter.setBrush(m_shapeStrokeColor);
            painter.drawPolygon(arrowHead2);
            painter.drawPolygon(arrowHead1);
        }
        painter.restore();
    } else if (m_itemType == PdfTransformItemType::Redaction) {
        painter.fillRect(m_boxRect, m_redactionColor);
        if (m_boxRect.width() >= 90 && m_boxRect.height() >= 24) {
            if (m_redactionColor.lightness() < 128) {
                painter.setPen(QColor(248, 113, 113));
            } else {
                painter.setPen(QColor(185, 28, 28));
            }
            painter.setFont(QFont(QStringLiteral("Sans Serif"), 8, QFont::Bold));
            painter.drawText(m_boxRect, Qt::AlignCenter, tr("[REDACTED]"));
        }
    } else if (m_itemType == PdfTransformItemType::Highlight) {
        QColor hl = m_color.isValid() ? m_color : QColor(255, 235, 59);
        hl.setAlphaF(qBound(0.05, m_opacity, 1.0));
        painter.fillRect(m_boxRect, hl);
    } else if (m_itemType == PdfTransformItemType::AreaSelection) {
        painter.fillRect(m_boxRect, QColor(14, 165, 233, 20));
    }

    // 2. Render minimalist 1px Selection Outline (Red on collision, clean solid cyan otherwise)
    if (m_hasCollision) {
        painter.fillRect(m_boxRect, QColor(239, 68, 68, 30));
        QPen borderPen(QColor(239, 68, 68), 1.5, Qt::SolidLine);
        painter.setPen(borderPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(m_boxRect);
    } else {
        QPen borderPen(QColor(56, 189, 248, 220), 1.0, Qt::SolidLine);
        painter.setPen(borderPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(m_boxRect);
    }

    // 3. Render discreet circular Control Handles (hide side mid-handles on compact boxes)
    const QColor handleBorderColor = m_hasCollision ? QColor(239, 68, 68) : QColor(56, 189, 248);
    const bool showHorizMids = (m_boxRect.width() >= 60);
    const bool showVertMids = (m_boxRect.height() >= 48);
    painter.setPen(QPen(handleBorderColor, 1.2));
    painter.setBrush(Qt::white);
    for (int i = 0; i < 8; ++i) {
        if ((i == 1 || i == 5) && !showHorizMids) continue;
        if ((i == 3 || i == 7) && !showVertMids) continue;
        painter.drawEllipse(QRectF(m_handles[i]));
    }

    // 4. Render Collision Warning Pill below the box when overlapping neighboring text
    if (m_hasCollision) {
        const QString warnText = tr("⚠️ Overlap with existing text");
        QFont warnFont = font();
        warnFont.setPointSize(9);
        warnFont.setBold(true);
        painter.setFont(warnFont);
        QFontMetrics fm(warnFont);
        int pillW = fm.horizontalAdvance(warnText) + 14;
        int pillH = fm.height() + 6;
        int pillX = qBound(4, m_boxRect.left(), std::max(4, width() - pillW - 4));
        int pillY = m_boxRect.bottom() + 6;
        if (pillY + pillH > height() - 4) {
            pillY = std::max(4, m_boxRect.top() - pillH - 6);
        }
        QRect pillRect(pillX, pillY, pillW, pillH);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(220, 38, 38, 235));
        painter.drawRoundedRect(pillRect, 4, 4);
        painter.setPen(Qt::white);
        painter.drawText(pillRect, Qt::AlignCenter, warnText);
    }

    // 5. Millimetric Coordinate HUD: shown only while actively dragging or resizing
    if (m_activeHandle == None) {
        return;
    }
    double scale = (m_scaleFactor > 0.001) ? m_scaleFactor : 1.0;
    double ptX = m_boxRect.left() / scale;
    double ptY = m_boxRect.top() / scale;
    double ptW = m_boxRect.width() / scale;
    double ptH = m_boxRect.height() / scale;
    double mmX = ptX * 25.4 / 72.0;
    double mmY = ptY * 25.4 / 72.0;
    double mmW = ptW * 25.4 / 72.0;
    double mmH = ptH * 25.4 / 72.0;

    QString hudText = QStringLiteral("⌖ %1, %2 mm  (%3 × %4 mm)")
                          .arg(mmX, 0, 'f', 1)
                          .arg(mmY, 0, 'f', 1)
                          .arg(mmW, 0, 'f', 1)
                          .arg(mmH, 0, 'f', 1);

    QFont hudFont(QStringLiteral("Monospace"), 8);
    hudFont.setStyleHint(QFont::Monospace);
    QFontMetrics hudFm(hudFont);
    int hudW = hudFm.horizontalAdvance(hudText) + 12;
    int hudH = hudFm.height() + 4;

    int hudX = qBound(6, m_boxRect.left(), std::max(6, width() - hudW - 6));
    int hudY = m_boxRect.bottom() + 6;
    if (m_hasCollision) {
        hudY += 26; // room for collision warning pill
    }
    if (hudY + hudH > height() - 6) {
        hudY = std::max(6, m_boxRect.top() - hudH - 6);
    }
    QRect hudRect(hudX, hudY, hudW, hudH);

    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(15, 23, 42, 215));
    painter.drawRoundedRect(hudRect, 4, 4);

    painter.setPen(QColor(56, 189, 248));
    painter.setFont(hudFont);
    painter.drawText(hudRect, Qt::AlignCenter, hudText);
    painter.restore();
}

void PdfTransformBox::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_activeHandle = handleAt(event->pos());
        if (m_activeHandle != None) {
            m_dragStartPos = event->pos();
            m_dragStartRect = m_boxRect;
            m_dragStartShapeLocalStart = m_shapeLocalStart;
            m_dragStartShapeLocalEnd = m_shapeLocalEnd;
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void PdfTransformBox::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_itemType == PdfTransformItemType::Text && m_isPlacementMode) {
        if (m_boxRect.contains(event->pos())) {
            emit editRequested();
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void PdfTransformBox::mouseMoveEvent(QMouseEvent *event)
{
    if (m_activeHandle == None) {
        Handle h = handleAt(event->pos());
        switch (h) {
            case TopLeft:
            case BottomRight:
                setCursor(Qt::SizeFDiagCursor);
                break;
            case TopRight:
            case BottomLeft:
                setCursor(Qt::SizeBDiagCursor);
                break;
            case TopCenter:
            case BottomCenter:
                setCursor(Qt::SizeVerCursor);
                break;
            case MidLeft:
            case MidRight:
                setCursor(Qt::SizeHorCursor);
                break;
            case Body:
                setCursor(Qt::SizeAllCursor);
                break;
            default:
                setCursor(Qt::ArrowCursor);
                break;
        }
        return;
    }

    QPoint delta = event->pos() - m_dragStartPos;
    QRect newRect = m_dragStartRect;

    switch (m_activeHandle) {
        case Body: {
            QPoint targetTL = m_dragStartRect.topLeft() + delta;
            if (width() > newRect.width() && height() > newRect.height()) {
                targetTL.setX(qBound(0, targetTL.x(), width() - newRect.width()));
                targetTL.setY(qBound(0, targetTL.y(), height() - newRect.height()));
            }
            newRect.moveTopLeft(targetTL);
            break;
        }
        case TopLeft:
            newRect.setTopLeft(m_dragStartRect.topLeft() + delta);
            break;
        case TopCenter:
            newRect.setTop(m_dragStartRect.top() + delta.y());
            break;
        case TopRight:
            newRect.setTopRight(m_dragStartRect.topRight() + delta);
            break;
        case MidRight:
            newRect.setRight(m_dragStartRect.right() + delta.x());
            break;
        case BottomRight:
            newRect.setBottomRight(m_dragStartRect.bottomRight() + delta);
            break;
        case BottomCenter:
            newRect.setBottom(m_dragStartRect.bottom() + delta.y());
            break;
        case BottomLeft:
            newRect.setBottomLeft(m_dragStartRect.bottomLeft() + delta);
            break;
        case MidLeft:
            newRect.setLeft(m_dragStartRect.left() + delta.x());
            break;
        default:
            break;
    }

    // Preserve aspect ratio automatically on corner drags for Images, Signatures & Watermarks
    // (hold Shift to freely stretch without aspect lock).
    const bool isCornerHandle = (m_activeHandle == TopLeft || m_activeHandle == TopRight ||
                                 m_activeHandle == BottomRight || m_activeHandle == BottomLeft);
    const bool lockAspect = isCornerHandle &&
                            !(event->modifiers() & Qt::ShiftModifier) &&
                            (m_itemType == PdfTransformItemType::Image ||
                             m_itemType == PdfTransformItemType::Signature ||
                             m_itemType == PdfTransformItemType::Watermark) &&
                            m_dragStartRect.width() > 0 && m_dragStartRect.height() > 0;
    if (lockAspect) {
        const double aspect = static_cast<double>(m_dragStartRect.width()) /
                              static_cast<double>(m_dragStartRect.height());
        int w = std::max(24, newRect.width());
        int h = std::max(16, qRound(w / aspect));
        if (m_activeHandle == TopLeft) {
            newRect = QRect(m_dragStartRect.right() - w + 1, m_dragStartRect.bottom() - h + 1, w, h);
        } else if (m_activeHandle == TopRight) {
            newRect = QRect(m_dragStartRect.left(), m_dragStartRect.bottom() - h + 1, w, h);
        } else if (m_activeHandle == BottomLeft) {
            newRect = QRect(m_dragStartRect.right() - w + 1, m_dragStartRect.top(), w, h);
        } else { // BottomRight
            newRect = QRect(m_dragStartRect.left(), m_dragStartRect.top(), w, h);
        }
    }

    // Minimum size enforcement
    if (newRect.width() >= 24 && newRect.height() >= 16) {
        bool sizeChanged = (m_boxRect.size() != newRect.size());
        m_boxRect = newRect;

        // Keep watermark base size synchronized when user manually resizes the stamp rectangle
        if (sizeChanged && m_itemType == PdfTransformItemType::Watermark && m_watermarkFontSize > 0) {
            const double invRatio = 28.0 / static_cast<double>(m_watermarkFontSize);
            m_watermarkBaseSize = QSize(std::max(40, qRound(m_boxRect.width() * invRatio)),
                                        std::max(20, qRound(m_boxRect.height() * invRatio)));
        }

        // Synchronize inline text editor geometry whenever box moves OR resizes
        if (m_itemType == PdfTransformItemType::Text && m_inlineTextEdit) {
            m_inlineTextEdit->setGeometry(m_boxRect);
        }

        if (sizeChanged) {
            if (m_itemType == PdfTransformItemType::Image || m_itemType == PdfTransformItemType::Signature) {
                m_wasResizing = true;
                updateCachedPixmap(true);
                emit imageScaleChanged(imageScalePercent());
            } else if (m_itemType == PdfTransformItemType::Text && !m_isPlacementMode) {
                adjustHeightToFitText();
            } else if (m_itemType == PdfTransformItemType::Shape) {
                if (m_dragStartRect.width() > 0 && m_dragStartRect.height() > 0) {
                    double sx = static_cast<double>(newRect.width()) / m_dragStartRect.width();
                    double sy = static_cast<double>(newRect.height()) / m_dragStartRect.height();
                    if (m_dragStartShapeLocalStart != QPoint(-1, -1)) {
                        m_shapeLocalStart = QPoint(qRound(m_dragStartShapeLocalStart.x() * sx),
                                                   qRound(m_dragStartShapeLocalStart.y() * sy));
                    }
                    if (m_dragStartShapeLocalEnd != QPoint(-1, -1)) {
                        m_shapeLocalEnd = QPoint(qRound(m_dragStartShapeLocalEnd.x() * sx),
                                                 qRound(m_dragStartShapeLocalEnd.y() * sy));
                    }
                }
            }
        }
        updateHandles();
        repositionToolbar();
        emit geometryChanged(m_boxRect);
        update();
    }
    event->accept();
}

void PdfTransformBox::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_activeHandle != None) {
        m_activeHandle = None;
        if (m_wasResizing) {
            m_wasResizing = false;
            updateCachedPixmap(false);
        }
        update();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void PdfTransformBox::keyPressEvent(QKeyEvent *event)
{
    if (event->matches(QKeySequence::Undo)) {
        // Pressing Undo while a transform box is active cancels the uncommitted tool
        emit cancelled();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Redo)) {
        // Redo is inactive while an uncommitted placement is in progress
        event->accept();
        return;
    }

    if (m_itemType == PdfTransformItemType::AreaSelection) {
        if (event->matches(QKeySequence::Cut)) {
            emit cutAreaRequested();
            event->accept();
            return;
        }
        if (event->matches(QKeySequence::Copy)) {
            emit copyAreaRequested();
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (m_itemType == PdfTransformItemType::AreaSelection) {
            emit cutAreaRequested();
        } else {
            emit applied();
        }
        event->accept();
    } else if (event->key() == Qt::Key_Escape) {
        emit cancelled();
        event->accept();
    } else if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right ||
               event->key() == Qt::Key_Up || event->key() == Qt::Key_Down) {
        int step = (event->modifiers() & Qt::ShiftModifier) ? 5 : 1;
        int dx = 0;
        int dy = 0;
        if (event->key() == Qt::Key_Left) dx = -step;
        else if (event->key() == Qt::Key_Right) dx = step;
        else if (event->key() == Qt::Key_Up) dy = -step;
        else if (event->key() == Qt::Key_Down) dy = step;

        if (dx != 0 || dy != 0) {
            m_boxRect.translate(dx, dy);
            if (m_itemType == PdfTransformItemType::Text && m_inlineTextEdit) {
                m_inlineTextEdit->setGeometry(m_boxRect);
            }
            updateHandles();
            repositionToolbar();
            emit geometryChanged(m_boxRect);
            update();
            event->accept();
            return;
        }
    } else {
        QWidget::keyPressEvent(event);
    }
}

void PdfTransformBox::wheelEvent(QWheelEvent *event)
{
    event->ignore();
}

