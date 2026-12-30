/**
 * @file pdf_history_widget.cpp
 * @brief Implementation of photo-first PdfHistoryWidget, PdfHistoryCard, and floating hover zoom preview.
 */

#include "pdf_history_widget.h"
#include "core/services/theme_manager.h"

#include <QDateTime>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHideEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>

PdfHistoryCard::PdfHistoryCard(const PdfHistoryStep &step, QWidget *parent)
    : QFrame(parent)
    , m_step(step)
{
    // Photo-first edge-to-edge card: maximizes preview image size without redundant headers/timestamps
    setFixedSize(152, 188);
    setCursor(Qt::PointingHandCursor);
    setObjectName(QStringLiteral("PdfHistoryCard"));

    updateStyle(false);

    const bool isLight = !ThemeManager::isDarkTheme();

    auto *cardLayout = new QVBoxLayout(this);
    cardLayout->setContentsMargins(4, 4, 4, 4);
    cardLayout->setSpacing(3);

    // 1. Edge-to-edge Thumbnail Preview (no inner border or wasted padding)
    m_lblThumbnail = new QLabel(this);
    constexpr int kThumbW = 144;
    constexpr int kThumbH = 160;
    m_lblThumbnail->setFixedSize(kThumbW, kThumbH);
    m_lblThumbnail->setAlignment(Qt::AlignCenter);
    m_lblThumbnail->setStyleSheet(QStringLiteral("background: transparent; border: none;"));

    if (!m_step.thumbnail.isNull()) {
        const qreal dpr = qMax(1.0, devicePixelRatioF());
        QPixmap scaled = m_step.thumbnail.scaled(
            qRound(kThumbW * dpr),
            qRound(kThumbH * dpr),
            Qt::KeepAspectRatio,
            Qt::SmoothTransformation);
        scaled.setDevicePixelRatio(dpr);
        m_lblThumbnail->setPixmap(scaled);
    } else {
        m_lblThumbnail->setText(tr("📄"));
        m_lblThumbnail->setStyleSheet(QStringLiteral("background: transparent; border: none; font-size: 32px;"));
    }
    cardLayout->addWidget(m_lblThumbnail, 1, Qt::AlignCenter);

    // 2. Single compact caption line (description only; active state highlighted in accent color)
    m_lblTitle = new QLabel(this);
    m_lblTitle->setAlignment(Qt::AlignCenter);
    m_lblTitle->setFixedHeight(16);
    QFont f = m_lblTitle->font();
    f.setPointSize(8);
    f.setBold(m_step.isCurrent);
    m_lblTitle->setFont(f);
    QFontMetrics fm(f);
    const QString labelText = m_step.isCurrent
                                  ? QStringLiteral("● ") + m_step.description
                                  : m_step.description;
    m_lblTitle->setText(fm.elidedText(labelText, Qt::ElideRight, 140));
    m_lblTitle->setStyleSheet(isLight
        ? (m_step.isCurrent ? QStringLiteral("background: transparent; color: #0284C7; font-weight: 700;")
                            : QStringLiteral("background: transparent; color: #334155;"))
        : (m_step.isCurrent ? QStringLiteral("background: transparent; color: #38BDF8; font-weight: 700;")
                            : QStringLiteral("background: transparent; color: #CBD5E1;")));
    cardLayout->addWidget(m_lblTitle);
}

void PdfHistoryCard::updateStyle(bool hovered)
{
    const bool isLight = !ThemeManager::isDarkTheme();
    QString bgColor;
    QString borderColor;
    int borderWidth = 1;

    if (m_step.isCurrent) {
        bgColor = isLight ? QStringLiteral("rgba(2, 132, 199, 0.12)") : QStringLiteral("rgba(56, 189, 248, 0.16)");
        borderColor = isLight ? QStringLiteral("#0284C7") : QStringLiteral("#38BDF8");
        borderWidth = 2;
    } else if (hovered) {
        bgColor = isLight ? QStringLiteral("rgba(15, 23, 42, 0.08)") : QStringLiteral("rgba(255, 255, 255, 0.10)");
        borderColor = isLight ? QStringLiteral("rgba(2, 132, 199, 0.55)") : QStringLiteral("rgba(56, 189, 248, 0.55)");
    } else {
        bgColor = isLight ? QStringLiteral("rgba(15, 23, 42, 0.035)") : QStringLiteral("rgba(255, 255, 255, 0.04)");
        borderColor = isLight ? QStringLiteral("rgba(15, 23, 42, 0.10)") : QStringLiteral("rgba(255, 255, 255, 0.09)");
    }

    setStyleSheet(QString(
        "QFrame#PdfHistoryCard {"
        "   background: %1;"
        "   border: %2px solid %3;"
        "   border-radius: 9px;"
        "}"
    ).arg(bgColor, QString::number(borderWidth), borderColor));
}

void PdfHistoryCard::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        emit clicked(m_step.index);
        event->accept();
        return;
    }
    QFrame::mousePressEvent(event);
}

void PdfHistoryCard::enterEvent(QEnterEvent *event)
{
    Q_UNUSED(event);
    updateStyle(true);
    emit hovered(this);
}

void PdfHistoryCard::leaveEvent(QEvent *event)
{
    Q_UNUSED(event);
    updateStyle(false);
    emit unhovered(this);
}

// =============================================================================
// PdfHistoryWidget implementation
// =============================================================================

PdfHistoryWidget::PdfHistoryWidget(QWidget *parent)
    : FramelessDialog(parent)
{
    setWindowTitle(tr("🎞️ Visual History & Document Timeline"));
    setMinimumWidth(840);
    resize(858, 460);

    auto *mainLayout = contentLayout();
    mainLayout->setContentsMargins(4, 2, 4, 4);
    mainLayout->setSpacing(4);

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

    // Floating click-through hover zoom popup (can extend cleanly beyond compact dialog edges)
    m_hoverPopup = new QFrame(this, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    m_hoverPopup->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_hoverPopup->setAttribute(Qt::WA_ShowWithoutActivating, true);
    m_hoverPopup->setObjectName(QStringLiteral("HistoryHoverPopup"));
    auto *popLay = new QVBoxLayout(m_hoverPopup);
    popLay->setContentsMargins(8, 8, 8, 8);
    popLay->setSpacing(6);

    m_hoverImgLabel = new QLabel(m_hoverPopup);
    m_hoverImgLabel->setAlignment(Qt::AlignCenter);
    m_hoverImgLabel->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
    popLay->addWidget(m_hoverImgLabel, 1, Qt::AlignCenter);

    m_hoverCaptionLabel = new QLabel(m_hoverPopup);
    m_hoverCaptionLabel->setAlignment(Qt::AlignCenter);
    m_hoverCaptionLabel->setStyleSheet(QStringLiteral("background: transparent; border: none; font-size: 11px; font-weight: 600;"));
    popLay->addWidget(m_hoverCaptionLabel);
    m_hoverPopup->hide();

    m_hoverTimer = new QTimer(this);
    m_hoverTimer->setSingleShot(true);
    m_hoverTimer->setInterval(120);
    connect(m_hoverTimer, &QTimer::timeout, this, [this]() {
        if (m_hoveredCard) {
            showHoverPreviewFor(m_hoveredCard);
        }
    });

    connect(m_scrollArea->verticalScrollBar(), &QScrollBar::valueChanged, this, [this]() {
        hideHoverPreview();
    });

    updateTheme();
}

PdfHistoryWidget::~PdfHistoryWidget()
{
    hideHoverPreview();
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

    if (m_hoverPopup) {
        const QString popBg = isLight ? QStringLiteral("#ffffff") : QStringLiteral("#181c24");
        const QString popBorder = isLight ? QStringLiteral("rgba(2, 132, 199, 0.55)") : QStringLiteral("rgba(56, 189, 248, 0.55)");
        m_hoverPopup->setStyleSheet(QStringLiteral(
            "QFrame#HistoryHoverPopup { background: %1; border: 1.5px solid %2; border-radius: 12px; }"
        ).arg(popBg, popBorder));
        if (m_hoverCaptionLabel) {
            m_hoverCaptionLabel->setStyleSheet(QStringLiteral(
                "background: transparent; color: %1; font-size: 11px; font-weight: 600;"
            ).arg(textCol));
        }
    }
}

void PdfHistoryWidget::showHoverPreviewFor(PdfHistoryCard *card)
{
    if (!card || !m_hoverPopup || !m_hoverImgLabel || !m_hoverCaptionLabel || !isVisible()) {
        return;
    }

    const PdfHistoryStep &st = card->step();
    if (st.thumbnail.isNull()) {
        hideHoverPreview();
        return;
    }

    constexpr int kPreviewMaxW = 300;
    constexpr int kPreviewMaxH = 360;
    const qreal dpr = qMax(1.0, devicePixelRatioF());
    QPixmap big = st.thumbnail.scaled(
        qRound(kPreviewMaxW * dpr),
        qRound(kPreviewMaxH * dpr),
        Qt::KeepAspectRatio,
        Qt::SmoothTransformation);
    big.setDevicePixelRatio(dpr);
    m_hoverImgLabel->setPixmap(big);

    const QString stepTag = st.isCurrent ? tr("● Active") : tr("Step %1").arg(st.index + 1);
    const QString timeStr = st.timestamp.toString(QStringLiteral("hh:mm:ss"));
    m_hoverCaptionLabel->setText(QStringLiteral("%1  •  %2  •  %3").arg(stepTag, st.description, timeStr));

    m_hoverPopup->adjustSize();

    // Position beside the hovered card (prefer right side, flip to left if near screen edge)
    const QRect cardGlobal(card->mapToGlobal(QPoint(0, 0)), card->size());
    QRect avail(0, 0, 1920, 1080);
    if (QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen()) {
        avail = scr->availableGeometry();
    }

    const QSize popSz = m_hoverPopup->size();
    int x = cardGlobal.right() + 12;
    if (x + popSz.width() > avail.right() - 8) {
        x = cardGlobal.left() - popSz.width() - 12;
    }
    x = qBound(avail.left() + 8, x, qMax(avail.left() + 8, avail.right() - popSz.width() - 8));

    int y = cardGlobal.center().y() - popSz.height() / 2;
    y = qBound(avail.top() + 8, y, qMax(avail.top() + 8, avail.bottom() - popSz.height() - 8));

    m_hoverPopup->move(x, y);
    m_hoverPopup->show();
    m_hoverPopup->raise();
}

void PdfHistoryWidget::hideHoverPreview()
{
    if (m_hoverTimer) {
        m_hoverTimer->stop();
    }
    m_hoveredCard = nullptr;
    if (m_hoverPopup && m_hoverPopup->isVisible()) {
        m_hoverPopup->hide();
    }
}

void PdfHistoryWidget::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        hideHoverPreview();
        reject();
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

void PdfHistoryWidget::hideEvent(QHideEvent *event)
{
    hideHoverPreview();
    FramelessDialog::hideEvent(event);
}

void PdfHistoryWidget::setHistorySteps(const QList<PdfHistoryStep> &steps)
{
    hideHoverPreview();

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
        resize(858, 240);
        return;
    }

    setWindowTitle(tr("🎞️ Visual History & Document Timeline (%1 steps)").arg(steps.size()));

    int pos = 0;
    for (int i = steps.size() - 1; i >= 0; --i, ++pos) {
        auto *card = new PdfHistoryCard(steps[i], m_cardContainer);
        connect(card, &PdfHistoryCard::clicked, this, [this](int idx) {
            hideHoverPreview();
            emit stepSelected(idx);
            accept();
        });
        connect(card, &PdfHistoryCard::hovered, this, [this](PdfHistoryCard *c) {
            m_hoveredCard = c;
            if (m_hoverPopup && m_hoverPopup->isVisible()) {
                // Already open: update immediately for instant fluid scrubbing across cards
                showHoverPreviewFor(c);
            } else if (m_hoverTimer) {
                m_hoverTimer->start();
            }
        });
        connect(card, &PdfHistoryCard::unhovered, this, [this](PdfHistoryCard *c) {
            if (m_hoveredCard == c) {
                hideHoverPreview();
            }
        });
        const int row = pos / kGridColumns;
        const int col = pos % kGridColumns;
        m_cardLayout->addWidget(card, row, col);
    }

    const int rows = (steps.size() + kGridColumns - 1) / kGridColumns;
    const int visibleRows = qMin(rows, 3);
    int targetHeight = 84 + visibleRows * 188 + qMax(0, visibleRows - 1) * 10;
    if (QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen()) {
        targetHeight = qMin(targetHeight, static_cast<int>(scr->availableGeometry().height() * 0.80));
    }
    resize(858, targetHeight);
}
