/**
 * @file geo_locator.cpp
 * @brief Implementation of GeoLocator: lazy offline GeoNames cities500 reverse geocoding
 *        and shared ~300m coordinate cell cache.
 */

#include "geo_locator.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThreadPool>
#include <QUrl>
#include <cmath>
#include <cstdint>

#ifdef HAVE_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

namespace {

constexpr double kCoordCellDeg = 0.0025; // ~277 m in latitude, ~195-277 m in longitude
constexpr double kMaxSnapKm = 30.0;      // Avoid snapping ocean/remote coordinates to distant cities
constexpr quint32 kGeoMagic = 0x4F454742U; // "BGEO"
constexpr quint32 kGeoVersion = 1U;

QString dataDirPath()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) {
        dir = QDir::homePath() + QStringLiteral("/.local/share/bubezview");
    }
    QDir().mkpath(dir);
    return dir;
}

// Extracts cities500.txt from the downloaded GeoNames zip buffer and compiles compact geo_cities.bin
bool compileCitiesZipToBinary(const QByteArray &zipBytes, const QString &outBinPath, int *outCount, QString *outErr)
{
    QByteArray tsvData;

#ifdef HAVE_LIBARCHIVE
    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    if (archive_read_open_memory(a, zipBytes.constData(), static_cast<size_t>(zipBytes.size())) == ARCHIVE_OK) {
        struct archive_entry *entry = nullptr;
        while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
            const char *name = archive_entry_pathname(entry);
            if (name && QString::fromUtf8(name).endsWith(QLatin1String(".txt"), Qt::CaseInsensitive)) {
                char chunk[65536];
                la_ssize_t n = 0;
                while ((n = archive_read_data(a, chunk, sizeof(chunk))) > 0) {
                    tsvData.append(chunk, static_cast<int>(n));
                }
                break;
            }
            archive_read_data_skip(a);
        }
    }
    archive_read_close(a);
    archive_read_free(a);
#endif

    // Fallback to system unzip if libarchive was not compiled into core
    if (tsvData.isEmpty()) {
        QTemporaryFile tmpZip;
        if (tmpZip.open()) {
            tmpZip.write(zipBytes);
            tmpZip.flush();
            QProcess proc;
            proc.start(QStringLiteral("unzip"), {QStringLiteral("-p"), tmpZip.fileName(), QStringLiteral("cities500.txt")});
            if (proc.waitForFinished(30000) && proc.exitCode() == 0) {
                tsvData = proc.readAllStandardOutput();
            }
        }
    }

    if (tsvData.isEmpty()) {
        if (outErr) *outErr = QObject::tr("Could not extract cities500.txt from downloaded archive.");
        return false;
    }

    // Parse GeoNames TSV columns:
    // 0: geonameid, 1: name, 4: latitude, 5: longitude, 8: country code
    QByteArray rawPayload;
    rawPayload.reserve(tsvData.size() / 4);
    QDataStream ds(&rawPayload, QIODevice::WriteOnly);
    ds.setVersion(QDataStream::Qt_6_0);
    ds.setByteOrder(QDataStream::LittleEndian);

    // Reserve header space (magic + version + count)
    ds << kGeoMagic << kGeoVersion << quint32(0);

    quint32 count = 0;
    const char *ptr = tsvData.constData();
    const char *end = ptr + tsvData.size();
    while (ptr < end) {
        const char *nl = static_cast<const char *>(memchr(ptr, '\n', static_cast<size_t>(end - ptr)));
        const char *lineEnd = nl ? nl : end;

        // Fast tab-split without allocating QStringList per line
        const char *cols[10] = {nullptr};
        int lens[10] = {0};
        int col = 0;
        const char *cStart = ptr;
        for (const char *c = ptr; c <= lineEnd && col < 10; ++c) {
            if (c == lineEnd || *c == '\t') {
                cols[col] = cStart;
                lens[col] = static_cast<int>(c - cStart);
                ++col;
                cStart = c + 1;
            }
        }
        ptr = nl ? (nl + 1) : end;

        if (col < 9 || lens[1] <= 0 || lens[4] <= 0 || lens[5] <= 0) continue;

        bool okLat = false, okLon = false;
        const float lat = QByteArray::fromRawData(cols[4], lens[4]).toFloat(&okLat);
        const float lon = QByteArray::fromRawData(cols[5], lens[5]).toFloat(&okLon);
        if (!okLat || !okLon) continue;

        const char cc0 = (lens[8] >= 1) ? cols[8][0] : '?';
        const char cc1 = (lens[8] >= 2) ? cols[8][1] : '?';
        const int nameLen = qMin(lens[1], 250);

        ds << lat << lon << quint8(cc0) << quint8(cc1) << quint8(nameLen);
        ds.writeRawData(cols[1], nameLen);
        ++count;
    }

    if (count == 0) {
        if (outErr) *outErr = QObject::tr("No valid city entries found in GeoNames archive.");
        return false;
    }

    // Patch count at offset 8
    rawPayload[8] = static_cast<char>(count & 0xFF);
    rawPayload[9] = static_cast<char>((count >> 8) & 0xFF);
    rawPayload[10] = static_cast<char>((count >> 16) & 0xFF);
    rawPayload[11] = static_cast<char>((count >> 24) & 0xFF);

    const QByteArray compressed = qCompress(rawPayload, 6);
    QSaveFile outFile(outBinPath);
    if (!outFile.open(QIODevice::WriteOnly)) {
        if (outErr) *outErr = QObject::tr("Could not write local geo database file.");
        return false;
    }
    outFile.write(compressed);
    if (!outFile.commit()) {
        if (outErr) *outErr = QObject::tr("Could not finalize local geo database file.");
        return false;
    }

    if (outCount) *outCount = static_cast<int>(count);
    return true;
}

} // namespace

GeoLocator &GeoLocator::instance()
{
    static GeoLocator inst;
    return inst;
}

QString GeoLocator::databasePath() const
{
    return dataDirPath() + QStringLiteral("/geo_cities.bin");
}

QString GeoLocator::cachePath() const
{
    return dataDirPath() + QStringLiteral("/geo_cache.json");
}

bool GeoLocator::isDatabaseAvailable() const
{
    const QFileInfo fi(databasePath());
    return fi.exists() && fi.size() > 64;
}

int GeoLocator::cityCount()
{
    QMutexLocker lock(&m_mutex);
    ensureDatabaseLoadedLocked();
    return m_cities.size();
}

QString GeoLocator::coordinateCellKey(double lat, double lon)
{
    const int latCell = qRound(lat / kCoordCellDeg);
    const int lonCell = qRound(lon / kCoordCellDeg);
    return QStringLiteral("%1,%2").arg(latCell).arg(lonCell);
}

int GeoLocator::gridCellHash(int latDeg, int lonDeg)
{
    return ((latDeg + 90) << 10) | (lonDeg + 180);
}

void GeoLocator::ensureCacheLoadedLocked()
{
    if (m_cacheLoaded) return;
    m_cacheLoaded = true;
    QFile f(cachePath());
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return;
    const QJsonObject obj = doc.object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (it.value().isString()) {
            m_coordCache.insert(it.key(), it.value().toString());
        }
    }
}

void GeoLocator::saveCacheLocked() const
{
    QJsonObject obj;
    for (auto it = m_coordCache.constBegin(); it != m_coordCache.constEnd(); ++it) {
        obj.insert(it.key(), it.value());
    }
    QSaveFile f(cachePath());
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.commit();
    }
}

bool GeoLocator::ensureDatabaseLoadedLocked()
{
    if (m_dbLoaded) return !m_cities.isEmpty();
    m_dbLoaded = true;

    QFile f(databasePath());
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = qUncompress(f.readAll());
    if (raw.size() < 12) return false;

    QDataStream ds(raw);
    ds.setVersion(QDataStream::Qt_6_0);
    ds.setByteOrder(QDataStream::LittleEndian);

    quint32 magic = 0, version = 0, count = 0;
    ds >> magic >> version >> count;
    if (magic != kGeoMagic || version != kGeoVersion || count == 0 || count > 2000000U) {
        return false;
    }

    m_cities.clear();
    m_spatialGrid.clear();
    m_cities.reserve(static_cast<int>(count));

    for (quint32 i = 0; i < count && !ds.atEnd(); ++i) {
        CityRecord rec;
        quint8 c0 = 0, c1 = 0, nameLen = 0;
        ds >> rec.lat >> rec.lon >> c0 >> c1 >> nameLen;
        rec.country[0] = static_cast<char>(c0);
        rec.country[1] = static_cast<char>(c1);
        rec.country[2] = '\0';
        QByteArray nameBuf(nameLen, Qt::Uninitialized);
        if (nameLen > 0) {
            ds.readRawData(nameBuf.data(), nameLen);
        }
        rec.name = QString::fromUtf8(nameBuf);

        const int idx = m_cities.size();
        m_cities.append(rec);
        const int latDeg = static_cast<int>(std::floor(rec.lat));
        const int lonDeg = static_cast<int>(std::floor(rec.lon));
        m_spatialGrid[gridCellHash(latDeg, lonDeg)].append(idx);
    }

    return !m_cities.isEmpty();
}

void GeoLocator::reloadDatabase()
{
    QMutexLocker lock(&m_mutex);
    m_dbLoaded = false;
    m_cities.clear();
    m_spatialGrid.clear();
    ensureDatabaseLoadedLocked();
}

QString GeoLocator::resolveLocation(double lat, double lon)
{
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) return QString();
    if (qFuzzyIsNull(lat) && qFuzzyIsNull(lon)) return QString();

    QMutexLocker lock(&m_mutex);
    ensureCacheLoadedLocked();

    const QString key = coordinateCellKey(lat, lon);
    auto cacheIt = m_coordCache.constFind(key);
    if (cacheIt != m_coordCache.constEnd() && !cacheIt.value().isEmpty()) {
        return cacheIt.value();
    }

    if (!ensureDatabaseLoadedLocked()) {
        return QString();
    }

    const int baseLat = static_cast<int>(std::floor(lat));
    const int baseLon = static_cast<int>(std::floor(lon));
    const double cosLat = std::cos(lat * 3.14159265358979323846 / 180.0);
    const double maxDistSqDeg = (kMaxSnapKm / 111.32) * (kMaxSnapKm / 111.32);

    int bestIdx = -1;
    double bestDistSq = maxDistSqDeg;

    for (int dLat = -1; dLat <= 1; ++dLat) {
        for (int dLon = -1; dLon <= 1; ++dLon) {
            auto it = m_spatialGrid.constFind(gridCellHash(baseLat + dLat, baseLon + dLon));
            if (it == m_spatialGrid.constEnd()) continue;
            for (int idx : it.value()) {
                const CityRecord &c = m_cities[idx];
                const double dy = lat - double(c.lat);
                const double dx = (lon - double(c.lon)) * cosLat;
                const double d2 = dx * dx + dy * dy;
                if (d2 < bestDistSq) {
                    bestDistSq = d2;
                    bestIdx = idx;
                }
            }
        }
    }

    if (bestIdx < 0) return QString();

    const CityRecord &best = m_cities[bestIdx];
    const QString cc = QString::fromLatin1(best.country, 2);
    const QString label = (cc.isEmpty() || cc == QLatin1String("??"))
        ? best.name
        : QStringLiteral("%1 (%2)").arg(best.name, cc);

    // Cache in memory for fast reuse across nearby photos (~300 m cell)
    m_coordCache.insert(key, label);
    return label;
}

static QString foldSearchText(const QString &s)
{
    // Fast-path for pure ASCII strings (avoids NFD allocation on ~85% of GeoNames entries)
    bool allAscii = true;
    for (QChar ch : s) {
        if (ch.unicode() > 127) {
            allAscii = false;
            break;
        }
    }
    if (allAscii) {
        return s.toLower();
    }
    const QString nfd = s.normalized(QString::NormalizationForm_D);
    QString out;
    out.reserve(nfd.size());
    for (QChar ch : nfd) {
        if (ch.category() != QChar::Mark_NonSpacing) {
            out.append(ch.toLower());
        }
    }
    return out;
}

QVector<GeoLocator::CityMatch> GeoLocator::searchCities(const QString &query, int maxResults,
                                                        const QString &preferredCountry)
{
    QVector<CityMatch> results;
    QString raw = query.trimmed();
    if (raw.size() < 2 || maxResults <= 0) {
        return results;
    }

    // Optional strict country code filter at the end (e.g. "Roma, IT")
    QString countryFilter;
    const int commaIdx = raw.lastIndexOf(QLatin1Char(','));
    if (commaIdx > 0 && raw.size() - commaIdx - 1 <= 4) {
        const QString tail = raw.mid(commaIdx + 1).trimmed().toUpper();
        if (tail.size() == 2 && tail[0].isLetter() && tail[1].isLetter()) {
            countryFilter = tail;
            raw = raw.left(commaIdx).trimmed();
        }
    }
    if (raw.size() < 2) {
        return results;
    }

    const QString prefCC = preferredCountry.trimmed().toUpper();

    // Map common Italian exonyms to GeoNames ASCII/primary names (matched both exact and by prefix >= 3 chars)
    static const QHash<QString, QString> kAliases = {
        { QStringLiteral("roma"),      QStringLiteral("rome") },
        { QStringLiteral("milano"),    QStringLiteral("milan") },
        { QStringLiteral("torino"),    QStringLiteral("turin") },
        { QStringLiteral("firenze"),   QStringLiteral("florence") },
        { QStringLiteral("venezia"),   QStringLiteral("venice") },
        { QStringLiteral("napoli"),    QStringLiteral("naples") },
        { QStringLiteral("genova"),    QStringLiteral("genoa") },
        { QStringLiteral("padova"),    QStringLiteral("padua") },
        { QStringLiteral("mantova"),   QStringLiteral("mantua") },
        { QStringLiteral("siracusa"),  QStringLiteral("syracuse") },
        { QStringLiteral("parigi"),    QStringLiteral("paris") },
        { QStringLiteral("londra"),    QStringLiteral("london") },
        { QStringLiteral("berlino"),   QStringLiteral("berlin") },
        { QStringLiteral("monaco"),    QStringLiteral("munich") },
        { QStringLiteral("lisbona"),   QStringLiteral("lisbon") },
        { QStringLiteral("atene"),     QStringLiteral("athens") },
        { QStringLiteral("praga"),     QStringLiteral("prague") },
        { QStringLiteral("varsavia"),  QStringLiteral("warsaw") },
        { QStringLiteral("bruxelles"), QStringLiteral("brussels") },
        { QStringLiteral("ginevra"),   QStringLiteral("geneva") },
        { QStringLiteral("zurigo"),    QStringLiteral("zurich") },
        { QStringLiteral("barcellona"),QStringLiteral("barcelona") },
        { QStringLiteral("siviglia"),  QStringLiteral("seville") },
        { QStringLiteral("mosca"),     QStringLiteral("moscow") },
        { QStringLiteral("pechino"),   QStringLiteral("beijing") },
    };

    const QString foldedRaw = foldSearchText(raw);
    QStringList aliasTargets;
    const QString exactAliasVal = kAliases.value(foldedRaw);
    if (!exactAliasVal.isEmpty()) {
        aliasTargets.append(exactAliasVal);
    } else if (foldedRaw.size() >= 3) {
        for (auto it = kAliases.constBegin(); it != kAliases.constEnd(); ++it) {
            if (it.key().startsWith(foldedRaw)) {
                aliasTargets.append(it.value());
            }
        }
    }

    QMutexLocker lock(&m_mutex);
    if (!ensureDatabaseLoadedLocked()) {
        return results;
    }

    QVector<CityMatch> exactMatches;
    QVector<CityMatch> prefixMatches;
    QVector<CityMatch> containsMatches;

    auto toMatch = [](const CityRecord &c) -> CityMatch {
        CityMatch m;
        m.name = c.name;
        m.countryCode = QString::fromLatin1(c.country, 2);
        m.latitude = static_cast<double>(c.lat);
        m.longitude = static_cast<double>(c.lon);
        return m;
    };

    for (const CityRecord &c : m_cities) {
        if (!countryFilter.isEmpty()) {
            if (QString::fromLatin1(c.country, 2).compare(countryFilter, Qt::CaseInsensitive) != 0) {
                continue;
            }
        }

        const QString foldedName = foldSearchText(c.name);
        bool isExact = (foldedName == foldedRaw);
        bool isPrefix = (!isExact && foldedName.startsWith(foldedRaw));

        if (!isExact && !isPrefix && !aliasTargets.isEmpty()) {
            for (const QString &alias : aliasTargets) {
                if (foldedName == alias) {
                    isExact = true;
                    break;
                }
                if (foldedName.startsWith(alias)) {
                    isPrefix = true;
                }
            }
        }

        if (isExact) {
            exactMatches.append(toMatch(c));
            continue;
        }
        if (isPrefix) {
            prefixMatches.append(toMatch(c));
            continue;
        }
        if (containsMatches.size() < maxResults && foldedName.contains(foldedRaw)) {
            containsMatches.append(toMatch(c));
        }
    }

    auto rankComparator = [&](const CityMatch &a, const CityMatch &b) {
        if (prefCC.size() == 2) {
            const bool aPref = (a.countryCode.compare(prefCC, Qt::CaseInsensitive) == 0);
            const bool bPref = (b.countryCode.compare(prefCC, Qt::CaseInsensitive) == 0);
            if (aPref != bPref) return aPref;
        }
        if (a.name.size() != b.name.size()) {
            return a.name.size() < b.name.size();
        }
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    };

    std::sort(exactMatches.begin(), exactMatches.end(), rankComparator);
    std::sort(prefixMatches.begin(), prefixMatches.end(), rankComparator);

    auto appendUpTo = [&](const QVector<CityMatch> &src) {
        for (const CityMatch &m : src) {
            if (results.size() >= maxResults) return;
            results.append(m);
        }
    };
    appendUpTo(exactMatches);
    appendUpTo(prefixMatches);
    appendUpTo(containsMatches);

    return results;
}

void GeoLocator::setCachedLocation(double lat, double lon, const QString &locationName)
{
    if (locationName.trimmed().isEmpty()) return;
    QMutexLocker lock(&m_mutex);
    ensureCacheLoadedLocked();
    m_coordCache.insert(coordinateCellKey(lat, lon), locationName.trimmed());
    saveCacheLocked();
}

void GeoLocator::downloadOrUpdateDatabaseAsync(QObject *context,
                                               std::function<void(int, const QString &)> onProgress,
                                               std::function<void(bool, const QString &)> onFinished)
{
    auto *nam = new QNetworkAccessManager(context);
    QNetworkRequest req(QUrl(QStringLiteral("https://download.geonames.org/export/dump/cities500.zip")));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("BubezView/1.0 (GeoNames Offline Indexer)"));

    QNetworkReply *reply = nam->get(req);
    QPointer<QObject> guard(context);

    QObject::connect(reply, &QNetworkReply::downloadProgress, context, [onProgress](qint64 rec, qint64 tot) {
        if (!onProgress) return;
        const int pct = (tot > 0) ? static_cast<int>((rec * 80) / tot) : 10;
        onProgress(qBound(0, pct, 80), QObject::tr("Downloading GeoNames cities500... (%1%)").arg(pct));
    });

    QObject::connect(reply, &QNetworkReply::finished, context, [this, nam, reply, guard, onProgress, onFinished]() {
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray zipData = (err == QNetworkReply::NoError) ? reply->readAll() : QByteArray();
        reply->deleteLater();
        nam->deleteLater();

        if (err != QNetworkReply::NoError || zipData.isEmpty()) {
            if (onFinished) onFinished(false, QObject::tr("Download failed: %1").arg(errStr));
            return;
        }

        if (onProgress) onProgress(85, QObject::tr("Building compact offline location index..."));

        const QString outPath = databasePath();
        QThreadPool::globalInstance()->start([this, guard, zipData, outPath, onFinished]() {
            int count = 0;
            QString compileErr;
            const bool ok = compileCitiesZipToBinary(zipData, outPath, &count, &compileErr);
            if (ok) {
                reloadDatabase();
            }
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [guard, ok, count, compileErr, onFinished]() {
                    if (!guard) return;
                    if (onFinished) {
                        onFinished(ok, ok
                            ? QObject::tr("Offline location database ready (%1 places indexed).").arg(count)
                            : compileErr);
                    }
                }, Qt::QueuedConnection);
            }
        });
    });
}
