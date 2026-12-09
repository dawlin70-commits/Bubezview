#include "exif_parser.h"
#include <QFile>
#include <QFileInfo>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <cmath>

QString ExifGpsData::formattedDms() const
{
    if (!hasGps) return QString();

    auto toDms = [](double coord, int &deg, int &min, double &sec) {
        double absCoord = std::abs(coord);
        deg = static_cast<int>(absCoord);
        double minFull = (absCoord - deg) * 60.0;
        min = static_cast<int>(minFull);
        sec = (minFull - min) * 60.0;
        if (std::round(sec * 10.0) >= 600.0) {
            sec = 0.0;
            min++;
            if (min >= 60) {
                min = 0;
                deg++;
            }
        }
    };

    int latDeg = 0, latMin = 0, lonDeg = 0, lonMin = 0;
    double latSec = 0.0, lonSec = 0.0;
    toDms(latitude, latDeg, latMin, latSec);
    toDms(longitude, lonDeg, lonMin, lonSec);

    return QString("%1° %2' %3\" %4, %5° %6' %7\" %8")
        .arg(latDeg)
        .arg(latMin)
        .arg(latSec, 0, 'f', 1)
        .arg(latitudeRef)
        .arg(lonDeg)
        .arg(lonMin)
        .arg(lonSec, 0, 'f', 1)
        .arg(longitudeRef);
}

QString ExifGpsData::formattedDecimal() const
{
    if (!hasGps) return QString();
    return QString("%1, %2")
        .arg(QString::number(latitude, 'f', 6),
             QString::number(longitude, 'f', 6));
}

QUrl ExifGpsData::openStreetMapUrl() const
{
    if (!hasGps) return QUrl();
    const QString latStr = QString::number(latitude, 'f', 6);
    const QString lonStr = QString::number(longitude, 'f', 6);
    return QUrl(QString("https://www.openstreetmap.org/?mlat=%1&mlon=%2#map=16/%1/%2")
                    .arg(latStr, lonStr));
}

QUrl ExifGpsData::googleMapsUrl() const
{
    if (!hasGps) return QUrl();
    const QString latStr = QString::number(latitude, 'f', 6);
    const QString lonStr = QString::number(longitude, 'f', 6);
    return QUrl(QString("https://www.google.com/maps/search/?api=1&query=%1,%2")
                    .arg(latStr, lonStr));
}

ExifData ExifParser::parseFile(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return ExifData();
    }

    // Peek container signature first so WebP files > 256 KB can seek directly to trailing EXIF/XMP chunks
    const QByteArray sig = file.read(12);
    if (sig.size() == 12 &&
        sig[0] == 'R' && sig[1] == 'I' && sig[2] == 'F' && sig[3] == 'F' &&
        sig[8] == 'W' && sig[9] == 'E' && sig[10] == 'B' && sig[11] == 'P') {
        ExifData exif;
        const qint64 fileSize = file.size();
        qint64 pos = 12;
        while (pos + 8 <= fileSize) {
            if (!file.seek(pos)) break;
            const QByteArray hdr = file.read(8);
            if (hdr.size() != 8) break;
            const unsigned char *h = reinterpret_cast<const unsigned char*>(hdr.constData());
            const quint32 chunkLen = static_cast<quint32>(h[4]) |
                                     (static_cast<quint32>(h[5]) << 8) |
                                     (static_cast<quint32>(h[6]) << 16) |
                                     (static_cast<quint32>(h[7]) << 24);
            if (pos + 8 + static_cast<qint64>(chunkLen) > fileSize) break;
            if (qstrncmp(hdr.constData(), "EXIF", 4) == 0 && chunkLen >= 8 && chunkLen <= 4 * 1024 * 1024) {
                QByteArray payload = file.read(static_cast<qint64>(chunkLen));
                if (payload.size() >= 6 &&
                    payload[0] == 'E' && payload[1] == 'x' && payload[2] == 'i' &&
                    payload[3] == 'f' && payload[4] == '\0' && payload[5] == '\0') {
                    parseTiffPayload(payload, 6, exif);
                } else {
                    parseTiffPayload(payload, 0, exif);
                }
            } else if (qstrncmp(hdr.constData(), "XMP ", 4) == 0 && chunkLen >= 16 && chunkLen <= 2 * 1024 * 1024) {
                const QByteArray xmp = file.read(static_cast<qint64>(chunkLen));
                parseXmpPayload(xmp, exif);
            }
            pos += 8 + static_cast<qint64>(chunkLen) + (chunkLen & 1u);
        }
        file.close();
        return exif;
    }

    // For JPEG/TIFF, read header chunk (256 KB is sufficient to encompass almost any EXIF APP1 payload)
    file.seek(0);
    const QByteArray headerData = file.read(262144);
    file.close();

    return parseData(headerData);
}

ExifData ExifParser::parseData(const QByteArray &data)
{
    ExifData exif;
    const int sz = data.size();
    if (sz < 16) return exif;

    const unsigned char *buf = reinterpret_cast<const unsigned char*>(data.constData());

    // 1. JPEG Detection (0xFFD8)
    if (buf[0] == 0xFF && buf[1] == 0xD8) {
        int offset = 2;
        while (offset + 4 <= sz) {
            if (buf[offset] != 0xFF) {
                offset++;
                continue;
            }
            unsigned char marker = buf[offset + 1];
            // Stop at Start of Scan (SOS) or End of Image (EOI)
            if (marker == 0xDA || marker == 0xD9) {
                break;
            }
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) {
                offset += 2;
                continue;
            }

            int markerLen = (static_cast<int>(buf[offset + 2]) << 8) | static_cast<int>(buf[offset + 3]);
            if (markerLen < 2 || offset + 2 + markerLen > sz) {
                break;
            }

            // APP1 Marker (0xFFE1) -> Check for "Exif\0\0" or XMP "http://ns.adobe.com/xap/1.0/\0"
            if (marker == 0xE1 && markerLen >= 8) {
                if (offset + 10 <= sz &&
                    buf[offset + 4] == 'E' && buf[offset + 5] == 'x' &&
                    buf[offset + 6] == 'i' && buf[offset + 7] == 'f' &&
                    buf[offset + 8] == 0 && buf[offset + 9] == 0) {
                    // TIFF header starts right after "Exif\0\0"
                    parseTiffPayload(data, offset + 10, exif);
                } else if (markerLen > 31 &&
                           offset + 33 <= sz &&
                           qstrncmp(reinterpret_cast<const char*>(buf + offset + 4), "http://ns.adobe.com/xap/1.0/", 28) == 0 &&
                           buf[offset + 32] == 0) {
                    parseXmpPayload(data.mid(offset + 33, markerLen - 31), exif);
                }
            }
            offset += 2 + markerLen;
        }
        return exif;
    }

    // 2. Direct TIFF Detection ("II\x2A\x00" or "MM\x00\x2A")
    if ((buf[0] == 'I' && buf[1] == 'I') || (buf[0] == 'M' && buf[1] == 'M')) {
        parseTiffPayload(data, 0, exif);
        return exif;
    }

    // 3. WebP Detection ("RIFF....WEBP")
    if (sz >= 32 && buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F' &&
        buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        int chunkOffset = 12;
        while (chunkOffset + 8 <= sz) {
            const char *fourcc = reinterpret_cast<const char*>(buf + chunkOffset);
            quint32 chunkLen = static_cast<quint32>(buf[chunkOffset + 4]) |
                               (static_cast<quint32>(buf[chunkOffset + 5]) << 8) |
                               (static_cast<quint32>(buf[chunkOffset + 6]) << 16) |
                               (static_cast<quint32>(buf[chunkOffset + 7]) << 24);

            if (qstrncmp(fourcc, "EXIF", 4) == 0) {
                int exifPayloadOffset = chunkOffset + 8;
                if (exifPayloadOffset + 6 <= sz &&
                    buf[exifPayloadOffset] == 'E' && buf[exifPayloadOffset + 1] == 'x' &&
                    buf[exifPayloadOffset + 2] == 'i' && buf[exifPayloadOffset + 3] == 'f' &&
                    buf[exifPayloadOffset + 4] == 0 && buf[exifPayloadOffset + 5] == 0) {
                    parseTiffPayload(data, exifPayloadOffset + 6, exif);
                } else {
                    parseTiffPayload(data, exifPayloadOffset, exif);
                }
            } else if (qstrncmp(fourcc, "XMP ", 4) == 0 && chunkLen >= 16 &&
                       chunkOffset + 8 + static_cast<int>(chunkLen) <= sz) {
                parseXmpPayload(data.mid(chunkOffset + 8, static_cast<int>(chunkLen)), exif);
            }
            chunkOffset += 8 + ((chunkLen + 1) & ~1);
        }
    }

    return exif;
}

void ExifParser::parseTiffPayload(const QByteArray &data, int tiffStart, ExifData &exif)
{
    const int sz = data.size();
    if (tiffStart + 8 > sz) return;

    const unsigned char *buf = reinterpret_cast<const unsigned char*>(data.constData());

    bool littleEndian = false;
    if (buf[tiffStart] == 'I' && buf[tiffStart + 1] == 'I') {
        littleEndian = true;
    } else if (buf[tiffStart] == 'M' && buf[tiffStart + 1] == 'M') {
        littleEndian = false;
    } else {
        return;
    }

    // Endian-aware safe reader functions with bounds checking
    auto readU16 = [&](int off) -> quint16 {
        if (off < 0 || off + 2 > sz) return 0;
        if (littleEndian) {
            return static_cast<quint16>(buf[off]) | (static_cast<quint16>(buf[off + 1]) << 8);
        }
        return (static_cast<quint16>(buf[off]) << 8) | static_cast<quint16>(buf[off + 1]);
    };

    auto readU32 = [&](int off) -> quint32 {
        if (off < 0 || off + 4 > sz) return 0;
        if (littleEndian) {
            return static_cast<quint32>(buf[off]) |
                   (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) |
                   (static_cast<quint32>(buf[off + 3]) << 24);
        }
        return (static_cast<quint32>(buf[off]) << 24) |
               (static_cast<quint32>(buf[off + 1]) << 16) |
               (static_cast<quint32>(buf[off + 2]) << 8) |
               static_cast<quint32>(buf[off + 3]);
    };

    auto readRational = [&](int off, double &val) -> bool {
        if (off < 0 || off + 8 > sz) return false;
        quint32 num = readU32(off);
        quint32 den = readU32(off + 4);
        if (den == 0) return false;
        val = static_cast<double>(num) / static_cast<double>(den);
        return true;
    };

    auto readString = [&](int off, int count) -> QString {
        if (off < 0 || off + count > sz || count <= 0) return QString();
        const char *strBytes = reinterpret_cast<const char*>(buf + off);
        // Find actual null terminator or use full count
        int actualLen = 0;
        while (actualLen < count && strBytes[actualLen] != '\0') {
            actualLen++;
        }
        return QString::fromUtf8(strBytes, actualLen).trimmed();
    };

    // Check TIFF magic number 42 (0x002A)
    if (readU16(tiffStart + 2) != 42) {
        return;
    }

    exif.hasExif = true;

    quint32 ifd0Offset = readU32(tiffStart + 4);
    if (ifd0Offset == 0 || ifd0Offset >= static_cast<quint32>(sz) || tiffStart + static_cast<int>(ifd0Offset) >= sz) {
        return;
    }

    quint32 exifSubIfdOffset = 0;
    quint32 gpsSubIfdOffset = 0;

    // Helper to parse directory entries in an IFD
    auto parseDirectory = [&](int ifdPos, int category) {
        // category: 0 = IFD0, 1 = ExifSubIFD, 2 = GpsSubIFD
        int dirStart = tiffStart + ifdPos;
        if (dirStart < 0 || dirStart + 2 > sz) return;

        quint16 numEntries = readU16(dirStart);
        int currentEntry = dirStart + 2;

        for (int i = 0; i < numEntries && currentEntry + 12 <= sz; ++i, currentEntry += 12) {
            quint16 tag = readU16(currentEntry);
            quint16 type = readU16(currentEntry + 2);
            quint32 count = readU32(currentEntry + 4);

            int valOffset = currentEntry + 8;
            int typeSize = 1;
            if (type == 3) typeSize = 2; // SHORT
            else if (type == 4 || type == 9) typeSize = 4; // LONG / SLONG
            else if (type == 5 || type == 10) typeSize = 8; // RATIONAL

            qint64 totalBytes = static_cast<qint64>(count) * typeSize;
            int dataPos = valOffset;
            if (totalBytes > 4) {
                quint32 rawOff = readU32(valOffset);
                if (rawOff >= static_cast<quint32>(sz)) continue;
                dataPos = tiffStart + static_cast<int>(rawOff);
            }
            if (dataPos < 0 || dataPos >= sz) continue;

            if (category == 0) { // IFD0
                if (tag == 0x010E && (type == 2)) { // ImageDescription
                    if (exif.description.isEmpty()) {
                        exif.description = readString(dataPos, count);
                    }
                } else if (tag == 0x010F && (type == 2)) { // Make
                    exif.make = readString(dataPos, count);
                } else if (tag == 0x0110 && (type == 2)) { // Model
                    exif.model = readString(dataPos, count);
                } else if (tag == 0x0131 && (type == 2)) { // Software
                    exif.software = readString(dataPos, count);
                } else if (tag == 0x013B && (type == 2)) { // Artist
                    if (exif.author.isEmpty()) {
                        exif.author = readString(dataPos, count);
                    }
                } else if (tag == 0x0132 && (type == 2)) { // DateTime
                    if (exif.dateTimeOriginal.isEmpty()) {
                        exif.dateTimeOriginal = readString(dataPos, count);
                    }
                } else if (tag == 0x0112 && (type == 3)) { // Orientation
                    exif.orientation = readU16(dataPos);
                } else if (tag == 0x8769) { // Exif SubIFD Pointer
                    exifSubIfdOffset = readU32(dataPos);
                } else if (tag == 0x8825) { // GPS SubIFD Pointer
                    gpsSubIfdOffset = readU32(dataPos);
                }
            } else if (category == 1) { // Exif SubIFD
                if (tag == 0x9003 && (type == 2)) { // DateTimeOriginal
                    exif.dateTimeOriginal = readString(dataPos, count);
                } else if (tag == 0x829A && (type == 5)) { // ExposureTime
                    double expTime = 0.0;
                    if (readRational(dataPos, expTime) && expTime > 0.0) {
                        if (expTime < 1.0) {
                            int denom = static_cast<int>(std::round(1.0 / expTime));
                            exif.exposureTime = QString("1/%1 s").arg(denom);
                        } else {
                            exif.exposureTime = QString("%1 s").arg(expTime, 0, 'f', 1);
                        }
                    }
                } else if (tag == 0x829D && (type == 5)) { // FNumber
                    double fn = 0.0;
                    if (readRational(dataPos, fn) && fn > 0.0) {
                        exif.fNumber = QString("f/%1").arg(fn, 0, 'f', 1);
                    }
                } else if (tag == 0x8827 && (type == 3 || type == 4)) { // ISO
                    exif.isoSpeed = (type == 3) ? readU16(dataPos) : static_cast<int>(readU32(dataPos));
                } else if (tag == 0x920A && (type == 5)) { // FocalLength
                    double fl = 0.0;
                    if (readRational(dataPos, fl)) {
                        exif.focalLength = fl;
                    }
                } else if (tag == 0xA405 && (type == 3 || type == 4)) { // 35mm equivalent
                    exif.focalLength35mm = (type == 3) ? readU16(dataPos) : static_cast<int>(readU32(dataPos));
                } else if (tag == 0x9209 && (type == 3)) { // Flash
                    exif.flash = readU16(dataPos) & 0x01;
                } else if (tag == 0xA434 && (type == 2)) { // LensModel
                    exif.lensModel = readString(dataPos, count);
                }
            } else if (category == 2) { // GPS SubIFD
                if (tag == 0x0001 && (type == 2)) { // LatitudeRef
                    QString ref = readString(dataPos, count);
                    if (!ref.isEmpty()) exif.gps.latitudeRef = ref.at(0).toUpper();
                } else if (tag == 0x0002 && (type == 5) && count >= 3) { // Latitude
                    double deg = 0.0, min = 0.0, sec = 0.0;
                    readRational(dataPos, deg);
                    readRational(dataPos + 8, min);
                    readRational(dataPos + 16, sec);
                    exif.gps.latitude = deg + (min / 60.0) + (sec / 3600.0);
                    exif.gps.hasGps = true;
                } else if (tag == 0x0003 && (type == 2)) { // LongitudeRef
                    QString ref = readString(dataPos, count);
                    if (!ref.isEmpty()) exif.gps.longitudeRef = ref.at(0).toUpper();
                } else if (tag == 0x0004 && (type == 5) && count >= 3) { // Longitude
                    double deg = 0.0, min = 0.0, sec = 0.0;
                    readRational(dataPos, deg);
                    readRational(dataPos + 8, min);
                    readRational(dataPos + 16, sec);
                    exif.gps.longitude = deg + (min / 60.0) + (sec / 3600.0);
                    exif.gps.hasGps = true;
                } else if (tag == 0x0005) { // AltitudeRef
                    exif.gps.belowSeaLevel = (buf[dataPos] == 1);
                } else if (tag == 0x0006 && (type == 5)) { // Altitude
                    double alt = 0.0;
                    if (readRational(dataPos, alt)) {
                        exif.gps.altitude = alt;
                    }
                }
            }
        }
    };

    // 1. Parse IFD0
    parseDirectory(static_cast<int>(ifd0Offset), 0);

    // 2. Parse Exif SubIFD if found
    if (exifSubIfdOffset > 0 && exifSubIfdOffset < static_cast<quint32>(sz) &&
        tiffStart + static_cast<int>(exifSubIfdOffset) < sz) {
        parseDirectory(static_cast<int>(exifSubIfdOffset), 1);
    }

    // 3. Parse GPS SubIFD if found
    if (gpsSubIfdOffset > 0 && gpsSubIfdOffset < static_cast<quint32>(sz) &&
        tiffStart + static_cast<int>(gpsSubIfdOffset) < sz) {
        parseDirectory(static_cast<int>(gpsSubIfdOffset), 2);
    }

    // Apply hemisphere signs to GPS decimal coordinates
    if (exif.gps.hasGps) {
        if (exif.gps.latitudeRef == 'S') {
            exif.gps.latitude = -std::abs(exif.gps.latitude);
        } else {
            exif.gps.latitude = std::abs(exif.gps.latitude);
        }
        if (exif.gps.longitudeRef == 'W') {
            exif.gps.longitude = -std::abs(exif.gps.longitude);
        } else {
            exif.gps.longitude = std::abs(exif.gps.longitude);
        }
    }
}

bool ExifParser::isPhotoExifFormat(const QString &filePath)
{
    const QString ext = QFileInfo(filePath).suffix().toLower();
    return ext == QLatin1String("jpg") ||
           ext == QLatin1String("jpeg") ||
           ext == QLatin1String("webp");
}

bool ExifParser::isReadOnlyImageFormat(const QString &filePath)
{
    const QString ext = QFileInfo(filePath).suffix().toLower();
    static const QStringList kReadOnlyExts = {
        QStringLiteral("raw"), QStringLiteral("dng"), QStringLiteral("cr2"), QStringLiteral("cr3"),
        QStringLiteral("nef"), QStringLiteral("nrw"), QStringLiteral("arw"), QStringLiteral("srf"),
        QStringLiteral("sr2"), QStringLiteral("raf"), QStringLiteral("orf"), QStringLiteral("rw2"),
        QStringLiteral("pef"), QStringLiteral("ptx"), QStringLiteral("kdc"), QStringLiteral("dcr"),
        QStringLiteral("svg"), QStringLiteral("svgz"), QStringLiteral("gif")
    };
    return kReadOnlyExts.contains(ext);
}

QDateTime ExifParser::oldestFileTimestamp(const QString &filePath)
{
    if (filePath.isEmpty()) {
        return QDateTime();
    }
    const QFileInfo fi(filePath);
    if (!fi.exists()) {
        return QDateTime();
    }

    const QDateTime birth = fi.birthTime();
    const QDateTime modified = fi.lastModified();
    if (birth.isValid() && modified.isValid()) {
        return (birth < modified) ? birth : modified;
    }
    return modified.isValid() ? modified : birth;
}

static bool hasValidTiffHeader(const QByteArray &tiff)
{
    if (tiff.size() < 8) return false;
    const unsigned char *b = reinterpret_cast<const unsigned char*>(tiff.constData());
    if (b[0] == 'I' && b[1] == 'I' && b[2] == 0x2A && b[3] == 0x00) return true;
    if (b[0] == 'M' && b[1] == 'M' && b[2] == 0x00 && b[3] == 0x2A) return true;
    return false;
}

QByteArray ExifParser::extractRawTiffExif(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }

    const QByteArray sig = file.read(12);
    if (sig.size() < 2) {
        return QByteArray();
    }

    const unsigned char *s = reinterpret_cast<const unsigned char*>(sig.constData());

    // WebP ("RIFF....WEBP"): seek through RIFF chunks so large files do not need to be buffered in full
    if (sig.size() == 12 &&
        s[0] == 'R' && s[1] == 'I' && s[2] == 'F' && s[3] == 'F' &&
        s[8] == 'W' && s[9] == 'E' && s[10] == 'B' && s[11] == 'P') {
        const qint64 fileSize = file.size();
        qint64 pos = 12;
        while (pos + 8 <= fileSize) {
            if (!file.seek(pos)) break;
            const QByteArray hdr = file.read(8);
            if (hdr.size() != 8) break;
            const unsigned char *h = reinterpret_cast<const unsigned char*>(hdr.constData());
            const quint32 chunkLen = static_cast<quint32>(h[4]) |
                                     (static_cast<quint32>(h[5]) << 8) |
                                     (static_cast<quint32>(h[6]) << 16) |
                                     (static_cast<quint32>(h[7]) << 24);
            if (pos + 8 + static_cast<qint64>(chunkLen) > fileSize) break;

            if (qstrncmp(hdr.constData(), "EXIF", 4) == 0 && chunkLen >= 8 && chunkLen <= 4 * 1024 * 1024) {
                QByteArray payload = file.read(static_cast<qint64>(chunkLen));
                if (payload.size() >= 6 &&
                    payload[0] == 'E' && payload[1] == 'x' && payload[2] == 'i' &&
                    payload[3] == 'f' && payload[4] == '\0' && payload[5] == '\0') {
                    payload = payload.mid(6);
                }
                return hasValidTiffHeader(payload) ? payload : QByteArray();
            }

            // RIFF chunks are padded to even byte boundaries
            const qint64 paddedLen = static_cast<qint64>(chunkLen) + (chunkLen & 1u);
            pos += 8 + paddedLen;
        }
        return QByteArray();
    }

    // JPEG: EXIF APP1 resides in the header before Start of Scan
    if (s[0] == 0xFF && s[1] == 0xD8) {
        file.seek(0);
        const QByteArray headerData = file.read(262144);
        return extractRawTiffExifFromData(headerData);
    }

    return QByteArray();
}

QByteArray ExifParser::extractRawTiffExifFromData(const QByteArray &data)
{
    const int sz = data.size();
    if (sz < 16) return QByteArray();

    const unsigned char *buf = reinterpret_cast<const unsigned char*>(data.constData());

    // 1. JPEG (0xFFD8)
    if (buf[0] == 0xFF && buf[1] == 0xD8) {
        int offset = 2;
        while (offset + 4 <= sz) {
            if (buf[offset] != 0xFF) {
                offset++;
                continue;
            }
            const unsigned char marker = buf[offset + 1];
            if (marker == 0xDA || marker == 0xD9) {
                break;
            }
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) {
                offset += 2;
                continue;
            }

            const int markerLen = (static_cast<int>(buf[offset + 2]) << 8) | static_cast<int>(buf[offset + 3]);
            if (markerLen < 2 || offset + 2 + markerLen > sz) {
                break;
            }

            if (marker == 0xE1 && markerLen >= 16) {
                if (buf[offset + 4] == 'E' && buf[offset + 5] == 'x' &&
                    buf[offset + 6] == 'i' && buf[offset + 7] == 'f' &&
                    buf[offset + 8] == 0 && buf[offset + 9] == 0) {
                    const QByteArray tiff = data.mid(offset + 10, markerLen - 8);
                    return hasValidTiffHeader(tiff) ? tiff : QByteArray();
                }
            }
            offset += 2 + markerLen;
        }
        return QByteArray();
    }

    // 2. WebP ("RIFF....WEBP")
    if (sz >= 20 && buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F' &&
        buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        int chunkOffset = 12;
        while (chunkOffset + 8 <= sz) {
            const char *fourcc = reinterpret_cast<const char*>(buf + chunkOffset);
            const quint32 chunkLen = static_cast<quint32>(buf[chunkOffset + 4]) |
                                     (static_cast<quint32>(buf[chunkOffset + 5]) << 8) |
                                     (static_cast<quint32>(buf[chunkOffset + 6]) << 16) |
                                     (static_cast<quint32>(buf[chunkOffset + 7]) << 24);
            if (chunkLen > static_cast<quint32>(sz - chunkOffset - 8)) {
                break;
            }
            if (qstrncmp(fourcc, "EXIF", 4) == 0 && chunkLen >= 8) {
                QByteArray payload = data.mid(chunkOffset + 8, static_cast<int>(chunkLen));
                if (payload.size() >= 6 &&
                    payload[0] == 'E' && payload[1] == 'x' && payload[2] == 'i' &&
                    payload[3] == 'f' && payload[4] == '\0' && payload[5] == '\0') {
                    payload = payload.mid(6);
                }
                return hasValidTiffHeader(payload) ? payload : QByteArray();
            }
            chunkOffset += 8 + static_cast<int>((chunkLen + 1u) & ~1u);
        }
    }

    return QByteArray();
}

void ExifParser::normalizeOrientation(QByteArray &tiffExifData)
{
    setOrientation(tiffExifData, 1);
}

bool ExifParser::setOrientation(QByteArray &tiffExifData, int orientation)
{
    if (orientation < 1 || orientation > 8) return false;
    const int sz = tiffExifData.size();
    if (!hasValidTiffHeader(tiffExifData)) return false;

    unsigned char *buf = reinterpret_cast<unsigned char*>(tiffExifData.data());
    const bool littleEndian = (buf[0] == 'I' && buf[1] == 'I');

    auto readU16 = [&](int off) -> quint16 {
        if (off < 0 || off + 2 > sz) return 0;
        return littleEndian
            ? static_cast<quint16>(buf[off] | (buf[off + 1] << 8))
            : static_cast<quint16>((buf[off] << 8) | buf[off + 1]);
    };

    auto readU32 = [&](int off) -> quint32 {
        if (off < 0 || off + 4 > sz) return 0;
        if (littleEndian) {
            return static_cast<quint32>(buf[off]) |
                   (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) |
                   (static_cast<quint32>(buf[off + 3]) << 24);
        }
        return (static_cast<quint32>(buf[off]) << 24) |
               (static_cast<quint32>(buf[off + 1]) << 16) |
               (static_cast<quint32>(buf[off + 2]) << 8) |
               static_cast<quint32>(buf[off + 3]);
    };

    const quint32 ifd0Offset = readU32(4);
    if (ifd0Offset == 0 || ifd0Offset + 2 > static_cast<quint32>(sz)) return false;

    const int dirStart = static_cast<int>(ifd0Offset);
    const quint16 numEntries = readU16(dirStart);
    int entryPos = dirStart + 2;

    for (int i = 0; i < numEntries && entryPos + 12 <= sz; ++i, entryPos += 12) {
        const quint16 tag = readU16(entryPos);
        const quint16 type = readU16(entryPos + 2);
        const quint32 count = readU32(entryPos + 4);
        // Orientation tag (0x0112), SHORT (3), count 1 -> stored inline at entryPos + 8
        if (tag == 0x0112 && type == 3 && count == 1) {
            const quint16 val = static_cast<quint16>(orientation);
            if (littleEndian) {
                buf[entryPos + 8] = static_cast<unsigned char>(val & 0xFF);
                buf[entryPos + 9] = static_cast<unsigned char>((val >> 8) & 0xFF);
            } else {
                buf[entryPos + 8] = static_cast<unsigned char>((val >> 8) & 0xFF);
                buf[entryPos + 9] = static_cast<unsigned char>(val & 0xFF);
            }
            return true;
        }
    }
    return false;
}

int ExifParser::rotatedOrientation(int currentOrientation, int quarterTurnsCW)
{
    int orient = (currentOrientation >= 1 && currentOrientation <= 8) ? currentOrientation : 1;
    const int steps = ((quarterTurnsCW % 4) + 4) % 4;
    // Standard EXIF 90-degree clockwise state transitions:
    // Normal cycle:   1 -> 6 -> 3 -> 8 -> 1
    // Mirrored cycle: 2 -> 7 -> 4 -> 5 -> 2
    static constexpr int kCwNext[9] = { 1, 6, 7, 8, 5, 2, 3, 4, 1 };
    for (int i = 0; i < steps; ++i) {
        orient = kCwNext[orient];
    }
    return orient;
}

QByteArray ExifParser::buildMinimalExif(const QDateTime &dateTime, int orientation)
{
    if (!dateTime.isValid()) {
        return QByteArray();
    }
    const quint16 safeOrient = (orientation >= 1 && orientation <= 8) ? static_cast<quint16>(orientation) : 1;

    // Standard EXIF ASCII timestamp format: "YYYY:MM:DD HH:MM:SS\0" (exact 20 bytes)
    QByteArray dateStr = dateTime.toString(QStringLiteral("yyyy:MM:dd HH:mm:ss")).toLatin1();
    if (dateStr.size() != 19) {
        return QByteArray();
    }
    dateStr.append('\0');

    QByteArray out;
    out.reserve(140);

    auto appendU16LE = [&](quint16 v) {
        out.append(static_cast<char>(v & 0xFF));
        out.append(static_cast<char>((v >> 8) & 0xFF));
    };
    auto appendU32LE = [&](quint32 v) {
        out.append(static_cast<char>(v & 0xFF));
        out.append(static_cast<char>((v >> 8) & 0xFF));
        out.append(static_cast<char>((v >> 16) & 0xFF));
        out.append(static_cast<char>((v >> 24) & 0xFF));
    };

    // Layout (all offsets relative to TIFF header at byte 0):
    //   0..7   : TIFF header ("II", 42, ifd0Offset = 8)
    //   8..49  : IFD0 (3 entries: Orientation, DateTime, ExifOffset + nextIfd=0) -> 42 bytes
    //   50..69 : IFD0 DateTime ASCII string (20 bytes)
    //   70..99 : Exif SubIFD (2 entries: DateTimeOriginal, DateTimeDigitized + nextIfd=0) -> 30 bytes
    //   100..119: DateTimeOriginal ASCII string (20 bytes)
    //   120..139: DateTimeDigitized ASCII string (20 bytes)

    // 1. TIFF Header (Little-Endian)
    out.append('I');
    out.append('I');
    appendU16LE(42);
    appendU32LE(8);

    // 2. IFD0 (tags in ascending order per TIFF 6.0 spec)
    appendU16LE(3); // Number of directory entries

    // Entry 0: Orientation (0x0112), SHORT (3), count 1
    appendU16LE(0x0112);
    appendU16LE(3);
    appendU32LE(1);
    appendU16LE(safeOrient);
    appendU16LE(0);

    // Entry 1: DateTime (0x0132), ASCII (2), count 20, offset 50
    appendU16LE(0x0132);
    appendU16LE(2);
    appendU32LE(20);
    appendU32LE(50);

    // Entry 2: Exif SubIFD Pointer (0x8769), LONG (4), count 1, offset 70
    appendU16LE(0x8769);
    appendU16LE(4);
    appendU32LE(1);
    appendU32LE(70);

    appendU32LE(0); // Next IFD offset = 0

    // 3. DateTime string at offset 50
    out.append(dateStr);

    // 4. Exif SubIFD at offset 70 (tags in ascending order)
    appendU16LE(2); // Number of directory entries

    // Entry 0: DateTimeOriginal (0x9003), ASCII (2), count 20, offset 100
    appendU16LE(0x9003);
    appendU16LE(2);
    appendU32LE(20);
    appendU32LE(100);

    // Entry 1: DateTimeDigitized (0x9004), ASCII (2), count 20, offset 120
    appendU16LE(0x9004);
    appendU16LE(2);
    appendU32LE(20);
    appendU32LE(120);

    appendU32LE(0); // Next IFD offset = 0

    // 5. DateTimeOriginal & DateTimeDigitized strings at offsets 100 and 120
    out.append(dateStr);
    out.append(dateStr);

    return out;
}

bool ExifParser::injectExifToFile(const QString &filePath, const QByteArray &tiffExifData)
{
    if (filePath.isEmpty() || !hasValidTiffHeader(tiffExifData)) {
        return false;
    }

    QFile inFile(filePath);
    if (!inFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray raw = inFile.readAll();
    inFile.close();

    const int sz = raw.size();
    if (sz < 16) {
        return false;
    }

    const unsigned char *buf = reinterpret_cast<const unsigned char*>(raw.constData());
    QByteArray updated;

    // --- 1. JPEG Injection (APP1 marker 0xFFE1 with "Exif\0\0" header) ---
    if (buf[0] == 0xFF && buf[1] == 0xD8) {
        // JPEG APP1 segment length field is 16-bit unsigned (max 65535 = 2 + 6 + 65527)
        if (tiffExifData.size() > 65527) {
            return false;
        }

        const int segLen = 2 + 6 + tiffExifData.size();
        QByteArray app1;
        app1.reserve(2 + segLen);
        app1.append(static_cast<char>(0xFF));
        app1.append(static_cast<char>(0xE1));
        app1.append(static_cast<char>((segLen >> 8) & 0xFF));
        app1.append(static_cast<char>(segLen & 0xFF));
        app1.append("Exif\0\0", 6);
        app1.append(tiffExifData);

        updated.reserve(sz + app1.size());
        updated.append(raw.constData(), 2); // SOI (0xFFD8)

        int offset = 2;
        bool inserted = false;

        while (offset + 4 <= sz) {
            if (buf[offset] != 0xFF) {
                break;
            }
            const unsigned char marker = buf[offset + 1];
            // Stop scanning at Start of Scan (0xDA) or End of Image (0xD9)
            if (marker == 0xDA || marker == 0xD9) {
                break;
            }
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) {
                updated.append(raw.constData() + offset, 2);
                offset += 2;
                continue;
            }

            const int markerLen = (static_cast<int>(buf[offset + 2]) << 8) | static_cast<int>(buf[offset + 3]);
            if (markerLen < 2 || offset + 2 + markerLen > sz) {
                break;
            }

            // Keep APP0 (JFIF) right after SOI, then insert APP1 immediately following it
            if (marker == 0xE0) {
                updated.append(raw.constData() + offset, 2 + markerLen);
                offset += 2 + markerLen;
                if (!inserted) {
                    updated.append(app1);
                    inserted = true;
                }
                continue;
            }

            // Strip any pre-existing Exif APP1 segment so we never duplicate it
            if (marker == 0xE1 && markerLen >= 8 &&
                buf[offset + 4] == 'E' && buf[offset + 5] == 'x' &&
                buf[offset + 6] == 'i' && buf[offset + 7] == 'f' &&
                buf[offset + 8] == 0 && buf[offset + 9] == 0) {
                if (!inserted) {
                    updated.append(app1);
                    inserted = true;
                }
                offset += 2 + markerLen;
                continue;
            }

            if (!inserted) {
                updated.append(app1);
                inserted = true;
            }
            updated.append(raw.constData() + offset, 2 + markerLen);
            offset += 2 + markerLen;
        }

        if (!inserted) {
            updated.append(app1);
        }
        if (offset < sz) {
            updated.append(raw.constData() + offset, sz - offset);
        }
    }
    // --- 2. WebP Injection (RIFF container with VP8X EXIF flag + EXIF chunk) ---
    else if (sz >= 20 &&
             buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F' &&
             buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        auto readU32LE = [&](int off) -> quint32 {
            return static_cast<quint32>(buf[off]) |
                   (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) |
                   (static_cast<quint32>(buf[off + 3]) << 24);
        };
        auto appendU32LE = [](QByteArray &dst, quint32 v) {
            dst.append(static_cast<char>(v & 0xFF));
            dst.append(static_cast<char>((v >> 8) & 0xFF));
            dst.append(static_cast<char>((v >> 16) & 0xFF));
            dst.append(static_cast<char>((v >> 24) & 0xFF));
        };

        const char *firstFourCC = reinterpret_cast<const char*>(buf + 12);
        const quint32 firstLen = readU32LE(16);
        if (12 + 8 + static_cast<qint64>(firstLen) > sz) {
            return false;
        }

        // Build EXIF chunk (even-byte padded per RIFF spec)
        QByteArray exifChunk;
        exifChunk.reserve(8 + tiffExifData.size() + 1);
        exifChunk.append("EXIF", 4);
        appendU32LE(exifChunk, static_cast<quint32>(tiffExifData.size()));
        exifChunk.append(tiffExifData);
        if (tiffExifData.size() & 1) {
            exifChunk.append('\0');
        }

        updated.reserve(sz + 32 + exifChunk.size());
        updated.append("RIFF", 4);
        appendU32LE(updated, 0); // Placeholder for total RIFF size - 8
        updated.append("WEBP", 4);

        if (qstrncmp(firstFourCC, "VP8X", 4) == 0) {
            if (firstLen < 10) {
                return false;
            }
            // Copy all chunks except any pre-existing EXIF chunk, and set EXIF flag (bit 3 = 0x08) in VP8X
            int chunkOffset = 12;
            while (chunkOffset + 8 <= sz) {
                const char *cc = reinterpret_cast<const char*>(buf + chunkOffset);
                const quint32 len = readU32LE(chunkOffset + 4);
                const qint64 padded = static_cast<qint64>(len) + (len & 1u);
                if (chunkOffset + 8 + static_cast<qint64>(len) > sz) {
                    return false;
                }
                if (qstrncmp(cc, "EXIF", 4) != 0) {
                    const int copyBytes = static_cast<int>(qMin<qint64>(8 + padded, sz - chunkOffset));
                    const int vp8xPos = updated.size();
                    updated.append(raw.constData() + chunkOffset, copyBytes);
                    if (len & 1u && (chunkOffset + 8 + static_cast<qint64>(len) == sz)) {
                        updated.append('\0');
                    }
                    if (qstrncmp(cc, "VP8X", 4) == 0 && updated.size() > vp8xPos + 8) {
                        updated[vp8xPos + 8] = static_cast<char>(static_cast<unsigned char>(updated[vp8xPos + 8]) | 0x08u);
                    }
                }
                chunkOffset += 8 + static_cast<int>(padded);
            }
            updated.append(exifChunk);
        } else if (qstrncmp(firstFourCC, "VP8 ", 4) == 0 || qstrncmp(firstFourCC, "VP8L", 4) == 0) {
            // Simple WebP: extract canvas dimensions and upgrade to extended VP8X container
            const unsigned char *p = buf + 20;
            quint32 wMinus1 = 0;
            quint32 hMinus1 = 0;
            bool hasAlpha = false;

            if (qstrncmp(firstFourCC, "VP8L", 4) == 0) {
                if (firstLen < 5 || p[0] != 0x2F) {
                    return false;
                }
                const quint32 bits = static_cast<quint32>(p[1]) |
                                     (static_cast<quint32>(p[2]) << 8) |
                                     (static_cast<quint32>(p[3]) << 16) |
                                     (static_cast<quint32>(p[4]) << 24);
                wMinus1 = bits & 0x3FFFu;
                hMinus1 = (bits >> 14) & 0x3FFFu;
                hasAlpha = ((bits >> 28) & 0x01u) != 0;
            } else {
                // VP8 lossy bitstream: verify keyframe bit and 0x9D 0x01 0x2A start code
                if (firstLen < 10 || (p[0] & 0x01u) != 0 ||
                    p[3] != 0x9D || p[4] != 0x01 || p[5] != 0x2A) {
                    return false;
                }
                const quint32 w = (static_cast<quint32>(p[6]) | (static_cast<quint32>(p[7]) << 8)) & 0x3FFFu;
                const quint32 h = (static_cast<quint32>(p[8]) | (static_cast<quint32>(p[9]) << 8)) & 0x3FFFu;
                if (w == 0 || h == 0) {
                    return false;
                }
                wMinus1 = w - 1;
                hMinus1 = h - 1;
            }

            // Build 18-byte VP8X chunk (EXIF flag 0x08 + optional Alpha flag 0x10)
            updated.append("VP8X", 4);
            appendU32LE(updated, 10);
            updated.append(static_cast<char>(0x08u | (hasAlpha ? 0x10u : 0x00u)));
            updated.append('\0');
            updated.append('\0');
            updated.append('\0');
            updated.append(static_cast<char>(wMinus1 & 0xFFu));
            updated.append(static_cast<char>((wMinus1 >> 8) & 0xFFu));
            updated.append(static_cast<char>((wMinus1 >> 16) & 0xFFu));
            updated.append(static_cast<char>(hMinus1 & 0xFFu));
            updated.append(static_cast<char>((hMinus1 >> 8) & 0xFFu));
            updated.append(static_cast<char>((hMinus1 >> 16) & 0xFFu));

            // Append original VP8/VP8L chunk (ensuring even RIFF padding)
            updated.append(raw.constData() + 12, static_cast<int>(8 + firstLen));
            if (firstLen & 1u) {
                updated.append('\0');
            }
            updated.append(exifChunk);
        } else {
            return false;
        }

        // Patch RIFF size header (total size minus 8 bytes for "RIFF" + size field)
        const quint32 riffSize = static_cast<quint32>(updated.size() - 8);
        updated[4] = static_cast<char>(riffSize & 0xFFu);
        updated[5] = static_cast<char>((riffSize >> 8) & 0xFFu);
        updated[6] = static_cast<char>((riffSize >> 16) & 0xFFu);
        updated[7] = static_cast<char>((riffSize >> 24) & 0xFFu);
    } else {
        return false;
    }

    // Overwrite file in-place (Truncate) to preserve inode and Linux birthTime
    QFile outFile(filePath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const qint64 written = outFile.write(updated);
    outFile.close();
    return written == updated.size();
}

bool ExifParser::rotateLosslessExif(const QString &filePath, int quarterTurnsCW)
{
    const int steps = ((quarterTurnsCW % 4) + 4) % 4;
    if (steps == 0) {
        return true;
    }
    if (!isPhotoExifFormat(filePath) || !QFileInfo::exists(filePath)) {
        return false;
    }

    const QDateTime origMtime = QFileInfo(filePath).lastModified();
    const QDateTime oldestDate = oldestFileTimestamp(filePath);

    QByteArray tiffExif = extractRawTiffExif(filePath);
    if (!tiffExif.isEmpty()) {
        const ExifData parsed = parseData(tiffExif);
        const int newOrient = rotatedOrientation(parsed.orientation, steps);
        if (!setOrientation(tiffExif, newOrient)) {
            // IFD0 had no Orientation tag: only synthesize minimal EXIF if the stub had no real metadata
            if (parsed.dateTimeOriginal.isEmpty() && !parsed.gps.hasGps && parsed.model.isEmpty() && oldestDate.isValid()) {
                tiffExif = buildMinimalExif(oldestDate, newOrient);
            } else {
                // Avoid shifting offsets inside complex MakerNotes; caller will fall back safely
                return false;
            }
        }
    } else {
        const int newOrient = rotatedOrientation(1, steps);
        const QDateTime dt = oldestDate.isValid() ? oldestDate : QDateTime::currentDateTime();
        tiffExif = buildMinimalExif(dt, newOrient);
    }

    if (tiffExif.isEmpty() || !injectExifToFile(filePath, tiffExif)) {
        return false;
    }

    if (origMtime.isValid()) {
        QFile savedFile(filePath);
        if (savedFile.open(QIODevice::ReadWrite)) {
            savedFile.setFileTime(origMtime, QFileDevice::FileModificationTime);
            savedFile.close();
        }
    }
    return true;
}

QByteArray ExifParser::extractRawXmp(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return QByteArray();

    const QByteArray sig = file.read(12);
    if (sig.size() < 2) return QByteArray();
    const unsigned char *s = reinterpret_cast<const unsigned char*>(sig.constData());

    // WebP ("RIFF....WEBP"): seek through RIFF chunks for "XMP "
    if (sig.size() == 12 &&
        s[0] == 'R' && s[1] == 'I' && s[2] == 'F' && s[3] == 'F' &&
        s[8] == 'W' && s[9] == 'E' && s[10] == 'B' && s[11] == 'P') {
        const qint64 fileSize = file.size();
        qint64 pos = 12;
        while (pos + 8 <= fileSize) {
            if (!file.seek(pos)) break;
            const QByteArray hdr = file.read(8);
            if (hdr.size() != 8) break;
            const unsigned char *h = reinterpret_cast<const unsigned char*>(hdr.constData());
            const quint32 chunkLen = static_cast<quint32>(h[4]) |
                                     (static_cast<quint32>(h[5]) << 8) |
                                     (static_cast<quint32>(h[6]) << 16) |
                                     (static_cast<quint32>(h[7]) << 24);
            if (pos + 8 + static_cast<qint64>(chunkLen) > fileSize) break;
            if (qstrncmp(hdr.constData(), "XMP ", 4) == 0 && chunkLen >= 16 && chunkLen <= 2 * 1024 * 1024) {
                return file.read(static_cast<qint64>(chunkLen));
            }
            pos += 8 + static_cast<qint64>(chunkLen) + (chunkLen & 1u);
        }
        return QByteArray();
    }

    // JPEG: scan APP1 markers in header for "http://ns.adobe.com/xap/1.0/\0"
    if (s[0] == 0xFF && s[1] == 0xD8) {
        file.seek(0);
        const QByteArray data = file.read(262144);
        const int sz = data.size();
        const unsigned char *buf = reinterpret_cast<const unsigned char*>(data.constData());
        int offset = 2;
        while (offset + 4 <= sz) {
            if (buf[offset] != 0xFF) { offset++; continue; }
            const unsigned char marker = buf[offset + 1];
            if (marker == 0xDA || marker == 0xD9) break;
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) { offset += 2; continue; }
            const int markerLen = (static_cast<int>(buf[offset + 2]) << 8) | static_cast<int>(buf[offset + 3]);
            if (markerLen < 2 || offset + 2 + markerLen > sz) break;
            if (marker == 0xE1 && markerLen > 31 && offset + 33 <= sz &&
                qstrncmp(reinterpret_cast<const char*>(buf + offset + 4), "http://ns.adobe.com/xap/1.0/", 28) == 0 &&
                buf[offset + 32] == 0) {
                return data.mid(offset + 33, markerLen - 31);
            }
            offset += 2 + markerLen;
        }
    }
    return QByteArray();
}

bool ExifParser::removeXmpFromFile(const QString &filePath)
{
    if (filePath.isEmpty()) return false;
    QFile inFile(filePath);
    if (!inFile.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = inFile.readAll();
    inFile.close();

    const int sz = raw.size();
    if (sz < 16) return false;
    const unsigned char *buf = reinterpret_cast<const unsigned char*>(raw.constData());
    QByteArray updated;
    bool removed = false;

    if (buf[0] == 0xFF && buf[1] == 0xD8) {
        updated.reserve(sz);
        updated.append(raw.constData(), 2);
        int offset = 2;
        while (offset + 4 <= sz) {
            if (buf[offset] != 0xFF) break;
            const unsigned char marker = buf[offset + 1];
            if (marker == 0xDA || marker == 0xD9) break;
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) {
                updated.append(raw.constData() + offset, 2);
                offset += 2;
                continue;
            }
            const int markerLen = (static_cast<int>(buf[offset + 2]) << 8) | static_cast<int>(buf[offset + 3]);
            if (markerLen < 2 || offset + 2 + markerLen > sz) break;
            if (marker == 0xE1 && markerLen > 31 && offset + 33 <= sz &&
                qstrncmp(reinterpret_cast<const char*>(buf + offset + 4), "http://ns.adobe.com/xap/1.0/", 28) == 0 &&
                buf[offset + 32] == 0) {
                removed = true;
                offset += 2 + markerLen;
                continue;
            }
            updated.append(raw.constData() + offset, 2 + markerLen);
            offset += 2 + markerLen;
        }
        if (offset < sz) updated.append(raw.constData() + offset, sz - offset);
    } else if (sz >= 20 &&
               buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F' &&
               buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        auto readU32LE = [&](int off) -> quint32 {
            return static_cast<quint32>(buf[off]) | (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) | (static_cast<quint32>(buf[off + 3]) << 24);
        };
        updated.reserve(sz);
        updated.append(raw.constData(), 12);
        int chunkOffset = 12;
        while (chunkOffset + 8 <= sz) {
            const char *cc = reinterpret_cast<const char*>(buf + chunkOffset);
            const quint32 len = readU32LE(chunkOffset + 4);
            const qint64 padded = static_cast<qint64>(len) + (len & 1u);
            if (chunkOffset + 8 + static_cast<qint64>(len) > sz) return false;
            if (qstrncmp(cc, "XMP ", 4) == 0) {
                removed = true;
            } else {
                const int copyBytes = static_cast<int>(qMin<qint64>(8 + padded, sz - chunkOffset));
                const int pos = updated.size();
                updated.append(raw.constData() + chunkOffset, copyBytes);
                if (qstrncmp(cc, "VP8X", 4) == 0 && updated.size() > pos + 8) {
                    updated[pos + 8] = static_cast<char>(static_cast<unsigned char>(updated[pos + 8]) & ~0x04u);
                }
            }
            chunkOffset += 8 + static_cast<int>(padded);
        }
        const quint32 riffSize = static_cast<quint32>(updated.size() - 8);
        updated[4] = static_cast<char>(riffSize & 0xFFu);
        updated[5] = static_cast<char>((riffSize >> 8) & 0xFFu);
        updated[6] = static_cast<char>((riffSize >> 16) & 0xFFu);
        updated[7] = static_cast<char>((riffSize >> 24) & 0xFFu);
    } else {
        return false;
    }

    if (!removed) return true;
    QFile outFile(filePath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const qint64 written = outFile.write(updated);
    outFile.close();
    return written == updated.size();
}

static bool parseXmpGpsCoord(const QString &raw, double &outVal, QChar &outRef)
{
    const QString s = raw.trimmed();
    if (s.isEmpty()) return false;

    // XMP DMS format: "45,38.9716N" or "45,38,58.3N"
    const QChar last = s.back().toUpper();
    if (last == 'N' || last == 'S' || last == 'E' || last == 'W') {
        outRef = last;
        const QStringList parts = s.left(s.size() - 1).split(QLatin1Char(','), Qt::SkipEmptyParts);
        bool ok0 = false, ok1 = false, ok2 = true;
        if (parts.size() == 2) {
            const double deg = parts[0].toDouble(&ok0);
            const double min = parts[1].toDouble(&ok1);
            if (ok0 && ok1) {
                double v = std::abs(deg) + (min / 60.0);
                if (last == 'S' || last == 'W') v = -v;
                outVal = v;
                return true;
            }
        } else if (parts.size() == 3) {
            const double deg = parts[0].toDouble(&ok0);
            const double min = parts[1].toDouble(&ok1);
            const double sec = parts[2].toDouble(&ok2);
            if (ok0 && ok1 && ok2) {
                double v = std::abs(deg) + (min / 60.0) + (sec / 3600.0);
                if (last == 'S' || last == 'W') v = -v;
                outVal = v;
                return true;
            }
        }
        return false;
    }

    // Fallback plain decimal
    bool ok = false;
    const double v = s.toDouble(&ok);
    if (!ok) return false;
    outVal = v;
    return true;
}

void ExifParser::parseXmpPayload(const QByteArray &xmpXml, ExifData &exif)
{
    if (xmpXml.isEmpty()) return;

    QXmlStreamReader xml(xmpXml);
    QString currentSection;
    double xmpLat = 0.0, xmpLon = 0.0;
    QChar xmpLatRef = 'N', xmpLonRef = 'E';
    bool hasXmpLat = false, hasXmpLon = false;

    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QString local = xml.name().toString();

            // Check shorthand attributes on rdf:Description
            if (local == QLatin1String("Description")) {
                for (const auto &attr : xml.attributes()) {
                    const QString aName = attr.name().toString();
                    const QString aVal = attr.value().toString().trimmed();
                    if (aVal.isEmpty()) continue;
                    if (aName == QLatin1String("City") && exif.city.isEmpty()) exif.city = aVal;
                    else if (aName == QLatin1String("Country") && exif.country.isEmpty()) exif.country = aVal;
                    else if (aName == QLatin1String("Location") && exif.location.isEmpty()) exif.location = aVal;
                    else if (aName == QLatin1String("GPSLatitude")) hasXmpLat = parseXmpGpsCoord(aVal, xmpLat, xmpLatRef);
                    else if (aName == QLatin1String("GPSLongitude")) hasXmpLon = parseXmpGpsCoord(aVal, xmpLon, xmpLonRef);
                }
            } else if (local == QLatin1String("City")) {
                const QString v = xml.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                if (!v.isEmpty()) exif.city = v;
            } else if (local == QLatin1String("Country")) {
                const QString v = xml.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                if (!v.isEmpty()) exif.country = v;
            } else if (local == QLatin1String("Location")) {
                const QString v = xml.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                if (!v.isEmpty()) exif.location = v;
            } else if (local == QLatin1String("GPSLatitude")) {
                hasXmpLat = parseXmpGpsCoord(xml.readElementText().trimmed(), xmpLat, xmpLatRef);
            } else if (local == QLatin1String("GPSLongitude")) {
                hasXmpLon = parseXmpGpsCoord(xml.readElementText().trimmed(), xmpLon, xmpLonRef);
            } else if (local == QLatin1String("description") || local == QLatin1String("creator")) {
                currentSection = local;
            } else if (local == QLatin1String("li") && !currentSection.isEmpty()) {
                const QString v = xml.readElementText().trimmed();
                if (!v.isEmpty()) {
                    if (currentSection == QLatin1String("description")) exif.description = v;
                    else if (currentSection == QLatin1String("creator")) exif.author = v;
                }
            }
        } else if (token == QXmlStreamReader::EndElement) {
            const QString local = xml.name().toString();
            if (local == currentSection) {
                currentSection.clear();
            }
        }
    }

    if (!exif.gps.hasGps && hasXmpLat && hasXmpLon) {
        exif.gps.hasGps = true;
        exif.gps.latitude = xmpLat;
        exif.gps.longitude = xmpLon;
        exif.gps.latitudeRef = (xmpLat < 0.0) ? 'S' : 'N';
        exif.gps.longitudeRef = (xmpLon < 0.0) ? 'W' : 'E';
    }
    if (!exif.city.isEmpty() || !exif.country.isEmpty() || !exif.location.isEmpty() ||
        !exif.description.isEmpty() || !exif.author.isEmpty() || exif.gps.hasGps) {
        exif.hasExif = true;
    }
}

QByteArray ExifParser::buildMinimalExifWithGps(const QDateTime &dateTime, int orientation,
                                               bool hasGps, double latitude, double longitude)
{
    if (!hasGps) {
        return buildMinimalExif(dateTime, orientation);
    }
    if (!dateTime.isValid()) {
        return QByteArray();
    }

    const quint16 safeOrient = (orientation >= 1 && orientation <= 8) ? static_cast<quint16>(orientation) : 1;
    QByteArray dateStr = dateTime.toString(QStringLiteral("yyyy:MM:dd HH:mm:ss")).toLatin1();
    if (dateStr.size() != 19) {
        return QByteArray();
    }
    dateStr.append('\0');

    QByteArray out;
    out.reserve(256);

    auto appendU16LE = [&](quint16 v) {
        out.append(static_cast<char>(v & 0xFF));
        out.append(static_cast<char>((v >> 8) & 0xFF));
    };
    auto appendU32LE = [&](quint32 v) {
        out.append(static_cast<char>(v & 0xFF));
        out.append(static_cast<char>((v >> 8) & 0xFF));
        out.append(static_cast<char>((v >> 16) & 0xFF));
        out.append(static_cast<char>((v >> 24) & 0xFF));
    };
    auto appendDmsRationals = [&](double coord) {
        const double absC = std::abs(coord);
        const quint32 deg = static_cast<quint32>(absC);
        const double minFull = (absC - static_cast<double>(deg)) * 60.0;
        const quint32 min = static_cast<quint32>(minFull);
        const quint32 secMillis = static_cast<quint32>(std::round((minFull - static_cast<double>(min)) * 60.0 * 1000.0));
        appendU32LE(deg);       appendU32LE(1);
        appendU32LE(min);       appendU32LE(1);
        appendU32LE(secMillis); appendU32LE(1000);
    };

    // Layout (offsets relative to byte 0):
    //   0..7     : TIFF header ("II", 42, ifd0Offset = 8)
    //   8..61    : IFD0 (4 entries: Orientation, DateTime, ExifOffset, GPSInfo + nextIfd=0) -> 54 bytes
    //   62..81   : IFD0 DateTime string (20 bytes)
    //   82..111  : Exif SubIFD (2 entries: DateTimeOriginal, DateTimeDigitized + nextIfd=0) -> 30 bytes
    //   112..131 : DateTimeOriginal string (20 bytes)
    //   132..151 : DateTimeDigitized string (20 bytes)
    //   152..205 : GPS SubIFD (4 entries: LatRef, Lat, LonRef, Lon + nextIfd=0) -> 54 bytes
    //   206..229 : GPSLatitude 3 RATIONALs (24 bytes)
    //   230..253 : GPSLongitude 3 RATIONALs (24 bytes)

    out.append('I');
    out.append('I');
    appendU16LE(42);
    appendU32LE(8);

    // IFD0 (4 entries in ascending tag order)
    appendU16LE(4);
    // 0x0112 Orientation
    appendU16LE(0x0112); appendU16LE(3); appendU32LE(1); appendU16LE(safeOrient); appendU16LE(0);
    // 0x0132 DateTime
    appendU16LE(0x0132); appendU16LE(2); appendU32LE(20); appendU32LE(62);
    // 0x8769 Exif SubIFD
    appendU16LE(0x8769); appendU16LE(4); appendU32LE(1); appendU32LE(82);
    // 0x8825 GPS SubIFD
    appendU16LE(0x8825); appendU16LE(4); appendU32LE(1); appendU32LE(152);
    appendU32LE(0);

    // DateTime string at 62
    out.append(dateStr);

    // Exif SubIFD at 82
    appendU16LE(2);
    appendU16LE(0x9003); appendU16LE(2); appendU32LE(20); appendU32LE(112);
    appendU16LE(0x9004); appendU16LE(2); appendU32LE(20); appendU32LE(132);
    appendU32LE(0);

    // DateTimeOriginal (112) & DateTimeDigitized (132)
    out.append(dateStr);
    out.append(dateStr);

    // GPS SubIFD at 152 (4 entries in ascending tag order)
    appendU16LE(4);
    const char latRef = (latitude < 0.0) ? 'S' : 'N';
    const char lonRef = (longitude < 0.0) ? 'W' : 'E';
    // 0x0001 GPSLatitudeRef (ASCII, count 2, inline)
    appendU16LE(0x0001); appendU16LE(2); appendU32LE(2);
    out.append(latRef); out.append('\0'); out.append('\0'); out.append('\0');
    // 0x0002 GPSLatitude (RATIONAL, count 3, offset 206)
    appendU16LE(0x0002); appendU16LE(5); appendU32LE(3); appendU32LE(206);
    // 0x0003 GPSLongitudeRef (ASCII, count 2, inline)
    appendU16LE(0x0003); appendU16LE(2); appendU32LE(2);
    out.append(lonRef); out.append('\0'); out.append('\0'); out.append('\0');
    // 0x0004 GPSLongitude (RATIONAL, count 3, offset 230)
    appendU16LE(0x0004); appendU16LE(5); appendU32LE(3); appendU32LE(230);
    appendU32LE(0);

    // GPS RATIONAL arrays at 206 and 230
    appendDmsRationals(latitude);
    appendDmsRationals(longitude);

    return out;
}

static bool patchDateTimeInTiff(QByteArray &tiffExifData, const QDateTime &dateTime)
{
    if (!dateTime.isValid() || !hasValidTiffHeader(tiffExifData)) return false;
    QByteArray dateStr = dateTime.toString(QStringLiteral("yyyy:MM:dd HH:mm:ss")).toLatin1();
    if (dateStr.size() != 19) return false;
    dateStr.append('\0');

    const int sz = tiffExifData.size();
    unsigned char *buf = reinterpret_cast<unsigned char*>(tiffExifData.data());
    const bool littleEndian = (buf[0] == 'I' && buf[1] == 'I');

    auto readU16 = [&](int off) -> quint16 {
        if (off < 0 || off + 2 > sz) return 0;
        return littleEndian
            ? static_cast<quint16>(buf[off] | (buf[off + 1] << 8))
            : static_cast<quint16>((buf[off] << 8) | buf[off + 1]);
    };
    auto readU32 = [&](int off) -> quint32 {
        if (off < 0 || off + 4 > sz) return 0;
        if (littleEndian) {
            return static_cast<quint32>(buf[off]) |
                   (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) |
                   (static_cast<quint32>(buf[off + 3]) << 24);
        }
        return (static_cast<quint32>(buf[off]) << 24) |
               (static_cast<quint32>(buf[off + 1]) << 16) |
               (static_cast<quint32>(buf[off + 2]) << 8) |
               static_cast<quint32>(buf[off + 3]);
    };

    const quint32 ifd0Offset = readU32(4);
    if (ifd0Offset == 0 || ifd0Offset + 2 > static_cast<quint32>(sz)) return false;

    quint32 exifSubOffset = 0;
    bool patchedAny = false;

    auto patchIfd = [&](int dirStart, bool isExifSub) {
        if (dirStart < 0 || dirStart + 2 > sz) return;
        const quint16 num = readU16(dirStart);
        int ep = dirStart + 2;
        for (int i = 0; i < num && ep + 12 <= sz; ++i, ep += 12) {
            const quint16 tag = readU16(ep);
            const quint16 type = readU16(ep + 2);
            const quint32 count = readU32(ep + 4);
            if (!isExifSub && tag == 0x8769) {
                exifSubOffset = readU32(ep + 8);
            } else if (type == 2 && count >= 20 &&
                       ((!isExifSub && tag == 0x0132) ||
                        (isExifSub && (tag == 0x9003 || tag == 0x9004)))) {
                const quint32 off = readU32(ep + 8);
                if (off + 20 <= static_cast<quint32>(sz)) {
                    memcpy(buf + off, dateStr.constData(), 20);
                    patchedAny = true;
                }
            }
        }
    };

    patchIfd(static_cast<int>(ifd0Offset), false);
    if (exifSubOffset > 0 && exifSubOffset + 2 <= static_cast<quint32>(sz)) {
        patchIfd(static_cast<int>(exifSubOffset), true);
    }
    return patchedAny;
}

static QByteArray buildXmpPacketXml(const PhotoMetadataUpdate &meta)
{
    QByteArray xmlBytes;
    QXmlStreamWriter w(&xmlBytes);
    w.setAutoFormatting(false);

    xmlBytes.append("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>");
    w.writeStartElement(QStringLiteral("x:xmpmeta"));
    w.writeAttribute(QStringLiteral("xmlns:x"), QStringLiteral("adobe:ns:meta/"));
    w.writeStartElement(QStringLiteral("rdf:RDF"));
    w.writeAttribute(QStringLiteral("xmlns:rdf"), QStringLiteral("http://www.w3.org/1999/02/22-rdf-syntax-ns#"));

    w.writeStartElement(QStringLiteral("rdf:Description"));
    w.writeAttribute(QStringLiteral("rdf:about"), QString());
    w.writeAttribute(QStringLiteral("xmlns:photoshop"), QStringLiteral("http://ns.adobe.com/photoshop/1.0/"));
    w.writeAttribute(QStringLiteral("xmlns:Iptc4xmpCore"), QStringLiteral("http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/"));
    w.writeAttribute(QStringLiteral("xmlns:dc"), QStringLiteral("http://purl.org/dc/elements/1.1/"));
    w.writeAttribute(QStringLiteral("xmlns:exif"), QStringLiteral("http://ns.adobe.com/exif/1.0/"));

    if (!meta.city.trimmed().isEmpty()) {
        w.writeTextElement(QStringLiteral("photoshop:City"), meta.city.trimmed());
    }
    if (!meta.country.trimmed().isEmpty()) {
        w.writeTextElement(QStringLiteral("photoshop:Country"), meta.country.trimmed());
    }
    if (!meta.location.trimmed().isEmpty()) {
        w.writeTextElement(QStringLiteral("Iptc4xmpCore:Location"), meta.location.trimmed());
    }
    if (!meta.description.trimmed().isEmpty()) {
        w.writeStartElement(QStringLiteral("dc:description"));
        w.writeStartElement(QStringLiteral("rdf:Alt"));
        w.writeStartElement(QStringLiteral("rdf:li"));
        w.writeAttribute(QStringLiteral("xml:lang"), QStringLiteral("x-default"));
        w.writeCharacters(meta.description.trimmed());
        w.writeEndElement();
        w.writeEndElement();
        w.writeEndElement();
    }
    if (!meta.author.trimmed().isEmpty()) {
        w.writeStartElement(QStringLiteral("dc:creator"));
        w.writeStartElement(QStringLiteral("rdf:Seq"));
        w.writeTextElement(QStringLiteral("rdf:li"), meta.author.trimmed());
        w.writeEndElement();
        w.writeEndElement();
    }
    if (meta.hasGps) {
        auto toXmpDms = [](double coord, QChar posRef, QChar negRef) -> QString {
            const QChar ref = (coord < 0.0) ? negRef : posRef;
            const double absC = std::abs(coord);
            const int deg = static_cast<int>(absC);
            const double min = (absC - deg) * 60.0;
            return QStringLiteral("%1,%2%3").arg(deg).arg(min, 0, 'f', 6).arg(ref);
        };
        w.writeTextElement(QStringLiteral("exif:GPSLatitude"), toXmpDms(meta.latitude, 'N', 'S'));
        w.writeTextElement(QStringLiteral("exif:GPSLongitude"), toXmpDms(meta.longitude, 'E', 'W'));
    }

    w.writeEndElement(); // rdf:Description
    w.writeEndElement(); // rdf:RDF
    w.writeEndElement(); // x:xmpmeta
    xmlBytes.append("<?xpacket end=\"w\"?>");
    return xmlBytes;
}

bool ExifParser::injectXmpToFile(const QString &filePath, const QByteArray &xmpXml)
{
    if (filePath.isEmpty() || xmpXml.isEmpty()) return false;

    QFile inFile(filePath);
    if (!inFile.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = inFile.readAll();
    inFile.close();

    const int sz = raw.size();
    if (sz < 16) return false;
    const unsigned char *buf = reinterpret_cast<const unsigned char*>(raw.constData());
    QByteArray updated;

    // 1. JPEG APP1 XMP ("http://ns.adobe.com/xap/1.0/\0")
    if (buf[0] == 0xFF && buf[1] == 0xD8) {
        static const char kXmpHeader[] = "http://ns.adobe.com/xap/1.0/";
        constexpr int kXmpHeaderLen = 29; // includes trailing NUL
        if (xmpXml.size() + kXmpHeaderLen + 2 > 65535) return false;

        const int segLen = 2 + kXmpHeaderLen + xmpXml.size();
        QByteArray app1Xmp;
        app1Xmp.reserve(2 + segLen);
        app1Xmp.append(static_cast<char>(0xFF));
        app1Xmp.append(static_cast<char>(0xE1));
        app1Xmp.append(static_cast<char>((segLen >> 8) & 0xFF));
        app1Xmp.append(static_cast<char>(segLen & 0xFF));
        app1Xmp.append(kXmpHeader, kXmpHeaderLen);
        app1Xmp.append(xmpXml);

        updated.reserve(sz + app1Xmp.size());
        updated.append(raw.constData(), 2); // SOI

        int offset = 2;
        bool inserted = false;
        while (offset + 4 <= sz) {
            if (buf[offset] != 0xFF) break;
            const unsigned char marker = buf[offset + 1];
            if (marker == 0xDA || marker == 0xD9) break;
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) {
                updated.append(raw.constData() + offset, 2);
                offset += 2;
                continue;
            }
            const int markerLen = (static_cast<int>(buf[offset + 2]) << 8) | static_cast<int>(buf[offset + 3]);
            if (markerLen < 2 || offset + 2 + markerLen > sz) break;

            // Replace any existing XMP APP1 segment
            if (marker == 0xE1 && markerLen > 31 &&
                qstrncmp(reinterpret_cast<const char*>(buf + offset + 4), kXmpHeader, 28) == 0 &&
                buf[offset + 32] == 0) {
                if (!inserted) {
                    updated.append(app1Xmp);
                    inserted = true;
                }
                offset += 2 + markerLen;
                continue;
            }

            // Keep APP0 (JFIF) and APP1 (Exif) before XMP
            updated.append(raw.constData() + offset, 2 + markerLen);
            offset += 2 + markerLen;
        }
        if (!inserted) {
            updated.append(app1Xmp);
        }
        if (offset < sz) {
            updated.append(raw.constData() + offset, sz - offset);
        }
    }
    // 2. WebP "XMP " chunk (sets VP8X flag bit 2 = 0x04)
    else if (sz >= 20 &&
             buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F' &&
             buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        auto readU32LE = [&](int off) -> quint32 {
            return static_cast<quint32>(buf[off]) |
                   (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) |
                   (static_cast<quint32>(buf[off + 3]) << 24);
        };
        auto appendU32LE = [](QByteArray &dst, quint32 v) {
            dst.append(static_cast<char>(v & 0xFF));
            dst.append(static_cast<char>((v >> 8) & 0xFF));
            dst.append(static_cast<char>((v >> 16) & 0xFF));
            dst.append(static_cast<char>((v >> 24) & 0xFF));
        };

        QByteArray xmpChunk;
        xmpChunk.reserve(8 + xmpXml.size() + 1);
        xmpChunk.append("XMP ", 4);
        appendU32LE(xmpChunk, static_cast<quint32>(xmpXml.size()));
        xmpChunk.append(xmpXml);
        if (xmpXml.size() & 1) xmpChunk.append('\0');

        const char *firstCC = reinterpret_cast<const char*>(buf + 12);
        const quint32 firstLen = readU32LE(16);
        if (12 + 8 + static_cast<qint64>(firstLen) > sz) return false;

        updated.reserve(sz + 32 + xmpChunk.size());
        updated.append("RIFF", 4);
        appendU32LE(updated, 0);
        updated.append("WEBP", 4);

        if (qstrncmp(firstCC, "VP8X", 4) == 0) {
            int chunkOffset = 12;
            while (chunkOffset + 8 <= sz) {
                const char *cc = reinterpret_cast<const char*>(buf + chunkOffset);
                const quint32 len = readU32LE(chunkOffset + 4);
                const qint64 padded = static_cast<qint64>(len) + (len & 1u);
                if (chunkOffset + 8 + static_cast<qint64>(len) > sz) return false;
                if (qstrncmp(cc, "XMP ", 4) != 0) {
                    const int copyBytes = static_cast<int>(qMin<qint64>(8 + padded, sz - chunkOffset));
                    const int pos = updated.size();
                    updated.append(raw.constData() + chunkOffset, copyBytes);
                    if (len & 1u && (chunkOffset + 8 + static_cast<qint64>(len) == sz)) updated.append('\0');
                    if (qstrncmp(cc, "VP8X", 4) == 0 && updated.size() > pos + 8) {
                        updated[pos + 8] = static_cast<char>(static_cast<unsigned char>(updated[pos + 8]) | 0x04u);
                    }
                }
                chunkOffset += 8 + static_cast<int>(padded);
            }
            updated.append(xmpChunk);
        } else if (qstrncmp(firstCC, "VP8 ", 4) == 0 || qstrncmp(firstCC, "VP8L", 4) == 0) {
            const unsigned char *p = buf + 20;
            quint32 wMinus1 = 0, hMinus1 = 0;
            bool hasAlpha = false;
            if (qstrncmp(firstCC, "VP8L", 4) == 0) {
                if (firstLen < 5 || p[0] != 0x2F) return false;
                const quint32 bits = static_cast<quint32>(p[1]) | (static_cast<quint32>(p[2]) << 8) |
                                     (static_cast<quint32>(p[3]) << 16) | (static_cast<quint32>(p[4]) << 24);
                wMinus1 = bits & 0x3FFFu;
                hMinus1 = (bits >> 14) & 0x3FFFu;
                hasAlpha = ((bits >> 28) & 0x01u) != 0;
            } else {
                if (firstLen < 10 || (p[0] & 0x01u) != 0 || p[3] != 0x9D || p[4] != 0x01 || p[5] != 0x2A) return false;
                const quint32 w = (static_cast<quint32>(p[6]) | (static_cast<quint32>(p[7]) << 8)) & 0x3FFFu;
                const quint32 h = (static_cast<quint32>(p[8]) | (static_cast<quint32>(p[9]) << 8)) & 0x3FFFu;
                if (w == 0 || h == 0) return false;
                wMinus1 = w - 1;
                hMinus1 = h - 1;
            }
            updated.append("VP8X", 4);
            appendU32LE(updated, 10);
            updated.append(static_cast<char>(0x04u | (hasAlpha ? 0x10u : 0x00u)));
            updated.append('\0'); updated.append('\0'); updated.append('\0');
            updated.append(static_cast<char>(wMinus1 & 0xFFu));
            updated.append(static_cast<char>((wMinus1 >> 8) & 0xFFu));
            updated.append(static_cast<char>((wMinus1 >> 16) & 0xFFu));
            updated.append(static_cast<char>(hMinus1 & 0xFFu));
            updated.append(static_cast<char>((hMinus1 >> 8) & 0xFFu));
            updated.append(static_cast<char>((hMinus1 >> 16) & 0xFFu));
            updated.append(raw.constData() + 12, static_cast<int>(8 + firstLen));
            if (firstLen & 1u) updated.append('\0');
            updated.append(xmpChunk);
        } else {
            return false;
        }

        const quint32 riffSize = static_cast<quint32>(updated.size() - 8);
        updated[4] = static_cast<char>(riffSize & 0xFFu);
        updated[5] = static_cast<char>((riffSize >> 8) & 0xFFu);
        updated[6] = static_cast<char>((riffSize >> 16) & 0xFFu);
        updated[7] = static_cast<char>((riffSize >> 24) & 0xFFu);
    } else {
        return false;
    }

    QFile outFile(filePath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const qint64 written = outFile.write(updated);
    outFile.close();
    return written == updated.size();
}

static bool patchGpsInTiff(QByteArray &tiffExifData, double latitude, double longitude)
{
    if (!hasValidTiffHeader(tiffExifData)) return false;

    const int sz = tiffExifData.size();
    unsigned char *buf = reinterpret_cast<unsigned char*>(tiffExifData.data());
    const bool littleEndian = (buf[0] == 'I' && buf[1] == 'I');

    auto readU16 = [&](int off) -> quint16 {
        if (off < 0 || off + 2 > sz) return 0;
        return littleEndian
            ? static_cast<quint16>(buf[off] | (buf[off + 1] << 8))
            : static_cast<quint16>((buf[off] << 8) | buf[off + 1]);
    };
    auto readU32 = [&](int off) -> quint32 {
        if (off < 0 || off + 4 > sz) return 0;
        if (littleEndian) {
            return static_cast<quint32>(buf[off]) |
                   (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) |
                   (static_cast<quint32>(buf[off + 3]) << 24);
        }
        return (static_cast<quint32>(buf[off]) << 24) |
               (static_cast<quint32>(buf[off + 1]) << 16) |
               (static_cast<quint32>(buf[off + 2]) << 8) |
               static_cast<quint32>(buf[off + 3]);
    };
    auto writeU32 = [&](int off, quint32 v) {
        if (off < 0 || off + 4 > sz) return;
        if (littleEndian) {
            buf[off]     = static_cast<unsigned char>(v & 0xFF);
            buf[off + 1] = static_cast<unsigned char>((v >> 8) & 0xFF);
            buf[off + 2] = static_cast<unsigned char>((v >> 16) & 0xFF);
            buf[off + 3] = static_cast<unsigned char>((v >> 24) & 0xFF);
        } else {
            buf[off]     = static_cast<unsigned char>((v >> 24) & 0xFF);
            buf[off + 1] = static_cast<unsigned char>((v >> 16) & 0xFF);
            buf[off + 2] = static_cast<unsigned char>((v >> 8) & 0xFF);
            buf[off + 3] = static_cast<unsigned char>(v & 0xFF);
        }
    };
    auto writeDmsRationals = [&](int off, double coord) {
        if (off < 0 || off + 24 > sz) return;
        const double absC = std::abs(coord);
        const quint32 deg = static_cast<quint32>(absC);
        const double minFull = (absC - static_cast<double>(deg)) * 60.0;
        const quint32 min = static_cast<quint32>(minFull);
        const quint32 secMillis = static_cast<quint32>(std::round((minFull - static_cast<double>(min)) * 60.0 * 1000.0));
        writeU32(off,      deg);       writeU32(off + 4,  1);
        writeU32(off + 8,  min);       writeU32(off + 12, 1);
        writeU32(off + 16, secMillis); writeU32(off + 20, 1000);
    };

    const quint32 ifd0Offset = readU32(4);
    if (ifd0Offset == 0 || ifd0Offset + 2 > static_cast<quint32>(sz)) return false;

    quint32 gpsIfdOffset = 0;
    const quint16 ifd0Count = readU16(static_cast<int>(ifd0Offset));
    int ep = static_cast<int>(ifd0Offset) + 2;
    for (int i = 0; i < ifd0Count && ep + 12 <= sz; ++i, ep += 12) {
        if (readU16(ep) == 0x8825) {
            gpsIfdOffset = readU32(ep + 8);
            break;
        }
    }
    if (gpsIfdOffset == 0 || gpsIfdOffset + 2 > static_cast<quint32>(sz)) return false;

    const quint16 gpsCount = readU16(static_cast<int>(gpsIfdOffset));
    int gp = static_cast<int>(gpsIfdOffset) + 2;
    bool patchedLat = false, patchedLon = false;
    for (int i = 0; i < gpsCount && gp + 12 <= sz; ++i, gp += 12) {
        const quint16 tag = readU16(gp);
        const quint16 type = readU16(gp + 2);
        const quint32 count = readU32(gp + 4);
        if (tag == 0x0001 && type == 2 && count >= 1 && count <= 4) {
            buf[gp + 8] = static_cast<unsigned char>((latitude < 0.0) ? 'S' : 'N');
            buf[gp + 9] = 0;
        } else if (tag == 0x0002 && type == 5 && count >= 3) {
            const quint32 off = readU32(gp + 8);
            if (off + 24 <= static_cast<quint32>(sz)) {
                writeDmsRationals(static_cast<int>(off), latitude);
                patchedLat = true;
            }
        } else if (tag == 0x0003 && type == 2 && count >= 1 && count <= 4) {
            buf[gp + 8] = static_cast<unsigned char>((longitude < 0.0) ? 'W' : 'E');
            buf[gp + 9] = 0;
        } else if (tag == 0x0004 && type == 5 && count >= 3) {
            const quint32 off = readU32(gp + 8);
            if (off + 24 <= static_cast<quint32>(sz)) {
                writeDmsRationals(static_cast<int>(off), longitude);
                patchedLon = true;
            }
        }
    }
    return patchedLat && patchedLon;
}

bool ExifParser::writeMetadataLossless(const QString &filePath, const PhotoMetadataUpdate &meta)
{
    if (!isPhotoExifFormat(filePath) || !QFileInfo::exists(filePath)) {
        return false;
    }

    const QDateTime origMtime = QFileInfo(filePath).lastModified();
    const QDateTime oldestDate = oldestFileTimestamp(filePath);
    const QDateTime effectiveDate = meta.dateTimeOriginal.isValid()
        ? meta.dateTimeOriginal
        : (oldestDate.isValid() ? oldestDate : QDateTime::currentDateTime());

    // 1. Update or synthesize EXIF block (DateTimeOriginal + GPS SubIFD when safe)
    QByteArray tiffExif = extractRawTiffExif(filePath);
    bool needInjectExif = false;

    if (!tiffExif.isEmpty()) {
        const ExifData existing = parseData(tiffExif);
        // Minimal stub = no real camera tags (independent of existing GPS so GPS can always be updated or cleared)
        const bool isMinimalStub = existing.make.isEmpty() && existing.model.isEmpty() &&
                                   existing.exposureTime.isEmpty() && existing.fNumber.isEmpty() &&
                                   existing.isoSpeed == 0 && existing.lensModel.isEmpty();
        if (isMinimalStub) {
            tiffExif = buildMinimalExifWithGps(effectiveDate, existing.orientation,
                                               meta.hasGps, meta.latitude, meta.longitude);
            needInjectExif = !tiffExif.isEmpty();
        } else {
            if (meta.dateTimeOriginal.isValid() && patchDateTimeInTiff(tiffExif, meta.dateTimeOriginal)) {
                needInjectExif = true;
            }
            if (meta.hasGps && patchGpsInTiff(tiffExif, meta.latitude, meta.longitude)) {
                needInjectExif = true;
            }
        }
    } else if (meta.dateTimeOriginal.isValid() || meta.hasGps) {
        tiffExif = buildMinimalExifWithGps(effectiveDate, 1, meta.hasGps, meta.latitude, meta.longitude);
        needInjectExif = !tiffExif.isEmpty();
    }

    if (needInjectExif) {
        if (!injectExifToFile(filePath, tiffExif)) {
            return false;
        }
    }

    // 2. Write XMP packet whenever any XMP field or GPS is supplied
    const bool hasXmpContent = !meta.city.trimmed().isEmpty() ||
                               !meta.country.trimmed().isEmpty() ||
                               !meta.location.trimmed().isEmpty() ||
                               !meta.description.trimmed().isEmpty() ||
                               !meta.author.trimmed().isEmpty() ||
                               meta.hasGps;
    if (hasXmpContent) {
        const QByteArray xmpXml = buildXmpPacketXml(meta);
        if (!injectXmpToFile(filePath, xmpXml)) {
            return false;
        }
    } else if (!extractRawXmp(filePath).isEmpty()) {
        // User cleared all XMP/GPS fields: remove stale XMP packet so old values do not linger
        removeXmpFromFile(filePath);
    }

    // 3. Restore original filesystem modification timestamp
    if (origMtime.isValid()) {
        QFile savedFile(filePath);
        if (savedFile.open(QIODevice::ReadWrite)) {
            savedFile.setFileTime(origMtime, QFileDevice::FileModificationTime);
            savedFile.close();
        }
    }
    return true;
}

bool ExifParser::stripMetadataLossless(const QString &filePath)
{
    if (!isPhotoExifFormat(filePath) || !QFileInfo::exists(filePath)) {
        return false;
    }

    const QDateTime origMtime = QFileInfo(filePath).lastModified();

    QFile inFile(filePath);
    if (!inFile.open(QIODevice::ReadOnly)) return false;
    const QByteArray raw = inFile.readAll();
    inFile.close();

    const int sz = raw.size();
    if (sz < 16) return false;
    const unsigned char *buf = reinterpret_cast<const unsigned char*>(raw.constData());
    QByteArray updated;

    // 1. JPEG: strip APP1 (EXIF/XMP), APP13 (IPTC/Photoshop), and COM (0xFE); keep APP0 (JFIF) & APP2 (ICC)
    if (buf[0] == 0xFF && buf[1] == 0xD8) {
        updated.reserve(sz);
        updated.append(raw.constData(), 2); // SOI
        int offset = 2;
        while (offset + 4 <= sz) {
            if (buf[offset] != 0xFF) break;
            const unsigned char marker = buf[offset + 1];
            if (marker == 0xDA || marker == 0xD9) break;
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) {
                updated.append(raw.constData() + offset, 2);
                offset += 2;
                continue;
            }
            const int markerLen = (static_cast<int>(buf[offset + 2]) << 8) | static_cast<int>(buf[offset + 3]);
            if (markerLen < 2 || offset + 2 + markerLen > sz) break;

            if (marker == 0xE1 || marker == 0xED || marker == 0xFE) {
                offset += 2 + markerLen;
                continue;
            }
            updated.append(raw.constData() + offset, 2 + markerLen);
            offset += 2 + markerLen;
        }
        if (offset < sz) {
            updated.append(raw.constData() + offset, sz - offset);
        }
    }
    // 2. WebP: strip EXIF and XMP chunks and clear their VP8X flags (0x08 | 0x04)
    else if (sz >= 20 &&
             buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F' &&
             buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        auto readU32LE = [&](int off) -> quint32 {
            return static_cast<quint32>(buf[off]) |
                   (static_cast<quint32>(buf[off + 1]) << 8) |
                   (static_cast<quint32>(buf[off + 2]) << 16) |
                   (static_cast<quint32>(buf[off + 3]) << 24);
        };
        updated.reserve(sz);
        updated.append(raw.constData(), 12); // RIFF....WEBP
        int chunkOffset = 12;
        while (chunkOffset + 8 <= sz) {
            const char *cc = reinterpret_cast<const char*>(buf + chunkOffset);
            const quint32 len = readU32LE(chunkOffset + 4);
            const qint64 padded = static_cast<qint64>(len) + (len & 1u);
            if (chunkOffset + 8 + static_cast<qint64>(len) > sz) return false;
            if (qstrncmp(cc, "EXIF", 4) != 0 && qstrncmp(cc, "XMP ", 4) != 0) {
                const int copyBytes = static_cast<int>(qMin<qint64>(8 + padded, sz - chunkOffset));
                const int pos = updated.size();
                updated.append(raw.constData() + chunkOffset, copyBytes);
                if (qstrncmp(cc, "VP8X", 4) == 0 && updated.size() > pos + 8) {
                    updated[pos + 8] = static_cast<char>(static_cast<unsigned char>(updated[pos + 8]) & ~0x0Cu);
                }
            }
            chunkOffset += 8 + static_cast<int>(padded);
        }
        const quint32 riffSize = static_cast<quint32>(updated.size() - 8);
        updated[4] = static_cast<char>(riffSize & 0xFFu);
        updated[5] = static_cast<char>((riffSize >> 8) & 0xFFu);
        updated[6] = static_cast<char>((riffSize >> 16) & 0xFFu);
        updated[7] = static_cast<char>((riffSize >> 24) & 0xFFu);
    } else {
        return false;
    }

    QFile outFile(filePath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const qint64 written = outFile.write(updated);
    outFile.close();
    if (written != updated.size()) return false;

    if (origMtime.isValid()) {
        QFile savedFile(filePath);
        if (savedFile.open(QIODevice::ReadWrite)) {
            savedFile.setFileTime(origMtime, QFileDevice::FileModificationTime);
            savedFile.close();
        }
    }
    return true;
}
