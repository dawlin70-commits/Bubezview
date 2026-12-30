/**
 * @file gemini_location_service.cpp
 * @brief Implementation of GeminiLocationService: single-photo and chunked photo-by-photo
 *        multimodal HTTPS REST integration with Google Gemini and offline GeoLocator GPS matching.
 */

#include "gemini_location_service.h"
#include "geo_locator.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QHash>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <cmath>

namespace {

constexpr int kMaxSingleThumbnailDim = 896;
constexpr int kMaxBatchThumbnailDim = 768;
constexpr int kJpegQuality = 80;
constexpr int kBatchChunkSize = 6;
constexpr int kInterChunkDelayMs = 350;
constexpr int kRateLimitRetryDelayMs = 4000;
constexpr int kMaxRateLimitRetries = 2;
constexpr int kVerifyTimeoutMs = 12000;
constexpr int kGenerateTimeoutMs = 30000;
constexpr int kBatchGenerateTimeoutMs = 45000;
constexpr double kLandmarkValidationRadiusKm = 20.0;

const QString kSettingsKeyApiKey = QStringLiteral("ai/gemini_api_key");
const QString kPrimaryModel = QStringLiteral("gemini-2.5-flash");
const QString kFallbackModel = QStringLiteral("gemini-flash-latest");

// Shared QNetworkAccessManager on the GUI thread for HTTP/2 + TLS session reuse
QNetworkAccessManager *sharedNetworkManager()
{
    static QNetworkAccessManager *s_nam = new QNetworkAccessManager(qApp);
    return s_nam;
}

// Great-circle Haversine distance in kilometers between two WGS-84 coordinates
double haversineKm(double lat1, double lon1, double lat2, double lon2)
{
    constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
    constexpr double kEarthRadiusKm = 6371.0;
    const double dLat = (lat2 - lat1) * kDegToRad;
    const double dLon = (lon2 - lon1) * kDegToRad;
    const double a = std::sin(dLat * 0.5) * std::sin(dLat * 0.5) +
                     std::cos(lat1 * kDegToRad) * std::cos(lat2 * kDegToRad) *
                     std::sin(dLon * 0.5) * std::sin(dLon * 0.5);
    return 2.0 * kEarthRadiusKm * std::asin(std::min(1.0, std::sqrt(a)));
}

// Encodes an image into a compact RGB JPEG buffer suitable for inline_data Base64 upload
QByteArray encodeCompactThumbnailJpeg(const QImage &src, int maxDim)
{
    if (src.isNull()) return QByteArray();

    QImage scaled = src;
    if (scaled.width() > maxDim || scaled.height() > maxDim) {
        scaled = scaled.scaled(maxDim, maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    if (scaled.hasAlphaChannel()) {
        QImage rgb(scaled.size(), QImage::Format_RGB32);
        rgb.fill(Qt::white);
        QPainter painter(&rgb);
        painter.drawImage(0, 0, scaled);
        painter.end();
        scaled = rgb;
    } else if (scaled.format() != QImage::Format_RGB32 &&
               scaled.format() != QImage::Format_RGB888) {
        scaled = scaled.convertToFormat(QImage::Format_RGB32);
    }

    QByteArray jpegBytes;
    QBuffer buffer(&jpegBytes);
    if (!buffer.open(QIODevice::WriteOnly)) {
        return QByteArray();
    }
    if (!scaled.save(&buffer, "JPEG", kJpegQuality)) {
        return QByteArray();
    }
    return jpegBytes;
}

// Fast DCT-scaled JPEG/image load from disk
QByteArray loadAndEncodeFileThumbnailJpeg(const QString &filePath, int maxDim)
{
    if (filePath.trimmed().isEmpty()) return QByteArray();
    QImageReader reader(filePath);
    reader.setAutoTransform(true);
    const QSize origSize = reader.size();
    if (origSize.isValid() && (origSize.width() > maxDim || origSize.height() > maxDim)) {
        reader.setScaledSize(origSize.scaled(maxDim, maxDim, Qt::KeepAspectRatio));
    }
    const QImage img = reader.read();
    if (img.isNull()) return QByteArray();
    return encodeCompactThumbnailJpeg(img, maxDim);
}

// Determines the active user-facing language name for localized city/landmark output
QString currentPreferredLanguageName()
{
    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    QString lang = settings.value(QStringLiteral("language")).toString().trimmed().toLower();
    if (lang.isEmpty() || lang == QLatin1String("system")) {
        lang = QLocale::system().name().section(QLatin1Char('_'), 0, 0).toLower();
    }
    if (lang.startsWith(QLatin1String("it"))) return QStringLiteral("Italian");
    if (lang.startsWith(QLatin1String("de"))) return QStringLiteral("German");
    if (lang.startsWith(QLatin1String("es"))) return QStringLiteral("Spanish");
    if (lang.startsWith(QLatin1String("fr"))) return QStringLiteral("French");
    return QStringLiteral("English");
}

// Extracts raw JSON object or array text even if a model wraps the response in markdown code fences
QByteArray stripJsonMarkdownFence(const QString &rawText)
{
    QString cleaned = rawText.trimmed();
    if (cleaned.startsWith(QLatin1String("```"))) {
        const int firstNl = cleaned.indexOf(QLatin1Char('\n'));
        if (firstNl >= 0) {
            cleaned = cleaned.mid(firstNl + 1);
        }
        if (cleaned.endsWith(QLatin1String("```"))) {
            cleaned.chop(3);
        }
        cleaned = cleaned.trimmed();
    }
    const int firstObj = cleaned.indexOf(QLatin1Char('{'));
    const int firstArr = cleaned.indexOf(QLatin1Char('['));
    if (firstArr >= 0 && (firstObj < 0 || firstArr < firstObj)) {
        const int lastArr = cleaned.lastIndexOf(QLatin1Char(']'));
        if (lastArr > firstArr) {
            cleaned = cleaned.mid(firstArr, lastArr - firstArr + 1);
        }
    } else if (firstObj >= 0) {
        const int lastObj = cleaned.lastIndexOf(QLatin1Char('}'));
        if (lastObj > firstObj) {
            cleaned = cleaned.mid(firstObj, lastObj - firstObj + 1);
        }
    }
    return cleaned.toUtf8();
}

// Extracts the first non-empty text part from a Gemini generateContent JSON envelope
QString extractFirstCandidateText(const QByteArray &body, bool *outValidEnvelope)
{
    if (outValidEnvelope) *outValidEnvelope = false;
    QJsonParseError envErr{};
    const QJsonDocument envDoc = QJsonDocument::fromJson(body, &envErr);
    if (envErr.error != QJsonParseError::NoError || !envDoc.isObject()) {
        return QString();
    }
    if (outValidEnvelope) *outValidEnvelope = true;

    const QJsonArray candidates = envDoc.object().value(QStringLiteral("candidates")).toArray();
    if (candidates.isEmpty()) return QString();

    const QJsonArray resParts = candidates.first().toObject()
                                    .value(QStringLiteral("content")).toObject()
                                    .value(QStringLiteral("parts")).toArray();
    for (const QJsonValue &pv : resParts) {
        const QString t = pv.toObject().value(QStringLiteral("text")).toString();
        if (!t.trimmed().isEmpty()) {
            return t;
        }
    }
    return QString();
}

// Extracts a concise API error description from Google's JSON error body without leaking secrets
QString extractGoogleApiError(const QByteArray &body, int httpStatus, const QString &fallbackErr)
{
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &pe);
    QString apiMsg;
    QString apiStatus;
    if (pe.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject errObj = doc.object().value(QStringLiteral("error")).toObject();
        apiMsg = errObj.value(QStringLiteral("message")).toString().trimmed();
        apiStatus = errObj.value(QStringLiteral("status")).toString().trimmed();
    }

    if (httpStatus == 400 && (apiMsg.contains(QLatin1String("API key"), Qt::CaseInsensitive) ||
                              apiStatus == QLatin1String("INVALID_ARGUMENT"))) {
        if (apiMsg.contains(QLatin1String("API key"), Qt::CaseInsensitive)) {
            return QCoreApplication::translate("GeminiLocationService",
                                               "Invalid Gemini API key. Please check your key from Google AI Studio.");
        }
    }
    if (httpStatus == 401 || httpStatus == 403) {
        return QCoreApplication::translate("GeminiLocationService",
                                           "Gemini API key rejected (HTTP %1). Verify that the key is active in Google AI Studio.")
            .arg(httpStatus);
    }
    if (httpStatus == 429) {
        return QCoreApplication::translate("GeminiLocationService",
                                           "Gemini free-tier rate limit reached (HTTP 429). Wait a moment and try again.");
    }
    if (httpStatus == 503 || httpStatus == 502 || httpStatus == 504) {
        return QCoreApplication::translate("GeminiLocationService",
                                           "Gemini service is temporarily busy (HTTP %1). Please retry shortly.")
            .arg(httpStatus);
    }
    if (!apiMsg.isEmpty()) {
        return apiMsg;
    }
    return fallbackErr;
}

// Builds the JSON schema object for a single photo location item
QJsonObject buildLocationItemSchema(bool includePhotoId)
{
    QJsonObject props;
    if (includePhotoId) {
        props.insert(QStringLiteral("photoId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("INTEGER")}});
    }
    props.insert(QStringLiteral("recognized"), QJsonObject{{QStringLiteral("type"), QStringLiteral("BOOLEAN")}});
    props.insert(QStringLiteral("city"), QJsonObject{{QStringLiteral("type"), QStringLiteral("STRING")}});
    props.insert(QStringLiteral("cityLocal"), QJsonObject{{QStringLiteral("type"), QStringLiteral("STRING")}});
    props.insert(QStringLiteral("countryCode"), QJsonObject{{QStringLiteral("type"), QStringLiteral("STRING")}});
    props.insert(QStringLiteral("landmark"), QJsonObject{{QStringLiteral("type"), QStringLiteral("STRING")}});
    props.insert(QStringLiteral("hasExactCoordinates"), QJsonObject{{QStringLiteral("type"), QStringLiteral("BOOLEAN")}});
    props.insert(QStringLiteral("latitude"), QJsonObject{{QStringLiteral("type"), QStringLiteral("NUMBER")}});
    props.insert(QStringLiteral("longitude"), QJsonObject{{QStringLiteral("type"), QStringLiteral("NUMBER")}});
    props.insert(QStringLiteral("confidence"), QJsonObject{{QStringLiteral("type"), QStringLiteral("STRING")}});

    QJsonArray reqFields;
    if (includePhotoId) {
        reqFields.append(QStringLiteral("photoId"));
    }
    reqFields.append(QStringLiteral("recognized"));
    reqFields.append(QStringLiteral("city"));
    reqFields.append(QStringLiteral("cityLocal"));
    reqFields.append(QStringLiteral("countryCode"));
    reqFields.append(QStringLiteral("landmark"));
    reqFields.append(QStringLiteral("hasExactCoordinates"));
    reqFields.append(QStringLiteral("confidence"));

    QJsonObject schema;
    schema.insert(QStringLiteral("type"), QStringLiteral("OBJECT"));
    schema.insert(QStringLiteral("properties"), props);
    schema.insert(QStringLiteral("required"), reqFields);
    return schema;
}

} // namespace

GeminiLocationService &GeminiLocationService::instance()
{
    static GeminiLocationService inst;
    return inst;
}

QString GeminiLocationService::apiKey() const
{
    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    return settings.value(kSettingsKeyApiKey).toString().trimmed();
}

void GeminiLocationService::setApiKey(const QString &key)
{
    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    const QString trimmed = key.trimmed();
    if (trimmed.isEmpty()) {
        settings.remove(kSettingsKeyApiKey);
    } else {
        settings.setValue(kSettingsKeyApiKey, trimmed);
    }
    settings.sync();
}

bool GeminiLocationService::hasApiKey() const
{
    return !apiKey().isEmpty();
}

QString GeminiLocationService::maskedApiKey(const QString &key)
{
    const QString k = key.trimmed();
    if (k.isEmpty()) return QString();
    if (k.size() <= 8) {
        return QStringLiteral("••••••••");
    }
    return QStringLiteral("%1••••••••%2").arg(k.left(4), k.right(4));
}

QUrl GeminiLocationService::aiStudioApiKeyUrl()
{
    return QUrl(QStringLiteral("https://aistudio.google.com/apikey"));
}

GeminiLocationService::LocationResult GeminiLocationService::parseSingleLocationJsonObject(const QJsonObject &obj)
{
    LocationResult res;
    res.recognized = obj.value(QStringLiteral("recognized")).toBool(false);
    res.city = obj.value(QStringLiteral("city")).toString().trimmed();
    const QString cityLocal = obj.value(QStringLiteral("cityLocal")).toString().trimmed();
    res.countryCode = obj.value(QStringLiteral("countryCode")).toString().trimmed().toUpper().left(2);
    res.landmark = obj.value(QStringLiteral("landmark")).toString().trimmed();
    res.confidence = obj.value(QStringLiteral("confidence")).toString().trimmed().toLower();

    // Strip accidental trailing "(XX)" country suffix if the model included one in city
    static const QRegularExpression kCityCountrySuffixRe(QStringLiteral("^(.+?)\\s*\\([A-Za-z]{2,3}\\)$"));
    const QRegularExpressionMatch suffixMatch = kCityCountrySuffixRe.match(res.city);
    if (suffixMatch.hasMatch()) {
        res.city = suffixMatch.captured(1).trimmed();
    }
    if (res.city.isEmpty() && !cityLocal.isEmpty()) {
        res.city = cityLocal;
    }
    // Avoid duplicating city name inside landmark field
    if (res.landmark.compare(res.city, Qt::CaseInsensitive) == 0) {
        res.landmark.clear();
    }

    if (!res.recognized || (res.city.isEmpty() && res.landmark.isEmpty())) {
        res.ok = false;
        res.recognized = false;
        res.errorMessage = QCoreApplication::translate(
            "GeminiLocationService",
            "No recognizable place or geographic landmark found in this photo.");
        return res;
    }

    const bool aiHasCoords = obj.value(QStringLiteral("hasExactCoordinates")).toBool(false);
    const double aiLat = obj.value(QStringLiteral("latitude")).toDouble(0.0);
    const double aiLon = obj.value(QStringLiteral("longitude")).toDouble(0.0);
    const bool aiCoordsValid = aiHasCoords &&
                               std::isfinite(aiLat) && std::isfinite(aiLon) &&
                               aiLat >= -90.0 && aiLat <= 90.0 &&
                               aiLon >= -180.0 && aiLon <= 180.0 &&
                               (std::abs(aiLat) > 0.0001 || std::abs(aiLon) > 0.0001);

    // Cross-match with BubezView's offline GeoLocator database (cities500) for verified GPS coordinates
    bool matchedOffline = false;
    if (GeoLocator::instance().isDatabaseAvailable() && (!res.city.isEmpty() || !cityLocal.isEmpty())) {
        auto tryOfflineLookup = [&](const QString &query) -> bool {
            if (query.size() < 2) return false;
            const QVector<GeoLocator::CityMatch> matches =
                GeoLocator::instance().searchCities(query, 8, res.countryCode);
            if (matches.isEmpty()) return false;

            const GeoLocator::CityMatch *chosen = nullptr;
            for (const auto &m : matches) {
                if (res.countryCode.isEmpty() ||
                    m.countryCode.compare(res.countryCode, Qt::CaseInsensitive) == 0) {
                    chosen = &m;
                    break;
                }
            }
            if (!chosen) return false;

            if (res.countryCode.isEmpty() && !chosen->countryCode.isEmpty() &&
                chosen->countryCode != QLatin1String("??")) {
                res.countryCode = chosen->countryCode;
            }
            res.hasGps = true;
            res.gpsFromOfflineDb = true;
            res.latitude = chosen->latitude;
            res.longitude = chosen->longitude;

            // Always store pure municipality-center coordinates separately for city-only suggestions
            res.hasCityGps = true;
            res.cityLatitude = chosen->latitude;
            res.cityLongitude = chosen->longitude;

            if (aiCoordsValid && !res.landmark.isEmpty() &&
                res.confidence == QLatin1String("high") &&
                haversineKm(chosen->latitude, chosen->longitude, aiLat, aiLon) <= kLandmarkValidationRadiusKm) {
                res.latitude = aiLat;
                res.longitude = aiLon;
            }
            return true;
        };

        matchedOffline = tryOfflineLookup(cityLocal);
        if (!matchedOffline && cityLocal.compare(res.city, Qt::CaseInsensitive) != 0) {
            matchedOffline = tryOfflineLookup(res.city);
        }
    }

    if (!matchedOffline && aiCoordsValid && res.confidence != QLatin1String("low")) {
        res.hasGps = true;
        res.gpsFromOfflineDb = false;
        res.latitude = aiLat;
        res.longitude = aiLon;
        res.hasCityGps = true;
        res.cityLatitude = aiLat;
        res.cityLongitude = aiLon;
    }

    res.ok = true;
    return res;
}

void GeminiLocationService::verifyApiKeyAsync(
    QObject *context,
    const QString &candidateKey,
    std::function<void(bool valid, const QString &message)> onFinished)
{
    const QString trimmedKey = candidateKey.trimmed();
    if (trimmedKey.isEmpty()) {
        if (onFinished) {
            onFinished(false, QCoreApplication::translate("GeminiLocationService",
                                                          "Please enter a Gemini API key first."));
        }
        return;
    }

    QPointer<QObject> guard(context);
    QNetworkRequest req(QUrl(QStringLiteral("https://generativelanguage.googleapis.com/v1beta/models?pageSize=1")));
    req.setRawHeader("x-goog-api-key", trimmedKey.toUtf8());
    req.setTransferTimeout(kVerifyTimeoutMs);

    QNetworkReply *reply = sharedNetworkManager()->get(req);
    QObject::connect(reply, &QNetworkReply::finished, reply, [reply, guard, context, onFinished]() {
        reply->deleteLater();
        if (context && guard.isNull()) {
            return;
        }

        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();

        if (reply->error() == QNetworkReply::NoError && httpStatus >= 200 && httpStatus < 300) {
            if (onFinished) {
                onFinished(true, QCoreApplication::translate("GeminiLocationService",
                                                             "API key verified and ready to use."));
            }
            return;
        }

        const QString errMsg = extractGoogleApiError(body, httpStatus, reply->errorString());
        if (onFinished) {
            onFinished(false, errMsg);
        }
    });
}

void GeminiLocationService::identifyLocationFromFileAsync(
    QObject *context,
    const QString &filePath,
    std::function<void(const LocationResult &)> onFinished)
{
    if (filePath.trimmed().isEmpty()) {
        if (onFinished) {
            LocationResult res;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService", "No photo selected.");
            onFinished(res);
        }
        return;
    }

    const QString key = apiKey();
    if (key.isEmpty()) {
        if (onFinished) {
            LocationResult res;
            res.authError = true;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                           "Gemini API key not configured.");
            onFinished(res);
        }
        return;
    }

    const QByteArray jpegBytes = loadAndEncodeFileThumbnailJpeg(filePath, kMaxSingleThumbnailDim);
    if (jpegBytes.isEmpty()) {
        if (onFinished) {
            LocationResult res;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                           "Could not decode image file for AI recognition.");
            onFinished(res);
        }
        return;
    }

    sendGenerateRequest(context, key, jpegBytes, kPrimaryModel, /*allowFallbackModel=*/true, std::move(onFinished));
}

void GeminiLocationService::identifyLocationFromImageAsync(
    QObject *context,
    const QImage &image,
    std::function<void(const LocationResult &)> onFinished)
{
    const QString key = apiKey();
    if (key.isEmpty()) {
        if (onFinished) {
            LocationResult res;
            res.authError = true;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                           "Gemini API key not configured.");
            onFinished(res);
        }
        return;
    }

    const QByteArray jpegBytes = encodeCompactThumbnailJpeg(image, kMaxSingleThumbnailDim);
    if (jpegBytes.isEmpty()) {
        if (onFinished) {
            LocationResult res;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                           "Could not prepare photo thumbnail for analysis.");
            onFinished(res);
        }
        return;
    }

    sendGenerateRequest(context, key, jpegBytes, kPrimaryModel, /*allowFallbackModel=*/true, std::move(onFinished));
}

void GeminiLocationService::sendGenerateRequest(
    QObject *context,
    const QString &key,
    const QByteArray &jpegBytes,
    const QString &modelId,
    bool allowFallbackModel,
    std::function<void(const LocationResult &)> onFinished)
{
    const QString langName = currentPreferredLanguageName();

    const QString prompt = QStringLiteral(
        "Analyze this photograph and identify where it was taken based on monuments, architecture, "
        "mountain peaks, coastlines, street signs, shop names, license plates, or recognizable scenery.\n"
        "Rules:\n"
        "1. Set \"recognized\" to true ONLY if there are genuine visual or textual geographic clues. "
        "Do NOT guess randomly for generic indoor rooms, close-up portraits, or objects without location clues.\n"
        "2. Return \"city\" (municipality/town name ONLY, without province codes or country suffixes) and "
        "\"landmark\" (specific monument, square, church, lake, mountain, street, or scenic spot, or empty string if only the town is clear) in %1.\n"
        "3. Return \"cityLocal\" as the official local/GeoNames municipality name (e.g. \"Wien\" for Vienna, \"München\" for Munich).\n"
        "4. Return \"countryCode\" as an uppercase 2-letter ISO 3166-1 alpha-2 code (e.g. \"IT\", \"FR\", \"AT\", \"US\").\n"
        "5. If you know reliable WGS-84 coordinates for the specific landmark or town, set \"hasExactCoordinates\" to true and fill \"latitude\" and \"longitude\"; otherwise set \"hasExactCoordinates\" to false.\n"
        "6. Set \"confidence\" to \"high\", \"medium\", or \"low\".")
        .arg(langName);

    QJsonObject genConfig;
    genConfig.insert(QStringLiteral("temperature"), 0.1);
    genConfig.insert(QStringLiteral("responseMimeType"), QStringLiteral("application/json"));
    genConfig.insert(QStringLiteral("responseSchema"), buildLocationItemSchema(/*includePhotoId=*/false));

    QJsonObject inlineData;
    inlineData.insert(QStringLiteral("mime_type"), QStringLiteral("image/jpeg"));
    inlineData.insert(QStringLiteral("data"), QString::fromLatin1(jpegBytes.toBase64()));

    QJsonArray parts;
    parts.append(QJsonObject{{QStringLiteral("text"), prompt}});
    parts.append(QJsonObject{{QStringLiteral("inline_data"), inlineData}});

    QJsonObject rootPayload;
    rootPayload.insert(QStringLiteral("contents"), QJsonArray{QJsonObject{{QStringLiteral("parts"), parts}}});
    rootPayload.insert(QStringLiteral("generationConfig"), genConfig);

    const QUrl endpoint(QStringLiteral("https://generativelanguage.googleapis.com/v1beta/models/%1:generateContent")
                            .arg(modelId));
    QNetworkRequest req(endpoint);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("x-goog-api-key", key.toUtf8());
    req.setTransferTimeout(kGenerateTimeoutMs);

    QPointer<QObject> guard(context);
    QNetworkReply *reply = sharedNetworkManager()->post(req, QJsonDocument(rootPayload).toJson(QJsonDocument::Compact));

    QObject::connect(reply, &QNetworkReply::finished, reply,
                     [this, reply, guard, context, key, jpegBytes, allowFallbackModel, onFinished]() {
        reply->deleteLater();
        if (context && guard.isNull()) {
            return;
        }

        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();

        if (httpStatus == 404 && allowFallbackModel) {
            sendGenerateRequest(context, key, jpegBytes, kFallbackModel, /*allowFallbackModel=*/false, onFinished);
            return;
        }

        if (reply->error() != QNetworkReply::NoError || httpStatus < 200 || httpStatus >= 300) {
            LocationResult res;
            res.errorMessage = extractGoogleApiError(body, httpStatus, reply->errorString());
            res.authError = (httpStatus == 401 || httpStatus == 403 ||
                             (httpStatus == 400 && res.errorMessage.contains(QLatin1String("API"), Qt::CaseInsensitive)));
            if (onFinished) onFinished(res);
            return;
        }

        bool validEnv = false;
        const QString jsonPartText = extractFirstCandidateText(body, &validEnv);
        if (!validEnv) {
            LocationResult res;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                           "Received malformed response from Gemini API.");
            if (onFinished) onFinished(res);
            return;
        }
        if (jsonPartText.isEmpty()) {
            LocationResult res;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                           "Gemini returned an empty analysis for this photo.");
            if (onFinished) onFinished(res);
            return;
        }

        QJsonParseError locErr{};
        const QJsonDocument locDoc = QJsonDocument::fromJson(stripJsonMarkdownFence(jsonPartText), &locErr);
        if (locErr.error != QJsonParseError::NoError || !locDoc.isObject()) {
            LocationResult res;
            res.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                           "Could not parse geographic JSON returned by Gemini.");
            if (onFinished) onFinished(res);
            return;
        }

        const LocationResult res = parseSingleLocationJsonObject(locDoc.object());
        if (onFinished) onFinished(res);
    });
}

void GeminiLocationService::identifyLocationsBatchAsync(
    QObject *context,
    const QStringList &filePaths,
    std::shared_ptr<std::atomic<bool>> cancelFlag,
    std::function<void(int processed, int total, int recognizedSoFar)> onProgress,
    std::function<void(const QVector<BatchPhotoResult> &results,
                       bool cancelled,
                       bool authError,
                       const QString &fatalError)> onFinished)
{
    const QString key = apiKey();
    if (key.isEmpty()) {
        if (onFinished) {
            onFinished({}, false, true,
                       QCoreApplication::translate("GeminiLocationService", "Gemini API key not configured."));
        }
        return;
    }

    if (filePaths.isEmpty()) {
        if (onFinished) {
            onFinished({}, false, false, QString());
        }
        return;
    }

    if (!cancelFlag) {
        cancelFlag = std::make_shared<std::atomic<bool>>(false);
    }

    struct BatchState {
        QString key;
        QString modelId = kPrimaryModel;
        bool allowFallbackModel = true;
        QStringList allPaths;
        int nextOffset = 0;
        int recognizedCount = 0;
        QVector<BatchPhotoResult> results;
        std::shared_ptr<std::atomic<bool>> cancelFlag;
        QPointer<QObject> contextGuard;
        bool hasContext = false;
        std::function<void(int, int, int)> onProgress;
        std::function<void(const QVector<BatchPhotoResult> &, bool, bool, const QString &)> onFinished;
    };

    auto state = std::make_shared<BatchState>();
    state->key = key;
    state->allPaths = filePaths;
    state->results.reserve(filePaths.size());
    state->cancelFlag = cancelFlag;
    state->contextGuard = QPointer<QObject>(context);
    state->hasContext = (context != nullptr);
    state->onProgress = std::move(onProgress);
    state->onFinished = std::move(onFinished);

    auto runNextChunk = std::make_shared<std::function<void(int)>>();
    *runNextChunk = [state, runNextChunk](int retryCount) {
        if (state->hasContext && state->contextGuard.isNull()) {
            return;
        }
        if (state->cancelFlag->load()) {
            if (state->onFinished) {
                state->onFinished(state->results, /*cancelled=*/true, /*authError=*/false, QString());
            }
            return;
        }
        const int total = state->allPaths.size();
        if (state->nextOffset >= total) {
            if (state->onFinished) {
                state->onFinished(state->results, /*cancelled=*/false, /*authError=*/false, QString());
            }
            return;
        }

        const int chunkEnd = qMin(state->nextOffset + kBatchChunkSize, total);
        const QStringList chunkPaths = state->allPaths.mid(state->nextOffset, chunkEnd - state->nextOffset);

        // Encode thumbnails for decodable photos in this chunk, keeping exact index mapping
        QVector<QString> validPaths;
        QVector<QByteArray> validJpegs;
        QVector<QString> undecodablePaths;
        validPaths.reserve(chunkPaths.size());
        validJpegs.reserve(chunkPaths.size());

        for (const QString &p : chunkPaths) {
            const QByteArray jpg = loadAndEncodeFileThumbnailJpeg(p, kMaxBatchThumbnailDim);
            if (jpg.isEmpty()) {
                undecodablePaths.append(p);
            } else {
                validPaths.append(p);
                validJpegs.append(jpg);
            }
        }

        // If every file in this slice failed local decode, record them as unrecognized and advance immediately
        if (validPaths.isEmpty()) {
            for (const QString &badPath : undecodablePaths) {
                LocationResult r;
                r.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                             "Could not decode image file for AI recognition.");
                state->results.append({badPath, r});
            }
            state->nextOffset = chunkEnd;
            if (state->onProgress) {
                state->onProgress(state->nextOffset, total, state->recognizedCount);
            }
            (*runNextChunk)(0);
            return;
        }

        const QString langName = currentPreferredLanguageName();
        const QString prompt = QStringLiteral(
            "You are given %1 separate photographs from a folder, labeled PHOTO_ID 0 through PHOTO_ID %2.\n"
            "CRITICAL RULES:\n"
            "1. These photographs were NOT necessarily taken in the same place. Evaluate EACH photograph "
            "STRICTLY on its own visual or textual geographic clues (monuments, mountains, architecture, coastlines, street signs, shop names).\n"
            "2. NEVER copy or propagate one photograph's location onto another photograph. For indoor shots, "
            "family/person portraits, or generic scenes with no recognizable location clues, you MUST set \"recognized\" to false.\n"
            "3. Return one JSON array entry per PHOTO_ID (matching \"photoId\" 0..%2).\n"
            "4. When \"recognized\" is true, return \"city\" (municipality/town name ONLY, no province/country suffix) and "
            "\"landmark\" (specific monument, square, church, lake, mountain, street, or empty string if only the town is identifiable) in %3, "
            "\"cityLocal\" (official local/GeoNames municipality name), and \"countryCode\" (2-letter uppercase ISO 3166-1 alpha-2 code).\n"
            "5. If you know reliable WGS-84 coordinates for that photo's landmark or town, set \"hasExactCoordinates\" to true and fill \"latitude\" and \"longitude\"; otherwise false.\n"
            "6. Set \"confidence\" to \"high\", \"medium\", or \"low\".")
            .arg(validPaths.size())
            .arg(validPaths.size() - 1)
            .arg(langName);

        QJsonArray parts;
        parts.append(QJsonObject{{QStringLiteral("text"), prompt}});
        for (int i = 0; i < validJpegs.size(); ++i) {
            parts.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("=== PHOTO_ID: %1 ===").arg(i)}});
            QJsonObject inlineData;
            inlineData.insert(QStringLiteral("mime_type"), QStringLiteral("image/jpeg"));
            inlineData.insert(QStringLiteral("data"), QString::fromLatin1(validJpegs[i].toBase64()));
            parts.append(QJsonObject{{QStringLiteral("inline_data"), inlineData}});
        }

        QJsonObject arraySchema;
        arraySchema.insert(QStringLiteral("type"), QStringLiteral("ARRAY"));
        arraySchema.insert(QStringLiteral("items"), buildLocationItemSchema(/*includePhotoId=*/true));

        QJsonObject genConfig;
        genConfig.insert(QStringLiteral("temperature"), 0.1);
        genConfig.insert(QStringLiteral("responseMimeType"), QStringLiteral("application/json"));
        genConfig.insert(QStringLiteral("responseSchema"), arraySchema);

        QJsonObject rootPayload;
        rootPayload.insert(QStringLiteral("contents"), QJsonArray{QJsonObject{{QStringLiteral("parts"), parts}}});
        rootPayload.insert(QStringLiteral("generationConfig"), genConfig);

        const QUrl endpoint(QStringLiteral("https://generativelanguage.googleapis.com/v1beta/models/%1:generateContent")
                                .arg(state->modelId));
        QNetworkRequest req(endpoint);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setRawHeader("x-goog-api-key", state->key.toUtf8());
        req.setTransferTimeout(kBatchGenerateTimeoutMs);

        QNetworkReply *reply = sharedNetworkManager()->post(
            req, QJsonDocument(rootPayload).toJson(QJsonDocument::Compact));

        QObject::connect(reply, &QNetworkReply::finished, reply,
                         [state, runNextChunk, reply, retryCount, chunkEnd, total, validPaths, undecodablePaths]() {
            reply->deleteLater();
            if (state->hasContext && state->contextGuard.isNull()) {
                return;
            }
            if (state->cancelFlag->load()) {
                if (state->onFinished) {
                    state->onFinished(state->results, /*cancelled=*/true, /*authError=*/false, QString());
                }
                return;
            }

            const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray body = reply->readAll();

            // Fallback to gemini-flash-latest if pinned model returns 404
            if (httpStatus == 404 && state->allowFallbackModel) {
                state->modelId = kFallbackModel;
                state->allowFallbackModel = false;
                (*runNextChunk)(retryCount);
                return;
            }

            // Automatic backoff retry on Free-Tier HTTP 429 or transient 503
            if ((httpStatus == 429 || httpStatus == 503) && retryCount < kMaxRateLimitRetries) {
                QTimer::singleShot(kRateLimitRetryDelayMs * (retryCount + 1), qApp, [state, runNextChunk, retryCount]() {
                    (*runNextChunk)(retryCount + 1);
                });
                return;
            }

            if (reply->error() != QNetworkReply::NoError || httpStatus < 200 || httpStatus >= 300) {
                const QString errMsg = extractGoogleApiError(body, httpStatus, reply->errorString());
                const bool isAuthErr = (httpStatus == 401 || httpStatus == 403 ||
                                        (httpStatus == 400 && errMsg.contains(QLatin1String("API"), Qt::CaseInsensitive)));
                if (isAuthErr || state->results.isEmpty()) {
                    if (state->onFinished) {
                        state->onFinished(state->results, /*cancelled=*/false, isAuthErr, errMsg);
                    }
                    return;
                }
                // If a non-auth network hiccup happens mid-batch after earlier chunks succeeded,
                // mark this chunk's photos as unrecognized so the user still gets all found results
                // and can assign the remaining ones in the end-of-scan dialog.
                for (const QString &p : validPaths) {
                    LocationResult r;
                    r.errorMessage = errMsg;
                    state->results.append({p, r});
                }
                for (const QString &badPath : undecodablePaths) {
                    LocationResult r;
                    r.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                                 "Could not decode image file for AI recognition.");
                    state->results.append({badPath, r});
                }
                state->nextOffset = chunkEnd;
                if (state->onProgress) {
                    state->onProgress(state->nextOffset, total, state->recognizedCount);
                }
                QTimer::singleShot(kInterChunkDelayMs, qApp, [runNextChunk]() { (*runNextChunk)(0); });
                return;
            }

            bool validEnv = false;
            const QString jsonText = extractFirstCandidateText(body, &validEnv);
            QHash<int, LocationResult> parsedByPhotoId;

            if (validEnv && !jsonText.isEmpty()) {
                QJsonParseError pe{};
                const QJsonDocument arrDoc = QJsonDocument::fromJson(stripJsonMarkdownFence(jsonText), &pe);
                if (pe.error == QJsonParseError::NoError && arrDoc.isArray()) {
                    const QJsonArray arr = arrDoc.array();
                    // Detect 1-based indexing fallback if 0 is absent and validPaths.size() is present
                    bool hasZero = false;
                    bool hasOneBasedMax = false;
                    for (const QJsonValue &v : arr) {
                        const int pid = v.toObject().value(QStringLiteral("photoId")).toInt(-1);
                        if (pid == 0) hasZero = true;
                        if (pid == validPaths.size()) hasOneBasedMax = true;
                    }
                    const int idShift = (!hasZero && hasOneBasedMax) ? -1 : 0;

                    for (const QJsonValue &v : arr) {
                        if (!v.isObject()) continue;
                        const QJsonObject itemObj = v.toObject();
                        const int pid = itemObj.value(QStringLiteral("photoId")).toInt(-1) + idShift;
                        if (pid >= 0 && pid < validPaths.size() && !parsedByPhotoId.contains(pid)) {
                            parsedByPhotoId.insert(pid, parseSingleLocationJsonObject(itemObj));
                        }
                    }
                }
            }

            for (int i = 0; i < validPaths.size(); ++i) {
                LocationResult r = parsedByPhotoId.value(i);
                if (!parsedByPhotoId.contains(i)) {
                    r.ok = false;
                    r.recognized = false;
                    r.errorMessage = QCoreApplication::translate(
                        "GeminiLocationService",
                        "No recognizable place or geographic landmark found in this photo.");
                }
                if (r.ok) {
                    ++state->recognizedCount;
                }
                state->results.append({validPaths[i], r});
            }

            for (const QString &badPath : undecodablePaths) {
                LocationResult r;
                r.errorMessage = QCoreApplication::translate("GeminiLocationService",
                                                             "Could not decode image file for AI recognition.");
                state->results.append({badPath, r});
            }

            state->nextOffset = chunkEnd;
            if (state->onProgress) {
                state->onProgress(state->nextOffset, total, state->recognizedCount);
            }

            if (state->nextOffset >= total) {
                if (state->onFinished) {
                    state->onFinished(state->results, /*cancelled=*/false, /*authError=*/false, QString());
                }
            } else {
                QTimer::singleShot(kInterChunkDelayMs, qApp, [runNextChunk]() { (*runNextChunk)(0); });
            }
        });
    };

    (*runNextChunk)(0);
}
