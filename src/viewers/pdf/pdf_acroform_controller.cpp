/**
 * @file pdf_acroform_controller.cpp
 * @brief Implementation of PdfAcroFormController shared between PdfBaseCanvas and PdfPageWidget.
 */

#include "pdf_acroform_controller.h"
#include "pdf_canvas_tools.h"

#include <poppler/qt6/poppler-qt6.h>
#include <poppler/qt6/poppler-form.h>

#include <QWidget>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QComboBox>
#include <QListWidget>
#include <QAbstractItemView>
#include <QScrollArea>
#include <QKeyEvent>
#include <QPalette>
#include <QTimer>
#include <algorithm>
#include <cmath>

PdfAcroFormController::PdfAcroFormController(QWidget *hostCanvas)
    : QObject(hostCanvas)
    , m_host(hostCanvas)
{
}

PdfAcroFormController::~PdfAcroFormController()
{
    closeEditor(false);
}

bool PdfAcroFormController::documentHasInteractiveForms(Poppler::Document *doc)
{
    if (!doc || doc->numPages() <= 0) return false;
    // Fast O(1) check: skip scanning pages if the PDF catalog has no AcroForm dictionary
    if (doc->formType() != Poppler::Document::AcroForm) return false;

    const int pagesToCheck = std::min(doc->numPages(), 20);
    for (int i = 0; i < pagesToCheck; ++i) {
        std::unique_ptr<Poppler::Page> p(doc->page(i));
        if (!p) continue;
        const auto fields = p->formFields();
        for (const auto &field : fields) {
            if (!field || !field->isVisible() || field->isReadOnly()) continue;
            if (field->type() == Poppler::FormField::FormText ||
                field->type() == Poppler::FormField::FormChoice) {
                return true;
            }
            if (field->type() == Poppler::FormField::FormButton) {
                const auto *btn = static_cast<const Poppler::FormFieldButton *>(field.get());
                if (btn->buttonType() == Poppler::FormFieldButton::CheckBox ||
                    btn->buttonType() == Poppler::FormFieldButton::Radio) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool PdfAcroFormController::documentHasSignatureFields(Poppler::Document *doc)
{
    int dummyPage = -1;
    return !firstSignatureFieldRect(doc, 0, dummyPage).isEmpty();
}

QRectF PdfAcroFormController::firstSignatureFieldRect(Poppler::Document *doc, int preferredPage, int &outPageIndex)
{
    outPageIndex = -1;
    if (!doc || doc->numPages() <= 0) return QRectF();
    if (doc->formType() != Poppler::Document::AcroForm) return QRectF();

    auto findOnPage = [doc](int pageIdx) -> QRectF {
        if (pageIdx < 0 || pageIdx >= doc->numPages()) return QRectF();
        std::unique_ptr<Poppler::Page> p(doc->page(pageIdx));
        if (!p) return QRectF();
        const auto fields = p->formFields();
        for (const auto &field : fields) {
            if (field && field->isVisible() && field->type() == Poppler::FormField::FormSignature) {
                const QRectF r = field->rect().normalized();
                if (!r.isEmpty()) return r;
            }
        }
        return QRectF();
    };

    if (preferredPage >= 0 && preferredPage < doc->numPages()) {
        const QRectF r = findOnPage(preferredPage);
        if (!r.isEmpty()) {
            outPageIndex = preferredPage;
            return r;
        }
    }

    const int pagesToCheck = std::min(doc->numPages(), 20);
    for (int i = 0; i < pagesToCheck; ++i) {
        if (i == preferredPage) continue;
        const QRectF r = findOnPage(i);
        if (!r.isEmpty()) {
            outPageIndex = i;
            return r;
        }
    }
    return QRectF();
}

void PdfAcroFormController::ensurePageLoaded(Poppler::Document *doc, int pageIndex)
{
    if (!doc || pageIndex < 0 || pageIndex >= doc->numPages()) return;
    if (m_fieldsByPage.find(pageIndex) != m_fieldsByPage.end()) return;

    std::unique_ptr<Poppler::Page> p(doc->page(pageIndex));
    if (p) {
        m_fieldsByPage[pageIndex] = p->formFields();
    } else {
        m_fieldsByPage[pageIndex].clear();
    }
}

void PdfAcroFormController::clear(bool commit)
{
    closeEditor(commit);
    m_fieldsByPage.clear();
}

QRect PdfAcroFormController::editorGeometry() const
{
    return m_inlineEditor ? m_inlineEditor->geometry() : QRect();
}

void PdfAcroFormController::paintHighlights(QPainter &painter,
                                            int pageIndex,
                                            const QSize &pagePixelSize,
                                            int rotationDegrees) const
{
    auto it = m_fieldsByPage.find(pageIndex);
    if (it == m_fieldsByPage.end() || it->second.empty()) return;
    PdfCanvasTools::drawAcroFormHighlights(painter, it->second, pagePixelSize, rotationDegrees);
}

int PdfAcroFormController::findFieldAt(int pageIndex,
                                       const QPoint &localPos,
                                       const QSize &pagePixelSize,
                                       int rotationDegrees) const
{
    auto it = m_fieldsByPage.find(pageIndex);
    if (it == m_fieldsByPage.end() || it->second.empty() || pagePixelSize.isEmpty()) return -1;

    const auto &fields = it->second;
    for (int i = 0; i < static_cast<int>(fields.size()); ++i) {
        const auto &field = fields[static_cast<size_t>(i)];
        if (!field || !field->isVisible()) continue;

        if (field->type() == Poppler::FormField::FormButton) {
            const auto *btn = static_cast<const Poppler::FormFieldButton *>(field.get());
            if (btn->buttonType() == Poppler::FormFieldButton::Push) continue;
        } else if (field->type() != Poppler::FormField::FormText &&
                   field->type() != Poppler::FormField::FormChoice &&
                   field->type() != Poppler::FormField::FormSignature) {
            continue;
        }

        const QRect pixelRect = PdfCanvasTools::mapNormalizedRectToPixels(field->rect(), pagePixelSize, rotationDegrees);
        if (pixelRect.contains(localPos)) {
            return i;
        }
    }
    return -1;
}

bool PdfAcroFormController::handleMousePress(int pageIndex,
                                             const QPoint &localPos,
                                             const QRect &pageRect,
                                             int rotationDegrees,
                                             double scaleY)
{
    const int idx = findFieldAt(pageIndex, localPos, pageRect.size(), rotationDegrees);
    if (idx < 0) return false;

    auto it = m_fieldsByPage.find(pageIndex);
    if (it == m_fieldsByPage.end() || idx >= static_cast<int>(it->second.size())) return false;

    Poppler::FormField *field = it->second[static_cast<size_t>(idx)].get();
    if (!field || !field->isVisible()) return false;

    // Clicking a signature field triggers the signature placement / verification callback
    if (field->type() == Poppler::FormField::FormSignature) {
        closeEditor(true);
        if (m_onSignatureFieldClicked) {
            m_onSignatureFieldClicked(pageIndex, field->rect().normalized());
        }
        return true;
    }

    // Respect read-only fields: consume the click without opening an editor
    if (field->isReadOnly()) {
        closeEditor(true);
        return true;
    }

    if (field->type() == Poppler::FormField::FormButton) {
        closeEditor(true);
        auto *btn = static_cast<Poppler::FormFieldButton *>(field);
        if (btn->buttonType() == Poppler::FormFieldButton::CheckBox) {
            btn->setState(!btn->state());
            if (m_onPageModified) m_onPageModified(pageIndex);
            return true;
        }
        if (btn->buttonType() == Poppler::FormFieldButton::Radio) {
            if (!btn->state()) {
                const QList<int> siblings = btn->siblings();
                const QString fqName = btn->fullyQualifiedName();
                for (const auto &other : it->second) {
                    if (!other || other.get() == btn || other->type() != Poppler::FormField::FormButton) continue;
                    auto *otherBtn = static_cast<Poppler::FormFieldButton *>(other.get());
                    if (otherBtn->buttonType() != Poppler::FormFieldButton::Radio) continue;
                    const bool isSibling = siblings.contains(otherBtn->id()) ||
                                           (siblings.isEmpty() && !fqName.isEmpty() && otherBtn->fullyQualifiedName() == fqName);
                    if (isSibling && otherBtn->state()) {
                        otherBtn->setState(false);
                    }
                }
                btn->setState(true);
                if (m_onPageModified) m_onPageModified(pageIndex);
            }
            return true;
        }
        return false;
    }

    if (field->type() == Poppler::FormField::FormText || field->type() == Poppler::FormField::FormChoice) {
        openEditor(pageIndex, idx, pageRect, rotationDegrees, scaleY);
        return true;
    }

    return false;
}

bool PdfAcroFormController::handleDoubleClick(int pageIndex,
                                              const QPoint &localPos,
                                              const QRect &pageRect,
                                              int rotationDegrees,
                                              double scaleY)
{
    const int idx = findFieldAt(pageIndex, localPos, pageRect.size(), rotationDegrees);
    if (idx < 0) return false;

    auto it = m_fieldsByPage.find(pageIndex);
    if (it != m_fieldsByPage.end() && idx < static_cast<int>(it->second.size())) {
        const auto &field = it->second[static_cast<size_t>(idx)];
        if (field && !field->isReadOnly() && field->type() == Poppler::FormField::FormButton) {
            const auto *btn = static_cast<const Poppler::FormFieldButton *>(field.get());
            if (btn->buttonType() == Poppler::FormFieldButton::CheckBox) {
                handleMousePress(pageIndex, localPos, pageRect, rotationDegrees, scaleY);
            }
        }
    }
    return true;
}

bool PdfAcroFormController::cursorForPos(int pageIndex,
                                         const QPoint &localPos,
                                         const QSize &pagePixelSize,
                                         int rotationDegrees,
                                         Qt::CursorShape &outCursor) const
{
    const int idx = findFieldAt(pageIndex, localPos, pagePixelSize, rotationDegrees);
    if (idx < 0) return false;

    auto it = m_fieldsByPage.find(pageIndex);
    if (it == m_fieldsByPage.end() || idx >= static_cast<int>(it->second.size())) return false;

    const auto &field = it->second[static_cast<size_t>(idx)];
    if (field->type() == Poppler::FormField::FormSignature) {
        outCursor = Qt::PointingHandCursor;
    } else if (field->isReadOnly()) {
        outCursor = Qt::ArrowCursor;
    } else if (field->type() == Poppler::FormField::FormText) {
        outCursor = Qt::IBeamCursor;
    } else {
        outCursor = Qt::PointingHandCursor;
    }
    return true;
}

void PdfAcroFormController::openEditor(int pageIndex,
                                       int fieldIndex,
                                       const QRect &pageRect,
                                       int rotationDegrees,
                                       double scaleY)
{
    closeEditor(true);
    if (!m_host || pageRect.isEmpty()) return;

    auto it = m_fieldsByPage.find(pageIndex);
    if (it == m_fieldsByPage.end() || fieldIndex < 0 || fieldIndex >= static_cast<int>(it->second.size())) return;

    Poppler::FormField *field = it->second[static_cast<size_t>(fieldIndex)].get();
    if (!field || !field->isVisible() || field->isReadOnly()) return;

    const QRect pixelRect = PdfCanvasTools::mapNormalizedRectToPixels(field->rect(), pageRect.size(), rotationDegrees);
    QRect canvasRect = pixelRect.translated(pageRect.topLeft());
    if (canvasRect.width() < 28) canvasRect.setWidth(28);
    if (canvasRect.height() < 22) canvasRect.setHeight(22);

    const int fontPx = qBound(11, qRound(canvasRect.height() * 0.58), 16);
    const QString commonStyle = QStringLiteral(
        "QLineEdit { background: #ffffff; color: #000000; border: 2px solid #3b82f6; border-radius: 3px; "
        "padding: 1px 4px; font-size: %1px; font-weight: normal; selection-background-color: #3b82f6; selection-color: #ffffff; }")
        .arg(fontPx);

    QPalette lightFormPal;
    lightFormPal.setColor(QPalette::Window, Qt::white);
    lightFormPal.setColor(QPalette::Base, Qt::white);
    lightFormPal.setColor(QPalette::AlternateBase, QColor(248, 250, 252));
    lightFormPal.setColor(QPalette::Text, Qt::black);
    lightFormPal.setColor(QPalette::WindowText, Qt::black);
    lightFormPal.setColor(QPalette::Button, Qt::white);
    lightFormPal.setColor(QPalette::ButtonText, Qt::black);
    lightFormPal.setColor(QPalette::Highlight, QColor(59, 130, 246));
    lightFormPal.setColor(QPalette::HighlightedText, Qt::white);

    m_activePageIndex = pageIndex;
    m_activeFieldIndex = fieldIndex;
    m_activePageRect = pageRect;
    m_activeRotation = rotationDegrees;
    m_activeScaleY = scaleY;

    if (field->type() == Poppler::FormField::FormText) {
        auto *tf = static_cast<Poppler::FormFieldText *>(field);
        const int maxLen = tf->maximumLength();

        if (tf->textType() == Poppler::FormFieldText::Multiline) {
            auto *pte = new QPlainTextEdit(m_host);
            pte->setGeometry(canvasRect);
            pte->setPalette(lightFormPal);
            pte->setPlainText(tf->text());
            pte->setStyleSheet(QStringLiteral(
                "QPlainTextEdit { background: #ffffff; color: #000000; border: 2px solid #3b82f6; border-radius: 3px; "
                "padding: 2px 4px; font-size: 13px; font-weight: normal; selection-background-color: #3b82f6; selection-color: #ffffff; }"));
            pte->setTabChangesFocus(false);
            if (maxLen > 0) {
                connect(pte, &QPlainTextEdit::textChanged, this, [pte, maxLen]() {
                    const QString txt = pte->toPlainText();
                    if (txt.size() > maxLen) {
                        QTextCursor cur = pte->textCursor();
                        const int pos = qMin(cur.position(), maxLen);
                        pte->blockSignals(true);
                        pte->setPlainText(txt.left(maxLen));
                        cur.setPosition(pos);
                        pte->setTextCursor(cur);
                        pte->blockSignals(false);
                    }
                });
            }
            pte->installEventFilter(this);
            pte->show();
            pte->setFocus();
            m_inlineEditor = pte;
        } else {
            auto *le = new QLineEdit(m_host);
            le->setGeometry(canvasRect);
            le->setPalette(lightFormPal);
            le->setText(tf->text());
            if (maxLen > 0) {
                le->setMaxLength(maxLen);
            }
            if (tf->isPassword()) {
                le->setEchoMode(QLineEdit::Password);
            }
            le->setStyleSheet(commonStyle);
            le->installEventFilter(this);
            le->show();
            le->setFocus();
            le->selectAll();
            m_inlineEditor = le;
        }
    } else if (field->type() == Poppler::FormField::FormChoice) {
        auto *cf = static_cast<Poppler::FormFieldChoice *>(field);
        const QStringList choices = cf->choices();
        const QList<int> current = cf->currentChoices();
        const int choiceFontPx = qBound(12, qRound(11.0 * scaleY), 16);

        if (cf->choiceType() == Poppler::FormFieldChoice::ListBox && cf->multiSelect()) {
            auto *lw = new QListWidget(m_host);
            QRect listRect = canvasRect;
            if (listRect.height() < 76) listRect.setHeight(76);
            lw->setGeometry(listRect);
            lw->setPalette(lightFormPal);
            lw->setSelectionMode(QAbstractItemView::MultiSelection);
            lw->setStyleSheet(QStringLiteral(
                "QListWidget { background: #ffffff; color: #000000; border: 2px solid #3b82f6; border-radius: 3px; "
                "font-size: %1px; font-weight: normal; outline: none; }"
                "QListWidget::item { color: #000000; background: #ffffff; padding: 2px 6px; font-weight: normal; }"
                "QListWidget::item:hover { background: #eff6ff; color: #000000; }"
                "QListWidget::item:selected { background: #3b82f6; color: #ffffff; }").arg(choiceFontPx));
            for (int i = 0; i < choices.size(); ++i) {
                auto *item = new QListWidgetItem(choices[i], lw);
                if (current.contains(i)) {
                    item->setSelected(true);
                }
            }
            lw->installEventFilter(this);
            lw->show();
            lw->setFocus();
            m_inlineEditor = lw;
        } else {
            auto *cb = new QComboBox(m_host);
            QRect comboRect = canvasRect;
            if (comboRect.height() < 26) comboRect.setHeight(26);
            cb->setGeometry(comboRect);
            cb->setPalette(lightFormPal);
            cb->setEditable(cf->isEditable());
            cb->addItems(choices);
            if (!current.isEmpty() && current.first() >= 0 && current.first() < choices.size()) {
                cb->setCurrentIndex(current.first());
            } else if (cf->isEditable() && !cf->editChoice().isEmpty()) {
                cb->setCurrentText(cf->editChoice());
            } else {
                cb->setCurrentIndex(-1);
            }
            cb->setStyleSheet(QStringLiteral(
                "QComboBox { background: #ffffff; color: #000000; border: 2px solid #3b82f6; border-radius: 3px; "
                "padding: 1px 24px 1px 6px; font-size: %1px; font-weight: normal; }"
                "QComboBox::drop-down { subcontrol-origin: border; subcontrol-position: top right; width: 22px; "
                "border-left: 1px solid #cbd5e1; background: #f1f5f9; border-top-right-radius: 2px; border-bottom-right-radius: 2px; }"
                "QComboBox::drop-down:hover { background: #e2e8f0; }"
                "QComboBox::down-arrow { image: url(:/icons/chevron_down_dark.svg); width: 12px; height: 12px; }").arg(choiceFontPx));
            if (cb->lineEdit()) {
                cb->lineEdit()->setPalette(lightFormPal);
                cb->lineEdit()->setStyleSheet(QStringLiteral(
                    "QLineEdit { background: #ffffff; color: #000000; border: none; padding: 0px 2px; "
                    "font-size: %1px; font-weight: normal; selection-background-color: #3b82f6; selection-color: #ffffff; }").arg(choiceFontPx));
                cb->lineEdit()->installEventFilter(this);
            }
            if (QAbstractItemView *popupView = cb->view()) {
                popupView->setPalette(lightFormPal);
                popupView->setAutoFillBackground(true);
                popupView->setStyleSheet(QStringLiteral(
                    "QAbstractItemView { background-color: #ffffff; color: #000000; border: 1px solid #3b82f6; "
                    "border-radius: 0px; font-size: %1px; font-weight: normal; outline: none; }"
                    "QAbstractItemView::item { color: #000000; background-color: #ffffff; padding: 4px 8px; font-weight: normal; }"
                    "QAbstractItemView::item:hover { background-color: #dbeafe; color: #0f172a; }"
                    "QAbstractItemView::item:selected { background-color: #3b82f6; color: #ffffff; }").arg(choiceFontPx));
            }
            cb->installEventFilter(this);
            if (!cf->isEditable()) {
                connect(cb, QOverload<int>::of(&QComboBox::activated), this, [this](int) {
                    closeEditor(true);
                    if (m_host) m_host->setFocus();
                });
            }
            cb->show();
            cb->setFocus();
            m_inlineEditor = cb;
            QTimer::singleShot(0, cb, [cb]() {
                if (cb && cb->isVisible()) cb->showPopup();
            });
        }
    }
}

void PdfAcroFormController::closeEditor(bool commit)
{
    if (!m_inlineEditor) {
        m_activePageIndex = -1;
        m_activeFieldIndex = -1;
        return;
    }

    // Detach pointers first to guard against re-entrant focus/editing signals
    QWidget *editor = m_inlineEditor;
    const int pageIdx = m_activePageIndex;
    const int idx = m_activeFieldIndex;
    m_inlineEditor = nullptr;
    m_activePageIndex = -1;
    m_activeFieldIndex = -1;

    editor->removeEventFilter(this);
    if (auto *cb = qobject_cast<QComboBox *>(editor)) {
        if (cb->lineEdit()) cb->lineEdit()->removeEventFilter(this);
    }

    bool modified = false;
    auto it = m_fieldsByPage.find(pageIdx);
    if (commit && it != m_fieldsByPage.end() && idx >= 0 && idx < static_cast<int>(it->second.size())) {
        Poppler::FormField *field = it->second[static_cast<size_t>(idx)].get();
        if (field && !field->isReadOnly()) {
            if (field->type() == Poppler::FormField::FormText) {
                auto *tf = static_cast<Poppler::FormFieldText *>(field);
                QString newText;
                if (auto *le = qobject_cast<QLineEdit *>(editor)) {
                    newText = le->text();
                } else if (auto *pte = qobject_cast<QPlainTextEdit *>(editor)) {
                    newText = pte->toPlainText();
                }
                if (newText != tf->text()) {
                    tf->setText(newText);
                    tf->setAppearanceText(newText);
                    modified = true;
                }
            } else if (field->type() == Poppler::FormField::FormChoice) {
                auto *cf = static_cast<Poppler::FormFieldChoice *>(field);
                if (auto *lw = qobject_cast<QListWidget *>(editor)) {
                    QList<int> selected;
                    for (int i = 0; i < lw->count(); ++i) {
                        if (lw->item(i)->isSelected()) selected.append(i);
                    }
                    if (selected != cf->currentChoices()) {
                        cf->setCurrentChoices(selected);
                        modified = true;
                    }
                } else if (auto *cb = qobject_cast<QComboBox *>(editor)) {
                    const int selIdx = cb->currentIndex();
                    const QString curText = cb->currentText();
                    if (cf->isEditable() && (selIdx < 0 || cb->itemText(selIdx) != curText)) {
                        if (curText != cf->editChoice()) {
                            cf->setEditChoice(curText);
                            modified = true;
                        }
                    } else if (selIdx >= 0) {
                        const QList<int> newChoices = {selIdx};
                        if (newChoices != cf->currentChoices()) {
                            cf->setCurrentChoices(newChoices);
                            modified = true;
                        }
                    }
                }
            }
        }
    }

    editor->hide();
    editor->deleteLater();

    if (modified && m_onPageModified) {
        m_onPageModified(pageIdx);
    }
}

void PdfAcroFormController::focusAdjacentField(int pageIndex,
                                               int currentIndex,
                                               bool backwards,
                                               const QRect &pageRect,
                                               int rotationDegrees,
                                               double scaleY)
{
    auto it = m_fieldsByPage.find(pageIndex);
    if (it == m_fieldsByPage.end() || it->second.empty() || pageRect.isEmpty()) return;

    struct OrderedField {
        int index;
        QRect rect;
    };
    QVector<OrderedField> editable;
    const auto &fields = it->second;
    for (int i = 0; i < static_cast<int>(fields.size()); ++i) {
        const auto &field = fields[static_cast<size_t>(i)];
        if (!field || !field->isVisible() || field->isReadOnly()) continue;
        if (field->type() != Poppler::FormField::FormText &&
            field->type() != Poppler::FormField::FormChoice) {
            continue;
        }
        const QRect r = PdfCanvasTools::mapNormalizedRectToPixels(field->rect(), pageRect.size(), rotationDegrees);
        editable.append({i, r});
    }

    if (editable.isEmpty()) return;

    // Visual reading order: top-to-bottom (grouping lines within 8px tolerance), then left-to-right
    std::sort(editable.begin(), editable.end(), [](const OrderedField &a, const OrderedField &b) {
        if (std::abs(a.rect.top() - b.rect.top()) > 8) {
            return a.rect.top() < b.rect.top();
        }
        return a.rect.left() < b.rect.left();
    });

    int pos = -1;
    for (int i = 0; i < editable.size(); ++i) {
        if (editable[i].index == currentIndex) {
            pos = i;
            break;
        }
    }

    const int n = editable.size();
    const int nextPos = (pos < 0)
        ? (backwards ? n - 1 : 0)
        : (backwards ? (pos - 1 + n) % n : (pos + 1) % n);

    const int targetIdx = editable[nextPos].index;
    openEditor(pageIndex, targetIdx, pageRect, rotationDegrees, scaleY);

    // Keep the newly focused editor visible inside the enclosing QScrollArea
    if (m_inlineEditor && m_host) {
        QScrollArea *sa = nullptr;
        QWidget *p = m_host->parentWidget();
        while (p) {
            if ((sa = qobject_cast<QScrollArea *>(p))) break;
            p = p->parentWidget();
        }
        if (sa) {
            const QPoint center = m_inlineEditor->geometry().center();
            sa->ensureVisible(center.x(), center.y(), 40, 40);
        }
    }
}

bool PdfAcroFormController::eventFilter(QObject *watched, QEvent *event)
{
    if (m_inlineEditor && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        bool isEditorTarget = (watched == m_inlineEditor);
        if (!isEditorTarget) {
            if (auto *cb = qobject_cast<QComboBox *>(m_inlineEditor)) {
                isEditorTarget = (watched == cb->lineEdit());
            }
        }
        if (isEditorTarget) {
            auto *ke = static_cast<QKeyEvent *>(event);
            const int key = ke->key();

            if (event->type() == QEvent::ShortcutOverride) {
                const bool isCommitEnter = (key == Qt::Key_Return || key == Qt::Key_Enter) &&
                                           (!qobject_cast<QPlainTextEdit *>(m_inlineEditor) ||
                                            (ke->modifiers() & Qt::ControlModifier));
                if (key == Qt::Key_Escape || key == Qt::Key_Tab || key == Qt::Key_Backtab || isCommitEnter) {
                    event->accept();
                    return true;
                }
                return QObject::eventFilter(watched, event);
            }

            if (key == Qt::Key_Escape) {
                closeEditor(false);
                if (m_host) m_host->setFocus();
                return true;
            }
            if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
                const int pageIdx = m_activePageIndex;
                const int curIdx = m_activeFieldIndex;
                const QRect pRect = m_activePageRect;
                const int rot = m_activeRotation;
                const double sy = m_activeScaleY;
                const bool backwards = (key == Qt::Key_Backtab) || (ke->modifiers() & Qt::ShiftModifier);
                closeEditor(true);
                focusAdjacentField(pageIdx, curIdx, backwards, pRect, rot, sy);
                return true;
            }
            if (key == Qt::Key_Return || key == Qt::Key_Enter) {
                if (qobject_cast<QPlainTextEdit *>(m_inlineEditor)) {
                    if (ke->modifiers() & Qt::ControlModifier) {
                        closeEditor(true);
                        if (m_host) m_host->setFocus();
                        return true;
                    }
                } else {
                    closeEditor(true);
                    if (m_host) m_host->setFocus();
                    return true;
                }
            }
        }
    }
    return QObject::eventFilter(watched, event);
}
