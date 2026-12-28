/**
 * @file video_tag_dialog.h
 * @brief Modern single-column modal dialog for Movie / Series metadata tagging,
 *        combining a top Spotlight-style Wikipedia search bar (with a floating
 *        auto-closing results popup) and a spacious full-width Media Card.
 */

#pragma once

#include "ui/dialogs/frameless_dialog.h"

#include <QList>
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <memory>

class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QNetworkAccessManager;
class QPlainTextEdit;
class QPushButton;
class PosterPreviewWidget;
class VideoToggleSwitch;

/**
 * @class VideoTagDialog
 * @brief FramelessDialog specialized for Movie / Series metadata tagging.
 *
 * Combines:
 * - A transparent header bar with a multi-file switcher (`1 / N`, `‹` / `›`, dropdown).
 * - A compact top Spotlight Wikipedia search bar whose results appear in a
 *   **floating overlay popup** (taking zero permanent vertical layout space and
 *   auto-closing as soon as a result is picked or focus leaves).
 * - A spacious full-width Media Card with 2:3 poster preview, separated
 *   Director and Cast/Actors fields, editable Synopsis, a direct "More info on
 *   Wikipedia" link, and optional MP4/MKV poster embedding.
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
        QString path;     ///< Absolute file path on disk.
        QString title;    ///< Existing embedded title tag (if any).
        QString artist;   ///< Existing director tag (if any).
        QString cast;     ///< Existing cast / actors tag (if any).
        QString year;     ///< Existing release year tag (if any).
        QString genre;    ///< Existing genre tag (if any).
        QString synopsis; ///< Existing description / comment tag (if any).
    };

    /**
     * @struct WikiResult
     * @brief Single search result item displayed in the floating Spotlight popup.
     */
    struct WikiResult {
        QString title;    ///< Wikipedia page title (e.g. "John Carter (film)").
        QString subtitle; ///< Compact 1-line description or snippet.
        QString lang;     ///< Two-letter Wikipedia language code (e.g. "it").
    };

    /**
     * @struct InfoboxMetadata
     * @brief Structured movie/series fields extracted from a Wikipedia section-0 infobox.
     */
    struct InfoboxMetadata {
        QString year;
        QString genre;
        QString director;
        QString cast;
    };

    /**
     * @brief Constructs the hybrid Spotlight + Media Card Video Tags dialog.
     * @param entries Non-empty list of target videos to tag.
     * @param parent Optional parent widget.
     */
    explicit VideoTagDialog(const QList<VideoEntry> &entries, QWidget *parent = nullptr);
    ~VideoTagDialog() override = default;

    /** @brief Returns the currently selected video path (or first entry if single). */
    QString selectedVideoPath() const;

    /** @brief Returns true if the user toggled "Apply to all selected videos". */
    bool applyToAll() const;

    /** @brief Returns true if the user enabled embedding the fetched poster into the video file. */
    bool embedPoster() const;

    /** @brief Returns the edited Title field (trimmed). */
    QString titleValue() const;

    /** @brief Returns the edited Director field (trimmed). */
    QString artistValue() const;

    /** @brief Returns the edited Cast / Actors field (trimmed). */
    QString castValue() const;

    /** @brief Returns the edited Year field (trimmed). */
    QString yearValue() const;

    /** @brief Returns the edited Genre field (trimmed). */
    QString genreValue() const;

    /** @brief Returns the edited Synopsis / Description field (trimmed). */
    QString synopsisValue() const;

    /** @brief Returns the loaded Wikipedia poster pixmap (null if none loaded). */
    QPixmap posterPixmap() const;

    /**
     * @brief Checks whether a video file's container supports embedded cover art via FFmpeg.
     * @param path Video file path.
     * @return True for MP4, M4V, MOV, and MKV containers.
     */
    static bool supportsEmbeddedPoster(const QString &path);

    /**
     * @brief Programmatically populates the metadata fields (useful for tests/previews).
     */
    void setFieldValues(const QString &title,
                        const QString &year,
                        const QString &genre,
                        const QString &director,
                        const QString &cast = QString(),
                        const QString &synopsis = QString(),
                        const QUrl &wikiUrl = QUrl());

    /**
     * @brief Programmatically sets a poster pixmap without network access (for tests/previews).
     */
    void setMockPoster(const QPixmap &pixmap);

    /**
     * @brief Programmatically populates the floating Spotlight results popup
     *        without network access (for offline visual verification and tests).
     * @param query Search query text to display in the search input.
     * @param results Result cards to render.
     * @param selectedIndex Optional row index to mark as selected (-1 for none).
     * @param showPopup If true, opens the floating overlay popup right away.
     */
    void setMockSearchResults(const QString &query,
                              const QList<WikiResult> &results,
                              int selectedIndex = -1,
                              bool showPopup = false);

    /**
     * @brief Cleans a raw video filename into a Wikipedia-friendly search query.
     */
    static QString cleanVideoQuery(const QString &raw);

    /**
     * @brief Extracts clean genre labels from a Wikipedia summary response.
     */
    static QString extractWikipediaGenre(const QString &description,
                                         const QString &extract,
                                         const QString &lang);

    /**
     * @brief Parses structured film/series metadata (cast, director, genre, year)
     *        from raw Wikipedia section-0 infobox wikitext.
     * @param wikitext Raw wikitext of section 0 containing `{{Film ...}}` / `{{Infobox film ...}}`.
     * @param lang Two-letter Wikipedia language code.
     * @return Parsed InfoboxMetadata fields.
     */
    static InfoboxMetadata parseWikipediaInfobox(const QString &wikitext, const QString &lang);

    /** @brief Reapplies dark/light theme styles to all dialog surfaces and controls. */
    void updateThemeStyles() override;

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private slots:
    void onTargetChanged(int index);
    void onPrevVideo();
    void onNextVideo();
    void onRunSearch();
    void onResultClicked(QListWidgetItem *item);
    void onOpenWikipediaPage();

private:
    void buildUi();
    void loadEntryIntoFields(int index);
    void attachHeaderFileWidget();
    void updateSwitcherButtons();
    void updateEmbedPosterAvailability();
    void showResultsPopup();
    void hideResultsPopup();
    void positionResultsPopup();
    void fetchInfoboxMetadata(const QString &pageTitle, const QString &lang, uint64_t mySummaryGen);
    void fetchWikidataFallback(const QString &wikibaseId, const QString &lang, uint64_t mySummaryGen);
    void fetchPosterFromUrl(const QUrl &url);

    QList<VideoEntry> m_entries;

    // Header file switcher / pill
    QWidget *m_headerSwitcher = nullptr;
    QLabel *m_lblCounter = nullptr;
    QPushButton *m_btnPrev = nullptr;
    QPushButton *m_btnNext = nullptr;
    QComboBox *m_comboTarget = nullptr;
    QLabel *m_lblSingleFile = nullptr;
    QFrame *m_headerDivider = nullptr;

    // Top Spotlight Wikipedia search bar + floating overlay results popup
    QFrame *m_spotlightBar = nullptr;
    QLineEdit *m_editQuery = nullptr;
    QComboBox *m_comboLang = nullptr;
    QPushButton *m_btnSearch = nullptr;
    QFrame *m_resultsPopup = nullptr;
    QListWidget *m_listResults = nullptr;

    // Full-width Movie / Series Details card
    QFrame *m_detailsCard = nullptr;
    QLabel *m_lblDetailsHeading = nullptr;
    QPushButton *m_btnWikiLink = nullptr;
    PosterPreviewWidget *m_posterPreview = nullptr;
    QList<QLabel *> m_fieldLabels;
    QLineEdit *m_editTitle = nullptr;
    QLineEdit *m_editYear = nullptr;
    QLineEdit *m_editGenre = nullptr;
    QLineEdit *m_editArtist = nullptr;
    QLineEdit *m_editCast = nullptr;
    QPlainTextEdit *m_editSynopsis = nullptr;
    VideoToggleSwitch *m_toggleApplyAll = nullptr;
    QLabel *m_lblApplyAll = nullptr;
    VideoToggleSwitch *m_toggleEmbedPoster = nullptr;
    QLabel *m_lblEmbedPoster = nullptr;

    // Anchored bottom footer bar
    QFrame *m_footerDivider = nullptr;
    QLabel *m_lblFooterStatus = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnApply = nullptr;

    // Networking, current Wikipedia link, and async generation guards
    QNetworkAccessManager *m_netMgr = nullptr;
    QUrl m_currentWikiUrl;
    std::shared_ptr<uint64_t> m_searchGen;
    std::shared_ptr<uint64_t> m_summaryGen;
    std::shared_ptr<uint64_t> m_posterGen;
    bool m_yearAutoFilled = false;
    bool m_directorAutoFilled = false;
    bool m_genreAutoFilled = false;
    bool m_synopsisAutoFilled = false;
    bool m_castAutoFilled = false;
};
