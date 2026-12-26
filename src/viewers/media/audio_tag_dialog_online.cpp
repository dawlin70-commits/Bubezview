/**
 * @file audio_tag_dialog_online.cpp
 * @brief Online metadata lookup (MusicBrainz / Discogs / iTunes) and release picker for AudioTagDialog.
 */

#include "audio_tag_dialog.h"
#include "core/audio/audio_album_auditor.h"
#include "cover_selection_dialog.h"
#include "theme_manager.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QHash>
#include <QHBoxLayout>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {
/**
 * @brief Non-blocking sleep for respecting API rate limits (e.g. MusicBrainz 1 req/s).
 */
void waitNonBlockingMs(int ms, QObject *context)
{
    if (ms <= 0) return;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    if (context) {
        QObject::connect(context, &QObject::destroyed, &loop, &QEventLoop::quit);
    }
    timer.start(ms);
    loop.exec();
}


/**
 * @brief Computes a lightweight case-insensitive token overlap score between two strings.
 */
int computeTextMatchScore(const QString &candidate, const QString &reference)
{
    const QString c = candidate.trimmed().toLower();
    const QString r = reference.trimmed().toLower();
    if (c.isEmpty() || r.isEmpty()) return 0;
    if (c == r) return 40;
    if (c.contains(r) || r.contains(c)) return 25;

    int score = 0;
    const QStringList tokens = r.split(QRegularExpression(R"([\s\-_\(\)\[\]\.]+)"), Qt::SkipEmptyParts);
    for (const QString &tok : tokens) {
        if (tok.size() >= 3 && c.contains(tok)) {
            score += 8;
        }
    }
    return qMin(score, 24);
}

/**
 * @brief Strips technical/release noise (FLAC, MP3, 320kbps, Special Edition, etc.) from a folder name
 *        so MusicBrainz release queries match clean Artist / Album keywords.
 */
QString cleanFolderQueryHint(QString s)
{
    s.replace(QRegularExpression(QStringLiteral(R"(\[[^\]]*\])")), QStringLiteral(" "));
    s.replace(QRegularExpression(QStringLiteral(R"(\{[^\}]*\})")), QStringLiteral(" "));
    s.remove(QRegularExpression(
        QStringLiteral(R"(\b(?:flac|mp3|wav|ape|alac|aac|ogg|opus|dsd|sacd|hybrid|lossless|hi-?res|24\s*bit|16\s*bit|44\.?1\s*khz|48\s*khz|96\s*khz|320\s*kbps|256\s*kbps|192\s*kbps|128\s*kbps|vbr|cbr|special\s+edition|deluxe\s+edition|limited\s+edition|collector'?s?\s+edition|remaster(?:ed)?|retail|rip|eac|cd\s*\d+|disc\s*\d+|disk\s*\d+|and)\b)"),
        QRegularExpression::CaseInsensitiveOption));
    s.replace(QRegularExpression(QStringLiteral(R"([_\.\-]+)")), QStringLiteral(" "));
    return s.simplified();
}
/**
 * @brief Returns true only when an audit report contains tag gaps or inconsistencies that
 *        MusicBrainz can genuinely resolve, skipping pointless network calls when tagHealth
 *        is degraded solely by duplicate track numbers (duplicate files) or an invalid CUE sheet.
 */
bool needsMusicBrainzTagLookup(const AudioAlbumAuditor::AuditReport &rep)
{
    if (rep.tagHealth == AudioAlbumAuditor::Health::Good) return false;
    return rep.tracksWithMissingTitle > 0
        || rep.tracksWithMissingArtist > 0
        || rep.tracksWithMissingAlbum > 0
        || rep.tracksWithMissingTrackNum > 0
        || rep.hasDuplicateTrackNumbers
        || rep.tracksWithJunkTags > 0
        || rep.hasYearIssue
        || rep.hasOutlierArtist
        || rep.hasMixedAlbums
        || rep.hasMixedAlbumArtists
        || rep.hasFalseCompilationFlag;
}

} // namespace


void AudioTagDialog::onSearchOnlineTagsClicked()
{
    if (m_tracks.isEmpty()) return;

    const QDir albumDir = QFileInfo(m_tracks[0].filePath).dir();
    QString folderHint = albumDir.dirName();
    int localDiscHint = 0;
    static const QRegularExpression reDiscSubdir(R"(^(?:cd|disc|disk)\s*(\d+)$)", QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch discMatch = reDiscSubdir.match(folderHint.trimmed());
    if (discMatch.hasMatch()) {
        localDiscHint = discMatch.captured(1).toInt();
        QDir parentDir = albumDir;
        if (parentDir.cdUp() && !parentDir.dirName().isEmpty()) {
            folderHint = parentDir.dirName();
        }
    }

    const QString cleanFolderHint = cleanFolderQueryHint(folderHint);
    const QString effectiveFolderHint = cleanFolderHint.isEmpty() ? folderHint : cleanFolderHint;

    static const QRegularExpression reStripLocalPrefix(
        R"(^\s*(?:(?:cd|disc|disk)\s*\d+\s*[\.\-_]+\s*)?(?:\[\d{1,2}(?:-\d{1,2})?\]|\d{1,2}(?:-\d{1,2})?(?!\.\d{3}))\s*(?:[\.\-_]\s*|\s+))",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reGenericLocalTitle(
        R"(^(?:track|traccia|audio|song|untitled)\s*\d*$)", QRegularExpression::CaseInsensitiveOption);

    const int localCount = m_tracks.size();
    QStringList localCleanTitles;
    localCleanTitles.reserve(localCount);
    int nonGenericTitleCount = 0;
    bool hasSequentialNumbering = true;
    for (int i = 0; i < localCount; ++i) {
        QString cand;
        if (auto *ti = m_tableTracks->item(i, 1)) cand = ti->text().trimmed();
        const QString baseName = QFileInfo(m_tracks[i].filePath).completeBaseName();
        if (!reStripLocalPrefix.match(baseName).hasMatch()) {
            hasSequentialNumbering = false;
        }
        if (cand.isEmpty()) {
            cand = baseName;
            cand.remove(reStripLocalPrefix);
            cand.remove(QRegularExpression(QStringLiteral(R"(\s*\[[^\]]+\]\s*$)")));
            cand = cand.trimmed();
        }
        if (cand.size() >= 3 && !reGenericLocalTitle.match(cand).hasMatch()) {
            ++nonGenericTitleCount;
        }
        localCleanTitles.append(cand);
    }

    const QString albumArtist = effectiveAlbumArtist();
    const QString currentAlbum = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();

    const QString fpcalcExe = QStandardPaths::findExecutable(QStringLiteral("fpcalc"));
    if (!fpcalcExe.isEmpty()) {
        for (AudioTrackItem &t : m_tracks) {
            if (t.metadata.durationMs <= 0) {
                QProcess proc;
                proc.start(fpcalcExe, {QStringLiteral("-json"), t.filePath});
                if (proc.waitForFinished(3000) && proc.exitCode() == 0) {
                    const double sec = QJsonDocument::fromJson(proc.readAllStandardOutput()).object().value(QStringLiteral("duration")).toDouble();
                    if (sec > 0.0) t.metadata.durationMs = static_cast<qint64>(sec * 1000.0);
                }
            }
        }
    }

    int localDurationsAvailable = 0;
    for (const AudioTrackItem &t : m_tracks) {
        if (t.metadata.durationMs > 0) localDurationsAvailable++;
    }

    bool durationsLookCorrupted = false;
    if (localCount >= 3 && localDurationsAvailable == localCount && m_tracks[0].metadata.durationMs > 900000) {
        bool allIdentical = true;
        const qint64 refDur = m_tracks[0].metadata.durationMs;
        for (int i = 1; i < localCount; ++i) {
            if (std::abs(m_tracks[i].metadata.durationMs - refDur) > 100) {
                allIdentical = false;
                break;
            }
        }
        if (allIdentical) {
            durationsLookCorrupted = true;
            localDurationsAvailable = 0;
        }
    }

    QProgressDialog progress(tr("Level 1/4: Matching album by track durations (CD TOC)..."), tr("Cancel"), 0, 0, this);
    progress.setWindowModality(Qt::WindowModal);
    if (!m_headlessAutoBatch) {
        progress.show();
        qApp->processEvents();
    }

    const QString appVer = QCoreApplication::applicationVersion().isEmpty()
                               ? QStringLiteral("1.0")
                               : QCoreApplication::applicationVersion();
    const QByteArray userAgent = QStringLiteral("BubezView/%1 ( https://github.com/davide/bubezview )").arg(appVer).toUtf8();

    QNetworkAccessManager netMgr;
    QPointer<AudioTagDialog> selfGuard(this);
    bool madeNetworkCall = false;
    QString lastNetworkError;

    auto mbGet = [&](const QString &urlStr, QByteArray &outData, QString &outError) -> bool {
        if (madeNetworkCall) {
            waitNonBlockingMs(1100, this);
            if (!selfGuard || progress.wasCanceled()) return false;
        }
        madeNetworkCall = true;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (attempt > 0) {
                waitNonBlockingMs(1500 * attempt, this);
                if (!selfGuard || progress.wasCanceled()) return false;
            }
            QNetworkRequest req((QUrl(urlStr)));
            req.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
            req.setRawHeader("Accept", "application/json");
            req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
            // MusicBrainz can take 7-15s under load; 20s avoids premature timeouts
            req.setTransferTimeout(20000);

            QEventLoop loop;
            QNetworkReply *reply = netMgr.get(req);
            connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            connect(&progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
            connect(this, &QDialog::finished, reply, &QNetworkReply::abort);
            loop.exec();

            if (!selfGuard || progress.wasCanceled()) {
                reply->deleteLater();
                return false;
            }

            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QNetworkReply::NetworkError netErr = reply->error();
            if (netErr == QNetworkReply::NoError) {
                outData = reply->readAll();
                lastNetworkError.clear();
                reply->deleteLater();
                return true;
            }

            outError = reply->errorString();
            lastNetworkError = outError;
            reply->deleteLater();
            if ((status == 503 || status == 429 || netErr == QNetworkReply::TimeoutError) && attempt < 2) continue;
            return false;
        }
        return false;
    };

    struct TrackMapping {
        int discIndex = -1;
        int trackIndex = -1;
    };
    struct VerifiedRelease {
        QJsonObject releaseObj;
        QString mbid;
        int discIndex = 0;
        int totalDiscs = 1;
        int matchedCount = 0;
        int durationMatches = 0;
        int titleScore = 0;
        int trackDiff = 999;
        bool isMultiDiscCombined = false;
        bool usedTitleMap = false;
        QVector<TrackMapping> trackMap;
        QString label;
    };
    QList<VerifiedRelease> verifiedList;
    QSet<QString> seenReleaseIds;
    bool foundHighConfidence = false;

    auto evaluateReleaseObject = [&](const QJsonObject &relObj) {
        const QString mbid = relObj.value(QStringLiteral("id")).toString();
        const QJsonArray mediaArr = relObj.value(QStringLiteral("media")).toArray();
        if (mediaArr.isEmpty()) return;

        const QString relTitle = relObj.value(QStringLiteral("title")).toString();
        const QString relYear = relObj.value(QStringLiteral("date")).toString().left(4);
        QString relArtist;
        const QJsonArray ac = relObj.value(QStringLiteral("artist-credit")).toArray();
        if (!ac.isEmpty()) relArtist = ac.first().toObject().value(QStringLiteral("name")).toString();

        const QString refArtist = albumArtist.isEmpty() ? effectiveFolderHint : albumArtist;
        const QString refAlbum = currentAlbum.isEmpty() ? effectiveFolderHint : currentAlbum;

        // Helper: 1-to-1 greedy matching between local tracks and a pool of MusicBrainz (disc, trackIdx, obj)
        struct MbTrackRef {
            int discIdx = 0;
            int trackIdx = 0;
            QString title;
            qint64 lenMs = 0;
        };
        auto matchByTitleAndDuration = [&](const QVector<MbTrackRef> &pool,
                                           int &outDurOk,
                                           int &outTitleScore,
                                           int &outMatchedCount,
                                           QVector<TrackMapping> &outMap) {
            struct PairCand {
                int localIdx;
                int poolIdx;
                int score;
                bool durMatch;
                int txtScore;
            };
            QVector<PairCand> cands;
            cands.reserve(localCount * qMin(60, pool.size()));
            for (int i = 0; i < localCount; ++i) {
                const QString locLow = localCleanTitles[i].toLower();
                const qint64 locDur = m_tracks[i].metadata.durationMs;
                for (int p = 0; p < pool.size(); ++p) {
                    const MbTrackRef &mb = pool[p];
                    int txt = computeTextMatchScore(mb.title, localCleanTitles[i]);
                    if (!locLow.isEmpty() && mb.title.trimmed().toLower() == locLow) {
                        txt += 30;
                    }
                    const bool durMatch = (mb.lenMs > 0 && locDur > 0 && std::abs(mb.lenMs - locDur) <= 4500);
                    const bool durNear = (!durMatch && mb.lenMs > 0 && locDur > 0 && std::abs(mb.lenMs - locDur) <= 9000);
                    // When local files have real song titles, never pair two tracks with
                    // incompatible titles purely because their durations happen to match.
                    if (nonGenericTitleCount >= 2) {
                        if (txt < 16) continue;
                    } else {
                        if (txt < 20 && !durMatch) continue;
                    }
                    const int total = txt + (durMatch ? 35 : (durNear ? 12 : 0));
                    cands.append({i, p, total, durMatch, txt});
                }
            }
            std::sort(cands.begin(), cands.end(), [](const PairCand &a, const PairCand &b) {
                return a.score > b.score;
            });
            QVector<bool> usedLocal(localCount, false);
            QVector<bool> usedPool(pool.size(), false);
            outMap.fill(TrackMapping{}, localCount);
            outDurOk = 0;
            outTitleScore = 0;
            outMatchedCount = 0;
            for (const PairCand &pc : cands) {
                if (usedLocal[pc.localIdx] || usedPool[pc.poolIdx]) continue;
                usedLocal[pc.localIdx] = true;
                usedPool[pc.poolIdx] = true;
                outMap[pc.localIdx] = {pool[pc.poolIdx].discIdx, pool[pc.poolIdx].trackIdx};
                if (pc.durMatch) ++outDurOk;
                outTitleScore += pc.txtScore;
                ++outMatchedCount;
            }
        };

        // 1. Evaluate each individual disc d
        QVector<MbTrackRef> combinedPool;
        int totalAlbumTracks = 0;
        for (int d = 0; d < mediaArr.size(); ++d) {
            const QJsonArray mbTracks = mediaArr[d].toObject().value(QStringLiteral("tracks")).toArray();
            if (mbTracks.isEmpty()) continue;
            totalAlbumTracks += mbTracks.size();

            QVector<MbTrackRef> discPool;
            discPool.reserve(mbTracks.size());
            for (int j = 0; j < mbTracks.size(); ++j) {
                const QJsonObject tObj = mbTracks[j].toObject();
                MbTrackRef r{d, j, tObj.value(QStringLiteral("title")).toString(), tObj.value(QStringLiteral("length")).toInteger(0)};
                discPool.append(r);
                combinedPool.append(r);
            }

            const QString uniqueKey = QStringLiteral("%1#%2").arg(mbid).arg(d);
            if (seenReleaseIds.contains(uniqueKey)) continue;
            seenReleaseIds.insert(uniqueKey);

            // Positional score
            int posDurOk = 0;
            int posScore = 0;
            int posTitleMatched = 0;
            QVector<TrackMapping> posMap(localCount);
            const int compareN = qMin(localCount, mbTracks.size());
            for (int i = 0; i < compareN; ++i) {
                posMap[i] = {d, i};
                const MbTrackRef &mb = discPool[i];
                if (mb.lenMs > 0 && m_tracks[i].metadata.durationMs > 0 &&
                    std::abs(mb.lenMs - m_tracks[i].metadata.durationMs) <= 4500) {
                    posDurOk++;
                }
                const int pTxt = computeTextMatchScore(mb.title, localCleanTitles[i]);
                posScore += pTxt;
                if (pTxt >= 16) ++posTitleMatched;
            }

            // Order-independent title+duration score
            int mapDurOk = 0, mapScore = 0, mapMatched = 0;
            QVector<TrackMapping> titleMap;
            matchByTitleAndDuration(discPool, mapDurOk, mapScore, mapMatched, titleMap);

            const bool useTitleMap = (nonGenericTitleCount >= 2 && !hasSequentialNumbering && mapMatched > 0)
                                     || ((mapMatched >= qMax(1, compareN / 2)) && ((mapScore + mapDurOk * 35) > (posScore + posDurOk * 35)));
            const int durOk = useTitleMap ? mapDurOk : posDurOk;
            const int matchedCnt = useTitleMap ? mapMatched : (nonGenericTitleCount >= 2 ? posTitleMatched : posDurOk);
            int tScore = (useTitleMap ? mapScore : posScore)
                       + computeTextMatchScore(relArtist, refArtist)
                       + computeTextMatchScore(relTitle, refAlbum);

            VerifiedRelease vr;
            vr.releaseObj = relObj;
            vr.mbid = mbid;
            vr.discIndex = d;
            vr.totalDiscs = mediaArr.size();
            vr.matchedCount = matchedCnt;
            vr.durationMatches = durOk;
            vr.titleScore = tScore;
            vr.trackDiff = std::abs(mbTracks.size() - localCount);
            vr.usedTitleMap = useTitleMap;
            vr.trackMap = useTitleMap ? titleMap : posMap;
            vr.label = (nonGenericTitleCount >= 2)
                           ? QStringLiteral("%1 — %2 (%3) [CD %4/%5 • %6/%7 matched • %8 dur]")
                                 .arg(relArtist.isEmpty() ? tr("Unknown") : relArtist,
                                      relTitle,
                                      relYear.isEmpty() ? QStringLiteral("----") : relYear)
                                 .arg(d + 1).arg(mediaArr.size()).arg(matchedCnt).arg(localCount).arg(durOk)
                           : QStringLiteral("%1 — %2 (%3) [CD %4/%5 • %6/%7 durations OK]")
                                 .arg(relArtist.isEmpty() ? tr("Unknown") : relArtist,
                                      relTitle,
                                      relYear.isEmpty() ? QStringLiteral("----") : relYear)
                                 .arg(d + 1).arg(mediaArr.size()).arg(durOk).arg(localCount);
            verifiedList.append(vr);

            const bool titlesOkForAuto = (nonGenericTitleCount < 2) || (matchedCnt * 100 >= localCount * 80);
            if (vr.trackDiff == 0 && titlesOkForAuto && localDurationsAvailable > 0 && durOk * 100 >= localDurationsAvailable * 80) {
                foundHighConfidence = true;
            } else if (vr.trackDiff == 0 && titlesOkForAuto && localDurationsAvailable == 0 && tScore >= localCount * 20) {
                foundHighConfidence = true;
            }
        }

        // 2. For multi-CD releases when all tracks live in one folder (no Cd 1/Cd 2 hint),
        //    also evaluate matching across ALL discs combined by title + duration!
        if (mediaArr.size() >= 2 && localDiscHint == 0 &&
            (std::abs(totalAlbumTracks - localCount) <= 4 ||
             (totalAlbumTracks >= localCount && totalAlbumTracks <= qMax(localCount * 2, localCount + 20)))) {
            const QString multiKey = QStringLiteral("%1#ALL").arg(mbid);
            if (!seenReleaseIds.contains(multiKey)) {
                seenReleaseIds.insert(multiKey);
                int mapDurOk = 0, mapScore = 0, mapMatched = 0;
                QVector<TrackMapping> titleMap;
                matchByTitleAndDuration(combinedPool, mapDurOk, mapScore, mapMatched, titleMap);
                if (mapMatched >= qMax(2, localCount / 3)) {
                    const int tScore = mapScore
                                     + computeTextMatchScore(relArtist, refArtist)
                                     + computeTextMatchScore(relTitle, refAlbum);
                    VerifiedRelease vr;
                    vr.releaseObj = relObj;
                    vr.mbid = mbid;
                    vr.discIndex = 0;
                    vr.totalDiscs = mediaArr.size();
                    vr.matchedCount = mapMatched;
                    vr.durationMatches = mapDurOk;
                    vr.titleScore = tScore;
                    vr.trackDiff = std::abs(totalAlbumTracks - localCount);
                    vr.isMultiDiscCombined = true;
                    vr.usedTitleMap = true;
                    vr.trackMap = titleMap;
                    vr.label = QStringLiteral("%1 — %2 (%3) [%4 CDs • %5/%6 matched • %7 dur]")
                                   .arg(relArtist.isEmpty() ? tr("Unknown") : relArtist,
                                        relTitle,
                                        relYear.isEmpty() ? QStringLiteral("----") : relYear)
                                   .arg(mediaArr.size())
                                   .arg(mapMatched).arg(localCount).arg(mapDurOk);
                    verifiedList.append(vr);

                    if (mapMatched * 100 >= localCount * 80 &&
                        (localDurationsAvailable == 0 || mapDurOk * 100 >= localDurationsAvailable * 70)) {
                        foundHighConfidence = true;
                    }
                }
            }
        }
    };

    auto probeReleaseById = [&](const QString &mbid) {
        if (mbid.isEmpty() || progress.wasCanceled()) return;
        const QString detailsUrlStr = QStringLiteral("https://musicbrainz.org/ws/2/release/%1?inc=recordings+artist-credits+genres+tags&fmt=json").arg(mbid);
        QByteArray detailsData;
        QString errStr;
        if (mbGet(detailsUrlStr, detailsData, errStr)) {
            const QJsonDocument detailsDoc = QJsonDocument::fromJson(detailsData);
            if (detailsDoc.isObject()) evaluateReleaseObject(detailsDoc.object());
        }
    };

    // LEVEL 1: CD TOC Lookup directly from Track Durations (only reliable when files are sequentially ordered)
    if (localDurationsAvailable == localCount && localCount >= 2 && (hasSequentialNumbering || nonGenericTitleCount < 2)) {
        QStringList offsets;
        qint64 currentFrame = 150;
        for (const AudioTrackItem &t : m_tracks) {
            offsets << QString::number(currentFrame);
            currentFrame += qMax<qint64>(1, qRound64(static_cast<double>(t.metadata.durationMs) * 75.0 / 1000.0));
        }
        const QString tocParam = QStringLiteral("1+%1+%2+%3").arg(localCount).arg(currentFrame).arg(offsets.join(QLatin1Char('+')));
        const QString tocUrl = QStringLiteral("https://musicbrainz.org/ws/2/discid/-?toc=%1&inc=recordings+artist-credits+genres+tags&fmt=json").arg(tocParam);
        QByteArray tocData;
        QString tocErr;
        if (mbGet(tocUrl, tocData, tocErr)) {
            const QJsonArray tocReleases = QJsonDocument::fromJson(tocData).object().value(QStringLiteral("releases")).toArray();
            for (const QJsonValue &rv : tocReleases) evaluateReleaseObject(rv.toObject());
        }
    }

    // Helper to strip Lucene syntax characters (&, quotes, brackets) for clean MusicBrainz queries
    auto cleanLuceneTerm = [](QString s) -> QString {
        s.replace(QRegularExpression(QStringLiteral(R"(["&+\-!(){}\[\]^~*?:\\/])")), QStringLiteral(" "));
        return s.simplified();
    };

    // LEVEL 1.5: Direct Release Search when Album tag is already present
    // Handles acoustic/cover albums (e.g. "Brian May & Kerry Ellis - Acoustic By Candlelight")
    // without getting sidetracked by famous cover song titles in Level 2.
    if (!foundHighConfidence && !progress.wasCanceled() && !currentAlbum.isEmpty()) {
        progress.setLabelText(tr("Level 2/4: Searching MusicBrainz by album title..."));
        qApp->processEvents();

        // Strip noisy edition/remaster/disc suffixes (e.g. "(Deluxe Edition - Remaster)", "[Disc1]")
        // so MusicBrainz returns the full release family including multi-disc editions.
        QString baseAlbum = currentAlbum;
        static const QRegularExpression reEditionNoise(
            QStringLiteral(R"(\s*(?:\[[^\]]*(?:disc|cd|disk|flac|mp3|remaster|deluxe|edition|bonus|eac)[^\]]*\]|\([^)]*(?:disc|cd|disk|remaster|deluxe|expanded|special\s+edition|anniversary|bonus)[^)]*\)))"),
            QRegularExpression::CaseInsensitiveOption);
        baseAlbum.remove(reEditionNoise);
        const QString cleanAlbum = cleanLuceneTerm(baseAlbum.trimmed().isEmpty() ? currentAlbum : baseAlbum);
        const QString cleanArtist = cleanLuceneTerm(albumArtist);
        QString directQuery = QStringLiteral("release:\"%1\"").arg(cleanAlbum);
        if (!cleanArtist.isEmpty() && !(m_chkCompilation && m_chkCompilation->isChecked())) {
            // Use artist keywords without strict phrase quotes so "Kerry Ellis & Brian May"
            // matches "Brian May & Kerry Ellis" seamlessly.
            directQuery += QStringLiteral(" AND artist:(%1)").arg(cleanArtist);
        }

        auto runReleaseQuery = [&](const QString &q) -> QJsonArray {
            const QString url = QStringLiteral("https://musicbrainz.org/ws/2/release/?query=%1&fmt=json&limit=10")
                                    .arg(QString::fromUtf8(QUrl::toPercentEncoding(q)));
            QByteArray data;
            QString err;
            if (mbGet(url, data, err)) {
                return QJsonDocument::fromJson(data).object().value(QStringLiteral("releases")).toArray();
            }
            return QJsonArray();
        };

        QJsonArray directReleases = runReleaseQuery(directQuery);
        if (directReleases.isEmpty() && !cleanArtist.isEmpty() && !progress.wasCanceled()) {
            directReleases = runReleaseQuery(QStringLiteral("release:\"%1\"").arg(cleanAlbum));
        }

        if (!directReleases.isEmpty()) {
            struct DirectCandidate { QString mbid; int score = 0; };
            QList<DirectCandidate> directCandidates;
            for (const QJsonValue &val : directReleases) {
                const QJsonObject rel = val.toObject();
                const QString mbid = rel.value(QStringLiteral("id")).toString();
                if (mbid.isEmpty()) continue;
                int bestDiff = 999;
                const QJsonArray mediaArr = rel.value(QStringLiteral("media")).toArray();
                if (!mediaArr.isEmpty()) {
                    for (const QJsonValue &mv : mediaArr) {
                        bestDiff = qMin(bestDiff, std::abs(mv.toObject().value(QStringLiteral("track-count")).toInt() - localCount));
                    }
                } else {
                    bestDiff = std::abs(rel.value(QStringLiteral("track-count")).toInt() - localCount);
                }
                int sc = (bestDiff == 0) ? 80 : (bestDiff <= 2 ? 25 : -qMin(bestDiff * 4, 40));
                sc += computeTextMatchScore(rel.value(QStringLiteral("title")).toString(), currentAlbum);
                directCandidates.append({mbid, sc});
            }
            std::stable_sort(directCandidates.begin(), directCandidates.end(), [](const DirectCandidate &a, const DirectCandidate &b) {
                return a.score > b.score;
            });
            const int maxDirectProbes = qMin(3, directCandidates.size());
            for (int p = 0; p < maxDirectProbes && !foundHighConfidence && !progress.wasCanceled(); ++p) {
                probeReleaseById(directCandidates[p].mbid);
            }
        }
    }

    // LEVEL 2: Track Titles (from Tags or Filenames) + Duration Lookup (samples up to 2 distinctive tracks)
    if (!foundHighConfidence && !progress.wasCanceled()) {
        progress.setLabelText(tr("Level 2/4: Searching by track titles && durations..."));
        qApp->processEvents();

        struct TrackSeed { QString title; qint64 durMs = 0; };
        QVector<TrackSeed> seeds;
        for (int i = 0; i < localCount; ++i) {
            const QString &cand = localCleanTitles[i];
            if (cand.size() >= 4 && !reGenericLocalTitle.match(cand).hasMatch()) {
                seeds.append({cand, m_tracks[i].metadata.durationMs});
            }
        }
        std::stable_sort(seeds.begin(), seeds.end(), [](const TrackSeed &a, const TrackSeed &b) {
            return a.title.size() > b.title.size();
        });

        QStringList candidateMbids;
        QStringList priorityMbids;
        const int maxSeeds = qMin(2, seeds.size());
        for (int sIdx = 0; sIdx < maxSeeds && !foundHighConfidence && !progress.wasCanceled(); ++sIdx) {
            const QString escapedTitle = cleanLuceneTerm(seeds[sIdx].title);
            const qint64 seedDurMs = seeds[sIdx].durMs;
            QString recQuery = QStringLiteral("recording:\"%1\"").arg(escapedTitle);
            if (!albumArtist.isEmpty() && !(m_chkCompilation && m_chkCompilation->isChecked())) {
                const QString cleanArt = cleanLuceneTerm(albumArtist);
                if (!cleanArt.isEmpty()) {
                    recQuery += QStringLiteral(" AND artist:(%1)").arg(cleanArt);
                }
            }
            if (!durationsLookCorrupted && seedDurMs > 4000) {
                recQuery += QStringLiteral(" AND dur:[%1 TO %2]").arg(seedDurMs - 4000).arg(seedDurMs + 4000);
            }

            auto fetchRecordings = [&](const QString &q) -> QJsonArray {
                const QString recUrl = QStringLiteral("https://musicbrainz.org/ws/2/recording/?query=%1&fmt=json&limit=10")
                                           .arg(QString::fromUtf8(QUrl::toPercentEncoding(q)));
                QByteArray recData;
                QString recErr;
                if (mbGet(recUrl, recData, recErr)) {
                    return QJsonDocument::fromJson(recData).object().value(QStringLiteral("recordings")).toArray();
                }
                return QJsonArray();
            };

            QJsonArray recs = fetchRecordings(recQuery);
            if (recs.isEmpty() && !durationsLookCorrupted && seedDurMs > 4000 && !progress.wasCanceled()) {
                recs = fetchRecordings(QStringLiteral("recording:\"%1\"").arg(escapedTitle));
            }
            for (const QJsonValue &rv : recs) {
                const QJsonArray rels = rv.toObject().value(QStringLiteral("releases")).toArray();
                for (const QJsonValue &relVal : rels) {
                    const QJsonObject relObj = relVal.toObject();
                    const QString mbid = relObj.value(QStringLiteral("id")).toString();
                    if (mbid.isEmpty() || candidateMbids.contains(mbid) || priorityMbids.contains(mbid)) continue;
                    int totalMediaTracks = 0;
                    bool discCountMatches = false;
                    for (const QJsonValue &mv : relObj.value(QStringLiteral("media")).toArray()) {
                        const int tc = mv.toObject().value(QStringLiteral("track-count")).toInt();
                        totalMediaTracks += tc;
                        if (tc == localCount) discCountMatches = true;
                    }
                    const bool multiDiscMatches = (std::abs(totalMediaTracks - localCount) <= 3);
                    if (discCountMatches || multiDiscMatches) {
                        priorityMbids.append(mbid);
                    } else if (candidateMbids.size() < 6) {
                        candidateMbids.append(mbid);
                    }
                }
            }
        }
        QStringList finalProbes = m_headlessAutoBatch ? priorityMbids : (priorityMbids + candidateMbids);
        const int maxRecProbes = qMin(m_headlessAutoBatch ? 2 : 4, finalProbes.size());
        for (int k = 0; k < maxRecProbes && !foundHighConfidence && !progress.wasCanceled(); ++k) {
            probeReleaseById(finalProbes[k]);
        }
    }

    // LEVEL 3 & 4: Album Tags -> Cleaned Folder / Parent Folder Name
    if (!foundHighConfidence && !progress.wasCanceled()) {
        progress.hide();

        QString defaultQuery;
        if (m_chkCompilation && m_chkCompilation->isChecked() && !currentAlbum.isEmpty()) {
            defaultQuery = currentAlbum;
        } else if (!albumArtist.isEmpty() && !currentAlbum.isEmpty()) {
            defaultQuery = QString("%1 %2").arg(albumArtist, currentAlbum);
        } else {
            defaultQuery = effectiveFolderHint;
        }

        bool ok = false;
        QString query;
        if (m_headlessAutoBatch) {
            query = defaultQuery;
            ok = !query.trimmed().isEmpty();
        } else {
            query = FramelessDialog::getTextInput(
                this,
                tr("Search Tags Online"),
                tr("Automatic duration/title match needs a hint.\nEnter Artist and Album to search on MusicBrainz:"),
                defaultQuery,
                false,
                &ok
            );
        }

        if (ok && !query.trimmed().isEmpty()) {
            const QString cleanQuery = query.trimmed();
            if (!m_headlessAutoBatch) {
                progress.setLabelText(tr("Level 3/4: Searching MusicBrainz by album tags / folder..."));
                progress.show();
                qApp->processEvents();
            }

            const QString mbSearchUrl = QStringLiteral("https://musicbrainz.org/ws/2/release/?query=%1&fmt=json&limit=15")
                                            .arg(QString::fromUtf8(QUrl::toPercentEncoding(cleanQuery)));
            QByteArray searchData;
            QString errStr;
            if (mbGet(mbSearchUrl, searchData, errStr)) {
                const QJsonArray releases = QJsonDocument::fromJson(searchData).object().value(QStringLiteral("releases")).toArray();

                struct SearchCandidate { QString mbid; int preScore = 0; };
                QList<SearchCandidate> candidates;
                for (const QJsonValue &val : releases) {
                    const QJsonObject rel = val.toObject();
                    const QString mbid = rel.value(QStringLiteral("id")).toString();
                    if (mbid.isEmpty()) continue;

                    const QString title = rel.value(QStringLiteral("title")).toString();
                    const QString year = rel.value(QStringLiteral("date")).toString().left(4);
                    QString artist;
                    const QJsonArray ac = rel.value(QStringLiteral("artist-credit")).toArray();
                    if (!ac.isEmpty()) artist = ac.first().toObject().value(QStringLiteral("name")).toString();

                    int bestDiff = 999;
                    const QJsonArray mediaArr = rel.value(QStringLiteral("media")).toArray();
                    if (!mediaArr.isEmpty()) {
                        int totalMediaTracks = 0;
                        for (const QJsonValue &mv : mediaArr) {
                            const int tc = mv.toObject().value(QStringLiteral("track-count")).toInt();
                            totalMediaTracks += tc;
                            bestDiff = qMin(bestDiff, std::abs(tc - localCount));
                        }
                        bestDiff = qMin(bestDiff, std::abs(totalMediaTracks - localCount));
                    } else {
                        bestDiff = std::abs(rel.value(QStringLiteral("track-count")).toInt() - localCount);
                    }
                    // In headless batch Auto-Fix, skip releases whose track count diverges by > 2 tracks
                    // so folders containing unrelated bonus songs do not waste ~10s probing MusicBrainz.
                    if (m_headlessAutoBatch && bestDiff > 2) continue;

                    int score = (bestDiff == 0) ? 60 : (bestDiff <= 2 ? 20 : -qMin(bestDiff * 4, 40));
                    if (localDiscHint > 0 && mediaArr.size() >= localDiscHint) score += 20;
                    score += computeTextMatchScore(artist, albumArtist.isEmpty() ? folderHint : albumArtist);
                    score += computeTextMatchScore(title, currentAlbum.isEmpty() ? folderHint : currentAlbum);
                    if (!m_txtYear->text().trimmed().isEmpty() && year == m_txtYear->text().trimmed()) score += 15;

                    candidates.append({mbid, score});
                }

                std::stable_sort(candidates.begin(), candidates.end(), [](const SearchCandidate &a, const SearchCandidate &b) {
                    return a.preScore > b.preScore;
                });

                const int maxProbes = qMin(m_headlessAutoBatch ? 2 : 3, candidates.size());
                for (int p = 0; p < maxProbes && !foundHighConfidence && !progress.wasCanceled(); ++p) {
                    progress.setLabelText(tr("Level 4/4: Verifying track durations (%1/%2)...").arg(p + 1).arg(maxProbes));
                    qApp->processEvents();
                    probeReleaseById(candidates[p].mbid);
                }
            }
        }
    }

    const bool userCanceled = progress.wasCanceled();
    progress.reset();
    if (userCanceled) return;

    // Clean up verifiedList before presenting candidates:
    // 1. Remove inferior single-disc entries when the same release MBID has a better combined (#ALL) match.
    // 2. Remove junk candidates matching <25% of local tracks.
    // 3. Sort by matched tracks (when real titles exist), duration matches, title score, and track count diff.
    // 4. Keep only the highest-scoring pressing for duplicate (artist, album, year, discMode) entries.
    QHash<QString, int> bestCombinedByMbid;
    for (const VerifiedRelease &vr : verifiedList) {
        if (vr.isMultiDiscCombined && !vr.mbid.isEmpty()) {
            bestCombinedByMbid[vr.mbid] = qMax(bestCombinedByMbid.value(vr.mbid, 0), vr.matchedCount);
        }
    }
    verifiedList.erase(std::remove_if(verifiedList.begin(), verifiedList.end(), [&](const VerifiedRelease &vr) {
        if (!vr.isMultiDiscCombined && !vr.mbid.isEmpty() && bestCombinedByMbid.contains(vr.mbid)) {
            if (bestCombinedByMbid.value(vr.mbid) > vr.matchedCount) return true;
        }
        if (localCount > 0 && vr.matchedCount * 100 < localCount * 25) return true;
        return false;
    }), verifiedList.end());

    std::stable_sort(verifiedList.begin(), verifiedList.end(), [localDiscHint, nonGenericTitleCount](const VerifiedRelease &a, const VerifiedRelease &b) {
        if (nonGenericTitleCount >= 2 && a.matchedCount != b.matchedCount) {
            return a.matchedCount > b.matchedCount;
        }
        if (a.durationMatches != b.durationMatches) return a.durationMatches > b.durationMatches;
        if (a.titleScore != b.titleScore) return a.titleScore > b.titleScore;
        if (a.trackDiff != b.trackDiff) return a.trackDiff < b.trackDiff;
        if (localDiscHint > 0) {
            const bool aDiscOk = (a.discIndex + 1 == localDiscHint);
            const bool bDiscOk = (b.discIndex + 1 == localDiscHint);
            if (aDiscOk != bDiscOk) return aDiscOk;
        }
        return false;
    });

    {
        QSet<QString> seenPressingKeys;
        QList<VerifiedRelease> deduped;
        deduped.reserve(verifiedList.size());
        for (const VerifiedRelease &vr : verifiedList) {
            const QString rTitle = vr.releaseObj.value(QStringLiteral("title")).toString().trimmed().toLower();
            const QString rYear = vr.releaseObj.value(QStringLiteral("date")).toString().left(4);
            QString rArtist;
            const QJsonArray ac = vr.releaseObj.value(QStringLiteral("artist-credit")).toArray();
            if (!ac.isEmpty()) rArtist = ac.first().toObject().value(QStringLiteral("name")).toString().trimmed().toLower();
            const QString pKey = QStringLiteral("%1|%2|%3|%4")
                                     .arg(rArtist, rTitle, rYear,
                                          vr.isMultiDiscCombined ? QStringLiteral("ALL") : QString::number(vr.discIndex));
            if (seenPressingKeys.contains(pKey)) continue;
            seenPressingKeys.insert(pKey);
            deduped.append(vr);
        }
        verifiedList = std::move(deduped);
    }

    // Fallback helper for custom/fan-made compilations: lets the user confirm/edit the compilation
    // album name (pre-filled from the cleaned folder name), preserves existing track artists/titles,
    // queries MusicBrainz only for tracks missing an Artist, and marks the album as a Compilation.
    auto applyCustomCompilationFallback = [&]() {
        static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
        QString folderYear;
        const QRegularExpressionMatch ym = reYear.match(folderHint);
        if (ym.hasMatch()) folderYear = ym.captured(1);

        QString fallbackArtist = albumArtist;
        QString suggestedAlbum;
        {
            QString raw = folderHint;
            const int dashIdx = raw.indexOf(QStringLiteral(" - "));
            if (dashIdx > 0) {
                if (fallbackArtist.isEmpty()) fallbackArtist = cleanFolderQueryHint(raw.left(dashIdx));
                suggestedAlbum = cleanFolderQueryHint(raw.mid(dashIdx + 3));
            } else {
                suggestedAlbum = effectiveFolderHint;
            }
            if (!folderYear.isEmpty()) {
                suggestedAlbum.remove(QRegularExpression(QStringLiteral(R"(\b%1\b)").arg(folderYear)));
                suggestedAlbum = suggestedAlbum.simplified();
            }
            if (suggestedAlbum.isEmpty()) suggestedAlbum = currentAlbum;
        }

        QString fallbackAlbum = suggestedAlbum;
        if (!m_headlessAutoBatch) {
            bool albumOk = false;
            const QString enteredAlbum = FramelessDialog::getTextInput(
                this,
                tr("Custom Compilation Name"),
                tr("Enter the Album name to apply to all tracks in this compilation\n(suggested from the folder name):"),
                suggestedAlbum,
                false,
                &albumOk);
            if (!albumOk) return;
            if (!enteredAlbum.trimmed().isEmpty()) {
                fallbackAlbum = enteredAlbum.trimmed();
            }
        }

        // Preserve already-present per-track artists; only query MusicBrainz for tracks missing an artist
        QVector<QString> resolvedArtists(localCount);
        QVector<QString> resolvedYears(localCount);
        QHash<QString, int> artistFreq;
        int artistsResolvedOnline = 0;
        int needsArtistLookup = 0;
        for (int i = 0; i < localCount; ++i) {
            QString existingArt = (m_tableTracks->item(i, 2)) ? m_tableTracks->item(i, 2)->text().trimmed() : QString();
            if (existingArt.isEmpty()) existingArt = m_tracks[i].metadata.artist.trimmed();
            if (!existingArt.isEmpty()) {
                resolvedArtists[i] = existingArt;
                artistFreq[existingArt] += 1;
            } else {
                ++needsArtistLookup;
            }
        }

        if (needsArtistLookup > 0) {
            progress.reset();
            progress.setRange(0, needsArtistLookup);
            int step = 0;
            progress.setValue(0);
            progress.setLabelText(tr("Looking up per-track Artist && Year on MusicBrainz..."));
            progress.show();
            qApp->processEvents();

            for (int i = 0; i < localCount && !progress.wasCanceled(); ++i) {
                if (!resolvedArtists[i].isEmpty()) continue;
                progress.setValue(step++);
                progress.setLabelText(tr("Looking up track %1/%2: %3").arg(step).arg(needsArtistLookup).arg(localCleanTitles[i]));
                qApp->processEvents();

                const QString cleanT = cleanLuceneTerm(localCleanTitles[i]);
                if (cleanT.size() < 2) continue;

                QString qStr = QStringLiteral("recording:\"%1\"").arg(cleanT);
                const qint64 durMs = m_tracks[i].metadata.durationMs;
                if (!durationsLookCorrupted && durMs > 5000) {
                    qStr += QStringLiteral(" AND dur:[%1 TO %2]").arg(durMs - 5000).arg(durMs + 5000);
                }
                const QString url = QStringLiteral("https://musicbrainz.org/ws/2/recording/?query=%1&fmt=json&limit=5")
                                        .arg(QString::fromUtf8(QUrl::toPercentEncoding(qStr)));
                QByteArray data;
                QString err;
                QJsonArray recs;
                if (mbGet(url, data, err)) {
                    recs = QJsonDocument::fromJson(data).object().value(QStringLiteral("recordings")).toArray();
                }
                if (recs.isEmpty() && !durationsLookCorrupted && durMs > 5000 && !progress.wasCanceled()) {
                    const QString fallbackUrl = QStringLiteral("https://musicbrainz.org/ws/2/recording/?query=%1&fmt=json&limit=5")
                                                    .arg(QString::fromUtf8(QUrl::toPercentEncoding(QStringLiteral("recording:\"%1\"").arg(cleanT))));
                    if (mbGet(fallbackUrl, data, err)) {
                        recs = QJsonDocument::fromJson(data).object().value(QStringLiteral("recordings")).toArray();
                    }
                }

                // Pick the recording whose artist best matches folder/album hints (avoids random cover bands)
                int bestRecScore = -1;
                QString bestArt;
                QString bestYr;
                for (const QJsonValue &rv : recs) {
                    const QJsonObject ro = rv.toObject();
                    const QJsonArray ac = ro.value(QStringLiteral("artist-credit")).toArray();
                    if (ac.isEmpty()) continue;
                    const QString artName = ac.first().toObject().value(QStringLiteral("name")).toString().trimmed();
                    if (artName.isEmpty()) continue;
                    int sc = computeTextMatchScore(artName, effectiveFolderHint) * 3;
                    if (!fallbackArtist.isEmpty()) sc += computeTextMatchScore(artName, fallbackArtist) * 2;
                    const qint64 rLen = ro.value(QStringLiteral("length")).toInteger(0);
                    if (rLen > 0 && durMs > 0 && std::abs(rLen - durMs) <= 4500) sc += 25;
                    if (sc > bestRecScore) {
                        bestRecScore = sc;
                        bestArt = artName;
                        bestYr = ro.value(QStringLiteral("first-release-date")).toString().left(4);
                    }
                }
                if (!bestArt.isEmpty()) {
                    resolvedArtists[i] = bestArt;
                    resolvedYears[i] = bestYr;
                    artistFreq[bestArt] += 1;
                    ++artistsResolvedOnline;
                }
            }
            progress.reset();
        }

        // Derive Album Artist from resolved per-track artists when missing
        int totalKnownArtists = 0;
        for (auto it = artistFreq.cbegin(); it != artistFreq.cend(); ++it) totalKnownArtists += it.value();
        if (fallbackArtist.isEmpty() && !artistFreq.isEmpty()) {
            QList<QPair<int, QString>> sortedArts;
            for (auto it = artistFreq.cbegin(); it != artistFreq.cend(); ++it) {
                sortedArts.append({it.value(), it.key()});
            }
            std::sort(sortedArts.begin(), sortedArts.end(), [](const auto &a, const auto &b) {
                return a.first > b.first;
            });
            if (sortedArts.size() == 1) {
                fallbackArtist = sortedArts[0].second;
            } else if (sortedArts.size() == 2 && (sortedArts[0].first + sortedArts[1].first) * 100 >= totalKnownArtists * 75) {
                fallbackArtist = QStringLiteral("%1 & %2").arg(sortedArts[0].second, sortedArts[1].second);
            } else {
                fallbackArtist = QStringLiteral("Various Artists");
            }
        }

        m_isUpdatingUi = true;
        const bool multiArtist = (artistFreq.size() >= 2) ||
                                 (fallbackArtist.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) == 0);
        if (!fallbackArtist.isEmpty()) m_txtAlbumArtist->setText(fallbackArtist);
        if (!multiArtist && !fallbackArtist.isEmpty()) m_txtArtist->setText(fallbackArtist);
        m_txtArtist->setEnabled(!multiArtist);
        if (m_chkCompilation) m_chkCompilation->setChecked(true);
        if (!fallbackAlbum.isEmpty()) m_txtAlbum->setText(fallbackAlbum);
        if (!folderYear.isEmpty() && m_txtYear->text().trimmed().isEmpty()) m_txtYear->setText(folderYear);

        int titlesApplied = 0;
        for (int i = 0; i < m_tableTracks->rowCount() && i < localCount; ++i) {
            const QString numStr = QStringLiteral("%1").arg(i + 1, 2, 10, QChar('0'));
            if (m_tracks[i].metadata.trackNumber.trimmed().isEmpty()) {
                m_tracks[i].metadata.trackNumber = numStr;
                if (auto *it = m_tableTracks->item(i, 0)) it->setText(numStr);
            }
            if (!localCleanTitles[i].isEmpty()) {
                m_tracks[i].metadata.title = localCleanTitles[i];
                if (auto *it = m_tableTracks->item(i, 1)) { it->setText(localCleanTitles[i]); ++titlesApplied; }
            }
            const QString trackArt = !resolvedArtists[i].isEmpty() ? resolvedArtists[i] : fallbackArtist;
            if (!trackArt.isEmpty()) {
                m_tracks[i].metadata.artist = trackArt;
                if (auto *it = m_tableTracks->item(i, 2)) it->setText(trackArt);
            }
            if (!fallbackAlbum.isEmpty()) {
                m_tracks[i].metadata.album = fallbackAlbum;
                if (auto *it = m_tableTracks->item(i, 3)) it->setText(fallbackAlbum);
            }
            const QString existingYr = m_tableTracks->item(i, 4) ? m_tableTracks->item(i, 4)->text().trimmed() : QString();
            const QString trackYr = !existingYr.isEmpty() ? existingYr : (!folderYear.isEmpty() ? folderYear : resolvedYears[i]);
            if (!trackYr.isEmpty()) {
                m_tracks[i].metadata.year = trackYr;
                m_tracks[i].metadata.date = trackYr;
                if (auto *it = m_tableTracks->item(i, 4)) it->setText(trackYr);
            }
        }
        m_isUpdatingUi = false;

        if (!m_folderManuallyEdited) {
            syncDirectFolderNameFromPattern();
        }
        syncTrackEditorFromCurrentRow();
        updateLivePreviews();
        checkIfModified();

        if (!m_suppressOnlineSuccessPopup) {
            const QString msg = tr("Custom compilation tags populated!\n"
                                   "• Album Artist: %1\n"
                                   "• Album: %2\n"
                                   "• Track titles: %3 of %4\n"
                                   "• Per-track artists resolved online: %5\n\n"
                                   "Review the table and click 'Apply Changes' to write to disk.")
                                    .arg(fallbackArtist.isEmpty() ? tr("Unknown") : fallbackArtist,
                                         fallbackAlbum.isEmpty() ? tr("Unknown") : fallbackAlbum)
                                    .arg(titlesApplied).arg(localCount).arg(artistsResolvedOnline);
            FramelessDialog::showMessage(this, tr("Custom Compilation Ready"), msg, FramelessDialog::MessageSeverity::Info);
        }
    };

    if (verifiedList.isEmpty()) {
        if (!lastNetworkError.isEmpty()) {
            m_lastOnlineError = lastNetworkError;
            if (!m_headlessAutoBatch) {
                FramelessDialog::showMessage(
                    this,
                    tr("MusicBrainz Connection Issue"),
                    tr("Could not complete the MusicBrainz search because the server did not respond in time or returned a network error:\n\n%1\n\nPlease try again in a few moments.")
                        .arg(lastNetworkError),
                    FramelessDialog::MessageSeverity::Warning);
            }
        } else {
            // Wikipedia fallback when MusicBrainz has no matching release (e.g. rare Italian/live/bootleg albums):
            // try to recover missing release Year and Genre from Wikipedia's album article intro.
            const QString needYear = m_txtYear ? m_txtYear->text().trimmed() : QString();
            const QString needGenre = m_txtGenre ? m_txtGenre->text().trimmed() : QString();
            const QString wArtist = albumArtist;
            const QString wAlbum = !currentAlbum.isEmpty() ? currentAlbum : QFileInfo(m_tracks[0].filePath).dir().dirName();
            if ((needYear.isEmpty() || needGenre.isEmpty()) && !wAlbum.isEmpty()) {
                QString wikiYear, wikiGenre, wikiPageTitle;
                for (const QString &lang : {QStringLiteral("en"), QStringLiteral("it")}) {
                    if (!wikiYear.isEmpty()) break;
                    const QString q = QStringLiteral("%1 %2 album").arg(wArtist, wAlbum).trimmed();
                    const QUrl wUrl(QStringLiteral(
                        "https://%1.wikipedia.org/w/api.php?action=query&generator=search&gsrsearch=%2&gsrlimit=3"
                        "&prop=extracts&exintro=1&explaintext=1&exsentences=3&format=json")
                        .arg(lang, QString::fromUtf8(QUrl::toPercentEncoding(q))));
                    QByteArray wData;
                    QString wErr;
                    if (!mbGet(wUrl.toString(), wData, wErr)) continue;
                    const QJsonObject pages = QJsonDocument::fromJson(wData).object()
                                                 .value(QStringLiteral("query")).toObject()
                                                 .value(QStringLiteral("pages")).toObject();
                    const QString lowAlbum = wAlbum.toLower();
                    static const QRegularExpression reYr(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
                    for (auto it = pages.constBegin(); it != pages.constEnd(); ++it) {
                        const QJsonObject po = it.value().toObject();
                        const QString pTitle = po.value(QStringLiteral("title")).toString();
                        const QString ext = po.value(QStringLiteral("extract")).toString();
                        const QString lowExt = ext.toLower();
                        if (!lowExt.contains(QLatin1String("album")) &&
                            !lowExt.contains(QLatin1String("disco")) &&
                            !lowExt.contains(QLatin1String("ep"))) {
                            continue;
                        }
                        if (!pTitle.toLower().contains(lowAlbum) && !lowExt.contains(lowAlbum)) continue;
                        const auto ym = reYr.match(ext);
                        if (ym.hasMatch()) {
                            wikiYear = ym.captured(1);
                            wikiPageTitle = pTitle;
                            break;
                        }
                    }
                }
                if (!wikiYear.isEmpty() && selfGuard) {
                    m_isUpdatingUi = true;
                    if (needYear.isEmpty() && m_txtYear) {
                        m_txtYear->setText(wikiYear);
                        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
                            if (m_tracks[i].metadata.year.trimmed().isEmpty()) {
                                m_tracks[i].metadata.year = wikiYear;
                                m_tracks[i].metadata.date = wikiYear;
                                if (auto *it = m_tableTracks->item(i, 4)) it->setText(wikiYear);
                            }
                        }
                    }
                    m_isUpdatingUi = false;
                    updateLivePreviews();
                    checkIfModified();
                    if (!m_suppressOnlineSuccessPopup && !m_headlessAutoBatch) {
                        FramelessDialog::showMessage(
                            this,
                            tr("Wikipedia Fallback Match"),
                            tr("No matching release was found on MusicBrainz, but Wikipedia (\"%1\") provided release year %2.\n\nReview and click 'Apply Changes' to save.")
                                .arg(wikiPageTitle, wikiYear),
                            FramelessDialog::MessageSeverity::Info);
                    }
                    return;
                }
            }

            m_lastOnlineError = tr("No matching releases found on MusicBrainz");
            if (!m_headlessAutoBatch) {
                if (nonGenericTitleCount >= 2 &&
                    FramelessDialog::askConfirmation(
                        this,
                        tr("No Official Edition Found"),
                        tr("No single MusicBrainz edition matched your tracks.\n"
                           "This folder looks like a custom compilation or mixed collection.\n\n"
                           "Populate clean track titles from filenames, Album from the folder name, and look up Artist/Year per track on MusicBrainz?"),
                        tr("Apply Custom Compilation"),
                        tr("Cancel"))) {
                    applyCustomCompilationFallback();
                } else if (nonGenericTitleCount < 2) {
                    FramelessDialog::showMessage(
                        this,
                        tr("No Results"),
                        tr("No matching releases were found on MusicBrainz."),
                        FramelessDialog::MessageSeverity::Info);
                }
            }
        }
        return;
    }

    int chosenIdx = 0;
    const VerifiedRelease &best = verifiedList.first();
    const int bestDurPct = (localDurationsAvailable > 0) ? (best.durationMatches * 100 / localDurationsAvailable) : 100;
    const int bestMatchPct = (nonGenericTitleCount >= 2 && localCount > 0)
                                 ? (best.matchedCount * 100 / localCount)
                                 : bestDurPct;

    if (!foundHighConfidence) {
        if (m_headlessAutoBatch) {
            m_lastOnlineError = tr("Match below 100% (%1/%2) — manual check required")
                .arg(best.matchedCount).arg(localCount);
            return;
        }
        if (bestMatchPct < 60) {
            const QString customCompLabel = tr("✨ Custom Compilation — Keep filename titles & look up Artist/Year per track");
            QStringList labels;
            if (nonGenericTitleCount >= 2) {
                labels << customCompLabel;
            }
            for (const auto &v : verifiedList) labels << v.label;
            bool picked = false;
            const QString choice = FramelessDialog::getItemSelection(
                this,
                tr("Low Match — Confirm Edition"),
                tr("None of the MusicBrainz editions matched ≥60% of your tracks (best: %1/%2).\n"
                   "This folder may be a custom compilation.\n\n"
                   "Choose 'Custom Compilation' to keep your track titles and look up artists per track, or select a partial edition manually:")
                    .arg(best.matchedCount).arg(localCount),
                labels, 0, &picked
            );
            if (!picked) return;
            if (nonGenericTitleCount >= 2 && choice == customCompLabel) {
                applyCustomCompilationFallback();
                return;
            }
            const int idx = labels.indexOf(choice);
            const int offset = (nonGenericTitleCount >= 2) ? 1 : 0;
            if (idx >= offset) chosenIdx = idx - offset;
        } else if (verifiedList.size() > 1 && !m_headlessAutoBatch) {
            QStringList labels;
            for (const auto &v : verifiedList) labels << v.label;
            bool picked = false;
            const QString choice = FramelessDialog::getItemSelection(
                this,
                tr("Select Verified Edition"),
                tr("Select the matching edition and disc (%1 local tracks):").arg(localCount),
                labels, 0, &picked
            );
            if (!picked) return;
            const int idx = labels.indexOf(choice);
            if (idx >= 0) chosenIdx = idx;
        }
    }

    const VerifiedRelease &chosen = verifiedList[chosenIdx];
    // In unattended Auto-Fix batch mode, require 100% track match and never auto-apply a cross-disc cherry-picked match.
    if (m_headlessAutoBatch && (chosen.isMultiDiscCombined || chosen.matchedCount < localCount)) {
        m_lastOnlineError = tr("Partial or multi-disc MusicBrainz match (%1/%2) — manual check required")
            .arg(chosen.matchedCount).arg(localCount);
        return;
    }

    const QJsonObject &relObj = chosen.releaseObj;
    m_lastMatchedReleaseMbid = relObj.value(QStringLiteral("id")).toString();
    const QString foundTitle = relObj.value(QStringLiteral("title")).toString();
    const QString foundYear = relObj.value(QStringLiteral("date")).toString().left(4);
    QString foundAlbumArtist;
    const QJsonArray artistCredits = relObj.value(QStringLiteral("artist-credit")).toArray();
    if (!artistCredits.isEmpty()) {
        foundAlbumArtist = artistCredits.first().toObject().value(QStringLiteral("name")).toString();
    }

    QString foundGenre;
    const QJsonArray genresArr = relObj.value(QStringLiteral("genres")).toArray();
    if (!genresArr.isEmpty()) {
        foundGenre = toTitleCase(genresArr.first().toObject().value(QStringLiteral("name")).toString());
    } else {
        const QJsonArray tagsArr = relObj.value(QStringLiteral("tags")).toArray();
        if (!tagsArr.isEmpty()) {
            foundGenre = toTitleCase(tagsArr.first().toObject().value(QStringLiteral("name")).toString());
        }
    }

    m_isUpdatingUi = true;
    const bool isVA = foundAlbumArtist.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) == 0;
    if (!foundAlbumArtist.isEmpty()) m_txtAlbumArtist->setText(foundAlbumArtist);
    if (!isVA && !foundAlbumArtist.isEmpty()) m_txtArtist->setText(foundAlbumArtist);
    m_txtArtist->setEnabled(!isVA);
    if (m_chkCompilation) m_chkCompilation->setChecked(isVA);
    if (!foundTitle.isEmpty()) m_txtAlbum->setText(foundTitle);
    if (!foundYear.isEmpty()) m_txtYear->setText(foundYear);
    if (!foundGenre.isEmpty()) m_txtGenre->setText(foundGenre);
    if (chosen.totalDiscs > 1 && chosen.isMultiDiscCombined) {
        m_hasMixedDiscs = true;
        if (m_txtDisc) {
            m_txtDisc->clear();
            m_txtDisc->setPlaceholderText(tr("Mixed (per-track)"));
        }
    } else if (chosen.totalDiscs > 1) {
        m_hasMixedDiscs = false;
        if (m_txtDisc) {
            m_txtDisc->setPlaceholderText(tr("e.g. 1/2"));
            m_txtDisc->setText(QStringLiteral("%1/%2").arg(chosen.discIndex + 1).arg(chosen.totalDiscs));
        }
    }

    const QJsonArray media = relObj.value(QStringLiteral("media")).toArray();
    int tracksApplied = 0;
    for (int i = 0; i < m_tableTracks->rowCount() && i < m_tracks.size(); ++i) {
        // Always keep album-level fields uniform across all tracks in the folder so unmatched bonus tracks
        // are never split into a separate folder with the old album name.
        if (!foundTitle.isEmpty()) {
            m_tracks[i].metadata.album = foundTitle;
            if (auto *it = m_tableTracks->item(i, 3)) it->setText(foundTitle);
        }
        if (!foundYear.isEmpty()) {
            m_tracks[i].metadata.year = foundYear;
            m_tracks[i].metadata.date = foundYear;
            if (auto *it = m_tableTracks->item(i, 4)) it->setText(foundYear);
        }
        if (!foundGenre.isEmpty()) {
            m_tracks[i].metadata.genre = foundGenre;
            if (auto *it = m_tableTracks->item(i, 5)) it->setText(foundGenre);
        }

        int useDisc = chosen.discIndex;
        int useTrackIdx = i;
        if (i < chosen.trackMap.size() && chosen.trackMap[i].discIndex >= 0 && chosen.trackMap[i].trackIndex >= 0) {
            useDisc = chosen.trackMap[i].discIndex;
            useTrackIdx = chosen.trackMap[i].trackIndex;
        } else if (chosen.isMultiDiscCombined || chosen.usedTitleMap) {
            continue;
        }

        if (useDisc < 0 || useDisc >= media.size()) continue;
        const QJsonArray mbTracks = media[useDisc].toObject().value(QStringLiteral("tracks")).toArray();
        if (useTrackIdx < 0 || useTrackIdx >= mbTracks.size()) continue;

        const QJsonObject trackObj = mbTracks[useTrackIdx].toObject();
        const QString tTitle = trackObj.value(QStringLiteral("title")).toString();
        if (!tTitle.isEmpty()) {
            m_tracks[i].metadata.title = tTitle;
            if (auto *it = m_tableTracks->item(i, 1)) { it->setText(tTitle); tracksApplied++; }
        }
        const QJsonArray tAc = trackObj.value(QStringLiteral("artist-credit")).toArray();
        if (!tAc.isEmpty()) {
            const QString tArtist = tAc.first().toObject().value(QStringLiteral("name")).toString();
            if (!tArtist.isEmpty()) {
                m_tracks[i].metadata.artist = tArtist;
                if (auto *it = m_tableTracks->item(i, 2)) it->setText(tArtist);
            }
        } else if (!isVA && !foundAlbumArtist.isEmpty()) {
            m_tracks[i].metadata.artist = foundAlbumArtist;
            if (auto *it = m_tableTracks->item(i, 2)) it->setText(foundAlbumArtist);
        }
        if (chosen.totalDiscs > 1) {
            m_tracks[i].metadata.discNumber = QStringLiteral("%1/%2").arg(useDisc + 1).arg(chosen.totalDiscs);
        }
        const int posNum = trackObj.value(QStringLiteral("position")).toInt(useTrackIdx + 1);
        const QString numStr = QString("%1").arg(posNum, 2, 10, QChar('0'));
        m_tracks[i].metadata.trackNumber = numStr;
        if (auto *it = m_tableTracks->item(i, 0)) it->setText(numStr);
    }
    m_isUpdatingUi = false;

    sortTracksByDiscAndTrack();

    if (!m_folderManuallyEdited) {
        syncDirectFolderNameFromPattern();
    }
    syncTrackEditorFromCurrentRow();
    updateLivePreviews();
    checkIfModified();

    if (!m_suppressOnlineSuccessPopup) {
        const QString successMsg = tr("Tags populated from MusicBrainz!\n• Album Artist: %1\n• Album: %2\n• Year: %3\n• Disc: %4/%5\n• Track titles populated: %6 of %7\n• Duration-verified tracks: %8 of %7\n\nReview the table and click 'Apply Changes' to write to disk.")
                                       .arg(foundAlbumArtist, foundTitle, foundYear)
                                       .arg(chosen.discIndex + 1).arg(chosen.totalDiscs)
                                       .arg(tracksApplied).arg(m_tableTracks->rowCount())
                                       .arg(chosen.durationMatches);
        FramelessDialog::showMessage(this, tr("Tags Found"), successMsg, FramelessDialog::MessageSeverity::Info);
    }
}

bool AudioTagDialog::downloadCoverFromMusicBrainzRelease(const QString &releaseMbid, QString &outTempPath)
{
    outTempPath.clear();
    if (releaseMbid.trimmed().isEmpty()) return false;

    QPointer<AudioTagDialog> selfGuard(this);
    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(QStringLiteral("https://coverartarchive.org/release/%1/front-500").arg(releaseMbid)));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("BubezView/0.2.0 (https://github.com/bubez/bubezview)"));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(14000);

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, reply, &QNetworkReply::abort);
    connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    connect(this, &QDialog::finished, reply, &QNetworkReply::abort);
    timeout.start(15000);
    loop.exec();

    if (!selfGuard) {
        reply->deleteLater();
        return false;
    }

    bool ok = false;
    if (reply->isFinished() && reply->error() == QNetworkReply::NoError) {
        const QByteArray bytes = reply->readAll();
        QPixmap testPix;
        if (!bytes.isEmpty() && testPix.loadFromData(bytes) && !testPix.isNull()) {
            const QString tmpFile = QDir::tempPath() + QStringLiteral("/bubez_caa_%1.jpg").arg(releaseMbid.left(12));
            QFile f(tmpFile);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(bytes);
                f.close();
                outTempPath = tmpFile;
                ok = true;
            }
        }
    }
    reply->deleteLater();
    return ok;
}

namespace {

/**
 * @brief Computes a 64-bit difference perceptual hash (dHash) for fast resolution-independent cover art comparison.
 * @param img Input cover image of any resolution.
 * @return 64-bit dHash fingerprint (0 if image is null).
 */
quint64 computeCoverDHash64(const QImage &img)
{
    if (img.isNull()) return 0;
    const QImage gray = img.convertToFormat(QImage::Format_Grayscale8)
                           .scaled(9, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    quint64 hash = 0;
    for (int y = 0; y < 8; ++y) {
        const uchar *row = gray.constScanLine(y);
        for (int x = 0; x < 8; ++x) {
            if (row[x] > row[x + 1]) {
                hash |= (quint64(1) << (y * 8 + x));
            }
        }
    }
    return hash;
}

/**
 * @brief Returns the Hamming bit distance (0..64) between two 64-bit dHash values.
 */
int hammingDistance64(quint64 a, quint64 b)
{
    quint64 diff = a ^ b;
    int dist = 0;
    while (diff) {
        diff &= (diff - 1);
        ++dist;
    }
    return dist;
}

} // namespace

void AudioTagDialog::stageProposedCover(const QString &coverPath)
{
    if (coverPath.isEmpty() || !QFileInfo::exists(coverPath)) return;
    m_newCoverPath = coverPath;
    m_removeCover = false;
    m_appendNewCover = false;
    updateCoverPreview();
    checkIfModified();
}

bool AudioTagDialog::downloadBestOnlineCover(const QString &artist,
                                             const QString &album,
                                             const QString &year,
                                             QString &outTempPath,
                                             bool *outVisuallyVerified,
                                             const QString &referenceImagePath,
                                             const QString &caaTempPath)
{
    outTempPath.clear();
    if (outVisuallyVerified) *outVisuallyVerified = false;
    const QString rawAlbum = album.trimmed();
    if (rawAlbum.isEmpty() && caaTempPath.isEmpty()) return false;

    // Normalize strings for high-confidence automated matching (fold diacritics, strip punctuation/noise)
    auto cleanTerm = [](const QString &raw) -> QString {
        QString s = raw.trimmed();
        static const QRegularExpression reSquare(
            QStringLiteral(R"(\s*\[[^\]]*(?:flac|mp3|wav|web|cd\d*|disc\s*\d+|vinyl|320|24-?96|lossless|remaster|deluxe|edition|bonus)[^\]]*\])"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression reParen(
            QStringLiteral(R"(\s*\([^)]*(?:remaster|deluxe|expanded|special\s+edition|anniversary|bonus\s+track|explicit|clean|version|edition|cd\s*\d+|disc\s*\d+)[^)]*\))"),
            QRegularExpression::CaseInsensitiveOption);
        s.remove(reSquare);
        s.remove(reParen);
        s = s.simplified();
        return s.isEmpty() ? raw.trimmed() : s;
    };

    auto normStr = [](const QString &text) -> QString {
        const QString decomp = text.normalized(QString::NormalizationForm_KD);
        QString out;
        out.reserve(decomp.size());
        bool lastSpace = true;
        for (const QChar ch : decomp) {
            if (ch.category() == QChar::Mark_NonSpacing) continue;
            if (ch.isLetterOrNumber()) {
                out.append(ch.toLower());
                lastSpace = false;
            } else if (!lastSpace) {
                out.append(QLatin1Char(' '));
                lastSpace = true;
            }
        }
        return out.trimmed();
    };

    auto normBaseAlbum = [&](const QString &t) -> QString {
        QString s = cleanTerm(t);
        static const QRegularExpression reSingleEp(
            QStringLiteral(R"(\s*[-–—]\s*(?:single|ep)\s*$)"),
            QRegularExpression::CaseInsensitiveOption);
        s.remove(reSingleEp);
        return normStr(s);
    };

    auto isVarious = [&](const QString &a) -> bool {
        const QString n = normStr(a);
        return n.isEmpty() || n == QLatin1String("various artists") || n == QLatin1String("various") ||
               n == QLatin1String("va") || n == QLatin1String("compilation") || n == QLatin1String("artisti vari");
    };

    auto hasNoise = [](const QString &n) -> bool {
        static const QStringList kNoise = {
            QStringLiteral("karaoke"), QStringLiteral("tribute"), QStringLiteral("made famous by"),
            QStringLiteral("cover version"), QStringLiteral("lullaby"), QStringLiteral("backing track")
        };
        for (const QString &kw : kNoise) {
            if (n.contains(kw)) return true;
        }
        return false;
    };

    auto looksSingleEp = [](const QString &t) -> bool {
        static const QRegularExpression re(
            QStringLiteral(R"((?:[-–—]\s*(?:single|ep)\s*$|\((?:single|ep)\)\s*$))"),
            QRegularExpression::CaseInsensitiveOption);
        return re.match(t.trimmed()).hasMatch();
    };

    const QString cleanedAlbum = cleanTerm(rawAlbum);
    const QString cleanedArtist = isVarious(artist) ? QString() : cleanTerm(artist);
    const QString expAlbumNorm = normBaseAlbum(cleanedAlbum);
    const QString expArtistNorm = normStr(cleanedArtist);
    if (expAlbumNorm.isEmpty()) return false;

    const bool hasSpecificArtist = !expArtistNorm.isEmpty();
    const bool expIsSingleEp = looksSingleEp(cleanedAlbum);
    const QString expQueryNorm = (expArtistNorm + QLatin1Char(' ') + expAlbumNorm).trimmed();

    QPointer<AudioTagDialog> selfGuard(this);
    QNetworkAccessManager nam;

    auto fetchSync = [&](const QUrl &url, int timeoutMs, QByteArray &outBytes) -> bool {
        outBytes.clear();
        if (!selfGuard) return false;
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("BubezView/0.2.0 (https://github.com/bubez/bubezview)"));
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setTransferTimeout(timeoutMs);

        QNetworkReply *reply = nam.get(req);
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, reply, &QNetworkReply::abort);
        connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        connect(this, &QDialog::finished, reply, &QNetworkReply::abort);
        timer.start(timeoutMs + 500);
        loop.exec();

        const bool ok = selfGuard && reply->isFinished() && reply->error() == QNetworkReply::NoError;
        if (ok) {
            outBytes = reply->readAll();
        }
        reply->deleteLater();
        return ok && !outBytes.isEmpty();
    };

    auto scoreMatch = [&](const QString &candArtist, const QString &candAlbum, const QString &candYear) -> int {
        const QString cAlb = normBaseAlbum(candAlbum);
        const QString cArt = normStr(candArtist);
        if (cAlb.isEmpty()) return -500;

        const QString combined = (cArt + QLatin1Char(' ') + cAlb).trimmed();
        if (hasNoise(combined) && !hasNoise(expQueryNorm)) return -500;

        int sc = 0;
        if (cAlb == expAlbumNorm) {
            sc += 120;
        } else if (cAlb.contains(expAlbumNorm) || expAlbumNorm.contains(cAlb)) {
            sc += 80;
        } else {
            return -200; // Strict: never auto-pick an album whose title doesn't match
        }

        if (hasSpecificArtist) {
            auto stripArticles = [](QString s) -> QString {
                static const QRegularExpression reThe(QStringLiteral(R"(\bthe\b)"));
                s.remove(reThe);
                return s.simplified();
            };
            const QString cArtClean = stripArticles(cArt);
            const QString eArtClean = stripArticles(expArtistNorm);

            if (cArt == expArtistNorm || (!cArtClean.isEmpty() && cArtClean == eArtClean)) {
                sc += 100;
            } else if (!cArtClean.isEmpty() && (cArtClean.contains(eArtClean) || eArtClean.contains(cArtClean))) {
                sc += 75;
            } else {
                // Support multi-artist collaborations where a store lists only the primary artist
                // (e.g. "Bob Dylan & Grateful Dead" vs "Bob Dylan" on Deezer).
                static const QRegularExpression reSplitArtist(
                    QStringLiteral(R"(\s*(?:&|\band\b|\bfeat\.?\b|\bft\.?\b|,|\+|/)\s*)"),
                    QRegularExpression::CaseInsensitiveOption);
                const QStringList expParts = cleanedArtist.split(reSplitArtist, Qt::SkipEmptyParts);
                bool primaryMatched = false;
                for (const QString &part : expParts) {
                    const QString pNorm = stripArticles(normStr(part));
                    if (pNorm.size() >= 3 && !cArtClean.isEmpty()
                        && (cArtClean == pNorm || cArtClean.contains(pNorm) || pNorm.contains(cArtClean))) {
                        primaryMatched = true;
                        break;
                    }
                }
                if (primaryMatched) {
                    sc += 65;
                } else {
                    return -200; // Strict: never auto-pick an unrelated artist
                }
            }
        }

        if (year.length() >= 4 && candYear.length() >= 4) {
            bool okE = false, okC = false;
            const int yE = year.left(4).toInt(&okE);
            const int yC = candYear.left(4).toInt(&okC);
            if (okE && okC) {
                const int diff = qAbs(yE - yC);
                if (diff == 0) sc += 20;
                else if (diff == 1) sc += 10;
            }
        }

        if (looksSingleEp(candAlbum) && !expIsSingleEp) {
            sc -= 25;
        }
        return sc;
    };

    const int minConfidence = hasSpecificArtist ? 160 : 110;

    // Keep the top candidate per independent online source so we can verify visual consensus via 64-bit dHash.
    QString deezerUrl;
    int deezerScore = -1;
    QString itunesUrl;
    int itunesScore = -1;

    // 1. Try Deezer Album Search API (fast, 1000x1000 crisp digital covers, no API key)
    if (!expAlbumNorm.isEmpty()) {
        const QString q = QStringLiteral("%1 %2").arg(cleanedArtist, cleanedAlbum).trimmed();
        const QUrl url(QStringLiteral("https://api.deezer.com/search/album?q=%1&limit=10")
                             .arg(QString::fromUtf8(QUrl::toPercentEncoding(q))));
        QByteArray data;
        if (fetchSync(url, 10000, data)) {
            const QJsonDocument doc = QJsonDocument::fromJson(data);
            if (doc.isObject()) {
                const QJsonArray arr = doc.object().value(QStringLiteral("data")).toArray();
                for (const QJsonValue &v : arr) {
                    const QJsonObject obj = v.toObject();
                    const QString cAlb = obj.value(QStringLiteral("title")).toString();
                    const QString cArt = obj.value(QStringLiteral("artist")).toObject().value(QStringLiteral("name")).toString();
                    const QString cov = !obj.value(QStringLiteral("cover_xl")).toString().isEmpty()
                                            ? obj.value(QStringLiteral("cover_xl")).toString()
                                            : obj.value(QStringLiteral("cover_big")).toString();
                    if (cov.isEmpty()) continue;
                    const int sc = scoreMatch(cArt, cAlb, QString());
                    if (sc > deezerScore) {
                        deezerScore = sc;
                        deezerUrl = cov;
                    }
                }
            }
        }
    }

    auto queryItunes = [&](const QUrl &url) {
        QByteArray data;
        if (!fetchSync(url, 10000, data)) return;
        const QJsonDocument doc = QJsonDocument::fromJson(data);
        if (!doc.isObject()) return;
        const QJsonArray arr = doc.object().value(QStringLiteral("results")).toArray();
        for (const QJsonValue &v : arr) {
            const QJsonObject obj = v.toObject();
            QString artUrl = obj.value(QStringLiteral("artworkUrl100")).toString();
            if (artUrl.isEmpty()) continue;
            artUrl.replace(QStringLiteral("100x100bb.jpg"), QStringLiteral("1000x1000bb.jpg"));
            const QString cAlb = obj.value(QStringLiteral("collectionName")).toString();
            const QString cArt = obj.value(QStringLiteral("artistName")).toString();
            const QString cYr = obj.value(QStringLiteral("releaseDate")).toString().left(4);
            const int sc = scoreMatch(cArt, cAlb, cYr);
            if (sc > itunesScore) {
                itunesScore = sc;
                itunesUrl = artUrl;
            }
        }
    };

    // 2a. Always query iTunes as a second independent source so we can cross-check visual consensus (dHash)
    if (!expAlbumNorm.isEmpty() && selfGuard) {
        const QUrl url(QStringLiteral("https://itunes.apple.com/search?term=%1&media=music&entity=album&attribute=albumTerm&limit=20")
                             .arg(QString::fromUtf8(QUrl::toPercentEncoding(cleanedAlbum))));
        queryItunes(url);
    }

    // 2b. Fallback iTunes query with "Artist + Album" (crucial for common titles like "Greatest Hits" or "Live")
    if (itunesScore < minConfidence && hasSpecificArtist && !expAlbumNorm.isEmpty() && selfGuard) {
        const QString q = QStringLiteral("%1 %2").arg(cleanedArtist, cleanedAlbum).trimmed();
        const QUrl url(QStringLiteral("https://itunes.apple.com/search?term=%1&media=music&entity=album&limit=20")
                             .arg(QString::fromUtf8(QUrl::toPercentEncoding(q))));
        queryItunes(url);
    }

    struct DownloadedCover {
        QString source;
        int score = 0;
        QByteArray bytes;
        QString existingPath;
        int pixels = 0;
        quint64 dhash = 0;
    };
    QVector<DownloadedCover> downloaded;

    // Seed with Cover Art Archive image if already fetched from a matched MusicBrainz release.
    if (!caaTempPath.isEmpty() && QFileInfo::exists(caaTempPath)) {
        QImage caaImg(caaTempPath);
        if (!caaImg.isNull()) {
            DownloadedCover dc;
            dc.source = QStringLiteral("caa");
            dc.score = 220;
            dc.existingPath = caaTempPath;
            dc.pixels = caaImg.width() * caaImg.height();
            dc.dhash = computeCoverDHash64(caaImg);
            downloaded.append(std::move(dc));
        }
    }

    auto fetchCandidateImage = [&](const QString &srcName, const QString &urlStr, int sc) {
        if (sc < minConfidence || urlStr.isEmpty() || !selfGuard) return;
        QByteArray imgBytes;
        if (!fetchSync(QUrl(urlStr), 14000, imgBytes)) return;
        QImage img;
        if (!img.loadFromData(imgBytes) || img.isNull()) return;
        DownloadedCover dc;
        dc.source = srcName;
        dc.score = sc;
        dc.bytes = std::move(imgBytes);
        dc.pixels = img.width() * img.height();
        dc.dhash = computeCoverDHash64(img);
        downloaded.append(std::move(dc));
    };

    fetchCandidateImage(QStringLiteral("deezer"), deezerUrl, deezerScore);
    fetchCandidateImage(QStringLiteral("itunes"), itunesUrl, itunesScore);

    if (downloaded.isEmpty() || !selfGuard) {
        return false;
    }

    // 3. Visual consensus verification via 64-bit dHash (Hamming distance <= 10):
    //    - Case A: Online HD image visually matches an existing low-res local folder cover (guaranteed HD upgrade).
    //    - Case B: >= 2 independent online sources (CAA, Deezer, iTunes) return the exact same visual artwork.
    constexpr int kMaxDHashDist = 10;
    bool visuallyVerified = false;
    int winnerIdx = -1;

    if (!referenceImagePath.isEmpty() && QFileInfo::exists(referenceImagePath)) {
        QImage refImg(referenceImagePath);
        if (!refImg.isNull()) {
            const quint64 refHash = computeCoverDHash64(refImg);
            for (int i = 0; i < downloaded.size(); ++i) {
                if (hammingDistance64(downloaded[i].dhash, refHash) <= kMaxDHashDist) {
                    visuallyVerified = true;
                    if (winnerIdx < 0 || downloaded[i].pixels > downloaded[winnerIdx].pixels) {
                        winnerIdx = i;
                    }
                }
            }
        }
    }

    if (!visuallyVerified && downloaded.size() >= 2) {
        for (int i = 0; i < downloaded.size(); ++i) {
            for (int j = i + 1; j < downloaded.size(); ++j) {
                if (downloaded[i].source != downloaded[j].source
                    && hammingDistance64(downloaded[i].dhash, downloaded[j].dhash) <= kMaxDHashDist) {
                    visuallyVerified = true;
                    const int better = (downloaded[i].pixels >= downloaded[j].pixels) ? i : j;
                    if (winnerIdx < 0 || downloaded[better].pixels > downloaded[winnerIdx].pixels) {
                        winnerIdx = better;
                    }
                }
            }
        }
    }

    // Fallback when only 1 source matched or sources returned different editions: pick best score, then highest resolution.
    if (winnerIdx < 0) {
        winnerIdx = 0;
        for (int i = 1; i < downloaded.size(); ++i) {
            if (downloaded[i].score > downloaded[winnerIdx].score
                || (downloaded[i].score == downloaded[winnerIdx].score
                    && downloaded[i].pixels > downloaded[winnerIdx].pixels)) {
                winnerIdx = i;
            }
        }
    }

    if (outVisuallyVerified) *outVisuallyVerified = visuallyVerified;

    const DownloadedCover &win = downloaded[winnerIdx];
    if (!win.existingPath.isEmpty()) {
        outTempPath = win.existingPath;
        return true;
    }

    const QString tmpFile = QDir::tempPath()
        + QStringLiteral("/bubez_autocover_%1_%2.jpg")
              .arg(QCoreApplication::applicationPid())
              .arg(QString::number(qHash(artist + QLatin1Char('|') + album + QLatin1Char('|') + win.source), 16));
    QFile f(tmpFile);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    f.write(win.bytes);
    f.close();
    outTempPath = tmpFile;
    return true;
}

AudioAlbumAuditor::AuditReport AudioTagDialog::runLiveAlbumAudit(bool checkFs) const
{
    QList<AudioAlbumAuditor::TrackInput> inputs;
    inputs.reserve(m_tracks.size());
    for (int i = 0; i < m_tracks.size(); ++i) {
        AudioAlbumAuditor::TrackInput ti;
        ti.filePath = m_tracks[i].filePath;
        ti.fileName = m_filesActionStaged ? computeTargetFileName(i) : QFileInfo(m_tracks[i].filePath).fileName();
        ti.metadata = m_tracks[i].metadata;
        if (m_tableTracks && i < m_tableTracks->rowCount()) {
            ti.metadata.trackNumber = m_tableTracks->item(i, 0) ? m_tableTracks->item(i, 0)->text().trimmed() : QString();
            ti.metadata.title = m_tableTracks->item(i, 1) ? m_tableTracks->item(i, 1)->text().trimmed() : QString();
            ti.metadata.artist = m_tableTracks->item(i, 2) ? m_tableTracks->item(i, 2)->text().trimmed() : QString();
            ti.metadata.album = m_tableTracks->item(i, 3) ? m_tableTracks->item(i, 3)->text().trimmed() : QString();
            ti.metadata.year = m_tableTracks->item(i, 4) ? m_tableTracks->item(i, 4)->text().trimmed() : QString();
            ti.metadata.genre = m_tableTracks->item(i, 5) ? m_tableTracks->item(i, 5)->text().trimmed() : QString();
        }
        ti.metadata.albumArtist = effectiveAlbumArtist();
        ti.metadata.isCompilation = (m_chkCompilation && m_chkCompilation->isChecked());
        ti.hasCover = !m_newCoverPath.isEmpty()
            || (!m_removeCover && (m_tracks[i].metadata.hasEmbeddedCover || m_tracks[i].originalHadCover));
        inputs.append(ti);
    }

    AudioAlbumAuditor::AuditOptions opts;
    opts.checkFolderCover = checkFs;
    opts.checkCueSheets = checkFs;
    opts.treatAsAlbum = (m_tracks.size() >= 2);
    return AudioAlbumAuditor::audit(inputs, opts);
}

bool AudioTagDialog::applySafeLocalTagCleanup(const AudioAlbumAuditor::AuditReport &preAudit)
{
    if (m_tracks.isEmpty() || !m_tableTracks) return false;
    bool changed = false;
    const bool prevUpdating = m_isUpdatingUi;
    m_isUpdatingUi = true;

    // 1. Clear false TCMP=1 / "Various Artists" on single-artist releases
    if (preAudit.hasFalseCompilationFlag) {
        if (m_chkCompilation && m_chkCompilation->isChecked()) {
            m_chkCompilation->setChecked(false);
            changed = true;
        }
        if (m_txtAlbumArtist && (m_txtAlbumArtist->text().trimmed().isEmpty()
            || m_txtAlbumArtist->text().trimmed().compare(QLatin1String("Various Artists"), Qt::CaseInsensitive) == 0)) {
            if (!preAudit.dominantArtist.isEmpty()) {
                m_txtAlbumArtist->setText(preAudit.dominantArtist);
                changed = true;
            }
        }
        for (AudioTrackItem &t : m_tracks) {
            if (t.metadata.isCompilation) {
                t.metadata.isCompilation = false;
                changed = true;
            }
        }
    } else if (preAudit.artistMode == AudioAlbumAuditor::ArtistMode::Compilation) {
        if (m_chkCompilation && !m_chkCompilation->isChecked()) {
            m_chkCompilation->setChecked(true);
            changed = true;
        }
        if (m_txtAlbumArtist && m_txtAlbumArtist->text().trimmed().isEmpty()) {
            m_txtAlbumArtist->setText(QStringLiteral("Various Artists"));
            changed = true;
        }
    }

    // 2. Align a 1-track outlier artist back to the dominant artist (e.g. 20x ABBA + 1x typo)
    if (preAudit.hasOutlierArtist && !preAudit.dominantArtist.isEmpty()) {
        const QString domBase = AudioAlbumAuditor::extractBaseArtist(preAudit.dominantArtist);
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            auto *artItem = m_tableTracks->item(i, 2);
            const QString curArt = artItem ? artItem->text().trimmed() : QString();
            if (AudioAlbumAuditor::extractBaseArtist(curArt) != domBase) {
                if (artItem) artItem->setText(preAudit.dominantArtist);
                m_tracks[i].metadata.artist = preAudit.dominantArtist;
                changed = true;
            }
        }
        if (m_txtArtist && !m_chkCompilation->isChecked()
            && AudioAlbumAuditor::extractBaseArtist(m_txtArtist->text()) != domBase) {
            m_txtArtist->setText(preAudit.dominantArtist);
            changed = true;
        }
        if (m_txtAlbumArtist && !m_chkCompilation->isChecked()
            && AudioAlbumAuditor::extractBaseArtist(m_txtAlbumArtist->text()) != domBase) {
            m_txtAlbumArtist->setText(preAudit.dominantArtist);
            changed = true;
        }
    }

    // 3. Align a 1-track outlier/missing year when all other tracks share the dominant year
    if (preAudit.hasYearIssue && !preAudit.isGreatestHitsOrMultiYear && !preAudit.dominantYear.isEmpty() && m_tracks.size() >= 2) {
        int matchingYear = 0;
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            const QString y = m_tableTracks->item(i, 4) ? m_tableTracks->item(i, 4)->text().trimmed().left(4) : QString();
            if (y == preAudit.dominantYear) ++matchingYear;
        }
        if (matchingYear >= m_tracks.size() - 1) {
            for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
                auto *yItem = m_tableTracks->item(i, 4);
                const QString y = yItem ? yItem->text().trimmed().left(4) : QString();
                if (y != preAudit.dominantYear) {
                    if (yItem) yItem->setText(preAudit.dominantYear);
                    m_tracks[i].metadata.year = preAudit.dominantYear;
                    m_tracks[i].metadata.date = preAudit.dominantYear;
                    changed = true;
                }
            }
            if (m_txtYear && m_txtYear->text().trimmed().left(4) != preAudit.dominantYear) {
                m_txtYear->setText(preAudit.dominantYear);
                changed = true;
            }
        }
    }

    // 4. Fill missing/junk titles, track numbers, artists, or albums from clean filenames / dominant tags
    if (!preAudit.hasGenericFilenames) {
        // Supports "01 - Title", "01. Title", "01 Title", "1-01 - Title", "CD1 - 01 - Title", "Disc 2 - 03 Title"
        static const QRegularExpression reFileTrackTitle(
            QStringLiteral(R"(^\s*(?:(?:cd|disc|disk)\s*\d{1,2}\s*[-._\s]+)?(?:\[|\()?(?:\d{1,2}\s*[-.]\s*)?(\d{1,2})(?:\]|\))?(?:\s*[-._)]\s*|\s+)(.+?)\s*$)"),
            QRegularExpression::CaseInsensitiveOption);
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            const QString stem = QFileInfo(m_tracks[i].filePath).completeBaseName().trimmed();
            const QRegularExpressionMatch m = reFileTrackTitle.match(stem);
            if (m.hasMatch()) {
                const QString parsedNum = QStringLiteral("%1").arg(m.captured(1).toInt(), 2, 10, QLatin1Char('0'));
                QString parsedTitle = m.captured(2).trimmed();
                // Strip leading "Artist - " if it matches the dominant artist
                if (!preAudit.dominantArtist.isEmpty()
                    && parsedTitle.startsWith(preAudit.dominantArtist + QStringLiteral(" - "), Qt::CaseInsensitive)) {
                    parsedTitle = parsedTitle.mid(preAudit.dominantArtist.size() + 3).trimmed();
                }

                auto *numItem = m_tableTracks->item(i, 0);
                if (numItem && numItem->text().trimmed().isEmpty()) {
                    numItem->setText(parsedNum);
                    m_tracks[i].metadata.trackNumber = parsedNum;
                    changed = true;
                }
                auto *titleItem = m_tableTracks->item(i, 1);
                if (titleItem && AudioAlbumAuditor::isJunkTagValue(titleItem->text())
                    && !AudioAlbumAuditor::isJunkTagValue(parsedTitle)) {
                    titleItem->setText(parsedTitle);
                    m_tracks[i].metadata.title = parsedTitle;
                    changed = true;
                }
            }

            auto *artItem = m_tableTracks->item(i, 2);
            if (artItem && AudioAlbumAuditor::isJunkTagValue(artItem->text()) && !preAudit.dominantArtist.isEmpty()) {
                artItem->setText(preAudit.dominantArtist);
                m_tracks[i].metadata.artist = preAudit.dominantArtist;
                changed = true;
            }
            auto *albItem = m_tableTracks->item(i, 3);
            if (albItem && AudioAlbumAuditor::isJunkTagValue(albItem->text()) && !preAudit.dominantAlbum.isEmpty()) {
                albItem->setText(preAudit.dominantAlbum);
                m_tracks[i].metadata.album = preAudit.dominantAlbum;
                changed = true;
            }
        }
    }

    m_isUpdatingUi = prevUpdating;
    return changed;
}

bool AudioTagDialog::areEssentialTagsComplete() const
{
    if (m_tracks.isEmpty() || !m_tableTracks) return false;
    return runLiveAlbumAudit(false).tagHealth == AudioAlbumAuditor::Health::Good;
}

bool AudioTagDialog::promptAcoustIdApiKey(QString &outKey, bool isFallback)
{
    outKey.clear();

    FramelessDialog dlg(this);
    dlg.setDialogTitle(tr("Recognize Tracks — AcoustID API Key"));
    dlg.setResizable(false);
    dlg.setMinimumWidth(450);

    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
    const QString subTextCol = isDark ? QStringLiteral("#c5cbd3") : QStringLiteral("#475569");
    const QString inputBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#ffffff");
    const QString inputBorder = isDark ? QStringLiteral("#353b44") : QStringLiteral("#cbd5e1");
    const QString btnBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#f1f5f9");
    const QString btnHover = isDark ? QStringLiteral("#353b44") : QStringLiteral("#e2e8f0");
    const QString accentHex = isDark ? QStringLiteral("#61afef") : QStringLiteral("#0284c7");
    const QString accentSolid = QStringLiteral("#0284c7");
    const QString accentHover = QStringLiteral("#0369a1");

    QVBoxLayout *lay = dlg.contentLayout();
    lay->setSpacing(10);
    lay->setContentsMargins(18, 12, 18, 16);

    auto *lblDesc = new QLabel(
        isFallback
            ? tr("Standard MusicBrainz search could not complete all tags. You can identify tracks from their audio fingerprint using AcoustID.")
            : tr("Recognize Tracks identifies songs by audio fingerprint using AcoustID. Enter your personal API key below (stored locally in settings)."),
        &dlg);
    lblDesc->setWordWrap(true);
    lblDesc->setStyleSheet(QStringLiteral("color: %1; font-size: 13px;").arg(textCol));
    lay->addWidget(lblDesc);

    auto *lblLink = new QLabel(
        tr("Don't have a key? <a href=\"https://acoustid.org/new-application\" style=\"color:%1;\">Register for a free personal AcoustID API key</a>")
            .arg(accentHex),
        &dlg);
    lblLink->setTextFormat(Qt::RichText);
    lblLink->setOpenExternalLinks(true);
    lblLink->setTextInteractionFlags(Qt::TextBrowserInteraction);
    lblLink->setWordWrap(true);
    lblLink->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(subTextCol));
    lay->addWidget(lblLink);

    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    const QString existingKey = settings.value(QStringLiteral("audio_tag/acoustid_api_key")).toString().trimmed();

    auto *editKey = new QLineEdit(&dlg);
    editKey->setText(existingKey);
    editKey->setPlaceholderText(tr("Paste your personal AcoustID API key..."));
    editKey->setMinimumHeight(32);
    editKey->setStyleSheet(QStringLiteral(
        "QLineEdit { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 4px 10px; font-size: 13px; }"
        "QLineEdit:focus { border-color: %4; }")
        .arg(inputBg, textCol, inputBorder, accentSolid));
    lay->addWidget(editKey);

    auto *lblWarn = new QLabel(&dlg);
    lblWarn->setVisible(false);
    lblWarn->setStyleSheet(QStringLiteral("color: #ef4444; font-size: 12px;"));
    lay->addWidget(lblWarn);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch();

    auto *btnCancel = new QPushButton(isFallback ? tr("Skip") : tr("Cancel"), &dlg);
    btnCancel->setMinimumHeight(32);
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 14px; font-size: 12px; }"
        "QPushButton:hover { background-color: %4; }")
        .arg(btnBg, textCol, inputBorder, btnHover));
    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    btnRow->addWidget(btnCancel);

    auto *btnSave = new QPushButton(tr("Save && Continue"), &dlg);
    btnSave->setMinimumHeight(32);
    btnSave->setDefault(true);
    btnSave->setCursor(Qt::PointingHandCursor);
    btnSave->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; border-radius: 6px; padding: 6px 16px; font-weight: bold; font-size: 12px; }"
        "QPushButton:hover { background-color: %2; }")
        .arg(accentSolid, accentHover));
    connect(btnSave, &QPushButton::clicked, &dlg, [&]() {
        const QString trimmed = editKey->text().trimmed();
        if (trimmed.isEmpty()) {
            lblWarn->setText(tr("Please enter a valid AcoustID API key."));
            lblWarn->setVisible(true);
            editKey->setFocus();
            return;
        }
        QSettings s(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
        s.setValue(QStringLiteral("audio_tag/acoustid_api_key"), trimmed);
        outKey = trimmed;
        dlg.accept();
    });
    btnRow->addWidget(btnSave);

    lay->addLayout(btnRow);
    editKey->setFocus();

    return dlg.exec() == QDialog::Accepted && !outKey.isEmpty();
}

void AudioTagDialog::onDeepSearchClicked()
{
    runAcoustIdDeepSearch(false);
}

bool AudioTagDialog::runAcoustIdDeepSearch(bool isFallback)
{
    if (m_tracks.isEmpty()) return false;

    // 1. Soft-dependency check for fpcalc (Chromaprint)
    const QString fpcalcExe = QStandardPaths::findExecutable(QStringLiteral("fpcalc"));
    if (fpcalcExe.isEmpty()) {
        if (!m_headlessAutoBatch) {
            FramelessDialog::showMessage(
                this,
                tr("Chromaprint (fpcalc) Required"),
                tr("Recognize Tracks requires <b>fpcalc</b> (Chromaprint) to generate audio fingerprints.<br><br>"
                   "Install it with your distribution's package manager:<br>"
                   "• Arch / Manjaro: <code>sudo pacman -S chromaprint</code><br>"
                   "• Debian / Ubuntu: <code>sudo apt install libchromaprint-tools</code><br>"
                   "• Fedora: <code>sudo dnf install chromaprint-tools</code><br>"
                   "• openSUSE: <code>sudo zypper install chromaprint-fpcalc</code>"),
                FramelessDialog::MessageSeverity::Warning);
        }
        return false;
    }

    // 2. Retrieve user's personal AcoustID API key (never shared/hardcoded)
    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    QString apiKey = settings.value(QStringLiteral("audio_tag/acoustid_api_key")).toString().trimmed();
    if (apiKey.isEmpty()) {
        if (m_headlessAutoBatch) return false;
        if (!promptAcoustIdApiKey(apiKey, isFallback)) return false;
    }

    // 3. Fingerprint all tracks (capped at 40 for huge folders) so release voting reflects
    //    the entire album instead of a fragile 3-track sample that can misidentify deluxe/bonus editions.
    QList<int> sampleIndices;
    const int maxFpTracks = qMin(m_tracks.size(), 40);
    sampleIndices.reserve(maxFpTracks);
    for (int i = 0; i < maxFpTracks; ++i) {
        sampleIndices << i;
    }

    QProgressDialog progress(tr("Recognize Tracks: fingerprinting audio tracks..."), tr("Cancel"), 0, sampleIndices.size(), this);
    progress.setWindowModality(Qt::WindowModal);
    if (!m_headlessAutoBatch) {
        progress.show();
        qApp->processEvents();
    }

    const QString appVer = QCoreApplication::applicationVersion().isEmpty()
                               ? QStringLiteral("1.0")
                               : QCoreApplication::applicationVersion();
    const QByteArray userAgent = QStringLiteral("BubezView/%1 ( https://github.com/davide/bubezview )").arg(appVer).toUtf8();

    QNetworkAccessManager netMgr;
    QPointer<AudioTagDialog> selfGuard(this);

    QHash<QString, double> releaseScore;
    QHash<QString, int> releaseVotes;
    QHash<QString, double> recordingScore;
    QHash<QString, double> releaseGroupScore;
    int fpcalcSuccessCount = 0;
    int networkSuccessCount = 0;
    int totalAcoustIdResults = 0;
    double maxScoreSeen = 0.0;
    QString lastNetErr;

    for (int sIdx = 0; sIdx < sampleIndices.size(); ++sIdx) {
        if (!selfGuard || progress.wasCanceled()) return false;
        const int trackIdx = sampleIndices[sIdx];
        progress.setValue(sIdx);
        progress.setLabelText(tr("Recognize Tracks: fingerprinting track %1 of %2...").arg(sIdx + 1).arg(sampleIndices.size()));
        qApp->processEvents();

        QProcess proc;
        proc.start(fpcalcExe, {QStringLiteral("-json"), m_tracks[trackIdx].filePath});
        if (!proc.waitForFinished(10000) || proc.exitCode() != 0) {
            continue;
        }
        const QJsonObject fpObj = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        const double durSecDouble = fpObj.value(QStringLiteral("duration")).toDouble();
        const int durationSec = static_cast<int>(std::llround(durSecDouble));
        const QString fingerprint = fpObj.value(QStringLiteral("fingerprint")).toString();
        if (durSecDouble > 0.0 && m_tracks[trackIdx].metadata.durationMs <= 0) {
            m_tracks[trackIdx].metadata.durationMs = static_cast<qint64>(durSecDouble * 1000.0);
        }
        if (durationSec <= 0 || fingerprint.isEmpty()) continue;
        ++fpcalcSuccessCount;

        if (sIdx > 0) {
            waitNonBlockingMs(350, this);
            if (!selfGuard || progress.wasCanceled()) return false;
        }

        progress.setLabelText(tr("Recognize Tracks: querying AcoustID (%1/%2)...").arg(sIdx + 1).arg(sampleIndices.size()));
        qApp->processEvents();

        const QByteArray postBody =
            QByteArrayLiteral("client=") + QUrl::toPercentEncoding(apiKey) +
            QByteArrayLiteral("&duration=") + QByteArray::number(durationSec) +
            QByteArrayLiteral("&fingerprint=") + QUrl::toPercentEncoding(fingerprint) +
            QByteArrayLiteral("&meta=recordings+releasegroups+releases");

        QNetworkRequest req(QUrl(QStringLiteral("https://api.acoustid.org/v2/lookup")));
        req.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
        req.setRawHeader("Accept", "application/json");
        req.setTransferTimeout(15000);

        QEventLoop loop;
        QNetworkReply *reply = netMgr.post(req, postBody);
        connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        connect(&progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
        connect(this, &QDialog::finished, reply, &QNetworkReply::abort);
        loop.exec();

        if (!selfGuard || progress.wasCanceled()) {
            reply->deleteLater();
            return false;
        }

        const QByteArray respBytes = reply->readAll();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString netErrStr = reply->errorString();
        reply->deleteLater();

        const QJsonObject respObj = QJsonDocument::fromJson(respBytes).object();
        if (respObj.value(QStringLiteral("status")).toString() == QLatin1String("error")) {
            const QString errMsg = respObj.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
            progress.close();
            if (errMsg.contains(QStringLiteral("invalid API key"), Qt::CaseInsensitive) && !m_headlessAutoBatch) {
                QSettings s(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
                s.remove(QStringLiteral("audio_tag/acoustid_api_key"));
                FramelessDialog::showMessage(
                    this,
                    tr("Invalid AcoustID API Key"),
                    tr("AcoustID rejected the API key:\n\n%1\n\nPlease enter a valid personal key.").arg(errMsg),
                    FramelessDialog::MessageSeverity::Warning);
            } else if (!m_headlessAutoBatch) {
                FramelessDialog::showMessage(
                    this,
                    tr("AcoustID Error"),
                    tr("AcoustID returned an error:\n\n%1").arg(errMsg.isEmpty() ? netErrStr : errMsg),
                    FramelessDialog::MessageSeverity::Warning);
            }
            return false;
        }
        if (netErr != QNetworkReply::NoError && respObj.isEmpty()) {
            lastNetErr = netErrStr;
            continue;
        }
        ++networkSuccessCount;

        const QJsonArray results = respObj.value(QStringLiteral("results")).toArray();
        totalAcoustIdResults += results.size();
        QSet<QString> seenInThisTrack;
        for (const QJsonValue &resVal : results) {
            const QJsonObject resObj = resVal.toObject();
            const double score = resObj.value(QStringLiteral("score")).toDouble(0.0);
            if (score > maxScoreSeen) maxScoreSeen = score;
            if (score < 0.4) continue;

            const QJsonArray recordings = resObj.value(QStringLiteral("recordings")).toArray();
            for (const QJsonValue &recVal : recordings) {
                const QJsonObject recObj = recVal.toObject();
                const QString recId = recObj.value(QStringLiteral("id")).toString();
                if (!recId.isEmpty()) {
                    recordingScore[recId] = qMax(recordingScore.value(recId, 0.0), score);
                }
                const QJsonArray rgs = recObj.value(QStringLiteral("releasegroups")).toArray();
                for (const QJsonValue &rgVal : rgs) {
                    const QString rgId = rgVal.toObject().value(QStringLiteral("id")).toString();
                    if (!rgId.isEmpty()) {
                        releaseGroupScore[rgId] = qMax(releaseGroupScore.value(rgId, 0.0), score);
                    }
                }
                const QJsonArray releases = recObj.value(QStringLiteral("releases")).toArray();
                for (const QJsonValue &relVal : releases) {
                    const QJsonObject relObj = relVal.toObject();
                    const QString mbid = relObj.value(QStringLiteral("id")).toString();
                    if (mbid.isEmpty() || seenInThisTrack.contains(mbid)) continue;
                    seenInThisTrack.insert(mbid);

                    double weight = score;
                    const int trackCount = relObj.value(QStringLiteral("track_count")).toInt(0);
                    if (trackCount == m_tracks.size()) weight += 2.0;

                    releaseVotes[mbid] = releaseVotes.value(mbid, 0) + 1;
                    releaseScore[mbid] = releaseScore.value(mbid, 0.0) + weight;
                }
            }
        }
    }

    // 3b. Fallback: if AcoustID matched recordings/releasegroups without embedded releases, resolve via MusicBrainz
    if (releaseVotes.isEmpty() && (!recordingScore.isEmpty() || !releaseGroupScore.isEmpty())) {
        progress.setLabelText(tr("Recognize Tracks: resolving MusicBrainz release from matched recording..."));
        qApp->processEvents();

        auto fetchMbReleases = [&](const QString &mbLookupUrl) {
            QNetworkRequest r((QUrl(mbLookupUrl)));
            r.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
            r.setRawHeader("Accept", "application/json");
            r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
            r.setTransferTimeout(15000);
            QEventLoop l;
            QNetworkReply *rep = netMgr.get(r);
            connect(rep, &QNetworkReply::finished, &l, &QEventLoop::quit);
            connect(&progress, &QProgressDialog::canceled, rep, &QNetworkReply::abort);
            connect(this, &QDialog::finished, rep, &QNetworkReply::abort);
            l.exec();
            if (!selfGuard || progress.wasCanceled()) {
                rep->deleteLater();
                return;
            }
            if (rep->error() == QNetworkReply::NoError) {
                const QJsonObject obj = QJsonDocument::fromJson(rep->readAll()).object();
                const QJsonArray rels = obj.value(QStringLiteral("releases")).toArray();
                for (const QJsonValue &rv : rels) {
                    const QJsonObject ro = rv.toObject();
                    const QString mbid = ro.value(QStringLiteral("id")).toString();
                    if (mbid.isEmpty()) continue;
                    double w = 0.5;
                    const QJsonArray mediaArr = ro.value(QStringLiteral("media")).toArray();
                    for (const QJsonValue &mv : mediaArr) {
                        if (mv.toObject().value(QStringLiteral("track-count")).toInt(0) == m_tracks.size()) {
                            w += 2.0;
                            break;
                        }
                    }
                    releaseVotes[mbid] = releaseVotes.value(mbid, 0) + 1;
                    releaseScore[mbid] = releaseScore.value(mbid, 0.0) + w;
                }
            }
            rep->deleteLater();
        };

        if (!recordingScore.isEmpty()) {
            QStringList recs = recordingScore.keys();
            std::sort(recs.begin(), recs.end(), [&](const QString &a, const QString &b) {
                return recordingScore[a] > recordingScore[b];
            });
            fetchMbReleases(QStringLiteral("https://musicbrainz.org/ws/2/recording/%1?inc=releases+media&fmt=json").arg(recs.first()));
        }
        if (releaseVotes.isEmpty() && !releaseGroupScore.isEmpty()) {
            QStringList rgs = releaseGroupScore.keys();
            std::sort(rgs.begin(), rgs.end(), [&](const QString &a, const QString &b) {
                return releaseGroupScore[a] > releaseGroupScore[b];
            });
            fetchMbReleases(QStringLiteral("https://musicbrainz.org/ws/2/release-group/%1?inc=releases+media&fmt=json").arg(rgs.first()));
        }
    }

    auto runTrackByTrackAcoustId = [&]() -> bool {
        // Ask once for a single shared compilation Album name so tracks stay unified
        // instead of receiving each song's individual original album.
        const QString curFolderName = QFileInfo(m_tracks[0].filePath).dir().dirName();
        QString suggestedAlbum = cleanFolderQueryHint(curFolderName);
        if (suggestedAlbum.isEmpty()) suggestedAlbum = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
        if (suggestedAlbum.isEmpty()) suggestedAlbum = curFolderName;

        QString sharedAlbum = suggestedAlbum;
        if (!m_headlessAutoBatch) {
            bool albumOk = false;
            const QString enteredAlbum = FramelessDialog::getTextInput(
                this,
                tr("Custom Compilation Name"),
                tr("Enter the single Album name to apply to all tracks in this compilation\n(suggested from the folder name):"),
                suggestedAlbum,
                false,
                &albumOk);
            if (!albumOk) return false;
            if (!enteredAlbum.trimmed().isEmpty()) {
                sharedAlbum = enteredAlbum.trimmed();
            }
        }

        QProgressDialog tbProgress(tr("Recognize Tracks: identifying track by track..."), tr("Cancel"), 0, m_tracks.size(), this);
        tbProgress.setWindowModality(Qt::WindowModal);
        tbProgress.show();
        qApp->processEvents();

        int identifiedCount = 0;
        QSet<QString> uniqueArtistsLower;
        QString lastKnownArtist;
        QHash<QString, int> albumVotes;
        QHash<QString, QString> albumDisplay;
        QHash<QString, int> yearVotes;

        for (int i = 0; i < m_tracks.size(); ++i) {
            if (!selfGuard || tbProgress.wasCanceled()) return false;
            tbProgress.setValue(i);
            tbProgress.setLabelText(tr("Recognize Tracks: identifying track %1 of %2...").arg(i + 1).arg(m_tracks.size()));
            qApp->processEvents();

            QProcess proc;
            proc.start(fpcalcExe, {QStringLiteral("-json"), m_tracks[i].filePath});
            if (!proc.waitForFinished(10000) || proc.exitCode() != 0) continue;

            const QJsonObject fpObj = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
            const double durSecDouble = fpObj.value(QStringLiteral("duration")).toDouble();
            const int durationSec = static_cast<int>(std::llround(durSecDouble));
            const QString fingerprint = fpObj.value(QStringLiteral("fingerprint")).toString();
            if (durSecDouble > 0.0 && m_tracks[i].metadata.durationMs <= 0) {
                m_tracks[i].metadata.durationMs = static_cast<qint64>(durSecDouble * 1000.0);
            }
            if (durationSec <= 0 || fingerprint.isEmpty()) continue;

            if (i > 0) {
                waitNonBlockingMs(350, this);
                if (!selfGuard || tbProgress.wasCanceled()) return false;
            }

            const QByteArray postBody =
                QByteArrayLiteral("client=") + QUrl::toPercentEncoding(apiKey) +
                QByteArrayLiteral("&duration=") + QByteArray::number(durationSec) +
                QByteArrayLiteral("&fingerprint=") + QUrl::toPercentEncoding(fingerprint) +
                QByteArrayLiteral("&meta=recordings+releasegroups+releases");

            QNetworkRequest req(QUrl(QStringLiteral("https://api.acoustid.org/v2/lookup")));
            req.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
            req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
            req.setRawHeader("Accept", "application/json");
            req.setTransferTimeout(15000);

            QEventLoop loop;
            QNetworkReply *reply = netMgr.post(req, postBody);
            connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            connect(&tbProgress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
            connect(this, &QDialog::finished, reply, &QNetworkReply::abort);
            loop.exec();

            if (!selfGuard || tbProgress.wasCanceled()) {
                reply->deleteLater();
                return false;
            }

            const QByteArray respBytes = reply->readAll();
            const QNetworkReply::NetworkError netErr = reply->error();
            reply->deleteLater();
            if (netErr != QNetworkReply::NoError && respBytes.isEmpty()) continue;

            const QJsonObject respObj = QJsonDocument::fromJson(respBytes).object();
            if (respObj.value(QStringLiteral("status")).toString() == QLatin1String("error")) continue;

            const QJsonArray results = respObj.value(QStringLiteral("results")).toArray();
            QString bestTitle, bestArtist, bestYear, bestGenre, bestRecId;
            double bestRecScore = 0.0;

            for (const QJsonValue &resVal : results) {
                const QJsonObject resObj = resVal.toObject();
                const double score = resObj.value(QStringLiteral("score")).toDouble(0.0);
                if (score < 0.4 || score <= bestRecScore) continue;

                const QJsonArray recs = resObj.value(QStringLiteral("recordings")).toArray();
                for (const QJsonValue &recVal : recs) {
                    const QJsonObject recObj = recVal.toObject();
                    const QString t = recObj.value(QStringLiteral("title")).toString().trimmed();
                    if (t.isEmpty()) continue;

                    bestRecScore = score;
                    bestTitle = t;
                    bestRecId = recObj.value(QStringLiteral("id")).toString().trimmed();
                    const QJsonArray arts = recObj.value(QStringLiteral("artists")).toArray();
                    if (!arts.isEmpty()) {
                        bestArtist = arts.first().toObject().value(QStringLiteral("name")).toString().trimmed();
                    }
                    const QJsonArray rels = recObj.value(QStringLiteral("releases")).toArray();
                    QSet<QString> trackSeenAlbums;
                    for (const QJsonValue &rv : rels) {
                        const QJsonObject ro = rv.toObject();
                        const QString rTitle = ro.value(QStringLiteral("title")).toString().trimmed();
                        const int y = ro.value(QStringLiteral("date")).toObject().value(QStringLiteral("year")).toInt(0);
                        if (bestYear.isEmpty() && y > 0) bestYear = QString::number(y);
                        if (!rTitle.isEmpty()) {
                            const QString key = rTitle.toLower();
                            if (!trackSeenAlbums.contains(key)) {
                                trackSeenAlbums.insert(key);
                                albumVotes[key] += 1;
                                if (!albumDisplay.contains(key)) albumDisplay.insert(key, rTitle);
                            }
                        }
                    }
                    const QJsonArray rgs = recObj.value(QStringLiteral("releasegroups")).toArray();
                    for (const QJsonValue &rgv : rgs) {
                        const QJsonObject rgo = rgv.toObject();
                        const QString rgTitle = rgo.value(QStringLiteral("title")).toString().trimmed();
                        if (!rgTitle.isEmpty()) {
                            const QString key = rgTitle.toLower();
                            if (!trackSeenAlbums.contains(key)) {
                                trackSeenAlbums.insert(key);
                                albumVotes[key] += 1;
                                if (!albumDisplay.contains(key)) albumDisplay.insert(key, rgTitle);
                            }
                        }
                    }
                    break;
                }
            }

            // Enrich missing Year and Genre via MusicBrainz recording lookup
            if (!bestTitle.isEmpty() && !bestRecId.isEmpty() && (bestYear.isEmpty() || bestGenre.isEmpty())) {
                waitNonBlockingMs(400, this);
                if (!selfGuard || tbProgress.wasCanceled()) return false;
                QNetworkRequest mbRecReq(QUrl(QStringLiteral("https://musicbrainz.org/ws/2/recording/%1?inc=genres+tags&fmt=json").arg(bestRecId)));
                mbRecReq.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
                mbRecReq.setRawHeader("Accept", "application/json");
                mbRecReq.setTransferTimeout(10000);
                QEventLoop mbRecLoop;
                QNetworkReply *mbRecRep = netMgr.get(mbRecReq);
                connect(mbRecRep, &QNetworkReply::finished, &mbRecLoop, &QEventLoop::quit);
                connect(&tbProgress, &QProgressDialog::canceled, mbRecRep, &QNetworkReply::abort);
                connect(this, &QDialog::finished, mbRecRep, &QNetworkReply::abort);
                mbRecLoop.exec();
                if (!selfGuard || tbProgress.wasCanceled()) {
                    mbRecRep->deleteLater();
                    return false;
                }
                if (mbRecRep->error() == QNetworkReply::NoError) {
                    const QJsonObject recJson = QJsonDocument::fromJson(mbRecRep->readAll()).object();
                    if (bestYear.isEmpty()) {
                        const QString frd = recJson.value(QStringLiteral("first-release-date")).toString().left(4);
                        if (frd.size() == 4) bestYear = frd;
                    }
                    if (bestGenre.isEmpty()) {
                        const QJsonArray gArr = recJson.value(QStringLiteral("genres")).toArray();
                        if (!gArr.isEmpty()) {
                            bestGenre = toTitleCase(gArr.first().toObject().value(QStringLiteral("name")).toString().trimmed());
                        } else {
                            const QJsonArray tArr = recJson.value(QStringLiteral("tags")).toArray();
                            if (!tArr.isEmpty()) {
                                bestGenre = toTitleCase(tArr.first().toObject().value(QStringLiteral("name")).toString().trimmed());
                            }
                        }
                    }
                }
                mbRecRep->deleteLater();
            }

            if (!bestTitle.isEmpty()) {
                m_isUpdatingUi = true;
                m_tracks[i].metadata.title = bestTitle;
                if (auto *it = m_tableTracks->item(i, 1)) it->setText(bestTitle);
                if (!bestArtist.isEmpty()) {
                    m_tracks[i].metadata.artist = bestArtist;
                    if (auto *it = m_tableTracks->item(i, 2)) it->setText(bestArtist);
                    uniqueArtistsLower.insert(bestArtist.toLower());
                    lastKnownArtist = bestArtist;
                }
                if (!bestYear.isEmpty()) {
                    yearVotes[bestYear] += 1;
                    if (m_tracks[i].metadata.year.trimmed().isEmpty()) {
                        m_tracks[i].metadata.year = bestYear;
                        m_tracks[i].metadata.date = bestYear;
                        if (auto *it = m_tableTracks->item(i, 4)) it->setText(bestYear);
                    }
                }
                if (!bestGenre.isEmpty() && m_tracks[i].metadata.genre.trimmed().isEmpty()) {
                    m_tracks[i].metadata.genre = bestGenre;
                    if (auto *it = m_tableTracks->item(i, 5)) it->setText(bestGenre);
                }
                m_isUpdatingUi = false;
                ++identifiedCount;
            }
        }

        tbProgress.close();
        if (identifiedCount > 0) {
            // Check if identified tracks converge on a real consensus Album & Year from AcoustID/MusicBrainz
            QString consensusAlbum;
            int bestAlbumVotes = 0;
            for (auto it = albumVotes.cbegin(); it != albumVotes.cend(); ++it) {
                if (it.value() > bestAlbumVotes) {
                    bestAlbumVotes = it.value();
                    consensusAlbum = albumDisplay.value(it.key());
                }
            }
            const bool hasConsensusAlbum = !consensusAlbum.isEmpty() &&
                (bestAlbumVotes >= qMax(2, (identifiedCount + 1) / 2) || (identifiedCount == 1 && bestAlbumVotes == 1));
            const QString finalAlbum = hasConsensusAlbum ? consensusAlbum : sharedAlbum;

            QString consensusYear;
            int bestYearVotes = 0;
            for (auto it = yearVotes.cbegin(); it != yearVotes.cend(); ++it) {
                if (it.value() > bestYearVotes) {
                    bestYearVotes = it.value();
                    consensusYear = it.key();
                }
            }

            const bool multiArtist = (uniqueArtistsLower.size() >= 2);
            m_isUpdatingUi = true;
            if (!finalAlbum.isEmpty()) {
                if (m_txtAlbum) m_txtAlbum->setText(finalAlbum);
                for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
                    m_tracks[i].metadata.album = finalAlbum;
                    m_tracks[i].metadata.isCompilation = multiArtist;
                    if (auto *it = m_tableTracks->item(i, 3)) it->setText(finalAlbum);
                }
            }
            if (!consensusYear.isEmpty() && m_txtYear && (m_txtYear->text().trimmed().isEmpty() || hasConsensusAlbum)) {
                m_txtYear->setText(consensusYear);
            }
            if (m_chkCompilation) m_chkCompilation->setChecked(multiArtist);
            if (multiArtist) {
                if (m_txtAlbumArtist) m_txtAlbumArtist->setText(QStringLiteral("Various Artists"));
                if (m_txtArtist) m_txtArtist->setEnabled(false);
            } else if (!lastKnownArtist.isEmpty()) {
                if (m_txtAlbumArtist) m_txtAlbumArtist->setText(lastKnownArtist);
                if (m_txtArtist) {
                    m_txtArtist->setText(lastKnownArtist);
                    m_txtArtist->setEnabled(true);
                }
            }
            m_isUpdatingUi = false;

            // Stage folder & file renames only when computed names actually differ
            if (!m_txtAlbum->text().trimmed().isEmpty() && !effectiveAlbumArtist().isEmpty() && !m_folderManuallyEdited) {
                const QString patternFolder = computePatternFolderName(m_cmbFolderPattern ? m_cmbFolderPattern->currentIndex() : 1);
                if (!patternFolder.isEmpty() && patternFolder != curFolderName) {
                    syncDirectFolderNameFromPattern();
                    if (!m_trackEditMode) setFolderActionStaged(true);
                } else {
                    setFolderActionStaged(false);
                }
            }
            int filesDiff = 0;
            for (int i = 0; i < m_tracks.size(); ++i) {
                if (QFileInfo(m_tracks[i].filePath).fileName() != computeTargetFileName(i)) {
                    ++filesDiff;
                }
            }
            setFilesActionStaged(!m_trackEditMode && filesDiff > 0);

            syncTrackEditorFromCurrentRow();
            updateLivePreviews();
            checkIfModified();
        }
        if (!m_suppressOnlineSuccessPopup) {
            FramelessDialog::showMessage(
                this,
                tr("Track-by-Track Complete"),
                tr("Identified %1 of %2 track(s) via AcoustID.\n\nReview the table and click 'Apply Changes' to write to disk.")
                    .arg(identifiedCount).arg(m_tracks.size()),
                identifiedCount > 0 ? FramelessDialog::MessageSeverity::Info : FramelessDialog::MessageSeverity::Warning);
        }
        return identifiedCount > 0;
    };

    if (releaseVotes.isEmpty()) {
        progress.close();
        if (!m_headlessAutoBatch && !isFallback) {
            if (!recordingScore.isEmpty()) {
                if (FramelessDialog::askConfirmation(
                        this,
                        tr("No Album Edition Found"),
                        tr("AcoustID found %1 matching track candidate(s) (best confidence: %2%), but could not group them into a single MusicBrainz album release.\n\nTry identifying each track individually?")
                            .arg(totalAcoustIdResults)
                            .arg(static_cast<int>(std::llround(maxScoreSeen * 100.0))),
                        tr("Identify Track by Track"),
                        tr("Cancel"))) {
                    return runTrackByTrackAcoustId();
                }
                return false;
            }
            QString reason;
            if (fpcalcSuccessCount == 0) {
                reason = tr("fpcalc could not generate an audio fingerprint from the sampled tracks.");
            } else if (networkSuccessCount == 0 && !lastNetErr.isEmpty()) {
                reason = tr("Could not reach AcoustID:\n%1").arg(lastNetErr);
            } else if (totalAcoustIdResults == 0) {
                reason = tr("AcoustID has no matching fingerprint in its database for these tracks.");
            } else {
                reason = tr("AcoustID matched the audio (best confidence: %1%), but those fingerprints have no MusicBrainz recording or release linked in AcoustID's database.")
                             .arg(static_cast<int>(std::llround(maxScoreSeen * 100.0)));
            }
            FramelessDialog::showMessage(
                this,
                tr("Recognize Tracks — No Match"),
                reason,
                FramelessDialog::MessageSeverity::Info);
        }
        return false;
    }

    QStringList sortedMbids = releaseVotes.keys();
    std::sort(sortedMbids.begin(), sortedMbids.end(), [&](const QString &a, const QString &b) {
        if (releaseVotes[a] != releaseVotes[b]) return releaseVotes[a] > releaseVotes[b];
        return releaseScore[a] > releaseScore[b];
    });

    // 4. Fetch top candidate releases (up to 4) from MusicBrainz and verify track counts/durations
    struct DeepCandidate {
        QString mbid;
        QJsonObject relObj;
        int bestDiscIdx = 0;
        int discTrackCount = 0;
        int durationMatches = 0;
        bool exactTrackCount = false;
        int votes = 0;
        double score = 0.0;
        QString label;
    };
    QList<DeepCandidate> candidates;
    const int maxCandidates = qMin(4, sortedMbids.size());

    for (int cIdx = 0; cIdx < maxCandidates; ++cIdx) {
        if (!selfGuard || progress.wasCanceled()) return false;
        if (cIdx > 0) {
            waitNonBlockingMs(400, this);
            if (!selfGuard || progress.wasCanceled()) return false;
        }
        const QString candMbid = sortedMbids[cIdx];
        progress.setLabelText(tr("Recognize Tracks: verifying candidate %1 of %2 on MusicBrainz...")
                                  .arg(cIdx + 1).arg(maxCandidates));
        qApp->processEvents();

        const QString mbUrl = QStringLiteral("https://musicbrainz.org/ws/2/release/%1?inc=recordings+artist-credits+genres+tags&fmt=json").arg(candMbid);
        QNetworkRequest mbReq((QUrl(mbUrl)));
        mbReq.setHeader(QNetworkRequest::UserAgentHeader, userAgent);
        mbReq.setRawHeader("Accept", "application/json");
        mbReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        mbReq.setTransferTimeout(20000);

        QEventLoop mbLoop;
        QNetworkReply *mbReply = netMgr.get(mbReq);
        connect(mbReply, &QNetworkReply::finished, &mbLoop, &QEventLoop::quit);
        connect(&progress, &QProgressDialog::canceled, mbReply, &QNetworkReply::abort);
        connect(this, &QDialog::finished, mbReply, &QNetworkReply::abort);
        mbLoop.exec();

        if (!selfGuard || progress.wasCanceled()) {
            mbReply->deleteLater();
            return false;
        }

        const QByteArray mbBytes = mbReply->readAll();
        const QNetworkReply::NetworkError mbErr = mbReply->error();
        mbReply->deleteLater();
        if (mbErr != QNetworkReply::NoError || mbBytes.isEmpty()) continue;

        const QJsonObject relObj = QJsonDocument::fromJson(mbBytes).object();
        const QJsonArray media = relObj.value(QStringLiteral("media")).toArray();
        if (media.isEmpty()) continue;

        int bestDiscIdx = 0;
        int bestDurationMatches = -1;
        int bestDiscDiff = 999;
        for (int d = 0; d < media.size(); ++d) {
            const QJsonArray trks = media[d].toObject().value(QStringLiteral("tracks")).toArray();
            int durMatches = 0;
            QVector<bool> used(trks.size(), false);
            for (int i = 0; i < m_tracks.size(); ++i) {
                const qint64 localDur = m_tracks[i].metadata.durationMs;
                if (localDur <= 0) continue;
                qint64 bestD = 8000;
                int hit = -1;
                for (int j = 0; j < trks.size(); ++j) {
                    if (used[j]) continue;
                    const qint64 mbDur = trks[j].toObject().value(QStringLiteral("length")).toVariant().toLongLong();
                    if (mbDur > 0 && std::abs(mbDur - localDur) < bestD) {
                        bestD = std::abs(mbDur - localDur);
                        hit = j;
                    }
                }
                if (hit >= 0) {
                    used[hit] = true;
                    ++durMatches;
                }
            }
            const int diff = std::abs(trks.size() - m_tracks.size());
            if (durMatches > bestDurationMatches || (durMatches == bestDurationMatches && diff < bestDiscDiff)) {
                bestDurationMatches = durMatches;
                bestDiscDiff = diff;
                bestDiscIdx = d;
            }
        }

        const int discTrkCount = media[bestDiscIdx].toObject().value(QStringLiteral("tracks")).toArray().size();
        const QString candTitle = relObj.value(QStringLiteral("title")).toString();
        const QString candYear = relObj.value(QStringLiteral("date")).toString().left(4);
        QString candArtist;
        const QJsonArray ac = relObj.value(QStringLiteral("artist-credit")).toArray();
        if (!ac.isEmpty()) candArtist = ac.first().toObject().value(QStringLiteral("name")).toString();
        const QString candCountry = relObj.value(QStringLiteral("country")).toString();

        DeepCandidate dc;
        dc.mbid = candMbid;
        dc.relObj = relObj;
        dc.bestDiscIdx = bestDiscIdx;
        dc.discTrackCount = discTrkCount;
        dc.durationMatches = qMax(0, bestDurationMatches);
        dc.exactTrackCount = (discTrkCount == m_tracks.size());
        dc.votes = releaseVotes.value(candMbid, 0);
        dc.score = releaseScore.value(candMbid, 0.0);
        dc.label = QStringLiteral("%1 — %2%3%4 • %5 track(s) (duration match %6/%7)")
                       .arg(candArtist.isEmpty() ? tr("Unknown") : candArtist,
                            candTitle.isEmpty() ? tr("Unknown") : candTitle,
                            candYear.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(candYear),
                            candCountry.isEmpty() ? QString() : QStringLiteral(" [%1]").arg(candCountry))
                       .arg(discTrkCount)
                       .arg(dc.durationMatches)
                       .arg(m_tracks.size());
        candidates.append(dc);
    }

    progress.close();

    if (candidates.isEmpty()) {
        if (!m_headlessAutoBatch) {
            FramelessDialog::showMessage(
                this,
                tr("MusicBrainz Connection Issue"),
                tr("AcoustID found candidate releases, but MusicBrainz metadata could not be fetched."),
                FramelessDialog::MessageSeverity::Warning);
        }
        return false;
    }

    std::sort(candidates.begin(), candidates.end(), [](const DeepCandidate &a, const DeepCandidate &b) {
        if (a.exactTrackCount != b.exactTrackCount) return a.exactTrackCount > b.exactTrackCount;
        if (a.durationMatches != b.durationMatches) return a.durationMatches > b.durationMatches;
        if (a.votes != b.votes) return a.votes > b.votes;
        return a.score > b.score;
    });

    int chosenCandIdx = 0;
    const DeepCandidate &topCand = candidates.first();
    const bool needsConfirmation = (!topCand.exactTrackCount || topCand.durationMatches < m_tracks.size() || candidates.size() > 1);
    if (needsConfirmation) {
        if (m_headlessAutoBatch && (!topCand.exactTrackCount || topCand.durationMatches < m_tracks.size())) {
            return false;
        }
        if (!m_headlessAutoBatch) {
            FramelessDialog pickDlg(this);
            pickDlg.setDialogTitle(tr("Recognize Tracks — Confirm Edition"));
            pickDlg.setResizable(false);
            pickDlg.setMinimumWidth(520);

            const bool isDark = ThemeManager::isDarkTheme();
            const QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
            const QString inputBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#ffffff");
            const QString inputBorder = isDark ? QStringLiteral("#353b44") : QStringLiteral("#cbd5e1");
            const QString btnBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#f1f5f9");
            const QString btnHover = isDark ? QStringLiteral("#353b44") : QStringLiteral("#e2e8f0");
            const QString accentSolid = isDark ? QStringLiteral("#2563eb") : QStringLiteral("#0284c7");
            const QString accentHover = isDark ? QStringLiteral("#1d4ed8") : QStringLiteral("#0369a1");

            QVBoxLayout *lay = pickDlg.contentLayout();
            lay->setSpacing(12);
            lay->setContentsMargins(18, 12, 18, 16);

            auto *lblPrompt = new QLabel(
                tr("Select the matching edition (%1 local tracks), or use Track-by-Track for compilations and mixed folders:")
                    .arg(m_tracks.size()),
                &pickDlg);
            lblPrompt->setWordWrap(true);
            lblPrompt->setStyleSheet(QStringLiteral("color: %1; font-size: 13px;").arg(textCol));
            lay->addWidget(lblPrompt);

            auto *cmbEditions = new QComboBox(&pickDlg);
            cmbEditions->setMinimumHeight(32);
            for (const auto &c : candidates) cmbEditions->addItem(c.label);
            cmbEditions->setStyleSheet(QStringLiteral(
                "QComboBox { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 4px 10px; font-size: 13px; }")
                .arg(inputBg, textCol, inputBorder));
            lay->addWidget(cmbEditions);

            bool wantTrackByTrack = false;
            auto *btnRow = new QHBoxLayout();
            btnRow->setSpacing(8);

            auto *btnTrackByTrack = new QPushButton(tr("🔎 Identify Track by Track"), &pickDlg);
            btnTrackByTrack->setCursor(Qt::PointingHandCursor);
            btnTrackByTrack->setMinimumHeight(32);
            btnTrackByTrack->setStyleSheet(QStringLiteral(
                "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 14px; font-weight: 600; font-size: 12px; }"
                "QPushButton:hover { background-color: %4; border-color: %5; }")
                .arg(btnBg, textCol, inputBorder, btnHover, accentSolid));
            connect(btnTrackByTrack, &QPushButton::clicked, &pickDlg, [&]() {
                wantTrackByTrack = true;
                pickDlg.accept();
            });
            btnRow->addWidget(btnTrackByTrack);
            btnRow->addStretch();

            auto *btnCancel = new QPushButton(tr("Cancel"), &pickDlg);
            btnCancel->setCursor(Qt::PointingHandCursor);
            btnCancel->setMinimumHeight(32);
            btnCancel->setStyleSheet(QStringLiteral(
                "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 14px; font-size: 12px; }"
                "QPushButton:hover { background-color: %4; }")
                .arg(btnBg, textCol, inputBorder, btnHover));
            connect(btnCancel, &QPushButton::clicked, &pickDlg, &QDialog::reject);
            btnRow->addWidget(btnCancel);

            auto *btnApplyEd = new QPushButton(tr("Select Edition"), &pickDlg);
            btnApplyEd->setCursor(Qt::PointingHandCursor);
            btnApplyEd->setMinimumHeight(32);
            btnApplyEd->setDefault(true);
            btnApplyEd->setStyleSheet(QStringLiteral(
                "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; border-radius: 6px; padding: 6px 16px; font-weight: bold; font-size: 12px; }"
                "QPushButton:hover { background-color: %2; }")
                .arg(accentSolid, accentHover));
            connect(btnApplyEd, &QPushButton::clicked, &pickDlg, &QDialog::accept);
            btnRow->addWidget(btnApplyEd);

            lay->addLayout(btnRow);

            if (pickDlg.exec() != QDialog::Accepted) return false;
            if (wantTrackByTrack) {
                return runTrackByTrackAcoustId();
            }
            chosenCandIdx = qBound(0, cmbEditions->currentIndex(), candidates.size() - 1);
        }
    }

    const DeepCandidate &chosen = candidates[chosenCandIdx];
    const QString chosenMbid = chosen.mbid;
    const QJsonObject relObj = chosen.relObj;
    const QJsonArray media = relObj.value(QStringLiteral("media")).toArray();
    const int bestDiscIdx = chosen.bestDiscIdx;

    m_lastMatchedReleaseMbid = chosenMbid;
    const QString foundTitle = relObj.value(QStringLiteral("title")).toString();
    const QString foundYear = relObj.value(QStringLiteral("date")).toString().left(4);
    QString foundAlbumArtist;
    const QJsonArray artistCredits = relObj.value(QStringLiteral("artist-credit")).toArray();
    if (!artistCredits.isEmpty()) {
        foundAlbumArtist = artistCredits.first().toObject().value(QStringLiteral("name")).toString();
    }

    QString foundGenre;
    const QJsonArray genresArr = relObj.value(QStringLiteral("genres")).toArray();
    if (!genresArr.isEmpty()) {
        foundGenre = toTitleCase(genresArr.first().toObject().value(QStringLiteral("name")).toString());
    } else {
        const QJsonArray tagsArr = relObj.value(QStringLiteral("tags")).toArray();
        if (!tagsArr.isEmpty()) {
            foundGenre = toTitleCase(tagsArr.first().toObject().value(QStringLiteral("name")).toString());
        }
    }

    m_isUpdatingUi = true;
    const bool isVA = foundAlbumArtist.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) == 0;
    if (!foundAlbumArtist.isEmpty()) m_txtAlbumArtist->setText(foundAlbumArtist);
    if (!isVA && !foundAlbumArtist.isEmpty()) m_txtArtist->setText(foundAlbumArtist);
    m_txtArtist->setEnabled(!isVA);
    if (m_chkCompilation) m_chkCompilation->setChecked(isVA);
    if (!foundTitle.isEmpty()) m_txtAlbum->setText(foundTitle);
    if (!foundYear.isEmpty()) m_txtYear->setText(foundYear);
    if (!foundGenre.isEmpty()) m_txtGenre->setText(foundGenre);
    if (media.size() > 1) {
        m_hasMixedDiscs = false;
        if (m_txtDisc) {
            m_txtDisc->setPlaceholderText(tr("e.g. 1/2"));
            m_txtDisc->setText(QStringLiteral("%1/%2").arg(bestDiscIdx + 1).arg(media.size()));
        }
    }

    const QJsonArray mbTracks = media[bestDiscIdx].toObject().value(QStringLiteral("tracks")).toArray();
    QVector<bool> mbUsed(mbTracks.size(), false);
    int tracksApplied = 0;

    for (int i = 0; i < m_tableTracks->rowCount() && i < m_tracks.size(); ++i) {
        int chosenTrackIdx = -1;
        const qint64 localDur = m_tracks[i].metadata.durationMs;
        if (localDur > 0) {
            qint64 bestDurDiff = 8000;
            for (int j = 0; j < mbTracks.size(); ++j) {
                if (mbUsed[j]) continue;
                const qint64 mbDur = mbTracks[j].toObject().value(QStringLiteral("length")).toVariant().toLongLong();
                if (mbDur > 0) {
                    const qint64 d = std::abs(mbDur - localDur);
                    if (d < bestDurDiff) {
                        bestDurDiff = d;
                        chosenTrackIdx = j;
                    }
                }
            }
        }
        if (chosenTrackIdx < 0 && mbTracks.size() == m_tracks.size() && i < mbTracks.size() && !mbUsed[i]) {
            chosenTrackIdx = i;
        }
        if (chosenTrackIdx < 0 || chosenTrackIdx >= mbTracks.size()) continue;
        mbUsed[chosenTrackIdx] = true;

        const QJsonObject trackObj = mbTracks[chosenTrackIdx].toObject();
        const QString tTitle = trackObj.value(QStringLiteral("title")).toString();
        if (!tTitle.isEmpty()) {
            m_tracks[i].metadata.title = tTitle;
            if (auto *it = m_tableTracks->item(i, 1)) { it->setText(tTitle); tracksApplied++; }
        }
        const QJsonArray tAc = trackObj.value(QStringLiteral("artist-credit")).toArray();
        if (!tAc.isEmpty()) {
            const QString tArtist = tAc.first().toObject().value(QStringLiteral("name")).toString();
            if (!tArtist.isEmpty()) {
                m_tracks[i].metadata.artist = tArtist;
                if (auto *it = m_tableTracks->item(i, 2)) it->setText(tArtist);
            }
        } else if (!isVA && !foundAlbumArtist.isEmpty()) {
            m_tracks[i].metadata.artist = foundAlbumArtist;
            if (auto *it = m_tableTracks->item(i, 2)) it->setText(foundAlbumArtist);
        }
        if (!foundTitle.isEmpty()) {
            m_tracks[i].metadata.album = foundTitle;
            if (auto *it = m_tableTracks->item(i, 3)) it->setText(foundTitle);
        }
        if (!foundYear.isEmpty()) {
            m_tracks[i].metadata.year = foundYear;
            m_tracks[i].metadata.date = foundYear;
            if (auto *it = m_tableTracks->item(i, 4)) it->setText(foundYear);
        }
        if (!foundGenre.isEmpty()) {
            m_tracks[i].metadata.genre = foundGenre;
            if (auto *it = m_tableTracks->item(i, 5)) it->setText(foundGenre);
        }
        if (media.size() > 1) {
            m_tracks[i].metadata.discNumber = QStringLiteral("%1/%2").arg(bestDiscIdx + 1).arg(media.size());
        }
        const int posNum = trackObj.value(QStringLiteral("position")).toInt(chosenTrackIdx + 1);
        const QString numStr = QString("%1").arg(posNum, 2, 10, QChar('0'));
        m_tracks[i].metadata.trackNumber = numStr;
        if (auto *it = m_tableTracks->item(i, 0)) it->setText(numStr);
    }
    m_isUpdatingUi = false;

    sortTracksByDiscAndTrack();

    // Stage folder & file renames only when computed names actually differ from disk
    if (!m_txtAlbum->text().trimmed().isEmpty() && !effectiveAlbumArtist().isEmpty()) {
        const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
        if (!m_folderManuallyEdited) {
            const QString patternFolder = computePatternFolderName(m_cmbFolderPattern ? m_cmbFolderPattern->currentIndex() : 1);
            if (!patternFolder.isEmpty() && patternFolder != curFolder) {
                syncDirectFolderNameFromPattern();
                if (!m_trackEditMode) setFolderActionStaged(true);
            } else {
                setFolderActionStaged(false);
            }
        }
    }
    int deepFilesDiff = 0;
    for (int i = 0; i < m_tracks.size(); ++i) {
        if (QFileInfo(m_tracks[i].filePath).fileName() != computeTargetFileName(i)) {
            ++deepFilesDiff;
        }
    }
    setFilesActionStaged(!m_trackEditMode && deepFilesDiff > 0);

    syncTrackEditorFromCurrentRow();
    updateLivePreviews();
    checkIfModified();

    if (!m_suppressOnlineSuccessPopup && !m_headlessAutoBatch) {
        QString successMsg = tr("Audio fingerprint matched on AcoustID / MusicBrainz!\n"
                                "• Album Artist: %1\n"
                                "• Album: %2\n"
                                "• Year: %3\n"
                                "• Track titles populated: %4 of %5")
                                 .arg(foundAlbumArtist, foundTitle, foundYear)
                                 .arg(tracksApplied)
                                 .arg(m_tableTracks->rowCount());
        if (hasPendingFolderRename()) {
            successMsg += QStringLiteral("\n") + tr("• Folder rename prepared: %1").arg(computeTargetFolderName());
        }
        const int fileRenames = pendingFileRenameCount();
        if (fileRenames > 0) {
            successMsg += QStringLiteral("\n") + tr("• %1 track filename(s) prepared for rename").arg(fileRenames);
        }
        successMsg += QStringLiteral("\n\n") + tr("Review the changes and click 'Apply Changes' to write to disk.");
        FramelessDialog::showMessage(this, tr("Track Recognition Complete"), successMsg, FramelessDialog::MessageSeverity::Info);
    }
    return true;
}

void AudioTagDialog::onAutoFixAlbumClicked()
{
    if (m_tracks.isEmpty()) return;

    // 1. Unified pre-audit + zero-network local cleanup (identical to batch Auto-Fix)
    const AudioAlbumAuditor::AuditReport preAudit = runLiveAlbumAudit(true);
    const bool localFixed = applySafeLocalTagCleanup(preAudit);
    const AudioAlbumAuditor::AuditReport midAudit = localFixed ? runLiveAlbumAudit(true) : preAudit;

    // 2. Query MusicBrainz online when actionable tag issues remain (including duplicate track numbers to resolve multi-disc releases)
    const bool needsTags = needsMusicBrainzTagLookup(midAudit);
    m_lastMatchedReleaseMbid.clear();
    if (needsTags && midAudit.artistMode != AudioAlbumAuditor::ArtistMode::NeedsSupervision) {
        m_suppressOnlineSuccessPopup = true;
        onSearchOnlineTagsClicked();
        m_suppressOnlineSuccessPopup = false;
    }

    // 3. Unified cover resolution pipeline (identical to batch Auto-Fix):
    //    partial embedded -> hi-res folder cover -> online HD (CAA/Deezer/iTunes) -> low-res folder fallback.
    AutoFixCoverResult coverRes;
    const bool noCoverExempt = (m_chkNoCoverAvailable && m_chkNoCoverAvailable->isChecked());
    if (!noCoverExempt && midAudit.tracksWithEmbeddedCover < m_tracks.size() && m_newCoverPath.isEmpty()) {
        coverRes = resolveAutoFixCover(midAudit.tracksWithEmbeddedCover,
                                       effectiveAlbumArtist(),
                                       m_txtAlbum ? m_txtAlbum->text().trimmed() : QString(),
                                       m_txtYear ? m_txtYear->text().trimmed() : QString());
        if (coverRes.found && !coverRes.coverPath.isEmpty()) {
            m_newCoverPath = coverRes.coverPath;
            m_removeCover = false;
            m_appendNewCover = false;
            updateCoverPreview();
        }
    }
    const bool coverPropagated = coverRes.found && coverRes.fromEmbedded;
    const bool coverFromFolder = coverRes.found && coverRes.fromFolder;
    const bool coverAutoDownloaded = coverRes.found && coverRes.isOnline;

    // 4. Stage clean folder & file naming previews ONLY when names actually differ from target
    if (!m_txtAlbum->text().trimmed().isEmpty() && !effectiveAlbumArtist().isEmpty()) {
        const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
        if (!m_folderManuallyEdited) {
            const QString patternFolder = computePatternFolderName(m_cmbFolderPattern ? m_cmbFolderPattern->currentIndex() : 1);
            if (!patternFolder.isEmpty() && patternFolder != curFolder) {
                syncDirectFolderNameFromPattern();
                if (!m_trackEditMode) setFolderActionStaged(true);
            } else {
                setFolderActionStaged(false);
            }
        }
        int filesDiff = 0;
        for (int i = 0; i < m_tracks.size(); ++i) {
            if (QFileInfo(m_tracks[i].filePath).fileName() != computeTargetFileName(i)) {
                ++filesDiff;
            }
        }
        setFilesActionStaged(!m_trackEditMode && filesDiff > 0);
    }
    updateLivePreviews();
    checkIfModified();

    // 5. Unified post-audit via AudioAlbumAuditor so Auto-Fix NEVER contradicts Info/Tags badges
    const AudioAlbumAuditor::AuditReport postAudit = runLiveAlbumAudit(true);
    QStringList remainingIssues;
    if (postAudit.tagHealth != AudioAlbumAuditor::Health::Good) {
        for (const QString &note : postAudit.tagNotes) {
            remainingIssues << QStringLiteral("• %1").arg(note);
        }
        if (postAudit.tagNotes.isEmpty()) {
            remainingIssues << tr("• Tag inconsistencies require manual review");
        }
    }
    const bool hasCoverReady = !m_newCoverPath.isEmpty()
        || (postAudit.tracksWithEmbeddedCover == m_tracks.size())
        || noCoverExempt;
    if (!hasCoverReady) {
        remainingIssues << tr("• Cover art was not found automatically — use Download or Browse in the Cover tab");
    }
    if (postAudit.fileHealth != AudioAlbumAuditor::Health::Good && !m_filesActionStaged) {
        for (const QString &note : postAudit.fileNotes) {
            remainingIssues << QStringLiteral("• %1").arg(note);
        }
    }
    if (postAudit.folderHealth != AudioAlbumAuditor::Health::Good && !m_folderActionStaged) {
        for (const QString &note : postAudit.folderNotes) {
            remainingIssues << QStringLiteral("• %1").arg(note);
        }
    }

    const bool hasPendingChanges = hasTagFieldChanges() || hasPendingFolderRename() ||
                                   (pendingFileRenameCount() > 0) || !m_newCoverPath.isEmpty() || m_removeCover;

    if (remainingIssues.isEmpty() && !hasPendingChanges) {
        FramelessDialog::showMessage(
            this,
            tr("Album Already in Order"),
            tr("All tags, cover art, folder name, and track filenames are already complete and properly formatted. No changes are needed."),
            FramelessDialog::MessageSeverity::Info);
    } else if (remainingIssues.isEmpty()) {
        QStringList stagedSummary;
        if (hasTagFieldChanges()) stagedSummary << tr("• Tags updated in preview");
        if (coverPropagated) stagedSummary << tr("• Existing embedded cover prepared to apply to all tracks");
        if (coverFromFolder) stagedSummary << tr("• Local folder cover prepared to embed in all tracks");
        if (coverAutoDownloaded) stagedSummary << tr("• Official cover art downloaded in preview");
        if (hasPendingFolderRename()) stagedSummary << tr("• Folder rename prepared: %1").arg(computeTargetFolderName());
        const int fileRenames = pendingFileRenameCount();
        if (fileRenames > 0) stagedSummary << tr("• %1 track filename(s) prepared for rename").arg(fileRenames);

        QString msg = tr("Album is ready!");
        if (!stagedSummary.isEmpty()) {
            msg += QStringLiteral("\n\n") + stagedSummary.join(QLatin1Char('\n'));
        }
        msg += QStringLiteral("\n\n") + tr("Review the changes and click 'Apply Changes' to write to disk.");
        FramelessDialog::showMessage(this, tr("Auto-Fix Ready"), msg, FramelessDialog::MessageSeverity::Info);
    } else {
        const QString msg = tr("Automatic fix could not complete everything. Please check manually:\n\n%1\n\nYou can still edit any tab manually before clicking 'Apply Changes'.")
            .arg(remainingIssues.join(QLatin1Char('\n')));
        FramelessDialog::showMessage(this, tr("Manual Review Needed"), msg, FramelessDialog::MessageSeverity::Warning);
    }
}

AudioTagDialog::AutoFixCoverResult AudioTagDialog::resolveAutoFixCover(int tracksWithEmbeddedCover,
                                                                       const QString &artist,
                                                                       const QString &album,
                                                                       const QString &year)
{
    AutoFixCoverResult res;
    if (m_tracks.isEmpty()) return res;

    // Helper: scan a directory for the highest-priority local cover image (preferring cover/folder/front >= 400px).
    auto findBestLocalCover = [](const QDir &dir) -> QString {
        const QFileInfoList imgs = dir.entryInfoList(
            {QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.png"), QStringLiteral("*.webp")},
            QDir::Files | QDir::NoSymLinks, QDir::Name);
        QString bestPath;
        int bestScore = -1000;
        for (const QFileInfo &fi : imgs) {
            QImageReader reader(fi.absoluteFilePath());
            const QSize sz = reader.size();
            if (!sz.isValid() || sz.width() < 64 || sz.height() < 64) continue;
            const QString stem = fi.completeBaseName().toLower();
            int score = 20;
            if (stem == QLatin1String("cover") || stem == QLatin1String("folder") || stem == QLatin1String("front")) {
                score = 100;
            } else if (stem.contains(QLatin1String("front")) || stem.contains(QLatin1String("cover")) || stem.contains(QLatin1String("folder"))) {
                score = 60;
            } else if (stem.contains(QLatin1String("back")) || stem.contains(QLatin1String("inlay")) ||
                       stem.contains(QLatin1String("booklet")) || stem.contains(QLatin1String("obi"))) {
                score = -20;
            }
            if (qMin(sz.width(), sz.height()) >= 400) score += 40;
            if (score > bestScore) {
                bestScore = score;
                bestPath = fi.absoluteFilePath();
            }
        }
        return bestPath;
    };

    // Inspect local folder cover, common artwork subfolders (Artwork/, Covers/, Scans/), and parent folder for CD/Disc.
    const QDir albumDir = QFileInfo(m_tracks[0].filePath).dir();
    QString localCover = findBestLocalCover(albumDir);
    if (localCover.isEmpty()) {
        static const QSet<QString> kArtSubdirs = {
            QStringLiteral("artwork"), QStringLiteral("artworks"), QStringLiteral("art"),
            QStringLiteral("covers"), QStringLiteral("cover"), QStringLiteral("scans"),
            QStringLiteral("scan"), QStringLiteral("booklet")
        };
        const QFileInfoList subDirs = albumDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo &sd : subDirs) {
            if (!kArtSubdirs.contains(sd.fileName().toLower())) continue;
            const QString cand = findBestLocalCover(QDir(sd.absoluteFilePath()));
            if (!cand.isEmpty()) {
                localCover = cand;
                break;
            }
        }
    }
    if (localCover.isEmpty()) {
        const QString dirLow = albumDir.dirName().toLower();
        if (dirLow.startsWith(QLatin1String("cd")) || dirLow.startsWith(QLatin1String("disc")) || dirLow.startsWith(QLatin1String("disk"))) {
            QDir parentDir = albumDir;
            if (parentDir.cdUp()) localCover = findBestLocalCover(parentDir);
        }
    }
    if (localCover.isEmpty() && !m_selectedFolderCoverPath.isEmpty() && QFileInfo::exists(m_selectedFolderCoverPath)) {
        localCover = m_selectedFolderCoverPath;
    }

    QSize localSz;
    bool localHiRes = false;
    if (!localCover.isEmpty()) {
        localSz = QImageReader(localCover).size();
        localHiRes = localSz.isValid() && qMin(localSz.width(), localSz.height()) >= 400;
    }

    // 1. Propagate existing embedded cover from a track that already has one — unless it is low-res (< 400px)
    //    while a hi-res (>= 400px) folder cover is already sitting right next to the tracks.
    if (tracksWithEmbeddedCover > 0 && tracksWithEmbeddedCover < m_tracks.size()
        && stageExistingEmbeddedCoverToAllTracks() && !m_newCoverPath.isEmpty()) {
        const QSize embSz = QImageReader(m_newCoverPath).size();
        const bool embHiRes = embSz.isValid() && qMin(embSz.width(), embSz.height()) >= 400;
        if (embHiRes || !localHiRes) {
            res.found = true;
            res.fromEmbedded = true;
            res.coverPath = m_newCoverPath;
            res.coverSize = embSz;
            return res;
        }
        // Embedded cover is tiny (< 400px) while local folder cover is HD (>= 400px): prefer the HD folder cover.
        m_newCoverPath.clear();
    }

    // 2. Use adjacent hi-res local folder cover immediately (zero network required).
    if (!localCover.isEmpty() && localHiRes) {
        res.found = true;
        res.fromFolder = true;
        res.coverPath = localCover;
        res.coverSize = localSz;
        return res;
    }

    // 3. Try online HD cover with multi-source visual dHash verification (CAA + Deezer + iTunes + optional local ref).
    QString caaPath;
    if (!m_lastMatchedReleaseMbid.isEmpty()) {
        downloadCoverFromMusicBrainzRelease(m_lastMatchedReleaseMbid, caaPath);
    }
    QString onlineCoverPath;
    bool visuallyVerified = false;
    bool fetched = false;
    if ((!AudioAlbumAuditor::isJunkTagValue(artist) && !AudioAlbumAuditor::isJunkTagValue(album))
        || !caaPath.isEmpty()) {
        fetched = downloadBestOnlineCover(artist, album, year, onlineCoverPath,
                                          &visuallyVerified, localCover, caaPath);
    }
    if (fetched && !onlineCoverPath.isEmpty() && QFileInfo::exists(onlineCoverPath)) {
        res.found = true;
        res.isOnline = true;
        res.visuallyVerified = visuallyVerified;
        res.coverPath = onlineCoverPath;
        res.coverSize = QImageReader(onlineCoverPath).size();
        return res;
    }

    // 4. Fallback to low-res local folder cover if online lookup found nothing.
    if (!localCover.isEmpty()) {
        res.found = true;
        res.fromFolder = true;
        res.coverPath = localCover;
        res.coverSize = localSz;
        return res;
    }

    return res;
}

AudioTagDialog::AutoFixProposal AudioTagDialog::analyzeAutoFixProposal(bool forceTagVerify,
                                                                       const DirectorOrder *directorOrder)
{
    AutoFixProposal prop;
    if (m_tracks.isEmpty()) {
        prop.confidence = AutoFixProposal::Confidence::Error;
        prop.reason = tr("No audio tracks found");
        return prop;
    }

    prop.beforeArtist = effectiveAlbumArtist();
    prop.beforeAlbum = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
    prop.beforeYear = m_txtYear ? m_txtYear->text().trimmed() : QString();

    if (m_chkIgnoreWarnings && m_chkIgnoreWarnings->isChecked()) {
        prop.proposedArtist = prop.beforeArtist;
        prop.proposedAlbum = prop.beforeAlbum;
        prop.proposedYear = prop.beforeYear;
        prop.confidence = AutoFixProposal::Confidence::Verified100;
        prop.alreadyComplete = true;
        prop.reason = tr("Ignored by user");
        return prop;
    }

    // 1. Unified pre-audit + zero-network local cleanup (identical to single-album Auto-Fix)
    const AudioAlbumAuditor::AuditReport preAudit = runLiveAlbumAudit(true);
    const bool localFixed = applySafeLocalTagCleanup(preAudit);
    const AudioAlbumAuditor::AuditReport midAudit = localFixed ? runLiveAlbumAudit(true) : preAudit;

    // 2. Artist classification: obey DirectorOrder first when provided, else AudioAlbumAuditor
    if (directorOrder && directorOrder->needsArtistSupervision) {
        prop.artistClass = AutoFixProposal::ArtistClass::NeedsSupervision;
    } else if (directorOrder && directorOrder->needsCompilationTag) {
        prop.artistClass = AutoFixProposal::ArtistClass::Compilation;
    } else {
        switch (midAudit.artistMode) {
        case AudioAlbumAuditor::ArtistMode::SingleArtist:
            prop.artistClass = AutoFixProposal::ArtistClass::SingleArtist;
            break;
        case AudioAlbumAuditor::ArtistMode::SessionOrCollection:
            prop.artistClass = AutoFixProposal::ArtistClass::GuestSession;
            break;
        case AudioAlbumAuditor::ArtistMode::Compilation:
            prop.artistClass = AutoFixProposal::ArtistClass::Compilation;
            break;
        case AudioAlbumAuditor::ArtistMode::NeedsSupervision:
            prop.artistClass = AutoFixProposal::ArtistClass::NeedsSupervision;
            break;
        }
    }

    // 3. Strict 100%-confidence online lookup ONLY if tag issues remain after safe local cleanup
    m_headlessAutoBatch = true;
    m_suppressOnlineSuccessPopup = true;
    m_lastOnlineError.clear();
    m_lastMatchedReleaseMbid.clear();

    const bool directorRequestsTagWork = directorOrder && (directorOrder->tagNeedsWork ||
                                                           directorOrder->hasOutlierArtist ||
                                                           directorOrder->hasYearIssue ||
                                                           directorOrder->hasTrackNumIssue);
    const bool needsTagLookup = needsMusicBrainzTagLookup(midAudit) || forceTagVerify;
    if (needsTagLookup && prop.artistClass != AutoFixProposal::ArtistClass::NeedsSupervision) {
        onSearchOnlineTagsClicked();
    }

    prop.proposedArtist = effectiveAlbumArtist();
    prop.proposedAlbum = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
    prop.proposedYear = m_txtYear ? m_txtYear->text().trimmed() : QString();

    // Unified post-audit for remaining tag issues
    const AudioAlbumAuditor::AuditReport postTagAudit = runLiveAlbumAudit(true);
    QStringList remainingIssues;
    if (postTagAudit.tagHealth != AudioAlbumAuditor::Health::Good) {
        remainingIssues = postTagAudit.tagNotes;
        if (remainingIssues.isEmpty()) remainingIssues << tr("tag inconsistencies");
    }

    // 4. Unified cover art discovery (partial embedded -> hi-res folder -> online HD -> low-res folder fallback)
    const bool noCoverExempt = (m_chkNoCoverAvailable && m_chkNoCoverAvailable->isChecked());
    const bool directorRequestsCover = directorOrder && directorOrder->coverNeedsWork;
    const bool needsCover = (!noCoverExempt && (midAudit.tracksWithEmbeddedCover < m_tracks.size() || directorRequestsCover));

    if (needsCover) {
        const AutoFixCoverResult cov = resolveAutoFixCover(midAudit.tracksWithEmbeddedCover,
                                                           prop.proposedArtist,
                                                           prop.proposedAlbum,
                                                           prop.proposedYear);
        if (cov.found && !cov.coverPath.isEmpty()) {
            prop.coverFound = true;
            prop.coverIsOnline = cov.isOnline;
            prop.coverVisuallyVerified = cov.visuallyVerified;
            prop.proposedCoverPath = cov.coverPath;
            prop.proposedCoverSize = cov.coverSize;
        }
    }

    prop.tagsChanged = hasTagFieldChanges() || localFixed;
    prop.proposedCompilation = (m_chkCompilation && m_chkCompilation->isChecked());
    if (prop.tagsChanged && m_tableTracks) {
        const QString curAlbumArtist = effectiveAlbumArtist();
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            AudioMetadata snap = m_tracks[i].metadata;
            if (auto *it = m_tableTracks->item(i, 0)) snap.trackNumber = it->text().trimmed();
            if (auto *it = m_tableTracks->item(i, 1)) snap.title = it->text().trimmed();
            if (auto *it = m_tableTracks->item(i, 2)) snap.artist = it->text().trimmed();
            if (auto *it = m_tableTracks->item(i, 3)) snap.album = it->text().trimmed();
            if (auto *it = m_tableTracks->item(i, 4)) {
                snap.year = it->text().trimmed();
                snap.date = snap.year;
            }
            if (auto *it = m_tableTracks->item(i, 5)) snap.genre = it->text().trimmed();
            if (!curAlbumArtist.isEmpty()) snap.albumArtist = curAlbumArtist;
            snap.isCompilation = prop.proposedCompilation;
            prop.proposedTracksByPath.insert(m_tracks[i].filePath, snap);
        }
    }
    const bool stillMissingCover = (needsCover && !prop.coverFound);

    const QString errLow = m_lastOnlineError.toLower();
    prop.isNetworkError = errLow.contains(QLatin1String("error transferring")) ||
                          errLow.contains(QLatin1String("timeout")) ||
                          errLow.contains(QLatin1String("timed out")) ||
                          errLow.contains(QLatin1String("network")) ||
                          errLow.contains(QLatin1String("connection")) ||
                          errLow.contains(QLatin1String("503")) ||
                          errLow.contains(QLatin1String("429"));

    if (prop.artistClass == AutoFixProposal::ArtistClass::NeedsSupervision) {
        prop.confidence = AutoFixProposal::Confidence::NeedsReview;
        prop.suggestedSection = 2;
        prop.reason = (directorOrder && !directorOrder->directorTagReason.isEmpty())
            ? directorOrder->directorTagReason
            : tr("2–3 distinct artists (collection / session) — manual supervision");
    } else if (!remainingIssues.isEmpty()) {
        prop.confidence = prop.isNetworkError
            ? AutoFixProposal::Confidence::Error
            : AutoFixProposal::Confidence::NeedsReview;
        prop.suggestedSection = 2;
        prop.reason = !m_lastOnlineError.isEmpty()
            ? m_lastOnlineError
            : tr("Needs manual check: %1").arg(remainingIssues.join(QStringLiteral(", ")));
    } else if (directorRequestsTagWork && !prop.tagsChanged) {
        // Director flagged a tag inconsistency (e.g. 1/21 outlier artist, inconsistent year, duplicate track #)
        // and online 100%-confidence lookup did not resolve it -> NEVER falsely claim "Already OK"!
        prop.confidence = prop.isNetworkError
            ? AutoFixProposal::Confidence::Error
            : AutoFixProposal::Confidence::NeedsReview;
        prop.suggestedSection = 2;
        prop.reason = !m_lastOnlineError.isEmpty()
            ? QStringLiteral("%1 (%2)").arg(directorOrder->directorTagReason, m_lastOnlineError)
            : (!directorOrder->directorTagReason.isEmpty()
                ? directorOrder->directorTagReason
                : tr("Director flagged tag inconsistency — manual check required"));
    } else if (stillMissingCover) {
        prop.confidence = AutoFixProposal::Confidence::NeedsReview;
        prop.suggestedSection = 3;
        prop.reason = prop.tagsChanged
            ? tr("Tags 100% verified • cover missing")
            : ((directorOrder && !directorOrder->directorCoverReason.isEmpty())
                ? directorOrder->directorCoverReason
                : tr("Missing cover art"));
    } else if (!prop.tagsChanged && !prop.coverFound) {
        if (directorOrder && directorOrder->fileNeedsWork) {
            prop.confidence = AutoFixProposal::Confidence::NeedsReview;
            prop.suggestedSection = 1; // Files tab
            prop.reason = !directorOrder->directorFileReason.isEmpty()
                ? directorOrder->directorFileReason
                : tr("File / folder issue flagged by Director");
        } else {
            prop.confidence = AutoFixProposal::Confidence::Verified100;
            prop.alreadyComplete = true;
            prop.reason = tr("Already complete & verified");
        }
    } else {
        prop.confidence = AutoFixProposal::Confidence::Verified100;
        if (prop.artistClass == AutoFixProposal::ArtistClass::Compilation) {
            prop.reason = (prop.coverIsOnline && !prop.coverVisuallyVerified)
                ? tr("Compilation (100% verified) + online cover to confirm")
                : tr("Compilation (100% verified)");
        } else if (prop.coverIsOnline && prop.coverVisuallyVerified) {
            prop.reason = tr("100% verified • HD cover confirmed by multiple sources");
        } else if (prop.coverIsOnline) {
            prop.reason = tr("100% verified • online cover to confirm");
        } else if (prop.coverFound && !prop.tagsChanged) {
            prop.reason = tr("Local cover ready to embed");
        } else {
            prop.reason = tr("100% verified match");
        }
    }

    m_headlessAutoBatch = false;
    m_suppressOnlineSuccessPopup = false;
    return prop;
}

bool AudioTagDialog::applyAutoFixProposal(bool applyTags,
                                          bool applyCover,
                                          const QString &approvedCoverPath,
                                          bool renameGenericFiles,
                                          bool renameFolder,
                                          bool markAsCompilation,
                                          const AutoFixProposal *proposal)
{
    if (m_tracks.isEmpty()) return false;
    m_headlessAutoBatch = true;
    m_suppressOnlineSuccessPopup = true;

    bool localFixed = false;
    if (applyTags) {
        if (proposal && !proposal->proposedTracksByPath.isEmpty() && m_tableTracks) {
            // Apply the exact per-track metadata verified in Phase 1 with ZERO redundant MusicBrainz network calls.
            m_isUpdatingUi = true;
            const bool compFlag = markAsCompilation || proposal->proposedCompilation;
            if (m_chkCompilation) m_chkCompilation->setChecked(compFlag);
            if (m_txtAlbumArtist) {
                m_txtAlbumArtist->setText(compFlag
                                              ? QStringLiteral("Various Artists")
                                              : proposal->proposedArtist);
            }
            if (m_txtArtist && !compFlag && !proposal->proposedArtist.isEmpty()) {
                m_txtArtist->setText(proposal->proposedArtist);
            }
            if (m_txtAlbum && !proposal->proposedAlbum.isEmpty()) {
                m_txtAlbum->setText(proposal->proposedAlbum);
            }
            if (m_txtYear && !proposal->proposedYear.isEmpty()) {
                m_txtYear->setText(proposal->proposedYear);
            }
            for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
                auto itMeta = proposal->proposedTracksByPath.constFind(m_tracks[i].filePath);
                if (itMeta == proposal->proposedTracksByPath.constEnd()) continue;
                const AudioMetadata &pm = itMeta.value();
                if (auto *it = m_tableTracks->item(i, 0)) it->setText(pm.trackNumber);
                if (auto *it = m_tableTracks->item(i, 1)) it->setText(pm.title);
                if (auto *it = m_tableTracks->item(i, 2)) it->setText(pm.artist);
                if (auto *it = m_tableTracks->item(i, 3)) it->setText(pm.album);
                if (auto *it = m_tableTracks->item(i, 4)) it->setText(pm.year);
                if (auto *it = m_tableTracks->item(i, 5)) it->setText(pm.genre);
                m_tracks[i].metadata = pm;
                if (compFlag) {
                    m_tracks[i].metadata.isCompilation = true;
                    m_tracks[i].metadata.albumArtist = QStringLiteral("Various Artists");
                }
                localFixed = true;
            }
            m_isUpdatingUi = false;
        } else {
            // Fallback when invoked without cached Phase 1 tracks (e.g. freshly split CUE album)
            const AudioAlbumAuditor::AuditReport preAudit = runLiveAlbumAudit(true);
            localFixed = applySafeLocalTagCleanup(preAudit);
            if (markAsCompilation && m_chkCompilation) {
                m_chkCompilation->setChecked(true);
                if (m_txtAlbumArtist) m_txtAlbumArtist->setText(QStringLiteral("Various Artists"));
            }
            const AudioAlbumAuditor::AuditReport midAudit = localFixed ? runLiveAlbumAudit(true) : preAudit;
            if (needsMusicBrainzTagLookup(midAudit)) {
                onSearchOnlineTagsClicked();
            }
        }
    }

    if (applyCover && !approvedCoverPath.isEmpty() && QFileInfo::exists(approvedCoverPath)) {
        m_newCoverPath = approvedCoverPath;
        m_removeCover = false;
        m_appendNewCover = false;
    }

    if ((renameGenericFiles || renameFolder) && !m_trackEditMode && !m_tracks.isEmpty()) {
        const AudioAlbumAuditor::AuditReport postAudit = runLiveAlbumAudit(false);
        if (renameGenericFiles && postAudit.fileHealth != AudioAlbumAuditor::Health::Good) {
            int missingTitles = 0;
            for (int i = 0; i < m_tableTracks->rowCount(); ++i) {
                auto *it = m_tableTracks->item(i, 1);
                if (!it || it->text().trimmed().isEmpty()) ++missingTitles;
            }
            if (missingTitles == 0) {
                setFilesActionStaged(true);
            }
        }
        if (renameFolder && postAudit.folderHealth != AudioAlbumAuditor::Health::Good) {
            syncDirectFolderNameFromPattern();
            setFolderActionStaged(true);
        }
    }

    bool saved = false;
    if (hasModifiedTags() || localFixed) {
        onSaveClicked();
        saved = true;
    }

    m_headlessAutoBatch = false;
    m_suppressOnlineSuccessPopup = false;
    return saved;
}

