/**
 * @file pdf_base_canvas.h
 * @brief Continuous interactive canvas widget for rendering PDF pages in PdfBaseViewer.
 *
 * Handles high-DPI rasterization with Poppler, smooth scrolling, text selection,
 * search term visual highlighting, and contextual canvas actions.
 */

#pragma once

#include <QWidget>
#include <QRect>
#include <QRectF>
#include <QVector>
#include <QMap>
#include <QImage>
#include <QTimer>
#include <QUrl>
#include <memory>
#include <vector>

#include <poppler/qt6/poppler-qt6.h>

class QScrollArea;
class QPaintEvent;
class QMouseEvent;
class QWheelEvent;
class QContextMenuEvent;
class QKeyEvent;
class PdfAcroFormController;

/**
 * @class PdfBaseCanvas
 * @brief Interactive drawing canvas rendering vertical continuous PDF pages.
 */
class PdfBaseCanvas : public QWidget
{
    Q_OBJECT

public:
    explicit PdfBaseCanvas(QWidget *parent = nullptr);
    ~PdfBaseCanvas() override = default;

    /**
     * @brief Configures document, zoom, rotation, and viewport layout.
     * @param doc Poppler Document pointer (non-owning).
     * @param zoom Display scale factor (1.0 = 100%).
     * @param rotation Clockwise view rotation degrees (0, 90, 180, 270).
     * @param availWidth Total available viewport pixel width for centering.
     * @param availHeight Total available viewport pixel height for fitting.
     * @param fitToPage If true, each page scales to fit viewport width and height.
     * @param fitToWidth If true, each page scales to fit viewport width.
     */
    void setDocument(Poppler::Document *doc, double zoom, int rotation, int availWidth, int availHeight = 600, bool fitToPage = false, bool fitToWidth = false);

    /**
     * @brief Effective scale factor for a specific page.
     */
    double pageScale(int pageIndex) const;

    /**
     * @brief Returns rotated dimensions for a specific page in points.
     */
    QSizeF getRotatedPageSize(int pageIndex) const;

    /**
     * @brief Clears document layout and frees cached rendered page bitmaps.
     */
    void clear();

    /**
     * @brief Total number of pages laid out.
     */
    int pageCount() const { return m_pageRects.size(); }

    /**
     * @brief Canvas coordinate bounds for a specific page.
     */
    Q_INVOKABLE QRect pageRect(int pageIndex) const;

    /**
     * @brief Finds which page corresponds to a vertical canvas coordinate.
     */
    int pageIndexAtY(int y) const;
    Q_INVOKABLE int pageIndexAtPos(const QPoint &pos) const { return pageIndexAtY(pos.y()); }
    Q_INVOKABLE int activePage() const { return m_selectedPageIndex >= 0 ? m_selectedPageIndex : 0; }

    /**
     * @brief True if user has selected text on canvas.
     */
    bool hasTextSelection() const { return !m_selectedText.isEmpty(); }

    /**
     * @brief Currently selected text string.
     */
    QString selectedText() const { return m_selectedText; }

    /**
     * @brief Highlights a search match on the canvas with point coordinates.
     */
    void setSearchHighlight(int pageIndex, const QRectF &pointRect);

    /**
     * @brief Clears any active search match highlight.
     */
    void clearSearchHighlight();

    /**
     * @brief Assigns parent scroll area for smooth panning and viewport zooming.
     */
    void setScrollArea(QScrollArea *sa) { m_scrollArea = sa; }

    /**
     * @brief Toggles freehand pan/drag mode.
     */
    void setHandToolActive(bool active);
    bool isHandToolActive() const { return m_handToolActive; }

    /**
     * @brief Current view rotation in degrees (0, 90, 180, 270).
     */
    int rotation() const { return m_rotation; }

    /**
     * @brief Resolves page index at a given canvas position.
     * @return 0-based page index, or -1 if not inside any page.
     */
    int pageAtPos(const QPoint &pos) const;

    /**
     * @brief Maps canvas pixel coordinate to PDF page coordinate in typographic points (72 DPI).
     */
    QPointF mapToPagePoint(int pageIndex, const QPoint &canvasPos) const;

    /**
     * @brief Maps PDF page coordinate in points (72 DPI) to canvas pixel coordinate.
     */
    QPoint mapFromPagePoint(int pageIndex, const QPointF &pagePt) const;

    /**
     * @brief Maps a PDF page rectangle in points to a canvas pixel rectangle.
     */
    QRect mapFromPageRect(int pageIndex, const QRectF &pointRect) const;

    /**
     * @brief Configures editor overlay mode ("carta velina").
     */
    void setEditMode(bool editMode);
    bool isEditMode() const { return m_editMode; }

    /**
     * @brief Attaches a transparent editor overlay widget over the canvas.
     */
    void setEditorOverlay(QWidget *overlay);
    QWidget *editorOverlay() const { return m_editorOverlay; }

    /**
     * @brief Enables or disables interactive AcroForm filling directly on the base canvas.
     * @param active True to highlight and interact with AcroForm fields; false for read-only viewing.
     */
    void setFormFillingActive(bool active);

    /**
     * @brief Returns true when interactive AcroForm filling mode is currently active.
     */
    bool isFormFillingActive() const { return m_formFillingActive; }

    /**
     * @brief Commits any currently open inline AcroForm editor back to Poppler.
     */
    void commitActiveFormField();

    /**
     * @brief Enables or disables direct signature-field highlights and click handling in View mode.
     * @param enabled True when the document contains visible signature fields and is not a .p7m envelope.
     */
    void setSignatureFieldsInteractive(bool enabled);

    /**
     * @brief Configures embedded read-only preview mode (used by OfficeViewer) to hide PDF-specific signing/form actions.
     * @param readOnly True to disable signing/form/OCR actions in the context menu.
     */
    void setEmbeddedReadOnlyMode(bool readOnly) { m_embeddedReadOnly = readOnly; }

signals:
    void activePageChanged(int pageIndex);
    void selectionChanged(bool hasSelection);

    /**
     * @brief Emitted whenever an interactive AcroForm field value is modified on this canvas.
     */
    void formFieldModified();
    void zoomWheelRequested(double factor);
    void zoomAtRequested(const QPoint &viewportPos, double factor);
    void savePageAsImageRequested();
    void scanTextRequested();

    /**
     * @brief Emitted when the user requests graphical/digital signing from the View context menu.
     */
    void signDocumentRequested();

    /**
     * @brief Emitted when the user requests digital signature verification or cryptographic signing.
     */
    void cryptoSignatureRequested();

    /**
     * @brief Emitted when the user clicks directly on a visible AcroForm signature field.
     * @param pageIndex 0-based page index containing the signature field.
     * @param normalizedRect Normalized [0..1] signature field rectangle in unrotated page space.
     */
    void signatureFieldClicked(int pageIndex, const QRectF &normalizedRect);
    void requestStudio();

    /**
     * @brief Emitted when the user clicks an internal PDF link targeting a page.
     * @param pageIndex 0-based destination page index.
     * @param topNormalized Optional normalized vertical offset (0.0..1.0) on the target page, or -1.0 if unspecified.
     */
    void internalLinkActivated(int pageIndex, double topNormalized);

    /**
     * @brief Emitted when the user clicks an external web/email hyperlink inside a PDF.
     * @param url Validated safe external URL (http, https, mailto, ftp).
     */
    void externalLinkActivated(const QUrl &url);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
    /**
     * @struct PdfLinkItem
     * @brief Cached representation of a clickable hyperlink or internal destination on a PDF page.
     */
    struct PdfLinkItem {
        enum class Type {
            ExternalUrl,  ///< External URI (http, https, mailto, ftp)
            InternalGoto, ///< Jump to a page (and optional vertical offset) in the current document
            Action        ///< Standard document navigation action (first/prev/next/last page)
        };

        Type type = Type::ExternalUrl;
        QRectF normalizedArea;     ///< Normalized [0..1] hit rect in unrotated page space
        QString url;               ///< Sanitized target URL for ExternalUrl links
        int targetPage = -1;       ///< 0-based target page index for InternalGoto links
        bool hasTopOffset = false; ///< True when destination specifies a vertical top position
        double topNormalized = 0.0;///< Normalized [0..1] vertical offset on the target page
        Poppler::LinkAction::ActionType actionType = Poppler::LinkAction::PageFirst; ///< Action kind for Action links
    };

    void layoutPages();
    void loadTextBoxesForPage(int pageIndex);
    void updateSelection(const QPoint &startPt, const QPoint &endPt);

    /**
     * @brief Lazily extracts and caches clickable Poppler links for a given page.
     * @param pageIndex 0-based page index.
     */
    void ensureLinksLoadedForPage(int pageIndex);

    /**
     * @brief Performs hit-testing against cached PDF links at a canvas pixel coordinate.
     * @param canvasPos Position in canvas coordinates.
     * @param outPageIndex Optional pointer receiving the 0-based page index where the link resides.
     * @return Pointer to the matching cached PdfLinkItem, or nullptr if no link is under @p canvasPos.
     */
    const PdfLinkItem *findLinkAtPos(const QPoint &canvasPos, int *outPageIndex = nullptr);

    /**
     * @brief Activates a clicked PDF link (opens safe external URL or emits internal navigation signal).
     * @param link The link item to execute.
     * @param sourcePageIndex 0-based page index where the link was clicked (used for relative actions).
     */
    void activateLink(const PdfLinkItem &link, int sourcePageIndex);

    /**
     * @brief Updates hover cursor and tooltip according to whether @p canvasPos is over a clickable link.
     * @param canvasPos Position in canvas coordinates.
     */
    void updateLinkHoverState(const QPoint &canvasPos);

    /**
     * @brief Builds a concise human-readable tooltip describing the destination of @p link.
     */
    QString linkTooltipText(const PdfLinkItem &link) const;
    /**
     * @brief Renders a single page into m_pageCache at display-optimal DPI and enforces cache limits.
     * @param pageIndex 0-based page index to render.
     * @param activePage Current viewport center page index used for distance-based LRU eviction.
     * @return The rendered QImage (or null QImage on failure).
     */
    QImage renderPageIntoCache(int pageIndex, int activePage);

    /**
     * @brief Schedules idle pre-rendering of adjacent pages (+1, -1, +2) around @p activePage.
     */
    void scheduleAdjacentPrerender(int activePage);

    /**
     * @brief Synchronizes page cache count and RAM budget limits with user performance settings.
     */
    void refreshCacheLimits();

    Poppler::Document *m_doc = nullptr;
    QScrollArea *m_scrollArea = nullptr;
    double m_zoomFactor = 1.0;
    int m_rotation = 0;
    int m_availWidth = 600;
    int m_availHeight = 600;
    bool m_fitToPage = true;
    bool m_fitToWidth = false;

    bool m_handToolActive = false;
    bool m_spacePressed = false;
    bool m_isPanning = false;
    QPoint m_panStartPos;

    QVector<QSizeF> m_pageBaseSizes;
    QVector<QRect> m_pageRects;
    QVector<double> m_pageScales;
    QMap<int, QImage> m_pageCache;
    QMap<int, double> m_cachedScales;
    int m_maxCachePages = 12;
    qsizetype m_maxCacheBytes = 128LL * 1024 * 1024;
    QTimer *m_renderDebounceTimer = nullptr;
    QTimer *m_prerenderTimer = nullptr;
    int m_lastVisiblePage = 0;

    bool m_isSelecting = false;
    QPoint m_selectStartPos;
    int m_selectedPageIndex = -1;
    std::vector<std::unique_ptr<Poppler::TextBox>> m_activeTextBoxes;
    std::vector<int> m_selectedIndices;
    QString m_selectedText;

    int m_searchHighlightPage = -1;
    QRectF m_searchHighlightPointRect;

    bool m_editMode = false;
    QWidget *m_editorOverlay = nullptr;

    // Lazy per-page cache of clickable PDF links and interaction state
    QMap<int, QVector<PdfLinkItem>> m_pageLinksCache;
    bool m_hoveringLink = false;
    bool m_hasPressedLink = false;
    int m_pressedLinkPage = -1;
    QPoint m_linkPressPos;
    PdfLinkItem m_pressedLink;

    // Shared interactive AcroForm controller for direct form filling in View mode
    PdfAcroFormController *m_acroForm = nullptr;
    bool m_formFillingActive = false;
    bool m_signatureFieldsInteractive = false;
    bool m_embeddedReadOnly = false;
};
