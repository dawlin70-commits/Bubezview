/**
 * @file frameless_dialog.cpp
 * @brief Implementation of the uniform frameless dialog base class.
 */

#include "frameless_dialog.h"
#include "core/services/theme_manager.h"
#include "ui/vector_icons.h"

#include <QGraphicsDropShadowEffect>
#include <QMouseEvent>
#include <QWindow>
#include <QGuiApplication>
#include <QApplication>
#include <QIcon>
#include <QAbstractItemView>
#include <QAbstractButton>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QLineEdit>
#include <QTextDocument>

FramelessDialog::FramelessDialog(QWidget *parent)
    : QDialog(parent)
{
    while (QGuiApplication::overrideCursor()) {
        QGuiApplication::restoreOverrideCursor();
    }
    setupBaseUi();
    if (qApp) {
        qApp->installEventFilter(this);
    }
}

FramelessDialog::~FramelessDialog()
{
    unsetCursor();
    while (QGuiApplication::overrideCursor()) {
        QGuiApplication::restoreOverrideCursor();
    }
    if (qApp) {
        qApp->removeEventFilter(this);
    }
}

void FramelessDialog::setupBaseUi()
{
    setWindowFlags(Qt::FramelessWindowHint | Qt::Dialog);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setMouseTracking(true);

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(12, 12, 12, 12);
    rootLayout->setSpacing(0);

    m_container = new QFrame(this);
    m_container->setObjectName("DialogContainer");
    m_container->setMouseTracking(true);

    auto *shadow = new QGraphicsDropShadowEffect(m_container);
    shadow->setBlurRadius(22.0);
    shadow->setOffset(0, 4);
    shadow->setColor(QColor(0, 0, 0, 120));
    m_container->setGraphicsEffect(shadow);

    rootLayout->addWidget(m_container);

    auto *containerLayout = new QVBoxLayout(m_container);
    containerLayout->setContentsMargins(16, 12, 16, 14);
    containerLayout->setSpacing(10);

    // Draggable custom header bar (explicitly transparent to avoid opaque QPalette::Window fill under Breeze)
    m_headerBar = new QWidget(m_container);
    m_headerBar->setObjectName("DialogHeaderBar");
    m_headerBar->setAutoFillBackground(false);
    m_headerBar->setStyleSheet("QWidget#DialogHeaderBar { background: transparent; border: none; }");
    m_headerBar->setMouseTracking(true);
    m_headerLayout = new QHBoxLayout(m_headerBar);
    m_headerLayout->setContentsMargins(2, 2, 2, 4);
    m_headerLayout->setSpacing(8);

    m_lblIcon = new QLabel(m_headerBar);
    m_lblIcon->setPixmap(QIcon(":/icons/bubezview.png").pixmap(20, 20));

    m_lblTitle = new QLabel(m_headerBar);
    m_lblTitle->setStyleSheet("font-size: 13px; font-weight: 700; background: transparent;");

    m_btnTitleClose = new QPushButton(m_headerBar);
    m_btnTitleClose->setFixedSize(30, 30);
    m_btnTitleClose->setIconSize(QSize(15, 15));
    m_btnTitleClose->setCursor(Qt::PointingHandCursor);
    m_btnTitleClose->setToolTip(tr("Close"));
    connect(m_btnTitleClose, &QPushButton::clicked, this, &QDialog::reject);

    containerLayout->addWidget(m_headerBar);

    m_contentLayout = new QVBoxLayout();
    m_contentLayout->setContentsMargins(0, 0, 0, 0);
    m_contentLayout->setSpacing(10);
    containerLayout->addLayout(m_contentLayout, 1);

    updateThemeStyles();
}

void FramelessDialog::setDialogTitle(const QString &title)
{
    QDialog::setWindowTitle(title);
    if (m_lblTitle) {
        m_lblTitle->setText(title);
    }
}

void FramelessDialog::setWindowTitle(const QString &title)
{
    setDialogTitle(title);
}

void FramelessDialog::setDialogIcon(const QPixmap &pixmap)
{
    if (m_lblIcon) {
        m_lblIcon->setPixmap(pixmap.scaled(20, 20, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
}

void FramelessDialog::setWindowIcon(const QIcon &icon)
{
    QDialog::setWindowIcon(icon);
    setDialogIcon(icon.pixmap(20, 20));
}

void FramelessDialog::setCloseButtonVisible(bool visible)
{
    if (m_btnTitleClose) {
        m_btnTitleClose->setVisible(visible);
    }
}

void FramelessDialog::setIconVisible(bool visible)
{
    if (m_lblIcon) {
        m_lblIcon->setVisible(visible);
    }
}

void FramelessDialog::updateThemeStyles()
{
    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());

    if (m_container) {
        if (active == ThemePreset::ZincGray) {
            m_container->setStyleSheet(
                "QFrame#DialogContainer {"
                "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #323337, stop:0.5 #28292c, stop:1 #1e1f22);"
                "  border: 1px solid rgba(255, 255, 255, 0.15);"
                "  border-radius: 16px;"
                "}"
            );
            if (m_lblTitle) m_lblTitle->setStyleSheet("color: #ffffff; font-size: 13px; font-weight: 700; background: transparent;");
            if (m_btnTitleClose) {
                m_btnTitleClose->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Close, QColor("#e5e7eb"), 15));
                m_btnTitleClose->setStyleSheet(
                    "QPushButton {"
                    "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #585960, stop:1 #47484e);"
                    "  border: 1px solid rgba(255, 255, 255, 0.20);"
                    "  border-radius: 15px;"
                    "  padding: 0px;"
                    "}"
                    "QPushButton:hover {"
                    "  background-color: rgba(239, 68, 68, 0.22);"
                    "  border-color: rgba(239, 68, 68, 0.55);"
                    "}"
                    "QPushButton:pressed {"
                    "  background-color: rgba(239, 68, 68, 0.35);"
                    "}"
                );
            }
        } else if (ThemeManager::isDarkTheme()) {
            m_container->setStyleSheet(
                "QFrame#DialogContainer {"
                "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #25292e, stop:0.5 #1e2126, stop:1 #17191c);"
                "  border: 1px solid rgba(255, 255, 255, 0.14);"
                "  border-radius: 16px;"
                "}"
            );
            if (m_lblTitle) m_lblTitle->setStyleSheet("color: #eff0f1; font-size: 13px; font-weight: 700; background: transparent;");
            if (m_btnTitleClose) {
                m_btnTitleClose->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Close, QColor("#e2e8f0"), 15));
                m_btnTitleClose->setStyleSheet(
                    "QPushButton {"
                    "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(255, 255, 255, 0.10), stop:1 rgba(255, 255, 255, 0.04));"
                    "  border: 1px solid rgba(255, 255, 255, 0.12);"
                    "  border-radius: 15px;"
                    "  padding: 0px;"
                    "}"
                    "QPushButton:hover {"
                    "  background-color: rgba(239, 68, 68, 0.22);"
                    "  border-color: rgba(239, 68, 68, 0.55);"
                    "}"
                    "QPushButton:pressed {"
                    "  background-color: rgba(239, 68, 68, 0.35);"
                    "}"
                );
            }
        } else {
            m_container->setStyleSheet(
                "QFrame#DialogContainer {"
                "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ebeef2, stop:0.5 #e2e5ea, stop:1 #d8dce2);"
                "  border: 1px solid rgba(0, 0, 0, 0.12);"
                "  border-radius: 16px;"
                "}"
            );
            if (m_lblTitle) m_lblTitle->setStyleSheet("color: #1e293b; font-size: 13px; font-weight: 700; background: transparent;");
            if (m_btnTitleClose) {
                m_btnTitleClose->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Close, QColor("#232629"), 15));
                m_btnTitleClose->setStyleSheet(
                    "QPushButton {"
                    "  background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(255, 255, 255, 0.90), stop:1 rgba(241, 245, 249, 0.80));"
                    "  border: 1px solid rgba(15, 23, 42, 0.12);"
                    "  border-radius: 15px;"
                    "  padding: 0px;"
                    "}"
                    "QPushButton:hover {"
                    "  background-color: rgba(239, 68, 68, 0.22);"
                    "  border-color: rgba(239, 68, 68, 0.55);"
                    "}"
                    "QPushButton:pressed {"
                    "  background-color: rgba(239, 68, 68, 0.35);"
                    "}"
                );
            }
        }

        // Synchronize Close button side (Left or Right) with global Appearance setting
        if (m_headerLayout && m_lblIcon && m_lblTitle && m_btnTitleClose) {
            while (QLayoutItem *it = m_headerLayout->takeAt(0)) {
                if (!it->widget()) delete it;
            }
            if (ThemeManager::closeButtonPosition() == CloseButtonPosition::Left) {
                m_headerLayout->addWidget(m_btnTitleClose);
                m_headerLayout->addWidget(m_lblIcon);
                m_headerLayout->addWidget(m_lblTitle);
                m_headerLayout->addStretch(1);
            } else {
                m_headerLayout->addWidget(m_lblIcon);
                m_headerLayout->addWidget(m_lblTitle);
                m_headerLayout->addStretch(1);
                m_headerLayout->addWidget(m_btnTitleClose);
            }
        }
    }
}

void FramelessDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    updateThemeStyles();
}

void FramelessDialog::hideEvent(QHideEvent *event)
{
    unsetCursor();
    while (QGuiApplication::overrideCursor()) {
        QGuiApplication::restoreOverrideCursor();
    }
    QDialog::hideEvent(event);
}

void FramelessDialog::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange) {
        updateThemeStyles();
    } else if (event->type() == QEvent::WindowTitleChange) {
        if (m_lblTitle) {
            m_lblTitle->setText(windowTitle());
        }
    } else if (event->type() == QEvent::WindowIconChange) {
        if (m_lblIcon && !windowIcon().isNull()) {
            m_lblIcon->setPixmap(windowIcon().pixmap(20, 20));
        }
    }
}

void FramelessDialog::setResizable(bool resizable)
{
    m_resizable = resizable;
    if (!m_resizable) {
        unsetCursor();
    }
}

Qt::Edges FramelessDialog::calculateResizeEdges(const QPoint &globalPos) const
{
    if (!m_resizable || isMaximized() || isFullScreen()) {
        return Qt::Edges();
    }
    // Only allow resizing if dialog is set to be resizable
    if (maximumSize() == minimumSize()) {
        return Qt::Edges();
    }

    const QPoint localPos = mapFromGlobal(globalPos);
    const int margin = 8;
    Qt::Edges edges;

    if (localPos.x() >= 0 && localPos.x() <= margin) {
        edges |= Qt::LeftEdge;
    }
    if (localPos.x() >= width() - margin && localPos.x() <= width()) {
        edges |= Qt::RightEdge;
    }
    if (localPos.y() >= 0 && localPos.y() <= margin) {
        edges |= Qt::TopEdge;
    }
    if (localPos.y() >= height() - margin && localPos.y() <= height()) {
        edges |= Qt::BottomEdge;
    }

    return edges;
}

void FramelessDialog::updateResizeCursor(Qt::Edges edges)
{
    if (edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge)) {
        setCursor(Qt::SizeFDiagCursor);
    } else if (edges == (Qt::RightEdge | Qt::TopEdge) || edges == (Qt::LeftEdge | Qt::BottomEdge)) {
        setCursor(Qt::SizeBDiagCursor);
    } else if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
        setCursor(Qt::SizeHorCursor);
    } else if (edges & (Qt::TopEdge | Qt::BottomEdge)) {
        setCursor(Qt::SizeVerCursor);
    } else {
        unsetCursor();
    }
}

void FramelessDialog::performManualResize(const QPoint &globalPos)
{
    const QPoint delta = globalPos - m_resizeStartPos;
    QRect newGeom = m_resizeStartGeom;

    const int minW = minimumWidth();
    const int minH = minimumHeight();

    if (m_resizeEdges & Qt::LeftEdge) {
        int targetWidth = m_resizeStartGeom.width() - delta.x();
        if (targetWidth >= minW) {
            newGeom.setLeft(m_resizeStartGeom.left() + delta.x());
        } else {
            newGeom.setLeft(m_resizeStartGeom.right() - minW);
        }
    }
    if (m_resizeEdges & Qt::RightEdge) {
        int targetWidth = m_resizeStartGeom.width() + delta.x();
        if (targetWidth >= minW) {
            newGeom.setRight(m_resizeStartGeom.left() + targetWidth);
        }
    }
    if (m_resizeEdges & Qt::TopEdge) {
        int targetHeight = m_resizeStartGeom.height() - delta.y();
        if (targetHeight >= minH) {
            newGeom.setTop(m_resizeStartGeom.top() + delta.y());
        } else {
            newGeom.setTop(m_resizeStartGeom.bottom() - minH);
        }
    }
    if (m_resizeEdges & Qt::BottomEdge) {
        int targetHeight = m_resizeStartGeom.height() + delta.y();
        if (targetHeight >= minH) {
            newGeom.setBottom(m_resizeStartGeom.top() + targetHeight);
        }
    }

    setGeometry(newGeom);
}

bool FramelessDialog::eventFilter(QObject *watched, QEvent *event)
{
    auto *widget = qobject_cast<QWidget*>(watched);
    if (!widget || widget->window() != this) {
        return QDialog::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::MouseMove: {
        auto *me = static_cast<QMouseEvent*>(event);
        const QPoint globalPos = me->globalPosition().toPoint();

        if (m_isResizing && (me->buttons() & Qt::LeftButton)) {
            performManualResize(globalPos);
            return true;
        } else if (m_isDragging && (me->buttons() & Qt::LeftButton)) {
            QPoint delta = globalPos - m_dragStartPosition;
            move(m_windowStartPosition + delta);
            return true;
        } else if (m_resizable && me->buttons() == Qt::NoButton) {
            Qt::Edges edges = calculateResizeEdges(globalPos);
            updateResizeCursor(edges);
        }
        break;
    }
    case QEvent::MouseButtonPress: {
        auto *me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::LeftButton) {
            // Never hijack clicks targeting interactive controls inside the header bar (e.g. QComboBox, buttons, edits)
            auto isInteractiveWidget = [this](QObject *obj) -> bool {
                QWidget *w = qobject_cast<QWidget *>(obj);
                while (w && w != this && w != m_headerBar) {
                    if (qobject_cast<QComboBox *>(w) ||
                        qobject_cast<QAbstractButton *>(w) ||
                        qobject_cast<QLineEdit *>(w) ||
                        qobject_cast<QAbstractSpinBox *>(w) ||
                        qobject_cast<QAbstractSlider *>(w) ||
                        qobject_cast<QAbstractItemView *>(w)) {
                        return true;
                    }
                    w = w->parentWidget();
                }
                return false;
            };
            if (isInteractiveWidget(watched)) {
                break;
            }
            if (m_btnTitleClose && (watched == m_btnTitleClose || m_btnTitleClose->geometry().contains(m_headerBar->mapFromGlobal(me->globalPosition().toPoint())))) {
                break;
            }

            const QPoint globalPos = me->globalPosition().toPoint();
            if (m_resizable) {
                Qt::Edges edges = calculateResizeEdges(globalPos);
                if (edges) {
                    if (windowHandle() && windowHandle()->startSystemResize(edges)) {
                        me->accept();
                        return true;
                    }
                    m_isResizing = true;
                    m_resizeEdges = edges;
                    m_resizeStartPos = globalPos;
                    m_resizeStartGeom = geometry();
                    me->accept();
                    return true;
                }
            }

            // Also check child widget at cursor position in case the press was delivered to a sub-control
            if (QWidget *hit = childAt(mapFromGlobal(globalPos))) {
                if (isInteractiveWidget(hit)) {
                    break;
                }
            }

            // Check if pressing on header bar region
            QPoint localPos = mapFromGlobal(globalPos);
            if (localPos.y() <= 55) {
                if (windowHandle() && windowHandle()->startSystemMove()) {
                    me->accept();
                    return true;
                }
                m_isDragging = true;
                m_dragStartPosition = globalPos;
                m_windowStartPosition = pos();
                me->accept();
                return true;
            }
        }
        break;
    }
    case QEvent::MouseButtonRelease: {
        auto *me = static_cast<QMouseEvent*>(event);
        if (me->button() == Qt::LeftButton) {
            if (m_isResizing) {
                m_isResizing = false;
                if (m_resizable) {
                    updateResizeCursor(calculateResizeEdges(me->globalPosition().toPoint()));
                } else {
                    unsetCursor();
                }
            }
            if (m_isDragging) {
                m_isDragging = false;
            }
        }
        break;
    }
    case QEvent::Leave:
    case QEvent::WindowDeactivate:
    case QEvent::FocusOut: {
        if (!m_isResizing) {
            unsetCursor();
            while (QGuiApplication::overrideCursor()) {
                QGuiApplication::restoreOverrideCursor();
            }
        }
        break;
    }
    default:
        break;
    }

    return QDialog::eventFilter(watched, event);
}

namespace {
QLabel *buildMessageLabel(QWidget *parent, const QString &text, const QString &textColor)
{
    auto *lbl = new QLabel(parent);
    lbl->setTextFormat(Qt::mightBeRichText(text) ? Qt::RichText : Qt::PlainText);
    lbl->setText(text);
    lbl->setWordWrap(true);
    lbl->setOpenExternalLinks(true);
    lbl->setTextInteractionFlags(Qt::TextBrowserInteraction);
    lbl->setStyleSheet(QStringLiteral(
        "QLabel { color: %1; font-size: 13px; background: transparent; }"
    ).arg(textColor));
    return lbl;
}

QString primaryButtonStyle(bool destructive = false)
{
    if (destructive) {
        return QStringLiteral(
            "QPushButton { background: #ef4444; color: #ffffff; border: none; border-radius: 8px; padding: 6px 18px; font-weight: 600; font-size: 12.5px; }"
            "QPushButton:hover { background: #dc2626; }"
            "QPushButton:pressed { background: #b91c1c; }"
        );
    }
    return QStringLiteral(
        "QPushButton { background: #3b82f6; color: #ffffff; border: none; border-radius: 8px; padding: 6px 18px; font-weight: 600; font-size: 12.5px; }"
        "QPushButton:hover { background: #2563eb; }"
        "QPushButton:pressed { background: #1d4ed8; }"
    );
}

QString secondaryButtonStyle(bool isLight)
{
    const QString bg = isLight ? QStringLiteral("rgba(15, 23, 42, 0.06)") : QStringLiteral("rgba(255, 255, 255, 0.08)");
    const QString color = isLight ? QStringLiteral("#1e293b") : QStringLiteral("#e2e8f0");
    const QString border = isLight ? QStringLiteral("rgba(148, 163, 184, 0.55)") : QStringLiteral("rgba(148, 163, 184, 0.28)");
    const QString hover = isLight ? QStringLiteral("rgba(15, 23, 42, 0.12)") : QStringLiteral("rgba(255, 255, 255, 0.15)");
    return QStringLiteral(
        "QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 6px 16px; font-weight: 500; font-size: 12.5px; }"
        "QPushButton:hover { background: %4; }"
    ).arg(bg, color, border, hover);
}
} // namespace

void FramelessDialog::showMessage(QWidget *parent,
                                  const QString &title,
                                  const QString &text,
                                  MessageSeverity severity)
{
    FramelessDialog dlg(parent);
    dlg.setDialogTitle(title);
    dlg.setResizable(false);
    dlg.setMinimumWidth(380);
    dlg.setMaximumWidth(520);

    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString textColor = isLight ? QStringLiteral("#1e293b") : QStringLiteral("#e2e8f0");

    QString badgeGlyph = QStringLiteral("ℹ");
    QString badgeBg = isLight ? QStringLiteral("rgba(59, 130, 246, 0.14)") : QStringLiteral("rgba(59, 130, 246, 0.22)");
    QString badgeFg = isLight ? QStringLiteral("#1d4ed8") : QStringLiteral("#60a5fa");
    if (severity == MessageSeverity::Warning) {
        badgeGlyph = QStringLiteral("⚠");
        badgeBg = isLight ? QStringLiteral("rgba(245, 158, 11, 0.16)") : QStringLiteral("rgba(245, 158, 11, 0.22)");
        badgeFg = isLight ? QStringLiteral("#b45309") : QStringLiteral("#fbbf24");
    } else if (severity == MessageSeverity::Error) {
        badgeGlyph = QStringLiteral("✕");
        badgeBg = isLight ? QStringLiteral("rgba(239, 68, 68, 0.14)") : QStringLiteral("rgba(239, 68, 68, 0.22)");
        badgeFg = isLight ? QStringLiteral("#b91c1c") : QStringLiteral("#f87171");
    }

    auto *bodyRow = new QHBoxLayout();
    bodyRow->setContentsMargins(2, 4, 2, 6);
    bodyRow->setSpacing(12);

    auto *lblBadge = new QLabel(badgeGlyph, &dlg);
    lblBadge->setFixedSize(34, 34);
    lblBadge->setAlignment(Qt::AlignCenter);
    lblBadge->setStyleSheet(QStringLiteral(
        "QLabel { background: %1; color: %2; border-radius: 17px; font-size: 16px; font-weight: 700; }"
    ).arg(badgeBg, badgeFg));
    bodyRow->addWidget(lblBadge, 0, Qt::AlignTop);

    QLabel *lblMsg = buildMessageLabel(&dlg, text, textColor);
    bodyRow->addWidget(lblMsg, 1, Qt::AlignVCenter);
    dlg.contentLayout()->addLayout(bodyRow);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 6, 0, 0);
    btnRow->addStretch();

    auto *btnOk = new QPushButton(tr("OK"), &dlg);
    btnOk->setCursor(Qt::PointingHandCursor);
    btnOk->setDefault(true);
    btnOk->setStyleSheet(primaryButtonStyle(false));
    connect(btnOk, &QPushButton::clicked, &dlg, &QDialog::accept);
    btnRow->addWidget(btnOk);

    dlg.contentLayout()->addLayout(btnRow);
    dlg.adjustSize();
    dlg.exec();
}

bool FramelessDialog::askConfirmation(QWidget *parent,
                                      const QString &title,
                                      const QString &text,
                                      const QString &confirmText,
                                      const QString &cancelText,
                                      bool destructive)
{
    FramelessDialog dlg(parent);
    dlg.setDialogTitle(title);
    dlg.setResizable(false);
    dlg.setMinimumWidth(400);
    dlg.setMaximumWidth(540);

    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString textColor = isLight ? QStringLiteral("#1e293b") : QStringLiteral("#e2e8f0");

    auto *bodyRow = new QHBoxLayout();
    bodyRow->setContentsMargins(2, 4, 2, 6);
    bodyRow->setSpacing(12);

    auto *lblBadge = new QLabel(QStringLiteral("?"), &dlg);
    lblBadge->setFixedSize(34, 34);
    lblBadge->setAlignment(Qt::AlignCenter);
    lblBadge->setStyleSheet(QStringLiteral(
        "QLabel { background: %1; color: %2; border-radius: 17px; font-size: 16px; font-weight: 700; }"
    ).arg(destructive
              ? (isLight ? QStringLiteral("rgba(239, 68, 68, 0.14)") : QStringLiteral("rgba(239, 68, 68, 0.22)"))
              : (isLight ? QStringLiteral("rgba(59, 130, 246, 0.14)") : QStringLiteral("rgba(59, 130, 246, 0.22)")),
          destructive
              ? (isLight ? QStringLiteral("#b91c1c") : QStringLiteral("#f87171"))
              : (isLight ? QStringLiteral("#1d4ed8") : QStringLiteral("#60a5fa"))));
    bodyRow->addWidget(lblBadge, 0, Qt::AlignTop);

    QLabel *lblMsg = buildMessageLabel(&dlg, text, textColor);
    bodyRow->addWidget(lblMsg, 1, Qt::AlignVCenter);
    dlg.contentLayout()->addLayout(bodyRow);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 6, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch();

    auto *btnCancel = new QPushButton(cancelText.isEmpty() ? tr("No") : cancelText, &dlg);
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setStyleSheet(secondaryButtonStyle(isLight));
    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    btnRow->addWidget(btnCancel);

    auto *btnConfirm = new QPushButton(confirmText.isEmpty() ? tr("Yes") : confirmText, &dlg);
    btnConfirm->setCursor(Qt::PointingHandCursor);
    btnConfirm->setStyleSheet(primaryButtonStyle(destructive));
    connect(btnConfirm, &QPushButton::clicked, &dlg, &QDialog::accept);
    btnRow->addWidget(btnConfirm);

    // Keep Enter mapped to the safe Cancel action for destructive prompts
    QPushButton *defaultBtn = destructive ? btnCancel : btnConfirm;
    defaultBtn->setDefault(true);
    defaultBtn->setFocus();

    dlg.contentLayout()->addLayout(btnRow);
    dlg.adjustSize();
    return dlg.exec() == QDialog::Accepted;
}

QString FramelessDialog::getTextInput(QWidget *parent,
                                      const QString &title,
                                      const QString &label,
                                      const QString &defaultValue,
                                      bool passwordMode,
                                      bool *ok)
{
    FramelessDialog dlg(parent);
    dlg.setDialogTitle(title);
    dlg.setResizable(false);
    dlg.setMinimumWidth(400);
    dlg.setMaximumWidth(520);

    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString textColor = isLight ? QStringLiteral("#1e293b") : QStringLiteral("#e2e8f0");
    const QString inputBg = isLight ? QStringLiteral("#ffffff") : QStringLiteral("rgba(15, 23, 42, 0.72)");
    const QString inputBorder = isLight ? QStringLiteral("rgba(148, 163, 184, 0.55)") : QStringLiteral("rgba(148, 163, 184, 0.28)");

    QLabel *lblPrompt = buildMessageLabel(&dlg, label, textColor);
    dlg.contentLayout()->addWidget(lblPrompt);

    auto *edit = new QLineEdit(&dlg);
    edit->setText(defaultValue);
    edit->setEchoMode(passwordMode ? QLineEdit::Password : QLineEdit::Normal);
    edit->setMinimumHeight(34);
    edit->setStyleSheet(QStringLiteral(
        "QLineEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 4px 10px; font-size: 13px; }"
        "QLineEdit:focus { border: 1.5px solid #3b82f6; }"
    ).arg(inputBg, textColor, inputBorder));
    edit->selectAll();
    connect(edit, &QLineEdit::returnPressed, &dlg, &QDialog::accept);
    dlg.contentLayout()->addWidget(edit);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 6, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch();

    auto *btnCancel = new QPushButton(tr("Cancel"), &dlg);
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setStyleSheet(secondaryButtonStyle(isLight));
    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    btnRow->addWidget(btnCancel);

    auto *btnOk = new QPushButton(tr("OK"), &dlg);
    btnOk->setCursor(Qt::PointingHandCursor);
    btnOk->setDefault(true);
    btnOk->setStyleSheet(primaryButtonStyle(false));
    connect(btnOk, &QPushButton::clicked, &dlg, &QDialog::accept);
    btnRow->addWidget(btnOk);

    dlg.contentLayout()->addLayout(btnRow);
    dlg.adjustSize();
    edit->setFocus();

    const bool accepted = (dlg.exec() == QDialog::Accepted);
    if (ok) {
        *ok = accepted;
    }
    return accepted ? edit->text() : QString();
}

QString FramelessDialog::getItemSelection(QWidget *parent,
                                          const QString &title,
                                          const QString &label,
                                          const QStringList &items,
                                          int currentIndex,
                                          bool *ok)
{
    FramelessDialog dlg(parent);
    dlg.setDialogTitle(title);
    dlg.setResizable(false);
    dlg.setMinimumWidth(440);
    dlg.setMaximumWidth(600);

    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString textColor = isLight ? QStringLiteral("#1e293b") : QStringLiteral("#e2e8f0");
    const QString inputBg = isLight ? QStringLiteral("#ffffff") : QStringLiteral("rgba(15, 23, 42, 0.72)");
    const QString inputBorder = isLight ? QStringLiteral("rgba(148, 163, 184, 0.55)") : QStringLiteral("rgba(148, 163, 184, 0.28)");
    const QString popupBg = isLight ? QStringLiteral("#ffffff") : QStringLiteral("#1e293b");

    QLabel *lblPrompt = buildMessageLabel(&dlg, label, textColor);
    dlg.contentLayout()->addWidget(lblPrompt);

    auto *combo = new QComboBox(&dlg);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(36);
    combo->addItems(items);
    for (int i = 0; i < items.size(); ++i) {
        combo->setItemData(i, items[i], Qt::ToolTipRole);
    }
    if (!items.isEmpty()) {
        combo->setCurrentIndex(qBound(0, currentIndex, items.size() - 1));
    }
    combo->setMinimumHeight(34);
    combo->setMaximumWidth(560);
    if (auto *v = combo->view()) {
        v->setTextElideMode(Qt::ElideRight);
        v->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        v->setMaximumWidth(560);
    }
    combo->setStyleSheet(QStringLiteral(
        "QComboBox { background: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 4px 10px; font-size: 13px; }"
        "QComboBox:focus { border: 1.5px solid #3b82f6; }"
        "QComboBox::drop-down { border: none; width: 24px; }"
        "QComboBox QAbstractItemView { background: %4; color: %2; selection-background-color: #2563eb; selection-color: #ffffff; }"
    ).arg(inputBg, textColor, inputBorder, popupBg));
    dlg.contentLayout()->addWidget(combo);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 6, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch();

    auto *btnCancel = new QPushButton(tr("Cancel"), &dlg);
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setStyleSheet(secondaryButtonStyle(isLight));
    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    btnRow->addWidget(btnCancel);

    auto *btnOk = new QPushButton(tr("OK"), &dlg);
    btnOk->setCursor(Qt::PointingHandCursor);
    btnOk->setDefault(true);
    btnOk->setStyleSheet(primaryButtonStyle(false));
    connect(btnOk, &QPushButton::clicked, &dlg, &QDialog::accept);
    btnRow->addWidget(btnOk);

    dlg.contentLayout()->addLayout(btnRow);
    dlg.adjustSize();
    combo->setFocus();

    const bool accepted = (dlg.exec() == QDialog::Accepted);
    if (ok) {
        *ok = accepted;
    }
    return accepted ? combo->currentText() : QString();
}
