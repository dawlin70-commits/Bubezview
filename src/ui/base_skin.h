#pragma once

#include <QMainWindow>
#include <QStackedWidget>
#include <QLabel>
#include <QStringList>
#include <QFileInfo>
#include <QKeyEvent>
#include "plugin_manager.h"

class ImageViewer;
class TextViewer;
class IPdfViewer;
class IArchiveViewer;
class IMediaViewer;
class SystemMediaViewer;
class OfficeViewer;
class FolderViewer;
class SearchBarWidget;
class FilmstripWidget;
class QPushButton;
class EnginePromptCard;


/**
 * @brief Base controller window providing the core viewing, navigation, and transformation architecture.
 *
 * BaseSkin hosts the main central stacked widget with all viewers (Images, Text, PDF, Archives,
 * Media, Office, Folder), maintains sibling file lists for directory browsing, coordinates smooth
 * transitions, manages keyboard events, and dispatches actions to active sub-viewers.
 */
class BaseSkin : public QMainWindow {
    Q_OBJECT
    Q_PROPERTY(QString currentFilePath READ currentFilePath)

public:
    enum class OpenResult {
        Success,           ///< File was recognized and loaded successfully by an internal viewer.
        DelegatedToPlugin, ///< Handled by a plugin module.
        Failed             ///< File could not be opened or does not exist.
    };

    explicit BaseSkin(QWidget *parent = nullptr);
    ~BaseSkin() override;

    /**
     * @brief Opens and renders the specified file or folder.
     * Detects MIME category, scans sibling files in the parent directory,
     * switches to the corresponding viewer page, and fires onFileLoaded().
     * @param filePath Absolute path of the file or directory.
     * @return OpenResult status.
     */
    virtual OpenResult openFile(const QString &filePath);

    int currentViewerIndex() const { return m_stackedWidget->currentIndex(); }
    QString currentFilePath() const { return m_currentFilePath; }
    QString currentShareFilePath() const;
    FolderViewer *folderViewer() const { return m_folderViewer; }
    OfficeViewer *officeViewer() const { return m_officeViewer; }
    ImageViewer *imageViewer() const { return m_imageViewer; }
    IPdfViewer *pdfViewer() const { return m_pdfViewer; }
    IMediaViewer *mediaViewer() const { return m_mediaViewer; }
    TextViewer *textViewer() const { return m_textViewer; }
    IArchiveViewer *archiveViewer() const { return m_archiveViewer; }
    SearchBarWidget *searchBar() const { return m_searchBar; }
    QStringList siblingFiles() const { return m_siblingFiles; }
    bool isArchivePreview() const { return !m_archiveOriginPath.isEmpty(); }
    QString archiveOriginPath() const { return m_archiveOriginPath; }
    QStringList archiveEntries() const { return m_archiveEntries; }
    int archiveCurrentEntryIndex() const { return m_archiveCurrentEntryIndex; }

    /**
     * @brief Toggles between Preview Mode and Edit Mode.
     * In Preview Mode, spacebar closes window and minimal header is displayed.
     * In Edit Mode, spacebar allows text editing and full editing toolbar is shown.
     * @param editMode True for edit mode, false for preview mode.
     */
    virtual void setEditMode(bool editMode);
    bool isEditMode() const { return m_isEditMode; }

    /**
     * @brief Formats current position in directory (e.g. "[3/25]").
     */
    QString fileIndexText() const;

    /**
     * @brief Formats file metadata summary for the status bar.
     */
    QString fileInfoText() const;

    FileCategory currentCategory() const { return m_currentCategory; }

    /**
     * @brief Refreshes window title, appending modified marker if active document has changes.
     */
    virtual void updateWindowTitle();

    /**
     * @brief Refreshes status bar widgets and metrics.
     */
    virtual void updateStatusBar() {}

public slots:
    // Navigation
    void nextFile();
    void prevFile();
    /**
     * @brief Scrolls active document or image view vertically.
     * @param direction Positive (+1) to scroll down, negative (-1) to scroll up.
     */
    void scrollCurrentView(int direction);
    void toggleFullscreen();

    // Clipboard operations
    void cutToClipboard();
    void copyToClipboard();
    void pasteFromClipboard();
    void copyPathToClipboard();

    // External launches & File operations
    void openFileDialog();
    void openFolderDialog();
    void openWithDefault();
    void openWithOther();
    void saveCurrentFile();
    bool saveCurrentImage(bool silent = false);
    /**
     * @brief Saves an image to disk while preserving EXIF metadata (or synthesizing minimal EXIF
     *        from the oldest filesystem timestamp for JPEG/WebP photos without EXIF) and restoring
     *        the original modification timestamp.
     * @param image Pixel image to write.
     * @param sourcePath Original file path used as metadata and timestamp source.
     * @param targetPath Destination file path to write.
     * @return True if the image was written successfully; false otherwise.
     */
    bool saveImageWithMetadata(const QImage &image, const QString &sourcePath, const QString &targetPath);
    void saveAsCurrentFile();
    void saveCurrentPageAsPdf();
    void saveCurrentPageAsImage();
    void exportCurrentFileAs();
    void deleteCurrentFile();
    void printCurrentFile();
    void showShareDialog();
    void showFileInfo();

    // Tools
    void searchInDocument();
    void showFindReplace();
    void gotoLineInDocument();
    void extractOcrCurrentFile();

    /**
     * @brief Enters Edit Mode transiently if needed and opens the PDF signature dialog.
     */
    void quickSignCurrentPdf();

    /**
     * @brief Completes a View-initiated signing session by saving changes and returning to View Mode.
     */
    void onQuickSignSessionEnded();
    void extractOcrSnippet(const QImage &snippetImage);
    void openSettings();
    void openAppearanceSettings();
    virtual void applyCurrentTheme();

    // Transformations (Images & PDFs)
    void rotateCurrentRight();
    void rotateCurrentLeft();
    void flipCurrentHorizontal();
    void flipCurrentVertical();
    void openResizeImageDialog();
    void togglePdfToc();
    void extractPdfImages(const QString &filePath = QString());
    void openPdfRepairDialog(const QString &filePath = QString());
    void openPdfPageOrganizer(const QString &filePath = QString());

    /**
     * @brief Displays the contextual popup menu at the designated global screen position.
     * Evaluates active viewer state or folder card selection to present relevant file actions.
     * @param globalPos Global screen coordinates.
     */
    void showContextMenuAt(const QPoint &globalPos);

    // Zoom
    void zoomInCurrent();
    void zoomOutCurrent();
    void resetZoomCurrent();
    void fitCurrent();
    void fitWidthCurrent();
    void fitPageCurrent();
    void toggleZoomTool(bool active);
    bool isZoomToolActive() const;

    // View & Slideshow
    void toggleSlideshow();
    void nextImageFile();
    bool isSlideshowActive() const;
    void openCurrentFolderInGallery();
    void toggleFilmstrip();
    void setFilmstripVisible(bool visible);
    bool isFilmstripVisible() const;

    // Folder & Archive actions
    void renameCurrentFolderItem();
    void deleteCurrentFolderItem();
    void createFolderInCurrentFolder();
    void openCreateArchiveDialog();
    void addFilesToCurrentArchive();
    void addFolderToCurrentArchive();
    void removeSelectedFromCurrentArchive();

    /**
     * @brief Configures whether BubezView is running in previewer daemon mode.
     * @param daemon True if running as background DBus daemon listener.
     */
    void setDaemonMode(bool daemon);

    /**
     * @brief Checks if running in previewer daemon mode.
     * @return True if in daemon mode, false otherwise.
     */
    bool isDaemonMode() const;

    /**
     * @brief Stops any pending background RAM standby quit timer when the window wakes up.
     */
    void cancelStandbyTimer();

    // Help & Updates
    void showAboutDialog();
    void showShortcutsDialog();
    void checkForUpdates();

    // Unsupported files inspection actions
    void openCurrentWithExternal();
    void showCurrentHexDump();

    /**
     * @brief Exits isolated archive mode and restores normal folder-level navigation.
     */
    void exitArchiveMode();

protected:
    void closeEvent(QCloseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

    bool promptAndSaveIfModified();
    void repositionSearchBar();
    void handleEscapeAction();

    IPdfViewer *ensurePdfViewerCreated();
    bool promotePdfViewerToStudio();

    /**
     * @brief Restores the lightweight core PdfBaseViewer for View Mode after exiting PDF Studio Edit Mode.
     * @param loadCurrentFile When true, reloads m_currentFilePath while preserving page, zoom, and password.
     * @return True if PdfBaseViewer is active after the call.
     */
    bool ensureBasePdfViewerActive(bool loadCurrentFile = true);

    /**
     * @brief Connects all View-mode signals on a core PdfBaseViewer instance.
     * @param basePdf Non-null PdfBaseViewer pointer (passed as QObject* for builds without Poppler in core).
     */
    void connectBasePdfViewerSignals(QObject *basePdf);
    IArchiveViewer *ensureArchiveViewerCreated();
    IMediaViewer *ensureMediaViewerCreated();
    /**
     * @brief Ensures the lightweight Core SystemMediaViewer is active in slot 4 (used for all Video files).
     * @param loadCurrentFile If true, reloads m_currentFilePath after replacing a plugin viewer.
     * @return Pointer to the active SystemMediaViewer.
     */
    SystemMediaViewer *ensureSystemMediaViewerActive(bool loadCurrentFile = false);

    /**
     * @brief Upgrades the active SystemMediaViewer to the libmpv Audio Studio plugin (bubez_audio.so).
     * @param loadCurrentFile If true, reloads m_currentFilePath into the new viewer immediately.
     * @return True if the Audio Studio viewer is active after the call, false on failure/cancel.
     */
    bool promoteMediaViewerToStudio(bool loadCurrentFile = true);
    OfficeViewer *ensureOfficeViewerCreated();
    FolderViewer *ensureFolderViewerCreated();
    virtual void onViewerInitialized(FileCategory category) { Q_UNUSED(category); }

    /**
     * @brief Hook invoked whenever the Zoom & Pan hand tool state changes.
     * @param active True when Zoom & Pan mode is active, false otherwise.
     */
    virtual void onZoomToolStateChanged(bool active) { Q_UNUSED(active); }

    /**
     * @brief Hook invoked whenever a new file is loaded.
     * Derived skins can override this to update header bars and state.
     */
    virtual void onFileLoaded(const QString &filePath, FileCategory category);

    /**
     * @brief Hook invoked after a deferred directory scan refreshes the sibling file list.
     * Derived skins can override this to refresh index badges and window titles without
     * resetting active viewer zoom or pan state.
     */
    virtual void onSiblingFilesUpdated();

    void scanDirectory(const QString &currentFilePath);
    void startTransitionAnimation(bool forward);
    QString formatFileSize(qint64 bytes) const;

    /**
     * @brief Saves current window geometry and dimensions to persistent settings.
     */
    void saveWindowGeometry();

    /**
     * @brief Restores window geometry and dimensions from persistent settings,
     *        falling back to default compact preview dimensions (780x540).
     */
    void restoreWindowGeometry();

    QWidget *m_centralContainer;
    QStackedWidget *m_stackedWidget;
    SearchBarWidget *m_searchBar;
    FilmstripWidget *m_filmstrip;
    ImageViewer *m_imageViewer;
    TextViewer *m_textViewer;
    IPdfViewer *m_pdfViewer;
    IArchiveViewer *m_archiveViewer;
    IMediaViewer *m_mediaViewer;
    OfficeViewer *m_officeViewer;
    FolderViewer *m_folderViewer;
    EnginePromptCard *m_enginePromptCard;
    QWidget *m_unsupportedViewer;
    class QFrame *m_unsupportedCardFrame = nullptr;
    QLabel *m_lblUnsupportedIcon;
    QLabel *m_lblUnsupportedName;
    QLabel *m_lblUnsupportedDetails;
    QPushButton *m_btnUnsupportedOpenWith;
    QPushButton *m_btnUnsupportedHexDump;

    bool loadUnsupportedFileInfo(const QString &filePath);
    void updateUnsupportedCardTheme();

    bool m_filmstripWanted;

    QString m_currentFilePath;
    QString m_previousFilePathBeforeGallery;
    QString m_archiveOriginPath;
    QStringList m_archiveEntries;
    int m_archiveCurrentEntryIndex = -1;
    bool m_isLoadingArchivePreview = false;
    bool m_archiveIsolatedMode = false;
    QStringList m_siblingFiles;
    int m_currentIndex;
    FileCategory m_currentCategory;
    bool m_scopedNavigationActive = false;
    bool m_returnToFolderStudio = false;
    bool m_resumingStudioFromPreview = false;
    QString m_returnStudioFolder;
    int m_returnStudioTool = 0;

    void openArchiveFile(const QString &extractedFilePath, const QString &internalEntryPath);
    /**
     * @brief Instantly switches back to the already-loaded ArchiveViewer list while staying in isolated archive mode.
     */
    void returnToArchiveList();
    void openFileFromGalleryWithZoom(const QString &filePath, const QStringList &contextFiles = QStringList());
    void returnToFolderWithZoom(const QString &dir, const QString &targetFilePath);
    void returnToFolderStudio();
    void safeReplaceStackedWidget(int index, QWidget *newWidget, bool synchronousDelete = false);
    void onPluginAboutToUnload(const QString &pluginId);

    // Fast-Skip Transition System (GPU-accelerated primary + software QPainter fallback)
    bool useGpuTransitions() const;
    void commitPendingFileSlide();
    void cancelPendingFileSlide();
    class TransitionOverlayWidget *m_transitionOverlay;
    class GalleryZoomTransition *m_galleryTransition;
    class GpuTransitionOverlay *m_gpuTransition = nullptr;
    class QParallelAnimationGroup *m_animGroup;
    qint64 m_lastSwitchTimeMs;

    struct PendingFileSlide {
        bool active = false;
        QPixmap oldPix;
        QColor bgColor;
        int effect = 1; ///< Cast of TransitionEffect
        bool forward = true;
        bool useGpu = false;
    } m_pendingFileSlide;

    class QTimer *m_slideshowTimer;
    class QTimer *m_backgroundTimer = nullptr;
    class QTimer *m_geometrySaveTimer = nullptr;
    class QTimer *m_viewRotationSaveTimer = nullptr;
    int m_pendingViewRotationSteps = 0;
    QString m_pendingViewRotationPath;
    QList<int> m_viewRotationUndoSteps;
    QList<int> m_viewRotationRedoSteps;
    bool m_isDaemonMode = false;
    bool m_isEditMode = false;
    bool m_returnToViewAfterSign = false;

    /**
     * @brief Schedules a debounced lossless View-mode rotation save (EXIF Orientation for JPEG/WebP,
     *        pixel save for lossless formats, in-memory only for read-only RAW/SVG/GIF).
     * @param deltaStepsCW Quarter-turn steps clockwise (+1 for 90° CW, -1 for 90° CCW).
     */
    void scheduleViewRotationSave(int deltaStepsCW);

    /**
     * @brief Immediately commits any pending debounced View-mode rotation to disk.
     */
    void flushPendingViewRotation();
};
