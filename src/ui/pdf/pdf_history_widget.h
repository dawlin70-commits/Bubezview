/**
 * @file pdf_history_widget.h
 * @brief Interactive visual history panel and snapshot carousel for PDF modifications.
 */

#pragma once

#include <QWidget>
#include "dialogs/frameless_dialog.h"
#include <QScrollArea>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QList>
#include <QPointer>
#include <QTimer>
#include "core/interfaces/i_pdf_viewer.h"

/**
 * @class PdfHistoryCard
 * @brief Photo-first clickable slide card representing a past snapshot with edge-to-edge preview.
 */
class PdfHistoryCard : public QFrame
{
    Q_OBJECT

public:
    explicit PdfHistoryCard(const PdfHistoryStep &step, QWidget *parent = nullptr);
    int stepIndex() const { return m_step.index; }
    bool isCurrent() const { return m_step.isCurrent; }
    const PdfHistoryStep &step() const { return m_step; }

signals:
    void clicked(int index);
    void hovered(PdfHistoryCard *card);
    void unhovered(PdfHistoryCard *card);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    void updateStyle(bool hovered);

    PdfHistoryStep m_step;
    QLabel *m_lblThumbnail = nullptr;
    QLabel *m_lblTitle = nullptr;
};

/**
 * @class PdfHistoryWidget
 * @brief Compact scrollable photo-first grid of visual snapshots (newest first) with hover zoom preview.
 */
class PdfHistoryWidget : public FramelessDialog
{
    Q_OBJECT

public:
    explicit PdfHistoryWidget(QWidget *parent = nullptr);
    ~PdfHistoryWidget() override;

    /**
     * @brief Populates the grid with recorded history steps (displayed newest-first).
     * @param steps Chronologically ordered list of history state entries.
     */
    void setHistorySteps(const QList<PdfHistoryStep> &steps);

    /**
     * @brief Re-styles the history viewer for light/dark themes.
     */
    void updateTheme();

signals:
    /**
     * @brief Emitted when the user selects a past snapshot card.
     * @param index Target snapshot step index.
     */
    void stepSelected(int index);

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void showHoverPreviewFor(PdfHistoryCard *card);
    void hideHoverPreview();

    static constexpr int kGridColumns = 5;

    QScrollArea *m_scrollArea = nullptr;
    QWidget *m_cardContainer = nullptr;
    QGridLayout *m_cardLayout = nullptr;
    QLabel *m_lblEmpty = nullptr;

    // Floating enlarged hover preview popup
    QFrame *m_hoverPopup = nullptr;
    QLabel *m_hoverImgLabel = nullptr;
    QLabel *m_hoverCaptionLabel = nullptr;
    QTimer *m_hoverTimer = nullptr;
    QPointer<PdfHistoryCard> m_hoveredCard;
};
