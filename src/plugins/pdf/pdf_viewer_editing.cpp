/**
 * @file pdf_viewer_editing.cpp
 * @brief Editing operations, saving, digital signature verification banner, annotations, and page export for PdfViewer.
 */

#include "pdf_viewer.h"
#include "pdf_acroform_controller.h"
#include "dialogs/frameless_dialog.h"
#include "pdf_document_ops.h"
#include "pdf_canvas_tools.h"
#include "theme_manager.h"
#include "pdf_signature_dialog.h"
#include "pdf_crypto_signature_dialog.h"
#include "pdf_watermark_dialog.h"
#include "pdf_page_organizer_dialog.h"
#include "pdf_merge_dialog.h"
#include "pdf_password_dialog.h"
#include "pdf_repair_dialog.h"
#include "pdf_image_extract_dialog.h"
#include <QStackedWidget>
#include <poppler/qt6/poppler-qt6.h>
#include <poppler/qt6/poppler-annotation.h>
#include <poppler/qt6/poppler-form.h>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QWheelEvent>
#include <QScrollBar>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QSpinBox>
#include <QProcess>
#include <QTimer>
#include <QDir>
#include <QFileInfo>
#include <QApplication>
#include <QClipboard>
#include <QToolTip>
#include <QStandardPaths>
#include <QTextStream>
#include <QFileDialog>
#include <QLineEdit>
#include <QTemporaryFile>
#include <QtGui/QPdfWriter>
#include <QFontDatabase>
#include <QPainter>
#include <QPageSize>
#include <QDateTime>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QDebug>
#include <cmath>


void PdfViewer::setModified(bool mod)
{
    if (m_isModified != mod) {
        m_isModified = mod;
        emit documentModified(m_isModified);
    }
}

void PdfViewer::flushPendingEdits()
{
    if (m_pageWidget) {
        m_pageWidget->commitActiveTransformBox();
        m_pageWidget->commitActiveFormField();
    }
}

bool PdfViewer::save()
{
    if (m_filePath.isEmpty() || !m_doc) return false;
    // Never overwrite a signed CAdES .p7m envelope with plain unsigned PDF bytes; prompt Save As .pdf instead
    if (m_filePath.endsWith(QStringLiteral(".p7m"), Qt::CaseInsensitive)) {
        QString suggestedPath = m_filePath;
        if (suggestedPath.endsWith(QStringLiteral(".p7m"), Qt::CaseInsensitive)) {
            suggestedPath.chop(4);
        }
        if (!suggestedPath.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
            suggestedPath += QStringLiteral(".pdf");
        }
        const QString targetPath = QFileDialog::getSaveFileName(
            window(), tr("Save PDF As"), suggestedPath, tr("PDF Files (*.pdf)"));
        if (targetPath.isEmpty()) {
            return false;
        }
        return saveAs(targetPath);
    }
    return saveAs(m_filePath);
}

bool PdfViewer::saveAs(const QString &targetPath)
{
    if (m_pageWidget) {
        m_pageWidget->commitActiveTransformBox();
        m_pageWidget->commitActiveFormField();
    }
    if (isPageGridOrganizerActive() && m_pageGridOrganizer && m_pageGridOrganizer->isModified()) {
        commitOrganizerChanges();
    }

    if (!m_doc || targetPath.isEmpty()) return false;

    int rot = m_rotationDegrees;
    bool ok = false;

    // If we have an active snapshot from page organizer / operations and no pending canvas rotation, copy snapshot directly
    if (!m_activeSnapshotPath.isEmpty() && QFile::exists(m_activeSnapshotPath) && rot == 0) {
        if (QFileInfo(m_activeSnapshotPath).canonicalFilePath() != QFileInfo(targetPath).canonicalFilePath()) {
            if (QFile::exists(targetPath)) {
                QFile::remove(targetPath);
            }
            ok = QFile::copy(m_activeSnapshotPath, targetPath);
        } else {
            ok = true;
        }
    }
    if (!ok) {
        ok = PdfDocumentOps::saveDocumentWithRotation(m_doc.get(), currentDocumentSourcePath(), targetPath, rot);
    }
    if (!ok) return false;

    int savedPage = m_currentPage;
    double savedZoom = m_zoomFactor;

    // Reload document cleanly from saved file while preserving any active password
    if (!m_activePassword.isEmpty()) {
        setNextLoadPassword(m_activePassword);
    }
    loadFile(targetPath);
    m_currentPage = savedPage;
    m_zoomFactor = savedZoom;
    m_rotationDegrees = rot;
    renderCurrentPage();

    setModified(false);
    return true;
}

bool PdfViewer::exportCurrentPage(const QString &format, const QString &outputPath, int dpi)
{
    if (m_pageWidget) {
        m_pageWidget->commitActiveTransformBox();
    }
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) return false;

    std::unique_ptr<Poppler::Page> page = m_doc->page(m_currentPage);
    if (!page) return false;

    return PdfDocumentOps::exportPage(page.get(), format, outputPath, dpi, m_rotationDegrees);
}

void PdfViewer::setEditMode(bool editMode)
{
    m_isEditMode = editMode;
    if (editMode) {
        m_zoomToolActive = false;
        if (m_scrollArea && m_scrollArea->viewport()) {
            m_scrollArea->viewport()->unsetCursor();
        }
    }
    if (m_pageWidget) {
        m_pageWidget->setEditMode(editMode);
    }
    if (!editMode) {
        exitContinuousToolMode();
    }
}

void PdfViewer::toggleStudioPanel()
{
}

void PdfViewer::openStudioPanel(int /*tabIndex*/)
{
}

void PdfViewer::closeStudioPanel()
{
}

bool PdfViewer::isStudioPanelVisible() const
{
    return false;
}

void PdfViewer::openTypewriterDialog()
{
    if (!m_isEditMode || !m_doc || !m_pageWidget) return;
    ensureEmbeddedFontsLoaded();
    m_pageWidget->startTypewriter(QString(), QFont(QStringLiteral("Sans Serif"), 12), Qt::black, false);
}

void PdfViewer::startHighlighter(const QColor &color, double opacity, bool isSpotlight)
{
    if (!m_isEditMode || !m_doc) return;
    m_pageWidget->setContinuousMode(true);
    m_pageWidget->startHighlighter(color, opacity, isSpotlight);
}

void PdfViewer::startShape(int shapeType, int strokeWidth, const QColor &strokeColor, const QColor &fillColor)
{
    if (!m_isEditMode || !m_doc) return;
    m_pageWidget->setContinuousMode(true);
    m_pageWidget->startShape(shapeType, strokeWidth, strokeColor, fillColor);
}

void PdfViewer::startWatermark(const QString &text, qreal angle, qreal opacity,
                               const QColor &color, const QPoint &initialPos, int style, int fontSize)
{
    if (!m_isEditMode || !m_doc || !m_pageWidget) return;
    m_pageWidget->setContinuousMode(true);
    m_pageWidget->startWatermark(text, angle, opacity, color, initialPos, style, fontSize);
}

void PdfViewer::updateSelectedStampProperties(const QString &text, const QColor &color, qreal angle, int style, int fontSize)
{
    if (!m_isEditMode || !m_pageWidget) return;
    m_pageWidget->updateSelectedStampProperties(text, color, angle, style, fontSize);
}

void PdfViewer::commitSelectedStampProperties()
{
}

void PdfViewer::exitContinuousToolMode()
{
    if (m_pageWidget) {
        m_pageWidget->commitActiveTransformBox();
        m_pageWidget->setContinuousMode(false);
        m_pageWidget->cancelActiveTool();
    }
}

void PdfViewer::openSignatureDialog()
{
    int sigPage = -1;
    const QRectF sigRect = PdfAcroFormController::firstSignatureFieldRect(m_doc.get(), m_currentPage, sigPage);
    openSignatureDialogAt(sigPage, sigRect);
}

void PdfViewer::openSignatureDialogAt(int pageIndex, const QRectF &normalizedRect)
{
    if (!m_isEditMode || !m_doc) {
        emit quickSignSessionEnded();
        return;
    }
    if (pageIndex >= 0 && pageIndex < m_pageCount) {
        goToPage(pageIndex);
    }
    PdfSignatureDialog dlg(window());
    if (dlg.exec() == QDialog::Accepted) {
        if (dlg.isCryptoSignatureRequested()) {
            openCryptoSignatureDialog(1);
        } else {
            QImage sigImg = dlg.signatureImage();
            if (!sigImg.isNull() && m_pageWidget) {
                m_isPlacingSignature = true;
                if (pageIndex >= 0 && !normalizedRect.isEmpty()) {
                    m_pageWidget->startSignatureInRect(sigImg, pageIndex, normalizedRect);
                } else {
                    m_pageWidget->startSignature(sigImg);
                }
            } else {
                emit quickSignSessionEnded();
            }
        }
    } else {
        emit quickSignSessionEnded();
    }
}

void PdfViewer::openCryptoSignatureDialog(int defaultTab)
{
    if (m_filePath.isEmpty()) {
        emit quickSignSessionEnded();
        return;
    }

    if (!m_signaturesVerified) {
        m_cachedSignatures = PdfCryptoSignatureDialog::verifyDocumentSignatures(m_filePath);
        m_signaturesVerified = true;
    }
    PdfCryptoSignatureDialog dlg(m_filePath, m_cachedSignatures, defaultTab, window());
    dlg.exec();

    QString signedPath = dlg.signedOutputPath();
    if (!signedPath.isEmpty() && QFile::exists(signedPath)) {
        if (m_fileOrganizedCallback) {
            m_fileOrganizedCallback(signedPath);
        } else {
            loadFile(signedPath);
        }
    } else {
        scheduleSignatureBannerVerification();
    }
    emit quickSignSessionEnded();
}

void PdfViewer::scheduleSignatureBannerVerification()
{
    if (m_sigBanner) {
        m_sigBanner->hide();
    }
    m_cachedSignatures.clear();
    m_signaturesVerified = false;
    const quint64 gen = ++m_sigVerifyGen;
    const QString targetPath = m_filePath;

    if (targetPath.isEmpty() || !QFile::exists(targetPath)) {
        return;
    }

    // Defer signature verification until after the first PDF page paints
    QTimer::singleShot(60, this, [this, gen, targetPath]() {
        if (gen != m_sigVerifyGen || m_filePath != targetPath || !m_doc) {
            return;
        }
        verifyAndRefreshSignatureBanner();
    });
}

void PdfViewer::verifyAndRefreshSignatureBanner()
{
    if (!m_sigBanner || m_filePath.isEmpty() || !QFile::exists(m_filePath)) {
        if (m_sigBanner) m_sigBanner->hide();
        return;
    }

    m_cachedSignatures = PdfCryptoSignatureDialog::verifyDocumentSignatures(m_filePath);
    m_signaturesVerified = true;
    const QList<PdfDigitalSignatureInfo> &sigs = m_cachedSignatures;
    if (sigs.isEmpty()) {
        m_sigBanner->hide();
        return;
    }

    bool allIntegrityValid = true;
    bool allCertValid = true;
    QStringList signers;
    for (const auto &s : sigs) {
        if (!s.isSignatureValid) allIntegrityValid = false;
        if (!s.isCertTrusted) allCertValid = false;
        if (!s.signerName.isEmpty() && !signers.contains(s.signerName)) {
            signers.append(s.signerName);
        }
    }

    QString signerText = signers.isEmpty() ? tr("Unknown Signer") : signers.join(QStringLiteral(", "));
    QString formatBadge = sigs.first().signatureType.contains(QStringLiteral("CAdES"), Qt::CaseInsensitive)
                          ? QStringLiteral("CAdES (.p7m)")
                          : QStringLiteral("PAdES (PDF)");

    if (!allIntegrityValid) {
        m_sigBanner->setStyleSheet(QStringLiteral(
            "QWidget { background-color: #7F1D1D; border-bottom: 1px solid #EF4444; }"
            "QLabel { color: #FEF2F2; font-size: 12px; border: none; background: transparent; }"
            "QPushButton { background-color: rgba(255,255,255,0.15); color: #FFFFFF; border: 1px solid rgba(255,255,255,0.3); border-radius: 5px; padding: 3px 10px; font-weight: 600; font-size: 11px; }"
            "QPushButton:hover { background-color: rgba(255,255,255,0.25); }"));
        m_lblSigBannerText->setText(
            tr("⚠️ <b>INVALID DIGITAL SIGNATURE (%1)</b> — Document integrity check failed! Signed by: <b>%2</b>")
                .arg(formatBadge, signerText.toHtmlEscaped()));
    } else if (allCertValid) {
        m_sigBanner->setStyleSheet(QStringLiteral(
            "QWidget { background-color: #064E3B; border-bottom: 1px solid #10B981; }"
            "QLabel { color: #ECFDF5; font-size: 12px; border: none; background: transparent; }"
            "QPushButton { background-color: rgba(255,255,255,0.15); color: #FFFFFF; border: 1px solid rgba(255,255,255,0.3); border-radius: 5px; padding: 3px 10px; font-weight: 600; font-size: 11px; }"
            "QPushButton:hover { background-color: rgba(255,255,255,0.25); }"));
        m_lblSigBannerText->setText(
            tr("🛡️ <b>Digitally Signed & Verified (%1)</b> — Signed by: <b>%2</b> (%n signature(s))", "", sigs.size())
                .arg(formatBadge, signerText.toHtmlEscaped()));
    } else {
        m_sigBanner->setStyleSheet(QStringLiteral(
            "QWidget { background-color: #1E3A8A; border-bottom: 1px solid #3B82F6; }"
            "QLabel { color: #EFF6FF; font-size: 12px; border: none; background: transparent; }"
            "QPushButton { background-color: rgba(255,255,255,0.15); color: #FFFFFF; border: 1px solid rgba(255,255,255,0.3); border-radius: 5px; padding: 3px 10px; font-weight: 600; font-size: 11px; }"
            "QPushButton:hover { background-color: rgba(255,255,255,0.25); }"));
        m_lblSigBannerText->setText(
            tr("🔐 <b>Digitally Signed (%1 — Integrity Valid)</b> — Signed by: <b>%2</b> (Self-Signed / Unverified CA)")
                .arg(formatBadge, signerText.toHtmlEscaped()));
    }

    m_sigBanner->show();
}

void PdfViewer::openWatermarkDialog()
{
    if (!m_isEditMode || !m_doc || !m_pageWidget) return;
    PdfWatermarkDialog dlg(window());
    if (dlg.exec() == QDialog::Accepted) {
        m_pageWidget->setContinuousMode(true);
        m_pageWidget->startWatermark(dlg.watermarkText(), dlg.angle(), dlg.opacity(), dlg.color(), QPoint(), dlg.style());
    }
}

void PdfViewer::openShapeDialog()
{
    if (!m_isEditMode || !m_doc || !m_pageWidget) return;
    m_pageWidget->setContinuousMode(true);
    m_pageWidget->startShape(0, 2, QColor(QStringLiteral("#EF4444")), Qt::transparent);
}

void PdfViewer::startSnapshot()
{
    if (!m_doc) return;
    m_pageWidget->startSnapshot();
}

void PdfViewer::startRedaction(const QColor &color, bool permanent)
{
    if (!m_isEditMode || !m_doc) return;
    if (m_pageWidget) {
        m_pageWidget->setContinuousMode(true);
        m_pageWidget->startRedaction(color, permanent);
    }
}

void PdfViewer::onAddStampAnnotationsForPage(int pageIndex, const QList<QPair<QImage, QRectF>> &stamps)
{
    if (!m_isEditMode || !m_doc || pageIndex < 0 || pageIndex >= m_pageCount || stamps.isEmpty()) return;

    std::unique_ptr<Poppler::Page> page = m_doc->page(pageIndex);
    if (!page) return;

    pushUndoState(tr("Stamp / Shape"));

    int rot = (m_rotationDegrees % 360 + 360) % 360;
    if (page->orientation() == Poppler::Page::Landscape) rot = (rot + 90) % 360;
    else if (page->orientation() == Poppler::Page::UpsideDown) rot = (rot + 180) % 360;
    else if (page->orientation() == Poppler::Page::Seascape) rot = (rot + 270) % 360;

    constexpr int MaxStampDim = 4096;
    for (const auto &pair : stamps) {
        if (pair.first.isNull() || !pair.second.isValid()) continue;
        QImage stampImg = pair.first;
        if (stampImg.width() > MaxStampDim || stampImg.height() > MaxStampDim) {
            stampImg = stampImg.scaled(MaxStampDim, MaxStampDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }

        auto xform = PdfCanvasTools::transformForPoppler(pair.second, stampImg, rot);
        auto *stamp = new Poppler::StampAnnotation();
        stamp->setStampCustomImage(xform.image);
        stamp->setBoundary(xform.boundary);
        page->addAnnotation(stamp);
        delete stamp;
    }

    setModified(true);
    if (m_pageWidget) {
        m_pageWidget->invalidatePages();
    }
    renderCurrentPage(0, true);
}

void PdfViewer::onAddStampAnnotations(const QList<QPair<QImage, QRectF>> &stamps)
{
    int pageIdx = (m_pageWidget && m_pageWidget->activePage() >= 0) ? m_pageWidget->activePage() : m_currentPage;
    onAddStampAnnotationsForPage(pageIdx, stamps);
}

void PdfViewer::onAddStampAnnotation(const QImage &image, const QRectF &normalizedRect)
{
    onAddStampAnnotations({{image, normalizedRect}});
}

void PdfViewer::onAddTextAnnotation(const QString &text, const QFont &font, const QColor &color,
                                    const QRectF &normalizedRect, bool whiteout, const QImage &bgImage,
                                    const QRectF &bgNormalizedRect)
{
    int pageIdx = (m_pageWidget && m_pageWidget->activePage() >= 0) ? m_pageWidget->activePage() : m_currentPage;
    if (!m_isEditMode || !m_doc || pageIdx < 0 || pageIdx >= m_pageCount || text.isEmpty()) return;

    std::unique_ptr<Poppler::Page> page = m_doc->page(pageIdx);
    if (!page) return;

    pushUndoState(tr("Text Edit"));

    // 1. If background image provided or whiteout requested, place stamp underneath
    QRectF bgRect = (bgNormalizedRect.isValid() && !bgNormalizedRect.isEmpty()) ? bgNormalizedRect : normalizedRect;
    if (!bgImage.isNull()) {
        auto *bgStamp = new Poppler::StampAnnotation();
        bgStamp->setStampCustomImage(bgImage);
        bgStamp->setBoundary(bgRect);
        page->addAnnotation(bgStamp);
        delete bgStamp;
    } else if (whiteout) {
        QImage whiteImg(16, 16, QImage::Format_RGB32);
        whiteImg.fill(Qt::white);
        auto *whiteStamp = new Poppler::StampAnnotation();
        whiteStamp->setStampCustomImage(whiteImg);
        whiteStamp->setBoundary(bgRect);
        page->addAnnotation(whiteStamp);
        delete whiteStamp;
    }

    // Create native vector FreeText / TypeWriter annotation without any border box
    auto *ann = new Poppler::TextAnnotation(Poppler::TextAnnotation::InPlace);
    ann->setInplaceIntent(Poppler::TextAnnotation::TypeWriter);
    ann->setInplaceAlign(Poppler::TextAnnotation::InplaceAlignLeft);
    ann->setContents(text);

    QFont annotFont = font;
    if (annotFont.bold() && annotFont.italic()) {
        annotFont.setStyleName(QStringLiteral("Bold Italic"));
    } else if (annotFont.bold()) {
        annotFont.setStyleName(QStringLiteral("Bold"));
    } else if (annotFont.italic()) {
        annotFont.setStyleName(QStringLiteral("Italic"));
    }

    ann->setTextFont(annotFont);
    ann->setTextColor(color);
    ann->setFlags(Poppler::Annotation::FixedRotation);

    QRectF textBoundary = normalizedRect;
    if (page) {
        QSizeF pagePt = page->pageSizeF();
        if (pagePt.width() > 0 && pagePt.height() > 0) {
            QFontMetricsF fm(annotFont);
            double fontPt = annotFont.pointSizeF() > 0.0 ? annotFont.pointSizeF() : annotFont.pointSize();
            if (fontPt <= 0.0) fontPt = 12.0;

            const QStringList lines = text.split(QLatin1Char('\n'));
            double maxLineWPt = 0.0;
            for (const QString &line : lines) {
                maxLineWPt = std::max(maxLineWPt, fm.horizontalAdvance(line));
            }
            double neededHPt = std::max(textBoundary.height() * pagePt.height(),
                                        static_cast<double>(lines.size()) * fm.lineSpacing());

            double bufferWPt = std::max(24.0, fontPt * 1.5);
            double bufferHPt = std::max(12.0, fontPt * 0.8);

            double currentWPt = textBoundary.width() * pagePt.width();
            double targetWPt = std::max(currentWPt, maxLineWPt) + bufferWPt;
            double targetHPt = neededHPt + bufferHPt;

            textBoundary.setWidth(std::min(1.0 - textBoundary.x(), targetWPt / pagePt.width()));
            textBoundary.setHeight(std::min(1.0 - textBoundary.y(), targetHPt / pagePt.height()));
        }
    }
    ann->setBoundary(textBoundary);

    // Ensure zero border stroke around the text
    Poppler::Annotation::Style annotStyle = ann->style();
    annotStyle.setWidth(0.0);
    annotStyle.setColor(QColor(0, 0, 0, 0));
    ann->setStyle(annotStyle);

    page->addAnnotation(ann);
    delete ann;

    setModified(true);
    if (m_pageWidget) {
        m_pageWidget->invalidatePages();
    }
    renderCurrentPage(0, true);
}

void PdfViewer::onEraseOriginalText(int pageIndex, const QRectF &pointRect, const QRectF &normalizedRect)
{
    int pageIdx = (pageIndex >= 0) ? pageIndex : ((m_pageWidget && m_pageWidget->activePage() >= 0) ? m_pageWidget->activePage() : m_currentPage);
    if (!m_isEditMode || !m_doc || pageIdx < 0 || pageIdx >= m_pageCount) return;

    std::unique_ptr<Poppler::Page> page = m_doc->page(pageIdx);
    if (!page) return;

    // 1. Check if the text being erased is an existing FreeText / TypeWriter annotation or Stamp annotation
    auto annots = page->annotations();
    Poppler::Annotation *matchedAnn = nullptr;
    for (auto &ann : annots) {
        if (ann && (ann->subType() == Poppler::Annotation::AText || ann->subType() == Poppler::Annotation::AStamp)) {
            QRectF b = ann->boundary();
            bool intersects = b.intersects(normalizedRect);
            bool containsCenter = b.contains(normalizedRect.center()) || normalizedRect.contains(b.center());
            double dx = b.center().x() - normalizedRect.center().x();
            double dy = b.center().y() - normalizedRect.center().y();
            double dist = std::sqrt(dx * dx + dy * dy);
            if (containsCenter || (intersects && dist < 0.20) || dist < 0.08) {
                matchedAnn = ann.get();
                break;
            }
        }
    }

    if (matchedAnn) {
        pushUndoState(tr("Remove Text"));
        for (auto &ann : annots) {
            if (ann.get() == matchedAnn) {
                auto rawAnn = ann.release();
                page->removeAnnotation(rawAnn);
                break;
            }
        }
        setModified(true);
        if (m_pageWidget) {
            m_pageWidget->invalidatePages();
        }
        renderCurrentPage(0, true);
        return;
    }

    // 2. If it is static vector text in the PDF stream, perform clean vector redaction
    // which removes the text glyphs while leaving background graphics, grids, and images 100% intact!
    QString srcPath = m_activeSnapshotPath;
    if (srcPath.isEmpty() || !QFile::exists(srcPath)) {
        srcPath = m_filePath;
    }
    if (!srcPath.isEmpty() && QFile::exists(srcPath)) {
        // Ensure any unsaved in-memory annotation changes are converted to snapshot first
        QString tempConvPath;
        QTemporaryFile tempFile(QDir::tempPath() + "/bubez_pre_redact_XXXXXX.pdf");
        tempFile.setAutoRemove(false);
        if (tempFile.open()) {
            QString tempPath = tempFile.fileName();
            tempFile.close();
            QFile::remove(tempPath);

            std::unique_ptr<Poppler::PDFConverter> conv = m_doc->pdfConverter();
            bool convOk = false;
            if (conv) {
                conv->setPDFOptions(Poppler::PDFConverter::WithChanges);
                conv->setOutputFileName(tempPath);
                convOk = conv->convert();
            }
            if (convOk && QFile::exists(tempPath)) {
                srcPath = tempPath;
                tempConvPath = tempPath;
            }
        }

        QString outRedacted;
        QString errorMsg;
        bool redactedOk = PdfDocumentOps::removeVectorTextFromPage(srcPath, pageIdx, pointRect, outRedacted, errorMsg);
        if (!tempConvPath.isEmpty()) {
            QFile::remove(tempConvPath);
        }
        if (redactedOk) {
            pushUndoState(tr("Move Text"));

            if (!m_activeSnapshotPath.isEmpty() && QFile::exists(m_activeSnapshotPath) &&
                !m_undoStack.contains(m_activeSnapshotPath) && !m_redoStack.contains(m_activeSnapshotPath)) {
                QString toRemove = m_activeSnapshotPath;
                resetDocument();
                QFile::remove(toRemove);
            } else {
                resetDocument();
            }

            m_activeSnapshotPath = outRedacted;
            m_doc = Poppler::Document::load(m_activeSnapshotPath);
            if (m_doc && !m_doc->isLocked()) {
                m_doc->setRenderHint(Poppler::Document::Antialiasing, true);
                m_doc->setRenderHint(Poppler::Document::TextAntialiasing, true);
                m_doc->setRenderHint(Poppler::Document::ThinLineSolid, true);
                loadEmbeddedFonts();
                if (m_pageWidget) {
                    m_pageWidget->setFilePath(m_activeSnapshotPath);
                }
                renderCurrentPage(0, true);
                setModified(true);
            }
        }
    }
}

void PdfViewer::updateTextBgProperties(PdfTextBgMode mode, const QColor &color)
{
    if (m_pageWidget) {
        m_pageWidget->updateTextBgProperties(mode, color);
    }
}

void PdfViewer::commitInPlaceTextEdit()
{
    if (m_pageWidget) {
        m_pageWidget->commitInPlaceTextEdit();
    }
}

void PdfViewer::setInsertedImageScale(int percent)
{
    if (m_pageWidget) {
        m_pageWidget->setInsertedImageScale(percent);
    }
}

void PdfViewer::fitInsertedImageToPage()
{
    if (m_pageWidget) {
        m_pageWidget->fitInsertedImageToPage();
    }
}

void PdfViewer::smartFitInsertedImage()
{
    if (m_pageWidget) {
        m_pageWidget->smartFitInsertedImage();
    }
}

void PdfViewer::ocrInsertedImage()
{
    if (m_pageWidget) {
        m_pageWidget->ocrInsertedImage();
    }
}

void PdfViewer::commitInsertedImage()
{
    if (m_pageWidget) {
        m_pageWidget->commitActiveTransformBox();
    }
}

void PdfViewer::onSnapshotAreaSelected(const QRectF &pointRect)
{
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) return;

    std::unique_ptr<Poppler::Page> page = m_doc->page(m_currentPage);
    if (!page) return;

    // Convert 72 DPI point coordinates to 200 DPI pixel coordinates for fast, high-res capture
    double scale = 200.0 / 72.0;
    int x = qRound(pointRect.x() * scale);
    int y = qRound(pointRect.y() * scale);
    int w = qRound(pointRect.width() * scale);
    int h = qRound(pointRect.height() * scale);

    if (w <= 0 || h <= 0) return;

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    QImage snapImg = page->renderToImage(200.0, 200.0, x, y, w, h, r);
    if (!snapImg.isNull()) {
        QApplication::clipboard()->setImage(snapImg);
        QToolTip::showText(QCursor::pos(), tr("📸 Snapshot copied to clipboard at 200 DPI (%1 × %2 px)").arg(w).arg(h));
    }
}

void PdfViewer::onCopyAreaRequested(const QRectF &pointRect)
{
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) return;

    std::unique_ptr<Poppler::Page> page = m_doc->page(m_currentPage);
    if (!page) return;

    // Convert 72 DPI point coordinates to 300 DPI pixel coordinates
    double scale = 300.0 / 72.0;
    int x = qRound(pointRect.x() * scale);
    int y = qRound(pointRect.y() * scale);
    int w = qRound(pointRect.width() * scale);
    int h = qRound(pointRect.height() * scale);

    if (w <= 0 || h <= 0) return;

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    QImage snapImg = page->renderToImage(300.0, 300.0, x, y, w, h, r);
    if (!snapImg.isNull()) {
        QApplication::clipboard()->setImage(snapImg);
        QToolTip::showText(QCursor::pos(), tr("🖼️ Area copied to clipboard at 300 DPI (%1 × %2 px)").arg(w).arg(h));
    }
}

void PdfViewer::onOcrAreaRequested(const QRectF &pointRect)
{
    int pageIdx = (m_pageWidget && m_pageWidget->activePage() >= 0) ? m_pageWidget->activePage() : m_currentPage;
    if (!m_doc || pageIdx < 0 || pageIdx >= m_pageCount) return;

    std::unique_ptr<Poppler::Page> page = m_doc->page(pageIdx);
    if (!page) return;

    // Render area at 300 DPI for crisp OCR recognition
    double scale = 300.0 / 72.0;
    int x = qRound(pointRect.x() * scale);
    int y = qRound(pointRect.y() * scale);
    int w = qRound(pointRect.width() * scale);
    int h = qRound(pointRect.height() * scale);

    if (w <= 0 || h <= 0) return;

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    QImage snippetImg = page->renderToImage(300.0, 300.0, x, y, w, h, r);
    if (!snippetImg.isNull()) {
        emit scanSnippetRequested(snippetImg);
    }
}

void PdfViewer::onScanAreaRequested(const QRectF &pointRect)
{
    onOcrAreaRequested(pointRect);
}

void PdfViewer::onCutAreaRequested(const QRectF &pointRect)
{
    if (!m_isEditMode || !m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) return;

    std::unique_ptr<Poppler::Page> page = m_doc->page(m_currentPage);
    if (!page) return;

    // 1. Copy area to clipboard at 200 DPI
    onCopyAreaRequested(pointRect);

    // 2. Erase the cut area cleanly via vector redaction or annotation removal without stamping opaque white
    QSizeF pageSizePt = page->pageSizeF();
    if (pageSizePt.width() > 0 && pageSizePt.height() > 0) {
        QRectF normRect(pointRect.x() / pageSizePt.width(),
                        pointRect.y() / pageSizePt.height(),
                        pointRect.width() / pageSizePt.width(),
                        pointRect.height() / pageSizePt.height());

        onEraseOriginalText(m_currentPage, pointRect, normRect);
        QToolTip::showText(QCursor::pos(), tr("✂️ Area cut. Press Ctrl+Z to undo anytime."));
    }
}

void PdfViewer::openInsertImageDialog()
{
    if (!m_isEditMode || !m_doc) return;

    QString startDir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (startDir.isEmpty() || !QDir(startDir).exists()) {
        const QString candidate = QDir::homePath() + "/Immagini";
        startDir = QDir(candidate).exists() ? candidate : QDir::homePath();
    }

    QString filePath = QFileDialog::getOpenFileName(
        this,
        tr("Select Image to Insert"),
        startDir,
        tr("Images (*.png *.jpg *.jpeg *.webp *.bmp *.svg *.tiff);;All Files (*)")
    );
    if (filePath.isEmpty()) return;

    QImage img(filePath);
    if (!img.isNull() && m_pageWidget) {
        m_pageWidget->startInsertImage(img);
    }
}

bool PdfViewer::insertBlankPage(int afterPageIndex)
{
    if (!m_isEditMode || m_filePath.isEmpty()) return false;
    QString srcPath = currentDocumentSourcePath();
    if (!QFile::exists(srcPath)) return false;

    pushUndoState(tr("Insert Blank Page"));

    int targetIndex = (afterPageIndex >= 0) ? afterPageIndex : m_currentPage;
    QString outPath;
    QString errorMsg;
    bool ok = PdfDocumentOps::insertBlankPage(srcPath, m_pageCount, targetIndex, outPath, errorMsg, m_activePassword);
    if (!ok) {
        if (!errorMsg.isEmpty()) {
            FramelessDialog::showMessage(window(), tr("QPDF Required"), errorMsg, FramelessDialog::MessageSeverity::Warning);
        }
        return false;
    }

    // Atomically load new document without touching user's source file on disk
    const int newTargetPage = targetIndex + 1;
    if (!restoreSnapshotFile(outPath, newTargetPage, false)) {
        return false;
    }
    setModified(true);
    return true;
}

bool PdfViewer::deleteCurrentPage()
{
    if (!m_isEditMode || m_filePath.isEmpty()) return false;
    if (m_pageCount <= 1) {
        FramelessDialog::showMessage(window(), tr("Cannot Delete Page"), tr("Cannot delete the only page in the document."), FramelessDialog::MessageSeverity::Warning);
        return false;
    }

    if (!FramelessDialog::askConfirmation(window(), tr("Delete Page"),
                                          tr("Are you sure you want to delete page %1?").arg(m_currentPage + 1),
                                          QString(), QString(), true)) {
        return false;
    }

    QString srcPath = currentDocumentSourcePath();
    if (!QFile::exists(srcPath)) return false;

    pushUndoState(tr("Delete Page"));

    QString outPath;
    QString errorMsg;
    bool ok = PdfDocumentOps::deletePage(srcPath, m_pageCount, m_currentPage, outPath, errorMsg, m_activePassword);
    if (!ok) {
        if (!errorMsg.isEmpty()) {
            FramelessDialog::showMessage(window(), tr("QPDF Required"), errorMsg, FramelessDialog::MessageSeverity::Warning);
        }
        return false;
    }

    const int newTargetPage = std::max(0, std::min(m_currentPage, m_pageCount - 2));
    if (!restoreSnapshotFile(outPath, newTargetPage, false)) {
        return false;
    }
    setModified(true);
    return true;
}

void PdfViewer::startDirectTypewriter(const QFont &font, const QColor &color, bool whiteout)
{
    if (m_pageWidget) {
        m_pageWidget->setContinuousMode(true);
        m_pageWidget->updateTypewriterProperties(font, color, whiteout);
        m_pageWidget->setToolMode(PdfToolMode::Typewriter);
    }
}

void PdfViewer::updateTypewriterProperties(const QFont &font, const QColor &color, bool whiteout)
{
    if (m_pageWidget) {
        m_pageWidget->updateTypewriterProperties(font, color, whiteout);
    }
}

void PdfViewer::updateShapeProperties(int strokeWidth, const QColor &strokeColor, const QColor &fillColor)
{
    if (m_pageWidget) {
        m_pageWidget->updateShapeProperties(strokeWidth, strokeColor, fillColor);
    }
}

bool PdfViewer::saveCurrentPageAsPdf(const QString &targetPath, QString *errorMessage)
{
    QString srcPath = currentDocumentSourcePath();
    if (srcPath.isEmpty() || !QFile::exists(srcPath)) {
        if (errorMessage) *errorMessage = tr("Document source file is missing.");
        return false;
    }

    // If document is modified with in-memory annotations/edits, save changes to a temporary working file first
    QString workingFile = srcPath;
    QTemporaryFile tempDoc(QDir::tempPath() + "/bubez_extract_work_XXXXXX.pdf");
    tempDoc.setAutoRemove(false);
    if (isModified() && tempDoc.open()) {
        QString tempPath = tempDoc.fileName();
        tempDoc.close();
        if (saveAs(tempPath)) {
            workingFile = tempPath;
        }
    }

    QString err;
    const QString extractPassword = (workingFile == srcPath) ? m_activePassword : QString();
    bool ok = PdfDocumentOps::extractSinglePageToPdf(workingFile, currentPage(), targetPath, err, extractPassword);
    if (workingFile != srcPath) {
        QFile::remove(workingFile);
    }
    if (!ok && errorMessage) {
        *errorMessage = err;
    }
    return ok;
}

void PdfViewer::onFormFieldModified()
{
    if (!m_isEditMode) return;
    // Invalidate any stale page-organizer snapshot so saveAs() writes Poppler WithChanges
    m_activeSnapshotPath.clear();
    setModified(true);
}


void PdfViewer::replaceSelectedText(const QString &text, const QFont &font, const QColor &color, bool whiteout)
{
    if (m_pageWidget) {
        pushUndoState(tr("Edit Text"));
        m_pageWidget->replaceSelectedText(text, font, color, whiteout);
        setModified(true);
    }
}

void PdfViewer::updateHighlighterProperties(const QColor &color, double opacity)
{
    if (m_pageWidget) {
        m_pageWidget->updateHighlighterProperties(color, opacity);
    }
}

QList<QPair<QString, QString>> PdfViewer::documentInfoFields() const
{
    return PdfDocumentOps::collectDocumentMetadata(m_doc.get(), m_currentPage, m_pageCount);
}

void PdfViewer::showDocumentInfo()
{
    if (m_showInfoCallback) {
        m_showInfoCallback();
    }
}


