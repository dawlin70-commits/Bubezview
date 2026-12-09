/**
 * @file text_viewer.h
 * @brief High-performance text and source code viewer/editor widget.
 */

#pragma once

#include <QPlainTextEdit>
#include <QString>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QWheelEvent>

class LineNumberArea;
class TextSyntaxHighlighter;

/**
 * @brief High-performance text and source code viewer/editor widget.
 *
 * Provides syntax highlighting, line numbers gutter, circular search,
 * find & replace, text font zoom, whitespace rendering, go to line,
 * smart line editing shortcuts, and disk persistence.
 */
class TextViewer : public QPlainTextEdit {
    Q_OBJECT

public:
    explicit TextViewer(QWidget *parent = nullptr);
    ~TextViewer() override;

    /**
     * @brief Refreshes visual appearance based on the active ThemePreset.
     */
    void updateTheme();

    /**
     * @brief Loads a text or source code file from disk.
     * @param filePath Absolute path of the text file.
     * @return True if read and populated successfully; false on I/O error.
     */
    bool loadFile(const QString &filePath);

    /**
     * @brief Saves current text buffer to disk.
     * @param targetPath Target file path, or empty to save to the current file path.
     * @return True if successfully written; false on error.
     */
    bool saveFile(const QString &targetPath = QString());

    /**
     * @brief Gets total number of lines in the loaded document.
     */
    int lineCount() const;

    /**
     * @brief Gets total character count of the loaded document.
     */
    qint64 charCount() const;

    /**
     * @brief Gets total word count of the loaded document.
     */
    int wordCount() const;

    /**
     * @brief Returns whether edit mode is currently enabled.
     */
    bool isEditable() const { return !isReadOnly(); }

    /**
     * @brief Enables or disables edit mode.
     * @param editable True to allow typing and modifying text, false for read-only.
     */
    void setEditable(bool editable);

    /**
     * @brief Toggles editing mode (uniform viewer mode management).
     */
    void setEditMode(bool editMode) { setEditable(editMode); }
    bool isEditMode() const { return isEditable(); }

    /**
     * @brief Checks if document is editable.
     * @return True if document is currently in edit mode, false if read-only.
     */
    bool ensureEditable();

    /**
     * @brief Checks if the file path or content corresponds to source code / script / config.
     */
    bool isCodeFile() const;

    /**
     * @brief Gets the path of the currently loaded file.
     * @return Absolute path of the loaded file, or empty if none.
     */
    QString currentFilePath() const { return m_currentFilePath; }

    /**
     * @brief Checks whether the currently loaded file was truncated due to the 15 MB preview limit.
     * @return True if only a prefix of the file is loaded in memory.
     */
    bool isTruncated() const { return m_isTruncated; }

    // --- Search & Replace ---

    /**
     * @brief Finds the next occurrence of @p text, wrapping around the start of the document.
     * @param text Search query string.
     * @param matchCase True for case-sensitive matching.
     * @param wrapped Optional output flag set to true when the search wrapped around.
     * @return True if a match was found.
     */
    bool findNext(const QString &text, bool matchCase, bool *wrapped = nullptr);

    /**
     * @brief Finds the previous occurrence of @p text, wrapping around the end of the document.
     * @param text Search query string.
     * @param matchCase True for case-sensitive matching.
     * @param wrapped Optional output flag set to true when the search wrapped around.
     * @return True if a match was found.
     */
    bool findPrev(const QString &text, bool matchCase, bool *wrapped = nullptr);

    /**
     * @brief Replaces the currently selected match (or the next match) with @p replaceText.
     * @param findText Search query string.
     * @param replaceText Replacement string.
     * @param matchCase True for case-sensitive matching.
     * @return True if a replacement was performed.
     */
    bool replaceNext(const QString &findText, const QString &replaceText, bool matchCase);

    /**
     * @brief Replaces all occurrences of @p findText with @p replaceText in a single undo step.
     * @param findText Search query string.
     * @param replaceText Replacement string.
     * @param matchCase True for case-sensitive matching.
     * @return Number of replacements performed.
     */
    int replaceAll(const QString &findText, const QString &replaceText, bool matchCase);

    /**
     * @brief Checks whether a given key event would modify text content.
     * @param event Key press event to inspect.
     * @return True if the key event modifies the buffer.
     */
    bool isModifyingKey(QKeyEvent *event) const;

    // --- Line Numbers Gutter ---

    /**
     * @brief Paints line numbers inside the side gutter widget.
     * @param event Paint event forwarded from LineNumberArea.
     */
    void lineNumberAreaPaintEvent(QPaintEvent *event);

    /**
     * @brief Calculates the required pixel width of the line number gutter.
     * @return Gutter width in pixels (0 when hidden).
     */
    int lineNumberAreaWidth();

    /**
     * @brief Shows or hides the line numbers gutter.
     * @param visible True to show line numbers.
     */
    void setLineNumbersVisible(bool visible);

    /**
     * @brief Checks whether the line numbers gutter is currently visible.
     * @return True if line numbers are visible.
     */
    bool isLineNumbersVisible() const { return m_lineNumbersVisible; }

    // --- Syntax Highlighting ---

    /**
     * @brief Enables or disables syntax highlighting for the current document.
     * @param enabled True to enable highlighting.
     */
    void setSyntaxHighlightingEnabled(bool enabled);

    /**
     * @brief Checks whether syntax highlighting is currently enabled.
     * @return True if highlighting is enabled.
     */
    bool isSyntaxHighlightingEnabled() const;

    // --- Visual Options ---

    /**
     * @brief Enables or disables soft word wrapping.
     * @param enabled True to wrap lines at widget width.
     */
    void setWordWrapEnabled(bool enabled);

    /**
     * @brief Checks whether word wrapping is currently enabled.
     * @return True if word wrap is active.
     */
    bool isWordWrapEnabled() const { return lineWrapMode() == QPlainTextEdit::WidgetWidth; }

    /**
     * @brief Toggles soft word wrapping on or off.
     */
    void toggleWordWrap();

    /**
     * @brief Enables or disables rendering of invisible whitespace (tabs and spaces).
     * @param show True to render whitespace glyphs.
     */
    void setShowWhitespace(bool show);

    /**
     * @brief Checks whether whitespace rendering is currently active.
     * @return True if whitespace characters are visible.
     */
    bool isShowWhitespace() const { return m_showWhitespace; }

    // --- Font Zoom ---

    /**
     * @brief Increases the editor font point size.
     * @param range Number of points to add.
     */
    void zoomInText(int range = 1);

    /**
     * @brief Decreases the editor font point size.
     * @param range Number of points to subtract.
     */
    void zoomOutText(int range = 1);

    /**
     * @brief Resets the editor font point size back to the base size.
     */
    void resetTextZoom();

    /**
     * @brief Sets the editor font size from a percentage relative to the base point size.
     * @param percent Target zoom percentage (e.g. 100 = base size, 150 = 1.5x).
     */
    void setTextZoomPercent(int percent);

    /**
     * @brief Returns the current text zoom factor relative to the base point size.
     * @return Zoom factor (1.0 at base size).
     */
    double textZoomFactor() const;

    // --- Navigation & Smart Editing ---

    /**
     * @brief Moves the cursor to the given 1-based line number and centers it in the viewport.
     * @param lineNum 1-based target line number.
     */
    void gotoLine(int lineNum);

    /**
     * @brief Prompts the user with a dialog to jump to a specific line number.
     */
    void gotoLineDialog();

    /**
     * @brief Duplicates the selected text or the current line below itself.
     */
    void duplicateCurrentLine();

    /**
     * @brief Deletes the entire current line.
     */
    void deleteCurrentLine();

    /**
     * @brief Toggles line comments on the current line or selected block range.
     */
    void toggleComment();

public slots:
    /**
     * @brief Cuts selected text to the clipboard if edit mode is active.
     */
    void cut();

    /**
     * @brief Pastes clipboard text if edit mode is active.
     */
    void paste();

signals:
    /**
     * @brief Emitted when edit mode is toggled between read-only and editable.
     * @param editable True if editable, false if read-only.
     */
    void editModeChanged(bool editable);

    /**
     * @brief Emitted when document modification status changes.
     * @param modified True if the buffer has unsaved edits.
     */
    void modificationChanged(bool modified);

    /**
     * @brief Emitted when visual options (wrap, line numbers, zoom) change.
     */
    void visualOptionsChanged();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private slots:
    void updateLineNumberAreaWidth(int newBlockCount = 0);
    void updateLineNumberArea(const QRect &rect, int dy);
    void highlightCurrentLine();

private:
    QString m_currentFilePath;
    int m_basePointSize = 10;
    bool m_lineNumbersVisible = true;
    bool m_showWhitespace = false;
    bool m_isTruncated = false;
    mutable int m_cachedWordCount = -1;

    LineNumberArea *m_lineNumberArea = nullptr;
    TextSyntaxHighlighter *m_highlighter = nullptr;
};
