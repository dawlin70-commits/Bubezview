#include "core/audio/audio_album_auditor.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QtGlobal>

namespace {

using Health = AudioAlbumAuditor::Health;

Health worstHealth(Health a, Health b)
{
    return static_cast<int>(a) >= static_cast<int>(b) ? a : b;
}

QString extractFourDigitYear(const QString &raw)
{
    static const QRegularExpression kYearRx(QStringLiteral("(19\\d{2}|20\\d{2}|2100)"));
    const QRegularExpressionMatch m = kYearRx.match(raw.trimmed());
    return m.hasMatch() ? m.captured(1) : QString();
}

bool isAudioExtension(const QString &extLower)
{
    static const QSet<QString> kAudioExts = {
        QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("m4a"),
        QStringLiteral("aac"), QStringLiteral("ogg"), QStringLiteral("opus"),
        QStringLiteral("wav"), QStringLiteral("wma"), QStringLiteral("aiff"),
        QStringLiteral("aif"), QStringLiteral("alac"), QStringLiteral("ape"),
        QStringLiteral("wv"), QStringLiteral("mpc"), QStringLiteral("dsf"),
        QStringLiteral("dff"), QStringLiteral("mka"), QStringLiteral("webm")
    };
    return kAudioExts.contains(extLower);
}

bool isStandardCoverFile(const QString &fileNameLower)
{
    static const QSet<QString> kCoverNames = {
        QStringLiteral("cover.jpg"), QStringLiteral("cover.jpeg"), QStringLiteral("cover.png"),
        QStringLiteral("cover.webp"), QStringLiteral("folder.jpg"), QStringLiteral("folder.jpeg"),
        QStringLiteral("folder.png"), QStringLiteral("folder.webp"), QStringLiteral("front.jpg"),
        QStringLiteral("front.jpeg"), QStringLiteral("front.png"), QStringLiteral("albumart.jpg"),
        QStringLiteral("albumartsmall.jpg")
    };
    return kCoverNames.contains(fileNameLower);
}

QString mostFrequentValue(const QMap<QString, int> &counts, const QMap<QString, QString> &displayForms)
{
    QString bestKey;
    int bestCount = 0;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (it.value() > bestCount) {
            bestCount = it.value();
            bestKey = it.key();
        }
    }
    return bestKey.isEmpty() ? QString() : displayForms.value(bestKey, bestKey);
}

QString normalizeAlphaNum(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    for (const QChar &ch : raw.toLower()) {
        if (ch.isLetterOrNumber())
            out.append(ch);
    }
    return out;
}

bool titlesCoherent(const QString &fileStem, const QString &tagTitle, const QString &tagArtist)
{
    QString stripped = fileStem.trimmed();
    static const QRegularExpression kLeadingTrackRx(
        QStringLiteral("^(?:(?:cd|disc|disk)\\s*\\d{1,2}\\s*[-._\\s]+)?(?:\\[|\\()?\\d{1,2}(?:[-.]\\d{1,2})?(?:\\]|\\))?(?:\\s*[-._)]\\s*|\\s+)"),
        QRegularExpression::CaseInsensitiveOption);
    stripped.remove(kLeadingTrackRx);

    // Strip optional leading "Artist - " prefix when filenames use "01 - Artist - Title"
    if (!tagArtist.trimmed().isEmpty()) {
        const QString artPrefix = tagArtist.trimmed() + QStringLiteral(" - ");
        if (stripped.startsWith(artPrefix, Qt::CaseInsensitive))
            stripped = stripped.mid(artPrefix.size()).trimmed();
    }

    const QString nf = normalizeAlphaNum(stripped);
    const QString nt = normalizeAlphaNum(tagTitle);
    if (nf.isEmpty() || nt.isEmpty())
        return true;

    // Exact or substring containment covers spacing/punctuation variants (e.g. "The Name Of TheWind" vs "The Name Of The Wind")
    if (nf == nt || nf.contains(nt) || nt.contains(nf))
        return true;

    // Word-level overlap fallback for minor truncation/edition notes
    static const QRegularExpression kNonWordRx(QStringLiteral("[^\\p{L}\\p{N}]+"));
    const QStringList wf = stripped.toLower().split(kNonWordRx, Qt::SkipEmptyParts);
    const QStringList wt = tagTitle.toLower().split(kNonWordRx, Qt::SkipEmptyParts);
    if (wf.isEmpty() || wt.isEmpty())
        return false;

    QSet<QString> setF(wf.begin(), wf.end());
    int shared = 0;
    for (const QString &w : wt) {
        if (setF.contains(w))
            ++shared;
    }
    const int minWords = qMin(wf.size(), wt.size());
    return (shared * 2 >= minWords && shared > 0);
}

bool filenameHasDiscPrefix(const QString &baseName)
{
    const QString trimmed = baseName.trimmed();
    if (trimmed.isEmpty())
        return false;

    // Accept "CD1 - 01 ...", "Disc 2 - 03 ...", "Disk 1.02 ...", "1-01 - ...", "2.03 - ..."
    static const QRegularExpression kDiscPrefixRx(
        QStringLiteral("^(?:(?:cd|disc|disk)\\s*\\d{1,2}(?:\\s*[-._)]\\s*|\\s+)|(?:\\[|\\()?\\d{1,2}[-.]\\d{1,2}(?:\\]|\\))?(?:\\s*[-._)]\\s*|\\s+))"),
        QRegularExpression::CaseInsensitiveOption);
    return kDiscPrefixRx.match(trimmed).hasMatch();
}

int extractFilenameTrackNumber(const QString &baseName)
{
    const QString trimmed = baseName.trimmed();
    if (trimmed.isEmpty())
        return 0;

    // Match "CD1 - 03 - ...", "Disc 2 - 05 ...", "1-03 - ...", "03 - ...", "[03] ..."
    static const QRegularExpression kExtractTrackRx(
        QStringLiteral("^(?:(?:cd|disc|disk)\\s*\\d{1,2}\\s*[-._\\s]+)?(?:\\[|\\()?(?:\\d{1,2}[-.])?(\\d{1,2})(?:\\]|\\))?(?:\\s*[-._)]\\s*|\\s+)\\S+"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kExtractTrackRx.match(trimmed);
    if (!m.hasMatch())
        return 0;
    bool ok = false;
    const int n = m.captured(1).toInt(&ok);
    return (ok && n > 0) ? n : 0;
}

} // namespace

bool AudioAlbumAuditor::isJunkTagValue(const QString &value)
{
    const QString cleaned = value.trimmed().toLower();
    if (cleaned.isEmpty())
        return true;

    static const QSet<QString> kJunkExact = {
        QStringLiteral("unknown"), QStringLiteral("unknown artist"), QStringLiteral("unknown album"),
        QStringLiteral("unknown title"), QStringLiteral("sconosciuto"), QStringLiteral("artista sconosciuto"),
        QStringLiteral("album sconosciuto"), QStringLiteral("untitled"), QStringLiteral("senza titolo"),
        QStringLiteral("track"), QStringLiteral("traccia"), QStringLiteral("audio"),
        QStringLiteral("song"), QStringLiteral("n/a"), QStringLiteral("na"),
        QStringLiteral("none"), QStringLiteral("null"), QStringLiteral("-"),
        QStringLiteral("--"), QStringLiteral("va"), QStringLiteral("artist"),
        QStringLiteral("album"), QStringLiteral("other")
    };
    if (kJunkExact.contains(cleaned))
        return true;

    static const QRegularExpression kJunkPattern(
        QStringLiteral("^(?:track|traccia|audio|song|brano|file)\\s*[-_#]?\\s*\\d{1,3}$"));
    return kJunkPattern.match(cleaned).hasMatch();
}

bool AudioAlbumAuditor::isValidReleaseYear(const QString &yearStr)
{
    const QString y = extractFourDigitYear(yearStr);
    if (y.isEmpty())
        return false;
    bool ok = false;
    const int num = y.toInt(&ok);
    return ok && num >= 1900 && num <= 2100;
}

QString AudioAlbumAuditor::extractBaseArtist(const QString &artist)
{
    QString s = artist.trimmed();
    if (s.isEmpty())
        return QString();

    // Strip featuring / guest clauses without splitting legitimate band names containing '&'
    // (e.g. "Simon & Garfunkel", "Earth, Wind & Fire") unless preceded by feat./ft./with/vs.
    static const QRegularExpression kGuestRx(
        QStringLiteral("\\s*(?:\\(|\\[)?\\b(?:feat\\.?|ft\\.?|featuring|with|vs\\.?|pres\\.?|presents)\\b.*$"),
        QRegularExpression::CaseInsensitiveOption);
    s.remove(kGuestRx);

    // Strip trailing "(feat. ...)" already handled; normalize internal whitespace and case.
    s = s.simplified().toLower();
    return s;
}

bool AudioAlbumAuditor::filenameHasTrackNumber(const QString &baseName)
{
    const QString trimmed = baseName.trimmed();
    if (trimmed.isEmpty())
        return false;

    // Accept "01 - Title", "01. Title", "01 Title", "1-01 - Title", "CD1 - 01 - Title", "Disc 1 - 01. Title", "[01] Title"
    static const QRegularExpression kTrackPrefixRx(
        QStringLiteral("^(?:(?:cd|disc|disk)\\s*\\d{1,2}\\s*[-._\\s]+)?(?:\\[|\\()?\\d{1,2}(?:[-.]\\d{1,2})?(?:\\]|\\))?(?:\\s*[-._)]\\s*|\\s+)\\S+"),
        QRegularExpression::CaseInsensitiveOption);
    return kTrackPrefixRx.match(trimmed).hasMatch();
}

bool AudioAlbumAuditor::isGenericFilename(const QString &baseName)
{
    const QString cleaned = baseName.trimmed().toLower();
    if (cleaned.isEmpty())
        return true;

    static const QRegularExpression kGenericRx(
        QStringLiteral("^(?:(?:track|traccia|audio|song|brano|file|untitled|senza\\s+titolo|new\\s+recording)\\s*[-_#]?\\s*\\d*|\\d{1,3})$"));
    return kGenericRx.match(cleaned).hasMatch();
}

bool AudioAlbumAuditor::isCleanFolderName(const QString &folderName)
{
    const QString cleaned = folderName.trimmed();
    if (cleaned.isEmpty())
        return false;

    const QString lower = cleaned.toLower();
    static const QSet<QString> kGenericFolders = {
        QStringLiteral("music"), QStringLiteral("musica"), QStringLiteral("downloads"),
        QStringLiteral("download"), QStringLiteral("scaricati"), QStringLiteral("desktop"),
        QStringLiteral("new folder"), QStringLiteral("nuova cartella"), QStringLiteral("unknown"),
        QStringLiteral("unknown album"), QStringLiteral("unknown artist"), QStringLiteral("temp"),
        QStringLiteral("tmp"), QStringLiteral("misc"), QStringLiteral("varie"),
        QStringLiteral("audio"), QStringLiteral("mp3"), QStringLiteral("flac")
    };
    if (kGenericFolders.contains(lower))
        return false;

    static const QRegularExpression kJunkFolderRx(
        QStringLiteral("(?:www\\.|http://|https://|\\.com\\b|\\.net\\b|\\.org\\b|mp3juices|flac-download|torrent|rip\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    if (kJunkFolderRx.match(cleaned).hasMatch())
        return false;

    return true;
}

QStringList AudioAlbumAuditor::findExtraFilesInFolder(const QString &dirPath, QString *outFolderCoverPath)
{
    if (outFolderCoverPath)
        outFolderCoverPath->clear();

    if (dirPath.isEmpty())
        return {};

    QDir dir(dirPath);
    if (!dir.exists())
        return {};

    QStringList extras;
    const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &fi : entries) {
        const QString name = fi.fileName();
        const QString lower = name.toLower();
        const QString ext = fi.suffix().toLower();

        if (isAudioExtension(ext))
            continue;

        if (isStandardCoverFile(lower)) {
            if (outFolderCoverPath && outFolderCoverPath->isEmpty()) {
                QImageReader reader(fi.absoluteFilePath());
                if (reader.canRead() && !reader.format().isEmpty())
                    *outFolderCoverPath = fi.absoluteFilePath();
            }
            continue;
        }

        // Ignore hidden OS/desktop metadata clutter
        if (lower == QStringLiteral(".ds_store") || lower == QStringLiteral("thumbs.db")
            || lower == QStringLiteral("desktop.ini")) {
            continue;
        }

        extras.append(name);
    }

    // Fallback: check common artwork subfolders (Artwork/, Covers/, Scans/) for a front cover image
    if (outFolderCoverPath && outFolderCoverPath->isEmpty()) {
        static const QSet<QString> kArtSubdirs = {
            QStringLiteral("artwork"), QStringLiteral("artworks"), QStringLiteral("art"),
            QStringLiteral("covers"), QStringLiteral("cover"), QStringLiteral("scans"),
            QStringLiteral("scan"), QStringLiteral("booklet")
        };
        const QFileInfoList subDirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
        QString bestSubCover;
        int bestSubScore = -100;
        for (const QFileInfo &sd : subDirs) {
            if (!kArtSubdirs.contains(sd.fileName().toLower())) continue;
            const QDir sub(sd.absoluteFilePath());
            const QFileInfoList subImgs = sub.entryInfoList(
                {QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.png"), QStringLiteral("*.webp")},
                QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::IgnoreCase);
            for (const QFileInfo &imgFi : subImgs) {
                QImageReader reader(imgFi.absoluteFilePath());
                if (!reader.canRead() || reader.format().isEmpty()) continue;
                const QString stem = imgFi.completeBaseName().toLower();
                int score = 10;
                if (stem == QLatin1String("cover") || stem == QLatin1String("front") || stem == QLatin1String("folder")) {
                    score = 100;
                } else if (stem.contains(QLatin1String("front")) || stem.contains(QLatin1String("cover"))) {
                    score = 60;
                } else if (stem.contains(QLatin1String("back")) || stem.contains(QLatin1String("inlay"))
                           || stem.contains(QLatin1String("side")) || stem.contains(QLatin1String("disc"))) {
                    score = -10;
                }
                if (score > bestSubScore) {
                    bestSubScore = score;
                    bestSubCover = imgFi.absoluteFilePath();
                }
            }
        }
        if (!bestSubCover.isEmpty()) {
            *outFolderCoverPath = bestSubCover;
        }
    }

    return extras;
}

AudioAlbumAuditor::AuditReport AudioAlbumAuditor::audit(const QList<TrackInput> &tracks)
{
    return audit(tracks, AuditOptions{});
}

AudioAlbumAuditor::AuditReport AudioAlbumAuditor::audit(const QList<TrackInput> &tracks,
                                                      const AuditOptions &options)
{
    AuditReport report;
    report.totalTracks = tracks.size();
    if (tracks.isEmpty())
        return report;

    QString albumDir = options.albumFolderPath;
    if (albumDir.isEmpty()) {
        for (const TrackInput &t : tracks) {
            if (!t.filePath.isEmpty()) {
                albumDir = QFileInfo(t.filePath).absolutePath();
                break;
            }
        }
    }

    // 1. Scan directory for folder cover, extra files, and CUE sheets
    if (!albumDir.isEmpty()) {
        QString detectedCover;
        report.extraFiles = findExtraFilesInFolder(albumDir, options.checkFolderCover ? &detectedCover : nullptr);
        if (options.checkFolderCover && !detectedCover.isEmpty()) {
            report.hasFolderCover = true;
            report.folderCoverPath = detectedCover;
        }

        if (options.checkCueSheets && tracks.size() == 1) {
            QDir dir(albumDir);
            const QFileInfoList cues = dir.entryInfoList(
                QStringList{QStringLiteral("*.cue"), QStringLiteral("*.CUE")},
                QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
            report.cueCount = cues.size();
            report.hasCueSheet = !cues.isEmpty();

            const QString firstAudio = tracks.first().filePath;
            for (const QFileInfo &cueFi : cues) {
                const CueValidationResult cueRes = AudioProcessor::validateCueSheet(cueFi.absoluteFilePath(), firstAudio);
                if (!cueRes.valid)
                    report.cueValid = false;
                if (cueRes.needsArtistSupervision)
                    report.needsArtistSupervision = true;
                for (const QString &w : cueRes.warnings)
                    report.cueWarnings.append(QStringLiteral("%1: %2").arg(cueFi.fileName(), w));
            }
        }
    }

    // 2. Collect per-track statistics
    QMap<QString, int> rawArtistCounts, baseArtistCounts, albumArtistCounts, albumCounts, genreCounts, yearCounts;
    QMap<QString, QString> rawArtistDisplay, baseArtistDisplay, albumArtistDisplay, albumDisplay, genreDisplay;
    QSet<int> distinctDiscs;
    QSet<QPair<int, int>> seenDiscTracks;
    bool duplicateTrackNum = false;
    int anyCompilationFlagCount = 0;
    int variousAlbumArtistCount = 0;
    int invalidYearCount = 0;

    const bool isAlbumLike = options.treatAsAlbum && (tracks.size() >= 2);

    QStringList missingTitleSamples;
    QStringList missingArtistSamples;
    QStringList missingAlbumSamples;
    QStringList missingTrackNumSamples;
    QSet<int> duplicateTrackNumsSet;
    QStringList titleMismatchSamples;
    QStringList trackNumMismatchSamples;
    QStringList missingDiscPrefixSamples;

    auto formatSampleList = [](const QStringList &items, int maxInline = 3) -> QString {
        if (items.isEmpty()) return {};
        if (items.size() <= maxInline) {
            return QStringLiteral(": ") + items.join(QStringLiteral(", "));
        }
        return QStringLiteral(": ")
            + items.mid(0, maxInline).join(QStringLiteral(", "))
            + QStringLiteral(" (+%1 more)").arg(items.size() - maxInline);
    };

    for (const TrackInput &t : tracks) {
        const AudioMetadata &m = t.metadata;
        const QString title = m.title.trimmed();
        const QString artist = m.artist.trimmed();
        const QString albumArtist = m.albumArtist.trimmed();
        const QString album = m.album.trimmed();
        const QString genre = m.genre.trimmed();
        const QString yearRaw = !m.year.trimmed().isEmpty() ? m.year.trimmed() : m.date.trimmed();
        const QString disc = m.discNumber.trimmed();
        const QString effectiveFileName = !t.fileName.isEmpty()
            ? t.fileName
            : QFileInfo(t.filePath).fileName();

        const bool titleJunk = isJunkTagValue(title);
        const bool artistJunk = isJunkTagValue(artist);
        const bool albumJunk = isJunkTagValue(album);

        if (titleJunk) {
            ++report.tracksWithMissingTitle;
            missingTitleSamples.append(QStringLiteral("'%1'").arg(effectiveFileName));
            if (!title.isEmpty())
                ++report.tracksWithJunkTags;
        }
        if (artistJunk) {
            ++report.tracksWithMissingArtist;
            missingArtistSamples.append(QStringLiteral("'%1'").arg(effectiveFileName));
            if (!artist.isEmpty())
                ++report.tracksWithJunkTags;
        } else {
            const QString rawKey = artist.toLower();
            rawArtistCounts[rawKey] += 1;
            rawArtistDisplay.insert(rawKey, artist);

            const QString baseKey = extractBaseArtist(artist);
            if (!baseKey.isEmpty()) {
                baseArtistCounts[baseKey] += 1;
                if (!baseArtistDisplay.contains(baseKey))
                    baseArtistDisplay.insert(baseKey, artist);
            }
        }

        if (albumJunk) {
            if (isAlbumLike) {
                ++report.tracksWithMissingAlbum;
                missingAlbumSamples.append(QStringLiteral("'%1'").arg(effectiveFileName));
            }
            if (!album.isEmpty())
                ++report.tracksWithJunkTags;
        } else {
            const QString albKey = album.toLower();
            albumCounts[albKey] += 1;
            albumDisplay.insert(albKey, album);
        }

        if (!albumArtist.isEmpty() && !isJunkTagValue(albumArtist)) {
            const QString aaKey = albumArtist.toLower();
            albumArtistCounts[aaKey] += 1;
            albumArtistDisplay.insert(aaKey, albumArtist);
            if (aaKey == QStringLiteral("various artists")
                || aaKey == QStringLiteral("artisti vari")
                || aaKey == QStringLiteral("va")) {
                ++variousAlbumArtistCount;
            }
        }

        if (m.isCompilation)
            ++anyCompilationFlagCount;

        if (!genre.isEmpty() && !isJunkTagValue(genre)) {
            const QString gKey = genre.toLower();
            genreCounts[gKey] += 1;
            genreDisplay.insert(gKey, genre);
        }

        if (!yearRaw.isEmpty()) {
            const QString y4 = extractFourDigitYear(yearRaw);
            if (isValidReleaseYear(y4))
                yearCounts[y4] += 1;
            else
                ++invalidYearCount;
        }

        // Disc number normalization ("1", "01", "1/2" -> 1)
        int parsedDiscNum = 1;
        if (!disc.isEmpty()) {
            const QString discClean = disc.section(QLatin1Char('/'), 0, 0).trimmed();
            bool dOk = false;
            const int dNum = discClean.toInt(&dOk);
            if (dOk && dNum > 0) {
                parsedDiscNum = dNum;
                distinctDiscs.insert(dNum);
            }
        }

        // Track number validation (accepts "1", "01", "1/12"), checking duplicates per (disc, track)
        int parsedTrackNum = 0;
        const QString tnClean = m.trackNumber.trimmed().section(QLatin1Char('/'), 0, 0).trimmed();
        if (!tnClean.isEmpty()) {
            bool ok = false;
            const int num = tnClean.toInt(&ok);
            if (ok && num > 0)
                parsedTrackNum = num;
        }
        if (parsedTrackNum <= 0) {
            if (isAlbumLike) {
                ++report.tracksWithMissingTrackNum;
                missingTrackNumSamples.append(QStringLiteral("'%1'").arg(effectiveFileName));
            }
        } else {
            const QPair<int, int> dtKey(parsedDiscNum, parsedTrackNum);
            if (seenDiscTracks.contains(dtKey)) {
                duplicateTrackNum = true;
                duplicateTrackNumsSet.insert(parsedTrackNum);
            }
            seenDiscTracks.insert(dtKey);
        }

        if (!titleJunk && !artistJunk && (!isAlbumLike || (!albumJunk && parsedTrackNum > 0)))
            ++report.tracksWithCompleteTags;

        // Cover count
        const bool hasTrackCover = t.hasCover || m.hasEmbeddedCover;
        if (hasTrackCover)
            ++report.tracksWithEmbeddedCover;
        if (hasTrackCover || report.hasFolderCover)
            ++report.coversOkCount;

        // Filename check
        const QString baseName = QFileInfo(effectiveFileName).completeBaseName();
        const bool genericName = isGenericFilename(baseName);
        const bool missingTnPrefix = isAlbumLike && !filenameHasTrackNumber(baseName);
        const bool titleMismatch = !titleJunk && !genericName && !titlesCoherent(baseName, title, artist);
        const int fileTrackNum = (!genericName && !missingTnPrefix) ? extractFilenameTrackNumber(baseName) : 0;
        const bool trackNumMismatch = isAlbumLike && parsedTrackNum > 0 && fileTrackNum > 0 && (fileTrackNum != parsedTrackNum);

        if (genericName)
            report.hasGenericFilenames = true;
        if (missingTnPrefix)
            report.hasMissingTrackNumInFilename = true;
        if (titleMismatch) {
            report.hasFilenameTitleMismatch = true;
            ++report.tracksWithFilenameMismatch;
            const QString tnTag = parsedTrackNum > 0
                ? QStringLiteral("#%1 ").arg(parsedTrackNum, 2, 10, QLatin1Char('0'))
                : QString();
            titleMismatchSamples.append(
                QStringLiteral("%1'%2' ≠ '%3'").arg(tnTag, effectiveFileName, title));
        }
        if (trackNumMismatch) {
            report.hasFilenameTrackNumMismatch = true;
            ++report.tracksWithFilenameTrackNumMismatch;
            trackNumMismatchSamples.append(
                QStringLiteral("'%1' (tag #%2)").arg(effectiveFileName).arg(parsedTrackNum, 2, 10, QLatin1Char('0')));
        }
        if (!genericName && !missingTnPrefix && !titleMismatch && !trackNumMismatch)
            ++report.filesOkCount;
    }

    // 3. Dominant metadata resolution
    report.dominantArtist = mostFrequentValue(rawArtistCounts, rawArtistDisplay);
    report.dominantBaseArtist = mostFrequentValue(baseArtistCounts, baseArtistDisplay);
    report.dominantAlbumArtist = mostFrequentValue(albumArtistCounts, albumArtistDisplay);
    report.dominantAlbum = mostFrequentValue(albumCounts, albumDisplay);
    report.dominantGenre = mostFrequentValue(genreCounts, genreDisplay);

    int bestYearCount = 0;
    for (auto it = yearCounts.cbegin(); it != yearCounts.cend(); ++it) {
        if (it.value() > bestYearCount) {
            bestYearCount = it.value();
            report.dominantYear = it.key();
        }
    }

    report.hasMixedAlbumArtists = (albumArtistCounts.size() >= 2);
    report.hasMixedAlbums = (albumCounts.size() >= 2);
    report.hasMixedDiscs = (distinctDiscs.size() >= 2);

    // 4. Artist Mode, Outlier, and Compilation Classification
    const int n = tracks.size();
    const int distinctBaseCount = baseArtistCounts.size();
    int dominantBaseCount = 0;
    for (auto it = baseArtistCounts.cbegin(); it != baseArtistCounts.cend(); ++it)
        dominantBaseCount = qMax(dominantBaseCount, it.value());

    if (distinctBaseCount <= 1) {
        report.artistMode = ArtistMode::SingleArtist;
        report.isCompilation = false;
        // Catch false TCMP=1 or "Various Artists" on single-artist releases (e.g. ABBA Collection Vol. 2)
        if (anyCompilationFlagCount > 0 || variousAlbumArtistCount > 0) {
            report.hasFalseCompilationFlag = true;
            report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
            report.tagNotes.append(
                QCoreApplication::translate("AudioAlbumAuditor", "Single artist marked as Compilation (TCMP=1) — clear compilation flag"));
        }
    } else if (n >= 3 && dominantBaseCount >= n - 1) {
        // Exactly 1 stray/mistagged artist track out of >= 3 tracks
        report.artistMode = ArtistMode::SingleArtist;
        report.isCompilation = false;
        report.hasOutlierArtist = true;
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        QString outlierDetail;
        const QString domBaseKey = extractBaseArtist(report.dominantBaseArtist);
        for (const TrackInput &t : tracks) {
            const QString art = t.metadata.artist.trimmed();
            if (!isJunkTagValue(art) && extractBaseArtist(art) != domBaseKey) {
                const QString eff = !t.fileName.isEmpty() ? t.fileName : QFileInfo(t.filePath).fileName();
                outlierDetail = QCoreApplication::translate("AudioAlbumAuditor", " — '%1' has '%2'").arg(eff, art);
                break;
            }
        }
        report.tagNotes.append(
            QCoreApplication::translate("AudioAlbumAuditor", "Outlier artist on 1 track (expected %1%2)").arg(report.dominantBaseArtist, outlierDetail));
    } else if (distinctBaseCount <= 3 || (n >= 4 && dominantBaseCount * 10 >= n * 6)) {
        // 2-3 artists or a primary artist with >=60% tracks (e.g. Dire Straits & Mark Knopfler, Session w/ guests)
        if (albumArtistCounts.size() == 1 && variousAlbumArtistCount == 0 && anyCompilationFlagCount == 0) {
            report.artistMode = ArtistMode::SessionOrCollection;
            report.isCompilation = false;
        } else if (anyCompilationFlagCount == n && variousAlbumArtistCount == n) {
            // Explicitly confirmed by the user as a Various Artists compilation (TCMP=1 on all tracks)
            report.artistMode = ArtistMode::Compilation;
            report.isCompilation = true;
        } else {
            report.artistMode = ArtistMode::NeedsSupervision;
            report.isCompilation = false;
            report.needsArtistSupervision = true;
            report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
            report.tagNotes.append(
                QCoreApplication::translate("AudioAlbumAuditor", "Mixed related artists (%1) — verify if Collection/Session or Compilation")
                    .arg(distinctBaseCount));
        }
    } else {
        // >= 4 distinct artists without a dominant >=60% artist -> True Compilation
        report.artistMode = ArtistMode::Compilation;
        report.isCompilation = true;
        if (variousAlbumArtistCount == 0 && albumArtistCounts.isEmpty()) {
            report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
            report.tagNotes.append(
                QCoreApplication::translate("AudioAlbumAuditor", "Compilation without 'Various Artists' Album Artist"));
        }
    }

    // 5. Release Year Classification (Single-year errors vs Greatest Hits / Multi-year collections)
    int tracksWithValidYear = 0;
    for (auto it = yearCounts.cbegin(); it != yearCounts.cend(); ++it)
        tracksWithValidYear += it.value();

    if (tracksWithValidYear == 0 || invalidYearCount > 0) {
        report.hasYearIssue = true;
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        report.tagNotes.append(invalidYearCount > 0
                                   ? QCoreApplication::translate("AudioAlbumAuditor", "Invalid release year format on %1 track(s)").arg(invalidYearCount)
                                   : QCoreApplication::translate("AudioAlbumAuditor", "Missing release year"));
    } else if (tracksWithValidYear < n) {
        report.hasYearIssue = true;
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Missing year on %1 of %2 tracks").arg(n - tracksWithValidYear).arg(n));
    } else if (yearCounts.size() >= 2) {
        if (n >= 3 && bestYearCount >= n - 1) {
            // Only 1 track disagrees with the album year -> genuine tagging error
            report.hasYearIssue = true;
            report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
            QString yearDetail;
            for (const TrackInput &t : tracks) {
                const QString yRaw = !t.metadata.year.trimmed().isEmpty() ? t.metadata.year.trimmed() : t.metadata.date.trimmed();
                const QString y4 = extractFourDigitYear(yRaw);
                if (isValidReleaseYear(y4) && y4 != report.dominantYear) {
                    const QString eff = !t.fileName.isEmpty() ? t.fileName : QFileInfo(t.filePath).fileName();
                    yearDetail = QCoreApplication::translate("AudioAlbumAuditor", " — '%1' has %2").arg(eff, y4);
                    break;
                }
            }
            report.tagNotes.append(
                QCoreApplication::translate("AudioAlbumAuditor", "Inconsistent year on 1 track (expected %1%2)").arg(report.dominantYear, yearDetail));
        } else {
            // Multiple valid years spread across tracks -> Greatest Hits / Anthology / Compilation
            report.isGreatestHitsOrMultiYear = true;
            report.tagNotes.append(
                QCoreApplication::translate("AudioAlbumAuditor", "Multi-year release (%1 distinct years — Greatest Hits / Collection)")
                    .arg(yearCounts.size()));
        }
    }

    // 6. Track Numbers, Titles, Artists, Albums, CUE
    if (report.tracksWithMissingTitle > 0) {
        report.tagHealth = worstHealth(report.tagHealth,
                                       report.tracksWithMissingTitle == n ? Health::Critical : Health::Warning);
        report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Missing/junk title on %1/%2 tracks%3")
                                   .arg(report.tracksWithMissingTitle).arg(n)
                                   .arg(report.tracksWithMissingTitle < n ? formatSampleList(missingTitleSamples) : QString()));
    }
    if (report.tracksWithMissingArtist > 0) {
        report.tagHealth = worstHealth(report.tagHealth,
                                       report.tracksWithMissingArtist == n ? Health::Critical : Health::Warning);
        report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Missing/junk artist on %1/%2 tracks%3")
                                   .arg(report.tracksWithMissingArtist).arg(n)
                                   .arg(report.tracksWithMissingArtist < n ? formatSampleList(missingArtistSamples) : QString()));
    }
    if (isAlbumLike && report.tracksWithMissingAlbum > 0) {
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Missing/junk album name on %1/%2 tracks%3")
                                   .arg(report.tracksWithMissingAlbum).arg(n)
                                   .arg(report.tracksWithMissingAlbum < n ? formatSampleList(missingAlbumSamples) : QString()));
    }
    if (report.hasMixedAlbums) {
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Mixed album titles across tracks (%1)").arg(albumCounts.size()));
    }
    if (report.hasMixedAlbumArtists && !report.isCompilation) {
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Mixed Album Artist tags (%1)").arg(albumArtistCounts.size()));
    }
    if (isAlbumLike && (report.tracksWithMissingTrackNum > 0 || duplicateTrackNum)) {
        report.hasTrackNumIssue = true;
        report.hasDuplicateTrackNumbers = duplicateTrackNum;
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        if (duplicateTrackNum) {
            QList<int> sortedDups(duplicateTrackNumsSet.begin(), duplicateTrackNumsSet.end());
            std::sort(sortedDups.begin(), sortedDups.end());
            QStringList dupLabels;
            for (int tn : sortedDups) {
                dupLabels.append(QStringLiteral("#%1").arg(tn, 2, 10, QLatin1Char('0')));
            }
            report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Duplicate track numbers detected%1").arg(formatSampleList(dupLabels, 5)));
        } else {
            report.tagNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Missing track number on %1/%2 tracks%3")
                                       .arg(report.tracksWithMissingTrackNum).arg(n)
                                       .arg(report.tracksWithMissingTrackNum < n ? formatSampleList(missingTrackNumSamples) : QString()));
        }
    }
    if (report.hasCueSheet && (!report.cueValid || !report.cueWarnings.isEmpty())) {
        report.tagHealth = worstHealth(report.tagHealth, Health::Warning);
        for (const QString &w : report.cueWarnings)
            report.tagNotes.append(QStringLiteral("CUE: %1").arg(w));
    }

    // 7. Cover Health
    if (report.tracksWithEmbeddedCover == n) {
        report.coverHealth = Health::Good;
    } else if (report.tracksWithEmbeddedCover > 0 || report.hasFolderCover) {
        report.coverHealth = Health::Warning;
        if (report.hasFolderCover && report.tracksWithEmbeddedCover < n) {
            report.coverNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Folder cover found; embed into %1/%2 tracks")
                                         .arg(n - report.tracksWithEmbeddedCover).arg(n));
        } else {
            report.coverNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Missing embedded cover on %1/%2 tracks")
                                         .arg(n - report.tracksWithEmbeddedCover).arg(n));
        }
    } else {
        report.coverHealth = Health::Critical;
        report.coverNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "No embedded or folder cover art"));
    }

    // 8. Filename Health
    if (isAlbumLike && report.hasMixedDiscs) {
        // In a multi-disc album inside one folder, every track filename must carry a disc prefix (e.g. "CD3 - 03" or "3-03")
        // so tracks from different discs never collide or sort out of order.
        QSet<QString> distinctDirs;
        for (const TrackInput &t : tracks) {
            if (!t.filePath.isEmpty())
                distinctDirs.insert(QFileInfo(t.filePath).absolutePath());
        }
        if (distinctDirs.size() <= 1) {
            for (const TrackInput &t : tracks) {
                const QString effName = !t.fileName.isEmpty() ? t.fileName : QFileInfo(t.filePath).fileName();
                const QString stem = QFileInfo(effName).completeBaseName();
                if (!filenameHasDiscPrefix(stem)) {
                    report.hasMissingDiscPrefixInFilename = true;
                    ++report.tracksWithMissingDiscPrefix;
                    missingDiscPrefixSamples.append(QStringLiteral("'%1'").arg(effName));
                }
            }
        }
    }

    if (report.hasGenericFilenames) {
        report.fileHealth = (report.filesOkCount == 0) ? Health::Critical : Health::Warning;
        report.fileNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Generic/placeholder filenames detected"));
    }
    if (report.hasMissingTrackNumInFilename) {
        report.fileHealth = worstHealth(report.fileHealth, Health::Warning);
        report.fileNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Multi-track album files missing track number prefix"));
    }
    if (report.hasMissingDiscPrefixInFilename) {
        report.fileHealth = worstHealth(report.fileHealth, Health::Warning);
        report.fileNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Multi-disc album file(s) missing disc prefix on %1 track(s)%2")
                                    .arg(report.tracksWithMissingDiscPrefix)
                                    .arg(formatSampleList(missingDiscPrefixSamples)));
    }
    if (report.hasFilenameTitleMismatch) {
        report.fileHealth = worstHealth(report.fileHealth, Health::Warning);
        report.fileNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Filename differs from track title on %1 track(s)%2")
                                    .arg(report.tracksWithFilenameMismatch)
                                    .arg(formatSampleList(titleMismatchSamples)));
    }
    if (report.hasFilenameTrackNumMismatch) {
        report.fileHealth = worstHealth(report.fileHealth, Health::Warning);
        report.fileNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Filename track # differs from tag track # on %1 track(s)%2")
                                    .arg(report.tracksWithFilenameTrackNumMismatch)
                                    .arg(formatSampleList(trackNumMismatchSamples)));
    }

    // 9. Folder Health
    if (options.treatAsAlbum && !albumDir.isEmpty()) {
        const QString dirName = QFileInfo(albumDir).fileName();
        if (!isCleanFolderName(dirName)) {
            report.hasFolderStructureIssue = true;
            report.folderHealth = Health::Warning;
            report.folderNotes.append(QCoreApplication::translate("AudioAlbumAuditor", "Generic or noisy album folder name: '%1'").arg(dirName));
        } else if (isAlbumLike && !report.dominantAlbum.isEmpty() && !isJunkTagValue(report.dominantAlbum)) {
            // Verify folder name coherently matches at least one standard preset based on album tags
            const QString dirNorm = normalizeAlphaNum(dirName);
            const QString albNorm = normalizeAlphaNum(report.dominantAlbum);
            const QString yrNorm = normalizeAlphaNum(report.dominantYear);
            const QString artNorm = normalizeAlphaNum(!report.dominantAlbumArtist.isEmpty()
                                                          ? report.dominantAlbumArtist
                                                          : report.dominantArtist);

            QSet<QString> accepted;
            accepted.insert(albNorm);
            if (!yrNorm.isEmpty()) {
                accepted.insert(yrNorm + albNorm);
                accepted.insert(albNorm + yrNorm);
            }
            if (!artNorm.isEmpty()) {
                accepted.insert(artNorm + albNorm);
                if (!yrNorm.isEmpty()) {
                    accepted.insert(artNorm + yrNorm + albNorm);
                    accepted.insert(artNorm + albNorm + yrNorm);
                }
            }

            // Allow multi-disc subfolder names like "CD1", "Disc 2"
            static const QRegularExpression kDiscFolderRx(
                QStringLiteral("^(?:cd|disc|disk)\\s*\\d{1,2}$"), QRegularExpression::CaseInsensitiveOption);
            const bool isDiscSubfolder = kDiscFolderRx.match(dirName.trimmed()).hasMatch();

            if (!isDiscSubfolder && !accepted.contains(dirNorm)) {
                report.hasFolderStructureIssue = true;
                report.folderHealth = Health::Warning;
                report.folderNotes.append(
                    QCoreApplication::translate("AudioAlbumAuditor", "Folder name '%1' does not match album tags ('%2')")
                        .arg(dirName, report.dominantAlbum));
            }
        }
    }

    // 10. Overall Health & Combined Summary Notes
    report.overallHealth = worstHealth(
        worstHealth(report.tagHealth, report.coverHealth),
        worstHealth(report.fileHealth, report.folderHealth));

    report.summaryNotes << report.tagNotes << report.coverNotes << report.fileNotes << report.folderNotes;
    return report;
}
