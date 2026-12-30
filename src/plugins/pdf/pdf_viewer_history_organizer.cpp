/**
 * @file pdf_viewer_history_organizer.cpp
 * @brief Undo/Redo snapshot stacks, history timeline, page grid organizer, and PDF utility dialogs for PdfViewer.
 */

#include "pdf_viewer.h"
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


QString PdfViewer::currentDocumentSourcePath() const
{
    if (!m_activeSnapshotPath.isEmpty() && QFile::exists(m_activeSnapshotPath)) {
        return m_activeSnapshotPath;
    }
    if (!m_extractedP7mTempPath.isEmpty() && QFile::exists(m_extractedP7mTempPath)) {
        return m_extractedP7mTempPath;
    }
    return m_filePath;
}

void PdfViewer::clearUndoRedoStacks()
{
    for (const QString &path : m_undoStack) {
        if (QFile::exists(path)) {
            QFile::remove(path);
        }
    }
    m_undoStack.clear();

    for (const QString &path : m_redoStack) {
        if (QFile::exists(path)) {
            QFile::remove(path);
        }
    }
    m_redoStack.clear();

    m_historySteps.clear();
    m_historyCurrentIndex = 0;

    if (!m_activeSnapshotPath.isEmpty() && QFile::exists(m_activeSnapshotPath)) {
        resetDocument();
        QFile::remove(m_activeSnapshotPath);
        m_activeSnapshotPath.clear();
    }
    emit historyChanged();
}

QPixmap PdfViewer::captureCurrentPageThumbnail() const
{
    const qreal dpr = qMax(1.0, devicePixelRatioF());
    const QSize physTarget(qRound(300 * dpr), qRound(360 * dpr));

    if (m_pageWidget) {
        QPixmap pm = m_pageWidget->pixmap();
        if (!pm.isNull()) {
            QPixmap scaled = pm.scaled(physTarget, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            scaled.setDevicePixelRatio(dpr);
            return scaled;
        }
    }
    if (m_doc && m_currentPage >= 0 && m_currentPage < m_pageCount) {
        std::unique_ptr<Poppler::Page> p = m_doc->page(m_currentPage);
        if (p) {
            const double renderDpi = 110.0 * dpr;
            QImage img = p->renderToImage(renderDpi, renderDpi);
            if (!img.isNull()) {
                QPixmap scaled = QPixmap::fromImage(img).scaled(physTarget, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                scaled.setDevicePixelRatio(dpr);
                return scaled;
            }
        }
    }
    return QPixmap();
}

void PdfViewer::pushUndoState(const QString &description)
{
    if (!m_doc) return;

    // Create a temporary snapshot of the current PDF document state
    QTemporaryFile tempFile(QDir::tempPath() + "/bubez_undo_XXXXXX.pdf");
    tempFile.setAutoRemove(false);
    if (!tempFile.open()) return;
    QString snapshotPath = tempFile.fileName();
    tempFile.close();
    QFile::remove(snapshotPath);

    bool saved = false;
    // Fast path: if this is the very first modification on a pristine document, copy its underlying PDF (never raw .p7m bytes)
    const QString baseSourcePath = (!m_extractedP7mTempPath.isEmpty() && QFile::exists(m_extractedP7mTempPath))
                                       ? m_extractedP7mTempPath
                                       : m_filePath;
    if (m_undoStack.isEmpty() && m_activeSnapshotPath.isEmpty() && !m_isModified && !baseSourcePath.isEmpty() && QFile::exists(baseSourcePath)) {
        saved = QFile::copy(baseSourcePath, snapshotPath);
    }
    if (!saved) {
        std::unique_ptr<Poppler::PDFConverter> conv = m_doc->pdfConverter();
        if (conv) {
            conv->setPDFOptions(Poppler::PDFConverter::WithChanges);
            conv->setOutputFileName(snapshotPath);
            saved = conv->convert();
        }
    }
    if (!saved) {
        if (QFile::exists(snapshotPath)) QFile::remove(snapshotPath);
        return;
    }

    // Capture baseline snapshot if this is the first edit
    if (m_historySteps.isEmpty()) {
        PdfHistoryStep initStep;
        initStep.index = 0;
        initStep.snapshotPath = snapshotPath;
        initStep.description = tr("Original Document");
        initStep.timestamp = QDateTime::currentDateTime();
        initStep.thumbnail = captureCurrentPageThumbnail();
        initStep.pageIndex = m_currentPage;
        initStep.scrollX = (m_scrollArea && m_scrollArea->horizontalScrollBar()) ? m_scrollArea->horizontalScrollBar()->value() : 0;
        initStep.scrollY = (m_scrollArea && m_scrollArea->verticalScrollBar()) ? m_scrollArea->verticalScrollBar()->value() : 0;
        initStep.isCurrent = false;
        m_historySteps.append(initStep);
        m_historyCurrentIndex = 0;
    }

    // Clear redo stack on new action and purge its temp files
    for (const QString &path : m_redoStack) {
        if (QFile::exists(path)) {
            QFile::remove(path);
        }
    }
    m_redoStack.clear();

    // If new action happens after some undos, truncate future history steps
    while (m_historySteps.size() > m_historyCurrentIndex + 1) {
        QString oldSnap = m_historySteps.last().snapshotPath;
        if (QFile::exists(oldSnap) && oldSnap != snapshotPath && !m_undoStack.contains(oldSnap)) {
            QFile::remove(oldSnap);
        }
        m_historySteps.removeLast();
    }

    PdfHistoryStep step;
    step.index = m_historySteps.size();
    step.snapshotPath = snapshotPath;
    step.description = description.isEmpty() ? tr("Document Edit") : description;
    step.timestamp = QDateTime::currentDateTime();
    step.thumbnail = captureCurrentPageThumbnail();
    step.pageIndex = m_currentPage;
    step.scrollX = (m_scrollArea && m_scrollArea->horizontalScrollBar()) ? m_scrollArea->horizontalScrollBar()->value() : 0;
    step.scrollY = (m_scrollArea && m_scrollArea->verticalScrollBar()) ? m_scrollArea->verticalScrollBar()->value() : 0;
    step.isCurrent = true;

    for (auto &hs : m_historySteps) {
        hs.isCurrent = false;
    }
    m_historySteps.append(step);
    m_historyCurrentIndex = m_historySteps.size() - 1;

    m_undoStack.append(snapshotPath);
    while (m_undoStack.size() > MAX_UNDO_STACK_SIZE) {
        QString oldest = m_undoStack.takeFirst();
        if (QFile::exists(oldest)) {
            QFile::remove(oldest);
        }
    }
    m_isModified = true;
    emit documentModified(true);
    emit historyChanged();
}

QList<PdfHistoryStep> PdfViewer::historySteps() const
{
    QList<PdfHistoryStep> steps = m_historySteps;
    for (int i = 0; i < steps.size(); ++i) {
        steps[i].isCurrent = (i == m_historyCurrentIndex);
    }
    return steps;
}

void PdfViewer::restoreHistoryStep(int index)
{
    if (index < 0 || index >= m_historySteps.size() || index == m_historyCurrentIndex) return;

    int stepsToMove = index - m_historyCurrentIndex;
    if (stepsToMove < 0) {
        for (int i = 0; i < -stepsToMove; ++i) {
            undo();
        }
    } else {
        for (int i = 0; i < stepsToMove; ++i) {
            redo();
        }
    }
    m_historyCurrentIndex = index;
    emit historyChanged();
}

bool PdfViewer::canUndo() const
{
    if (m_pageWidget) {
        if (m_pageWidget->transformBox() && m_pageWidget->transformBox()->isVisible()) {
            return true;
        }
        if (m_pageWidget->hasAreaSelection()) {
            return true;
        }
    }
    return !m_undoStack.isEmpty();
}

bool PdfViewer::canRedo() const
{
    return !m_redoStack.isEmpty();
}

bool PdfViewer::restoreSnapshotFile(const QString &snapshotPath, int overrideTargetPage, bool preserveScroll)
{
    if (snapshotPath.isEmpty() || !QFile::exists(snapshotPath)) {
        return false;
    }

    const int savedPage = (overrideTargetPage >= 0) ? overrideTargetPage : m_currentPage;
    const double savedZoom = m_zoomFactor;
    const int savedRot = m_rotationDegrees;
    const int savedScrollX = (preserveScroll && m_scrollArea && m_scrollArea->horizontalScrollBar()) ? m_scrollArea->horizontalScrollBar()->value() : 0;
    int savedScrollY = (preserveScroll && m_scrollArea && m_scrollArea->verticalScrollBar()) ? m_scrollArea->verticalScrollBar()->value() : 0;

    // Block scrollbar signals while resetting document to prevent jumping to page 0
    std::unique_ptr<QSignalBlocker> blockV;
    std::unique_ptr<QSignalBlocker> blockH;
    if (preserveScroll && m_scrollArea) {
        if (m_scrollArea->verticalScrollBar()) blockV = std::make_unique<QSignalBlocker>(m_scrollArea->verticalScrollBar());
        if (m_scrollArea->horizontalScrollBar()) blockH = std::make_unique<QSignalBlocker>(m_scrollArea->horizontalScrollBar());
    }

    // Release current active snapshot if not referenced in undo/redo stacks
    if (!m_activeSnapshotPath.isEmpty() && QFile::exists(m_activeSnapshotPath) &&
        !m_undoStack.contains(m_activeSnapshotPath) && !m_redoStack.contains(m_activeSnapshotPath)) {
        const QString toRemove = m_activeSnapshotPath;
        resetDocument();
        QFile::remove(toRemove);
    } else {
        resetDocument();
    }

    m_activeSnapshotPath = snapshotPath;
    m_doc = Poppler::Document::load(m_activeSnapshotPath);
    if (m_doc && m_doc->isLocked() && !m_activePassword.isEmpty()) {
        const QByteArray pwdUtf8 = m_activePassword.toUtf8();
        if (m_doc->unlock(pwdUtf8, pwdUtf8) && m_doc->isLocked()) {
            const QByteArray pwdLatin1 = m_activePassword.toLatin1();
            if (pwdLatin1 != pwdUtf8) {
                m_doc->unlock(pwdLatin1, pwdLatin1);
            }
        }
    }
    if (!m_doc || m_doc->isLocked()) {
        resetDocument();
        return false;
    }

    m_doc->setRenderHint(Poppler::Document::Antialiasing, true);
    m_doc->setRenderHint(Poppler::Document::TextAntialiasing, true);
    m_doc->setRenderHint(Poppler::Document::ThinLineSolid, true);
    loadEmbeddedFonts();
    if (m_pageWidget) {
        m_pageWidget->setFilePath(currentDocumentSourcePath());
    }

    m_pageCount = m_doc->numPages();
    m_currentPage = std::max(0, std::min(savedPage, m_pageCount - 1));
    m_zoomFactor = savedZoom;
    m_rotationDegrees = savedRot;

    populateOutline();
    renderCurrentPage(0, preserveScroll);

    if (preserveScroll && m_scrollArea) {
        if (savedScrollY <= 0 && savedPage > 0 && m_pageWidget) {
            int pageTop = m_pageWidget->pageTopY(savedPage);
            if (pageTop > 0) savedScrollY = pageTop - 8;
        }
        if (m_scrollArea->horizontalScrollBar()) m_scrollArea->horizontalScrollBar()->setValue(savedScrollX);
        if (m_scrollArea->verticalScrollBar()) m_scrollArea->verticalScrollBar()->setValue(savedScrollY);
    }
    blockV.reset();
    blockH.reset();

    updateNavButtons();
    emit pageChanged(m_currentPage + 1, m_pageCount);
    return true;
}

void PdfViewer::undo()
{
    if (!m_isEditMode) return;
    // 1. If an uncommitted transform box or area selection is active, cancel it first
    if (m_pageWidget) {
        if (m_pageWidget->transformBox() && m_pageWidget->transformBox()->isVisible()) {
            m_pageWidget->transformBox()->dismiss();
            m_pageWidget->setToolMode(PdfToolMode::SelectText);
            m_pageWidget->update();
            emit documentModified(m_isModified);
            emit historyChanged();
            return;
        }
        if (m_pageWidget->hasAreaSelection()) {
            m_pageWidget->clearAreaSelection();
            emit documentModified(m_isModified);
            emit historyChanged();
            return;
        }
    }

    if (!canUndo() || !m_doc || m_undoStack.isEmpty()) return;

    // 2. Snapshot current state for redo
    QTemporaryFile tempFile(QDir::tempPath() + "/bubez_redo_XXXXXX.pdf");
    tempFile.setAutoRemove(false);
    if (!tempFile.open()) return;
    QString redoSnapshotPath = tempFile.fileName();
    tempFile.close();
    QFile::remove(redoSnapshotPath);

    std::unique_ptr<Poppler::PDFConverter> conv = m_doc->pdfConverter();
    if (conv) {
        conv->setPDFOptions(Poppler::PDFConverter::WithChanges);
        conv->setOutputFileName(redoSnapshotPath);
        if (conv->convert()) {
            m_redoStack.append(redoSnapshotPath);
        } else {
            if (QFile::exists(redoSnapshotPath)) QFile::remove(redoSnapshotPath);
        }
    } else {
        if (QFile::exists(redoSnapshotPath)) QFile::remove(redoSnapshotPath);
    }

    // 3. Pop latest snapshot from undo stack and restore document state
    QString undoSnapshotPath = m_undoStack.takeLast();
    if (!restoreSnapshotFile(undoSnapshotPath)) return;

    if (m_historyCurrentIndex > 0) {
        m_historyCurrentIndex--;
    }

    setModified(!m_undoStack.isEmpty());
    emit historyChanged();
}

void PdfViewer::redo()
{
    if (!m_isEditMode) return;
    if (!canRedo() || !m_doc || m_redoStack.isEmpty()) return;

    // 1. Snapshot current state for undo
    QTemporaryFile tempFile(QDir::tempPath() + "/bubez_undo_XXXXXX.pdf");
    tempFile.setAutoRemove(false);
    if (!tempFile.open()) return;
    QString undoSnapshotPath = tempFile.fileName();
    tempFile.close();
    QFile::remove(undoSnapshotPath);

    std::unique_ptr<Poppler::PDFConverter> conv = m_doc->pdfConverter();
    if (conv) {
        conv->setPDFOptions(Poppler::PDFConverter::WithChanges);
        conv->setOutputFileName(undoSnapshotPath);
        if (conv->convert()) {
            m_undoStack.append(undoSnapshotPath);
        } else {
            if (QFile::exists(undoSnapshotPath)) QFile::remove(undoSnapshotPath);
        }
    } else {
        if (QFile::exists(undoSnapshotPath)) QFile::remove(undoSnapshotPath);
    }

    // 2. Pop state from redo stack and restore document state
    QString redoSnapshotPath = m_redoStack.takeLast();
    if (!restoreSnapshotFile(redoSnapshotPath)) return;

    if (m_historyCurrentIndex < m_historySteps.size() - 1) {
        m_historyCurrentIndex++;
    }

    setModified(true);
    emit historyChanged();
}

void PdfViewer::openPageOrganizer(const QString &target, QWidget *parentWidget)
{
    Q_UNUSED(target);
    Q_UNUSED(parentWidget);
    if (isPageGridOrganizerActive()) {
        hidePageGridOrganizer();
    } else {
        showPageGridOrganizer();
    }
}

void PdfViewer::openPdfMergeDialog(QWidget *parent)
{
    QStringList initialFiles;
    if (!m_filePath.isEmpty()) {
        initialFiles << m_filePath;
    }
    PdfMergeDialog dlg(initialFiles, parent ? parent : this);
    QObject::connect(&dlg, &PdfMergeDialog::fileMerged, this, [this](const QString &outPath) {
        if (m_fileOrganizedCallback) {
            m_fileOrganizedCallback(outPath);
        } else {
            loadFile(outPath);
        }
    });
    dlg.exec();
}

void PdfViewer::openPdfRepairDialog(const QString &filePath, QWidget *parent)
{
    QString target = filePath.isEmpty() ? m_filePath : filePath;
    if (target.isEmpty()) return;

    PdfRepairDialog dlg(target, parent ? parent : this);
    QObject::connect(&dlg, &PdfRepairDialog::fileRepaired, this, [this](const QString &repairedPath) {
        if (m_fileOrganizedCallback) {
            m_fileOrganizedCallback(repairedPath);
        } else {
            loadFile(repairedPath);
        }
    });
    dlg.exec();
}

void PdfViewer::openPdfImageExtractDialog(const QString &filePath, QWidget *parent)
{
    QString target = filePath.isEmpty() ? m_filePath : filePath;
    if (target.isEmpty()) return;

    PdfImageExtractDialog dlg(target, parent ? parent : this);
    dlg.exec();
}

void PdfViewer::showPageGridOrganizer()
{
    if (!m_doc || !m_pageGridOrganizer || !m_centralStack) return;
    if (isPageGridOrganizerActive()) return;

    if (m_pillContainer) {
        m_pillContainer->hide();
    }

    m_pageGridOrganizer->loadDocument(m_doc.get(), currentDocumentSourcePath(), m_currentPage, m_activePassword);
    m_centralStack->setCurrentIndex(1);
    m_pageGridOrganizer->setFocus();

    if (m_pageOrganizerOpenedCallback) {
        m_pageOrganizerOpenedCallback();
    }
}

void PdfViewer::hidePageGridOrganizer(int targetPageIndex)
{
    if (!isPageGridOrganizerActive()) return;

    int selectedIdx = targetPageIndex >= 0 ? targetPageIndex : (m_pageGridOrganizer ? m_pageGridOrganizer->selectedPageIndex() : -1);

    if (m_pageGridOrganizer && m_pageGridOrganizer->isModified()) {
        commitOrganizerChanges();
    }

    if (m_centralStack) {
        m_centralStack->setCurrentIndex(0);
    }

    if (selectedIdx >= 0 && selectedIdx < m_pageCount) {
        m_currentPage = selectedIdx;
    } else if (m_currentPage >= m_pageCount) {
        m_currentPage = qMax(0, m_pageCount - 1);
    }

    renderCurrentPage(0, true);
    updateNavButtons();
    emit pageChanged(m_currentPage + 1, m_pageCount);

    updateHudPosition();

    if (m_pageOrganizerClosedCallback) {
        m_pageOrganizerClosedCallback(selectedIdx);
    }
}

bool PdfViewer::isPageGridOrganizerActive() const
{
    return m_centralStack && m_centralStack->currentIndex() == 1;
}

void PdfViewer::organizerRotate()
{
    if (m_pageGridOrganizer) m_pageGridOrganizer->rotateSelectedPages();
}

void PdfViewer::organizerDelete()
{
    if (m_pageGridOrganizer) m_pageGridOrganizer->deleteSelectedPages();
}

void PdfViewer::organizerInsertBlank()
{
    if (m_pageGridOrganizer) m_pageGridOrganizer->insertBlankPage();
}

void PdfViewer::organizerAddPdf()
{
    if (m_pageGridOrganizer) m_pageGridOrganizer->addFromPdf();
}

void PdfViewer::organizerReverse()
{
    if (m_pageGridOrganizer) m_pageGridOrganizer->reverseOrder();
}

bool PdfViewer::commitOrganizerChanges()
{
    if (!m_pageGridOrganizer || !m_pageGridOrganizer->isModified()) {
        return false;
    }

    QString organizedPath;
    if (!m_pageGridOrganizer->applyChanges(organizedPath) || !QFile::exists(organizedPath)) {
        return false;
    }

    pushUndoState(tr("Organize Pages"));

    if (!restoreSnapshotFile(organizedPath, m_currentPage, true)) {
        return false;
    }

    setModified(true);
    emit historyChanged();

    return true;
}

