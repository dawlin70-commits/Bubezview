/**
 * @file video_tag_dialog.h
 * @brief Modern split-view modal dialog for editing video metadata tags with
 *        an integrated side-by-side Wikipedia lookup card.
 */

#pragma once

#include "ui/dialogs/frameless_dialog.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <memory>

class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QNetworkAccessManager;
class QPushButton;
class VideoToggleSwitch;

/**
 * @class VideoTagDialog
 * @brief Split-view FramelessDialog for editing video metadata (Title, Year,
 *        Genre, Director / Author) alongside a live Wikipedia lookup card.
 *
 * The dialog uses a fixed-height horizontal two-column layout ("Media Card"
 * style) so that Wikipedia search results never push the bottom action bar
 * off-screen. Supports both single-video and multi-video selections with an
 * optional batch-apply toggle.
 */
class VideoTagDialog : public FramelessDialog
{
    Q_OBJECT

public:
    /**
     * @struct VideoEntry
     * @brief Represents a selectable video file and its existing metadata.
     */
    struct VideoEntry {
        QString path;    ///< Absolute file path on disk.
        QString title;   ///< Existing embedded title tag (if any).
        QString artist;  ///< Existing director / subject / author tag (if any).
        QString year;    ///< Existing release year tag (if any).
        QString genre;   ///< Existing category / genre tag (if any).
    };

    /**
     * @struct WikiResult
     * @brief Single search result item displayed in the Wikipedia lookup card.
     */
    struct WikiResult {
        QString title;    ///< Wikipedia page title (e.g. "John Carter (film)").
        QString subtitle; ///< Compact 1-line description or snippet.
        QString lang;     ///< Two-letter Wikipedia language code (e.g. "it").
    };

    /**
     * @brief Constructs the split-view Video Tags dialog.
     * @param entries Non-empty list of target videos to tag.
     * @param parent Optional parent widget.
     */
    explicit VideoTagDialog(const QList<VideoEntry> &entries, QWidget *parent = nullptr);
    ~VideoTagDialog() override = default;

    /** @brief Returns the currently selected video path (or first entry if single). */
    QString selectedVideoPath() const;

    /** @brief Returns true if the user toggled "Apply to all selected videos". */
    bool applyToAll() const;

    /** @brief Returns the edited Title field (trimmed). */
    QString titleValue() const;

    /** @brief Returns the edited Director / Author field (trimmed). */
    QString artistValue() const;

    /** @brief Returns the edited Year field (trimmed). */
    QString yearValue() const;

    /** @brief Returns the edited Genre field (trimmed). */
    QString genreValue() const;

    /**
     * @brief Programmatically populates the fields (useful for tests/previews).
     * @param title Video title.
     * @param year Release year.
     * @param genre Category or genre.
     * @param artist Director, subject, or author.
     */
    void setFieldValues(const QString &title,
                        const QString &year,
                        const QString &genre,
                        const QString &artist);

    /**
     * @brief Programmatically populates the Wikipedia results list without
     *        network access (used for offline visual verification and tests).
     * @param query Search query text to display in the search input.
     * @param results Result cards to render.
     * @param selectedIndex Optional row index to mark as selected (-1 for none).
     */
    void setMockSearchResults(const QString &query,
                              const QList<WikiResult> &results,
                              int selectedIndex = -1);

    /**
     * @brief Cleans a raw video filename into a Wikipedia-friendly search query.
     *
     * Strips bracketed release tags (`[...]`, `(...)`, `{...}`) first, then
     * removes standalone technical/language tokens without truncating the title,
     * falling back to the raw filename if cleaning would leave an empty string.
     *
     * @param raw File base name (without extension).
     * @return Cleaned search query string.
     */
    static QString cleanVideoQuery(const QString &raw);

    /**
     * @brief Extracts clean genre labels from a Wikipedia summary response.
     * @param description Short Wikipedia description field.
     * @param extract Lead paragraph extract from Wikipedia.
     * @param lang Two-letter Wikipedia language code ("it", "en", etc.).
     * @return Comma-separated genres (up to 3), or an empty string if none matched.
     */
    static QString extractWikipediaGenre(const QString &description,
                                         const QString &extract,
                                         const QString &lang);

    /** @brief Reapplies dark/light theme styles to all dialog surfaces and controls. */
    void updateThemeStyles() override;

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;

private slots:
    void onTargetChanged(int index);
    void onRunSearch();
    void onResultClicked(QListWidgetItem *item);

private:
    void buildUi();
    void loadEntryIntoFields(int index);
    void attachHeaderFileWidget();

    QList<VideoEntry> m_entries;

    // Header file selector / pill
    QComboBox *m_comboTarget = nullptr;
    QLabel *m_lblSingleFile = nullptr;
    QFrame *m_headerDivider = nullptr;

    // Left column (Video details)
    QLabel *m_lblDetailsHeading = nullptr;
    QList<QLabel *> m_fieldLabels;
    QLineEdit *m_editTitle = nullptr;
    QLineEdit *m_editYear = nullptr;
    QLineEdit *m_editGenre = nullptr;
    QLineEdit *m_editArtist = nullptr;
    VideoToggleSwitch *m_toggleApplyAll = nullptr;
    QLabel *m_lblApplyAll = nullptr;

    // Right column (Wikipedia search card)
    QFrame *m_wikiCard = nullptr;
    QLabel *m_lblWikiHeading = nullptr;
    QLineEdit *m_editQuery = nullptr;
    QComboBox *m_comboLang = nullptr;
    QPushButton *m_btnSearch = nullptr;
    QListWidget *m_listResults = nullptr;
    QLabel *m_lblSearchStatus = nullptr;

    // Footer bar
    QFrame *m_footerDivider = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnApply = nullptr;

    // Networking and async generation guards
    QNetworkAccessManager *m_netMgr = nullptr;
    std::shared_ptr<uint64_t> m_searchGen;
    std::shared_ptr<uint64_t> m_summaryGen;
    bool m_genreAutoFilled = false;
};
