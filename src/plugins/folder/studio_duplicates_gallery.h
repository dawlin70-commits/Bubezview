/**
 * @file studio_duplicates_gallery.h
 * @brief Shared visual Duplicates Gallery widget, responsive card flow layout, and StudioFileCard.
 *
 * Used identically by both FolderStudioWidget (Duplicates tab) and FolderOrganizeWizard (Step 3)
 * so both surfaces share the exact same visual cards, safety invariants, context menu, and
 * thumbnail rendering pipeline with zero duplicated code.
 */

#pragma once

#include "folder_studio_engine.h"

#include <QWidget>
#include <QFrame>
#include <QLayout>
#include <QScrollArea>
#include <QLabel>
#include <QCheckBox>
#include <QPushButton>
#include <QHash>
#include <QSet>
#include <QMultiHash>
#include <QPixmap>
#include <QPointer>
#include <QVector>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

/**
 * @brief Renders a crisp visual thumbnail off the GUI thread for Folder Studio cards.
 *
 * Supports raster images (with EXIF auto-orientation), PDF first-page previews via Poppler,
 * micro-text paper previews for text/code files, and clean styled type badges for other formats.
 *
 * @param filePath Absolute path to the file or directory.
 * @param targetSize Desired bounding thumbnail dimensions.
 * @return Rendered QImage, or null QImage if the path does not exist.
 */
QImage renderStudioThumbnail(const QString &filePath, const QSize &targetSize);

/**
 * @class StudioFlowLayout
 * @brief Responsive wrapping card grid layout mirroring FolderViewer gallery aesthetics.
 */
class StudioFlowLayout : public QLayout {
public:
    /**
     * @brief Constructs a responsive flow layout.
     * @param parent Optional parent widget.
     * @param margin Uniform outer margin in pixels.
     * @param hSpacing Horizontal spacing between cards in pixels.
     * @param vSpacing Vertical spacing between rows in pixels.
     */
    explicit StudioFlowLayout(QWidget *parent = nullptr, int margin = 0, int hSpacing = 12, int vSpacing = 12);
    ~StudioFlowLayout() override;

    void addItem(QLayoutItem *item) override;
    int count() const override;
    QLayoutItem *itemAt(int index) const override;
    QLayoutItem *takeAt(int index) override;
    Qt::Orientations expandingDirections() const override;
    bool hasHeightForWidth() const override;
    int heightForWidth(int width) const override;
    void setGeometry(const QRect &rect) override;
    QSize sizeHint() const override;
    QSize minimumSize() const override;

private:
    int doLayout(const QRect &rect, bool testOnly) const;

    QList<QLayoutItem *> m_items;
    int m_hSpace = 12;
    int m_vSpace = 12;
};

/**
 * @class StudioFileCard
 * @brief Elevated thumbnail card with check state, status pill badge, metadata lines, and context menu.
 */
class StudioFileCard : public QFrame {
public:
    /**
     * @brief Constructs a visual file card.
     * @param filePath Absolute path to the represented file or directory.
     * @param displayTitle Primary title displayed below the thumbnail.
     * @param badgeText Short pill label shown in the top-right corner (e.g. "★ Keep", "Duplicate").
     * @param badgeTone Style tone property ("keep", "danger", "warn").
     * @param metaLine Primary metadata line (size, quality, etc.).
     * @param subLine Optional secondary line (e.g. relative subfolder path).
     * @param initiallyChecked Initial checked state of the top-left checkbox.
     * @param tooltipText Full tooltip displayed on hover.
     * @param onDoubleClick Callback invoked when double-clicking the card outside its checkbox.
     * @param parent Optional parent widget.
     */
    StudioFileCard(const QString &filePath,
                   const QString &displayTitle,
                   const QString &badgeText,
                   const QString &badgeTone,
                   const QString &metaLine,
                   const QString &subLine,
                   bool initiallyChecked,
                   const QString &tooltipText,
                   std::function<void()> onDoubleClick,
                   QWidget *parent = nullptr);

    /** @brief Returns the absolute file path represented by this card. */
    QString filePath() const { return m_filePath; }

    /** @brief Returns true if the card's checkbox is currently checked. */
    bool isChecked() const { return m_checkBox && m_checkBox->isChecked(); }

    /** @brief Returns the card's checkbox widget. */
    QCheckBox *checkBox() const { return m_checkBox; }

    /** @brief Updates the checkbox state without emitting signals and refreshes card styling. */
    void setCheckedSilent(bool checked);

    /** @brief Sets the pre-scaled thumbnail pixmap on the card preview box. */
    void setThumbnailPixmap(const QPixmap &pix);

    /** @brief Clears the thumbnail pixmap and restores the file extension text placeholder. */
    void clearThumbnailPixmap();

    /** @brief Registers a custom right-click context menu handler. */
    void setOnContextMenu(std::function<void(const QPoint &)> cb);

protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    QString m_filePath;
    QCheckBox *m_checkBox = nullptr;
    QLabel *m_thumbLabel = nullptr;
    std::function<void()> m_onDoubleClick;
    std::function<void(const QPoint &)> m_onContextMenu;
};

/**
 * @class StudioDuplicatesGallery
 * @brief Reusable grouped visual card gallery for comparing and safely trashing duplicate files.
 */
class StudioDuplicatesGallery : public QWidget {
    Q_OBJECT

public:
    /**
     * @brief Constructs the shared duplicates gallery widget.
     * @param parent Optional parent widget.
     */
    explicit StudioDuplicatesGallery(QWidget *parent = nullptr);
    ~StudioDuplicatesGallery() override;

    /** @brief Sets the base folder used to compute relative display paths on cards. */
    void setBaseFolder(const QString &folderPath);

    /**
     * @brief Populates the gallery with the given duplicate groups.
     * @param groups Duplicate/equivalent groups to render.
     * @param emptyText Optional message shown when @p groups is empty.
     */
    void setGroups(const QList<DuplicateGroup> &groups,
                   const QString &emptyText = QString(),
                   bool autoCheckFuzzy = false);

    /** @brief Clears all rendered group cards and displays @p emptyText. */
    void clear(const QString &emptyText = QString());

    /** @brief Updates the centered empty-state message without clearing groups. */
    void setEmptyText(const QString &text);

    /** @brief Toggles thumbnail visibility for all cards (useful for very large folders). */
    void setThumbnailsHidden(bool hidden);

    /** @brief Cancels any in-flight background thumbnail rendering tasks. */
    void cancelThumbnailLoads();

    /** @brief Returns all checked file paths that are safe to trash (keeping at least 1 per group). */
    QStringList safeCheckedPathsToTrash() const;

    /** @brief Returns the number of currently checked duplicate cards. */
    int checkedCount() const;

    /** @brief Returns the number of duplicate groups currently loaded. */
    int groupCount() const { return m_groups.size(); }

    /** @brief Returns the currently loaded duplicate groups. */
    const QList<DuplicateGroup> &groups() const { return m_groups; }

    /**
     * @brief Removes a file deleted externally from the current groups and refreshes if affected.
     * @param canonicalPath Canonical or absolute path of the removed file.
     * @return True if any group was modified.
     */
    bool removeFilePath(const QString &canonicalPath);

    /** @brief Clears the internal thumbnail pixmap cache. */
    void clearThumbCache() { m_thumbCache.clear(); }

    /**
     * @brief Checks all recommended duplicate copies across loaded groups (preserving each group's ★ Keep item).
     * @param includeSimilar When false, checks only Exact and certified SamePhoto copies; when true, checks all groups
     *                       including Similar Shots, Documents, Media, and Archive equivalents.
     */
    void selectRecommended(bool includeSimilar);

    /** @brief Unchecks every duplicate item across all loaded groups. */
    void deselectAll();

signals:
    /** @brief Emitted whenever the number of checked cards changes. */
    void checkedCountChanged(int checkedCount);

    /** @brief Emitted whenever the number of loaded groups changes (e.g. after ignoring a group). */
    void groupCountChanged(int groupCount);

    /** @brief Emitted to display a transient informational message in the parent's status bar. */
    void statusMessageRequested(const QString &message);

    /** @brief Emitted when the user double-clicks a card or chooses "Preview File" in its context menu. */
    void previewFileRequested(const QString &filePath, const QStringList &groupFilePaths);

private:
    void appendNextBatch();
    void requestThumbnailsForPaths(const QStringList &paths);
    void applyThumbnailToCards(const QString &filePath, const QPixmap &pixmap);
    QString relativeDisplayPath(const QString &fullPath) const;

    QString m_baseFolder;
    bool m_hideThumbnails = false;
    std::shared_ptr<std::atomic<bool>> m_aliveFlag;
    std::shared_ptr<std::atomic<uint64_t>> m_thumbGeneration;

    QScrollArea *m_scrollArea = nullptr;
    QWidget *m_container = nullptr;
    QLabel *m_lblEmpty = nullptr;
    QPushButton *m_btnLoadMore = nullptr;

    QList<DuplicateGroup> m_groups;
    QSet<QString> m_checkedPaths;
    QVector<QPointer<StudioFileCard>> m_cards;
    QMultiHash<QString, QPointer<StudioFileCard>> m_activeCards;
    QHash<QString, QPixmap> m_thumbCache;
    int m_renderedGroups = 0;
};
