/**
 * @file pdf_transform_box.cpp
 * @brief Core setup, item mode configuration, and font badge handling for PdfTransformBox.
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


PdfTransformBox::PdfTransformBox(QWidget *parent)
    : QWidget(parent)
    , m_itemType(PdfTransformItemType::Text)
    , m_boxRect(100, 100, 200, 80)
    , m_activeHandle(None)
    , m_whiteout(false)
    , m_textBgMode(PdfTextBgMode::Transparent)
    , m_angle(0.0)
    , m_opacity(1.0)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, false);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    hide();

    // Minimalist floating micro-pill toolbar (icon-only quick actions)
    m_toolbar = new QWidget(this);
    m_toolbar->setStyleSheet(
        "QWidget { background-color: rgba(15, 23, 42, 0.90); border: 1px solid rgba(56, 189, 248, 0.55); border-radius: 12px; }"
        "QToolTip { background-color: #1E293B; color: #F8FAFC; border: 1px solid #38BDF8; border-radius: 4px; padding: 4px 6px; font-size: 11px; }"
        "QPushButton { background: transparent; border: none; font-size: 12px; font-weight: 700; padding: 0px; min-width: 20px; min-height: 20px; border-radius: 10px; color: #F1F5F9; }"
        "QPushButton:hover { background-color: rgba(255, 255, 255, 0.14); }"
        "QPushButton#BtnApply { color: #4ADE80; }"
        "QPushButton#BtnApply:hover { background-color: rgba(74, 222, 128, 0.20); }"
        "QPushButton#BtnCancel { color: #F87171; }"
        "QPushButton#BtnCancel:hover { background-color: rgba(248, 113, 113, 0.20); }"
        "QPushButton#BtnCopyArea { color: #FBBF24; }"
    );
    m_toolbar->setFixedHeight(24);

    auto shadow = new QGraphicsDropShadowEffect(m_toolbar);
    shadow->setBlurRadius(8);
    shadow->setColor(QColor(0, 0, 0, 120));
    shadow->setOffset(0, 2);
    m_toolbar->setGraphicsEffect(shadow);

    QHBoxLayout *tbLayout = new QHBoxLayout(m_toolbar);
    tbLayout->setContentsMargins(4, 2, 4, 2);
    tbLayout->setSpacing(2);

    m_toolbar->installEventFilter(this);

    // Hidden legacy controls kept for signal/slot backwards compatibility
    m_btnEdit = new QPushButton(m_toolbar);
    m_btnEdit->setObjectName(QStringLiteral("BtnEdit"));
    m_btnEdit->setVisible(false);
    connect(m_btnEdit, &QPushButton::clicked, this, [this]() {
        if (m_itemType == PdfTransformItemType::Text) {
            if (m_isPlacementMode) {
                emit editRequested();
            } else {
                setPlacementMode(true);
            }
        } else {
            emit editRequested();
        }
    });

    m_btnRedactBlack = new QPushButton(m_toolbar);
    m_btnRedactBlack->setObjectName(QStringLiteral("BtnRedactBlack"));
    m_btnRedactBlack->setFixedSize(16, 16);
    m_btnRedactBlack->setCursor(Qt::PointingHandCursor);
    m_btnRedactBlack->setToolTip(tr("Black Redaction"));
    m_btnRedactBlack->setVisible(false);
    connect(m_btnRedactBlack, &QPushButton::clicked, this, [this]() { setRedactionColor(Qt::black); });

    m_btnRedactWhite = new QPushButton(m_toolbar);
    m_btnRedactWhite->setObjectName(QStringLiteral("BtnRedactWhite"));
    m_btnRedactWhite->setFixedSize(16, 16);
    m_btnRedactWhite->setCursor(Qt::PointingHandCursor);
    m_btnRedactWhite->setToolTip(tr("White Redaction"));
    m_btnRedactWhite->setVisible(false);
    connect(m_btnRedactWhite, &QPushButton::clicked, this, [this]() { setRedactionColor(Qt::white); });

    m_btnRedactGray = new QPushButton(m_toolbar);
    m_btnRedactGray->setObjectName(QStringLiteral("BtnRedactGray"));
    m_btnRedactGray->setFixedSize(16, 16);
    m_btnRedactGray->setCursor(Qt::PointingHandCursor);
    m_btnRedactGray->setToolTip(tr("Gray Redaction"));
    m_btnRedactGray->setVisible(false);
    connect(m_btnRedactGray, &QPushButton::clicked, this, [this]() { setRedactionColor(QColor(128, 128, 128)); });

    m_btnRedactCustom = new QPushButton(QStringLiteral("🎨"), m_toolbar);
    m_btnRedactCustom->setObjectName(QStringLiteral("BtnRedactCustom"));
    m_btnRedactCustom->setFixedSize(18, 18);
    m_btnRedactCustom->setCursor(Qt::PointingHandCursor);
    m_btnRedactCustom->setToolTip(tr("Custom Color Redaction..."));
    m_btnRedactCustom->setVisible(false);
    connect(m_btnRedactCustom, &QPushButton::clicked, this, [this]() {
        QColor chosen = QColorDialog::getColor(m_redactionColor, this, tr("Select Redaction Color"));
        if (chosen.isValid()) {
            setRedactionColor(chosen);
        }
    });

    m_btnApply = new QPushButton(QStringLiteral("✓"), m_toolbar);
    m_btnApply->setObjectName(QStringLiteral("BtnApply"));
    m_btnApply->setFixedSize(20, 20);
    m_btnApply->setToolTip(tr("Apply (Enter)"));
    m_btnApply->setCursor(Qt::PointingHandCursor);
    connect(m_btnApply, &QPushButton::clicked, this, &PdfTransformBox::applied);

    m_btnApplyAndContinue = new QPushButton(m_toolbar);
    m_btnApplyAndContinue->setObjectName(QStringLiteral("BtnApplyAndContinue"));
    m_btnApplyAndContinue->setVisible(false);
    connect(m_btnApplyAndContinue, &QPushButton::clicked, this, &PdfTransformBox::applyAndContinue);

    m_btnFitWidth = new QPushButton(QStringLiteral("↔"), m_toolbar);
    m_btnFitWidth->setObjectName(QStringLiteral("BtnFitWidth"));
    m_btnFitWidth->setFixedSize(20, 20);
    m_btnFitWidth->setCursor(Qt::PointingHandCursor);
    m_btnFitWidth->setToolTip(tr("Fit image proportionally across page width"));
    m_btnFitWidth->setVisible(false);
    connect(m_btnFitWidth, &QPushButton::clicked, this, &PdfTransformBox::fitToPageWidth);

    m_btnFitPage = new QPushButton(QStringLiteral("⛶"), m_toolbar);
    m_btnFitPage->setObjectName(QStringLiteral("BtnFitPage"));
    m_btnFitPage->setFixedSize(20, 20);
    m_btnFitPage->setCursor(Qt::PointingHandCursor);
    m_btnFitPage->setToolTip(tr("Fit image proportionally inside printable page area"));
    m_btnFitPage->setVisible(false);
    connect(m_btnFitPage, &QPushButton::clicked, this, &PdfTransformBox::fitToFullPage);

    m_btnCutArea = new QPushButton(QStringLiteral("✂"), m_toolbar);
    m_btnCutArea->setObjectName(QStringLiteral("BtnCutArea"));
    m_btnCutArea->setFixedSize(20, 20);
    m_btnCutArea->setCursor(Qt::PointingHandCursor);
    m_btnCutArea->setToolTip(tr("Cut selected area"));
    m_btnCutArea->setVisible(false);
    connect(m_btnCutArea, &QPushButton::clicked, this, &PdfTransformBox::cutAreaRequested);

    m_btnCopyText = new QPushButton(QStringLiteral("📋"), m_toolbar);
    m_btnCopyText->setObjectName(QStringLiteral("BtnCopyText"));
    m_btnCopyText->setFixedSize(22, 20);
    m_btnCopyText->setCursor(Qt::PointingHandCursor);
    m_btnCopyText->setToolTip(tr("Extract and copy selectable text from area"));
    m_btnCopyText->setVisible(false);
    connect(m_btnCopyText, &QPushButton::clicked, this, &PdfTransformBox::copyAreaTextRequested);

    m_btnCopyArea = new QPushButton(QStringLiteral("🖼"), m_toolbar);
    m_btnCopyArea->setObjectName(QStringLiteral("BtnCopyArea"));
    m_btnCopyArea->setFixedSize(22, 20);
    m_btnCopyArea->setCursor(Qt::PointingHandCursor);
    m_btnCopyArea->setToolTip(tr("Copy selected area to clipboard as image at 300 DPI"));
    m_btnCopyArea->setVisible(false);
    connect(m_btnCopyArea, &QPushButton::clicked, this, &PdfTransformBox::copyAreaRequested);

    m_btnOcrArea = new QPushButton(QStringLiteral("🔍"), m_toolbar);
    m_btnOcrArea->setObjectName(QStringLiteral("BtnOcrArea"));
    m_btnOcrArea->setFixedSize(22, 20);
    m_btnOcrArea->setCursor(Qt::PointingHandCursor);
    m_btnOcrArea->setToolTip(tr("Recognize text in this area using OCR"));
    m_btnOcrArea->setVisible(false);
    connect(m_btnOcrArea, &QPushButton::clicked, this, &PdfTransformBox::ocrAreaRequested);

    m_btnCancel = new QPushButton(QStringLiteral("✕"), m_toolbar);
    m_btnCancel->setObjectName(QStringLiteral("BtnCancel"));
    m_btnCancel->setFixedSize(20, 20);
    m_btnCancel->setToolTip(tr("Cancel (Esc)"));
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &PdfTransformBox::cancelled);

    m_btnFontStatus = new QPushButton(m_toolbar);
    m_btnFontStatus->setObjectName(QStringLiteral("BtnFontStatus"));
    m_btnFontStatus->setCursor(Qt::PointingHandCursor);
    m_btnFontStatus->setVisible(false);
    connect(m_btnFontStatus, &QPushButton::clicked, this, &PdfTransformBox::onFontStatusClicked);

    tbLayout->addWidget(m_btnFontStatus);
    tbLayout->addWidget(m_btnRedactBlack);
    tbLayout->addWidget(m_btnRedactWhite);
    tbLayout->addWidget(m_btnRedactGray);
    tbLayout->addWidget(m_btnRedactCustom);
    tbLayout->addWidget(m_btnFitWidth);
    tbLayout->addWidget(m_btnFitPage);
    tbLayout->addWidget(m_btnCutArea);
    tbLayout->addWidget(m_btnCopyText);
    tbLayout->addWidget(m_btnCopyArea);
    tbLayout->addWidget(m_btnOcrArea);
    tbLayout->addWidget(m_btnApply);
    tbLayout->addWidget(m_btnCancel);

    // Inline canvas text editor
    m_inlineTextEdit = new QTextEdit(this);
    m_inlineTextEdit->setFrameShape(QFrame::NoFrame);
    m_inlineTextEdit->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_inlineTextEdit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_inlineTextEdit->setLineWrapMode(QTextEdit::WidgetWidth);
    m_inlineTextEdit->setAcceptRichText(false);
    m_inlineTextEdit->document()->setDocumentMargin(0);
    m_inlineTextEdit->installEventFilter(this);
    m_inlineTextEdit->hide();

    connect(m_inlineTextEdit, &QTextEdit::textChanged, this, [this]() {
        m_text = m_inlineTextEdit->toPlainText();
        m_isTextModified = true;
        const QStringList lines = m_text.split('\n');
        QFontMetrics fm(screenFont());
        int maxLineW = 0;
        for (const QString &line : lines) {
            maxLineW = std::max(maxLineW, fm.horizontalAdvance(line));
        }
        int extraPad = std::max(16, qRound(fm.height() * 0.5));
        if (maxLineW + extraPad > m_boxRect.width()) {
            m_boxRect.setWidth(maxLineW + extraPad);
        }
        adjustHeightToFitText();
        updateFontStatusBadge();
    });

    updateRedactionColorButtons();
    updateHandles();
}

PdfTransformBox::~PdfTransformBox() = default;

QString PdfTransformBox::text() const
{
    if (m_inlineTextEdit && m_inlineTextEdit->isVisible() && m_itemType == PdfTransformItemType::Text) {
        return m_inlineTextEdit->toPlainText();
    }
    return m_text;
}

void PdfTransformBox::setPlacementMode(bool placementOnly, const QPoint &centerOnPoint,
                                      int suggestedWidth, const QPoint &topLeftPos)
{
    m_isPlacementMode = placementOnly;
    if (placementOnly && m_itemType == PdfTransformItemType::Text) {
        if (m_inlineTextEdit) {
            m_text = m_inlineTextEdit->toPlainText();
            m_inlineTextEdit->hide();
        }
        if (m_btnEdit) {
            m_btnEdit->setVisible(false);
        }

        // Fit box to the actual rendered text with a comfortable margin buffer
        QFontMetrics fm(screenFont());
        QRect textBound = fm.boundingRect(QRect(0, 0, 2400, 2400), m_textAlignment | Qt::TextWordWrap, m_text);

        // Measure maximum line advance
        int maxLineW = 0;
        const QStringList lines = m_text.split('\n');
        for (const QString &line : lines) {
            maxLineW = std::max(maxLineW, fm.horizontalAdvance(line));
        }

        // Bounding box matching text dimensions with comfortable margin buffer
        int extraPad = std::max(20, qRound(fm.height() * 0.6));
        int extraH = std::max(6, fm.descent() + 4);
        int naturalW = std::max(40, maxLineW + extraPad);
        int w = (suggestedWidth > 0) ? std::max(naturalW, suggestedWidth) : naturalW;
        int h = std::max({fm.lineSpacing() + extraH, static_cast<int>(lines.size() * fm.lineSpacing() + extraH), textBound.height() + extraH});

        if (!topLeftPos.isNull()) {
            int posX = topLeftPos.x();
            int posY = topLeftPos.y();
            if (width() > w && posX + w > width() - 6) {
                posX = std::max(6, width() - w - 6);
            }
            if (height() > h && posY + h > height() - 6) {
                posY = std::max(6, height() - h - 6);
            }
            m_boxRect = QRect(posX, posY, w, h);
        } else if (!centerOnPoint.isNull()) {
            m_boxRect = QRect(centerOnPoint.x() - w / 2, centerOnPoint.y() - h / 2, w, h);
        } else {
            // Keep current top-left position so text doesn't jump when toggling to move
            int posX = m_boxRect.left();
            int posY = m_boxRect.top();
            if (width() > w && posX + w > width() - 6) {
                posX = std::max(6, width() - w - 6);
            }
            if (height() > h && posY + h > height() - 6) {
                posY = std::max(6, height() - h - 6);
            }
            m_boxRect = QRect(posX, posY, w, h);
        }

        if (width() > m_boxRect.width()) {
            if (m_boxRect.left() < 6) m_boxRect.moveLeft(6);
            if (m_boxRect.right() > width() - 6) m_boxRect.moveRight(width() - 6);
        }
        if (height() > m_boxRect.height()) {
            if (m_boxRect.top() < 6) m_boxRect.moveTop(6);
            if (m_boxRect.bottom() > height() - 6) m_boxRect.moveBottom(height() - 6);
        }

        updateHandles();
        repositionToolbar();
        setFocus();
        update();
        emit geometryChanged(m_boxRect);
    } else if (!placementOnly && m_itemType == PdfTransformItemType::Text) {
        if (m_inlineTextEdit) {
            m_inlineTextEdit->setGeometry(m_boxRect);
            m_inlineTextEdit->show();
            m_inlineTextEdit->setFocus();
        }
        if (m_btnEdit) {
            m_btnEdit->setVisible(false);
        }
        update();
    }
    emit placementModeChanged(placementOnly);
}

void PdfTransformBox::setHasCollision(bool collision)
{
    if (m_hasCollision == collision) return;
    m_hasCollision = collision;
    if (m_btnApply) {
        if (collision) {
            m_btnApply->setStyleSheet(QStringLiteral(
                "QPushButton#BtnApply { background-color: #991B1B; color: #FCA5A5; border: 1px solid #EF4444; }"));
            m_btnApply->setToolTip(tr("⚠️ Warning: Box overlaps existing text (click to apply anyway)"));
        } else {
            m_btnApply->setStyleSheet(QString());
            m_btnApply->setToolTip(QString());
        }
    }
    update();
}

void PdfTransformBox::setTextBgMode(PdfTextBgMode mode)
{
    m_textBgMode = mode;
    m_whiteout = (mode != PdfTextBgMode::Transparent);
    updateInlineTextEditStyle();
    update();
}

void PdfTransformBox::setTextBgColor(const QColor &color)
{
    m_textBgColor = color;
    updateInlineTextEditStyle();
    update();
}

void PdfTransformBox::updateInlineTextEditStyle()
{
    if (!m_inlineTextEdit) return;
    QSignalBlocker blocker(m_inlineTextEdit);
    QSignalBlocker docBlocker(m_inlineTextEdit->document());
    QFont f = screenFont();
    m_inlineTextEdit->setFont(f);
    m_inlineTextEdit->document()->setDefaultFont(f);
    m_inlineTextEdit->setAlignment(m_textAlignment);

    QTextCursor cursor = m_inlineTextEdit->textCursor();
    cursor.select(QTextCursor::Document);
    QTextCharFormat fmt;
    fmt.setFont(f);
    if (m_color.isValid()) {
        fmt.setForeground(m_color);
    }
    cursor.mergeCharFormat(fmt);

    QString bg;
    if (m_textBgMode == PdfTextBgMode::Transparent) {
        bg = QStringLiteral("transparent");
    } else {
        bg = m_textBgColor.isValid() ? m_textBgColor.name(QColor::HexRgb) : QStringLiteral("#ffffff");
    }
    QString colorHex = m_color.isValid() ? m_color.name(QColor::HexRgb) : QStringLiteral("#000000");

    QString weightCss = f.bold() ? QStringLiteral("font-weight: bold;") : QStringLiteral("font-weight: normal;");
    QString styleCss = f.italic() ? QStringLiteral("font-style: italic;") : QStringLiteral("font-style: normal;");

    m_inlineTextEdit->setStyleSheet(QString(
        "QTextEdit {"
        "  background-color: %1;"
        "  color: %2;"
        "  font-family: '%3';"
        "  font-size: %4px;"
        "  %5"
        "  %6"
        "  border: none;"
        "  padding: 0px;"
        "  margin: 0px;"
        "  selection-background-color: #38bdf8;"
        "  selection-color: #ffffff;"
        "}"
    ).arg(bg, colorHex, f.family()).arg(f.pixelSize()).arg(weightCss, styleCss));
}

void PdfTransformBox::adjustHeightToFitText()
{
    if (m_itemType != PdfTransformItemType::Text || !m_inlineTextEdit) return;

    QFontMetrics fm(screenFont());
    int lineSpacing = fm.lineSpacing();
    int extraH = std::max(6, fm.descent() + 4);

    int innerW = std::max(40, m_boxRect.width());
    m_inlineTextEdit->document()->setTextWidth(innerW);
    int docH = static_cast<int>(std::ceil(m_inlineTextEdit->document()->size().height()));

    int targetH = std::max({lineSpacing + extraH, docH + extraH, m_minBoxHeight});

    if (m_boxRect.height() != targetH) {
        m_boxRect.setHeight(targetH);
        m_inlineTextEdit->setGeometry(m_boxRect);
        updateHandles();
        repositionToolbar();
        update();
    } else {
        m_inlineTextEdit->setGeometry(m_boxRect);
    }
}

bool PdfTransformBox::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_toolbar) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton) {
                m_activeHandle = Body;
                m_dragStartPos = mapFromGlobal(me->globalPosition().toPoint());
                m_dragStartRect = m_boxRect;
                return true;
            }
        } else if (event->type() == QEvent::MouseMove && m_activeHandle == Body) {
            auto *me = static_cast<QMouseEvent *>(event);
            QPoint posInThis = mapFromGlobal(me->globalPosition().toPoint());
            QPoint delta = posInThis - m_dragStartPos;
            QRect newRect = m_dragStartRect;
            newRect.moveTopLeft(m_dragStartRect.topLeft() + delta);
            if (newRect.width() >= 24 && newRect.height() >= 16) {
                m_boxRect = newRect;
                if (m_itemType == PdfTransformItemType::Text && m_inlineTextEdit) {
                    m_inlineTextEdit->setGeometry(m_boxRect);
                }
                updateHandles();
                repositionToolbar();
                update();
                emit geometryChanged(m_boxRect);
            }
            return true;
        } else if (event->type() == QEvent::MouseButtonRelease && m_activeHandle == Body) {
            m_activeHandle = None;
            return true;
        }
    }

    if (watched == m_inlineTextEdit && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if (ke->key() == Qt::Key_Escape) {
            emit cancelled();
            return true;
        }
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
            (ke->modifiers() & Qt::ControlModifier)) {
            emit applied();
            return true;
        }
        // Pixel-perfect nudge with arrow keys if Alt or Ctrl is held
        if (ke->modifiers() & (Qt::AltModifier | Qt::ControlModifier)) {
            int step = (ke->modifiers() & Qt::ShiftModifier) ? 5 : 1;
            int dx = 0;
            int dy = 0;
            if (ke->key() == Qt::Key_Left) dx = -step;
            else if (ke->key() == Qt::Key_Right) dx = step;
            else if (ke->key() == Qt::Key_Up) dy = -step;
            else if (ke->key() == Qt::Key_Down) dy = step;

            if (dx != 0 || dy != 0) {
                m_boxRect.translate(dx, dy);
                m_inlineTextEdit->setGeometry(m_boxRect);
                updateHandles();
                repositionToolbar();
                update();
                emit geometryChanged(m_boxRect);
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void PdfTransformBox::setBoxRect(const QRect &rect)
{
    m_boxRect = rect;
    if (m_inlineTextEdit) {
        m_inlineTextEdit->setGeometry(m_boxRect);
    }
    updateHandles();
    repositionToolbar();
    update();
    emit geometryChanged(m_boxRect);
}

void PdfTransformBox::updateTextContent(const QString &text)
{
    m_text = text;
    if (m_inlineTextEdit && m_inlineTextEdit->toPlainText() != text) {
        QSignalBlocker blocker(m_inlineTextEdit);
        m_inlineTextEdit->setPlainText(text);
    }
    if (!m_text.contains('\n')) {
        int textW = QFontMetrics(screenFont()).horizontalAdvance(m_text);
        if (textW + 36 > m_boxRect.width()) {
            m_boxRect.setWidth(textW + 36);
        }
    }
    adjustHeightToFitText();
    update();
}

void PdfTransformBox::setScaleFactor(double scaleFactor)
{
    if (scaleFactor <= 0.01 || qFuzzyCompare(m_scaleFactor, scaleFactor)) return;
    double oldScale = m_scaleFactor;
    m_scaleFactor = scaleFactor;

    if (oldScale > 0.01 && m_boxRect.isValid() && !m_boxRect.isEmpty()) {
        double ratio = m_scaleFactor / oldScale;
        m_boxRect = QRect(qRound(m_boxRect.x() * ratio),
                          qRound(m_boxRect.y() * ratio),
                          std::max(20, qRound(m_boxRect.width() * ratio)),
                          std::max(16, qRound(m_boxRect.height() * ratio)));
    }

    updateInlineTextEditStyle();
    if (m_itemType == PdfTransformItemType::Text) {
        if (m_isPlacementMode) {
            setPlacementMode(true, m_boxRect.center(), m_boxRect.width());
        } else {
            adjustHeightToFitText();
        }
    }
    update();
}

QFont PdfTransformBox::screenFont() const
{
    QFont sf = m_font;
    qreal pt = sf.pointSizeF();
    if (pt <= 0.0) pt = sf.pointSize();
    if (pt <= 0.0) {
        int px = sf.pixelSize();
        pt = (px > 0) ? px : 12.0;
    }

    double scale = (m_scaleFactor > 0.01) ? m_scaleFactor : 1.0;
    int px = std::max(6, qRound(pt * scale));
    sf.setPixelSize(px);
    return sf;
}

void PdfTransformBox::updateTextFont(const QFont &font)
{
    m_font = font;
    updateInlineTextEditStyle();
    updateFontStatusBadge();
    if (m_isPlacementMode) {
        setPlacementMode(true, m_boxRect.center(), m_boxRect.width());
        emit geometryChanged(m_boxRect);
    } else {
        adjustHeightToFitText();
    }
}

void PdfTransformBox::updateTextColor(const QColor &color)
{
    m_color = color;
    updateInlineTextEditStyle();
    update();
}

void PdfTransformBox::updateTextWhiteout(bool whiteout)
{
    m_whiteout = whiteout;
    updateInlineTextEditStyle();
    update();
}

void PdfTransformBox::updateTextAlignment(Qt::Alignment alignment)
{
    m_textAlignment = alignment;
    updateInlineTextEditStyle();
    update();
}

void PdfTransformBox::showText(const QString &text, const QFont &font, const QColor &textColor,
                              PdfTextBgMode bgMode, const QColor &bgColor,
                              const QRect &initialRect, const QPoint &initialPos)
{
    m_itemType = PdfTransformItemType::Text;
    m_text = text;
    m_font = font;
    m_color = textColor;
    m_textBgMode = bgMode;
    m_textBgColor = bgColor.isValid() ? bgColor : Qt::white;
    m_whiteout = (bgMode != PdfTextBgMode::Transparent);
    m_isTextModified = false;
    m_isPlacementMode = false;
    setHasCollision(false);

    QFontMetrics fm(screenFont());
    const QStringList lines = text.split('\n');
    int maxLineW = 0;
    for (const QString &line : lines) {
        maxLineW = std::max(maxLineW, fm.horizontalAdvance(line));
    }
    int lineH = fm.lineSpacing();
    int neededH = lines.size() > 1 ? static_cast<int>(lines.size() * lineH) : lineH;

    if (initialRect.isValid() && initialRect.width() > 0 && initialRect.height() > 0) {
        // Tight bounding box: snap directly to exact bounding box with subtle +8px cursor breath room
        int targetW = std::max(initialRect.width(), maxLineW + 8);
        int targetH = lines.size() > 1 ? std::max(initialRect.height(), static_cast<int>(lines.size() * lineH))
                                       : std::max(initialRect.height(), lineH);
        m_minBoxHeight = targetH;
        m_boxRect = QRect(initialRect.left(), initialRect.top(), targetW, targetH);
    } else {
        m_minBoxHeight = 0;
        int minW = 100;
        int maxAllowedW = std::max(minW, width() - 20);
        int naturalW = std::max(minW, maxLineW + 12);
        int targetW = std::min(naturalW, maxAllowedW);
        int targetH = neededH;

        int posX = initialPos.x();
        int posY = initialPos.y();
        if (posX + targetW > width() - 10) {
            posX = std::max(10, width() - targetW - 10);
        }
        if (posY + targetH > height() - 10) {
            posY = std::max(10, height() - targetH - 10);
        }
        m_boxRect = QRect(posX, posY, targetW, targetH);
    }

    if (width() > m_boxRect.width()) {
        if (m_boxRect.left() < 10) m_boxRect.moveLeft(10);
        if (m_boxRect.right() > width() - 10) m_boxRect.moveRight(width() - 10);
    }
    if (height() > m_boxRect.height()) {
        if (m_boxRect.top() < 10) m_boxRect.moveTop(10);
        if (m_boxRect.bottom() > height() - 10) m_boxRect.moveBottom(height() - 10);
    }

    if (m_inlineTextEdit) {
        {
            QSignalBlocker blocker(m_inlineTextEdit);
            QSignalBlocker docBlocker(m_inlineTextEdit->document());
            m_inlineTextEdit->document()->setDefaultFont(screenFont());
            m_inlineTextEdit->document()->setDocumentMargin(0);
            m_inlineTextEdit->setPlainText(m_text);
        }
        updateInlineTextEditStyle();
        m_inlineTextEdit->setGeometry(m_boxRect);
        m_inlineTextEdit->show();
    }

    adjustHeightToFitText();

    if (m_btnEdit) m_btnEdit->setVisible(false);
    if (m_btnRedactBlack) m_btnRedactBlack->setVisible(false);
    if (m_btnRedactWhite) m_btnRedactWhite->setVisible(false);
    if (m_btnRedactGray) m_btnRedactGray->setVisible(false);
    if (m_btnRedactCustom) m_btnRedactCustom->setVisible(false);
    if (m_btnApply) {
        m_btnApply->setToolTip(tr("Apply text (Ctrl+Enter)"));
        m_btnApply->setVisible(true);
    }
    if (m_btnApplyAndContinue) m_btnApplyAndContinue->setVisible(false);
    if (m_btnCancel) {
        m_btnCancel->setToolTip(tr("Discard text (Esc)"));
        m_btnCancel->setVisible(true);
    }
    if (m_btnCutArea) m_btnCutArea->setVisible(false);
    if (m_btnCopyText) m_btnCopyText->setVisible(false);
    if (m_btnCopyArea) m_btnCopyArea->setVisible(false);
    if (m_btnFitWidth) m_btnFitWidth->setVisible(false);
    if (m_btnFitPage) m_btnFitPage->setVisible(false);
    if (m_btnOcrArea) m_btnOcrArea->setVisible(false);
    if (m_btnFontStatus) {
        updateFontStatusBadge();
    }
    updateHandles();
    repositionToolbar();
    show();
    raise();

    if (m_inlineTextEdit) {
        m_inlineTextEdit->setFocus();
        m_inlineTextEdit->selectAll();
    } else {
        setFocus();
    }
    update();
}

void PdfTransformBox::showText(const QString &text, const QFont &font, const QColor &textColor,
                              bool whiteout, const QPoint &initialPos)
{
    showText(text, font, textColor, whiteout ? PdfTextBgMode::Auto : PdfTextBgMode::Transparent,
             Qt::white, QRect(), initialPos);
}

void PdfTransformBox::showShape(int shapeType, int strokeWidth, const QColor &strokeColor,
                               const QColor &fillColor, const QRect &initialRect,
                               const QPoint &localStart, const QPoint &localEnd)
{
    m_itemType = PdfTransformItemType::Shape;
    m_shapeType = shapeType;
    m_shapeStrokeWidth = std::max(1, strokeWidth);
    m_shapeStrokeColor = strokeColor.isValid() ? strokeColor : QColor(QStringLiteral("#ef4444"));
    m_shapeFillColor = fillColor;
    m_shapeLocalStart = localStart;
    m_shapeLocalEnd = localEnd;
    m_whiteout = false;

    if (m_inlineTextEdit) {
        m_inlineTextEdit->hide();
    }

    QRect r = initialRect;
    if (r.width() < 30) r.setWidth(30);
    if (r.height() < 30) r.setHeight(30);
    QRect adjustedRect = r;

    if (width() > adjustedRect.width()) {
        if (adjustedRect.left() < 10) adjustedRect.moveLeft(10);
        if (adjustedRect.right() > width() - 10) adjustedRect.moveRight(width() - 10);
    }
    if (height() > adjustedRect.height()) {
        if (adjustedRect.top() < 10) adjustedRect.moveTop(10);
        if (adjustedRect.bottom() > height() - 10) adjustedRect.moveBottom(height() - 10);
    }

    QPoint shift = adjustedRect.topLeft() - r.topLeft();
    m_boxRect = adjustedRect;

    if (localStart != QPoint(-1, -1)) {
        m_shapeLocalStart = localStart - shift;
    } else {
        m_shapeLocalStart = QPoint(-1, -1);
    }
    if (localEnd != QPoint(-1, -1)) {
        m_shapeLocalEnd = localEnd - shift;
    } else {
        m_shapeLocalEnd = QPoint(-1, -1);
    }

    if (m_btnEdit) m_btnEdit->setVisible(false);
    if (m_btnRedactBlack) m_btnRedactBlack->setVisible(false);
    if (m_btnRedactWhite) m_btnRedactWhite->setVisible(false);
    if (m_btnRedactGray) m_btnRedactGray->setVisible(false);
    if (m_btnRedactCustom) m_btnRedactCustom->setVisible(false);
    if (m_btnApply) {
        m_btnApply->setToolTip(tr("Apply shape (Enter)"));
        m_btnApply->setVisible(true);
    }
    if (m_btnApplyAndContinue) m_btnApplyAndContinue->setVisible(false);
    if (m_btnCancel) {
        m_btnCancel->setToolTip(tr("Discard shape (Esc)"));
        m_btnCancel->setVisible(true);
    }
    if (m_btnCutArea) m_btnCutArea->setVisible(false);
    if (m_btnCopyText) m_btnCopyText->setVisible(false);
    if (m_btnCopyArea) m_btnCopyArea->setVisible(false);
    if (m_btnFitWidth) m_btnFitWidth->setVisible(false);
    if (m_btnFitPage) m_btnFitPage->setVisible(false);
    if (m_btnOcrArea) m_btnOcrArea->setVisible(false);
    if (m_btnFontStatus) m_btnFontStatus->setVisible(false);

    updateHandles();
    repositionToolbar();
    show();
    raise();
    setFocus();
    update();
}

void PdfTransformBox::updateShape(int shapeType, int strokeWidth, const QColor &strokeColor, const QColor &fillColor)
{
    m_shapeType = shapeType;
    m_shapeStrokeWidth = std::max(1, strokeWidth);
    m_shapeStrokeColor = strokeColor;
    m_shapeFillColor = fillColor;
    update();
}

void PdfTransformBox::setShapeType(int shapeType)
{
    m_shapeType = shapeType;
    if ((m_shapeType == 2 || m_shapeType == 3 || m_shapeType == 8) &&
        (m_shapeLocalStart == QPoint(-1, -1) || m_shapeLocalEnd == QPoint(-1, -1))) {
        int cy = m_boxRect.height() / 2;
        m_shapeLocalStart = QPoint(std::min(16, m_boxRect.width() / 4), cy);
        m_shapeLocalEnd = QPoint(std::max(m_boxRect.width() - 16, m_boxRect.width() * 3 / 4), cy);
    }
    update();
}

void PdfTransformBox::setShapeStrokeWidth(int width)
{
    m_shapeStrokeWidth = std::max(1, width);
    update();
}

void PdfTransformBox::setShapeStrokeColor(const QColor &color)
{
    m_shapeStrokeColor = color;
    update();
}

void PdfTransformBox::setShapeFillColor(const QColor &color)
{
    m_shapeFillColor = color;
    update();
}

void PdfTransformBox::updateCachedPixmap(bool fast)
{
    if (m_image.isNull() || m_boxRect.width() <= 0 || m_boxRect.height() <= 0) {
        m_cachedScaledPixmap = QPixmap();
        m_lastCachedSize = QSize();
        return;
    }

    if (!fast && m_lastCachedSize == m_boxRect.size() && !m_cachedScaledPixmap.isNull()) {
        return;
    }

    qreal dpr = devicePixelRatioF();
    if (dpr <= 0.0) dpr = 1.0;
    QSize targetSize = m_boxRect.size() * dpr;
    Qt::TransformationMode mode = fast ? Qt::FastTransformation : Qt::SmoothTransformation;
    QImage scaled = m_image.scaled(targetSize, Qt::IgnoreAspectRatio, mode);
    scaled.setDevicePixelRatio(dpr);
    m_cachedScaledPixmap = QPixmap::fromImage(scaled);
    m_lastCachedSize = m_boxRect.size();
}

void PdfTransformBox::fitToPageWidth()
{
    if (m_image.isNull() || width() <= 0 || height() <= 0) return;
    int targetW = qBound(50, qRound(width() * 0.90), width() - 20);
    double aspect = static_cast<double>(m_image.width()) / std::max(1, m_image.height());
    int targetH = qBound(30, static_cast<int>(targetW / aspect), height() - 20);
    int targetX = (width() - targetW) / 2;
    int targetY = qBound(30, m_boxRect.y(), height() - targetH - 10);
    m_boxRect = QRect(targetX, targetY, targetW, targetH);
    updateCachedPixmap(false);
    updateHandles();
    repositionToolbar();
    emit geometryChanged(m_boxRect);
    emit imageScaleChanged(imageScalePercent());
    update();
}

void PdfTransformBox::fitToFullPage()
{
    if (m_image.isNull() || width() <= 0 || height() <= 0) return;
    int maxW = qBound(50, qRound(width() * 0.88), width() - 20);
    int maxH = qBound(50, qRound(height() * 0.88), height() - 40);
    QSize sz = m_image.size().scaled(maxW, maxH, Qt::KeepAspectRatio);
    int targetX = (width() - sz.width()) / 2;
    int targetY = (height() - sz.height()) / 2;
    m_boxRect = QRect(targetX, targetY, sz.width(), sz.height());
    updateCachedPixmap(false);
    updateHandles();
    repositionToolbar();
    emit geometryChanged(m_boxRect);
    emit imageScaleChanged(imageScalePercent());
    update();
}

void PdfTransformBox::fitToTargetRect(const QRect &targetRect)
{
    if (m_image.isNull() || !targetRect.isValid() || targetRect.width() < 24 || targetRect.height() < 16) {
        return;
    }
    const QSize fitted = m_image.size().scaled(targetRect.size(), Qt::KeepAspectRatio);
    const int w = std::max(24, fitted.width());
    const int h = std::max(16, fitted.height());
    const int x = targetRect.left() + (targetRect.width() - w) / 2;
    const int y = targetRect.top() + (targetRect.height() - h) / 2;
    m_boxRect = QRect(x, y, w, h);
    updateCachedPixmap(false);
    updateHandles();
    repositionToolbar();
    emit geometryChanged(m_boxRect);
    emit imageScaleChanged(imageScalePercent());
    update();
}

int PdfTransformBox::imageScalePercent() const
{
    if (m_imageBaseSize.width() <= 0) {
        return 100;
    }
    return qBound(20, qRound(static_cast<double>(m_boxRect.width()) * 100.0 / m_imageBaseSize.width()), 200);
}

void PdfTransformBox::setImageScalePercent(int percent)
{
    if ((m_itemType != PdfTransformItemType::Image && m_itemType != PdfTransformItemType::Signature) ||
        m_imageBaseSize.width() <= 0 || m_imageBaseSize.height() <= 0) {
        return;
    }
    const double ratio = static_cast<double>(qBound(20, percent, 200)) / 100.0;
    const int newW = std::max(24, qRound(m_imageBaseSize.width() * ratio));
    const int newH = std::max(16, qRound(m_imageBaseSize.height() * ratio));
    const QPoint center = m_boxRect.center();
    m_boxRect = QRect(center.x() - newW / 2, center.y() - newH / 2, newW, newH);
    if (width() > newW) {
        if (m_boxRect.left() < 6) m_boxRect.moveLeft(6);
        if (m_boxRect.right() > width() - 6) m_boxRect.moveRight(width() - 6);
    }
    if (height() > newH) {
        if (m_boxRect.top() < 6) m_boxRect.moveTop(6);
        if (m_boxRect.bottom() > height() - 6) m_boxRect.moveBottom(height() - 6);
    }
    updateCachedPixmap(false);
    updateHandles();
    repositionToolbar();
    emit geometryChanged(m_boxRect);
    update();
}

void PdfTransformBox::showImage(const QImage &image, const QPoint &initialPos,
                                const QSize &defaultSize, PdfTransformItemType type)
{
    if (m_inlineTextEdit) {
        m_inlineTextEdit->hide();
    }
    m_itemType = type;
    m_image = image;
    m_whiteout = false;

    int w = defaultSize.width();
    int h = defaultSize.height();
    if (!m_image.isNull() && m_image.width() > 0 && m_image.height() > 0) {
        double aspect = static_cast<double>(m_image.width()) / m_image.height();
        h = static_cast<int>(w / aspect);
    }

    m_boxRect = QRect(initialPos.x() - w / 2, initialPos.y() - h / 2, w, h);
    m_imageBaseSize = m_boxRect.size();
    if (width() > w) {
        if (m_boxRect.left() < 10) m_boxRect.moveLeft(10);
        if (m_boxRect.right() > width() - 10) m_boxRect.moveRight(width() - 10);
    }
    if (height() > h) {
        if (m_boxRect.top() < 30) m_boxRect.moveTop(30);
        if (m_boxRect.bottom() > height() - 10) m_boxRect.moveBottom(height() - 10);
    }
    updateCachedPixmap(false);

    if (m_btnEdit) m_btnEdit->setVisible(false);
    if (m_btnRedactBlack) m_btnRedactBlack->setVisible(false);
    if (m_btnRedactWhite) m_btnRedactWhite->setVisible(false);
    if (m_btnRedactGray) m_btnRedactGray->setVisible(false);
    if (m_btnRedactCustom) m_btnRedactCustom->setVisible(false);
    if (m_btnApply) {
        m_btnApply->setToolTip(tr("Apply image (Enter)"));
        m_btnApply->setVisible(true);
    }
    if (m_btnApplyAndContinue) m_btnApplyAndContinue->setVisible(false);
    if (m_btnCancel) {
        m_btnCancel->setToolTip(tr("Discard image (Esc)"));
        m_btnCancel->setVisible(true);
    }
    if (m_btnCutArea) m_btnCutArea->setVisible(false);
    if (m_btnCopyText) m_btnCopyText->setVisible(false);
    if (m_btnCopyArea) m_btnCopyArea->setVisible(false);
    if (m_btnFitWidth) m_btnFitWidth->setVisible(false);
    if (m_btnFitPage) m_btnFitPage->setVisible(false);
    if (m_btnOcrArea) m_btnOcrArea->setVisible(false);
    if (m_btnFontStatus) m_btnFontStatus->setVisible(false);
    updateHandles();
    repositionToolbar();
    show();
    raise();
    setFocus();
    update();
}

void PdfTransformBox::showWatermark(const QString &text, qreal angle, qreal opacity,
                                  const QColor &color, const QPoint &initialPos, int style)
{
    if (m_inlineTextEdit) {
        m_inlineTextEdit->hide();
    }
    m_itemType = PdfTransformItemType::Watermark;
    m_text = text;
    m_angle = angle;
    m_opacity = opacity;
    m_color = color;
    m_watermarkStyle = style;
    m_watermarkFontSize = 28;
    m_watermarkBaseSize = QSize(360, 140);
    m_whiteout = false;
    m_font = QFont(QStringLiteral("Sans Serif"), 36, QFont::Bold);

    int w = 360;
    int h = 140;
    m_boxRect = QRect(initialPos.x() - w / 2, initialPos.y() - h / 2, w, h);
    if (m_btnEdit) m_btnEdit->setVisible(false);
    if (m_btnRedactBlack) m_btnRedactBlack->setVisible(false);
    if (m_btnRedactWhite) m_btnRedactWhite->setVisible(false);
    if (m_btnRedactGray) m_btnRedactGray->setVisible(false);
    if (m_btnRedactCustom) m_btnRedactCustom->setVisible(false);
    if (m_btnApply) {
        m_btnApply->setToolTip(tr("Apply stamp (Enter)"));
        m_btnApply->setVisible(true);
    }
    if (m_btnApplyAndContinue) m_btnApplyAndContinue->setVisible(false);
    if (m_btnCancel) {
        m_btnCancel->setToolTip(tr("Discard stamp (Esc)"));
        m_btnCancel->setVisible(true);
    }
    if (m_btnCutArea) m_btnCutArea->setVisible(false);
    if (m_btnCopyText) m_btnCopyText->setVisible(false);
    if (m_btnCopyArea) m_btnCopyArea->setVisible(false);
    if (m_btnFitWidth) m_btnFitWidth->setVisible(false);
    if (m_btnFitPage) m_btnFitPage->setVisible(false);
    if (m_btnOcrArea) m_btnOcrArea->setVisible(false);
    if (m_btnFontStatus) m_btnFontStatus->setVisible(false);
    updateHandles();
    repositionToolbar();
    show();
    raise();
    setFocus();
    update();
}

void PdfTransformBox::updateWatermark(const QString &text, qreal angle, qreal opacity, const QColor &color, int style, int fontSize)
{
    m_text = text;
    m_angle = angle;
    m_opacity = opacity;
    m_color = color;
    m_watermarkStyle = style;

    if (fontSize > 0 && fontSize != m_watermarkFontSize) {
        m_watermarkFontSize = fontSize;
        const double ratio = static_cast<double>(fontSize) / 28.0;
        const int newW = std::max(60, qRound(m_watermarkBaseSize.width() * ratio));
        const int newH = std::max(28, qRound(m_watermarkBaseSize.height() * ratio));
        const QPoint center = m_boxRect.center();
        m_boxRect = QRect(center.x() - newW / 2, center.y() - newH / 2, newW, newH);
        if (width() > newW) {
            if (m_boxRect.left() < 6) m_boxRect.moveLeft(6);
            if (m_boxRect.right() > width() - 6) m_boxRect.moveRight(width() - 6);
        }
        if (height() > newH) {
            if (m_boxRect.top() < 6) m_boxRect.moveTop(6);
            if (m_boxRect.bottom() > height() - 6) m_boxRect.moveBottom(height() - 6);
        }
        updateHandles();
        repositionToolbar();
        emit geometryChanged(m_boxRect);
    }
    update();
}

void PdfTransformBox::setRedactionColor(const QColor &color)
{
    m_redactionColor = color;
    updateRedactionColorButtons();
    update();
}

void PdfTransformBox::drawWatermarkStamp(QPainter &painter, const QRect &rect,
                                         const QString &text, qreal angle,
                                         qreal opacity, const QColor &color,
                                         int style)
{
    if (rect.width() <= 0 || rect.height() <= 0 || text.isEmpty()) {
        return;
    }

    QFont baseFont(QStringLiteral("Sans Serif"), 36, QFont::Bold);
    QFontMetrics fm(baseFont);
    QRect textBounds = fm.boundingRect(text);

    qreal padH = 40.0;
    qreal padV = 24.0;
    qreal rawW = std::max(120.0, static_cast<double>(textBounds.width()) + padH);
    qreal rawH = std::max(50.0, static_cast<double>(textBounds.height()) + padV);

    qreal rad = qDegreesToRadians(angle);
    qreal cosVal = std::abs(std::cos(rad));
    qreal sinVal = std::abs(std::sin(rad));
    qreal rotW = rawW * cosVal + rawH * sinVal;
    qreal rotH = rawW * sinVal + rawH * cosVal;

    qreal availW = std::max(20.0, static_cast<double>(rect.width() - 16));
    qreal availH = std::max(20.0, static_cast<double>(rect.height() - 16));

    qreal scale = std::min(availW / rotW, availH / rotH);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(rect.center());
    painter.rotate(angle);
    painter.scale(scale, scale);
    painter.setOpacity(opacity);
    painter.setFont(baseFont);
    painter.setPen(QPen(color, 3));

    QRectF stampRect(-rawW / 2.0, -rawH / 2.0, rawW, rawH);

    switch (style) {
        case 1: { // Official Double
            painter.drawRect(stampRect);
            painter.drawRect(stampRect.adjusted(5, 5, -5, -5));
            break;
        }
        case 2: { // Dotted
            QPen dotPen(color, 3, Qt::DotLine);
            painter.setPen(dotPen);
            painter.drawRoundedRect(stampRect, 8, 8);
            painter.setPen(QPen(color, 3));
            break;
        }
        case 3: { // Plain Text (no border)
            break;
        }
        case 4: { // Solid Rectangle
            painter.drawRect(stampRect);
            break;
        }
        case 0: // Classic Rounded
        default: {
            painter.drawRoundedRect(stampRect, 10, 10);
            break;
        }
    }
    painter.drawText(stampRect, Qt::AlignCenter, text);
    painter.restore();
}

void PdfTransformBox::showRedaction(const QRect &initialRect)
{
    if (m_inlineTextEdit) {
        m_inlineTextEdit->hide();
    }
    m_itemType = PdfTransformItemType::Redaction;
    m_whiteout = false;
    m_boxRect = initialRect.normalized();
    if (m_boxRect.width() < 30) m_boxRect.setWidth(100);
    if (m_boxRect.height() < 20) m_boxRect.setHeight(40);

    if (m_btnEdit) m_btnEdit->setVisible(false);
    if (m_btnRedactBlack) m_btnRedactBlack->setVisible(true);
    if (m_btnRedactWhite) m_btnRedactWhite->setVisible(true);
    if (m_btnRedactGray) m_btnRedactGray->setVisible(true);
    if (m_btnRedactCustom) m_btnRedactCustom->setVisible(true);
    if (m_btnApply) {
        m_btnApply->setToolTip(tr("Apply redaction (Enter)"));
        m_btnApply->setVisible(true);
    }
    if (m_btnApplyAndContinue) m_btnApplyAndContinue->setVisible(false);
    if (m_btnCancel) {
        m_btnCancel->setToolTip(tr("Discard redaction box (Esc)"));
        m_btnCancel->setVisible(true);
    }
    if (m_btnCutArea) m_btnCutArea->setVisible(false);
    if (m_btnCopyText) m_btnCopyText->setVisible(false);
    if (m_btnCopyArea) m_btnCopyArea->setVisible(false);
    if (m_btnFitWidth) m_btnFitWidth->setVisible(false);
    if (m_btnFitPage) m_btnFitPage->setVisible(false);
    if (m_btnOcrArea) m_btnOcrArea->setVisible(false);
    if (m_btnFontStatus) m_btnFontStatus->setVisible(false);
    updateRedactionColorButtons();
    updateHandles();
    repositionToolbar();
    show();
    raise();
    setFocus();
    update();
}

void PdfTransformBox::showHighlight(const QRect &initialRect, const QColor &color, double opacity)
{
    if (m_inlineTextEdit) {
        m_inlineTextEdit->hide();
    }
    m_itemType = PdfTransformItemType::Highlight;
    m_color = color.isValid() ? color : QColor(255, 235, 59);
    m_opacity = qBound(0.05, opacity, 1.0);
    m_whiteout = false;
    m_isPlacementMode = false;
    setHasCollision(false);

    m_boxRect = initialRect.normalized();
    if (m_boxRect.width() < 12) m_boxRect.setWidth(12);
    if (m_boxRect.height() < 10) m_boxRect.setHeight(10);

    if (m_btnEdit) m_btnEdit->setVisible(false);
    if (m_btnRedactBlack) m_btnRedactBlack->setVisible(false);
    if (m_btnRedactWhite) m_btnRedactWhite->setVisible(false);
    if (m_btnRedactGray) m_btnRedactGray->setVisible(false);
    if (m_btnRedactCustom) m_btnRedactCustom->setVisible(false);
    if (m_btnApply) {
        m_btnApply->setToolTip(tr("Apply highlight (Enter)"));
        m_btnApply->setVisible(true);
    }
    if (m_btnApplyAndContinue) m_btnApplyAndContinue->setVisible(false);
    if (m_btnCancel) {
        m_btnCancel->setToolTip(tr("Discard highlight (Esc)"));
        m_btnCancel->setVisible(true);
    }
    if (m_btnCutArea) m_btnCutArea->setVisible(false);
    if (m_btnCopyText) m_btnCopyText->setVisible(false);
    if (m_btnCopyArea) m_btnCopyArea->setVisible(false);
    if (m_btnFitWidth) m_btnFitWidth->setVisible(false);
    if (m_btnFitPage) m_btnFitPage->setVisible(false);
    if (m_btnOcrArea) m_btnOcrArea->setVisible(false);
    if (m_btnFontStatus) m_btnFontStatus->setVisible(false);

    updateHandles();
    repositionToolbar();
    show();
    raise();
    setFocus();
    update();
}

void PdfTransformBox::updateHighlight(const QColor &color, double opacity)
{
    if (color.isValid()) {
        m_color = color;
    }
    m_opacity = qBound(0.05, opacity, 1.0);
    update();
}

void PdfTransformBox::showAreaSelection(const QRect &initialRect)
{
    if (m_inlineTextEdit) {
        m_inlineTextEdit->hide();
    }
    m_itemType = PdfTransformItemType::AreaSelection;
    m_whiteout = false;
    m_isPlacementMode = false;
    setHasCollision(false);
    m_boxRect = initialRect.normalized();
    if (m_boxRect.width() < 10) m_boxRect.setWidth(60);
    if (m_boxRect.height() < 10) m_boxRect.setHeight(40);

    if (m_btnEdit) m_btnEdit->setVisible(false);
    if (m_btnRedactBlack) m_btnRedactBlack->setVisible(false);
    if (m_btnRedactWhite) m_btnRedactWhite->setVisible(false);
    if (m_btnRedactGray) m_btnRedactGray->setVisible(false);
    if (m_btnRedactCustom) m_btnRedactCustom->setVisible(false);
    if (m_btnApply) m_btnApply->setVisible(false);
    if (m_btnApplyAndContinue) m_btnApplyAndContinue->setVisible(false);
    if (m_btnCutArea) m_btnCutArea->setVisible(false);
    if (m_btnFitWidth) m_btnFitWidth->setVisible(false);
    if (m_btnFitPage) m_btnFitPage->setVisible(false);
    if (m_btnFontStatus) m_btnFontStatus->setVisible(false);

    if (m_btnCopyText) m_btnCopyText->setVisible(true);
    if (m_btnCopyArea) m_btnCopyArea->setVisible(true);
    if (m_btnOcrArea) m_btnOcrArea->setVisible(true);
    if (m_btnCancel) m_btnCancel->setVisible(true);

    updateHandles();
    repositionToolbar();
    show();
    raise();
    setFocus();
    update();
}

void PdfTransformBox::dismiss()
{
    if (m_inlineTextEdit) {
        m_inlineTextEdit->hide();
    }
    m_isPlacementMode = false;
    setHasCollision(false);
    hide();
    m_activeHandle = None;
}


void PdfTransformBox::updateFontStatusBadge()
{
    if (!m_btnFontStatus || m_itemType != PdfTransformItemType::Text) return;

    QString rawFamily = m_font.family();
    QString cleanFamily = FontResolutionHelper::cleanFontFamilyName(rawFamily);
    bool installed = FontResolutionHelper::isFontFamilyInstalled(cleanFamily);

    QString currentText = m_inlineTextEdit ? m_inlineTextEdit->toPlainText() : m_text;
    QString missingGlyphs = FontResolutionHelper::checkMissingGlyphs(currentText, m_font);

    if (!installed) {
        m_btnFontStatus->setText(tr("⚠️ %1").arg(cleanFamily));
        m_btnFontStatus->setToolTip(tr("Font '%1' is not installed on this system.\nClick to install or substitute it.").arg(cleanFamily));
        m_btnFontStatus->setStyleSheet(QStringLiteral(
            "QPushButton#BtnFontStatus {"
            "  background-color: #78350f; color: #fef3c7;"
            "  border: 1px solid #f59e0b; border-radius: 9px;"
            "  font-size: 10.5px; font-weight: bold; padding: 1px 6px;"
            "}"
            "QPushButton#BtnFontStatus:hover { background-color: #92400e; }"
        ));
        m_btnFontStatus->setVisible(true);
    } else if (!missingGlyphs.isEmpty()) {
        m_btnFontStatus->setText(tr("⚠️ %1").arg(missingGlyphs));
        m_btnFontStatus->setToolTip(tr("Some characters are missing from font '%1'.\nClick to resolve.").arg(cleanFamily));
        m_btnFontStatus->setStyleSheet(QStringLiteral(
            "QPushButton#BtnFontStatus {"
            "  background-color: #831843; color: #fce7f3;"
            "  border: 1px solid #f43f5e; border-radius: 9px;"
            "  font-size: 10.5px; font-weight: bold; padding: 1px 6px;"
            "}"
            "QPushButton#BtnFontStatus:hover { background-color: #9f1239; }"
        ));
        m_btnFontStatus->setVisible(true);
    } else {
        // Keep the minimalist micro-pill clutter-free when the font is installed and complete
        m_btnFontStatus->setVisible(false);
    }
    repositionToolbar();
}

void PdfTransformBox::onFontStatusClicked()
{
    QString currentText = m_inlineTextEdit ? m_inlineTextEdit->toPlainText() : m_text;
    QString missingGlyphs = FontResolutionHelper::checkMissingGlyphs(currentText, m_font);

    FontResolutionDialog dlg(m_font.family(), missingGlyphs, m_font, this);
    if (dlg.exec() == QDialog::Accepted && dlg.fontWasResolved()) {
        updateTextFont(dlg.resolvedFont());
    }
}
