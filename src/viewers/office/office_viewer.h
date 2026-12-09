#pragma once

#include <QWidget>
#include <QTextBrowser>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QString>
#include <QByteArray>
#include <QThread>
#include <QProcess>
#include <QPointer>
#include <atomic>

class IPdfViewer;

/**
 * @brief Background worker thread that converts Office documents to PDF via headless LibreOffice.
 *
 * Uses a dedicated per-process LibreOffice user profile (`-env:UserInstallation`) so conversions
 * never conflict with an already-running desktop LibreOffice instance, and enforces a strict
 * timeout plus responsive atomic cancellation.
 */
class OfficeConvertWorker : public QThread
{
    Q_OBJECT
public:
    /**
     * @brief Constructs a conversion worker for the given Office document.
     * @param sourcePath Absolute path to the source document.
     * @param outDir Dedicated output directory for the converted PDF.
     * @param profileDir Dedicated LibreOffice user profile directory for this session.
     * @param parent Optional QObject parent.
     */
    explicit OfficeConvertWorker(const QString &sourcePath,
                                 const QString &outDir,
                                 const QString &profileDir,
                                 QObject *parent = nullptr);

    /**
     * @brief Requests immediate cancellation of an ongoing LibreOffice conversion.
     */
    void cancel();

signals:
    /**
     * @brief Emitted when LibreOffice finishes converting @p sourcePath into @p pdfPath.
     */
    void conversionFinished(const QString &sourcePath, const QString &pdfPath);

    /**
     * @brief Emitted when conversion fails, times out, or LibreOffice cannot be launched.
     */
    void conversionFailed(const QString &sourcePath, const QString &errorMsg);

protected:
    void run() override;

private:
    QString m_sourcePath;
    QString m_outDir;
    QString m_profileDir;
    std::atomic<bool> m_cancelled{false};
};

/**
 * @brief Hybrid office document viewer (Word, Excel, OpenDocument, RTF, EPUB).
 *
 * Implements a dual-engine architecture:
 * 1. Instant fallback engine: internal lightweight C++ parsers that extract XML
 *    structure and text into formatted rich HTML instantly (<50ms).
 * 2. Background LibreOffice engine: asynchronous headless conversion worker that
 *    seamlessly upgrades the view to high-fidelity PDF rendering when available.
 */
class OfficeViewer : public QWidget
{
    Q_OBJECT

public:
    explicit OfficeViewer(QWidget *parent = nullptr);
    ~OfficeViewer() override;

    /**
     * @brief Opens and renders an office document.
     * Loads the internal fast C++ parser immediately, and launches asynchronous LibreOffice conversion if enabled.
     * @param filePath Absolute path to the office file.
     * @return True if document parsing started successfully.
     */
    bool loadFile(const QString &filePath);

    /**
     * @brief Parses and displays the file solely using internal C++ parser without external tools.
     * @param filePath Target document path.
     * @return True if parsed successfully.
     */
    bool loadFileInternal(const QString &filePath);

    /**
     * @brief Cleans up workers, temp files, and viewer state.
     */
    void clear();

    /**
     * @brief Refreshes visual theme styling of toolbar, text browser, and internal PDF viewer.
     */
    void updateTheme();

    /**
     * @brief Returns the word count extracted by the internal parser (0 in PDF mode).
     */
    int wordCount() const { return m_wordCount; }

    /**
     * @brief Returns true if the document is currently displayed via the high-fidelity PDF view.
     */
    bool isPdfMode() const { return m_isPdfMode; }

    /**
     * @brief Returns the path to the temporary converted PDF file, if available.
     */
    QString convertedPdfPath() const { return m_convertedPdfPath; }

    /**
     * @brief Returns the embedded Poppler PDF viewer instance (may be nullptr if unavailable).
     */
    IPdfViewer *pdfViewer() const { return m_pdfViewer; }

    /**
     * @brief Returns the internal HTML fallback browser widget.
     */
    QTextBrowser *textBrowser() const { return m_textBrowser; }

    /**
     * @brief Toggles edit mode on the embedded PDF viewer when active.
     * @param editMode True to enable edit mode, false for preview mode.
     */
    void setEditMode(bool editMode);

    /**
     * @brief Asynchronously pre-converts adjacent Office documents (+1, -1) into the
     *        per-session temporary PDF cache so arrow-key navigation opens them instantaneously.
     *
     * Respects user preferences (LibreOffice enabled and prefetch distance > 0), runs at most
     * one background conversion at a time using an isolated prefetch profile, and defers work
     * while a foreground Office conversion is active.
     *
     * @param siblingFiles Ordered list of files in the current directory.
     * @param currentIndex Index of the currently viewed file.
     */
    static void prefetchAdjacentOfficeFiles(const QStringList &siblingFiles, int currentIndex);

private slots:
    void onConversionFinished(const QString &sourcePath, const QString &pdfPath);
    void onConversionFailed(const QString &sourcePath, const QString &errorMsg);
    void onOpenInLibreOffice();
    void onSaveAsPdf();
    void onExtractImages();

private:
    void setupUi();
    IPdfViewer *ensurePdfViewer();
    bool parseInternal(const QString &filePath);
    bool parseDocx(const QString &filePath);
    bool parseOdt(const QString &filePath);
    bool parseOds(const QString &filePath);
    bool parseXlsx(const QString &filePath);
    bool parseOldDoc(const QString &filePath);
    bool parseOldXls(const QString &filePath);
    bool parseRtf(const QString &filePath);
    bool parseEpub(const QString &filePath);

    QByteArray extractZipEntry(const QString &zipPath, const QString &entryName);
    QMap<QString, QByteArray> extractZipEntries(const QString &zipPath, const QStringList &entryNames);
    QString parseWordXmlToHtml(const QByteArray &xmlData);
    QString parseOdtXmlToHtml(const QByteArray &xmlData);
    QString parseOdsXmlToHtml(const QByteArray &xmlData);
    QString parseSpreadsheetXmlToHtml(const QByteArray &sheetData, const QByteArray &sharedStringsData);

    // Toolbar & Navigation
    QWidget *m_toolbarWidget;
    QPushButton *m_btnEditLo;
    QPushButton *m_btnSavePdf;
    QPushButton *m_btnExtractImg;
    QLabel *m_lblDocInfo;

    // View stack: 0 = Loading, 1 = PDF (Poppler), 2 = Text / HTML Fallback
    QStackedWidget *m_stack;
    QWidget *m_loadingWidget;
    QLabel *m_lblLoading;
    IPdfViewer *m_pdfViewer;
    QTextBrowser *m_textBrowser;

    QPointer<OfficeConvertWorker> m_worker;
    QString m_currentFilePath;
    QString m_convertedPdfPath;
    int m_wordCount;
    bool m_isPdfMode;
};
