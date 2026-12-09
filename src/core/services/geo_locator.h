/**
 * @file geo_locator.h
 * @brief Lightweight, lazy-loaded offline reverse-geocoding service (GPS -> City/Location)
 *        with shared ~300m coordinate cell cache and on-demand GeoNames cities500 download.
 */

#pragma once

#include <QObject>
#include <QString>
#include <QHash>
#include <QVector>
#include <QMutex>
#include <functional>

/**
 * @class GeoLocator
 * @brief Thread-safe singleton providing zero-startup-cost offline GPS-to-location lookup.
 *
 * - Loads `geo_cities.bin` (~2-3 MB compressed GeoNames cities500) lazily on first use.
 * - Uses a 1-degree spatial hash grid in RAM for sub-millisecond nearest-city queries.
 * - Persists a shared `geo_cache.json` quantized to ~300 m cells (`0.0025 deg`) so all photos
 *   taken near the same spot share the same resolved (or user/OSM-refined) location.
 */
class GeoLocator {
public:
    /**
     * @brief Returns the global GeoLocator instance.
     */
    static GeoLocator &instance();

    /**
     * @brief Returns the absolute path to the local offline cities database (`geo_cities.bin`).
     */
    QString databasePath() const;

    /**
     * @brief Returns the absolute path to the shared ~300m coordinate cache (`geo_cache.json`).
     */
    QString cachePath() const;

    /**
     * @brief Returns true if `geo_cities.bin` is installed on disk and non-empty.
     */
    bool isDatabaseAvailable() const;

    /**
     * @brief Returns the number of loaded city entries (loads lazily if available).
     */
    int cityCount();

    /**
     * @brief Resolves GPS coordinates to a human-readable place name (e.g. "Trieste (IT)").
     *
     * Checks the shared ~300m coordinate cache first, then queries the offline cities500 spatial grid.
     * Returns an empty string if neither cache nor offline database can resolve the location.
     *
     * @param lat Signed decimal latitude (-90..90).
     * @param lon Signed decimal longitude (-180..180).
     * @return Resolved location string or empty string.
     */
    QString resolveLocation(double lat, double lon);

    /**
     * @brief Represents a city match returned by offline forward-geocoding search.
     */
    struct CityMatch {
        QString name;        ///< City name from GeoNames.
        QString countryCode; ///< 2-letter ISO-3166 country code (e.g. "IT").
        double latitude = 0.0;  ///< Signed decimal latitude.
        double longitude = 0.0; ///< Signed decimal longitude.

        /**
         * @brief Returns a formatted label such as "Trieste (IT)".
         */
        QString displayName() const {
            return (countryCode.isEmpty() || countryCode == QLatin1String("??"))
                ? name
                : QStringLiteral("%1 (%2)").arg(name, countryCode);
        }
    };

    /**
     * @brief Performs an offline forward-geocoding search by city name against `geo_cities.bin`.
     *
     * Ranks exact matches first, then prefix matches (shortest name first), then substring matches.
     * Supports accent-insensitive matching (e.g. "forli" -> "Forlì"), optional country filtering
     * (e.g. "Roma, IT"), preferred country boosting, and Italian/English exonym prefix aliases.
     *
     * @param query Free-text city search string (at least 2 characters).
     * @param maxResults Maximum number of matches to return.
     * @param preferredCountry Optional 2-letter ISO country code to boost to the top of matches.
     * @return Ranked list of matching cities with coordinates.
     */
    QVector<CityMatch> searchCities(const QString &query, int maxResults = 12,
                                    const QString &preferredCountry = QString());

    /**
     * @brief Stores or overrides the resolved location for the ~300m cell containing (lat, lon)
     *        and persists `geo_cache.json` so nearby photos inherit it automatically.
     * @param lat Signed decimal latitude.
     * @param lon Signed decimal longitude.
     * @param locationName Human-readable location name.
     */
    void setCachedLocation(double lat, double lon, const QString &locationName);

    /**
     * @brief Computes the quantized ~300m cell key for a GPS coordinate pair.
     */
    static QString coordinateCellKey(double lat, double lon);

    /**
     * @brief Downloads (or updates) GeoNames `cities500.zip` asynchronously, builds `geo_cities.bin`
     *        off the GUI thread, and reloads the spatial index.
     * @param context QObject whose lifetime guards callback delivery on the GUI thread.
     * @param onProgress Optional progress callback `(percent 0..100, statusText)`.
     * @param onFinished Completion callback `(success, message)`.
     */
    void downloadOrUpdateDatabaseAsync(QObject *context,
                                       std::function<void(int, const QString &)> onProgress,
                                       std::function<void(bool, const QString &)> onFinished);

private:
    GeoLocator() = default;
    void ensureCacheLoadedLocked();
    void saveCacheLocked() const;
    bool ensureDatabaseLoadedLocked();
    void reloadDatabase();

    struct CityRecord {
        float lat = 0.0f;
        float lon = 0.0f;
        char country[3] = {0, 0, 0};
        QString name;
    };

    static int gridCellHash(int latDeg, int lonDeg);

    mutable QMutex m_mutex;
    bool m_cacheLoaded = false;
    QHash<QString, QString> m_coordCache;

    bool m_dbLoaded = false;
    QVector<CityRecord> m_cities;
    QHash<int, QVector<int>> m_spatialGrid;
};
