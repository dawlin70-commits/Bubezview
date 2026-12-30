/**
 * @file gemini_location_service.h
 * @brief Optional Google Gemini multimodal REST client for automatic single-photo and
 *        photo-by-photo batch place/landmark recognition with offline GeoLocator GPS matching.
 */

#pragma once

#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

/**
 * @class GeminiLocationService
 * @brief Singleton service managing user-provided Google AI Studio (Gemini) API keys and
 *        asynchronous photo place/landmark identification (single photo and chunked batch).
 *
 * Design principles:
 * - Zero built-in or hardcoded keys: uses only the personal API key configured by the user
 *   in local QSettings (`ai/gemini_api_key`).
 * - Sends compact JPEG thumbnails over HTTPS using the `x-goog-api-key` header
 *   so the secret never appears in request URLs.
 * - Cross-matches recognized municipalities against BubezView's offline `GeoLocator`
 *   database (`geo_cities.bin`) to assign verified GPS coordinates without hallucination.
 * - In batch mode, sends chunks of up to 6 photos per multimodal request so large sections
 *   stay fast and well within Google AI Studio free-tier RPM/RPD limits while evaluating
 *   every photo independently.
 */
class GeminiLocationService {
public:
    /**
     * @brief Structured geographic identification result returned by Gemini + GeoLocator.
     */
    struct LocationResult {
        bool ok = false;               ///< True when the API call succeeded and a place was recognized.
        bool recognized = false;       ///< True when the photo contained enough visual clues to identify a place.
        QString city;                  ///< Localized municipality / town name (e.g. "Trieste").
        QString countryCode;           ///< Uppercase 2-letter ISO-3166 country code (e.g. "IT").
        QString landmark;              ///< Specific monument, square, lake, mountain, or POI if identified.
        bool hasGps = false;           ///< True when latitude and longitude are populated and valid.
        bool gpsFromOfflineDb = false; ///< True when coordinates were verified against offline GeoLocator.
        double latitude = 0.0;         ///< Signed decimal latitude (-90..90) for this specific photo.
        double longitude = 0.0;        ///< Signed decimal longitude (-180..180) for this specific photo.
        bool hasCityGps = false;       ///< True when municipality-center GPS coordinates are available.
        double cityLatitude = 0.0;     ///< Municipality-center latitude (without specific landmark offset).
        double cityLongitude = 0.0;    ///< Municipality-center longitude (without specific landmark offset).
        QString confidence;            ///< Confidence level reported by the model ("high", "medium", "low").
        QString errorMessage;          ///< Translated human-readable explanation when `ok` is false.
        bool authError = false;        ///< True when failure was caused by a missing or rejected API key.

        /**
         * @brief Returns a formatted city label such as "Trieste (IT)".
         * @return Display label combining city and ISO country code.
         */
        QString displayCity() const {
            if (city.isEmpty()) return QString();
            return countryCode.isEmpty()
                ? city
                : QStringLiteral("%1 (%2)").arg(city, countryCode);
        }
    };

    /**
     * @brief Per-file outcome returned by photo-by-photo batch recognition.
     */
    struct BatchPhotoResult {
        QString filePath;      ///< Absolute path to the analyzed image file.
        LocationResult result; ///< Recognition result specific to this photo.
    };

    /**
     * @brief Returns the global GeminiLocationService singleton instance.
     * @return Reference to the shared service instance.
     */
    static GeminiLocationService &instance();

    /**
     * @brief Retrieves the user's locally stored Gemini API key (trimmed).
     * @return Stored API key string, or empty string if not configured.
     */
    QString apiKey() const;

    /**
     * @brief Saves or clears the user's personal Gemini API key in local QSettings.
     * @param key Trimmed API key from Google AI Studio; passing an empty string removes it.
     */
    void setApiKey(const QString &key);

    /**
     * @brief Checks whether a non-empty Gemini API key is currently configured.
     * @return True if an API key is stored locally.
     */
    bool hasApiKey() const;

    /**
     * @brief Masks an API key for safe UI status display (e.g. "AIza••••••••7x9Q").
     * @param key Raw API key string.
     * @return Masked representation suitable for labels and diagnostics.
     */
    static QString maskedApiKey(const QString &key);

    /**
     * @brief Returns the official Google AI Studio page where users can generate a free API key.
     * @return HTTPS URL to Google AI Studio API Keys console.
     */
    static QUrl aiStudioApiKeyUrl();

    /**
     * @brief Verifies a candidate Gemini API key asynchronously against Google's models endpoint.
     * @param context QObject whose lifetime guards callback execution on the GUI thread.
     * @param candidateKey API key string to test.
     * @param onFinished Callback receiving `(isValid, statusMessage)`.
     */
    void verifyApiKeyAsync(QObject *context,
                           const QString &candidateKey,
                           std::function<void(bool valid, const QString &message)> onFinished);

    /**
     * @brief Asynchronously identifies the geographic location of an already-loaded QImage.
     * @param context QObject whose lifetime guards callback delivery on the GUI thread.
     * @param image Source image to analyze.
     * @param onFinished Completion callback invoked on the GUI thread with the parsed LocationResult.
     */
    void identifyLocationFromImageAsync(QObject *context,
                                        const QImage &image,
                                        std::function<void(const LocationResult &)> onFinished);

    /**
     * @brief Asynchronously loads a photo from disk (respecting EXIF orientation) and identifies its location.
     * @param context QObject whose lifetime guards callback delivery on the GUI thread.
     * @param filePath Absolute path to the image file on disk.
     * @param onFinished Completion callback invoked on the GUI thread with the parsed LocationResult.
     */
    void identifyLocationFromFileAsync(QObject *context,
                                       const QString &filePath,
                                       std::function<void(const LocationResult &)> onFinished);

    /**
     * @brief Asynchronously analyzes a list of photos individually in free-tier-friendly multimodal chunks.
     *
     * Each photo is evaluated independently on its own visual clues (never copying locations onto
     * unrecognized indoor/portrait shots). Automatically paces requests and retries transient HTTP 429
     * rate limits.
     *
     * @param context QObject whose lifetime guards callback delivery on the GUI thread.
     * @param filePaths Ordered list of photo file paths to analyze.
     * @param cancelFlag Shared atomic flag; setting it to true aborts remaining chunks cleanly.
     * @param onProgress Optional callback `(processedCount, totalCount, recognizedSoFar)` invoked after each chunk.
     * @param onFinished Completion callback receiving `(allResults, wasCancelled, fatalAuthError, fatalErrorMessage)`.
     */
    void identifyLocationsBatchAsync(
        QObject *context,
        const QStringList &filePaths,
        std::shared_ptr<std::atomic<bool>> cancelFlag,
        std::function<void(int processed, int total, int recognizedSoFar)> onProgress,
        std::function<void(const QVector<BatchPhotoResult> &results,
                           bool cancelled,
                           bool authError,
                           const QString &fatalError)> onFinished);

private:
    GeminiLocationService() = default;

    static LocationResult parseSingleLocationJsonObject(const QJsonObject &obj);

    void sendGenerateRequest(QObject *context,
                             const QString &key,
                             const QByteArray &jpegBytes,
                             const QString &modelId,
                             bool allowFallbackModel,
                             std::function<void(const LocationResult &)> onFinished);
};
