/**
 * @file pdf_page_widget_text.cpp
 * @brief Text selection, font/format inspection, and clipboard operations for PdfPageWidget.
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


bool PdfPageWidget::hasSelection() const
{
    return !m_selectedIndices.empty();
}

QString PdfPageWidget::selectedText() const
{
    if (m_selectedIndices.empty()) return QString();

    std::vector<int> sortedIndices = m_selectedIndices;
    std::sort(sortedIndices.begin(), sortedIndices.end());

    QString result;
    for (size_t i = 0; i < sortedIndices.size(); ++i) {
        int idx = sortedIndices[i];
        if (idx < 0 || idx >= static_cast<int>(m_textBoxes.size())) continue;

        result += m_textBoxes[idx]->text();

        if (i + 1 < sortedIndices.size()) {
            int nextIdx = sortedIndices[i + 1];
            if (nextIdx >= 0 && nextIdx < static_cast<int>(m_textBoxes.size())) {
                QRectF currR = m_textBoxes[idx]->boundingBox();
                QRectF nextR = m_textBoxes[nextIdx]->boundingBox();

                // Check vertical distance to detect line and paragraph breaks
                double vertDiff = nextR.center().y() - currR.center().y();
                double lineH = std::max(6.0, currR.height());

                if (vertDiff > lineH * 0.45) {
                    if (vertDiff > lineH * 1.4) {
                        result += QStringLiteral("\n\n");
                    } else {
                        result += QStringLiteral("\n");
                    }
                } else if (m_textBoxes[idx]->hasSpaceAfter() || nextR.left() > currR.right() + 1.0) {
                    result += QStringLiteral(" ");
                }
            }
        } else if (m_textBoxes[idx]->hasSpaceAfter()) {
            result += QStringLiteral(" ");
        }
    }
    return result.trimmed();
}

void PdfPageWidget::captureSelectedTextFormat(bool allowExternalInspect)
{
    if (m_selectedIndices.empty() || m_textBoxes.empty()) return;

    m_lastCopiedTextFormat.hasMultipleStyles = false;

    // 1. Calculate representative point size across the selected text boxes via mode histogram
    QMap<int, int> sizeFrequency; // size in half-points (e.g. 12.0pt -> 24)
    double minH = 1e9;
    double maxH = 0.0;
    int validBoxes = 0;
    QRectF selBoundsPt;

    for (int idx : m_selectedIndices) {
        if (idx >= 0 && idx < static_cast<int>(m_textBoxes.size())) {
            double h = m_textBoxes[idx]->boundingBox().height();
            if (h > 0.0) {
                if (h < minH) minH = h;
                if (h > maxH) maxH = h;
                validBoxes++;

                double pt = h * 0.75;
                int halfPt = qRound(pt * 2.0);
                sizeFrequency[halfPt]++;
            }
            if (selBoundsPt.isEmpty()) {
                selBoundsPt = m_textBoxes[idx]->boundingBox();
            } else {
                selBoundsPt = selBoundsPt.united(m_textBoxes[idx]->boundingBox());
            }
        }
    }

    int bestHalfPt = 24; // default 12pt
    int maxCount = 0;
    for (auto it = sizeFrequency.constBegin(); it != sizeFrequency.constEnd(); ++it) {
        if (it.value() > maxCount) {
            maxCount = it.value();
            bestHalfPt = it.key();
        }
    }

    double ptSize = bestHalfPt / 2.0;
    if (ptSize >= 6.0 && ptSize <= 96.0) {
        m_lastCopiedTextFormat.font.setPointSizeF(ptSize);
    } else {
        m_lastCopiedTextFormat.font.setPointSize(12);
    }

    // 2. Direct format inspection: first check existing in-memory FreeText annotations
    bool formatMatched = false;
    if (m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages() && selBoundsPt.isValid()) {
        std::unique_ptr<Poppler::Page> p(m_doc->page(m_activePageIndex));
        if (p) {
            QSizeF pSize = p->pageSizeF();
            if (pSize.width() > 0 && pSize.height() > 0) {
                auto annots = p->annotations();
                for (const auto &ann : annots) {
                    if (ann && ann->subType() == Poppler::Annotation::AText) {
                        auto *txtAnn = static_cast<Poppler::TextAnnotation*>(ann.get());
                        QRectF bNorm = txtAnn->boundary();
                        QRectF bPt(bNorm.x() * pSize.width(), bNorm.y() * pSize.height(),
                                   bNorm.width() * pSize.width(), bNorm.height() * pSize.height());
                        if (bPt.intersects(selBoundsPt) || bPt.contains(selBoundsPt.center()) || selBoundsPt.contains(bPt.center())) {
                            m_lastCopiedTextFormat.font = txtAnn->textFont();
                            m_lastCopiedTextFormat.color = txtAnn->textColor();
                            m_lastCopiedTextFormat.valid = true;
                            formatMatched = true;
                            break;
                        }
                    }
                }
            }
        }
    }

    // Direct vector text format inspection using MuPDF (deferred until edit/copy so selection never stalls UI)
    if (allowExternalInspect && !formatMatched && !m_filePath.isEmpty() && QFile::exists(m_filePath) && selBoundsPt.isValid() && !selBoundsPt.isEmpty()) {
        PdfDocumentOps::TextFormatInfo fmt;
        QString errMsg;
        if (PdfDocumentOps::inspectTextFormat(m_filePath, m_activePageIndex, selBoundsPt, fmt, errMsg) && fmt.valid) {
            formatMatched = true;
            m_lastCopiedTextFormat.hasMultipleStyles = fmt.hasMultipleStyles;

            if (!fmt.family.isEmpty()) {
                m_lastCopiedTextFormat.font.setFamily(fmt.family);
            }
            m_lastCopiedTextFormat.font.setBold(fmt.isBold);
            m_lastCopiedTextFormat.font.setWeight(fmt.isBold ? QFont::Bold : QFont::Normal);
            m_lastCopiedTextFormat.font.setItalic(fmt.isItalic);
            if (fmt.isBold && fmt.isItalic) {
                m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Bold Italic"));
            } else if (fmt.isBold) {
                m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Bold"));
            } else if (fmt.isItalic) {
                m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Italic"));
            }
            if (fmt.color.isValid()) {
                m_lastCopiedTextFormat.color = fmt.color;
            }
            if (fmt.pointSize > 0.0) {
                m_lastCopiedTextFormat.font.setPointSizeF(fmt.pointSize);
            }
        }
    }

    // 3. Graceful fallback to Poppler::FontIterator if inspection wasn't available
    if (!formatMatched) {
        if (validBoxes > 1 && (maxH - minH) > 4.5) {
            m_lastCopiedTextFormat.hasMultipleStyles = true;
        }

        if (m_doc && m_activePageIndex >= 0 && m_activePageIndex < m_doc->numPages()) {
            std::unique_ptr<Poppler::FontIterator> it = m_doc->newFontIterator(m_activePageIndex);
            if (it && it->hasNext()) {
                QList<Poppler::FontInfo> fonts = it->next();
                QString selectedFamily;
                bool isBold = false;
                bool isItalic = false;

                for (const Poppler::FontInfo &fi : fonts) {
                    QString fontName = fi.name();
                    int plusIdx = fontName.indexOf('+');
                    if (plusIdx != -1) {
                        fontName = fontName.mid(plusIdx + 1);
                    }

                    QString lower = fontName.toLower();
                    if (lower.contains(QStringLiteral("emoji")) || lower.contains(QStringLiteral("symbol")) ||
                        lower.contains(QStringLiteral("dingbat")) || lower.contains(QStringLiteral("wingding")) ||
                        lower.contains(QStringLiteral("icon")) || lower.contains(QStringLiteral("pua")) ||
                        lower.contains(QStringLiteral("fontcustom"))) {
                        continue;
                    }

                    if (selectedFamily.isEmpty()) {
                        selectedFamily = PdfDocumentOps::resolveFontFamily(fontName, isBold, isItalic);
                    }
                }

                if (!selectedFamily.isEmpty()) {
                    QString resolvedFamily = QFontInfo(QFont(selectedFamily)).family();
                    m_lastCopiedTextFormat.font.setFamily(!resolvedFamily.isEmpty() ? resolvedFamily : selectedFamily);
                    m_lastCopiedTextFormat.font.setBold(isBold);
                    m_lastCopiedTextFormat.font.setItalic(isItalic);
                    if (isBold && isItalic) {
                        m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Bold Italic"));
                    } else if (isBold) {
                        m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Bold"));
                    } else if (isItalic) {
                        m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Italic"));
                    }
                }
            }
            m_lastCopiedTextFormat.color = Qt::black;
        }
    }

    m_lastCopiedTextFormat.sourceDocumentPath = m_filePath;
    m_lastCopiedTextFormat.isTextModified = false;
    m_lastCopiedTextFormat.valid = true;
}

bool PdfPageWidget::detectTextFormatFromDocument(const QString &text)
{
    QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !m_doc || m_filePath.isEmpty() || !QFile::exists(m_filePath)) {
        return false;
    }

    PdfDocumentOps::TextFormatInfo fmt;
    QString errMsg;
    if (PdfDocumentOps::inspectTextFormatByText(m_filePath, m_activePageIndex, trimmed, fmt, errMsg) && fmt.valid) {
        if (!fmt.family.isEmpty()) {
            m_lastCopiedTextFormat.font.setFamily(fmt.family);
        }
        m_lastCopiedTextFormat.font.setBold(fmt.isBold);
        m_lastCopiedTextFormat.font.setWeight(fmt.isBold ? QFont::Bold : QFont::Normal);
        m_lastCopiedTextFormat.font.setItalic(fmt.isItalic);
        if (fmt.isBold && fmt.isItalic) {
            m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Bold Italic"));
        } else if (fmt.isBold) {
            m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Bold"));
        } else if (fmt.isItalic) {
            m_lastCopiedTextFormat.font.setStyleName(QStringLiteral("Italic"));
        }
        if (fmt.color.isValid()) {
            m_lastCopiedTextFormat.color = fmt.color;
        }
        if (fmt.pointSize > 0.0) {
            m_lastCopiedTextFormat.font.setPointSizeF(fmt.pointSize);
        }
        m_lastCopiedTextFormat.sourceDocumentPath = m_filePath;
        m_lastCopiedTextFormat.isTextModified = false;
        m_lastCopiedTextFormat.valid = true;
        return true;
    }

    return false;
}

void PdfPageWidget::copySelectionToClipboard()
{
    QString text = selectedText();
    if (text.isEmpty()) return;

    captureSelectedTextFormat(true);

    m_lastClipType = LastClipType::Text;

    QMimeData *mimeData = new QMimeData();
    mimeData->setText(text);

    QString family = m_lastCopiedTextFormat.font.family();
    double ptSize = m_lastCopiedTextFormat.font.pointSizeF();
    if (ptSize <= 0.0) {
        ptSize = m_lastCopiedTextFormat.font.pointSize() > 0 ? m_lastCopiedTextFormat.font.pointSize() : 12.0;
    }
    QString colorHex = m_lastCopiedTextFormat.color.isValid() ? m_lastCopiedTextFormat.color.name() : QStringLiteral("#000000");
    bool isBold = m_lastCopiedTextFormat.font.bold();
    bool isItalic = m_lastCopiedTextFormat.font.italic();

    QString html = QStringLiteral("<span style=\"font-family:'%1'; font-size:%2pt; color:%3; font-weight:%4; font-style:%5;\">%6</span>")
        .arg(family)
        .arg(ptSize)
        .arg(colorHex)
        .arg(isBold ? QStringLiteral("bold") : QStringLiteral("normal"))
        .arg(isItalic ? QStringLiteral("italic") : QStringLiteral("normal"))
        .arg(text.toHtmlEscaped());
    mimeData->setHtml(html);

    QJsonObject formatObj;
    formatObj[QStringLiteral("family")] = family;
    formatObj[QStringLiteral("pointSize")] = ptSize;
    formatObj[QStringLiteral("color")] = colorHex;
    formatObj[QStringLiteral("bold")] = isBold;
    formatObj[QStringLiteral("italic")] = isItalic;
    formatObj[QStringLiteral("sourceDocument")] = m_filePath;
    formatObj[QStringLiteral("pageIndex")] = m_activePageIndex;
    QJsonDocument doc(formatObj);
    mimeData->setData(QStringLiteral("application/x-bubez-text-format"), doc.toJson(QJsonDocument::Compact));

    QApplication::clipboard()->setMimeData(mimeData);
}

void PdfPageWidget::copyPageTextToClipboard()
{
    if (m_textBoxes.empty()) return;

    // Capture text format across all page boxes
    m_lastClipType = LastClipType::Text;
    m_selectedIndices.clear();
    for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
        m_selectedIndices.push_back(i);
    }
    captureSelectedTextFormat();
    m_selectedIndices.clear();

    QString result;
    for (size_t i = 0; i < m_textBoxes.size(); ++i) {
        result += m_textBoxes[i]->text();
        if (i + 1 < m_textBoxes.size()) {
            QRectF currR = m_textBoxes[i]->boundingBox();
            QRectF nextR = m_textBoxes[i + 1]->boundingBox();
            double vertDiff = nextR.center().y() - currR.center().y();
            double lineH = std::max(6.0, currR.height());

            if (vertDiff > lineH * 0.45) {
                if (vertDiff > lineH * 1.4) {
                    result += QStringLiteral("\n\n");
                } else {
                    result += QStringLiteral("\n");
                }
            } else if (m_textBoxes[i]->hasSpaceAfter() || nextR.left() > currR.right() + 1.0) {
                result += QStringLiteral(" ");
            }
        } else if (m_textBoxes[i]->hasSpaceAfter()) {
            result += QStringLiteral(" ");
        }
    }
    QString trimmed = result.trimmed();
    if (!trimmed.isEmpty()) {
        QMimeData *mimeData = new QMimeData();
        mimeData->setText(trimmed);

        QString family = m_lastCopiedTextFormat.font.family();
        double ptSize = m_lastCopiedTextFormat.font.pointSizeF();
        if (ptSize <= 0.0) {
            ptSize = m_lastCopiedTextFormat.font.pointSize() > 0 ? m_lastCopiedTextFormat.font.pointSize() : 12.0;
        }
        QString colorHex = m_lastCopiedTextFormat.color.isValid() ? m_lastCopiedTextFormat.color.name() : QStringLiteral("#000000");
        bool isBold = m_lastCopiedTextFormat.font.bold();
        bool isItalic = m_lastCopiedTextFormat.font.italic();

        QString html = QStringLiteral("<span style=\"font-family:'%1'; font-size:%2pt; color:%3; font-weight:%4; font-style:%5;\">%6</span>")
            .arg(family)
            .arg(ptSize)
            .arg(colorHex)
            .arg(isBold ? QStringLiteral("bold") : QStringLiteral("normal"))
            .arg(isItalic ? QStringLiteral("italic") : QStringLiteral("normal"))
            .arg(trimmed.toHtmlEscaped());
        mimeData->setHtml(html);

        QJsonObject formatObj;
        formatObj[QStringLiteral("family")] = family;
        formatObj[QStringLiteral("pointSize")] = ptSize;
        formatObj[QStringLiteral("color")] = colorHex;
        formatObj[QStringLiteral("bold")] = isBold;
        formatObj[QStringLiteral("italic")] = isItalic;
        formatObj[QStringLiteral("sourceDocument")] = m_filePath;
        formatObj[QStringLiteral("pageIndex")] = m_activePageIndex;
        QJsonDocument doc(formatObj);
        mimeData->setData(QStringLiteral("application/x-bubez-text-format"), doc.toJson(QJsonDocument::Compact));

        QApplication::clipboard()->setMimeData(mimeData);
    }
}

void PdfPageWidget::selectAll()
{
    m_selectedIndices.clear();
    for (int i = 0; i < static_cast<int>(m_textBoxes.size()); ++i) {
        m_selectedIndices.push_back(i);
    }
    update();
    emit selectionChanged(hasSelection());
    if (hasSelection()) {
        captureSelectedTextFormat();
    }
}


int PdfPageWidget::findClosestBox(const QPoint &pt) const
{
    return PdfCanvasTools::findClosestTextBox(pt, m_textBoxes, m_scaleX, m_scaleY);
}

void PdfPageWidget::updateSelection(const QPoint &startPt, const QPoint &endPt)
{
    if ((endPt - startPt).manhattanLength() < 4) {
        if (!m_selectedIndices.empty()) {
            m_selectedIndices.clear();
            update();
            emit selectionChanged(false);
        }
        return;
    }

    int startIdx = findClosestBox(startPt);
    int endIdx = findClosestBox(endPt);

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
            update();
            emit selectionChanged(hasSelection());
        }
    }
}

