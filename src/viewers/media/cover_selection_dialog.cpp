#include "cover_selection_dialog.h"
#include "theme_manager.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QLineEdit>
#include <QScrollArea>
#include <QFrame>
#include <QFileDialog>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QBuffer>
#include <QImageReader>
#include <QStandardPaths>
#include <QDateTime>
#include <QTimer>
#include <QMouseEvent>
#include <QCoreApplication>
#include <QPointer>
#include <QRegularExpression>
#include <QFontMetrics>
#include <QTextLayout>
#include <QHash>
#include <algorithm>

namespace {

constexpr int kMaxConcurrentThumbs = 4;
constexpr int kMaxDisplayedCandidates = 18;
constexpr int kGridColumns = 3;
constexpr qint64 kMaxThumbBytes = 6 * 1024 * 1024;      ///< 6 MB cap for preview thumbnails
constexpr qint64 kMaxHighResBytes = 25 * 1024 * 1024;   ///< 25 MB cap for full-resolution covers

/**
 * @brief Safely decodes untrusted image bytes into a bounded QImage using QImageReader.
 * @param data Raw HTTP payload bytes.
 * @param maxDim Optional maximum width/height to scale down to during decode (0 = full size, capped at 2400px).
 * @return Decoded QImage, or null QImage if invalid/oversized.
 */
QImage decodeImageSafely(const QByteArray &data, int maxDim)
{
    if (data.isEmpty()) return {};
    QByteArray copy = data;
    QBuffer buf(&copy);
    if (!buf.open(QIODevice::ReadOnly)) return {};

    QImageReader reader(&buf);
    reader.setAutoTransform(true);
    const QSize orig = reader.size();
    const int limit = (maxDim > 0) ? maxDim : 2400;
    if (orig.isValid() && (orig.width() > limit || orig.height() > limit)) {
        reader.setScaledSize(orig.scaled(limit, limit, Qt::KeepAspectRatio));
    }
    QImage img = reader.read();
    if (!img.isNull() && maxDim > 0 && (img.width() > maxDim || img.height() > maxDim)) {
        img = img.scaled(maxDim, maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return img;
}

/**
 * @brief Builds a standard User-Agent header value for MusicBrainz / Cover Art Archive requests.
 * @return UTF-8 User-Agent byte array.
 */
QByteArray bubezUserAgent()
{
    const QString appVer = QCoreApplication::applicationVersion().isEmpty()
                               ? QStringLiteral("1.0")
                               : QCoreApplication::applicationVersion();
    return QStringLiteral("BubezView/%1 ( https://github.com/davide/bubezview )").arg(appVer).toUtf8();
}

/**
 * @brief Removes common technical/edition noise from album or folder names for cleaner online queries.
 * @param raw Raw tag or folder string (e.g. "Humbug (Remastered 2011) [FLAC 24-96]").
 * @return Cleaned string suitable for search APIs, falling back to raw.trimmed() if empty.
 */
QString cleanSearchTerm(const QString &raw)
{
    QString s = raw.trimmed();
    if (s.isEmpty()) return s;

    // Strip bracketed technical tags such as [FLAC], [MP3 320], [24-96], [WEB], [CD], [Vinyl]
    static const QRegularExpression reSquareNoise(
        QStringLiteral(R"(\s*\[[^\]]*(?:flac|mp3|wav|aac|ogg|opus|alac|ape|wv|dsd|web|cd\d*|disc\s*\d+|vinyl|lp|rip|320|256|192|v0|24-?96|24-?48|16-?44|lossless|remaster|deluxe|edition|bonus|japan|uk|us|eu)[^\]]*\])"),
        QRegularExpression::CaseInsensitiveOption);
    // Strip parenthesized edition/remaster/disc suffixes
    static const QRegularExpression reParenNoise(
        QStringLiteral(R"(\s*\([^)]*(?:remaster|deluxe|expanded|special\s+edition|anniversary|bonus\s+track|collector|explicit|clean|version|edition|cd\s*\d+|disc\s*\d+|disk\s*\d+|flac|mp3|web)[^)]*\))"),
        QRegularExpression::CaseInsensitiveOption);
    // Strip trailing disc markers like "CD1", "Disc 2", "Disk 2 of 2", "CD 1/2"
    static const QRegularExpression reTrailingDisc(
        QStringLiteral(R"(\s*[-–—:,]?\s*\b(?:cd|disc|disk)\s*\d+(?:\s*(?:of|/)\s*\d+)?\b\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reMultiSpace(QStringLiteral(R"(\s{2,})"));

    s.remove(reSquareNoise);
    s.remove(reParenNoise);
    s.remove(reTrailingDisc);
    s.replace(reMultiSpace, QStringLiteral(" "));
    s = s.trimmed();

    return s.isEmpty() ? raw.trimmed() : s;
}

/**
 * @brief Normalizes a string for fuzzy equality/token matching (lowercase, ASCII diacritics folded, punctuation stripped).
 * @param text Input string.
 * @return Normalized space-separated alphanumeric string.
 */
QString normalizeForMatch(const QString &text)
{
    const QString decomp = text.normalized(QString::NormalizationForm_KD);
    QString out;
    out.reserve(decomp.size());
    bool lastWasSpace = true;

    for (const QChar ch : decomp) {
        if (ch.category() == QChar::Mark_NonSpacing) continue;
        if (ch.isLetterOrNumber()) {
            out.append(ch.toLower());
            lastWasSpace = false;
        } else if (!lastWasSpace) {
            out.append(QLatin1Char(' '));
            lastWasSpace = true;
        }
    }
    return out.trimmed();
}

/**
 * @brief Strips common release-type suffixes ("- Single", "- EP", edition tags) before title comparison.
 * @param title Raw album title.
 * @return Normalized base album title.
 */
QString normalizeBaseAlbum(const QString &title)
{
    QString s = cleanSearchTerm(title);
    static const QRegularExpression reSingleEp(
        QStringLiteral(R"(\s*[-–—]\s*(?:single|ep)\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    s.remove(reSingleEp);
    return normalizeForMatch(s);
}

/**
 * @brief Splits a normalized string into unique non-empty tokens.
 * @param norm Normalized string from normalizeForMatch().
 * @return Set of tokens (preserving short album titles like "am" or "iv").
 */
QSet<QString> tokenizeNormalized(const QString &norm)
{
    QSet<QString> tokens;
    const QStringList parts = norm.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        tokens.insert(p);
    }
    return tokens;
}

/**
 * @brief Escapes Lucene syntax characters so MusicBrainz search queries never return HTTP 400.
 * @param term Raw search term.
 * @return Lucene-safe search term.
 */
QString escapeLuceneTerm(const QString &term)
{
    QString s = term;
    static const QRegularExpression reLucene(QStringLiteral(R"([+\-!(){}\[\]^"~*?:\\/]|&&|\|\|)"));
    s.replace(reLucene, QStringLiteral(" "));
    static const QRegularExpression reSpace(QStringLiteral(R"(\s{2,})"));
    s.replace(reSpace, QStringLiteral(" "));
    return s.trimmed();
}

/**
 * @brief Returns true if an artist string represents a generic compilation placeholder.
 */
bool isVariousArtists(const QString &artist)
{
    const QString norm = normalizeForMatch(artist);
    return norm.isEmpty()
           || norm == QStringLiteral("various artists")
           || norm == QStringLiteral("various")
           || norm == QStringLiteral("va")
           || norm == QStringLiteral("compilation")
           || norm == QStringLiteral("artisti vari");
}

/**
 * @brief Returns true if normalized text contains tribute/karaoke/cover-band keywords.
 */
bool hasNoiseKeyword(const QString &normText)
{
    static const QStringList kNoise = {
        QStringLiteral("karaoke"),
        QStringLiteral("tribute"),
        QStringLiteral("made famous by"),
        QStringLiteral("cover version"),
        QStringLiteral("lullaby"),
        QStringLiteral("backing track"),
        QStringLiteral("ringtone")
    };
    for (const QString &kw : kNoise) {
        if (normText.contains(kw)) return true;
    }
    return false;
}

/**
 * @brief Checks whether a candidate title looks like a Single or EP release.
 */
bool looksLikeSingleOrEp(const QString &title)
{
    static const QRegularExpression re(
        QStringLiteral(R"((?:[-–—]\s*(?:single|ep)\s*$|\((?:single|ep)\)\s*$))"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(title.trimmed()).hasMatch();
}

/**
 * @brief Computes a relevance score for a cover candidate against structured tags or a free-text query.
 * @param cand Candidate to score.
 * @param activeArtist Expected artist (empty for free-text searches).
 * @param activeAlbum Expected album title (empty for free-text searches).
 * @param activeYear Expected 4-digit year (optional).
 * @param rawQuery Full search query string.
 * @return Integer relevance score (higher is better; negative indicates clear mismatch).
 */
int scoreCandidate(const CoverCandidate &cand,
                   const QString &activeArtist,
                   const QString &activeAlbum,
                   const QString &activeYear,
                   const QString &rawQuery)
{
    int score = 0;

    // Direct MusicBrainz release MBID match from a prior online lookup always goes first
    if (cand.isKnownMbid) {
        score += 500;
    }

    const QString normCandAlbum = normalizeBaseAlbum(cand.album);
    const QString normCandArtist = normalizeForMatch(cand.artist);
    const QString normCandCombined = (normCandArtist + QLatin1Char(' ') + normCandAlbum).trimmed();
    const QString normRawQuery = normalizeForMatch(rawQuery);

    const bool hasStructuredAlbum = !activeAlbum.trimmed().isEmpty();
    const bool hasStructuredArtist = !activeArtist.trimmed().isEmpty() && !isVariousArtists(activeArtist);

    if (hasStructuredAlbum || hasStructuredArtist) {
        // 1. Album title matching (highest weight to prevent unrelated discography hits)
        if (hasStructuredAlbum) {
            const QString normExpAlbum = normalizeBaseAlbum(activeAlbum);
            if (!normExpAlbum.isEmpty() && !normCandAlbum.isEmpty()) {
                if (normCandAlbum == normExpAlbum) {
                    score += 120;
                } else if (normCandAlbum.contains(normExpAlbum) || normExpAlbum.contains(normCandAlbum)) {
                    score += 85;
                } else {
                    const QSet<QString> expTokens = tokenizeNormalized(normExpAlbum);
                    const QSet<QString> candTokens = tokenizeNormalized(normCandAlbum);
                    int overlap = 0;
                    for (const QString &t : expTokens) {
                        if (candTokens.contains(t)) ++overlap;
                    }
                    if (overlap > 0 && !expTokens.isEmpty()) {
                        score += static_cast<int>(60.0 * overlap / expTokens.size());
                    } else {
                        // Zero overlap with the requested album title (e.g. "The Car" when searching "Humbug")
                        score -= 120;
                    }
                }
            }
        }

        // 2. Artist matching
        if (hasStructuredArtist) {
            const QString normExpArtist = normalizeForMatch(activeArtist);
            if (!normExpArtist.isEmpty() && !normCandArtist.isEmpty()) {
                if (normCandArtist == normExpArtist) {
                    score += 100;
                } else if (normCandArtist.contains(normExpArtist) || normExpArtist.contains(normCandArtist)) {
                    score += 70;
                } else {
                    const QSet<QString> expTokens = tokenizeNormalized(normExpArtist);
                    const QSet<QString> candTokens = tokenizeNormalized(normCandArtist);
                    int overlap = 0;
                    for (const QString &t : expTokens) {
                        if (candTokens.contains(t)) ++overlap;
                    }
                    if (overlap > 0 && !expTokens.isEmpty()) {
                        score += static_cast<int>(50.0 * overlap / expTokens.size());
                    } else {
                        score -= 100;
                    }
                }
            }

            // Penalize generic "Various Artists" compilations when a specific artist was requested
            if (isVariousArtists(cand.artist)) {
                score -= 50;
            }
        }

        // 3. Release year bonus when available
        if (activeYear.length() >= 4 && cand.year.length() >= 4) {
            bool okExp = false;
            bool okCand = false;
            const int yExp = activeYear.left(4).toInt(&okExp);
            const int yCand = cand.year.left(4).toInt(&okCand);
            if (okExp && okCand) {
                const int diff = qAbs(yExp - yCand);
                if (diff == 0) score += 20;
                else if (diff == 1) score += 10;
            }
        }

        // 4. Penalize Single/EP hits unless the user specifically searched for a Single/EP
        if (looksLikeSingleOrEp(cand.album) && !looksLikeSingleOrEp(activeAlbum)) {
            score -= 25;
        }
    } else {
        // Free-text manual search: score by query token coverage across artist + album
        const QSet<QString> queryTokens = tokenizeNormalized(normRawQuery);
        const QSet<QString> albumTokens = tokenizeNormalized(normCandAlbum);
        const QSet<QString> combinedTokens = tokenizeNormalized(normCandCombined);

        if (!queryTokens.isEmpty()) {
            int matchedCombined = 0;
            int matchedAlbum = 0;
            for (const QString &t : queryTokens) {
                if (combinedTokens.contains(t)) ++matchedCombined;
                if (albumTokens.contains(t)) ++matchedAlbum;
            }

            const double ratio = static_cast<double>(matchedCombined) / queryTokens.size();
            score += static_cast<int>(ratio * 140.0);

            // Strong bonus when every single word of the query is present
            if (matchedCombined == queryTokens.size()) {
                score += 60;
            }

            // Extra weight when the album title itself matches part of the query
            if (matchedAlbum > 0) {
                score += 40;
            } else if (queryTokens.size() >= 2) {
                score -= 50;
            }

            if (matchedCombined == 0) {
                score -= 100;
            }
        }
    }

    // Penalize tribute / karaoke / cover-band releases unless explicitly requested in the query
    if (hasNoiseKeyword(normCandCombined) && !hasNoiseKeyword(normRawQuery)) {
        score -= 80;
    }

    // Small tie-breaker favoring crisp digital masters and official Cover Art Archive scans
    if (cand.source == QStringLiteral("Deezer") || cand.source == QStringLiteral("iTunes")) {
        score += 4;
    } else if (cand.source == QStringLiteral("CAA")) {
        score += 3;
    } else if (cand.source == QStringLiteral("Wiki")) {
        score -= 10; // Fair-use Wikipedia images are usually lower-res, keep below 1000x1000 digital masters
    }

    return score;
}

/**
 * @brief Wraps and elides text to at most two lines so long album titles never clip vertically or horizontally.
 * @param font Font used by the destination QLabel.
 * @param text Raw album title.
 * @param maxWidth Available horizontal width in pixels.
 * @return Formatted string guaranteed to fit within 2 lines of maxWidth.
 */
QString elideTwoLines(const QFont &font, const QString &text, int maxWidth)
{
    const QString cleaned = text.simplified();
    if (cleaned.isEmpty() || maxWidth <= 0) return cleaned;

    const QFontMetrics fm(font);
    if (fm.horizontalAdvance(cleaned) <= maxWidth) {
        return cleaned;
    }

    QTextLayout layout(cleaned, font);
    layout.beginLayout();

    QTextLine line1 = layout.createLine();
    if (!line1.isValid()) {
        layout.endLayout();
        return fm.elidedText(cleaned, Qt::ElideRight, maxWidth);
    }
    line1.setLineWidth(maxWidth);

    const int line1Start = line1.textStart();
    const int line1Len = line1.textLength();
    const QString firstPart = cleaned.mid(line1Start, line1Len).trimmed();
    const QString remainder = cleaned.mid(line1Start + line1Len).trimmed();

    layout.endLayout();

    if (remainder.isEmpty()) {
        return firstPart;
    }

    const QString secondPart = fm.elidedText(remainder, Qt::ElideRight, maxWidth);
    return firstPart + QLatin1Char('\n') + secondPart;
}

} // namespace

/**
 * @class CoverCardWidget
 * @brief Clickable card widget displaying an individual album cover candidate with source badge
 *        and clean non-clipping typography.
 */
class CoverCardWidget : public QFrame {
public:
    CoverCardWidget(int index, const CoverCandidate &candidate, QWidget *parent = nullptr)
        : QFrame(parent)
        , m_index(index)
        , m_isSelected(false)
    {
        setFrameShape(QFrame::StyledPanel);
        setCursor(Qt::PointingHandCursor);
        setFixedSize(176, 248);

        // Full metadata tooltip so users can always inspect long titles/artists and source
        QString tip = candidate.album;
        if (!candidate.artist.isEmpty()) {
            tip += QStringLiteral("\n%1").arg(candidate.artist);
        }
        if (!candidate.year.isEmpty()) {
            tip += QStringLiteral(" (%1)").arg(candidate.year);
        }
        if (!candidate.source.isEmpty()) {
            tip += QStringLiteral("\n%1: %2").arg(QObject::tr("Source"), candidate.source);
        }
        setToolTip(tip);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(9, 9, 9, 8);
        layout->setSpacing(5);

        // Thumbnail image placeholder (154x154) with overlaid source badge
        m_lblImage = new QLabel(this);
        m_lblImage->setFixedSize(154, 154);
        m_lblImage->setAlignment(Qt::AlignCenter);
        if (!candidate.thumbPixmap.isNull()) {
            setThumbnail(candidate.thumbPixmap);
        } else {
            m_lblImage->setText(QObject::tr("Loading..."));
        }
        layout->addWidget(m_lblImage, 0, Qt::AlignCenter);

        if (!candidate.source.isEmpty()) {
            m_lblBadge = new QLabel(candidate.source, m_lblImage);
            QFont fBadge = m_lblBadge->font();
            fBadge.setPointSize(7);
            fBadge.setBold(true);
            m_lblBadge->setFont(fBadge);
            m_lblBadge->setStyleSheet(QStringLiteral(
                "QLabel { background-color: rgba(15, 23, 42, 200); color: #f8fafc; "
                "border: 1px solid rgba(255, 255, 255, 45); border-radius: 4px; padding: 1px 5px; }"));
            m_lblBadge->adjustSize();
            m_lblBadge->move(m_lblImage->width() - m_lblBadge->width() - 4, 4);
            m_lblBadge->raise();
        }

        // Album Title (strictly bounded to 2 lines with clean right-elision)
        m_lblAlbum = new QLabel(this);
        m_lblAlbum->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
        QFont fAlbum = m_lblAlbum->font();
        fAlbum.setBold(true);
        fAlbum.setPointSize(9);
        m_lblAlbum->setFont(fAlbum);
        const QFontMetrics fmAlbum(fAlbum);
        m_lblAlbum->setFixedWidth(158);
        m_lblAlbum->setFixedHeight(fmAlbum.lineSpacing() * 2 + 4);
        m_lblAlbum->setText(elideTwoLines(fAlbum, candidate.album, 156));
        layout->addWidget(m_lblAlbum, 0, Qt::AlignHCenter);

        // Artist & Year (single line with clean right-elision so edges never clip)
        QString subText = candidate.artist;
        if (!candidate.year.isEmpty()) {
            subText += QStringLiteral(" (%1)").arg(candidate.year);
        }
        m_lblArtist = new QLabel(this);
        m_lblArtist->setAlignment(Qt::AlignCenter);
        QFont fArtist = m_lblArtist->font();
        fArtist.setPointSize(8);
        m_lblArtist->setFont(fArtist);
        const QFontMetrics fmArtist(fArtist);
        m_lblArtist->setFixedWidth(158);
        m_lblArtist->setFixedHeight(fmArtist.lineSpacing() + 2);
        m_lblArtist->setText(fmArtist.elidedText(subText.simplified(), Qt::ElideRight, 156));
        layout->addWidget(m_lblArtist, 0, Qt::AlignHCenter);

        layout->addStretch();
        updateStyle();
    }

    void setThumbnail(const QPixmap &pix)
    {
        if (!m_lblImage || pix.isNull()) return;
        m_lblImage->setText(QString());
        m_lblImage->setPixmap(pix.scaled(154, 154, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        if (m_lblBadge) m_lblBadge->raise();
    }

    void setThumbnailFailed()
    {
        if (!m_lblImage) return;
        m_lblImage->setPixmap(QPixmap());
        m_lblImage->setText(QObject::tr("No preview"));
    }

    void setSelected(bool sel)
    {
        m_isSelected = sel;
        updateStyle();
    }

    int index() const { return m_index; }

    std::function<void(int)> onClicked;
    std::function<void(int)> onDoubleClicked;

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && onClicked) {
            onClicked(m_index);
        }
        QFrame::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && onDoubleClicked) {
            onDoubleClicked(m_index);
        }
        QFrame::mouseDoubleClickEvent(event);
    }

private:
    void updateStyle()
    {
        const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
        const bool isDark = ThemeManager::isDarkTheme();
        const QString cardBg = isDark
            ? (preset == ThemePreset::ZincGray ? QStringLiteral("#26272a") : QStringLiteral("#1e2226"))
            : QStringLiteral("#ffffff");
        const QString cardBorder = isDark ? QStringLiteral("#2e343c") : QStringLiteral("#cbd5e1");
        const QString cardHoverBg = isDark
            ? (preset == ThemePreset::ZincGray ? QStringLiteral("#32343a") : QStringLiteral("#282d34"))
            : QStringLiteral("#f1f5f9");
        const QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
        const QString subCol = isDark ? QStringLiteral("#9ca3af") : QStringLiteral("#475569");
        const QString selBg = isDark ? QStringLiteral("#0369a1") : QStringLiteral("#dbeafe");
        const QString selBorder = isDark ? QStringLiteral("#38bdf8") : QStringLiteral("#0284c7");
        const QString selText = isDark ? QStringLiteral("#ffffff") : QStringLiteral("#0f172a");
        const QString selSub = isDark ? QStringLiteral("#e0f2fe") : QStringLiteral("#334155");

        if (m_isSelected) {
            setStyleSheet(QStringLiteral(
                "CoverCardWidget { background-color: %1; border: 2px solid %2; border-radius: 8px; }"
                "QLabel { color: %3; }")
                .arg(selBg, selBorder, selText));
            if (m_lblArtist) m_lblArtist->setStyleSheet(QStringLiteral("color: %1;").arg(selSub));
        } else {
            setStyleSheet(QStringLiteral(
                "CoverCardWidget { background-color: %1; border: 1px solid %2; border-radius: 8px; }"
                "CoverCardWidget:hover { background-color: %3; border: 1px solid %4; }"
                "QLabel { color: %5; }")
                .arg(cardBg, cardBorder, cardHoverBg, selBorder, textCol));
            if (m_lblArtist) m_lblArtist->setStyleSheet(QStringLiteral("color: %1;").arg(subCol));
        }

        // Preserve badge contrast regardless of parent QLabel stylesheet
        if (m_lblBadge) {
            m_lblBadge->setStyleSheet(QStringLiteral(
                "QLabel { background-color: rgba(15, 23, 42, 200); color: #f8fafc; "
                "border: 1px solid rgba(255, 255, 255, 45); border-radius: 4px; padding: 1px 5px; }"));
        }
    }

    int m_index;
    bool m_isSelected;
    QLabel *m_lblImage = nullptr;
    QLabel *m_lblBadge = nullptr;
    QLabel *m_lblAlbum = nullptr;
    QLabel *m_lblArtist = nullptr;
};

CoverSelectionDialog::CoverSelectionDialog(const QString &initialQuery, QWidget *parent)
    : CoverSelectionDialog(CoverSearchContext{{}, {}, {}, {}, initialQuery}, parent)
{
}

CoverSelectionDialog::CoverSelectionDialog(const CoverSearchContext &context, QWidget *parent)
    : FramelessDialog(parent)
    , m_initialContext(context)
{
    setWindowTitle(tr("Select Album Cover Art - BubezView"));
    setMinimumSize(680, 560);
    resize(740, 630);

    // Build clean initial query from structured tags (or cleaned fallback folder query)
    const QString cleanArtist = isVariousArtists(m_initialContext.artist)
                                    ? QString()
                                    : cleanSearchTerm(m_initialContext.artist);
    const QString cleanAlbum = cleanSearchTerm(m_initialContext.album);
    m_initialQuery = QStringLiteral("%1 %2").arg(cleanArtist, cleanAlbum).trimmed();
    if (m_initialQuery.isEmpty()) {
        m_initialQuery = cleanSearchTerm(m_initialContext.fallbackQuery);
    }

    setupUi();
    applyTheme();

    connect(this, &QDialog::finished, this, [this]() {
        abortActiveRequests();
    });

    if (!m_initialQuery.isEmpty()) {
        m_txtSearchQuery->setText(m_initialQuery);
        QTimer::singleShot(100, this, [this]() {
            executeSearch(m_initialQuery, true);
        });
    }
}

CoverSelectionDialog::~CoverSelectionDialog()
{
    abortActiveRequests();
}

void CoverSelectionDialog::abortActiveRequests()
{
    ++m_searchGen;
    m_pendingSources = 0;
    m_inFlightThumbs = 0;
    m_isDownloadingHighRes = false;

    // Detach and abort every active network reply before destroying or starting a new search
    const QList<QNetworkReply *> replies = m_activeReplies.values();
    m_activeReplies.clear();
    for (QNetworkReply *reply : replies) {
        if (!reply) continue;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

void CoverSelectionDialog::setupUi()
{
    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setContentsMargins(4, 4, 4, 4);
    mainLayout->setSpacing(12);

    // 1. Top Search Bar
    auto *searchLayout = new QHBoxLayout();
    searchLayout->setSpacing(8);

    m_txtSearchQuery = new QLineEdit(this);
    m_txtSearchQuery->setPlaceholderText(tr("Enter artist and album name to search online..."));
    m_txtSearchQuery->setClearButtonEnabled(true);
    connect(m_txtSearchQuery, &QLineEdit::returnPressed, this, &CoverSelectionDialog::onSearchClicked);

    m_btnSearch = new QPushButton(tr("🔍 Search"), this);
    m_btnSearch->setCursor(Qt::PointingHandCursor);
    connect(m_btnSearch, &QPushButton::clicked, this, &CoverSelectionDialog::onSearchClicked);

    m_btnWikiSearch = new QPushButton(tr("📖 Wikipedia"), this);
    m_btnWikiSearch->setCursor(Qt::PointingHandCursor);
    m_btnWikiSearch->setToolTip(tr("Search album cover artwork directly on Wikipedia (English & Italian)"));
    connect(m_btnWikiSearch, &QPushButton::clicked, this, &CoverSelectionDialog::onWikiSearchClicked);

    searchLayout->addWidget(m_txtSearchQuery, 1);
    searchLayout->addWidget(m_btnSearch);
    searchLayout->addWidget(m_btnWikiSearch);
    mainLayout->addLayout(searchLayout);

    // 2. Status Label
    m_lblStatus = new QLabel(tr("Search for album covers online or select a local image file."), this);
    m_lblStatus->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 12px;"));
    mainLayout->addWidget(m_lblStatus);

    // 3. Center Scrollable Grid
    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->viewport()->setAutoFillBackground(false);

    m_gridContainer = new QWidget(m_scrollArea);
    m_gridContainer->setAutoFillBackground(false);
    m_gridLayout = new QGridLayout(m_gridContainer);
    m_gridLayout->setContentsMargins(8, 8, 8, 8);
    m_gridLayout->setSpacing(14);
    m_gridLayout->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_scrollArea->setWidget(m_gridContainer);

    mainLayout->addWidget(m_scrollArea, 1);

    // 4. Bottom Action Buttons
    auto *actionsLayout = new QHBoxLayout();
    actionsLayout->setSpacing(10);

    m_btnBrowseLocal = new QPushButton(tr("📁 Choose Local File..."), this);
    m_btnBrowseLocal->setCursor(Qt::PointingHandCursor);
    connect(m_btnBrowseLocal, &QPushButton::clicked, this, &CoverSelectionDialog::onBrowseLocalClicked);

    m_btnCancel = new QPushButton(tr("Cancel"), this);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btnApply = new QPushButton(tr("Apply Selected Cover"), this);
    m_btnApply->setCursor(Qt::PointingHandCursor);
    m_btnApply->setEnabled(false);
    connect(m_btnApply, &QPushButton::clicked, this, &CoverSelectionDialog::onAcceptSelection);

    actionsLayout->addWidget(m_btnBrowseLocal);
    actionsLayout->addStretch();
    actionsLayout->addWidget(m_btnCancel);
    actionsLayout->addWidget(m_btnApply);

    mainLayout->addLayout(actionsLayout);
}

void CoverSelectionDialog::applyTheme()
{
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDarkTheme();

    QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
    QString subTextCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    QString inputBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#ffffff");
    QString inputBorder = isDark ? QStringLiteral("#353b44") : QStringLiteral("#cbd5e1");
    QString btnBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#f1f5f9");
    QString btnHover = isDark ? QStringLiteral("#353b44") : QStringLiteral("#e2e8f0");
    QString btnDisabledBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#e2e8f0");
    QString btnDisabledFg = isDark ? QStringLiteral("#6b7280") : QStringLiteral("#94a3b8");
    QString accent = isDark ? QStringLiteral("#61afef") : QStringLiteral("#0284c7");
    QString accentSolid = QStringLiteral("#0284c7");
    QString accentHover = QStringLiteral("#0369a1");
    QString searchBg = isDark ? QStringLiteral("#075985") : QStringLiteral("#0284c7");

    if (preset == ThemePreset::ZincGray) {
        textCol = QStringLiteral("#f8fafc");
        subTextCol = QStringLiteral("#d1d5db");
        inputBg = QStringLiteral("#2a2b2e");
        inputBorder = QStringLiteral("rgba(255, 255, 255, 0.16)");
        btnBg = QStringLiteral("#3a3b40");
        btnHover = QStringLiteral("#4e5058");
        btnDisabledBg = QStringLiteral("#2a2b2e");
        accent = QStringLiteral("#60a5fa");
        accentSolid = QStringLiteral("#2563eb");
        accentHover = QStringLiteral("#1d4ed8");
        searchBg = QStringLiteral("#2563eb");
    } else if (preset == ThemePreset::BreezeDark) {
        inputBg = QStringLiteral("#22262a");
        inputBorder = QStringLiteral("#2a3037");
        btnBg = QStringLiteral("#22262a");
        btnHover = QStringLiteral("#2a3037");
        btnDisabledBg = QStringLiteral("#22262a");
        accent = QStringLiteral("#3daee9");
        accentSolid = QStringLiteral("#3daee9");
        accentHover = QStringLiteral("#2980b9");
        searchBg = QStringLiteral("#1b4965");
    }

    setStyleSheet(QStringLiteral(
        "QLineEdit { background-color: %1; border: 1px solid %2; border-radius: 6px; padding: 7px 10px; color: %3; font-size: 13px; }"
        "QLineEdit:focus { border-color: %4; }"
        "QPushButton { background-color: %5; color: %3; border: 1px solid %2; border-radius: 6px; padding: 7px 14px; font-size: 12px; }"
        "QPushButton:hover { background-color: %6; color: %3; border-color: %4; }"
        "QScrollArea, QScrollArea > QWidget, QScrollArea > QWidget > QWidget { background: transparent; border: none; }")
        .arg(inputBg, inputBorder, textCol, accent, btnBg, btnHover));

    if (m_lblStatus) {
        m_lblStatus->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(subTextCol));
    }
    if (m_btnSearch) {
        m_btnSearch->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %2; font-weight: bold; border-radius: 6px; padding: 7px 16px; }"
            "QPushButton:hover { background-color: %3; }")
            .arg(searchBg, accentSolid, accentHover));
    }
    if (m_btnApply) {
        m_btnApply->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %2; font-weight: bold; border-radius: 6px; padding: 7px 18px; }"
            "QPushButton:hover { background-color: %2; }"
            "QPushButton:disabled { background-color: %3; color: %4; border-color: %5; }")
            .arg(accentSolid, accentHover, btnDisabledBg, btnDisabledFg, inputBorder));
    }
}

void CoverSelectionDialog::onSearchClicked()
{
    const QString q = m_txtSearchQuery->text().trimmed();
    if (q.isEmpty()) return;

    // Keep structured tag context only if the user re-ran the initial auto-generated query
    const bool matchesInitial = !m_initialQuery.isEmpty()
                                && q.compare(m_initialQuery, Qt::CaseInsensitive) == 0;
    executeSearch(q, matchesInitial, false);
}

void CoverSelectionDialog::onWikiSearchClicked()
{
    const QString q = m_txtSearchQuery->text().trimmed();
    if (q.isEmpty()) return;

    executeSearch(q, false, true);
}

void CoverSelectionDialog::executeSearch(const QString &query, bool useStructuredContext, bool wikiOnly)
{
    abortActiveRequests();
    const quint64 gen = m_searchGen;

    m_candidates.clear();
    m_failedCardIndices.clear();
    m_selectedIndex = -1;
    m_pendingSources = 0;
    m_nextThumbIndex = 0;
    m_inFlightThumbs = 0;
    m_loadedThumbs = 0;
    if (m_btnApply) m_btnApply->setEnabled(false);

    // Clear existing cards safely
    for (CoverCardWidget *w : m_cardWidgets) {
        m_gridLayout->removeWidget(w);
        w->deleteLater();
    }
    m_cardWidgets.clear();

    if (useStructuredContext) {
        m_activeArtist = isVariousArtists(m_initialContext.artist)
                             ? QString()
                             : cleanSearchTerm(m_initialContext.artist);
        m_activeAlbum = cleanSearchTerm(m_initialContext.album);
        m_activeYear = m_initialContext.year.trimmed();
        m_activeReleaseMbid = m_initialContext.releaseMbid.trimmed();
    } else {
        m_activeArtist.clear();
        m_activeAlbum.clear();
        m_activeYear.clear();
        m_activeReleaseMbid.clear();
    }

    const QString cleanQuery = cleanSearchTerm(query);

    if (wikiOnly) {
        m_lblStatus->setText(tr("Searching Wikipedia (EN & IT) for \"%1\"...").arg(query));
        ++m_pendingSources;
        startWikipediaSearch(cleanQuery, QStringLiteral("en"), gen);
        ++m_pendingSources;
        startWikipediaSearch(cleanQuery, QStringLiteral("it"), gen);
        return;
    }

    // Seed known MusicBrainz release MBID first when available from a prior tag lookup
    if (!m_activeReleaseMbid.isEmpty()) {
        CoverCandidate known;
        known.album = m_activeAlbum.isEmpty() ? cleanQuery : m_activeAlbum;
        known.artist = m_activeArtist;
        known.year = m_activeYear;
        known.source = QStringLiteral("CAA");
        known.thumbUrl = QStringLiteral("https://coverartarchive.org/release/%1/front-250").arg(m_activeReleaseMbid);
        known.highResUrl = QStringLiteral("https://coverartarchive.org/release/%1/front-1200").arg(m_activeReleaseMbid);
        known.isKnownMbid = true;
        m_candidates.append(known);
    }

    m_lblStatus->setText(tr("Searching Cover Art Archive, Deezer, iTunes & Wikipedia for \"%1\"...").arg(query));

    // Launch all metadata sources in parallel so no single provider can starve the others
    ++m_pendingSources;
    startDeezerSearch(cleanQuery, gen);

    ++m_pendingSources;
    startMusicBrainzSearch(cleanQuery, m_activeArtist, m_activeAlbum, gen);

    ++m_pendingSources;
    startItunesSearch(cleanQuery, false, gen);

    // Wikipedia fallback for rare/Italian/live albums missing from digital stores
    ++m_pendingSources;
    startWikipediaSearch(cleanQuery, QStringLiteral("en"), gen);
    ++m_pendingSources;
    startWikipediaSearch(cleanQuery, QStringLiteral("it"), gen);

    // When album title is known separately from artist, also run an album-targeted iTunes search
    // so popular unrelated albums/EPs by the same artist cannot crowd out the requested album.
    if (!m_activeAlbum.isEmpty() && m_activeAlbum.compare(cleanQuery, Qt::CaseInsensitive) != 0) {
        ++m_pendingSources;
        startItunesSearch(m_activeAlbum, true, gen);
    }
}

void CoverSelectionDialog::startWikipediaSearch(const QString &query, const QString &lang, quint64 gen)
{
    if (gen != m_searchGen) return;

    // pilicense=any is mandatory because English Wikipedia album covers are non-free (fair use)
    const QString wikiQuery = query + QStringLiteral(" album");
    const QString urlStr = QStringLiteral(
        "https://%1.wikipedia.org/w/api.php?action=query&generator=search&gsrsearch=%2&gsrlimit=8"
        "&prop=pageimages|extracts&exintro=1&explaintext=1&exsentences=2"
        "&piprop=thumbnail|original&pithumbsize=400&pilicense=any&format=json")
        .arg(lang, QString::fromUtf8(QUrl::toPercentEncoding(wikiQuery)));

    QNetworkRequest req{QUrl(urlStr)};
    req.setHeader(QNetworkRequest::UserAgentHeader, bubezUserAgent());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(8000);

    QNetworkReply *reply = m_netMgr.get(req);
    m_activeReplies.insert(reply);

    connect(reply, &QNetworkReply::finished, this, [this, reply, query, gen]() {
        m_activeReplies.remove(reply);
        const auto err = reply->error();
        const QByteArray data = (err == QNetworkReply::NoError) ? reply->readAll() : QByteArray();
        reply->deleteLater();

        if (gen != m_searchGen) return;

        if (err == QNetworkReply::NoError && !data.isEmpty()) {
            const QJsonDocument doc = QJsonDocument::fromJson(data);
            const QJsonObject pages = doc.object().value(QStringLiteral("query")).toObject()
                                         .value(QStringLiteral("pages")).toObject();
            static const QRegularExpression reParenSuffix(QStringLiteral(R"(\s*\([^)]*\)\s*$)"));
            static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));

            for (auto it = pages.constBegin(); it != pages.constEnd(); ++it) {
                const QJsonObject pageObj = it.value().toObject();
                const QString thumb = pageObj.value(QStringLiteral("thumbnail")).toObject()
                                          .value(QStringLiteral("source")).toString();
                const QString orig = pageObj.value(QStringLiteral("original")).toObject()
                                         .value(QStringLiteral("source")).toString();
                const QString highRes = !orig.isEmpty() ? orig : thumb;
                const QString preview = !thumb.isEmpty() ? thumb : orig;
                if (preview.isEmpty() || highRes.isEmpty()) continue;

                // Skip vector icons/flags/logos (.svg) — inspect URL path so ?utm_source=... does not mask extension
                if (QUrl(highRes).path().endsWith(QLatin1String(".svg"), Qt::CaseInsensitive) ||
                    QUrl(preview).path().endsWith(QLatin1String(".svg"), Qt::CaseInsensitive)) {
                    continue;
                }

                const QString rawTitle = pageObj.value(QStringLiteral("title")).toString();
                const QString extract = pageObj.value(QStringLiteral("extract")).toString();
                const QString lowExtract = extract.toLower();
                const QString lowTitle = rawTitle.toLower();

                // Exclude discography overview pages (their lead image is a concert photo, not an album cover)
                if (lowTitle.contains(QLatin1String("discography")) ||
                    lowTitle.contains(QLatin1String("discografia"))) {
                    continue;
                }

                // Keep only pages that look like music releases/albums/singles/compilations
                if (!lowTitle.contains(QLatin1String("album")) &&
                    !lowExtract.contains(QLatin1String("album")) &&
                    !lowExtract.contains(QLatin1String("compilation")) &&
                    !lowExtract.contains(QLatin1String("greatest hits")) &&
                    !lowExtract.contains(QLatin1String("raccolta")) &&
                    !lowExtract.contains(QLatin1String("disco")) &&
                    !lowExtract.contains(QLatin1String("singolo")) &&
                    !lowExtract.contains(QLatin1String("single")) &&
                    !lowExtract.contains(QLatin1String("ep"))) {
                    continue;
                }

                CoverCandidate cand;
                QString cleanTitle = rawTitle;
                cleanTitle.remove(reParenSuffix);
                cand.album = cleanTitle.trimmed();
                cand.artist = m_activeArtist;
                const auto ym = reYear.match(extract);
                if (ym.hasMatch()) cand.year = ym.captured(1);
                cand.source = QStringLiteral("Wiki");
                cand.thumbUrl = preview;
                cand.highResUrl = highRes;
                m_candidates.append(cand);
            }
        }

        onSourceFinished(query, gen);
    });
}

void CoverSelectionDialog::startDeezerSearch(const QString &query, quint64 gen)
{
    if (gen != m_searchGen) return;

    const QString urlStr = QStringLiteral("https://api.deezer.com/search/album?q=%1&limit=15")
                               .arg(QString::fromUtf8(QUrl::toPercentEncoding(query)));
    QNetworkRequest req{QUrl(urlStr)};
    req.setHeader(QNetworkRequest::UserAgentHeader, bubezUserAgent());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(6000);

    QNetworkReply *reply = m_netMgr.get(req);
    m_activeReplies.insert(reply);

    connect(reply, &QNetworkReply::finished, this, [this, reply, query, gen]() {
        m_activeReplies.remove(reply);
        const auto err = reply->error();
        const QByteArray data = (err == QNetworkReply::NoError) ? reply->readAll() : QByteArray();
        reply->deleteLater();

        if (gen != m_searchGen) return;

        if (err == QNetworkReply::NoError && !data.isEmpty()) {
            const QJsonDocument doc = QJsonDocument::fromJson(data);
            if (doc.isObject()) {
                const QJsonArray results = doc.object().value(QStringLiteral("data")).toArray();
                for (const QJsonValue &v : results) {
                    const QJsonObject obj = v.toObject();
                    const QString coverXl = obj.value(QStringLiteral("cover_xl")).toString();
                    const QString coverBig = obj.value(QStringLiteral("cover_big")).toString();
                    const QString coverMed = obj.value(QStringLiteral("cover_medium")).toString();

                    const QString highRes = !coverXl.isEmpty() ? coverXl : (!coverBig.isEmpty() ? coverBig : coverMed);
                    const QString thumb = !coverMed.isEmpty() ? coverMed : (!coverBig.isEmpty() ? coverBig : coverXl);
                    if (thumb.isEmpty() || highRes.isEmpty()) continue;

                    CoverCandidate cand;
                    cand.album = obj.value(QStringLiteral("title")).toString();
                    cand.artist = obj.value(QStringLiteral("artist")).toObject().value(QStringLiteral("name")).toString();
                    cand.source = QStringLiteral("Deezer");
                    cand.thumbUrl = thumb;
                    cand.highResUrl = highRes;
                    m_candidates.append(cand);
                }
            }
        }

        onSourceFinished(query, gen);
    });
}

void CoverSelectionDialog::startMusicBrainzSearch(const QString &query,
                                                  const QString &artist,
                                                  const QString &album,
                                                  quint64 gen)
{
    if (gen != m_searchGen) return;

    // Prefer structured Lucene fields when artist/album are known, using flexible parentheses
    // instead of strict phrase quotes so subtitle/punctuation variations still match.
    QString luceneQuery;
    const QString escArtist = escapeLuceneTerm(artist);
    const QString escAlbum = escapeLuceneTerm(album);
    if (!escAlbum.isEmpty() && !escArtist.isEmpty()) {
        luceneQuery = QStringLiteral("release:(%1) AND artist:(%2)").arg(escAlbum, escArtist);
    } else if (!escAlbum.isEmpty()) {
        luceneQuery = QStringLiteral("release:(%1)").arg(escAlbum);
    } else {
        luceneQuery = escapeLuceneTerm(query);
    }

    if (luceneQuery.isEmpty()) {
        onSourceFinished(query, gen);
        return;
    }

    const QString mbUrlStr = QStringLiteral("https://musicbrainz.org/ws/2/release/?query=%1&fmt=json&limit=10")
                                 .arg(QString::fromUtf8(QUrl::toPercentEncoding(luceneQuery)));
    QNetworkRequest mbReq{QUrl(mbUrlStr)};
    mbReq.setHeader(QNetworkRequest::UserAgentHeader, bubezUserAgent());
    mbReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    mbReq.setTransferTimeout(8000);

    QNetworkReply *mbReply = m_netMgr.get(mbReq);
    m_activeReplies.insert(mbReply);

    connect(mbReply, &QNetworkReply::finished, this, [this, mbReply, query, gen]() {
        m_activeReplies.remove(mbReply);
        const auto err = mbReply->error();
        const QByteArray mbData = (err == QNetworkReply::NoError) ? mbReply->readAll() : QByteArray();
        mbReply->deleteLater();

        if (gen != m_searchGen) return;

        if (err == QNetworkReply::NoError && !mbData.isEmpty()) {
            const QJsonDocument mbDoc = QJsonDocument::fromJson(mbData);
            if (mbDoc.isObject()) {
                const QJsonArray releases = mbDoc.object().value(QStringLiteral("releases")).toArray();
                QSet<QString> seenReleaseGroups;
                for (const QJsonValue &rv : releases) {
                    const QJsonObject rObj = rv.toObject();
                    const QString mbid = rObj.value(QStringLiteral("id")).toString();
                    if (mbid.isEmpty()) continue;

                    const QString title = rObj.value(QStringLiteral("title")).toString();
                    QString artistName;
                    const QJsonArray credits = rObj.value(QStringLiteral("artist-credit")).toArray();
                    if (!credits.isEmpty()) {
                        artistName = credits.first().toObject().value(QStringLiteral("name")).toString();
                    }
                    const QString year = rObj.value(QStringLiteral("date")).toString().left(4);

                    // Emit the release-group cover first: Cover Art Archive automatically resolves
                    // it to whichever pressing in the group actually has front artwork (avoiding 404s).
                    const QString rgId = rObj.value(QStringLiteral("release-group")).toObject()
                                             .value(QStringLiteral("id")).toString();
                    if (!rgId.isEmpty() && !seenReleaseGroups.contains(rgId)) {
                        seenReleaseGroups.insert(rgId);
                        CoverCandidate rgCand;
                        rgCand.album = title;
                        rgCand.artist = artistName;
                        rgCand.year = year;
                        rgCand.source = QStringLiteral("CAA");
                        rgCand.thumbUrl = QStringLiteral("https://coverartarchive.org/release-group/%1/front-250").arg(rgId);
                        rgCand.highResUrl = QStringLiteral("https://coverartarchive.org/release-group/%1/front-1200").arg(rgId);
                        m_candidates.append(rgCand);
                    }

                    // Skip releases that explicitly advertise no front artwork on Cover Art Archive
                    if (rObj.contains(QStringLiteral("cover-art-archive"))) {
                        const QJsonObject caaObj = rObj.value(QStringLiteral("cover-art-archive")).toObject();
                        if (caaObj.contains(QStringLiteral("front")) && !caaObj.value(QStringLiteral("front")).toBool()) {
                            continue;
                        }
                    }

                    CoverCandidate mbCand;
                    mbCand.album = title;
                    mbCand.artist = artistName;
                    mbCand.year = year;
                    mbCand.source = QStringLiteral("CAA");
                    mbCand.thumbUrl = QStringLiteral("https://coverartarchive.org/release/%1/front-250").arg(mbid);
                    mbCand.highResUrl = QStringLiteral("https://coverartarchive.org/release/%1/front-1200").arg(mbid);
                    m_candidates.append(mbCand);
                }
            }
        }

        onSourceFinished(query, gen);
    });
}

void CoverSelectionDialog::startItunesSearch(const QString &term, bool albumAttributeOnly, quint64 gen)
{
    if (gen != m_searchGen) return;

    // Apple's iTunes Search API breaks artist matching when '&' is present in term (e.g. "Love & Life")
    QString itunesTerm = term;
    itunesTerm.replace(QLatin1Char('&'), QStringLiteral(" and "));
    itunesTerm = itunesTerm.simplified();

    QString itunesUrlStr = QStringLiteral("https://itunes.apple.com/search?term=%1&media=music&entity=album&limit=25")
                               .arg(QString::fromUtf8(QUrl::toPercentEncoding(itunesTerm)));
    if (albumAttributeOnly) {
        itunesUrlStr += QStringLiteral("&attribute=albumTerm");
    }

    QNetworkRequest req{QUrl(itunesUrlStr)};
    req.setHeader(QNetworkRequest::UserAgentHeader, bubezUserAgent());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(6000);

    QNetworkReply *reply = m_netMgr.get(req);
    m_activeReplies.insert(reply);

    connect(reply, &QNetworkReply::finished, this, [this, reply, term, gen]() {
        m_activeReplies.remove(reply);
        const auto err = reply->error();
        const QByteArray data = (err == QNetworkReply::NoError) ? reply->readAll() : QByteArray();
        reply->deleteLater();

        if (gen != m_searchGen) return;

        if (err == QNetworkReply::NoError && !data.isEmpty()) {
            const QJsonDocument doc = QJsonDocument::fromJson(data);
            if (doc.isObject()) {
                const QJsonArray results = doc.object().value(QStringLiteral("results")).toArray();
                for (const QJsonValue &v : results) {
                    const QJsonObject obj = v.toObject();
                    const QString artwork = obj.value(QStringLiteral("artworkUrl100")).toString();
                    if (artwork.isEmpty()) continue;

                    CoverCandidate cand;
                    cand.album = obj.value(QStringLiteral("collectionName")).toString();
                    cand.artist = obj.value(QStringLiteral("artistName")).toString();
                    const QString relDate = obj.value(QStringLiteral("releaseDate")).toString();
                    if (relDate.length() >= 4) {
                        cand.year = relDate.left(4);
                    }
                    cand.source = QStringLiteral("iTunes");

                    QString thumbUrl = artwork;
                    thumbUrl.replace(QStringLiteral("100x100bb.jpg"), QStringLiteral("300x300bb.jpg"));
                    QString highResUrl = artwork;
                    highResUrl.replace(QStringLiteral("100x100bb.jpg"), QStringLiteral("1000x1000bb.jpg"));

                    cand.thumbUrl = thumbUrl;
                    cand.highResUrl = highResUrl;
                    m_candidates.append(cand);
                }
            }
        }

        onSourceFinished(term, gen);
    });
}

void CoverSelectionDialog::onSourceFinished(const QString &query, quint64 gen)
{
    if (gen != m_searchGen) return;

    m_pendingSources = qMax(0, m_pendingSources - 1);
    if (m_pendingSources == 0) {
        const QString displayQuery = m_txtSearchQuery ? m_txtSearchQuery->text().trimmed() : query;
        finishMetadataSearch(displayQuery, gen);
    }
}

void CoverSelectionDialog::finishMetadataSearch(const QString &query, quint64 gen)
{
    if (gen != m_searchGen) return;

    if (m_candidates.isEmpty()) {
        m_lblStatus->setText(tr("No cover artwork found for \"%1\". Try refining your search query or choose a local file.").arg(query));
        return;
    }

    // 1. Score every candidate against structured tags (or free-text query)
    for (CoverCandidate &cand : m_candidates) {
        cand.score = scoreCandidate(cand, m_activeArtist, m_activeAlbum, m_activeYear, query);
    }

    // 2. Sort by relevance descending before deduplication so the strongest version wins
    std::stable_sort(m_candidates.begin(), m_candidates.end(),
                     [](const CoverCandidate &a, const CoverCandidate &b) {
                         return a.score > b.score;
                     });

    // 3. Deduplicate exact thumbnail URLs and redundant per-source (artist, album) duplicates
    //    (allow up to 2 CAA editions of the same album so users can choose alternate pressings)
    QList<CoverCandidate> unique;
    unique.reserve(m_candidates.size());
    QSet<QString> seenUrls;
    QHash<QString, int> seenSourceKeys;

    for (const CoverCandidate &cand : m_candidates) {
        if (seenUrls.contains(cand.thumbUrl)) continue;

        const QString key = QStringLiteral("%1|%2|%3")
                                .arg(cand.source,
                                     normalizeForMatch(cand.artist),
                                     normalizeBaseAlbum(cand.album));
        const int maxPerKey = (cand.source == QStringLiteral("CAA")) ? 3 : 1;
        if (seenSourceKeys.value(key, 0) >= maxPerKey) continue;

        seenUrls.insert(cand.thumbUrl);
        seenSourceKeys[key] = seenSourceKeys.value(key, 0) + 1;
        unique.append(cand);
    }

    // 4. When strong matches exist, drop clearly irrelevant negative-score candidates
    if (!unique.isEmpty() && unique.first().score >= 80) {
        QList<CoverCandidate> filtered;
        filtered.reserve(unique.size());
        for (const CoverCandidate &cand : unique) {
            if (cand.score >= 0) {
                filtered.append(cand);
            }
        }
        if (!filtered.isEmpty()) {
            unique = std::move(filtered);
        }
    }

    if (unique.size() > kMaxDisplayedCandidates) {
        unique.resize(kMaxDisplayedCandidates);
    }

    m_candidates = std::move(unique);

    if (m_candidates.isEmpty()) {
        m_lblStatus->setText(tr("No cover artwork found for \"%1\". Try refining your search query or choose a local file.").arg(query));
        return;
    }

    populateGrid();
    m_nextThumbIndex = 0;
    m_inFlightThumbs = 0;
    m_loadedThumbs = 0;
    m_lblStatus->setText(tr("Loading preview thumbnails (0/%1)...").arg(m_candidates.size()));
    pumpThumbnailQueue(gen);
}

void CoverSelectionDialog::populateGrid()
{
    for (CoverCardWidget *w : m_cardWidgets) {
        m_gridLayout->removeWidget(w);
        w->deleteLater();
    }
    m_cardWidgets.clear();
    m_failedCardIndices.clear();

    if (m_candidates.isEmpty()) {
        m_lblStatus->setText(tr("No image previews could be loaded for this query. Please try another search."));
        return;
    }

    for (int i = 0; i < m_candidates.size(); ++i) {
        auto *card = new CoverCardWidget(i, m_candidates.at(i), m_gridContainer);
        card->onClicked = [this](int idx) {
            onCardClicked(idx);
        };
        card->onDoubleClicked = [this](int idx) {
            onCardDoubleClicked(idx);
        };

        const int row = i / kGridColumns;
        const int col = i % kGridColumns;
        m_gridLayout->addWidget(card, row, col);
        m_cardWidgets.append(card);
    }

    // Auto-select first item so the user can apply immediately
    if (!m_cardWidgets.isEmpty()) {
        onCardClicked(0);
    }
}

void CoverSelectionDialog::reflowVisibleCards()
{
    // Remove all cards from the grid layout without deleting them, then re-pack visible ones
    for (CoverCardWidget *card : m_cardWidgets) {
        if (card) {
            m_gridLayout->removeWidget(card);
        }
    }

    int visiblePos = 0;
    for (int i = 0; i < m_cardWidgets.size(); ++i) {
        CoverCardWidget *card = m_cardWidgets.at(i);
        if (!card) continue;
        if (m_failedCardIndices.contains(i)) {
            card->hide();
            continue;
        }
        card->show();
        m_gridLayout->addWidget(card, visiblePos / kGridColumns, visiblePos % kGridColumns);
        ++visiblePos;
    }
}

void CoverSelectionDialog::pumpThumbnailQueue(quint64 gen)
{
    if (gen != m_searchGen) return;

    while (m_inFlightThumbs < kMaxConcurrentThumbs && m_nextThumbIndex < m_candidates.size()) {
        const int idx = m_nextThumbIndex++;
        const QUrl url(m_candidates.at(idx).thumbUrl);
        if (!url.isValid()) {
            m_failedCardIndices.insert(idx);
            reflowVisibleCards();
            ++m_loadedThumbs;
            continue;
        }

        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader, bubezUserAgent());
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setTransferTimeout(10000);

        QNetworkReply *reply = m_netMgr.get(req);
        m_activeReplies.insert(reply);
        ++m_inFlightThumbs;

        // Abort oversized responses immediately so malformed/huge files never exhaust RAM
        connect(reply, &QNetworkReply::downloadProgress, this, [reply](qint64 received, qint64 total) {
            if (received > kMaxThumbBytes || total > kMaxThumbBytes) {
                reply->abort();
            }
        });

        connect(reply, &QNetworkReply::finished, this, [this, reply, idx, gen]() {
            m_activeReplies.remove(reply);
            const auto err = reply->error();
            const QByteArray bytes = (err == QNetworkReply::NoError && reply->bytesAvailable() <= kMaxThumbBytes)
                                         ? reply->readAll()
                                         : QByteArray();
            reply->deleteLater();

            if (gen != m_searchGen) return;

            m_inFlightThumbs = qMax(0, m_inFlightThumbs - 1);
            ++m_loadedThumbs;

            QPixmap pix;
            if (!bytes.isEmpty() && bytes.size() <= kMaxThumbBytes) {
                const QImage img = decodeImageSafely(bytes, 240);
                if (!img.isNull()) {
                    pix = QPixmap::fromImage(img);
                }
            }

            if (idx >= 0 && idx < m_candidates.size() && idx < m_cardWidgets.size() && m_cardWidgets.at(idx)) {
                if (!pix.isNull()) {
                    m_candidates[idx].thumbPixmap = pix;
                    m_cardWidgets.at(idx)->setThumbnail(pix);
                } else {
                    // Hide broken/404 cover cards (common on CAA releases without artwork) and compact the grid
                    m_failedCardIndices.insert(idx);
                    reflowVisibleCards();

                    // If the failed card was currently selected, advance selection to the first valid card
                    if (m_selectedIndex == idx) {
                        m_selectedIndex = -1;
                        for (int i = 0; i < m_cardWidgets.size(); ++i) {
                            if (!m_failedCardIndices.contains(i)) {
                                onCardClicked(i);
                                break;
                            }
                        }
                        if (m_selectedIndex < 0 && m_btnApply) {
                            m_btnApply->setEnabled(false);
                        }
                    }
                }
            }

            const int validCount = m_candidates.size() - m_failedCardIndices.size();
            if (m_loadedThumbs < m_candidates.size()) {
                m_lblStatus->setText(tr("Loading preview thumbnails (%1/%2)...").arg(m_loadedThumbs).arg(m_candidates.size()));
            } else if (validCount > 0) {
                m_lblStatus->setText(tr("Found %1 cover options. Click on a cover to select it, or double-click to apply:").arg(validCount));
            } else {
                const QString q = m_txtSearchQuery ? m_txtSearchQuery->text().trimmed() : m_initialQuery;
                m_lblStatus->setText(tr("No cover artwork found for \"%1\". Try refining your search query or choose a local file.").arg(q));
            }

            pumpThumbnailQueue(gen);
        });
    }

    if (m_inFlightThumbs == 0 && m_nextThumbIndex >= m_candidates.size() && !m_candidates.isEmpty()) {
        const int validCount = m_candidates.size() - m_failedCardIndices.size();
        if (validCount > 0) {
            m_lblStatus->setText(tr("Found %1 cover options. Click on a cover to select it, or double-click to apply:").arg(validCount));
        } else {
            const QString q = m_txtSearchQuery ? m_txtSearchQuery->text().trimmed() : m_initialQuery;
            m_lblStatus->setText(tr("No cover artwork found for \"%1\". Try refining your search query or choose a local file.").arg(q));
        }
    }
}

void CoverSelectionDialog::onCardClicked(int index)
{
    if (index < 0 || index >= m_candidates.size() || m_failedCardIndices.contains(index)) return;
    m_selectedIndex = index;

    for (int i = 0; i < m_cardWidgets.size(); ++i) {
        if (m_cardWidgets.at(i)) {
            m_cardWidgets.at(i)->setSelected(i == index);
        }
    }

    if (m_btnApply && !m_isDownloadingHighRes) {
        m_btnApply->setEnabled(true);
    }
}

void CoverSelectionDialog::onCardDoubleClicked(int index)
{
    onCardClicked(index);
    onAcceptSelection();
}

void CoverSelectionDialog::onAcceptSelection()
{
    if (m_isDownloadingHighRes) return;
    if (m_selectedIndex < 0 || m_selectedIndex >= m_candidates.size()) return;

    const QString highResUrl = m_candidates.at(m_selectedIndex).highResUrl;
    const QString thumbUrl = m_candidates.at(m_selectedIndex).thumbUrl;

    abortActiveRequests();
    const quint64 gen = m_searchGen;
    m_isDownloadingHighRes = true;

    m_lblStatus->setText(tr("Downloading high-resolution cover artwork..."));
    if (m_btnApply) m_btnApply->setEnabled(false);
    if (m_btnSearch) m_btnSearch->setEnabled(false);
    if (m_btnWikiSearch) m_btnWikiSearch->setEnabled(false);

    startHighResDownload(highResUrl, thumbUrl, gen);
}

void CoverSelectionDialog::startHighResDownload(const QString &primaryUrl, const QString &fallbackUrl, quint64 gen)
{
    if (gen != m_searchGen) return;

    QNetworkRequest req{QUrl(primaryUrl)};
    req.setHeader(QNetworkRequest::UserAgentHeader, bubezUserAgent());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(12000);

    QNetworkReply *reply = m_netMgr.get(req);
    m_activeReplies.insert(reply);

    connect(reply, &QNetworkReply::downloadProgress, this, [reply](qint64 received, qint64 total) {
        if (received > kMaxHighResBytes || total > kMaxHighResBytes) {
            reply->abort();
        }
    });

    connect(reply, &QNetworkReply::finished, this, [this, reply, fallbackUrl, gen]() {
        m_activeReplies.remove(reply);
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray bytes = (err == QNetworkReply::NoError && reply->bytesAvailable() <= kMaxHighResBytes)
                                     ? reply->readAll()
                                     : QByteArray();
        reply->deleteLater();

        if (gen != m_searchGen) return;

        QImage img;
        if (err == QNetworkReply::NoError && !bytes.isEmpty() && bytes.size() <= kMaxHighResBytes) {
            img = decodeImageSafely(bytes, 1600);
        }

        if (!img.isNull()) {
            const QString tempDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
            const QString path = QStringLiteral("%1/bubezview_cover_%2.jpg")
                                     .arg(tempDir)
                                     .arg(QDateTime::currentMSecsSinceEpoch());
            if (img.save(path, "JPG", 95)) {
                m_isDownloadingHighRes = false;
                m_selectedCoverPath = path;
                accept();
                return;
            }
        }

        // Retry with fallback thumbnail URL if available
        if (!fallbackUrl.isEmpty()) {
            startHighResDownload(fallbackUrl, QString(), gen);
            return;
        }

        m_isDownloadingHighRes = false;
        if (m_btnSearch) m_btnSearch->setEnabled(true);
        if (m_btnWikiSearch) m_btnWikiSearch->setEnabled(true);
        if (m_btnApply) m_btnApply->setEnabled(m_selectedIndex >= 0);
        m_lblStatus->setText(tr("Failed to download cover image: %1").arg(errStr.isEmpty() ? tr("Invalid image") : errStr));

        FramelessDialog::showMessage(
            this,
            tr("Download Failed"),
            tr("Failed to download cover image: %1").arg(errStr.isEmpty() ? tr("Invalid image format returned by server.") : errStr),
            FramelessDialog::MessageSeverity::Warning);
    });
}

void CoverSelectionDialog::onBrowseLocalClicked()
{
    const QString file = QFileDialog::getOpenFileName(
        this,
        tr("Select Local Cover Image"),
        QString(),
        tr("Images (*.jpg *.jpeg *.png *.webp *.bmp)")
    );

    if (!file.isEmpty()) {
        abortActiveRequests();
        m_selectedCoverPath = file;
        accept();
    }
}
