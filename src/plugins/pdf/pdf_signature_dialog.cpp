/**
 * @file pdf_signature_dialog.cpp
 * @brief Implementation of modern tabbed Signatures & Emblems dialog.
 */

#include "pdf_signature_dialog.h"
#include "core/services/theme_manager.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>

// ============================================================================
// SignatureCanvasWidget Implementation
// ============================================================================

SignatureCanvasWidget::SignatureCanvasWidget(QWidget *parent)
    : QWidget(parent)
    , m_currentColor(Qt::black)
    , m_currentWidth(3)
    , m_isDrawing(false)
{
    setMinimumSize(420, 190);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setCursor(Qt::CrossCursor);
}

void SignatureCanvasWidget::clearCanvas()
{
    m_paths.clear();
    m_currentPath = QPainterPath();
    update();
}

void SignatureCanvasWidget::setStrokeColor(const QColor &color)
{
    m_currentColor = color;
}

void SignatureCanvasWidget::setStrokeWidth(int width)
{
    m_currentWidth = width;
}

void SignatureCanvasWidget::paintEvent(QPaintEvent * /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
    painter.setPen(QPen(QColor(148, 163, 184), 1.5, Qt::DashLine));
    painter.setBrush(Qt::white);
    painter.drawRoundedRect(r, 10, 10);

    // Draw subtle baseline guide
    painter.setPen(QPen(QColor(226, 232, 240), 1, Qt::DashLine));
    int baselineY = height() * 3 / 4;
    painter.drawLine(20, baselineY, width() - 20, baselineY);

    if (isEmpty() && !m_isDrawing) {
        painter.setFont(QFont(QStringLiteral("Sans Serif"), 10, QFont::Normal));
        painter.setPen(QColor(148, 163, 184));
        painter.drawText(rect(), Qt::AlignCenter, tr("Sign here with your mouse, touchpad, or pen"));
        return;
    }

    // Render committed strokes
    for (const auto &stroke : m_paths) {
        painter.setPen(QPen(stroke.color, stroke.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(stroke.path);
    }

    // Render current active stroke
    if (m_isDrawing) {
        painter.setPen(QPen(m_currentColor, m_currentWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(m_currentPath);
    }
}

void SignatureCanvasWidget::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        m_isDrawing = true;
        m_currentPath = QPainterPath();
        m_currentPath.moveTo(event->position());
        event->accept();
        update();
    }
}

void SignatureCanvasWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (m_isDrawing) {
        m_currentPath.lineTo(event->position());
        event->accept();
        update();
    }
}

void SignatureCanvasWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_isDrawing) {
        m_isDrawing = false;
        m_currentPath.lineTo(event->position());
        if (m_currentPath.length() < 0.5) {
            m_currentPath.lineTo(event->position() + QPointF(0.5, 0.5));
        }
        m_paths.push_back({m_currentPath, m_currentColor, m_currentWidth});
        m_currentPath = QPainterPath();
        event->accept();
        update();
    }
}

QImage SignatureCanvasWidget::renderSignatureImage() const
{
    if (isEmpty()) {
        return QImage();
    }

    // Compute bounding rect of all strokes
    QRectF totalBounds;
    for (const auto &s : m_paths) {
        totalBounds = totalBounds.united(s.path.boundingRect());
    }

    int padding = 12;
    QRect renderRect = totalBounds.adjusted(-padding, -padding, padding, padding).toAlignedRect();
    renderRect = renderRect.intersected(rect());

    if (renderRect.width() <= 0 || renderRect.height() <= 0) {
        return QImage();
    }

    // Render with 100% transparent background
    QImage image(renderRect.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(-renderRect.topLeft());

    for (const auto &stroke : m_paths) {
        painter.setPen(QPen(stroke.color, stroke.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(stroke.path);
    }

    return image;
}

// ============================================================================
// PdfSignatureDialog Implementation
// ============================================================================

PdfSignatureDialog::PdfSignatureDialog(QWidget *parent)
    : FramelessDialog(parent)
{
    setWindowTitle(tr("Signatures & Emblems"));
    setMinimumWidth(520);
    resize(540, 490);
    setupUi();
    loadSavedSignatures();
}

PdfSignatureDialog::~PdfSignatureDialog() = default;

QString PdfSignatureDialog::signaturesDirPath() const
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/.local/share/bubezview");
    }
    QString dirPath = base + QStringLiteral("/signatures");
    QDir().mkpath(dirPath);
    return dirPath;
}

void PdfSignatureDialog::setupUi()
{
    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString mutedCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    const QString cardBg = isDark ? QStringLiteral("rgba(255, 255, 255, 0.04)") : QStringLiteral("rgba(15, 23, 42, 0.035)");
    const QString cardBorder = isDark ? QStringLiteral("rgba(255, 255, 255, 0.09)") : QStringLiteral("rgba(15, 23, 42, 0.10)");
    const QString pillTrackBg = isDark ? QStringLiteral("rgba(15, 20, 32, 0.72)") : QStringLiteral("rgba(15, 23, 42, 0.06)");
    const QString btnBg = isDark
        ? QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(42, 52, 74, 0.88), stop:1 rgba(28, 35, 52, 0.94))")
        : QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #f1f5f9)");
    const QString borderCol = isDark ? QStringLiteral("rgba(255, 255, 255, 0.14)") : QStringLiteral("rgba(15, 23, 42, 0.16)");

    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setSpacing(10);
    mainLayout->setContentsMargins(2, 0, 2, 2);

    // Scoped body container so child button styles never cascade onto FramelessDialog's titlebar close button
    auto *body = new QWidget(this);
    body->setObjectName(QStringLiteral("SigBody"));
    body->setStyleSheet(QString(
        "QWidget#SigBody QLabel { color: %1; background: transparent; }"
        "QWidget#SigBody QFrame#SigCard { background: %2; border: 1px solid %3; border-radius: 12px; }"
        "QWidget#SigBody QFrame#PillTrack { background: %4; border: 1px solid %3; border-radius: 10px; }"
        "QWidget#SigBody QPushButton#SegPill {"
        "   background: transparent; color: %7; border: none; border-radius: 7px;"
        "   padding: 7px 10px; font-size: 12px; font-weight: 600;"
        "}"
        "QWidget#SigBody QPushButton#SegPill:hover { background: rgba(56, 189, 248, 0.12); color: %1; }"
        "QWidget#SigBody QPushButton#SegPill:checked { background: #0284c7; color: #ffffff; }"
        "QWidget#SigBody QPushButton#SecondaryBtn {"
        "   background: %5; color: %1; border: 1px solid %6; border-radius: 9px;"
        "   padding: 6px 13px; font-size: 12px; font-weight: 600;"
        "}"
        "QWidget#SigBody QPushButton#SecondaryBtn:hover { border-color: #38bdf8; }"
        "QWidget#SigBody QPushButton#SecondaryBtn:disabled { opacity: 0.45; }"
        "QWidget#SigBody QPushButton#PrimaryBtn {"
        "   background: #0284c7; color: #ffffff; border: 1px solid #38bdf8; border-radius: 9px;"
        "   padding: 7px 18px; font-size: 12px; font-weight: 700;"
        "}"
        "QWidget#SigBody QPushButton#PrimaryBtn:hover { background: #0369a1; }"
        "QWidget#SigBody QPushButton#PrimaryBtn:disabled { background: rgba(100, 116, 139, 0.30); border-color: transparent; color: %8; }"
        "QWidget#SigBody QCheckBox { color: %1; font-size: 12px; spacing: 8px; }"
        "QWidget#SigBody QSlider::groove:horizontal { height: 4px; background: %6; border-radius: 2px; }"
        "QWidget#SigBody QSlider::sub-page:horizontal { background: #0284c7; border-radius: 2px; }"
        "QWidget#SigBody QSlider::handle:horizontal { background: #ffffff; border: 2px solid #0284c7; width: 12px; height: 12px; margin: -5px 0; border-radius: 7px; }"
    ).arg(textCol, cardBg, cardBorder, pillTrackBg, btnBg, borderCol, mutedCol,
          isDark ? QStringLiteral("rgba(241, 245, 249, 0.50)") : QStringLiteral("rgba(30, 41, 59, 0.55)")));

    auto *bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(0, 0, 0, 0);
    bodyLay->setSpacing(10);

    // -------------------------------------------------------------------------
    // 1. Segmented Pill Navigation Bar (short, crisp labels that never clip)
    // -------------------------------------------------------------------------
    auto *tabTrack = new QFrame(body);
    tabTrack->setObjectName(QStringLiteral("PillTrack"));
    auto *tabLay = new QHBoxLayout(tabTrack);
    tabLay->setContentsMargins(3, 3, 3, 3);
    tabLay->setSpacing(4);

    m_tabGroup = new QButtonGroup(this);
    m_tabGroup->setExclusive(true);

    auto addTabPill = [&](const QString &label, int id) -> QPushButton* {
        auto *btn = new QPushButton(label, tabTrack);
        btn->setObjectName(QStringLiteral("SegPill"));
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        m_tabGroup->addButton(btn, id);
        tabLay->addWidget(btn, 1);
        return btn;
    };

    QPushButton *btnSaved = addTabPill(tr("📁 Saved"), 0);
    addTabPill(tr("📷 Import"), 1);
    addTabPill(tr("✍️ Draw"), 2);
    addTabPill(tr("🔒 Digital"), 3);
    btnSaved->setChecked(true);

    bodyLay->addWidget(tabTrack);

    // -------------------------------------------------------------------------
    // 2. Stacked Content Card
    // -------------------------------------------------------------------------
    m_stack = new QStackedWidget(body);

    setupSavedTab();   // 0: Saved signatures & emblems
    setupImageTab();   // 1: Import photo / scan / emblem with Instant Alpha
    setupDrawTab();    // 2: Freehand drawing pad
    setupDigitalTab(); // 3: Digital cryptographic certificate hub

    m_stack->addWidget(m_tabSaved);
    m_stack->addWidget(m_tabImage);
    m_stack->addWidget(m_tabDraw);
    m_stack->addWidget(m_tabDigital);
    m_stack->setCurrentIndex(0);

    connect(m_tabGroup, &QButtonGroup::idClicked, this, &PdfSignatureDialog::onTabChanged);
    bodyLay->addWidget(m_stack, 1);

    // -------------------------------------------------------------------------
    // 3. Save to Library Toggle + Footer Buttons
    // -------------------------------------------------------------------------
    m_chkSaveToLibrary = new QCheckBox(tr("💾 Save to personal library for 1-click reuse"), body);
    m_chkSaveToLibrary->setChecked(true);
    m_chkSaveToLibrary->setVisible(false);
    bodyLay->addWidget(m_chkSaveToLibrary);

    auto *btnLayout = new QHBoxLayout();
    btnLayout->setContentsMargins(0, 2, 0, 0);
    btnLayout->setSpacing(8);
    btnLayout->addStretch(1);

    m_btnCancel = new QPushButton(tr("Cancel"), body);
    m_btnCancel->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);
    btnLayout->addWidget(m_btnCancel);

    m_btnOk = new QPushButton(tr("Apply ➔"), body);
    m_btnOk->setObjectName(QStringLiteral("PrimaryBtn"));
    m_btnOk->setDefault(true);
    m_btnOk->setCursor(Qt::PointingHandCursor);
    connect(m_btnOk, &QPushButton::clicked, this, &PdfSignatureDialog::onAcceptClicked);
    btnLayout->addWidget(m_btnOk);

    bodyLay->addLayout(btnLayout);
    mainLayout->addWidget(body, 1);
}

void PdfSignatureDialog::selectTab(int index)
{
    if (m_tabGroup) {
        if (QAbstractButton *b = m_tabGroup->button(index)) {
            b->setChecked(true);
        }
    }
    onTabChanged(index);
}

void PdfSignatureDialog::setupSavedTab()
{
    auto *card = new QFrame(m_stack);
    card->setObjectName(QStringLiteral("SigCard"));
    m_tabSaved = card;

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    // Top quick-action row
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(8);

    m_btnAddFromImage = new QPushButton(tr("📷 Import Image..."), card);
    m_btnAddFromImage->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnAddFromImage->setCursor(Qt::PointingHandCursor);
    connect(m_btnAddFromImage, &QPushButton::clicked, this, [this]() {
        selectTab(1);
        onBrowseImageClicked();
    });
    topRow->addWidget(m_btnAddFromImage);

    m_btnAddFreehand = new QPushButton(tr("✍️ Draw New"), card);
    m_btnAddFreehand->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnAddFreehand->setCursor(Qt::PointingHandCursor);
    connect(m_btnAddFreehand, &QPushButton::clicked, this, [this]() {
        selectTab(2);
    });
    topRow->addWidget(m_btnAddFreehand);

    topRow->addStretch(1);

    m_btnDeleteSaved = new QPushButton(tr("🗑️ Delete"), card);
    m_btnDeleteSaved->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnDeleteSaved->setCursor(Qt::PointingHandCursor);
    m_btnDeleteSaved->setEnabled(false);
    connect(m_btnDeleteSaved, &QPushButton::clicked, this, &PdfSignatureDialog::onDeleteSavedClicked);
    topRow->addWidget(m_btnDeleteSaved);

    layout->addLayout(topRow);

    // Visual grid of saved signatures & emblems
    m_listSaved = new QListWidget(card);
    m_listSaved->setViewMode(QListView::IconMode);
    m_listSaved->setIconSize(QSize(136, 72));
    m_listSaved->setGridSize(QSize(156, 102));
    m_listSaved->setSpacing(8);
    m_listSaved->setResizeMode(QListView::Adjust);
    m_listSaved->setStyleSheet(
        "QListWidget { background-color: rgba(248, 250, 252, 0.95); border: 1px solid rgba(148, 163, 184, 0.35); border-radius: 10px; padding: 6px; }"
        "QListWidget::item { background-color: #FFFFFF; color: #1E293B; border: 1px solid #E2E8F0; border-radius: 8px; padding: 4px; }"
        "QListWidget::item:selected { border: 2px solid #0284C7; background-color: #E0F2FE; color: #0369A1; }"
    );
    connect(m_listSaved, &QListWidget::itemSelectionChanged, this, &PdfSignatureDialog::onSavedItemSelectionChanged);
    connect(m_listSaved, &QListWidget::itemDoubleClicked, this, &PdfSignatureDialog::onAcceptClicked);
    layout->addWidget(m_listSaved, 1);

    // Empty state label when no items exist yet
    m_lblEmptySaved = new QLabel(
        tr("No saved signatures or emblems yet.<br>Use <b>Import</b> to add a photo/emblem or <b>Draw</b> to sign freehand."),
        card);
    m_lblEmptySaved->setWordWrap(true);
    m_lblEmptySaved->setAlignment(Qt::AlignCenter);
    m_lblEmptySaved->setStyleSheet(QStringLiteral(
        "color: #94A3B8; font-size: 12.5px; padding: 28px; "
        "background-color: rgba(148, 163, 184, 0.08); border: 1px dashed rgba(148, 163, 184, 0.35); border-radius: 10px;"));
    m_lblEmptySaved->setVisible(false);
    layout->addWidget(m_lblEmptySaved, 1);
}

void PdfSignatureDialog::setupImageTab()
{
    auto *card = new QFrame(m_stack);
    card->setObjectName(QStringLiteral("SigCard"));
    m_tabImage = card;

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    m_lblImagePreview = new QLabel(card);
    m_lblImagePreview->setMinimumHeight(180);
    m_lblImagePreview->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_lblImagePreview->setAlignment(Qt::AlignCenter);
    m_lblImagePreview->setWordWrap(true);
    m_lblImagePreview->setStyleSheet(QStringLiteral(
        "background-color: #FFFFFF; border: 1.5px dashed #94A3B8; border-radius: 10px; "
        "color: #475569; font-weight: 500; padding: 8px;"));
    m_lblImagePreview->setText(tr("No image loaded.<br>Click 'Browse Image...' below to import a signature or emblem."));
    m_lblImagePreview->installEventFilter(this);
    m_lblImagePreview->setCursor(Qt::CrossCursor);
    m_lblImagePreview->setToolTip(tr("Click anywhere on the preview to sample the background color to remove (Instant Alpha)"));
    layout->addWidget(m_lblImagePreview, 1);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);

    m_btnBrowseImage = new QPushButton(tr("📂 Browse Image..."), card);
    m_btnBrowseImage->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnBrowseImage->setCursor(Qt::PointingHandCursor);
    connect(m_btnBrowseImage, &QPushButton::clicked, this, &PdfSignatureDialog::onBrowseImageClicked);
    btnRow->addWidget(m_btnBrowseImage);

    m_btnResetKeyColor = new QPushButton(tr("Key: #FFFFFF"), card);
    m_btnResetKeyColor->setCursor(Qt::PointingHandCursor);
    m_btnResetKeyColor->setStyleSheet(QStringLiteral(
        "background-color: #FFFFFF; color: #000000; font-weight: bold; "
        "padding: 5px 10px; border: 1px solid #94A3B8; border-radius: 7px; font-size: 11.5px;"));
    m_btnResetKeyColor->setToolTip(tr("Current key color to remove (click preview to sample, or click here to reset to White)"));
    connect(m_btnResetKeyColor, &QPushButton::clicked, this, [this]() {
        m_targetKeyColor = Qt::white;
        m_seedPoint = QPoint(-1, -1);
        m_btnResetKeyColor->setText(tr("Key: #FFFFFF"));
        m_btnResetKeyColor->setStyleSheet(QStringLiteral(
            "background-color: #FFFFFF; color: #000000; font-weight: bold; "
            "padding: 5px 10px; border: 1px solid #94A3B8; border-radius: 7px; font-size: 11.5px;"));
        processImportedImage();
    });
    btnRow->addWidget(m_btnResetKeyColor);
    btnRow->addStretch(1);
    layout->addLayout(btnRow);

    // Compact, non-clipping transparency options
    auto *chkRow = new QHBoxLayout();
    chkRow->setContentsMargins(0, 0, 0, 0);
    chkRow->setSpacing(14);

    m_chkAutoRemoveWhite = new QCheckBox(tr("✨ Auto-remove background"), card);
    m_chkAutoRemoveWhite->setChecked(true);
    m_chkAutoRemoveWhite->setToolTip(tr("Automatically remove the sampled background color (Instant Alpha)"));
    connect(m_chkAutoRemoveWhite, &QCheckBox::toggled, this, &PdfSignatureDialog::processImportedImage);
    chkRow->addWidget(m_chkAutoRemoveWhite);

    m_chkContiguousOnly = new QCheckBox(tr("🪄 Preserve inner loops"), card);
    m_chkContiguousOnly->setChecked(true);
    m_chkContiguousOnly->setToolTip(tr("Flood-fill outward from edges/sampled point, keeping closed inner loops of letters and emblems intact"));
    connect(m_chkContiguousOnly, &QCheckBox::toggled, this, &PdfSignatureDialog::processImportedImage);
    chkRow->addWidget(m_chkContiguousOnly);
    chkRow->addStretch(1);
    layout->addLayout(chkRow);

    auto *threshLayout = new QHBoxLayout();
    threshLayout->setSpacing(8);
    auto *lblThresh = new QLabel(tr("Tolerance:"), card);
    threshLayout->addWidget(lblThresh);

    m_sliderThreshold = new QSlider(Qt::Horizontal, card);
    m_sliderThreshold->setRange(5, 75);
    m_sliderThreshold->setValue(25);
    connect(m_sliderThreshold, &QSlider::valueChanged, this, [this](int val) {
        if (m_lblToleranceVal) {
            m_lblToleranceVal->setText(QStringLiteral("%1%").arg(val));
        }
        processImportedImage();
    });
    threshLayout->addWidget(m_sliderThreshold, 1);

    m_lblToleranceVal = new QLabel(QStringLiteral("25%"), card);
    m_lblToleranceVal->setFixedWidth(36);
    m_lblToleranceVal->setAlignment(Qt::AlignCenter);
    threshLayout->addWidget(m_lblToleranceVal);

    layout->addLayout(threshLayout);
}

void PdfSignatureDialog::setupDrawTab()
{
    auto *card = new QFrame(m_stack);
    card->setObjectName(QStringLiteral("SigCard"));
    m_tabDraw = card;

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    m_canvas = new SignatureCanvasWidget(card);
    layout->addWidget(m_canvas, 1);

    auto *ctrlLayout = new QHBoxLayout();
    ctrlLayout->setSpacing(8);

    auto *lblColor = new QLabel(tr("Ink:"), card);
    ctrlLayout->addWidget(lblColor);

    m_btnColorBlack = new QPushButton(card);
    m_btnColorBlack->setFixedSize(24, 24);
    m_btnColorBlack->setCursor(Qt::PointingHandCursor);
    m_btnColorBlack->setToolTip(tr("Black Ink"));
    m_btnColorBlack->setStyleSheet(QStringLiteral("background-color: #000000; border-radius: 12px; border: 2px solid #38BDF8;"));
    connect(m_btnColorBlack, &QPushButton::clicked, this, [this]() { onColorChanged(Qt::black); });
    ctrlLayout->addWidget(m_btnColorBlack);

    m_btnColorBlue = new QPushButton(card);
    m_btnColorBlue->setFixedSize(24, 24);
    m_btnColorBlue->setCursor(Qt::PointingHandCursor);
    m_btnColorBlue->setToolTip(tr("Blue Ink"));
    m_btnColorBlue->setStyleSheet(QStringLiteral("background-color: #1D4ED8; border-radius: 12px; border: 2px solid #64748B;"));
    connect(m_btnColorBlue, &QPushButton::clicked, this, [this]() { onColorChanged(QColor(QStringLiteral("#1D4ED8"))); });
    ctrlLayout->addWidget(m_btnColorBlue);

    ctrlLayout->addSpacing(8);

    auto *lblWidth = new QLabel(tr("Stroke:"), card);
    ctrlLayout->addWidget(lblWidth);

    m_sliderWidth = new QSlider(Qt::Horizontal, card);
    m_sliderWidth->setRange(1, 8);
    m_sliderWidth->setValue(3);
    m_sliderWidth->setFixedWidth(100);
    connect(m_sliderWidth, &QSlider::valueChanged, m_canvas, &SignatureCanvasWidget::setStrokeWidth);
    ctrlLayout->addWidget(m_sliderWidth);

    ctrlLayout->addStretch(1);

    m_btnClearCanvas = new QPushButton(tr("🗑️ Clear"), card);
    m_btnClearCanvas->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnClearCanvas->setCursor(Qt::PointingHandCursor);
    connect(m_btnClearCanvas, &QPushButton::clicked, m_canvas, &SignatureCanvasWidget::clearCanvas);
    ctrlLayout->addWidget(m_btnClearCanvas);

    layout->addLayout(ctrlLayout);
}

void PdfSignatureDialog::setupDigitalTab()
{
    auto *card = new QFrame(m_stack);
    card->setObjectName(QStringLiteral("SigCard"));
    m_tabDigital = card;

    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(14);

    auto *lblInfo = new QLabel(
        tr("<b>🔐 Cryptographic Digital Signatures (PAdES &amp; CAdES .p7m)</b><br><br>"
           "Verify existing cryptographic signatures, inspect X.509 certificate chains, "
           "generate a personal self-signed certificate (<code>.p12</code>), or digitally sign this PDF:<br><br>"
           "• <b>PAdES</b> — Embedded PDF signature readable by any PDF viewer<br>"
           "• <b>CAdES</b> — Signed PKCS#7 envelope (<code>.pdf.p7m</code>)"),
        card);
    lblInfo->setWordWrap(true);
    lblInfo->setStyleSheet(QStringLiteral(
        "background: rgba(2, 132, 199, 0.10); border: 1px solid rgba(2, 132, 199, 0.35); "
        "border-radius: 10px; padding: 14px; font-size: 12px;"));
    layout->addWidget(lblInfo);

    auto *btnOpenHub = new QPushButton(tr("🔐 Open Cryptographic Signature Hub..."), card);
    btnOpenHub->setObjectName(QStringLiteral("PrimaryBtn"));
    btnOpenHub->setCursor(Qt::PointingHandCursor);
    connect(btnOpenHub, &QPushButton::clicked, this, [this]() {
        m_cryptoSigRequested = true;
        accept();
    });
    layout->addWidget(btnOpenHub, 0, Qt::AlignCenter);
    layout->addStretch(1);
}

void PdfSignatureDialog::onTabChanged(int index)
{
    if (m_stack && index >= 0 && index < m_stack->count()) {
        m_stack->setCurrentIndex(index);
    }

    // Show 'Save to library' checkbox only when creating new items in Import (1) or Draw (2)
    if (m_chkSaveToLibrary) {
        m_chkSaveToLibrary->setVisible(index == 1 || index == 2);
    }
    if (m_btnOk) {
        if (index == 0) {
            m_btnOk->setText(tr("Apply ➔"));
            m_btnOk->setEnabled(m_listSaved && !m_listSaved->selectedItems().isEmpty());
        } else if (index == 1) {
            m_btnOk->setText(tr("Save && Apply ➔"));
            m_btnOk->setEnabled(!m_processedImportedImage.isNull());
        } else if (index == 2) {
            m_btnOk->setText(tr("Save && Apply ➔"));
            m_btnOk->setEnabled(true);
        } else if (index == 3) {
            m_btnOk->setText(tr("Open Hub ➔"));
            m_btnOk->setEnabled(true);
        }
    }
}

void PdfSignatureDialog::onColorChanged(const QColor &color)
{
    if (m_canvas) {
        m_canvas->setStrokeColor(color);
    }
    if (m_btnColorBlack && m_btnColorBlue) {
        const bool isBlack = (color == Qt::black);
        m_btnColorBlack->setStyleSheet(QStringLiteral("background-color: #000000; border-radius: 12px; border: 2px solid %1;")
                                           .arg(isBlack ? QStringLiteral("#38BDF8") : QStringLiteral("#64748B")));
        m_btnColorBlue->setStyleSheet(QStringLiteral("background-color: #1D4ED8; border-radius: 12px; border: 2px solid %1;")
                                          .arg(isBlack ? QStringLiteral("#64748B") : QStringLiteral("#38BDF8")));
    }
}

void PdfSignatureDialog::onBrowseImageClicked()
{
    QString path = QFileDialog::getOpenFileName(
        this,
        tr("Select Signature or Emblem Image"),
        QString(),
        tr("Images (*.png *.jpg *.jpeg *.bmp *.webp *.tiff);;All Files (*)")
    );
    if (!path.isEmpty()) {
        m_importedSourcePath = path;
        m_rawImportedImage.load(path);
        processImportedImage();
        if (m_btnOk && m_stack && m_stack->currentIndex() == 1) {
            m_btnOk->setEnabled(!m_processedImportedImage.isNull());
        }
    }
}

void PdfSignatureDialog::onThresholdSliderChanged(int /*value*/)
{
    processImportedImage();
}

void PdfSignatureDialog::processImportedImage()
{
    if (m_rawImportedImage.isNull() || !m_lblImagePreview || !m_sliderThreshold || !m_chkAutoRemoveWhite) {
        return;
    }

    if (!m_chkAutoRemoveWhite->isChecked()) {
        m_processedImportedImage = m_rawImportedImage.convertToFormat(QImage::Format_ARGB32);
    } else {
        int tolerance = m_sliderThreshold->value();
        bool contiguous = m_chkContiguousOnly ? m_chkContiguousOnly->isChecked() : true;
        m_processedImportedImage = ImageProcessor::instantAlpha(
            m_rawImportedImage,
            m_targetKeyColor,
            tolerance,
            contiguous,
            m_seedPoint,
            14
        );
    }

    // Render with 8x8 checkerboard pattern to visualize transparency
    QSize targetSize = m_lblImagePreview->size() - QSize(20, 20);
    if (targetSize.width() < 10 || targetSize.height() < 10) {
        targetSize = QSize(360, 160);
    }
    QImage scaled = m_processedImportedImage.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    QPixmap previewPix(scaled.size());
    QPainter p(&previewPix);
    const int checkSize = 8;
    for (int y = 0; y < scaled.height(); y += checkSize) {
        for (int x = 0; x < scaled.width(); x += checkSize) {
            bool isDarkCheck = ((x / checkSize) + (y / checkSize)) % 2 == 1;
            p.fillRect(x, y, checkSize, checkSize, isDarkCheck ? QColor(QStringLiteral("#E2E8F0")) : QColor(QStringLiteral("#FFFFFF")));
        }
    }
    p.drawImage(0, 0, scaled);
    p.end();

    m_lblImagePreview->setPixmap(previewPix);
}

bool PdfSignatureDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_lblImagePreview && event->type() == QEvent::MouseButtonPress) {
        auto *mouseEvent = static_cast<QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::LeftButton && !m_rawImportedImage.isNull()) {
            QPixmap currentPix = m_lblImagePreview->pixmap();
            if (!currentPix.isNull()) {
                QRect pixRect = QStyle::alignedRect(
                    Qt::LeftToRight, Qt::AlignCenter, currentPix.size(), m_lblImagePreview->rect());
                QPoint clickPos = mouseEvent->pos();
                if (pixRect.contains(clickPos)) {
                    QPoint localPt = clickPos - pixRect.topLeft();
                    double scaleX = static_cast<double>(m_rawImportedImage.width()) / currentPix.width();
                    double scaleY = static_cast<double>(m_rawImportedImage.height()) / currentPix.height();
                    int imgX = std::clamp(static_cast<int>(localPt.x() * scaleX), 0, m_rawImportedImage.width() - 1);
                    int imgY = std::clamp(static_cast<int>(localPt.y() * scaleY), 0, m_rawImportedImage.height() - 1);

                    m_targetKeyColor = m_rawImportedImage.pixelColor(imgX, imgY);
                    m_seedPoint = QPoint(imgX, imgY);
                    if (m_btnResetKeyColor) {
                        m_btnResetKeyColor->setText(tr("Key: %1").arg(m_targetKeyColor.name().toUpper()));
                        m_btnResetKeyColor->setStyleSheet(QStringLiteral(
                            "background-color: %1; color: %2; font-weight: bold; "
                            "padding: 5px 10px; border: 1px solid #94A3B8; border-radius: 7px; font-size: 11.5px;")
                            .arg(m_targetKeyColor.name())
                            .arg(m_targetKeyColor.lightness() > 128 ? QStringLiteral("#000000") : QStringLiteral("#FFFFFF")));
                    }
                    processImportedImage();
                    return true;
                }
            }
        }
    }
    return QDialog::eventFilter(watched, event);
}

void PdfSignatureDialog::loadSavedSignatures()
{
    m_listSaved->clear();
    QDir dir(signaturesDirPath());
    QStringList filters;
    filters << QStringLiteral("*.png");
    QFileInfoList files = dir.entryInfoList(filters, QDir::Files, QDir::Time);

    for (const auto &fi : files) {
        QPixmap pix(fi.absoluteFilePath());
        if (!pix.isNull()) {
            QIcon icon(pix);
            auto item = new QListWidgetItem(icon, fi.completeBaseName(), m_listSaved);
            item->setData(Qt::UserRole, fi.absoluteFilePath());
        }
    }

    bool hasItems = (m_listSaved->count() > 0);
    m_listSaved->setVisible(hasItems);
    if (m_lblEmptySaved) {
        m_lblEmptySaved->setVisible(!hasItems);
    }
    if (hasItems) {
        m_listSaved->setCurrentRow(0);
    }
    onSavedItemSelectionChanged();
}

void PdfSignatureDialog::onSavedItemSelectionChanged()
{
    bool hasSelection = !m_listSaved->selectedItems().isEmpty();
    m_btnDeleteSaved->setEnabled(hasSelection);
    if (m_stack && m_stack->currentIndex() == 0 && m_btnOk) {
        m_btnOk->setEnabled(hasSelection);
    }
}

void PdfSignatureDialog::onDeleteSavedClicked()
{
    auto items = m_listSaved->selectedItems();
    if (items.isEmpty()) return;

    QString path = items.first()->data(Qt::UserRole).toString();
    if (QFile::remove(path)) {
        delete items.first();
    }
    loadSavedSignatures();
}

void PdfSignatureDialog::onAcceptClicked()
{
    const int currentTab = m_stack ? m_stack->currentIndex() : 0;
    if (currentTab == 3) {
        m_cryptoSigRequested = true;
        accept();
        return;
    }

    QImage result;

    if (currentTab == 0) {
        auto items = m_listSaved->selectedItems();
        if (items.isEmpty()) {
            FramelessDialog::showMessage(this, tr("Select Item"), tr("Please select a saved signature or emblem from the list."), MessageSeverity::Warning);
            return;
        }
        QString path = items.first()->data(Qt::UserRole).toString();
        result.load(path);
    } else if (currentTab == 1) {
        if (m_processedImportedImage.isNull()) {
            FramelessDialog::showMessage(this, tr("No Image"), tr("Please select an image file first."), MessageSeverity::Warning);
            return;
        }
        result = m_processedImportedImage;
    } else if (currentTab == 2) {
        if (m_canvas->isEmpty()) {
            FramelessDialog::showMessage(this, tr("Empty Canvas"), tr("Please draw your signature on the canvas first."), MessageSeverity::Warning);
            return;
        }
        result = m_canvas->renderSignatureImage();
    }

    if (result.isNull()) {
        FramelessDialog::showMessage(this, tr("Error"), tr("Failed to generate signature or emblem image."), MessageSeverity::Error);
        return;
    }

    m_finalSignature = result;

    // Save to user's personal library if created in Import (1) or Draw (2) tab
    if (currentTab != 0 && m_chkSaveToLibrary->isChecked()) {
        QString filename = QStringLiteral("sig_%1.png").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss_zzz")));
        QString savePath = signaturesDirPath() + QStringLiteral("/") + filename;
        m_finalSignature.save(savePath, "PNG");
    }

    accept();
}
