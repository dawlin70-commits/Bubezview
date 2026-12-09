#pragma once

#include <QString>
#include <QByteArray>
#include <QUrl>
#include <QChar>
#include <QDateTime>

/**
 * @brief Represents extracted GPS geographic coordinates from EXIF metadata.
 */
struct ExifGpsData {
    bool hasGps = false;             ///< True if valid GPS coordinates were extracted.
    double latitude = 0.0;           ///< Signed decimal latitude (-90.0 to +90.0).
    double longitude = 0.0;          ///< Signed decimal longitude (-180.0 to +180.0).
    double altitude = 0.0;           ///< Altitude in meters.
    bool belowSeaLevel = false;      ///< True if altitude reference is below sea level.
    QChar latitudeRef = 'N';         ///< 'N' or 'S'
    QChar longitudeRef = 'E';        ///< 'E' or 'W'

    /**
     * @brief Formats coordinates in Degrees, Minutes, Seconds (DMS).
     * Example: 45° 27' 51.2" N, 9° 11' 22.4" E
     */
    QString formattedDms() const;

    /**
     * @brief Formats coordinates in decimal notation.
     * Example: 45.464222, 9.189556
     */
    QString formattedDecimal() const;

    /**
     * @brief Generates an OpenStreetMap URL centered on the coordinates with a marker pin.
     */
    QUrl openStreetMapUrl() const;

    /**
     * @brief Generates a Google Maps URL centered on the coordinates.
     */
    QUrl googleMapsUrl() const;
};

/**
 * @brief Structured EXIF photography and device metadata extracted from image files.
 */
struct ExifData {
    bool hasExif = false;            ///< True if valid EXIF metadata was discovered.
    QString make;                    ///< Camera / Smartphone manufacturer (e.g. Apple, Sony, Canon).
    QString model;                   ///< Camera / Smartphone device model (e.g. iPhone 15 Pro, ILCE-7M4).
    QString software;                ///< Firmware or editing software version.
    QString dateTimeOriginal;        ///< Timestamp when the photo was originally taken.
    QString exposureTime;            ///< Shutter speed formatted string (e.g. "1/250 s" or "2.5 s").
    QString fNumber;                 ///< Aperture / f-stop string (e.g. "f/1.8").
    int isoSpeed = 0;                ///< ISO sensitivity rating (e.g. 100, 800, 3200).
    double focalLength = 0.0;        ///< Lens focal length in millimeters (e.g. 24.0 mm).
    int focalLength35mm = 0;         ///< 35mm equivalent focal length in millimeters.
    QString lensModel;               ///< Lens identification string.
    int flash = -1;                  ///< Flash state (-1 = unknown, 0 = not fired, 1 = fired).
    int orientation = 1;             ///< EXIF orientation tag (1 to 8).
    ExifGpsData gps;                 ///< Geographic location metadata.
    QString city;                    ///< City name from XMP (photoshop:City).
    QString country;                 ///< Country name from XMP (photoshop:Country).
    QString location;                ///< Specific sub-location from XMP (Iptc4xmpCore:Location).
    QString description;             ///< Image description from XMP (dc:description) or EXIF (0x010E).
    QString author;                  ///< Author / creator from XMP (dc:creator) or EXIF (0x013B).
};

/**
 * @brief Editable metadata payload written losslessly to JPEG/WebP photos (EXIF + XMP).
 */
struct PhotoMetadataUpdate {
    QDateTime dateTimeOriginal;      ///< New capture date/time (if valid, written to EXIF DateTimeOriginal).
    bool hasGps = false;             ///< True if GPS coordinates should be written.
    double latitude = 0.0;           ///< Signed decimal latitude (-90..90).
    double longitude = 0.0;          ///< Signed decimal longitude (-180..180).
    QString city;                    ///< City name (photoshop:City).
    QString country;                 ///< Country name (photoshop:Country).
    QString location;                ///< Specific location / landmark (Iptc4xmpCore:Location).
    QString description;             ///< Caption / description (dc:description).
    QString author;                  ///< Author / photographer (dc:creator).
};

/**
 * @brief Lightweight, safe, zero-dependency C++ parser for EXIF and GPS metadata.
 *
 * Supports JPEG (APP1 marker), TIFF, and WebP EXIF payloads with strict bounds checking.
 */
class ExifParser {
public:
    /**
     * @brief Parses EXIF metadata directly from a file on disk.
     * @param filePath Absolute path to the image file.
     * @return Extracted ExifData structure.
     */
    static ExifData parseFile(const QString &filePath);

    /**
     * @brief Parses EXIF metadata from raw binary buffer.
     * @param data Binary payload containing image headers or raw EXIF stream.
     * @return Extracted ExifData structure.
     */
    static ExifData parseData(const QByteArray &data);

    /**
     * @brief Checks whether a file path uses a photo format that supports EXIF injection (JPEG or WebP).
     * @param filePath Target or source file path.
     * @return True for .jpg, .jpeg, and .webp files; false for screenshots/icons/other formats.
     */
    static bool isPhotoExifFormat(const QString &filePath);

    /**
     * @brief Checks whether a file path is a read-only image format that Qt cannot overwrite losslessly (RAW, SVG, GIF).
     * @param filePath Image file path.
     * @return True if the format should only be rotated in-memory in View mode without writing to disk.
     */
    static bool isReadOnlyImageFormat(const QString &filePath);

    /**
     * @brief Returns the oldest valid filesystem timestamp between birthTime and lastModified.
     * @param filePath Path to the existing file on disk.
     * @return The earliest valid QDateTime, or an invalid QDateTime if unavailable.
     */
    static QDateTime oldestFileTimestamp(const QString &filePath);

    /**
     * @brief Extracts the raw TIFF-formatted EXIF payload (starting with "II" or "MM") from a JPEG or WebP file.
     * @param filePath Absolute path to the source image file.
     * @return Raw TIFF EXIF payload without any "Exif\\0\\0" prefix, or an empty QByteArray if none found.
     */
    static QByteArray extractRawTiffExif(const QString &filePath);

    /**
     * @brief Extracts the raw TIFF-formatted EXIF payload from an in-memory JPEG or WebP buffer.
     * @param data Raw image bytes.
     * @return Raw TIFF EXIF payload without any "Exif\\0\\0" prefix, or an empty QByteArray if none found.
     */
    static QByteArray extractRawTiffExifFromData(const QByteArray &data);

    /**
     * @brief Resets the IFD0 Orientation tag (0x0112) inside a raw TIFF EXIF payload to 1 (Normal).
     *
     * Must be called before re-injecting EXIF into an image saved by QImage, because QImageReader
     * auto-transform has already baked the orientation into the pixel buffer.
     *
     * @param tiffExifData Raw TIFF EXIF payload modified in-place.
     */
    static void normalizeOrientation(QByteArray &tiffExifData);

    /**
     * @brief Updates the IFD0 Orientation tag (0x0112) inside an existing raw TIFF EXIF payload in-place.
     * @param tiffExifData Raw TIFF EXIF payload modified in-place.
     * @param orientation New EXIF orientation value (1 to 8).
     * @return True if an Orientation tag was found and updated; false if none existed in IFD0.
     */
    static bool setOrientation(QByteArray &tiffExifData, int orientation);

    /**
     * @brief Computes the resulting EXIF Orientation tag (1..8) after rotating clockwise by 90-degree steps.
     * @param currentOrientation Existing EXIF orientation (1..8; invalid values default to 1).
     * @param quarterTurnsCW Number of 90-degree clockwise steps (positive or negative).
     * @return Resulting EXIF orientation value (1..8).
     */
    static int rotatedOrientation(int currentOrientation, int quarterTurnsCW);

    /**
     * @brief Builds a minimal, standards-compliant Little-Endian TIFF EXIF payload containing a timestamp.
     *
     * Populates IFD0 Orientation (0x0112), IFD0 DateTime (0x0132), and Exif SubIFD DateTimeOriginal (0x9003)
     * and DateTimeDigitized (0x9004) formatted as "YYYY:MM:DD HH:MM:SS".
     *
     * @param dateTime Timestamp to encode in the EXIF tags.
     * @param orientation EXIF orientation value (1 to 8, default 1 = Normal).
     * @return Raw TIFF EXIF payload, or empty QByteArray if dateTime is invalid.
     */
    static QByteArray buildMinimalExif(const QDateTime &dateTime, int orientation = 1);

    /**
     * @brief Performs a 100% lossless rotation of a JPEG or WebP photo by updating only its EXIF Orientation tag.
     *
     * Image pixel data is never decoded or re-compressed. If the file has no EXIF yet, a minimal EXIF
     * payload is created using the oldest valid filesystem timestamp and the new orientation.
     * Preserves the original filesystem modification timestamp.
     *
     * @param filePath Absolute path to the JPEG or WebP file on disk.
     * @param quarterTurnsCW Number of 90-degree clockwise rotation steps (e.g. 1, 2, 3, or -1).
     * @return True if the file was updated losslessly; false if a pixel-based fallback is required.
     */
    static bool rotateLosslessExif(const QString &filePath, int quarterTurnsCW);

    /**
     * @brief Injects a raw TIFF EXIF payload into an existing JPEG or WebP file on disk in-place.
     *
     * Uses in-place truncation (WriteOnly | Truncate) to preserve the underlying inode and
     * Linux filesystem birthTime when overwriting an existing file.
     *
     * @param filePath Absolute path to the JPEG or WebP file to update.
     * @param tiffExifData Raw TIFF EXIF payload (starting with "II" or "MM").
     * @return True if EXIF metadata was successfully injected; false otherwise.
     */
    static bool injectExifToFile(const QString &filePath, const QByteArray &tiffExifData);

    /**
     * @brief Builds a minimal TIFF EXIF payload with timestamp, orientation, and optional GPS SubIFD.
     * @param dateTime Capture date/time.
     * @param orientation EXIF orientation (1..8).
     * @param hasGps True to include a standard GPS SubIFD (0x8825) with DMS rational coordinates.
     * @param latitude Signed decimal latitude (-90..90).
     * @param longitude Signed decimal longitude (-180..180).
     * @return Raw TIFF EXIF payload, or empty QByteArray if dateTime is invalid.
     */
    static QByteArray buildMinimalExifWithGps(const QDateTime &dateTime, int orientation,
                                              bool hasGps, double latitude, double longitude);

    /**
     * @brief Writes editable photo metadata (EXIF DateTimeOriginal/GPS + XMP City/Country/Location/Description/Author)
     *        into a JPEG or WebP file 100% losslessly without re-encoding image pixels.
     * @param filePath Absolute path to the JPEG or WebP file on disk.
     * @param meta Metadata fields to write.
     * @return True if metadata was successfully written; false otherwise.
     */
    static bool writeMetadataLossless(const QString &filePath, const PhotoMetadataUpdate &meta);

    /**
     * @brief Removes all EXIF, XMP, IPTC, and comment metadata from a JPEG or WebP file 100% losslessly
     *        (for privacy before sharing) while preserving ICC color profiles and image pixels.
     * @param filePath Absolute path to the JPEG or WebP file on disk.
     * @return True if metadata was stripped successfully; false otherwise.
     */
    static bool stripMetadataLossless(const QString &filePath);

    /**
     * @brief Extracts the raw UTF-8 XMP XML packet from a JPEG (APP1) or WebP (XMP chunk) file.
     * @param filePath Absolute path to the source image file.
     * @return Raw XMP XML bytes, or empty QByteArray if none found.
     */
    static QByteArray extractRawXmp(const QString &filePath);

    /**
     * @brief Injects or replaces an XMP XML packet inside a JPEG (APP1) or WebP (XMP chunk) file in-place.
     * @param filePath Target JPEG or WebP file path.
     * @param xmpXml UTF-8 XMP XML packet bytes.
     * @return True if injected successfully; false otherwise.
     */
    static bool injectXmpToFile(const QString &filePath, const QByteArray &xmpXml);

    /**
     * @brief Removes any existing XMP APP1 segment (JPEG) or XMP chunk (WebP) from a file in-place.
     * @param filePath Target JPEG or WebP file path.
     * @return True if file was updated (or had no XMP); false on I/O error.
     */
    static bool removeXmpFromFile(const QString &filePath);

private:
    /**
     * @brief Parses TIFF-formatted IFD structures starting at the given offset.
     * @param data Full raw buffer.
     * @param tiffStart Byte index in buffer where TIFF header begins.
     * @param exif Output structure populated with parsed values.
     */
    static void parseTiffPayload(const QByteArray &data, int tiffStart, ExifData &exif);

    /**
     * @brief Parses an XMP XML payload (if present) and populates city/country/location/description/author/GPS fields.
     * @param xmpXml UTF-8 XMP XML packet bytes.
     * @param exif Output structure populated with parsed XMP values.
     */
    static void parseXmpPayload(const QByteArray &xmpXml, ExifData &exif);
};
