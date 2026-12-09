#include "unified_export_dialog.h"
#include "core/services/theme_manager.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFrame>
#include <QLabel>
#include <QComboBox>
#include <QListView>
#include <QButtonGroup>
#include <QLineEdit>
#include <QPushButton>
#include <QFileDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QDir>

UnifiedExportDialog::UnifiedExportDialog(FileCategory category,
                                         const QString &sourcePath,
                                         int currentPage,
                                         int totalPages,
                                         QWidget *parent)
    : FramelessDialog(parent)
    , m_category(category)
    , m_sourcePath(sourcePath)
    , m_currentPage(currentPage)
    , m_totalPages(totalPages > 0 ? totalPages : 1)
{
    setWindowTitle(m_category == FileCategory::Media ? tr("Convert Media") : tr("Export Document"));
    setMinimumWidth(470);
    setModal(true);

    setupUi();
    updateDefaultTargetPath();
    adjustSize();
}

void UnifiedExportDialog::setupUi()
{
    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString mutedCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    const QString cardBg = isDark ? QStringLiteral("rgba(255, 255, 255, 0.04)") : QStringLiteral("rgba(15, 23, 42, 0.035)");
    const QString cardBorder = isDark ? QStringLiteral("rgba(255, 255, 255, 0.09)") : QStringLiteral("rgba(15, 23, 42, 0.10)");
    const QString inputBg = isDark ? QStringLiteral("rgba(15, 20, 32, 0.88)") : QStringLiteral("#ffffff");
    const QString btnBg = isDark
        ? QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(42, 52, 74, 0.92), stop:1 rgba(28, 35, 52, 0.96))")
        : QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #f1f5f9)");
    const QString borderCol = isDark ? QStringLiteral("rgba(255, 255, 255, 0.14)") : QStringLiteral("rgba(15, 23, 42, 0.16)");
    const QString pillTrackBg = isDark ? QStringLiteral("rgba(15, 20, 32, 0.72)") : QStringLiteral("rgba(15, 23, 42, 0.06)");

    auto *mainLayout = contentLayout();
    mainLayout->setContentsMargins(2, 0, 2, 2);
    mainLayout->setSpacing(12);

    // Scoped container so child button styles never cascade onto FramelessDialog's titlebar close button
    auto *body = new QWidget(this);
    body->setObjectName(QStringLiteral("ExportBody"));
    body->setStyleSheet(QString(
        "QWidget#ExportBody QLabel { color: %1; background: transparent; }"
        "QWidget#ExportBody QFrame#ExportCard { background: %2; border: 1px solid %3; border-radius: 12px; }"
        "QWidget#ExportBody QLineEdit { background: %4; color: %1; border: 1px solid %6; border-radius: 9px; padding: 7px 11px; font-size: 12px; }"
        "QWidget#ExportBody QLineEdit:focus { border-color: #38bdf8; }"
        "QWidget#ExportBody QComboBox { background: %4; color: %1; border: 1px solid %6; border-radius: 9px; padding: 7px 26px 7px 11px; font-size: 12px; font-weight: 600; }"
        "QWidget#ExportBody QComboBox:hover { border-color: #38bdf8; }"
        "QWidget#ExportBody QComboBox::drop-down { border: none; width: 24px; }"
        "QWidget#ExportBody QPushButton#SecondaryBtn { background: %5; color: %1; border: 1px solid %6; border-radius: 9px; padding: 7px 16px; font-size: 12px; font-weight: 600; }"
        "QWidget#ExportBody QPushButton#SecondaryBtn:hover { border-color: #38bdf8; }"
    ).arg(textCol, cardBg, cardBorder, inputBg, btnBg, borderCol));

    auto *bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(0, 0, 0, 0);
    bodyLay->setSpacing(12);

    // Subtle source file subtitle
    const QFileInfo srcInfo(m_sourcePath);
    if (!srcInfo.fileName().isEmpty()) {
        QString subText = srcInfo.fileName();
        if (m_category == FileCategory::Pdf && m_totalPages > 1) {
            subText += QStringLiteral("  •  ") + tr("%1 pages").arg(m_totalPages);
        }
        auto *lblSub = new QLabel(subText, body);
        lblSub->setStyleSheet(QStringLiteral("color: %1; font-size: 11.5px; padding-left: 2px;").arg(mutedCol));
        bodyLay->addWidget(lblSub);
    }

    // Card 1: Format & Page Scope
    auto *cardFormat = new QFrame(body);
    cardFormat->setObjectName(QStringLiteral("ExportCard"));
    auto *cardFormatLay = new QVBoxLayout(cardFormat);
    cardFormatLay->setContentsMargins(14, 12, 14, 12);
    cardFormatLay->setSpacing(10);

    auto *lblFmt = new QLabel(tr("Output Format"), cardFormat);
    lblFmt->setStyleSheet(QStringLiteral("color: %1; font-size: 11px; font-weight: 700;").arg(mutedCol));
    cardFormatLay->addWidget(lblFmt);

    m_comboFormat = new QComboBox(cardFormat);
    m_comboFormat->setView(new QListView(m_comboFormat));
    if (m_category == FileCategory::Pdf) {
        m_comboFormat->addItem(tr("PDF Document (*.pdf)"), QStringLiteral("pdf"));
        m_comboFormat->addItem(tr("PNG Image (*.png)"), QStringLiteral("png"));
        m_comboFormat->addItem(tr("JPEG Image (*.jpg)"), QStringLiteral("jpg"));
        m_comboFormat->addItem(tr("WebP Image (*.webp)"), QStringLiteral("webp"));
        m_comboFormat->addItem(tr("Plain Text (*.txt)"), QStringLiteral("txt"));
    } else if (m_category == FileCategory::Image) {
        m_comboFormat->addItem(tr("PNG Image (*.png)"), QStringLiteral("png"));
        m_comboFormat->addItem(tr("JPEG Image (*.jpg)"), QStringLiteral("jpg"));
        m_comboFormat->addItem(tr("WebP Image (*.webp)"), QStringLiteral("webp"));
        m_comboFormat->addItem(tr("PDF Document (*.pdf)"), QStringLiteral("pdf"));
        m_comboFormat->addItem(tr("BMP Image (*.bmp)"), QStringLiteral("bmp"));
        m_comboFormat->addItem(tr("TIFF Image (*.tiff)"), QStringLiteral("tiff"));
    } else if (m_category == FileCategory::Text) {
        m_comboFormat->addItem(tr("Plain Text (*.txt)"), QStringLiteral("txt"));
        m_comboFormat->addItem(tr("PDF Document (*.pdf)"), QStringLiteral("pdf"));
        m_comboFormat->addItem(tr("Markdown Document (*.md)"), QStringLiteral("md"));
        m_comboFormat->addItem(tr("HTML Document (*.html)"), QStringLiteral("html"));
    } else if (m_category == FileCategory::Media) {
        m_comboFormat->addItem(tr("MP3 Audio (*.mp3)"), QStringLiteral("mp3"));
        m_comboFormat->addItem(tr("FLAC Lossless Audio (*.flac)"), QStringLiteral("flac"));
        m_comboFormat->addItem(tr("WAV Uncompressed Audio (*.wav)"), QStringLiteral("wav"));
        m_comboFormat->addItem(tr("OGG Vorbis Audio (*.ogg)"), QStringLiteral("ogg"));
        m_comboFormat->addItem(tr("Opus Audio (*.opus)"), QStringLiteral("opus"));
    } else {
        m_comboFormat->addItem(tr("PDF Document (*.pdf)"), QStringLiteral("pdf"));
        m_comboFormat->addItem(tr("Plain Text (*.txt)"), QStringLiteral("txt"));
    }
    connect(m_comboFormat, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &UnifiedExportDialog::onFormatChanged);
    cardFormatLay->addWidget(m_comboFormat);

    // Segmented page scope pills (only for multi-page PDF documents)
    m_scopeContainer = new QWidget(cardFormat);
    auto *scopeOuterLay = new QVBoxLayout(m_scopeContainer);
    scopeOuterLay->setContentsMargins(0, 4, 0, 0);
    scopeOuterLay->setSpacing(6);

    auto *lblScope = new QLabel(tr("Pages"), m_scopeContainer);
    lblScope->setStyleSheet(QStringLiteral("color: %1; font-size: 11px; font-weight: 700;").arg(mutedCol));
    scopeOuterLay->addWidget(lblScope);

    auto *pillTrack = new QFrame(m_scopeContainer);
    pillTrack->setStyleSheet(QStringLiteral(
        "QFrame { background: %1; border: 1px solid %2; border-radius: 10px; }"
    ).arg(pillTrackBg, cardBorder));
    auto *pillLay = new QHBoxLayout(pillTrack);
    pillLay->setContentsMargins(3, 3, 3, 3);
    pillLay->setSpacing(4);

    const QString segBtnCss = QStringLiteral(
        "QPushButton { background: transparent; color: %1; border: none; border-radius: 7px; padding: 6px 12px; font-size: 12px; font-weight: 600; }"
        "QPushButton:hover { background: rgba(56, 189, 248, 0.12); color: %2; }"
        "QPushButton:checked { background: #0284c7; color: #ffffff; }"
    ).arg(mutedCol, textCol);

    m_btnCurrentPage = new QPushButton(tr("Current Page (%1)").arg(m_currentPage + 1), pillTrack);
    m_btnCurrentPage->setCheckable(true);
    m_btnCurrentPage->setCursor(Qt::PointingHandCursor);
    m_btnCurrentPage->setStyleSheet(segBtnCss);

    m_btnAllPages = new QPushButton(tr("All Pages (%1)").arg(m_totalPages), pillTrack);
    m_btnAllPages->setCheckable(true);
    m_btnAllPages->setCursor(Qt::PointingHandCursor);
    m_btnAllPages->setStyleSheet(segBtnCss);

    m_scopeGroup = new QButtonGroup(this);
    m_scopeGroup->setExclusive(true);
    m_scopeGroup->addButton(m_btnCurrentPage, 0);
    m_scopeGroup->addButton(m_btnAllPages, 1);
    m_btnAllPages->setChecked(true);

    connect(m_btnCurrentPage, &QPushButton::toggled, this, &UnifiedExportDialog::onScopeChanged);

    pillLay->addWidget(m_btnCurrentPage, 1);
    pillLay->addWidget(m_btnAllPages, 1);
    scopeOuterLay->addWidget(pillTrack);

    if (m_category == FileCategory::Pdf && m_totalPages > 1) {
        cardFormatLay->addWidget(m_scopeContainer);
    } else {
        m_scopeContainer->hide();
    }
    bodyLay->addWidget(cardFormat);

    // Card 2: Destination File Path
    auto *cardDest = new QFrame(body);
    cardDest->setObjectName(QStringLiteral("ExportCard"));
    auto *cardDestLay = new QVBoxLayout(cardDest);
    cardDestLay->setContentsMargins(14, 12, 14, 12);
    cardDestLay->setSpacing(8);

    auto *lblDest = new QLabel(tr("Destination"), cardDest);
    lblDest->setStyleSheet(QStringLiteral("color: %1; font-size: 11px; font-weight: 700;").arg(mutedCol));
    cardDestLay->addWidget(lblDest);

    auto *pathRow = new QHBoxLayout();
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(8);

    m_editPath = new QLineEdit(cardDest);
    m_btnBrowse = new QPushButton(tr("Browse..."), cardDest);
    m_btnBrowse->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnBrowse->setCursor(Qt::PointingHandCursor);
    connect(m_btnBrowse, &QPushButton::clicked, this, &UnifiedExportDialog::onBrowseClicked);

    pathRow->addWidget(m_editPath, 1);
    pathRow->addWidget(m_btnBrowse, 0);
    cardDestLay->addLayout(pathRow);
    bodyLay->addWidget(cardDest);

    // Clean Footer: Cancel + primary Export/Convert button only
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(10);
    btnRow->addStretch(1);

    m_btnCancel = new QPushButton(tr("Cancel"), body);
    m_btnCancel->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);
    btnRow->addWidget(m_btnCancel);

    m_btnExport = new QPushButton(m_category == FileCategory::Media ? tr("Convert") : tr("Export"), body);
    m_btnExport->setCursor(Qt::PointingHandCursor);
    m_btnExport->setDefault(true);
    m_btnExport->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #38bdf8, stop:1 #2563eb);"
        "  color: #ffffff;"
        "  border: 1px solid rgba(125, 211, 252, 0.55);"
        "  font-size: 12px;"
        "  font-weight: bold;"
        "  padding: 7px 22px;"
        "  border-radius: 9px;"
        "}"
        "QPushButton:hover {"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #7dd3fc, stop:1 #3b82f6);"
        "}"
    ));
    connect(m_btnExport, &QPushButton::clicked, this, [this]() {
        if (m_editPath->text().trimmed().isEmpty()) {
            QMessageBox::warning(this, tr("Missing Path"), tr("Please select a destination file path."));
            return;
        }
        accept();
    });
    btnRow->addWidget(m_btnExport);

    bodyLay->addLayout(btnRow);
    mainLayout->addWidget(body);
}

QString UnifiedExportDialog::selectedFormat() const
{
    return m_comboFormat ? m_comboFormat->currentData().toString() : QStringLiteral("pdf");
}

bool UnifiedExportDialog::isAllPages() const
{
    if (!m_scopeContainer || m_scopeContainer->isHidden()) return false;
    return m_btnAllPages && m_btnAllPages->isChecked();
}

QString UnifiedExportDialog::targetPath() const
{
    return m_editPath ? m_editPath->text().trimmed() : QString();
}

void UnifiedExportDialog::onFormatChanged()
{
    updateDefaultTargetPath();
}

void UnifiedExportDialog::onScopeChanged()
{
    updateDefaultTargetPath();
}

void UnifiedExportDialog::updateDefaultTargetPath()
{
    QFileInfo fi(m_sourcePath);
    QString baseDir = fi.dir().absolutePath();
    QString baseStem = fi.completeBaseName();
    QString ext = selectedFormat();

    QString fileName;
    if (m_category == FileCategory::Pdf && m_totalPages > 1) {
        if (isAllPages()) {
            if (ext == QStringLiteral("pdf")) {
                fileName = QStringLiteral("%1_copy.pdf").arg(baseStem);
            } else if (ext == QStringLiteral("txt")) {
                fileName = QStringLiteral("%1_full.txt").arg(baseStem);
            } else {
                // Dedicated subfolder for multi-page image export (saves page_01.<ext>, page_02.<ext>, ...)
                fileName = QStringLiteral("%1_pages").arg(baseStem);
            }
        } else {
            fileName = QStringLiteral("%1_p%2.%3").arg(baseStem).arg(m_currentPage + 1).arg(ext);
        }
    } else {
        fileName = QStringLiteral("%1_exported.%2").arg(baseStem, ext);
    }

    if (m_editPath) {
        m_editPath->setText(QDir(baseDir).filePath(fileName));
    }
}

void UnifiedExportDialog::onBrowseClicked()
{
    const QString ext = selectedFormat();
    const bool isMultiPageImageExport = (m_category == FileCategory::Pdf && m_totalPages > 1 && isAllPages() &&
                                         ext != QLatin1String("pdf") && ext != QLatin1String("txt"));
    if (isMultiPageImageExport) {
        const QString initialDir = QFileInfo(m_editPath->text()).dir().absolutePath();
        const QString chosenDir = QFileDialog::getExistingDirectory(
            this,
            tr("Select Destination Folder"),
            initialDir.isEmpty() ? QFileInfo(m_sourcePath).dir().absolutePath() : initialDir);
        if (!chosenDir.isEmpty()) {
            m_editPath->setText(chosenDir);
        }
        return;
    }

    QString filter;
    if (ext == QStringLiteral("pdf")) filter = tr("PDF Document (*.pdf)");
    else if (ext == QStringLiteral("png")) filter = tr("PNG Image (*.png)");
    else if (ext == QStringLiteral("jpg")) filter = tr("JPEG Image (*.jpg *.jpeg)");
    else if (ext == QStringLiteral("webp")) filter = tr("WebP Image (*.webp)");
    else if (ext == QStringLiteral("bmp")) filter = tr("BMP Image (*.bmp)");
    else if (ext == QStringLiteral("tiff")) filter = tr("TIFF Image (*.tiff *.tif)");
    else if (ext == QStringLiteral("txt")) filter = tr("Plain Text (*.txt)");
    else if (ext == QStringLiteral("md")) filter = tr("Markdown Document (*.md)");
    else if (ext == QStringLiteral("html")) filter = tr("HTML Document (*.html *.htm)");
    else if (ext == QStringLiteral("mp3")) filter = tr("MP3 Audio (*.mp3)");
    else if (ext == QStringLiteral("flac")) filter = tr("FLAC Audio (*.flac)");
    else if (ext == QStringLiteral("wav")) filter = tr("WAV Audio (*.wav)");
    else if (ext == QStringLiteral("ogg")) filter = tr("OGG Audio (*.ogg)");
    else if (ext == QStringLiteral("opus")) filter = tr("Opus Audio (*.opus)");
    else filter = tr("All Files (*)");

    QString chosen = QFileDialog::getSaveFileName(this, tr("Select Destination"), m_editPath->text(), filter);
    if (!chosen.isEmpty()) {
        if (!chosen.contains(QLatin1Char('.'))) {
            chosen += QStringLiteral(".") + ext;
        }
        m_editPath->setText(chosen);
    }
}
