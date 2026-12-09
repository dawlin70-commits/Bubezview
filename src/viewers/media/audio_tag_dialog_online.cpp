/**
 * @file audio_tag_dialog_online.cpp
 * @brief Online metadata lookup (MusicBrainz / Discogs / iTunes) and release picker for AudioTagDialog.
 */

#include "audio_tag_dialog.h"
#include "cover_selection_dialog.h"
#include "theme_manager.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QHash>
#include <QHBoxLayout>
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

        const QString cleanAlbum = cleanLuceneTerm(currentAlbum);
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
        QStringList finalProbes = priorityMbids + candidateMbids;
        const int maxRecProbes = qMin(4, finalProbes.size());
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
                        for (const QJsonValue &mv : mediaArr) {
                            bestDiff = qMin(bestDiff, std::abs(mv.toObject().value(QStringLiteral("track-count")).toInt() - localCount));
                        }
                    } else {
                        bestDiff = std::abs(rel.value(QStringLiteral("track-count")).toInt() - localCount);
                    }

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

                const int maxProbes = qMin(3, candidates.size());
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
        if (bestMatchPct < 60) {
            if (m_headlessAutoBatch) {
                m_lastOnlineError = tr("Low match (%1/%2)").arg(best.matchedCount).arg(localCount);
                return;
            }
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
    if (isVA) m_chkCompilation->setChecked(true);
    if (!foundTitle.isEmpty()) m_txtAlbum->setText(foundTitle);
    if (!foundYear.isEmpty()) m_txtYear->setText(foundYear);
    if (!foundGenre.isEmpty()) m_txtGenre->setText(foundGenre);
    if (chosen.totalDiscs > 1 && !chosen.isMultiDiscCombined) {
        m_txtDisc->setText(QStringLiteral("%1/%2").arg(chosen.discIndex + 1).arg(chosen.totalDiscs));
    }

    const QJsonArray media = relObj.value(QStringLiteral("media")).toArray();
    int tracksApplied = 0;
    for (int i = 0; i < m_tableTracks->rowCount() && i < m_tracks.size(); ++i) {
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
        if (chosen.totalDiscs > 1) {
            m_tracks[i].metadata.discNumber = QStringLiteral("%1/%2").arg(useDisc + 1).arg(chosen.totalDiscs);
        }
        const int posNum = trackObj.value(QStringLiteral("position")).toInt(useTrackIdx + 1);
        const QString numStr = QString("%1").arg(posNum, 2, 10, QChar('0'));
        m_tracks[i].metadata.trackNumber = numStr;
        if (auto *it = m_tableTracks->item(i, 0)) it->setText(numStr);
    }
    m_isUpdatingUi = false;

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

    QNetworkAccessManager nam;
    QNetworkRequest req(QUrl(QStringLiteral("https://coverartarchive.org/release/%1/front-500").arg(releaseMbid)));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("BubezView/0.2.0 (https://github.com/bubez/bubezview)"));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(8000);

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timeout.start(8500);
    loop.exec();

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

void AudioTagDialog::onAutoFixAlbumClicked()
{
    if (m_tracks.isEmpty()) return;

    // 1. Check whether tags are missing or incomplete; if so, query MusicBrainz online
    bool needsTags = m_txtAlbum->text().trimmed().isEmpty() ||
                     effectiveAlbumArtist().isEmpty() ||
                     m_txtYear->text().trimmed().isEmpty();
    if (!needsTags) {
        for (const auto &t : m_tracks) {
            if (t.metadata.title.trimmed().isEmpty() || t.metadata.trackNumber.trimmed().isEmpty()) {
                needsTags = true;
                break;
            }
        }
    }

    m_lastMatchedReleaseMbid.clear();
    if (needsTags) {
        m_suppressOnlineSuccessPopup = true;
        onSearchOnlineTagsClicked();
        m_suppressOnlineSuccessPopup = false;
    }

    // 2. If cover art is missing on at least one track and we have a MusicBrainz release ID,
    //    automatically fetch the official front cover from Cover Art Archive in preview.
    int tracksWithCover = 0;
    for (const auto &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover) ++tracksWithCover;
    }
    bool coverAutoDownloaded = false;
    if (tracksWithCover < m_tracks.size() && m_newCoverPath.isEmpty() && !m_lastMatchedReleaseMbid.isEmpty()) {
        QString caaPath;
        if (downloadCoverFromMusicBrainzRelease(m_lastMatchedReleaseMbid, caaPath)) {
            m_newCoverPath = caaPath;
            m_removeCover = false;
            m_appendNewCover = false;
            coverAutoDownloaded = true;
            updateCoverPreview();
        }
    }

    // 3. Stage clean folder & file naming previews when tags are available
    if (!m_txtAlbum->text().trimmed().isEmpty() && !effectiveAlbumArtist().isEmpty()) {
        if (!m_folderManuallyEdited) {
            m_folderActionStaged = true;
            syncDirectFolderNameFromPattern();
        }
        m_filesActionStaged = true;
    }
    updateLivePreviews();
    checkIfModified();

    // 4. Audit what STILL requires manual review so the user is always warned clearly
    QStringList remainingIssues;
    if (effectiveAlbumArtist().isEmpty()) remainingIssues << tr("• Artist / Album Artist is still missing");
    if (m_txtAlbum->text().trimmed().isEmpty()) remainingIssues << tr("• Album title is still missing");
    if (m_txtYear->text().trimmed().isEmpty()) remainingIssues << tr("• Release year is still missing");
    int missingTrackTitles = 0;
    for (int i = 0; i < m_tableTracks->rowCount(); ++i) {
        auto *it = m_tableTracks->item(i, 1);
        if (!it || it->text().trimmed().isEmpty()) ++missingTrackTitles;
    }
    if (missingTrackTitles > 0) {
        remainingIssues << tr("• %1 track(s) still have no title").arg(missingTrackTitles);
    }
    const bool hasCoverReady = !m_newCoverPath.isEmpty() || (tracksWithCover == m_tracks.size());
    if (!hasCoverReady) {
        remainingIssues << tr("• Cover art was not found automatically — use Download or Browse in the Cover tab");
    }

    if (remainingIssues.isEmpty()) {
        QString msg = tr("Album is ready! All tags, cover art, and file/folder previews are prepared.");
        if (coverAutoDownloaded) {
            msg += QStringLiteral("\n") + tr("• Official cover art downloaded in preview from Cover Art Archive.");
        }
        msg += QStringLiteral("\n\n") + tr("Review the changes and click 'Apply Changes' to write to disk.");
        FramelessDialog::showMessage(this, tr("Auto-Fix Ready"), msg, FramelessDialog::MessageSeverity::Info);
    } else {
        const QString msg = tr("Automatic fix could not complete everything. Please check manually:\n\n%1\n\nYou can still edit any tab manually before clicking 'Apply Changes'.")
            .arg(remainingIssues.join(QLatin1Char('\n')));
        FramelessDialog::showMessage(this, tr("Manual Review Needed"), msg, FramelessDialog::MessageSeverity::Warning);
    }
}

bool AudioTagDialog::tryAutoFixAndSave(QString &outError)
{
    outError.clear();
    if (m_tracks.isEmpty()) {
        outError = tr("No audio tracks found");
        return false;
    }

    m_headlessAutoBatch = true;
    m_suppressOnlineSuccessPopup = true;
    m_lastOnlineError.clear();
    m_lastMatchedReleaseMbid.clear();

    bool needsTags = m_txtAlbum->text().trimmed().isEmpty() ||
                     effectiveAlbumArtist().isEmpty() ||
                     m_txtYear->text().trimmed().isEmpty();
    if (!needsTags) {
        for (const auto &t : m_tracks) {
            if (t.metadata.title.trimmed().isEmpty() || t.metadata.trackNumber.trimmed().isEmpty()) {
                needsTags = true;
                break;
            }
        }
    }

    if (needsTags) {
        onSearchOnlineTagsClicked();
    }

    // Ensure cover art is available (embedded, local/parent folder cover, or Cover Art Archive)
    int tracksWithCover = 0;
    for (const auto &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover) ++tracksWithCover;
    }
    if (tracksWithCover < m_tracks.size() && m_newCoverPath.isEmpty()) {
        // First check if a folder cover already exists in the folder or parent disc folder
        const QDir albumDir = QFileInfo(m_tracks[0].filePath).dir();
        QString localCover;
        for (const QString &cand : {QStringLiteral("cover.jpg"), QStringLiteral("folder.jpg"),
                                    QStringLiteral("front.jpg"), QStringLiteral("Cover.jpg"),
                                    QStringLiteral("Folder.jpg"), QStringLiteral("Front.jpg")}) {
            if (QFileInfo::exists(albumDir.filePath(cand))) {
                localCover = albumDir.filePath(cand);
                break;
            }
        }
        if (localCover.isEmpty()) {
            const QString dirLow = albumDir.dirName().toLower();
            if (dirLow.startsWith(QLatin1String("cd")) || dirLow.startsWith(QLatin1String("disc")) || dirLow.startsWith(QLatin1String("disk"))) {
                QDir parentDir = albumDir;
                if (parentDir.cdUp()) {
                    for (const QString &cand : {QStringLiteral("cover.jpg"), QStringLiteral("folder.jpg"),
                                                QStringLiteral("front.jpg"), QStringLiteral("Cover.jpg"),
                                                QStringLiteral("Folder.jpg"), QStringLiteral("Front.jpg")}) {
                        if (QFileInfo::exists(parentDir.filePath(cand))) {
                            localCover = parentDir.filePath(cand);
                            break;
                        }
                    }
                }
            }
        }
        if (!localCover.isEmpty()) {
            m_newCoverPath = localCover;
            m_removeCover = false;
            m_appendNewCover = false;
        } else if (!m_lastMatchedReleaseMbid.isEmpty()) {
            QString caaPath;
            if (downloadCoverFromMusicBrainzRelease(m_lastMatchedReleaseMbid, caaPath)) {
                m_newCoverPath = caaPath;
                m_removeCover = false;
                m_appendNewCover = false;
            }
        }
    }

    QStringList missing;
    if (effectiveAlbumArtist().isEmpty()) missing << tr("artist");
    if (m_txtAlbum->text().trimmed().isEmpty()) missing << tr("album");
    if (m_txtYear->text().trimmed().isEmpty()) missing << tr("year");
    int missingTitles = 0;
    for (int i = 0; i < m_tableTracks->rowCount(); ++i) {
        auto *it = m_tableTracks->item(i, 1);
        if (!it || it->text().trimmed().isEmpty()) ++missingTitles;
    }
    if (missingTitles > 0) missing << tr("%1 track title(s)").arg(missingTitles);
    if (m_newCoverPath.isEmpty() && tracksWithCover < m_tracks.size()) {
        missing << tr("cover art");
    }

    bool ok = false;
    if (missing.isEmpty()) {
        if (hasModifiedTags()) {
            onSaveClicked();
        }
        ok = true;
    } else {
        outError = !m_lastOnlineError.isEmpty()
            ? m_lastOnlineError
            : tr("Missing %1").arg(missing.join(QStringLiteral(", ")));
    }

    m_headlessAutoBatch = false;
    m_suppressOnlineSuccessPopup = false;
    return ok;
}

