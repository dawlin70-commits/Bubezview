/**
 * @file pdf_acroform_controller.h
 * @brief Shared interactive AcroForm controller for BubezView PDF canvases (View & Edit).
 *
 * Encapsulates lazy per-page Poppler::FormField caching, hit-testing, inline editing
 * widgets (single-line/multiline text, password, editable/non-editable ComboBox,
 * multi-select ListBox), CheckBox/Radio group logic, Tab/Shift+Tab visual-order
 * navigation, ShortcutOverride protection, and highlight rendering.
 *
 * Intentionally omits Q_OBJECT so it can be safely compiled into both bubezview core
 * and the self-contained bubez_pdf.so module without duplicate staticMetaObject symbols.
 */

#pragma once

#include <QObject>
#include <QRect>
#include <QSize>
#include <QPoint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

class QWidget;
class QPainter;

namespace Poppler {
    class Document;
    class FormField;
}

/**
 * @class PdfAcroFormController
 * @brief Reusable interactive AcroForm filling controller attached to a PDF canvas widget.
 */
class PdfAcroFormController : public QObject
{
public:
    /**
     * @brief Constructs the controller attached to a host PDF canvas widget.
     * @param hostCanvas Canvas widget that owns inline editors and receives focus/repaints.
     */
    explicit PdfAcroFormController(QWidget *hostCanvas);
    ~PdfAcroFormController() override;

    /**
     * @brief Registers a callback invoked whenever a field value is modified in Poppler.
     * @param cb Callback receiving the 0-based page index whose rendered cache must be invalidated.
     */
    void setOnPageModified(std::function<void(int)> cb) { m_onPageModified = std::move(cb); }

    /**
     * @brief Registers a callback invoked when the user clicks an AcroForm signature field.
     * @param cb Callback receiving the 0-based page index and normalized [0..1] signature field rectangle.
     */
    void setOnSignatureFieldClicked(std::function<void(int, const QRectF &)> cb) { m_onSignatureFieldClicked = std::move(cb); }

    /**
     * @brief Checks whether a Poppler document contains an AcroForm with at least one fillable field.
     * @param doc Open Poppler document (non-owning).
     * @return True if interactive AcroForm fields exist in the document.
     */
    static bool documentHasInteractiveForms(Poppler::Document *doc);

    /**
     * @brief Checks whether a Poppler document contains at least one visible AcroForm signature field.
     * @param doc Open Poppler document (non-owning).
     * @return True if one or more FormSignature fields exist in the document.
     */
    static bool documentHasSignatureFields(Poppler::Document *doc);

    /**
     * @brief Finds the normalized [0..1] rectangle of the first visible signature field, preferring @p preferredPage.
     * @param doc Open Poppler document (non-owning).
     * @param preferredPage 0-based page index to inspect first.
     * @param outPageIndex Output 0-based page index where the signature field was found, or -1 if none.
     * @return Normalized rectangle of the signature field, or empty QRectF if none exists.
     */
    static QRectF firstSignatureFieldRect(Poppler::Document *doc, int preferredPage, int &outPageIndex);

    /**
     * @brief Lazily extracts and caches Poppler::FormField objects for a given page.
     * @param doc Open Poppler document (non-owning).
     * @param pageIndex 0-based page index.
     */
    void ensurePageLoaded(Poppler::Document *doc, int pageIndex);

    /**
     * @brief Closes any open inline editor and clears all cached per-page form fields.
     * @param commit When true, commits the active editor value before clearing.
     */
    void clear(bool commit = false);

    /**
     * @brief Returns true if an inline AcroForm editor widget is currently open.
     */
    bool hasOpenEditor() const { return m_inlineEditor != nullptr; }

    /**
     * @brief Returns the geometry of the currently open inline editor in host canvas coordinates.
     */
    QRect editorGeometry() const;

    /**
     * @brief Closes the active inline editor, optionally committing changes to Poppler.
     * @param commit When true, writes changed values back to Poppler and triggers onPageModified.
     */
    void closeEditor(bool commit);

    /**
     * @brief Draws AcroForm field highlight overlays for a rendered page.
     * @param painter Active QPainter translated to the page top-left origin.
     * @param pageIndex 0-based page index.
     * @param pagePixelSize Rendered page size in logical pixels.
     * @param rotationDegrees Clockwise page rotation in degrees (0, 90, 180, 270).
     */
    void paintHighlights(QPainter &painter,
                         int pageIndex,
                         const QSize &pagePixelSize,
                         int rotationDegrees) const;

    /**
     * @brief Finds the index of the topmost interactive/read-only AcroForm field at @p localPos.
     * @param pageIndex 0-based page index.
     * @param localPos Click position relative to the page top-left corner.
     * @param pagePixelSize Rendered page size in logical pixels.
     * @param rotationDegrees Clockwise page rotation in degrees.
     * @return Index into the page's cached form field vector, or -1 if no field is hit.
     */
    int findFieldAt(int pageIndex,
                    const QPoint &localPos,
                    const QSize &pagePixelSize,
                    int rotationDegrees) const;

    /**
     * @brief Handles a left mouse press on a page when AcroForm interaction is active.
     * @param pageIndex 0-based page index.
     * @param localPos Click position relative to the page top-left corner.
     * @param pageRect Bounding rectangle of the page in host canvas coordinates.
     * @param rotationDegrees Clockwise page rotation in degrees.
     * @param scaleY Vertical pixels-per-PDF-point scale factor.
     * @return True if an AcroForm field consumed the click.
     */
    bool handleMousePress(int pageIndex,
                          const QPoint &localPos,
                          const QRect &pageRect,
                          int rotationDegrees,
                          double scaleY);

    /**
     * @brief Handles a left double-click on a page so text-editing never triggers over AcroForm fields.
     * @param pageIndex 0-based page index.
     * @param localPos Double-click position relative to the page top-left corner.
     * @param pageRect Bounding rectangle of the page in host canvas coordinates.
     * @param rotationDegrees Clockwise page rotation in degrees.
     * @param scaleY Vertical pixels-per-PDF-point scale factor.
     * @return True if an AcroForm field consumed the double-click.
     */
    bool handleDoubleClick(int pageIndex,
                           const QPoint &localPos,
                           const QRect &pageRect,
                           int rotationDegrees,
                           double scaleY);

    /**
     * @brief Computes the appropriate hover cursor when the pointer is over an AcroForm field.
     * @param pageIndex 0-based page index.
     * @param localPos Pointer position relative to the page top-left corner.
     * @param pagePixelSize Rendered page size in logical pixels.
     * @param rotationDegrees Clockwise page rotation in degrees.
     * @param outCursor Output cursor shape when returning true.
     * @return True if the pointer is over an AcroForm field.
     */
    bool cursorForPos(int pageIndex,
                      const QPoint &localPos,
                      const QSize &pagePixelSize,
                      int rotationDegrees,
                      Qt::CursorShape &outCursor) const;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void openEditor(int pageIndex,
                    int fieldIndex,
                    const QRect &pageRect,
                    int rotationDegrees,
                    double scaleY);
    void focusAdjacentField(int pageIndex,
                            int currentIndex,
                            bool backwards,
                            const QRect &pageRect,
                            int rotationDegrees,
                            double scaleY);

    QWidget *m_host = nullptr;
    QWidget *m_inlineEditor = nullptr;
    int m_activePageIndex = -1;
    int m_activeFieldIndex = -1;
    QRect m_activePageRect;
    int m_activeRotation = 0;
    double m_activeScaleY = 1.0;

    std::map<int, std::vector<std::unique_ptr<Poppler::FormField>>> m_fieldsByPage;
    std::function<void(int)> m_onPageModified;
    std::function<void(int, const QRectF &)> m_onSignatureFieldClicked;
};
