/**
 * @file pdf_base_viewer.h
 * @brief Lightweight, high-performance native PDF document viewer for BubezView Core.
 *
 * Provides sub-second page rendering, continuous smooth scrolling, crisp anti-aliased
 * font rasterization, interactive zoom (fit-to-width, fit-to-page, manual factors),
 * orientation rotation, table of contents (TOC/outlines), text selection, search,
 * metadata info inspection, and native printing without heavy external editing tools.
 */

#pragma once

#include <QWidget>
#include <QScrollArea>
#include <QSplitter>
#include <QTreeView>
#include <QStandardItemModel>
#include <QImage>
#include <QMap>
#include <memory>

namespace Poppler {
    class Document;
    class Page;
    class OutlineItem;
}

#include "core/interfaces/i_pdf_viewer.h"

class QLabel;
class QFrame;
class QPushButton;
class QToolButton;
class QSpinBox;
class QListWidget;
class QListWidgetItem;
class QGraphicsOpacityEffect;
class QPropertyAnimation;
class QTimer;
class PdfBaseCanvas;

/**
 * @class PdfBaseViewer
 * @brief Base PDF reading engine integrated directly into BubezView Core.
 */
class PdfBaseViewer : public QWidget, public IPdfViewer
{
    Q_OBJECT

public:
    explicit PdfBaseViewer(QWidget *parent = nullptr);
    ~PdfBaseViewer() override;

    QWidget *widget() override { return this; }

    /**
     * @brief Loads and parses a PDF document from disk.
     * @param filePath Absolute path of the target PDF file.
     * @return True if opened and unlocked successfully; false on error.
     */
    bool loadFile(const QString &filePath) override;
    bool wasLastLoadCancelledByUser() const override { return m_lastLoadCancelledByUser; }
    QString activePassword() const override { return m_activePassword; }
    void setNextLoadPassword(const QString &password) override { m_nextLoadPassword = password; }

    /**
     * @brief Closes active document and releases page memory caches.
     */
    void clear() override;

    int currentPage() const override { return m_currentPage; }
    int pageCount() const override { return m_pageCount; }
    QSize pageSize() const;

    // --- Navigation ---
    void nextPage() override;
    void prevPage() override;
    void goToPage(int page) override;
    /**
     * @brief Scrolls the viewport to @p page and optionally to a normalized vertical offset within it.
     * @param page 0-based page index.
     * @param topNormalized Optional normalized vertical position (0.0..1.0) on the target page, or < 0 for page top.
     */
    void scrollToPage(int page, double topNormalized = -1.0);

    // --- Zoom ---
    void zoomIn() override;
    void zoomOut() override;
    void resetZoom() override;
    void fitToWidth() override;
    void fitToPage() override;
    void setZoomFactor(double factor) override;
    void zoomAt(const QPoint &viewportPos, double factor);
    double zoomFactor() const override { return m_zoomFactor; }
    void rotateClockwise() override;
    void rotateCounterClockwise() override;
    int rotationDegrees() const { return m_rotationDegrees; }

    // --- Outlines & Bookmarks ---
    void toggleTocSidebar() override;
    bool isTocVisible() const override;
    bool hasOutline() const override { return m_hasOutline; }

    // --- Text Search ---
    bool findNext(const QString &text, bool matchCase = false, bool *wrapped = nullptr) override;
    bool findPrev(const QString &text, bool matchCase = false, bool *wrapped = nullptr) override;
    void clearSearch();

    // --- Text Selection & Extraction ---
    bool hasTextSelection() const override;
    QString selectedText() const override;
    void copySelectedText() override;
    void cutSelectedText() override {}
    void paste() override {}
    QString extractAllText() const override;

    // --- OCR Rendering Bridge ---
    QImage renderPageForOcr(int pageIndex, int dpi = 300) const override;
    QImage renderCurrentPageForOcr(int dpi = 300) const override;

    // --- Appearance & Styling ---
    void updateTheme() override;

    // --- Core Read-Only Actions ---
    void showDocumentInfo() override;
    QList<QPair<QString, QString>> documentInfoFields() const override;
    void setOnShowDocumentInfoRequested(std::function<void()> cb) override { m_showInfoCallback = std::move(cb); }
    void printDocument();

    // --- IPdfViewer Studio Stubs / Delegations ---
    void toggleZoomTool(bool active) override;
    bool isZoomToolActive() const override;
    bool hasAreaSelection() const override { return false; }
    void openTypewriterDialog() override {}
    void startRedaction(const QColor & = Qt::black, bool = false) override {}
    void openWatermarkDialog() override {}
    void openInsertImageDialog() override {}
    void openSignatureDialog() override {}
    bool insertBlankPage(int = -1) override { return false; }
    bool deleteCurrentPage() override { return false; }
    void startSelectArea() override {}
    void setModified(bool) override {}
    void startShape(int, int, const QColor &, const QColor &) override {}
    void startHighlighter(const QColor & = QColor(255, 235, 59), double = 0.40, bool = false) override {}
    void startSnapshot() override {}
    void openCryptoSignatureDialog(int = 0) override {}
    void openPageOrganizer(const QString & = QString(), QWidget * = nullptr) override {}
    void openPdfMergeDialog(QWidget * = nullptr) override {}
    void openPdfRepairDialog(const QString & = QString(), QWidget * = nullptr) override {}
    void openPdfImageExtractDialog(const QString & = QString(), QWidget * = nullptr) override {}
    bool isPageGridOrganizerActive() const override { return false; }
    void hidePageGridOrganizer(int = -1) override {}
    void showPageGridOrganizer() override {}
    void setEditMode(bool editMode) override;
    bool isEditMode() const override { return m_isEditMode; }

    PdfBaseCanvas *canvas() const { return m_canvas; }
    Poppler::Document *document() const { return m_doc.get(); }
    QString currentFilePath() const { return m_filePath; }

    void setEditorOverlay(QWidget *overlay);
    QWidget *editorOverlay() const { return m_editorOverlay; }
    bool save() override;
    bool saveAs(const QString &targetFilePath) override;
    bool isModified() const override { return m_formModified; }
    void flushPendingEdits() override;

    /**
     * @brief Marks this viewer as an embedded read-only preview (e.g. inside OfficeViewer).
     * @param readOnly True to suppress AcroForm/signature banners and PDF signing context actions.
     */
    void setEmbeddedReadOnlyMode(bool readOnly);
    bool saveCurrentPageAsPdf(const QString &, QString * = nullptr) override;
    bool saveCurrentPageAsImage(const QString &outputPath, const QString &format = QStringLiteral("PNG"), int dpi = 300, QString *errorMsg = nullptr);
    void undo() override {}
    void redo() override {}
    bool canUndo() const override { return false; }
    bool canRedo() const override { return false; }
    QList<PdfHistoryStep> historySteps() const override { return {}; }
    void restoreHistoryStep(int) override {}

signals:
    void pageChanged(int currentPage, int totalPages);
    void outlineAvailabilityChanged(bool available);
    void selectionChanged(bool hasSelection);
    void requestStudio();

    /**
     * @brief Emitted when the user initiates signing from the View banner or context menu.
     */
    void signDocumentRequested();

    /**
     * @brief Emitted when the user initiates signature verification or cryptographic signing from View.
     */
    void cryptoSignatureRequested();

    /**
     * @brief Emitted when the user clicks an AcroForm signature field or triggers banner signing targeting a signature box.
     * @param pageIndex 0-based page index containing the signature field.
     * @param normalizedRect Normalized [0..1] signature field rectangle in unrotated page space.
     */
    void signatureFieldClicked(int pageIndex, const QRectF &normalizedRect);
    void savePageAsImageRequested();
    void scanTextRequested();
    void scanSnippetRequested(const QImage &snippet);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onTocItemActivated(const QModelIndex &index);
    void onCanvasPageScrolled(int pageIndex);
    void onCanvasSelectionChanged(bool hasSelection);
    void toggleThumbnailStrip();
    void onThumbnailClicked(QListWidgetItem *item);

private:
    void populateOutline();
    void buildOutlineBranch(QStandardItem *parentItem, const QVector<Poppler::OutlineItem> &items);
    void updateNavControls();
    void updateCanvasLayout();
    void repositionHud();
    void showHud(bool autoHide = true);
    void hideHud();

    /**
     * @brief Populates lightweight placeholder entries in the thumbnail strip for all pages.
     */
    void rebuildThumbnailList();

    /**
     * @brief Lazily renders thumbnails only for items currently visible in the horizontal strip viewport.
     */
    void renderVisibleThumbnails();

    /**
     * @brief Synchronizes the active highlight in the thumbnail strip with @p pageIndex.
     */
    void syncThumbnailSelection(int pageIndex);

    /**
     * @brief Closes the floating thumbnail strip overlay if currently open.
     */
    void hideThumbnailStrip();

    /**
     * @brief Updates the Okular-style AcroForm banner text and action buttons to match current state.
     */
    void updateFormBannerState(const QString &statusOverride = QString());

    /**
     * @brief Activates or deactivates direct AcroForm filling mode in View.
     */
    void setFormFillingMode(bool active);

    /**
     * @brief Saves form changes directly (or prompts Save As if the file is read-only).
     */
    void onSaveFormClicked();

    /**
     * @brief Prompts the user for a target PDF path and saves the filled form there.
     * @return True if a destination path was selected and the file was saved successfully.
     */
    bool onSaveFormAsClicked();

    /**
     * @brief Exits form-filling mode, prompting to save or discard if fields were modified.
     */
    void onCloseFormClicked();

    QString m_filePath;
    QString m_extractedP7mTempPath;
    std::unique_ptr<Poppler::Document> m_doc;
    int m_currentPage = 0;
    int m_pageCount = 0;
    double m_zoomFactor = 1.0;
    int m_rotationDegrees = 0;
    bool m_fitToWidthMode = true;
    bool m_fitToPageMode = false;
    bool m_hasOutline = false;

    // Search state
    int m_searchHighlightPage = -1;
    int m_searchMatchIndex = -1;
    QString m_lastSearchText;
    bool m_lastSearchCase = false;

    // UI Structure
    QSplitter *m_splitter = nullptr;
    QWidget *m_tocContainer = nullptr;
    QLabel *m_lblTocTitle = nullptr;
    QPushButton *m_btnCloseToc = nullptr;
    QTreeView *m_tocView = nullptr;
    QStandardItemModel *m_tocModel = nullptr;

    QScrollArea *m_scrollArea = nullptr;
    PdfBaseCanvas *m_canvas = nullptr;

    // Floating HUD Navigation Capsule
    QWidget *m_hudPill = nullptr;
    QToolButton *m_btnThumbnails = nullptr;
    QToolButton *m_btnPrev = nullptr;
    QLabel *m_lblPageText = nullptr;
    QSpinBox *m_spinPage = nullptr;
    QLabel *m_lblPageCount = nullptr;
    QToolButton *m_btnNext = nullptr;

    // Floating Horizontal Page Thumbnail Strip (anchored above m_hudPill)
    QWidget *m_thumbStripPanel = nullptr;
    QListWidget *m_thumbList = nullptr;
    bool m_thumbnailsPopulated = false;

    QGraphicsOpacityEffect *m_hudOpacity = nullptr;
    QPropertyAnimation *m_hudAnim = nullptr;
    QTimer *m_hudTimer = nullptr;

    bool m_isEditMode = false;
    bool m_lastLoadCancelledByUser = false;
    QString m_activePassword;
    QString m_nextLoadPassword;
    QWidget *m_editorOverlay = nullptr;
    std::function<void()> m_showInfoCallback;

    // Okular-style interactive AcroForm banner and state
    QFrame *m_formBanner = nullptr;
    QLabel *m_lblFormBanner = nullptr;
    QPushButton *m_btnFillForm = nullptr;
    QPushButton *m_btnSignForm = nullptr;
    QPushButton *m_btnVerifySigs = nullptr;
    QPushButton *m_btnSaveForm = nullptr;
    QPushButton *m_btnSaveFormAs = nullptr;
    QPushButton *m_btnCloseForm = nullptr;
    QToolButton *m_btnDismissFormBanner = nullptr;
    bool m_hasInteractiveForms = false;
    bool m_hasSignatureFields = false;
    bool m_formFillingActive = false;
    bool m_formModified = false;
    bool m_embeddedReadOnly = false;
};
