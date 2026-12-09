/**
 * @file pdf_history_widget.cpp
 * @brief Implementation of PdfHistoryWidget and PdfHistoryCard.
 */

#include "pdf_history_widget.h"
#include <QPainter>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QDateTime>
#include <QFontMetrics>
#include <QScrollBar>
#include <QGuiApplication>
#include <QScreen>
#include "core/services/theme_manager.h"

PdfHistoryCard::PdfHistoryCard(const PdfHistoryStep &step, QWidget *parent)
    : QFrame(parent)
    , m_stepIndex(step.index)
    , m_isCurrent(step.isCurrent)
{
    // Uniform compact card size so rows align cleanly in the grid
    setFixedSize(150, 182);
    setCursor(Qt::PointingHandCursor);
    setObjectName(QStringLiteral("PdfHistoryCard"));

    updateStyle(false);

    const bool isLight = !ThemeManager::isDarkTheme();

    auto *cardLayout = new QVBoxLayout(this);
    cardLayout->setContentsMargins(6, 6, 6, 6);
    cardLayout->setSpacing(4);

    // 1. Active badge or step number header
    m_lblBadge = new QLabel(this);
    m_lblBadge->setAlignment(Qt::AlignCenter);
    m_lblBadge->setFixedHeight(16);
    if (m_isCurrent) {
        m_lblBadge->setText(tr("● Active"));
        m_lblBadge->setStyleSheet(isLight
            ? QStringLiteral("font-size: 10px; font-weight: bold; color: #0284C7;")
            : QStringLiteral("font-size: 10px; font-weight: bold; color: #38BDF8;"));
    } else {
        m_lblBadge->setText(tr("Step %1").arg(step.index + 1));
        m_lblBadge->setStyleSheet(isLight
            ? QStringLiteral("font-size: 10px; color: rgba(0, 0, 0, 0.55); font-weight: 500;")
            : QStringLiteral("font-size: 10px; color: rgba(255, 255, 255, 0.55); font-weight: 500;"));
    }
    cardLayout->addWidget(m_lblBadge);

    // 2. Compact Thumbnail Preview
    m_lblThumbnail = new QLabel(this);
    constexpr int kThumbW = 134;
    constexpr int kThumbH = 106;
    m_lblThumbnail->setFixedSize(kThumbW, kThumbH);
    m_lblThumbnail->setAlignment(Qt::AlignCenter);

    m_lblThumbnail->setStyleSheet(QString(
        "background-color: %1;"
        "border: 1px solid %2;"
        "border-radius: 6px;"
    ).arg(isLight ? QStringLiteral("#FFFFFF") : QStringLiteral("#18181B"),
          isLight ? QStringLiteral("rgba(0, 0, 0, 0.12)") : QStringLiteral("rgba(255, 255, 255, 0.12)")));

    if (!step.thumbnail.isNull()) {
        m_lblThumbnail->setPixmap(
            step.thumbnail.scaled(kThumbW - 4, kThumbH - 4, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    } else {
        m_lblThumbnail->setText(tr("📄"));
        m_lblThumbnail->setStyleSheet(m_lblThumbnail->styleSheet() + QStringLiteral("font-size: 28px;"));
    }
    cardLayout->addWidget(m_lblThumbnail, 0, Qt::AlignCenter);

    // 3. Action Description (elided to fit card width)
    m_lblTitle = new QLabel(this);
    m_lblTitle->setAlignment(Qt::AlignCenter);
    m_lblTitle->setFixedHeight(18);
    QFont f = m_lblTitle->font();
    f.setPointSize(9);
    f.setBold(m_isCurrent);
    m_lblTitle->setFont(f);
    QFontMetrics fm(f);
    m_lblTitle->setText(fm.elidedText(step.description, Qt::ElideRight, 134));
    m_lblTitle->setToolTip(step.description);
    m_lblTitle->setStyleSheet(isLight
        ? (m_isCurrent ? QStringLiteral("color: #0284C7; font-weight: bold;") : QStringLiteral("color: #1F2937;"))
        : (m_isCurrent ? QStringLiteral("color: #38BDF8; font-weight: bold;") : QStringLiteral("color: #F3F4F6;")));
    cardLayout->addWidget(m_lblTitle);

    // 4. Timestamp
    m_lblTime = new QLabel(step.timestamp.toString(QStringLiteral("hh:mm:ss")), this);
    m_lblTime->setAlignment(Qt::AlignCenter);
    m_lblTime->setFixedHeight(14);
    m_lblTime->setStyleSheet(isLight
        ? QStringLiteral("font-size: 9px; color: rgba(0, 0, 0, 0.45);")
        : QStringLiteral("font-size: 9px; color: rgba(255, 255, 255, 0.45);"));
    cardLayout->addWidget(m_lblTime);
}

void PdfHistoryCard::updateStyle(bool hovered)
{
    bool isLight = !ThemeManager::isDarkTheme();

    QString bgColor;
    QString borderColor;
    int borderWidth = m_isCurrent ? 2 : 1;

    if (m_isCurrent) {
        bgColor = isLight
            ? QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(56, 189, 248, 0.22), stop:1 rgba(37, 99, 235, 0.14))")
            : QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(56, 189, 248, 0.28), stop:1 rgba(37, 99, 235, 0.18))");
        borderColor = isLight ? QStringLiteral("#0284c7") : QStringLiteral("#38bdf8");
    } else if (hovered) {
        bgColor = isLight ? QStringLiteral("rgba(56, 189, 248, 0.12)") : QStringLiteral("rgba(56, 189, 248, 0.18)");
        borderColor = isLight ? QStringLiteral("rgba(2, 132, 199, 0.65)") : QStringLiteral("rgba(56, 189, 248, 0.70)");
    } else {
        bgColor = isLight ? QStringLiteral("rgba(255, 255, 255, 0.72)") : QStringLiteral("rgba(30, 41, 59, 0.65)");
        borderColor = isLight ? QStringLiteral("rgba(15, 23, 42, 0.10)") : QStringLiteral("rgba(255, 255, 255, 0.12)");
    }

    setStyleSheet(QString(
        "QFrame#PdfHistoryCard {"
        "   background: %1;"
        "   border: %2px solid %3;"
        "   border-radius: 10px;"
        "}"
    ).arg(bgColor, QString::number(borderWidth), borderColor));
}

void PdfHistoryCard::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        emit clicked(m_stepIndex);
        event->accept();
        return;
    }
    QFrame::mousePressEvent(event);
}

void PdfHistoryCard::enterEvent(QEnterEvent *event)
{
    Q_UNUSED(event);
    updateStyle(true);
}

void PdfHistoryCard::leaveEvent(QEvent *event)
{
    Q_UNUSED(event);
    updateStyle(false);
}

// =============================================================================
// PdfHistoryWidget implementation
// =============================================================================

PdfHistoryWidget::PdfHistoryWidget(QWidget *parent)
    : FramelessDialog(parent)
{
    setWindowTitle(tr("🎞️ Visual History & Document Timeline"));
    // Wide enough for 5 compact cards + spacing + vertical scrollbar
    setMinimumWidth(840);
    resize(852, 460);

    auto *mainLayout = contentLayout();
    mainLayout->setContentsMargins(4, 2, 4, 4);
    mainLayout->setSpacing(4);

    // Vertical Scroll Area hosting the multi-row snapshot grid
    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->setWidgetResizable(true);

    m_cardContainer = new QWidget(m_scrollArea);
    m_cardContainer->setObjectName(QStringLiteral("PdfHistoryCardContainer"));
    m_cardLayout = new QGridLayout(m_cardContainer);
    m_cardLayout->setContentsMargins(4, 4, 4, 4);
    m_cardLayout->setHorizontalSpacing(10);
    m_cardLayout->setVerticalSpacing(10);
    m_cardLayout->setAlignment(Qt::AlignTop | Qt::AlignLeft);

    m_lblEmpty = new QLabel(tr("No modification history available yet."), m_cardContainer);
    m_lblEmpty->setAlignment(Qt::AlignCenter);
    m_cardLayout->addWidget(m_lblEmpty, 0, 0);

    m_scrollArea->setWidget(m_cardContainer);
    mainLayout->addWidget(m_scrollArea, 1);

    updateTheme();
}

void PdfHistoryWidget::updateTheme()
{
    const bool isLight = !ThemeManager::isDarkTheme();
    const QString textCol = isLight ? QStringLiteral("#0f172a") : QStringLiteral("#f8fafc");
    const QString borderCol = isLight ? QStringLiteral("rgba(15, 23, 42, 0.14)") : QStringLiteral("rgba(255, 255, 255, 0.16)");
    const QString scrollHandle = isLight ? QStringLiteral("rgba(100, 116, 139, 0.42)") : QStringLiteral("rgba(148, 163, 184, 0.38)");

    setStyleSheet(QString(
        "QScrollArea, QWidget#qt_scrollarea_viewport, QWidget#PdfHistoryCardContainer {"
        "   background: transparent;"
        "   border: none;"
        "}"
        "QLabel {"
        "   color: %2;"
        "   background: transparent;"
        "}"
        "QToolButton {"
        "   background: rgba(148, 163, 184, 0.14);"
        "   border: 1px solid %1;"
        "   border-radius: 14px;"
        "   color: %2;"
        "   font-weight: bold;"
        "   font-size: 13px;"
        "}"
        "QToolButton:hover {"
        "   background-color: rgba(239, 68, 68, 0.25);"
        "   border-color: rgba(248, 113, 113, 0.55);"
        "}"
        "QScrollBar:vertical {"
        "   width: 8px;"
        "   background: transparent;"
        "   margin: 4px 0px 4px 0px;"
        "}"
        "QScrollBar::handle:vertical {"
        "   background: %3;"
        "   min-height: 24px;"
        "   border-radius: 4px;"
        "}"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {"
        "   height: 0px;"
        "}"
    ).arg(borderCol, textCol, scrollHandle));
}

void PdfHistoryWidget::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        reject();
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

void PdfHistoryWidget::setHistorySteps(const QList<PdfHistoryStep> &steps)
{
    // Clear previous cards immediately so no ghost cards overlap
    while (QLayoutItem *item = m_cardLayout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->setParent(nullptr);
            delete w;
        }
        delete item;
    }

    if (steps.isEmpty()) {
        m_lblEmpty = new QLabel(tr("No modification history available yet."), m_cardContainer);
        m_lblEmpty->setAlignment(Qt::AlignCenter);
        m_cardLayout->addWidget(m_lblEmpty, 0, 0);
        setWindowTitle(tr("🎞️ Visual History & Document Timeline"));
        resize(852, 240);
        return;
    }

    setWindowTitle(tr("🎞️ Visual History & Document Timeline (%1 steps)").arg(steps.size()));

    // Populate grid newest-first (most recent edit at top-left, going backwards in time)
    int pos = 0;
    for (int i = steps.size() - 1; i >= 0; --i, ++pos) {
        auto *card = new PdfHistoryCard(steps[i], m_cardContainer);
        connect(card, &PdfHistoryCard::clicked, this, [this](int idx) {
            emit stepSelected(idx);
            accept();
        });
        const int row = pos / kGridColumns;
        const int col = pos % kGridColumns;
        m_cardLayout->addWidget(card, row, col);
    }

    // Fit height cleanly to the number of rows (up to 3 rows visible at once, then wheel-scroll)
    const int rows = (steps.size() + kGridColumns - 1) / kGridColumns;
    const int visibleRows = qMin(rows, 3);
    int targetHeight = 84 + visibleRows * 182 + qMax(0, visibleRows - 1) * 10;
    if (QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen()) {
        targetHeight = qMin(targetHeight, static_cast<int>(scr->availableGeometry().height() * 0.80));
    }
    resize(852, targetHeight);

    // Always start scrolled at the top (newest modifications)
    if (QScrollBar *vbar = m_scrollArea->verticalScrollBar()) {
        vbar->setValue(0);
    }
}
