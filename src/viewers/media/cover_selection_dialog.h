#pragma once

#include "dialogs/frameless_dialog.h"
#include <QString>
#include <QList>
#include <QSet>
#include <QPixmap>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QScrollArea>
#include <QGridLayout>
#include <QNetworkAccessManager>

class QNetworkReply;
class CoverCardWidget;

/**
 * @struct CoverSearchContext
 * @brief Structured metadata hints used to build accurate multi-source cover art queries
 *        and score candidates by relevance.
 */
struct CoverSearchContext {
    QString artist;        ///< Expected album artist (optional)
    QString album;         ///< Expected album title (optional)
    QString year;          ///< Expected 4-digit release year (optional)
    QString releaseMbid;   ///< Known MusicBrainz release MBID from a prior online lookup (optional)
    QString fallbackQuery; ///< Fallback free-text query (e.g. folder name) when artist/album are empty
};

/**
 * @struct CoverCandidate
 * @brief Represents an album cover candidate fetched from online metadata services.
 */
struct CoverCandidate {
    QString album;           ///< Candidate album/release title
    QString artist;          ///< Candidate artist name
    QString year;            ///< Candidate 4-digit release year (if provided)
    QString source;          ///< Source repository label ("CAA", "Deezer", "iTunes", or "Wiki")
    QString thumbUrl;        ///< Medium-resolution preview thumbnail URL
    QString highResUrl;      ///< High-resolution cover artwork URL
    QPixmap thumbPixmap;     ///< Decoded preview thumbnail once downloaded
    int score = 0;           ///< Relevance score computed against the active query/context
    bool isKnownMbid = false;///< True when seeded directly from the user's matched MusicBrainz release
};

/**
 * @class CoverSelectionDialog
 * @brief Modal dialog presenting a visual grid of album covers for user selection.
 *
 * Allows users to search for cover artwork, preview ranked candidates fetched in parallel
 * from multiple online music repositories (MusicBrainz / Cover Art Archive, Deezer, iTunes)
 * using a fully asynchronous, bounded-concurrency network pipeline (zero nested QEventLoops),
 * and pick the exact desired cover in high resolution.
 */
class CoverSelectionDialog : public FramelessDialog {
    Q_OBJECT

public:
    /**
     * @brief Constructs the cover selection dialog with a plain free-text search query.
     * @param initialQuery Initial artist/album search string.
     * @param parent Optional parent widget.
     */
    explicit CoverSelectionDialog(const QString &initialQuery, QWidget *parent = nullptr);

    /**
     * @brief Constructs the cover selection dialog with structured album metadata hints.
     * @param context Structured artist, album, year, MBID, and fallback query hints.
     * @param parent Optional parent widget.
     */
    explicit CoverSelectionDialog(const CoverSearchContext &context, QWidget *parent = nullptr);

    ~CoverSelectionDialog() override;

    /**
     * @brief Gets the path to the selected temporary cover image file on disk.
     * @return Path to downloaded JPG/PNG image, or empty if cancelled.
     */
    QString selectedCoverPath() const { return m_selectedCoverPath; }

private slots:
    void onSearchClicked();
    void onWikiSearchClicked();
    void onCardClicked(int index);
    void onCardDoubleClicked(int index);
    void onAcceptSelection();
    void onBrowseLocalClicked();

private:
    void setupUi();
    void applyTheme();
    void abortActiveRequests();
    void executeSearch(const QString &query, bool useStructuredContext, bool wikiOnly = false);
    void startDeezerSearch(const QString &query, quint64 gen);
    void startMusicBrainzSearch(const QString &query, const QString &artist, const QString &album, quint64 gen);
    void startItunesSearch(const QString &term, bool albumAttributeOnly, quint64 gen);
    void startWikipediaSearch(const QString &query, const QString &lang, quint64 gen);
    void onSourceFinished(const QString &query, quint64 gen);
    void finishMetadataSearch(const QString &query, quint64 gen);
    void populateGrid();
    void reflowVisibleCards();
    void pumpThumbnailQueue(quint64 gen);
    void startHighResDownload(const QString &primaryUrl, const QString &fallbackUrl, quint64 gen);

    CoverSearchContext m_initialContext;
    QString m_initialQuery;
    QString m_activeArtist;
    QString m_activeAlbum;
    QString m_activeYear;
    QString m_activeReleaseMbid;
    QString m_selectedCoverPath;
    int m_selectedIndex = -1;

    QLineEdit *m_txtSearchQuery = nullptr;
    QPushButton *m_btnSearch = nullptr;
    QPushButton *m_btnWikiSearch = nullptr;
    QLabel *m_lblStatus = nullptr;
    QScrollArea *m_scrollArea = nullptr;
    QWidget *m_gridContainer = nullptr;
    QGridLayout *m_gridLayout = nullptr;
    QPushButton *m_btnBrowseLocal = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnApply = nullptr;

    QList<CoverCandidate> m_candidates;
    QList<CoverCardWidget *> m_cardWidgets;
    QSet<int> m_failedCardIndices;
    QNetworkAccessManager m_netMgr;
    QSet<QNetworkReply *> m_activeReplies;
    quint64 m_searchGen = 0;
    int m_pendingSources = 0;
    int m_nextThumbIndex = 0;
    int m_inFlightThumbs = 0;
    int m_loadedThumbs = 0;
    bool m_isDownloadingHighRes = false;
};
