/**
 * @file folder_studio_engine.cpp
 * @brief Implementation of FolderStudioEngine multi-format algorithms.
 */

#include "folder_studio_engine.h"
#include "core/audio/audio_album_auditor.h"
#include "core/audio/audio_processor.h"
#include "core/services/exif_parser.h"
#include "core/services/geo_locator.h"
#include "core/services/plugin_manager.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QMimeType>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>
#include <QMutex>
#include <QMutexLocker>

#ifdef HAVE_POPPLER_QT6
#include <poppler/qt6/poppler-qt6.h>
#endif

#ifdef HAVE_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

namespace {

// Serializes Poppler::Document::load/page calls across worker threads to avoid
// rare Fontconfig/Poppler internal races while keeping all hashing, image decoding,
// archive inspection, and text processing 100% lock-free across worker threads.
QMutex g_popplerMutex;
QMutex g_undoManifestMutex;

// Dynamic work-stealing parallel-for leaving CPU headroom for the GUI and compositor.
template <typename Fn>
void parallelForIndices(int count, const std::atomic<bool> &cancelFlag, Fn &&fn)
{
    if (count <= 0) return;
    const unsigned int hw = std::thread::hardware_concurrency();
    // Reserve up to 2 logical cores for the GUI/compositor and cap at 8 to avoid disk I/O thrashing
    const int maxWorkers = (hw > 2) ? static_cast<int>(hw - 2) : 1;
    const int numWorkers = qBound(1, qMin(maxWorkers, 8), count);
    if (numWorkers <= 1) {
        for (int i = 0; i < count; ++i) {
            if (cancelFlag.load(std::memory_order_relaxed)) break;
            fn(i);
        }
        return;
    }

    std::atomic<int> nextIdx{0};
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(numWorkers));
    for (int t = 0; t < numWorkers; ++t) {
        pool.emplace_back([&nextIdx, count, &cancelFlag, &fn]() {
            while (!cancelFlag.load(std::memory_order_relaxed)) {
                const int idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
                if (idx >= count) break;
                fn(idx);
            }
        });
    }
    for (std::thread &th : pool) {
        if (th.joinable()) th.join();
    }
}

// Time-throttled progress emitter so fast SSD scans never flood the GUI event loop.
class ThrottledProgress {
public:
    explicit ThrottledProgress(const FolderStudioEngine::ProgressCallback &cb, int intervalMs = 80)
        : m_cb(cb), m_intervalMs(intervalMs) {}

    void report(int current, int total, const QString &text, bool force = false)
    {
        if (!m_cb) return;
        QMutexLocker lock(&m_mutex);
        const auto now = std::chrono::steady_clock::now();
        if (!force && m_hasLast) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_last).count();
            if (elapsed < m_intervalMs && current < total) {
                return;
            }
        }
        m_last = now;
        m_hasLast = true;
        m_cb(current, total, text);
    }

private:
    FolderStudioEngine::ProgressCallback m_cb;
    int m_intervalMs = 80;
    QMutex m_mutex;
    std::chrono::steady_clock::time_point m_last;
    bool m_hasLast = false;
};

// Returns true for build/VCS/dependency directories that Folder Studio should never scan or modify.
bool isIgnoredDirectorySegment(const QString &seg)
{
    const QString lower = seg.toLower();
    return lower == QLatin1String("_cue_backup") ||
           lower == QLatin1String("cmakefiles") ||
           lower == QLatin1String("node_modules") ||
           lower == QLatin1String("__pycache__") ||
           lower == QLatin1String("venv") ||
           lower.startsWith(QLatin1String("build_")) ||
           lower.startsWith(QLatin1String("build-"));
}

// Strict user-file extension sets (excludes icons .svg/.ico/.icns, source code, binaries, and system DBs).
const QSet<QString> &studioRasterImageExts()
{
    static const QSet<QString> s = {
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"), QStringLiteral("webp"),
        QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("tif"), QStringLiteral("tiff"),
        QStringLiteral("avif"), QStringLiteral("heic"), QStringLiteral("heif"), QStringLiteral("jxl"),
        QStringLiteral("dng"), QStringLiteral("raw"), QStringLiteral("cr2"), QStringLiteral("nef"),
        QStringLiteral("arw"), QStringLiteral("orf"), QStringLiteral("rw2"), QStringLiteral("psd"),
        QStringLiteral("tga")
    };
    return s;
}

const QSet<QString> &studioDocumentExts()
{
    static const QSet<QString> s = {
        QStringLiteral("pdf"),
        QStringLiteral("docx"), QStringLiteral("doc"), QStringLiteral("docm"),
        QStringLiteral("dotx"), QStringLiteral("dotm"), QStringLiteral("dot"),
        QStringLiteral("xlsx"), QStringLiteral("xls"), QStringLiteral("xlsm"), QStringLiteral("xlsb"),
        QStringLiteral("xltx"), QStringLiteral("xltm"), QStringLiteral("xlt"),
        QStringLiteral("pptx"), QStringLiteral("ppt"), QStringLiteral("pptm"),
        QStringLiteral("potx"), QStringLiteral("potm"), QStringLiteral("pot"),
        QStringLiteral("ppsx"), QStringLiteral("ppsm"), QStringLiteral("pps"),
        QStringLiteral("odt"), QStringLiteral("ott"), QStringLiteral("ods"), QStringLiteral("ots"),
        QStringLiteral("odp"), QStringLiteral("otp"), QStringLiteral("odg"),
        QStringLiteral("rtf"), QStringLiteral("epub"), QStringLiteral("pub"), QStringLiteral("vsdx"),
        QStringLiteral("txt"), QStringLiteral("md"), QStringLiteral("csv"), QStringLiteral("tsv")
    };
    return s;
}

const QSet<QString> &studioAudioExts()
{
    static const QSet<QString> s = {
        QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("wav"),
        QStringLiteral("ogg"), QStringLiteral("oga"), QStringLiteral("opus"),
        QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("wma"),
        QStringLiteral("alac"), QStringLiteral("aiff"), QStringLiteral("aif"),
        QStringLiteral("wv"), QStringLiteral("ape"), QStringLiteral("mka"),
        QStringLiteral("mpc"), QStringLiteral("amr"), QStringLiteral("caf"),
        QStringLiteral("dsf"), QStringLiteral("dff")
    };
    return s;
}

const QSet<QString> &studioVideoExts()
{
    static const QSet<QString> s = {
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("mov"),
        QStringLiteral("webm"), QStringLiteral("wmv"), QStringLiteral("flv"), QStringLiteral("m4v"),
        QStringLiteral("mpg"), QStringLiteral("mpeg"), QStringLiteral("m2v"), QStringLiteral("3gp"),
        QStringLiteral("3g2"), QStringLiteral("ts"), QStringLiteral("m2ts"), QStringLiteral("mts"),
        QStringLiteral("m2t"), QStringLiteral("vob"), QStringLiteral("ogv"), QStringLiteral("rm"),
        QStringLiteral("rmvb"), QStringLiteral("asf"), QStringLiteral("divx"), QStringLiteral("f4v"),
        QStringLiteral("wtv"), QStringLiteral("dvr-ms"), QStringLiteral("mxf"), QStringLiteral("dv"),
        QStringLiteral("mod"), QStringLiteral("tod"), QStringLiteral("h264"), QStringLiteral("h265"),
        QStringLiteral("hevc"), QStringLiteral("av1")
    };
    return s;
}

const QSet<QString> &studioArchiveExts()
{
    static const QSet<QString> s = {
        QStringLiteral("zip"), QStringLiteral("7z"), QStringLiteral("rar"), QStringLiteral("tar"),
        QStringLiteral("gz"), QStringLiteral("xz"), QStringLiteral("bz2"), QStringLiteral("zst"),
        QStringLiteral("tgz"), QStringLiteral("tbz2"), QStringLiteral("txz")
    };
    return s;
}

// Fast extension-only classification for user files (0 disk I/O).
// Returns FileCategory::Unknown for icons (.svg/.ico/.icns), code, binaries, and system/DB files.
FileCategory classifyUserExtension(const QString &extLower)
{
    if (extLower.isEmpty()) return FileCategory::Unknown;
    if (studioRasterImageExts().contains(extLower)) return FileCategory::Image;
    if (extLower == QLatin1String("pdf")) return FileCategory::Pdf;
    if (extLower == QLatin1String("txt") || extLower == QLatin1String("md") ||
        extLower == QLatin1String("csv") || extLower == QLatin1String("tsv")) {
        return FileCategory::Text;
    }
    if (studioDocumentExts().contains(extLower)) return FileCategory::Office;
    if (studioAudioExts().contains(extLower) || studioVideoExts().contains(extLower)) return FileCategory::Media;
    if (studioArchiveExts().contains(extLower)) return FileCategory::Archive;
    return FileCategory::Unknown;
}

// Classifies an extensionless file using a single thread_local QMimeDatabase magic-byte check.
// Only genuine user media/document/archive formats are accepted; executables/text/icons are skipped.
FileCategory classifyExtensionlessByMagic(const QString &filePath)
{
    thread_local QMimeDatabase mimeDb;
    const QMimeType mime = mimeDb.mimeTypeForFile(filePath, QMimeDatabase::MatchContent);
    const QString name = mime.name();
    if (name.startsWith(QLatin1String("image/")) &&
        !name.contains(QLatin1String("svg")) &&
        !name.contains(QLatin1String("icon")) &&
        !name.contains(QLatin1String("icns"))) {
        return FileCategory::Image;
    }
    if (name == QLatin1String("application/pdf")) return FileCategory::Pdf;
    if (name.startsWith(QLatin1String("audio/")) || name.startsWith(QLatin1String("video/"))) {
        return FileCategory::Media;
    }
    if (name == QLatin1String("application/zip") ||
        name == QLatin1String("application/x-7z-compressed") ||
        name == QLatin1String("application/vnd.rar") ||
        name == QLatin1String("application/x-rar") ||
        name == QLatin1String("application/x-tar") ||
        name == QLatin1String("application/gzip") ||
        name == QLatin1String("application/x-xz") ||
        name == QLatin1String("application/x-bzip2") ||
        name == QLatin1String("application/zstd")) {
        return FileCategory::Archive;
    }
    return FileCategory::Unknown;
}

// Rich lightweight metadata container extracted in pure C++ (zero external processes).
struct FastAudioMeta {
    QString title;
    QString artist;
    QString albumArtist;
    QString album;
    QString genre;
    QString year;
    int trackNumber = 0;
    int discNumber = 0;
    bool isCompilation = false;
    bool hasEmbeddedCover = false;
};

QString extractFourDigitYear(const QString &raw)
{
    static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
    const QRegularExpressionMatch m = reYear.match(raw);
    return m.hasMatch() ? m.captured(1) : QString();
}

int parseSlashNumber(const QString &raw)
{
    const QString s = raw.trimmed();
    if (s.isEmpty()) return 0;
    const int slash = s.indexOf(QLatin1Char('/'));
    const QString left = (slash >= 0 ? s.left(slash) : s).trimmed();
    bool ok = false;
    const int val = left.toInt(&ok);
    return (ok && val > 0 && val < 10000) ? val : 0;
}

quint32 readBe32(const uchar *p)
{
    return (static_cast<quint32>(p[0]) << 24) |
           (static_cast<quint32>(p[1]) << 16) |
           (static_cast<quint32>(p[2]) << 8) |
           static_cast<quint32>(p[3]);
}

quint32 readLe32(const uchar *p)
{
    return static_cast<quint32>(p[0]) |
           (static_cast<quint32>(p[1]) << 8) |
           (static_cast<quint32>(p[2]) << 16) |
           (static_cast<quint32>(p[3]) << 24);
}

quint32 readSyncSafe32(const uchar *p)
{
    return ((static_cast<quint32>(p[0]) & 0x7Fu) << 21) |
           ((static_cast<quint32>(p[1]) & 0x7Fu) << 14) |
           ((static_cast<quint32>(p[2]) & 0x7Fu) << 7) |
           (static_cast<quint32>(p[3]) & 0x7Fu);
}

QString decodeId3TextPayload(const QByteArray &payload)
{
    if (payload.size() < 2) return QString();
    const uchar enc = static_cast<uchar>(payload[0]);
    const char *data = payload.constData() + 1;
    const int len = payload.size() - 1;
    QString res;
    if (enc == 0) {
        res = QString::fromLatin1(data, len);
    } else if (enc == 3) {
        res = QString::fromUtf8(data, len);
    } else if (enc == 1 || enc == 2) {
        bool bigEndian = (enc == 2);
        int offset = 0;
        if (enc == 1 && len >= 2) {
            const uchar b0 = static_cast<uchar>(data[0]);
            const uchar b1 = static_cast<uchar>(data[1]);
            if (b0 == 0xFE && b1 == 0xFF) { bigEndian = true; offset = 2; }
            else if (b0 == 0xFF && b1 == 0xFE) { bigEndian = false; offset = 2; }
        }
        const int chars = (len - offset) / 2;
        res.reserve(chars);
        for (int i = 0; i < chars; ++i) {
            const uchar hi = static_cast<uchar>(data[offset + i * 2]);
            const uchar lo = static_cast<uchar>(data[offset + i * 2 + 1]);
            const char16_t ch = bigEndian ? static_cast<char16_t>((hi << 8) | lo)
                                          : static_cast<char16_t>((lo << 8) | hi);
            if (ch == 0) break;
            res.append(QChar(ch));
        }
    }
    const int nul = res.indexOf(QChar(0));
    if (nul >= 0) res.truncate(nul);
    return res.trimmed();
}

void parseId3v2AtOffset(QFile &f, qint64 startOffset, FastAudioMeta &out)
{
    const qint64 fileSize = f.size();
    if (startOffset + 10 > fileSize || !f.seek(startOffset)) return;

    const QByteArray hdr = f.read(10);
    if (hdr.size() != 10 || !hdr.startsWith("ID3")) return;

    const uchar verMajor = static_cast<uchar>(hdr[3]);
    if (verMajor < 2 || verMajor > 4) return;

    const quint32 tagSize = readSyncSafe32(reinterpret_cast<const uchar *>(hdr.constData() + 6));
    const qint64 tagEnd = qMin(fileSize, startOffset + 10 + static_cast<qint64>(tagSize));
    qint64 pos = startOffset + 10;

    // Legacy ID3v2.2 (6-byte frame headers: 3-char ID + 3-byte big-endian size)
    if (verMajor == 2) {
        int frameCount = 0;
        while (pos + 6 <= tagEnd && frameCount < 256) {
            ++frameCount;
            if (!f.seek(pos)) break;
            const QByteArray fhdr = f.read(6);
            if (fhdr.size() != 6 || fhdr[0] == '\0') break;
            const QByteArray id = fhdr.left(3);
            const quint32 frameSize = (static_cast<quint32>(static_cast<uchar>(fhdr[3])) << 16) |
                                      (static_cast<quint32>(static_cast<uchar>(fhdr[4])) << 8) |
                                      static_cast<quint32>(static_cast<uchar>(fhdr[5]));
            pos += 6;
            if (frameSize == 0 || pos + static_cast<qint64>(frameSize) > tagEnd) break;
            if (id == "PIC") {
                out.hasEmbeddedCover = true;
            } else if (frameSize <= 4096 &&
                       (id == "TT2" || id == "TP1" || id == "TP2" || id == "TAL" ||
                        id == "TYE" || id == "TCO" || id == "TRK" || id == "TPA" || id == "TCP")) {
                const QString val = decodeId3TextPayload(f.read(frameSize));
                if (!val.isEmpty()) {
                    if (id == "TT2" && out.title.isEmpty()) out.title = val;
                    else if (id == "TP1" && out.artist.isEmpty()) out.artist = val;
                    else if (id == "TP2" && out.albumArtist.isEmpty()) out.albumArtist = val;
                    else if (id == "TAL" && out.album.isEmpty()) out.album = val;
                    else if (id == "TYE" && out.year.isEmpty()) out.year = extractFourDigitYear(val);
                    else if (id == "TCO" && out.genre.isEmpty()) {
                        static const QRegularExpression reCode(QStringLiteral(R"(^\(\d+\)\s*)"));
                        QString g = val;
                        g.remove(reCode);
                        out.genre = g.trimmed();
                    } else if (id == "TRK" && out.trackNumber == 0) out.trackNumber = parseSlashNumber(val);
                    else if (id == "TPA" && out.discNumber == 0) out.discNumber = parseSlashNumber(val);
                    else if (id == "TCP") out.isCompilation = (val == QLatin1String("1"));
                }
            }
            pos += frameSize;
        }
        return;
    }

    // Skip optional extended header (ID3v2.3 size excludes the 4 size bytes; ID3v2.4 includes them)
    if ((static_cast<uchar>(hdr[5]) & 0x40) && pos + 4 <= tagEnd) {
        if (!f.seek(pos)) return;
        const QByteArray extHdr = f.read(4);
        if (extHdr.size() == 4) {
            const quint32 extSz = (verMajor == 4)
                ? readSyncSafe32(reinterpret_cast<const uchar *>(extHdr.constData()))
                : readBe32(reinterpret_cast<const uchar *>(extHdr.constData()));
            const qint64 skipBytes = (verMajor == 4) ? static_cast<qint64>(extSz)
                                                     : (4 + static_cast<qint64>(extSz));
            if (skipBytes > 0 && pos + skipBytes <= tagEnd) {
                pos += skipBytes;
            }
        }
    }

    int frameCount = 0;
    while (pos + 10 <= tagEnd && frameCount < 256) {
        ++frameCount;
        if (!f.seek(pos)) break;
        const QByteArray fhdr = f.read(10);
        if (fhdr.size() != 10 || fhdr[0] == '\0') break;

        const QByteArray id = fhdr.left(4);
        const quint32 frameSize = (verMajor == 4)
            ? readSyncSafe32(reinterpret_cast<const uchar *>(fhdr.constData() + 4))
            : readBe32(reinterpret_cast<const uchar *>(fhdr.constData() + 4));
        const uchar flagsLo = static_cast<uchar>(fhdr[9]);
        pos += 10;
        if (frameSize == 0 || pos + static_cast<qint64>(frameSize) > tagEnd) break;

        if (id == "APIC") {
            out.hasEmbeddedCover = true;
            pos += frameSize;
            continue;
        }

        const bool wantText = (id == "TIT2" || id == "TPE1" || id == "TPE2" || id == "TALB" ||
                               id == "TDRC" || id == "TYER" || id == "TCON" || id == "TRCK" ||
                               id == "TPOS" || id == "TCMP");
        if (wantText && frameSize <= 4096) {
            QByteArray payload = f.read(frameSize);
            // ID3v2.4 Data Length Indicator flag (bit 0) prepends 4 syncsafe bytes before text encoding
            if (verMajor == 4 && (flagsLo & 0x01) && payload.size() > 4) {
                payload = payload.mid(4);
            }
            const QString val = decodeId3TextPayload(payload);
            if (!val.isEmpty()) {
                if (id == "TIT2" && out.title.isEmpty()) out.title = val;
                else if (id == "TPE1" && out.artist.isEmpty()) out.artist = val;
                else if (id == "TPE2" && out.albumArtist.isEmpty()) out.albumArtist = val;
                else if (id == "TALB" && out.album.isEmpty()) out.album = val;
                else if ((id == "TDRC" || id == "TYER") && out.year.isEmpty()) out.year = extractFourDigitYear(val);
                else if (id == "TCON" && out.genre.isEmpty()) {
                    // Strip leading numeric ID3v1 genre code like "(17)Rock"
                    static const QRegularExpression reCode(QStringLiteral(R"(^\(\d+\)\s*)"));
                    QString g = val;
                    g.remove(reCode);
                    out.genre = g.trimmed();
                } else if (id == "TRCK" && out.trackNumber == 0) out.trackNumber = parseSlashNumber(val);
                else if (id == "TPOS" && out.discNumber == 0) out.discNumber = parseSlashNumber(val);
                else if (id == "TCMP") out.isCompilation = (val == QLatin1String("1") || val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
            }
        }
        pos += frameSize;
    }
}

void applyVorbisCommentPair(const QString &keyUpper, const QString &val, FastAudioMeta &out)
{
    if (val.isEmpty()) return;
    if (keyUpper == QLatin1String("TITLE") && out.title.isEmpty()) out.title = val;
    else if (keyUpper == QLatin1String("ARTIST") && out.artist.isEmpty()) out.artist = val;
    else if (keyUpper == QLatin1String("ALBUMARTIST") || keyUpper == QLatin1String("ALBUM_ARTIST") ||
              keyUpper == QLatin1String("ALBUM ARTIST")) {
        // Prefer an explicit "Various Artists" value if both legacy "ALBUM ARTIST" and "ALBUM_ARTIST" exist
        if (out.albumArtist.isEmpty() || val.compare(QLatin1String("Various Artists"), Qt::CaseInsensitive) == 0) {
            out.albumArtist = val;
        }
    }
    else if (keyUpper == QLatin1String("ALBUM") && out.album.isEmpty()) out.album = val;
    else if ((keyUpper == QLatin1String("DATE") || keyUpper == QLatin1String("YEAR") ||
              keyUpper == QLatin1String("ORIGINALDATE")) && out.year.isEmpty()) out.year = extractFourDigitYear(val);
    else if (keyUpper == QLatin1String("GENRE") && out.genre.isEmpty()) out.genre = val;
    else if ((keyUpper == QLatin1String("TRACKNUMBER") || keyUpper == QLatin1String("TRACK")) && out.trackNumber == 0) out.trackNumber = parseSlashNumber(val);
    else if ((keyUpper == QLatin1String("DISCNUMBER") || keyUpper == QLatin1String("DISC")) && out.discNumber == 0) out.discNumber = parseSlashNumber(val);
    else if (keyUpper == QLatin1String("COMPILATION")) {
        out.isCompilation = (val == QLatin1String("1") || val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
    } else if (keyUpper == QLatin1String("METADATA_BLOCK_PICTURE")) {
        out.hasEmbeddedCover = true;
    }
}

void parseFlacMetadata(QFile &f, FastAudioMeta &out)
{
    const qint64 fileSize = f.size();
    qint64 pos = 4; // Skip "fLaC"
    int blockCount = 0;
    while (pos + 4 <= fileSize && blockCount < 64) {
        ++blockCount;
        if (!f.seek(pos)) break;
        const QByteArray bhdr = f.read(4);
        if (bhdr.size() != 4) break;
        const uchar b0 = static_cast<uchar>(bhdr[0]);
        const bool isLast = (b0 & 0x80) != 0;
        const uchar blockType = b0 & 0x7F;
        const quint32 blockLen = (static_cast<quint32>(static_cast<uchar>(bhdr[1])) << 16) |
                                 (static_cast<quint32>(static_cast<uchar>(bhdr[2])) << 8) |
                                 static_cast<quint32>(static_cast<uchar>(bhdr[3]));
        pos += 4;
        if (pos + static_cast<qint64>(blockLen) > fileSize) break;

        if (blockType == 6) {
            // METADATA_BLOCK_PICTURE
            out.hasEmbeddedCover = true;
        } else if (blockType == 4 && blockLen >= 8) {
            // VORBIS_COMMENT block: stream entry-by-entry directly from QFile so oversized
            // embedded fields (e.g. base64 METADATA_BLOCK_PICTURE or COVERART_UUENCODED > 256 KB)
            // never cause standard tags (TITLE, ARTIST, ALBUM, DATE, GENRE) to be skipped or
            // exhaust RAM.
            const qint64 blockEnd = pos + static_cast<qint64>(blockLen);
            const QByteArray vLenBytes = f.read(4);
            if (vLenBytes.size() == 4) {
                const quint32 vendorLen = readLe32(reinterpret_cast<const uchar *>(vLenBytes.constData()));
                qint64 cur = pos + 4 + static_cast<qint64>(vendorLen);
                if (cur + 4 <= blockEnd && f.seek(cur)) {
                    const QByteArray cntBytes = f.read(4);
                    if (cntBytes.size() == 4) {
                        const quint32 count = qMin<quint32>(
                            readLe32(reinterpret_cast<const uchar *>(cntBytes.constData())), 512u);
                        cur += 4;
                        constexpr quint32 kMaxInlineCommentBytes = 8192u;
                        for (quint32 i = 0; i < count && cur + 4 <= blockEnd; ++i) {
                            if (f.pos() != cur && !f.seek(cur)) break;
                            const QByteArray lenBytes = f.read(4);
                            if (lenBytes.size() != 4) break;
                            const quint32 len = readLe32(reinterpret_cast<const uchar *>(lenBytes.constData()));
                            cur += 4;
                            if (cur + static_cast<qint64>(len) > blockEnd) break;

                            if (len <= kMaxInlineCommentBytes) {
                                const QByteArray raw = f.read(len);
                                if (raw.size() != static_cast<int>(len)) break;
                                const QString entry = QString::fromUtf8(raw);
                                const int eq = entry.indexOf(QLatin1Char('='));
                                if (eq > 0) {
                                    applyVorbisCommentPair(entry.left(eq).trimmed().toUpper(),
                                                           entry.mid(eq + 1).trimmed(),
                                                           out);
                                }
                            } else {
                                // Peek only the key prefix of oversized comments (e.g. base64 artwork)
                                // and skip the remaining payload without allocating it in memory.
                                const QByteArray prefix = f.read(qMin<quint32>(len, 32u));
                                const int eq = prefix.indexOf('=');
                                if (eq > 0) {
                                    const QByteArray keyUpper = prefix.left(eq).trimmed().toUpper();
                                    if (keyUpper == "METADATA_BLOCK_PICTURE") {
                                        out.hasEmbeddedCover = true;
                                    }
                                }
                            }
                            cur += static_cast<qint64>(len);
                        }
                    }
                }
            }
        }
        pos += blockLen;
        if (isLast) break;
    }
}

void parseMp4IlstRange(QFile &f, qint64 startPos, qint64 endPos, FastAudioMeta &out)
{
    qint64 pos = startPos;
    int guard = 0;
    while (pos + 8 <= endPos && guard < 256) {
        ++guard;
        if (!f.seek(pos)) break;
        const QByteArray ahdr = f.read(8);
        if (ahdr.size() != 8) break;
        qint64 atomSize = readBe32(reinterpret_cast<const uchar *>(ahdr.constData()));
        const QByteArray atomType = ahdr.mid(4, 4);
        qint64 headerLen = 8;
        if (atomSize == 1 && pos + 16 <= endPos) {
            const QByteArray ext = f.read(8);
            if (ext.size() != 8) break;
            atomSize = (static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData()))) << 32) |
                       static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData() + 4)));
            headerLen = 16;
        }
        if (atomSize < headerLen || atomSize > endPos - pos) break;

        if (atomType == "covr") {
            if (atomSize > headerLen + 16) out.hasEmbeddedCover = true;
            pos += atomSize;
            continue;
        }

        // Read inner "data" box for metadata atoms (bounded to 4 KB)
        if (atomSize <= 4096 && atomSize > headerLen + 16) {
            if (f.seek(pos + headerLen)) {
                const QByteArray body = f.read(atomSize - headerLen);
                // Look for inner "data" atom at start of body
                if (body.size() >= 16 && body.mid(4, 4) == "data") {
                    const quint32 dataSize = readBe32(reinterpret_cast<const uchar *>(body.constData()));
                    if (dataSize >= 16 && dataSize <= static_cast<quint32>(body.size())) {
                        const QByteArray payload = body.mid(16, static_cast<int>(dataSize - 16));
                        if (atomType == "\xA9" "nam" && out.title.isEmpty()) out.title = QString::fromUtf8(payload).trimmed();
                        else if (atomType == "\xA9" "ART" && out.artist.isEmpty()) out.artist = QString::fromUtf8(payload).trimmed();
                        else if (atomType == "aART" && out.albumArtist.isEmpty()) out.albumArtist = QString::fromUtf8(payload).trimmed();
                        else if (atomType == "\xA9" "alb" && out.album.isEmpty()) out.album = QString::fromUtf8(payload).trimmed();
                        else if (atomType == "\xA9" "day" && out.year.isEmpty()) out.year = extractFourDigitYear(QString::fromUtf8(payload));
                        else if (atomType == "\xA9" "gen" && out.genre.isEmpty()) out.genre = QString::fromUtf8(payload).trimmed();
                        else if (atomType == "trkn" && payload.size() >= 4 && out.trackNumber == 0) {
                            out.trackNumber = (static_cast<int>(static_cast<uchar>(payload[2])) << 8) |
                                              static_cast<int>(static_cast<uchar>(payload[3]));
                        } else if (atomType == "disk" && payload.size() >= 4 && out.discNumber == 0) {
                            out.discNumber = (static_cast<int>(static_cast<uchar>(payload[2])) << 8) |
                                             static_cast<int>(static_cast<uchar>(payload[3]));
                        } else if (atomType == "cpil" && !payload.isEmpty()) {
                            out.isCompilation = (payload[0] != 0);
                        }
                    }
                }
            }
        }
        pos += atomSize;
    }
}

void parseMp4Container(QFile &f, qint64 startPos, qint64 endPos, int depth, FastAudioMeta &out)
{
    if (depth > 5) return;
    qint64 pos = startPos;
    int guard = 0;
    while (pos + 8 <= endPos && guard < 128) {
        ++guard;
        if (!f.seek(pos)) break;
        const QByteArray ahdr = f.read(8);
        if (ahdr.size() != 8) break;
        qint64 atomSize = readBe32(reinterpret_cast<const uchar *>(ahdr.constData()));
        const QByteArray atomType = ahdr.mid(4, 4);
        qint64 headerLen = 8;
        if (atomSize == 0) {
            atomSize = endPos - pos;
        } else if (atomSize == 1 && pos + 16 <= endPos) {
            const QByteArray ext = f.read(8);
            if (ext.size() != 8) break;
            atomSize = (static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData()))) << 32) |
                       static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData() + 4)));
            headerLen = 16;
        }
        if (atomSize < headerLen || atomSize > endPos - pos) break;

        if (atomType == "moov" || atomType == "udta") {
            parseMp4Container(f, pos + headerLen, pos + atomSize, depth + 1, out);
        } else if (atomType == "meta" && atomSize > headerLen + 4) {
            // MP4 meta box starts with 4-byte full-box version/flags before child atoms
            parseMp4Container(f, pos + headerLen + 4, pos + atomSize, depth + 1, out);
        } else if (atomType == "ilst") {
            parseMp4IlstRange(f, pos + headerLen, pos + atomSize, out);
            return;
        }
        pos += atomSize;
    }
}

void parseWavMetadata(QFile &f, FastAudioMeta &out)
{
    const qint64 fileSize = f.size();
    qint64 pos = 12; // Skip "RIFF" + size + "WAVE"
    int guard = 0;
    while (pos + 8 <= fileSize && guard < 128) {
        ++guard;
        if (!f.seek(pos)) break;
        const QByteArray chdr = f.read(8);
        if (chdr.size() != 8) break;
        const QByteArray cid = chdr.left(4);
        const quint32 csize = readLe32(reinterpret_cast<const uchar *>(chdr.constData() + 4));
        const qint64 dataStart = pos + 8;
        const qint64 nextPos = dataStart + static_cast<qint64>(csize) + (csize & 1u);
        if (dataStart + static_cast<qint64>(csize) > fileSize) break;

        if (cid == "LIST" && csize >= 4 && csize <= 65536) {
            const QByteArray listType = f.read(4);
            if (listType == "INFO") {
                const QByteArray infoData = f.read(static_cast<qint64>(csize) - 4);
                const qint64 infoSize = infoData.size();
                qint64 off = 0;
                while (off + 8 <= infoSize) {
                    const QByteArray sid = infoData.mid(static_cast<int>(off), 4);
                    const quint32 ssz = readLe32(reinterpret_cast<const uchar *>(infoData.constData() + off + 4));
                    off += 8;
                    if (static_cast<qint64>(ssz) > infoSize - off) break;
                    QByteArray raw = infoData.mid(static_cast<int>(off), static_cast<int>(ssz));
                    const int nul = raw.indexOf('\0');
                    if (nul >= 0) raw.truncate(nul);
                    const QString val = QString::fromUtf8(raw).trimmed();
                    if (!val.isEmpty()) {
                        if (sid == "INAM" && out.title.isEmpty()) out.title = val;
                        else if (sid == "IART" && out.artist.isEmpty()) out.artist = val;
                        else if (sid == "IPRD" && out.album.isEmpty()) out.album = val;
                        else if (sid == "ICRD" && out.year.isEmpty()) out.year = extractFourDigitYear(val);
                        else if (sid == "IGNR" && out.genre.isEmpty()) out.genre = val;
                        else if (sid == "ITRK" && out.trackNumber == 0) out.trackNumber = parseSlashNumber(val);
                    }
                    off += static_cast<qint64>(ssz) + static_cast<qint64>(ssz & 1u);
                }
            }
        } else if (cid == "id3 " || cid == "ID3 ") {
            parseId3v2AtOffset(f, dataStart, out);
        }
        pos = nextPos;
    }
}

void parseAiffMetadata(QFile &f, FastAudioMeta &out)
{
    const qint64 fileSize = f.size();
    qint64 pos = 12; // Skip "FORM" + size + "AIFF"/"AIFC"
    int guard = 0;
    while (pos + 8 <= fileSize && guard < 128) {
        ++guard;
        if (!f.seek(pos)) break;
        const QByteArray chdr = f.read(8);
        if (chdr.size() != 8) break;
        const QByteArray cid = chdr.left(4);
        const quint32 csize = readBe32(reinterpret_cast<const uchar *>(chdr.constData() + 4));
        const qint64 dataStart = pos + 8;
        const qint64 nextPos = dataStart + static_cast<qint64>(csize) + (csize & 1u);
        if (dataStart + static_cast<qint64>(csize) > fileSize) break;

        if (cid == "ID3 " || cid == "id3 ") {
            parseId3v2AtOffset(f, dataStart, out);
            return;
        }
        pos = nextPos;
    }
}

void parseApev2Metadata(QFile &f, qint64 fileSize, FastAudioMeta &out)
{
    if (fileSize < 32) return;

    // APEv2 footer sits either at EOF or immediately before a trailing 128-byte ID3v1 tag
    qint64 searchEnd = fileSize;
    if (fileSize >= 160 && f.seek(fileSize - 128)) {
        if (f.read(3) == "TAG") {
            searchEnd = fileSize - 128;
        }
    }
    if (searchEnd < 32 || !f.seek(searchEnd - 32)) return;

    const QByteArray footer = f.read(32);
    if (footer.size() != 32 || !footer.startsWith("APETAGEX")) return;

    const uchar *fd = reinterpret_cast<const uchar *>(footer.constData());
    const quint32 version = readLe32(fd + 8);
    const quint32 tagSize = readLe32(fd + 12);
    const quint32 itemCount = qMin<quint32>(readLe32(fd + 16), 256u);
    if (version < 1000 || tagSize < 32 || static_cast<qint64>(tagSize) > searchEnd) return;

    const qint64 itemsStart = searchEnd - static_cast<qint64>(tagSize);
    const qint64 itemsEnd = searchEnd - 32;
    qint64 cur = itemsStart;
    constexpr quint32 kMaxInlineApeValue = 8192u;

    for (quint32 i = 0; i < itemCount && cur + 8 <= itemsEnd; ++i) {
        if (f.pos() != cur && !f.seek(cur)) break;
        const QByteArray hdr = f.read(8);
        if (hdr.size() != 8) break;
        const uchar *hd = reinterpret_cast<const uchar *>(hdr.constData());
        const quint32 valSize = readLe32(hd);
        const quint32 itemFlags = readLe32(hd + 4);
        cur += 8;

        // Read null-terminated item key (bounded to 128 bytes)
        const QByteArray keyProbe = f.read(qMin<qint64>(128, itemsEnd - cur));
        const int nul = keyProbe.indexOf('\0');
        if (nul <= 0) break;
        const QString keyUpper = QString::fromLatin1(keyProbe.left(nul)).trimmed().toUpper();
        cur += nul + 1;
        if (cur + static_cast<qint64>(valSize) > itemsEnd) break;

        if ((itemFlags & 0x06u) == 0x02u) {
            if (keyUpper.startsWith(QLatin1String("COVER ART"))) {
                out.hasEmbeddedCover = true;
            }
        } else if (valSize > 0 && valSize <= kMaxInlineApeValue && f.seek(cur)) {
            const QString val = QString::fromUtf8(f.read(valSize)).trimmed();
            applyVorbisCommentPair(keyUpper, val, out);
        }
        cur += static_cast<qint64>(valSize);
    }
}

// Fast pure-C++ audio metadata reader (ID3v2.2/2.3/2.4, FLAC, OGG/OPUS, MP4/M4A/AAC, WAV/RIFF, AIFF, APEv2, ID3v1; zero ffprobe).
void readFastAudioMetadata(const QString &filePath, FastAudioMeta &out)
{
    out = FastAudioMeta{};

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return;

    const qint64 fileSize = f.size();
    const QByteArray magic = f.read(16);
    if (magic.size() < 10) return;

    if (magic.startsWith("ID3")) {
        parseId3v2AtOffset(f, 0, out);
    } else if (magic.startsWith("fLaC")) {
        parseFlacMetadata(f, out);
    } else if (magic.startsWith("OggS")) {
        // Ogg Vorbis / Opus: case-insensitive scan of Vorbis comment header (up to 64 KB)
        if (f.seek(0)) {
            const QByteArray head = f.read(65536);
            const QByteArray headUpper = head.toUpper();
            static const QVector<QByteArray> kKeys = {
                "TITLE=", "ARTIST=", "ALBUMARTIST=", "ALBUM_ARTIST=", "ALBUM ARTIST=",
                "ALBUM=", "DATE=", "YEAR=", "GENRE=", "TRACKNUMBER=", "DISCNUMBER=",
                "COMPILATION=", "METADATA_BLOCK_PICTURE="
            };
            for (const QByteArray &keyUpper : kKeys) {
                int searchFrom = 4;
                while (searchFrom < headUpper.size()) {
                    const int idx = headUpper.indexOf(keyUpper, searchFrom);
                    if (idx < 4) break;
                    if (keyUpper == "METADATA_BLOCK_PICTURE=") {
                        out.hasEmbeddedCover = true;
                        break;
                    }
                    const quint32 fieldLen = readLe32(reinterpret_cast<const uchar *>(head.constData() + idx - 4));
                    if (fieldLen > static_cast<quint32>(keyUpper.size()) && fieldLen < 1024 &&
                        idx + static_cast<int>(fieldLen) <= head.size()) {
                        const QString val = QString::fromUtf8(
                            head.constData() + idx + keyUpper.size(),
                            static_cast<int>(fieldLen) - keyUpper.size()).trimmed();
                        const QString keyName = QString::fromLatin1(keyUpper.left(keyUpper.size() - 1));
                        applyVorbisCommentPair(keyName, val, out);
                        break;
                    }
                    searchFrom = idx + 1;
                }
            }
        }
    } else if (magic.size() >= 12 && magic.mid(4, 4) == "ftyp") {
        parseMp4Container(f, 0, fileSize, 0, out);
    } else if (magic.size() >= 12 && magic.startsWith("RIFF") && magic.mid(8, 4) == "WAVE") {
        parseWavMetadata(f, out);
    } else if (magic.size() >= 12 && magic.startsWith("FORM") &&
               (magic.mid(8, 4) == "AIFF" || magic.mid(8, 4) == "AIFC")) {
        parseAiffMetadata(f, out);
    }

    // APEv2 tail reader (.mpc, .ape, .wv, and APEv2-tagged MP3s)
    if (out.title.isEmpty() || out.artist.isEmpty() || out.album.isEmpty() || !out.hasEmbeddedCover) {
        parseApev2Metadata(f, fileSize, out);
    }

    // ID3v1 tail fallback (last 128 bytes of MP3)
    if ((out.title.isEmpty() || out.artist.isEmpty() || out.album.isEmpty() || out.year.isEmpty()) && fileSize >= 128) {
        if (f.seek(fileSize - 128)) {
            const QByteArray tail = f.read(128);
            if (tail.size() == 128 && tail.startsWith("TAG")) {
                auto cleanId3v1 = [](const QByteArray &slice) {
                    const int end = slice.indexOf('\0');
                    return QString::fromLatin1(end >= 0 ? slice.left(end) : slice).trimmed();
                };
                if (out.title.isEmpty()) out.title = cleanId3v1(tail.mid(3, 30));
                if (out.artist.isEmpty()) out.artist = cleanId3v1(tail.mid(33, 30));
                if (out.album.isEmpty()) out.album = cleanId3v1(tail.mid(63, 30));
                if (out.year.isEmpty()) out.year = extractFourDigitYear(cleanId3v1(tail.mid(93, 4)));
                if (out.trackNumber == 0 && tail[125] == '\0' && static_cast<uchar>(tail[126]) > 0) {
                    out.trackNumber = static_cast<int>(static_cast<uchar>(tail[126]));
                }
            }
        }
    }
}

// Convenience wrapper preserving existing 2-field call sites (duplicate detection, Artist grouping).
void readFastAudioTags(const QString &filePath, QString &outArtist, QString &outTitle)
{
    FastAudioMeta meta;
    readFastAudioMetadata(filePath, meta);
    outArtist = !meta.albumArtist.isEmpty() ? meta.albumArtist : meta.artist;
    outTitle = meta.title;
}

// Finds a standard adjacent album cover image inside a directory (cover.jpg, folder.jpg, front.png, etc.).
QString findFolderCoverImage(const QString &dirPath)
{
    if (dirPath.isEmpty()) return QString();
    const QDir dir(dirPath);
    if (!dir.exists()) return QString();

    static const QStringList kPreferredNames = {
        QStringLiteral("cover"), QStringLiteral("folder"), QStringLiteral("front"),
        QStringLiteral("album"), QStringLiteral("artwork"), QStringLiteral("albumart")
    };
    static const QSet<QString> kCoverExts = {
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"), QStringLiteral("webp")
    };

    const QFileInfoList imgs = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    QString bestPath;
    int bestRank = 999;
    for (const QFileInfo &fi : imgs) {
        const QString ext = fi.suffix().toLower();
        if (!kCoverExts.contains(ext)) continue;
        const QString stem = fi.completeBaseName().toLower();
        for (int r = 0; r < kPreferredNames.size(); ++r) {
            if (stem == kPreferredNames[r] || stem.startsWith(kPreferredNames[r] + QLatin1Char('_')) ||
                stem.startsWith(kPreferredNames[r] + QLatin1Char('-'))) {
                if (r < bestRank) {
                    bestRank = r;
                    bestPath = fi.absoluteFilePath();
                }
                break;
            }
        }
    }
    return bestPath;
}

// Heuristic detecting untagged voice notes, call recordings, and non-music clips.
bool isLikelyVoiceRecording(const QString &baseNameLower, const QString &extLower, const FastAudioMeta &meta)
{
    if (!meta.artist.isEmpty() || !meta.albumArtist.isEmpty() || !meta.album.isEmpty() || !meta.title.isEmpty()) {
        return false;
    }
    if (extLower == QLatin1String("amr")) return true;
    static const QRegularExpression reRec(QStringLiteral(
        R"(^(ptt[-_]|aud[-_]\d{8}|rec[-_ ]|recording|voice[-_ ]|memo[-_ ]|nota[-_ ]vocale|whatsapp[-_ ]audio|call[-_ ]|dictation|audio[-_ ]\d{4}|\d{8}[-_]\d{6}|\d{4}-\d{2}-\d{2}[-_ ]\d{2}[-_]\d{2}))"));
    return reRec.match(baseNameLower).hasMatch();
}

// Lightweight pure-C++ video metadata container (MP4/MOV/M4V/3GP, MKV/WebM, AVI; zero ffprobe).
struct FastVideoMeta {
    QString title;
    QString artist;
    QString genre;
    QString year;
    QDateTime creationDateTime;
    bool hasEmbeddedCover = false;
};

void parseMp4VideoAtoms(QFile &f, qint64 startPos, qint64 endPos, int depth, FastAudioMeta &tagOut, QDateTime &creationOut)
{
    if (depth > 5) return;
    qint64 pos = startPos;
    int guard = 0;
    while (pos + 8 <= endPos && guard < 128) {
        ++guard;
        if (!f.seek(pos)) break;
        const QByteArray ahdr = f.read(8);
        if (ahdr.size() != 8) break;
        qint64 atomSize = readBe32(reinterpret_cast<const uchar *>(ahdr.constData()));
        const QByteArray atomType = ahdr.mid(4, 4);
        qint64 headerLen = 8;
        if (atomSize == 0) {
            atomSize = endPos - pos;
        } else if (atomSize == 1 && pos + 16 <= endPos) {
            const QByteArray ext = f.read(8);
            if (ext.size() != 8) break;
            atomSize = (static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData()))) << 32) |
                       static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData() + 4)));
            headerLen = 16;
        }
        if (atomSize < headerLen || atomSize > endPos - pos) break;

        if (atomType == "mvhd" && !creationOut.isValid() && atomSize >= headerLen + 12) {
            if (f.seek(pos + headerLen)) {
                const QByteArray body = f.read(qMin<qint64>(atomSize - headerLen, 32));
                if (body.size() >= 8) {
                    const uchar ver = static_cast<uchar>(body[0]);
                    qint64 secs1904 = 0;
                    if (ver == 0 && body.size() >= 8) {
                        secs1904 = static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(body.constData() + 4)));
                    } else if (ver == 1 && body.size() >= 12) {
                        secs1904 = (static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(body.constData() + 4))) << 32) |
                                   static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(body.constData() + 8)));
                    }
                    // MP4/QuickTime epoch is 1904-01-01 UTC; Unix epoch offset is 2082844800s
                    constexpr qint64 kEpochDiff1904To1970 = 2082844800LL;
                    if (secs1904 > kEpochDiff1904To1970) {
                        const QDateTime dt = QDateTime::fromSecsSinceEpoch(secs1904 - kEpochDiff1904To1970, Qt::UTC).toLocalTime();
                        if (dt.isValid() && dt.date().year() >= 1980 && dt.date().year() <= 2099) {
                            creationOut = dt;
                        }
                    }
                }
            }
        } else if (atomType == "moov" || atomType == "udta") {
            parseMp4VideoAtoms(f, pos + headerLen, pos + atomSize, depth + 1, tagOut, creationOut);
        } else if (atomType == "meta" && atomSize > headerLen + 4) {
            parseMp4VideoAtoms(f, pos + headerLen + 4, pos + atomSize, depth + 1, tagOut, creationOut);
        } else if (atomType == "ilst") {
            parseMp4IlstRange(f, pos + headerLen, pos + atomSize, tagOut);
        }
        pos += atomSize;
    }
}

void parseMkvVideoHeader(QFile &f, FastVideoMeta &out)
{
    if (!f.seek(0)) return;
    const QByteArray head = f.read(65536);
    if (head.size() < 32) return;

    auto readEbmlVint = [](const QByteArray &buf, int &pos, bool *isUnknownSize = nullptr) -> qint64 {
        if (isUnknownSize) *isUnknownSize = false;
        if (pos >= buf.size()) return -1;
        const uchar first = static_cast<uchar>(buf[pos]);
        if (first == 0) return -1;
        int len = 1;
        uchar mask = 0x80;
        while (len <= 8 && (first & mask) == 0) {
            mask >>= 1;
            ++len;
        }
        if (len > 8 || pos + len > buf.size()) return -1;
        qint64 val = static_cast<qint64>(first & (mask - 1));
        qint64 allOnes = static_cast<qint64>(mask - 1);
        for (int i = 1; i < len; ++i) {
            val = (val << 8) | static_cast<uchar>(buf[pos + i]);
            allOnes = (allOnes << 8) | 0xFF;
        }
        pos += len;
        if (isUnknownSize && val == allOnes) {
            *isUnknownSize = true;
        }
        return val;
    };

    // Locate Matroska Info element (0x15 0x49 0xA9 0x66), skipping SeekHead SeekID references (0x53 0xAB 0x84)
    const QByteArray infoId("\x15\x49\xA9\x66", 4);
    int searchFrom = 0;
    while (searchFrom < head.size()) {
        const int infoIdx = head.indexOf(infoId, searchFrom);
        if (infoIdx < 0) return;
        searchFrom = infoIdx + 4;

        // Skip SeekHead SeekID payload where Info ID is preceded by SeekID header (0x53 0xAB + size 0x84)
        if (infoIdx >= 3 &&
            static_cast<uchar>(head[infoIdx - 3]) == 0x53 &&
            static_cast<uchar>(head[infoIdx - 2]) == 0xAB &&
            static_cast<uchar>(head[infoIdx - 1]) == 0x84) {
            continue;
        }

        int pos = infoIdx + 4;
        bool unknownSize = false;
        const qint64 infoLen = readEbmlVint(head, pos, &unknownSize);
        if (!unknownSize && infoLen <= 0) continue;

        const qint64 remaining = static_cast<qint64>(head.size() - pos);
        const int infoEnd = (unknownSize || infoLen >= remaining)
            ? head.size()
            : (pos + static_cast<int>(infoLen));

        int guard = 0;
        bool parsedValidChild = false;
        while (pos + 2 < infoEnd && guard < 128) {
            ++guard;
            // Read EBML Element ID (1..4 bytes)
            const uchar b0 = static_cast<uchar>(head[pos]);
            int idLen = 1;
            if ((b0 & 0x80) != 0) idLen = 1;
            else if ((b0 & 0x40) != 0) idLen = 2;
            else if ((b0 & 0x20) != 0) idLen = 3;
            else if ((b0 & 0x10) != 0) idLen = 4;
            else break;
            if (pos + idLen >= infoEnd) break;

            quint32 elemId = 0;
            for (int i = 0; i < idLen; ++i) {
                elemId = (elemId << 8) | static_cast<uchar>(head[pos + i]);
            }
            pos += idLen;
            bool elemUnknown = false;
            const qint64 elemLen = readEbmlVint(head, pos, &elemUnknown);
            if (elemUnknown || elemLen < 0 || elemLen > static_cast<qint64>(infoEnd - pos)) break;
            parsedValidChild = true;

            if (elemId == 0x7BA9u && elemLen > 0 && elemLen <= 512 && out.title.isEmpty()) {
                // Matroska Info.Title (UTF-8)
                out.title = QString::fromUtf8(head.constData() + pos, static_cast<int>(elemLen)).trimmed();
            } else if (elemId == 0x4461u && elemLen == 8 && !out.creationDateTime.isValid()) {
                // Matroska DateUTC: signed 64-bit nanoseconds since 2001-01-01T00:00:00Z
                qint64 ns = 0;
                for (int i = 0; i < 8; ++i) {
                    ns = (ns << 8) | static_cast<uchar>(head[pos + i]);
                }
                const qint64 secsFrom2001 = ns / 1000000000LL;
                constexpr qint64 kEpoch2001Unix = 978307200LL;
                const QDateTime dt = QDateTime::fromSecsSinceEpoch(kEpoch2001Unix + secsFrom2001, Qt::UTC).toLocalTime();
                if (dt.isValid() && dt.date().year() >= 1980 && dt.date().year() <= 2099) {
                    out.creationDateTime = dt;
                }
            }
            pos += static_cast<int>(elemLen);
        }
        if (parsedValidChild || !out.title.isEmpty() || out.creationDateTime.isValid()) {
            return;
        }
    }
}

void readFastVideoMetadata(const QString &filePath, FastVideoMeta &out)
{
    out = FastVideoMeta{};
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return;

    const qint64 fileSize = f.size();
    const QByteArray magic = f.read(16);
    if (magic.size() < 12) return;

    if (magic.mid(4, 4) == "ftyp") {
        FastAudioMeta tags;
        parseMp4VideoAtoms(f, 0, fileSize, 0, tags, out.creationDateTime);
        out.title = tags.title;
        out.artist = !tags.artist.isEmpty() ? tags.artist : tags.albumArtist;
        out.genre = tags.genre;
        out.year = tags.year;
        out.hasEmbeddedCover = tags.hasEmbeddedCover;
    } else if (static_cast<uchar>(magic[0]) == 0x1A && static_cast<uchar>(magic[1]) == 0x45 &&
               static_cast<uchar>(magic[2]) == 0xDF && static_cast<uchar>(magic[3]) == 0xA3) {
        parseMkvVideoHeader(f, out);
    } else if (magic.startsWith("RIFF") && magic.mid(8, 4) == "AVI ") {
        FastAudioMeta tags;
        parseWavMetadata(f, tags); // RIFF LIST/INFO chunk layout is identical for WAV and AVI
        out.title = tags.title;
        out.artist = tags.artist;
        out.genre = tags.genre;
        out.year = tags.year;
    }
}

QString undoManifestPath()
{
    QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (cacheDir.isEmpty()) {
        cacheDir = QDir::homePath() + QStringLiteral("/.cache/BubezView");
    }
    QDir().mkpath(cacheDir);
    return cacheDir + QStringLiteral("/folder_studio_undo.json");
}

bool looksLikeWindowsOsRoot(const QString &dirPath)
{
    const QDir d(dirPath);
    if (!d.exists()) return false;
    const QStringList dirs = d.entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    bool hasWindows = false;
    bool hasMarker = false;
    for (const QString &entry : dirs) {
        const QString lower = entry.toLower();
        if (lower == QLatin1String("windows")) {
            hasWindows = true;
        } else if (lower == QLatin1String("program files") ||
                   lower == QLatin1String("program files (x86)") ||
                   lower == QLatin1String("programdata") ||
                   lower == QLatin1String("users") ||
                   lower == QLatin1String("system volume information") ||
                   lower == QLatin1String("$recycle.bin")) {
            hasMarker = true;
        }
        if (hasWindows && hasMarker) return true;
    }
    return false;
}

bool isWindowsSystemSegment(const QString &seg, const QString &parentDir = QString())
{
    const QString lower = seg.toLower();
    static const QSet<QString> kStrictWinSys = {
        QStringLiteral("program files"), QStringLiteral("program files (x86)"),
        QStringLiteral("programdata"), QStringLiteral("appdata"), QStringLiteral("system volume information"),
        QStringLiteral("$recycle.bin"), QStringLiteral("$windows.~bt"), QStringLiteral("$windows.~ws"),
        QStringLiteral("perflogs"), QStringLiteral("msocache")
    };
    if (kStrictWinSys.contains(lower)) return true;
    if (lower == QLatin1String("windows") || lower == QLatin1String("recovery")) {
        return !parentDir.isEmpty() && looksLikeWindowsOsRoot(parentDir);
    }
    return false;
}

bool isLinuxRootSystemSegment(const QString &seg)
{
    static const QSet<QString> kLinuxSys = {
        QStringLiteral("bin"), QStringLiteral("boot"), QStringLiteral("dev"), QStringLiteral("etc"),
        QStringLiteral("lib"), QStringLiteral("lib32"), QStringLiteral("lib64"), QStringLiteral("libx32"),
        QStringLiteral("opt"), QStringLiteral("proc"), QStringLiteral("root"), QStringLiteral("run"),
        QStringLiteral("sbin"), QStringLiteral("snap"), QStringLiteral("srv"), QStringLiteral("sys"),
        QStringLiteral("tmp"), QStringLiteral("usr"), QStringLiteral("var")
    };
    return kLinuxSys.contains(seg);
}

bool looksLikeLinuxOsRoot(const QString &dirPath)
{
    const QDir d(dirPath);
    return d.exists(QStringLiteral("etc")) && d.exists(QStringLiteral("usr")) &&
           (d.exists(QStringLiteral("bin")) || d.exists(QStringLiteral("lib")) || d.exists(QStringLiteral("var")));
}

QStringList collectFiles(const QString &rootFolder, bool recursive, const std::atomic<bool> &cancelFlag)
{
    QStringList files;
    if (rootFolder.isEmpty() || !QDir(rootFolder).exists()) return files;
    if (!FolderStudioEngine::isAllowedStudioFolder(rootFolder)) return files;

    // Iterative directory traversal with true pruning (never descends into hidden, build, or OS system trees!)
    QStringList dirStack;
    dirStack.append(QDir::cleanPath(rootFolder));

    while (!dirStack.isEmpty()) {
        if (cancelFlag.load(std::memory_order_relaxed)) break;
        const QString curDirPath = dirStack.takeLast();
        const QDir curDir(curDirPath);
        const bool isMountedOsRoot = (curDirPath != QStringLiteral("/")) && looksLikeLinuxOsRoot(curDirPath);

        // NOTE: Never bitwise-OR QDir::NoFilter (-1 / all bits set) into QDir::Filters!
        // Include QDir::Hidden only so audio tracks starting with ellipsis ("...Stupendo.flac")
        // are not silently skipped; hidden directories and normal dot-files are filtered explicitly below.
        QDir::Filters entryFilters = QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks;
        if (recursive) {
            entryFilters |= QDir::Dirs;
        }
        const QFileInfoList entries = curDir.entryInfoList(entryFilters);
        for (const QFileInfo &fi : entries) {
            if (cancelFlag.load(std::memory_order_relaxed)) break;
            const QString name = fi.fileName();
            if (name.isEmpty()) continue;
            if (name.startsWith(QLatin1Char('.'))) {
                const bool isEllipsisAudio = fi.isFile() &&
                                             name.startsWith(QLatin1String("...")) &&
                                             FolderStudioEngine::isAudioExtension(fi.suffix().toLower());
                if (!isEllipsisAudio) continue;
            }

            if (fi.isDir()) {
                if (!recursive) continue;
                if (isIgnoredDirectorySegment(name)) continue;
                if (isWindowsSystemSegment(name, curDirPath)) continue;
                if (isMountedOsRoot && isLinuxRootSystemSegment(name)) continue;
                dirStack.append(fi.absoluteFilePath());
            } else if (fi.isFile()) {
                files.append(fi.absoluteFilePath());
            }
        }
    }
    return files;
}

QByteArray computePartialHash(const QString &path, qint64 size)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    constexpr qint64 kEdge = 8192;
    if (size <= kEdge * 2) {
        h.addData(f.readAll());
    } else {
        h.addData(f.read(kEdge));
        f.seek(size - kEdge);
        h.addData(f.read(kEdge));
    }
    return h.result();
}

QByteArray computeFullHash(const QString &path, qint64 fileSize, const std::atomic<bool> &cancelFlag)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);

    // Always stream the complete file so Exact duplicates are genuinely 100% SHA-256 verified
    // (this function is only invoked for candidates already matched on exact size + partial hash).
    char buf[65536];
    qint64 totalRead = 0;
    while (!f.atEnd()) {
        if (cancelFlag.load(std::memory_order_relaxed)) return {};
        const qint64 n = f.read(buf, sizeof(buf));
        if (n < 0) return {}; // I/O error: never collide unreadable files on SHA-256("")
        if (n == 0) break;
        h.addData(QByteArray::fromRawData(buf, static_cast<int>(n)));
        totalRead += n;
    }
    if (fileSize >= 0 && totalRead != fileSize) return {};
    return h.result();
}

// Computes a 128-bit visual fingerprint (64-bit horizontal + 64-bit vertical dHash),
// 4-quadrant color means, center-weighted anti-noise focus sharpness, exposure/dynamic-range metrics,
// and EXIF/timestamp metadata for accurate Same-Photo vs Similar-Shot classification and ranking.
struct ImageSignature {
    quint64 dhashH = 0;
    quint64 dhashV = 0;
    quint8 avgR = 0;
    quint8 avgG = 0;
    quint8 avgB = 0;
    quint8 quadR[4] = {0, 0, 0, 0};
    quint8 quadG[4] = {0, 0, 0, 0};
    quint8 quadB[4] = {0, 0, 0, 0};
    quint8 luma16[256] = {0};      ///< 16x16 downsampled luminance grid for structural & edge-gradient NCC
    quint8 rgb8[192] = {0};        ///< 8x8x3 RGB grid for Stage-2 fine spatial color verification (<96% slider)
    double colorfulness = 0.0;     ///< Mean normalized RGB chroma spread (0..1); higher = richer, less washed-out
    double wbTempBias = 0.0;       ///< Signed mean (R - B) warmth indicator for WB-bracketing detection
    double subjectHighlightCoolCast = 0.0; ///< Unnatural blue/cyan cast in bright subject pixels (lower 75% frame)
    int width = 0;
    int height = 0;
    double sharpness = 0.0;        ///< Center-weighted noise-filtered Laplacian variance
    double clipHighRatio = 0.0;    ///< Fraction of blown-out highlight pixels (luma > 250)
    double clipLowRatio = 0.0;     ///< Fraction of crushed shadow pixels (luma < 8)
    double dynamicRange = 0.0;     ///< Normalized P95 - P05 luminance spread (0..1)
    bool hasExif = false;
    int metadataRichness = 0;      ///< 0..4 authenticity score (+2 camera EXIF, +1 GPS, +1 location/description)
    QString exifDateSec;           ///< Normalized DateTimeOriginal to the second (yyyy:MM:dd HH:mm:ss)
    QString exifCameraKey;         ///< Lowercase camera make/model identifier
    int isoSpeed = 0;
    qint64 oldestEpochSec = 0;     ///< Oldest filesystem timestamp (birthTime vs lastModified)
    bool valid = false;
};

ImageSignature analyzeImage(const QString &path)
{
    ImageSignature sig;
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize origSz = reader.size();
    if (origSz.isValid()) {
        sig.width = origSz.width();
        sig.height = origSz.height();
    }
    // Decode a fast 160x160 working copy for sharpness, exposure, and 128-bit dHash without eating RAM
    if (origSz.isValid() && origSz.width() > 0 && origSz.height() > 0) {
        reader.setScaledSize(origSz.scaled(160, 160, Qt::KeepAspectRatio));
    }
    QImage img = reader.read();
    if (img.isNull()) return sig;

    if (sig.width <= 0 || sig.height <= 0) {
        sig.width = img.width();
        sig.height = img.height();
    }

    // 1. Global + 4-quadrant RGB means for strong color-coherence guard against false matches
    QImage rgb = img.convertToFormat(QImage::Format_RGB32);
    const int rw = rgb.width();
    const int rh = rgb.height();
    const int halfW = qMax(1, rw / 2);
    const int halfH = qMax(1, rh / 2);
    qint64 sumR = 0, sumG = 0, sumB = 0;
    qint64 qSumR[4] = {0, 0, 0, 0}, qSumG[4] = {0, 0, 0, 0}, qSumB[4] = {0, 0, 0, 0};
    int qCnt[4] = {0, 0, 0, 0};
    double chromaSum = 0.0;
    double coolHiSum = 0.0;
    int coolHiCnt = 0;
    const int skyCutoffY = rh / 4; // Skip top 25% so open blue sky outdoors is never penalized
    const int totalPx = qMax(1, rw * rh);
    for (int y = 0; y < rh; ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        const int qy = (y >= halfH) ? 2 : 0;
        const bool inSubjectY = (y >= skyCutoffY);
        for (int x = 0; x < rw; ++x) {
            const int r = qRed(line[x]);
            const int g = qGreen(line[x]);
            const int b = qBlue(line[x]);
            sumR += r;
            sumG += g;
            sumB += b;
            const int maxC = qMax(r, qMax(g, b));
            const int minC = qMin(r, qMin(g, b));
            chromaSum += double(maxC - minC) / 255.0;
            if (inSubjectY) {
                const int luma = (299 * r + 587 * g + 114 * b) / 1000;
                if (luma >= 140) {
                    ++coolHiCnt;
                    if (b > r) {
                        coolHiSum += double(b - r) / 255.0;
                    }
                }
            }
            const int qi = qy + ((x >= halfW) ? 1 : 0);
            qSumR[qi] += r;
            qSumG[qi] += g;
            qSumB[qi] += b;
            ++qCnt[qi];
        }
    }
    sig.avgR = static_cast<quint8>(sumR / totalPx);
    sig.avgG = static_cast<quint8>(sumG / totalPx);
    sig.avgB = static_cast<quint8>(sumB / totalPx);
    sig.colorfulness = chromaSum / totalPx;
    sig.wbTempBias = double(sumR - sumB) / totalPx;
    sig.subjectHighlightCoolCast = (coolHiCnt > 10) ? (coolHiSum / coolHiCnt) : 0.0;
    for (int qi = 0; qi < 4; ++qi) {
        const int c = qMax(1, qCnt[qi]);
        sig.quadR[qi] = static_cast<quint8>(qSumR[qi] / c);
        sig.quadG[qi] = static_cast<quint8>(qSumG[qi] / c);
        sig.quadB[qi] = static_cast<quint8>(qSumB[qi] / c);
    }

    // 8x8 RGB grid for Stage-2 localized spatial color verification at lower similarity thresholds
    {
        QImage tiny8 = rgb.scaled(8, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int idx = 0;
        for (int y = 0; y < 8; ++y) {
            const QRgb *line = reinterpret_cast<const QRgb *>(tiny8.constScanLine(y));
            for (int x = 0; x < 8; ++x) {
                sig.rgb8[idx++] = static_cast<quint8>(qRed(line[x]));
                sig.rgb8[idx++] = static_cast<quint8>(qGreen(line[x]));
                sig.rgb8[idx++] = static_cast<quint8>(qBlue(line[x]));
            }
        }
    }

    // 2. Exposure histogram + Center-weighted noise-filtered Laplacian sharpness (70% subject center + 30% outer)
    QImage gray = img.convertToFormat(QImage::Format_Grayscale8);
    const int gw = gray.width();
    const int gh = gray.height();
    int hist[256] = {0};
    int clipHigh = 0;
    int clipLow = 0;
    for (int y = 0; y < gh; ++y) {
        const uchar *row = gray.constScanLine(y);
        for (int x = 0; x < gw; ++x) {
            const uchar v = row[x];
            ++hist[v];
            if (v > 250) ++clipHigh;
            else if (v < 8) ++clipLow;
        }
    }
    const int gPx = qMax(1, gw * gh);
    sig.clipHighRatio = double(clipHigh) / gPx;
    sig.clipLowRatio = double(clipLow) / gPx;
    int cum = 0, p05 = 0, p95 = 255;
    const int t05 = gPx / 20;
    const int t95 = (gPx * 19) / 20;
    bool got05 = false;
    for (int v = 0; v < 256; ++v) {
        cum += hist[v];
        if (!got05 && cum >= t05) { p05 = v; got05 = true; }
        if (cum >= t95) { p95 = v; break; }
    }
    sig.dynamicRange = double(qMax(0, p95 - p05)) / 255.0;

    if (gw >= 4 && gh >= 4) {
        const int cx0 = gw / 4, cx1 = (gw * 3) / 4;
        const int cy0 = gh / 4, cy1 = (gh * 3) / 4;
        double cSum = 0.0, cSumSq = 0.0;
        double oSum = 0.0, oSumSq = 0.0;
        int cCount = 0, oCount = 0;
        for (int y = 1; y < gh - 1; ++y) {
            const uchar *prev = gray.constScanLine(y - 1);
            const uchar *curr = gray.constScanLine(y);
            const uchar *next = gray.constScanLine(y + 1);
            const bool inCenterY = (y >= cy0 && y < cy1);
            for (int x = 1; x < gw - 1; ++x) {
                double lap = -4.0 * curr[x] + prev[x] + next[x] + curr[x - 1] + curr[x + 1];
                // Suppress tiny high-ISO grain fluctuations so noise is not mistaken for focus sharpness
                if (qAbs(lap) < 8.0) lap = 0.0;
                if (inCenterY && x >= cx0 && x < cx1) {
                    cSum += lap;
                    cSumSq += lap * lap;
                    ++cCount;
                } else {
                    oSum += lap;
                    oSumSq += lap * lap;
                    ++oCount;
                }
            }
        }
        const double cVar = (cCount > 0) ? qMax(0.0, (cSumSq / cCount) - (cSum / cCount) * (cSum / cCount)) : 0.0;
        const double oVar = (oCount > 0) ? qMax(0.0, (oSumSq / oCount) - (oSum / oCount) * (oSum / oCount)) : 0.0;
        sig.sharpness = (cCount > 0 && oCount > 0) ? (0.70 * cVar + 0.30 * oVar) : qMax(cVar, oVar);
    }

    // 3. 128-bit perceptual fingerprint: 9x8 horizontal dHash (64 bits) + 8x9 vertical dHash (64 bits)
    {
        QImage tinyH = gray.scaled(9, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        quint64 hashH = 0;
        int bit = 0;
        for (int y = 0; y < 8; ++y) {
            const uchar *row = tinyH.constScanLine(y);
            for (int x = 0; x < 8; ++x) {
                if (row[x] > row[x + 1]) hashH |= (1ULL << bit);
                ++bit;
            }
        }
        sig.dhashH = hashH;

        QImage tinyV = gray.scaled(8, 9, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        quint64 hashV = 0;
        bit = 0;
        for (int y = 0; y < 8; ++y) {
            const uchar *row0 = tinyV.constScanLine(y);
            const uchar *row1 = tinyV.constScanLine(y + 1);
            for (int x = 0; x < 8; ++x) {
                if (row0[x] > row1[x]) hashV |= (1ULL << bit);
                ++bit;
            }
        }
        sig.dhashV = hashV;

        // 16x16 downsampled luminance grid for fast exposure-invariant structural NCC check
        QImage tiny16 = gray.scaled(16, 16, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        for (int y = 0; y < 16; ++y) {
            const uchar *row = tiny16.constScanLine(y);
            std::memcpy(sig.luma16 + (y * 16), row, 16);
        }
    }

    // 4. Rich EXIF/XMP metadata & oldest filesystem timestamp
    const ExifData exif = ExifParser::parseFile(path);
    const bool hasCameraExif = exif.hasExif && (!exif.model.trimmed().isEmpty() || !exif.dateTimeOriginal.trimmed().isEmpty());
    sig.hasExif = hasCameraExif;
    int richness = 0;
    if (hasCameraExif) richness += 2;
    if (exif.gps.hasGps) richness += 1;
    if (!exif.city.trimmed().isEmpty() || !exif.location.trimmed().isEmpty() || !exif.description.trimmed().isEmpty()) {
        richness += 1;
    }
    sig.metadataRichness = richness;
    if (exif.dateTimeOriginal.size() >= 19) {
        QString dt = exif.dateTimeOriginal.left(19);
        dt.replace(QLatin1Char('-'), QLatin1Char(':'));
        sig.exifDateSec = dt;
    }
    sig.exifCameraKey = (exif.make.trimmed() + QLatin1Char(' ') + exif.model.trimmed()).trimmed().toLower();
    sig.isoSpeed = exif.isoSpeed;

    const QFileInfo fi(path);
    const QDateTime bt = fi.birthTime();
    const QDateTime mt = fi.lastModified();
    QDateTime oldest = mt;
    if (bt.isValid() && (!oldest.isValid() || bt < oldest)) oldest = bt;
    if (oldest.isValid()) sig.oldestEpochSec = oldest.toSecsSinceEpoch();

    sig.valid = true;
    return sig;
}

int hammingDistance64(quint64 a, quint64 b)
{
    quint64 x = a ^ b;
    int dist = 0;
    while (x) {
        x &= (x - 1);
        ++dist;
    }
    return dist;
}

int imageMaxQuadColorDiff(const ImageSignature &a, const ImageSignature &b)
{
    int worst = 0;
    for (int qi = 0; qi < 4; ++qi) {
        const int d = qAbs(int(a.quadR[qi]) - int(b.quadR[qi]))
                    + qAbs(int(a.quadG[qi]) - int(b.quadG[qi]))
                    + qAbs(int(a.quadB[qi]) - int(b.quadB[qi]));
        if (d > worst) worst = d;
    }
    return worst;
}

/**
 * @brief Computes exposure-invariant Pearson normalized cross-correlation (NCC) in [-1, 1]
 *        over the 16x16 luminance grids of two images.
 *
 * Unlike coarse 9x8 dHash gradients, 16x16 NCC rejects unrelated landscapes that merely share
 * a bright sky over a darker horizon while staying tolerant to small auto-exposure shifts
 * between genuine burst shots.
 */
double imageLumaNcc16(const ImageSignature &a, const ImageSignature &b)
{
    double sumA = 0.0, sumB = 0.0;
    for (int i = 0; i < 256; ++i) {
        sumA += a.luma16[i];
        sumB += b.luma16[i];
    }
    const double meanA = sumA / 256.0;
    const double meanB = sumB / 256.0;
    double num = 0.0, varA = 0.0, varB = 0.0;
    for (int i = 0; i < 256; ++i) {
        const double da = double(a.luma16[i]) - meanA;
        const double db = double(b.luma16[i]) - meanB;
        num += da * db;
        varA += da * da;
        varB += db * db;
    }
    // Both frames are nearly flat solid colors: compare average luminance directly
    if (varA < 256.0 * 4.0 && varB < 256.0 * 4.0) {
        return (qAbs(meanA - meanB) <= 12.0) ? 1.0 : 0.0;
    }
    if (varA < 256.0 * 4.0 || varB < 256.0 * 4.0) {
        return 0.0;
    }
    return num / std::sqrt(varA * varB);
}

/**
 * @brief Computes Pearson NCC over the horizontal and vertical edge gradients (480 samples)
 *        of the 16x16 luminance grids.
 *
 * Unlike raw luminance NCC, edge-gradient NCC strongly rejects unrelated scenes that merely
 * share a similar brightness blob layout (e.g. a white cup on a dark desk vs white towels on
 * a dark bed) while staying above 0.85 on genuine handheld bursts.
 */
double imageEdgeGradNcc16(const ImageSignature &a, const ImageSignature &b)
{
    double ga[480];
    double gb[480];
    int n = 0;
    for (int y = 0; y < 16; ++y) {
        const int row = y * 16;
        for (int x = 0; x < 15; ++x) {
            ga[n] = double(a.luma16[row + x + 1]) - double(a.luma16[row + x]);
            gb[n] = double(b.luma16[row + x + 1]) - double(b.luma16[row + x]);
            ++n;
        }
    }
    for (int y = 0; y < 15; ++y) {
        const int row0 = y * 16;
        const int row1 = (y + 1) * 16;
        for (int x = 0; x < 16; ++x) {
            ga[n] = double(a.luma16[row1 + x]) - double(a.luma16[row0 + x]);
            gb[n] = double(b.luma16[row1 + x]) - double(b.luma16[row0 + x]);
            ++n;
        }
    }
    double sumA = 0.0, sumB = 0.0;
    for (int i = 0; i < n; ++i) {
        sumA += ga[i];
        sumB += gb[i];
    }
    const double meanA = sumA / n;
    const double meanB = sumB / n;
    double num = 0.0, varA = 0.0, varB = 0.0;
    for (int i = 0; i < n; ++i) {
        const double da = ga[i] - meanA;
        const double db = gb[i] - meanB;
        num += da * db;
        varA += da * da;
        varB += db * db;
    }
    if (varA < n * 2.0 && varB < n * 2.0) return 1.0;
    if (varA < n * 2.0 || varB < n * 2.0) return 0.0;
    return num / std::sqrt(varA * varB);
}

/**
 * @brief Computes the 90th-percentile Manhattan RGB distance across the 8x8 spatial color grid.
 *        Used in Stage-2 verification (slider < 96%) to catch localized color mismatches that
 *        average out in coarse 2x2 quadrants.
 */
int imageColorGridP90Diff(const ImageSignature &a, const ImageSignature &b)
{
    int diffs[64];
    for (int i = 0; i < 64; ++i) {
        const int o = i * 3;
        diffs[i] = qAbs(int(a.rgb8[o]) - int(b.rgb8[o]))
                 + qAbs(int(a.rgb8[o + 1]) - int(b.rgb8[o + 1]))
                 + qAbs(int(a.rgb8[o + 2]) - int(b.rgb8[o + 2]));
    }
    constexpr int kP90Idx = 57; // 90th percentile of 64 cells
    std::nth_element(diffs, diffs + kP90Idx, diffs + 64);
    return diffs[kP90Idx];
}

/**
 * @brief Stage-2 high-resolution sharpness refinement invoked ONLY on clustered SimilarImage shots.
 *
 * Decodes up to 800x800 px and computes center-weighted (70/30) noise-filtered Laplacian variance
 * on the Green channel alone — preserving real micro-focus differences that vanish at 160 px while
 * avoiding indoor Blue-channel noise amplification from cold white-balance shifts.
 */
double measureHighResGreenSharpness(const QString &path, double fallbackSharpness)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize origSz = reader.size();
    if (origSz.isValid() && origSz.width() > 0 && origSz.height() > 0) {
        reader.setScaledSize(origSz.scaled(800, 800, Qt::KeepAspectRatio));
    }
    QImage img = reader.read();
    if (img.isNull()) return fallbackSharpness;
    QImage rgb = img.convertToFormat(QImage::Format_RGB32);
    const int gw = rgb.width();
    const int gh = rgb.height();
    if (gw < 8 || gh < 8) return fallbackSharpness;

    const int cx0 = gw / 4, cx1 = (gw * 3) / 4;
    const int cy0 = gh / 4, cy1 = (gh * 3) / 4;
    double cSum = 0.0, cSumSq = 0.0;
    double oSum = 0.0, oSumSq = 0.0;
    int cCount = 0, oCount = 0;
    for (int y = 1; y < gh - 1; ++y) {
        const QRgb *prev = reinterpret_cast<const QRgb *>(rgb.constScanLine(y - 1));
        const QRgb *curr = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        const QRgb *next = reinterpret_cast<const QRgb *>(rgb.constScanLine(y + 1));
        const bool inCenterY = (y >= cy0 && y < cy1);
        for (int x = 1; x < gw - 1; ++x) {
            double lap = -4.0 * qGreen(curr[x])
                       + qGreen(prev[x]) + qGreen(next[x])
                       + qGreen(curr[x - 1]) + qGreen(curr[x + 1]);
            if (qAbs(lap) < 6.0) lap = 0.0;
            if (inCenterY && x >= cx0 && x < cx1) {
                cSum += lap;
                cSumSq += lap * lap;
                ++cCount;
            } else {
                oSum += lap;
                oSumSq += lap * lap;
                ++oCount;
            }
        }
    }
    const double cVar = (cCount > 0) ? qMax(0.0, (cSumSq / cCount) - (cSum / cCount) * (cSum / cCount)) : 0.0;
    const double oVar = (oCount > 0) ? qMax(0.0, (oSumSq / oCount) - (oSum / oCount) * (oSum / oCount)) : 0.0;
    return (cCount > 0 && oCount > 0) ? (0.70 * cVar + 0.30 * oVar) : qMax(cVar, oVar);
}

int imageFilenameAuthenticityScore(const QString &filePath)
{
    const QFileInfo fi(filePath);
    const QString name = fi.fileName();
    const QString dirLow = fi.absolutePath().toLower();
    static const QRegularExpression rePhotoRec(QStringLiteral(R"(^[ft]\d{6,}\.)"), QRegularExpression::CaseInsensitiveOption);
    if (rePhotoRec.match(name).hasMatch() || dirLow.contains(QLatin1String("recup_dir"))) {
        return -4; // Raw PhotoRec/TestDisk carved filename
    }
    static const QRegularExpression reCopySuffix(
        QStringLiteral(R"((?:\(\d+\)|[\s_-](?:copy|copia|dup|duplicate)\b))"),
        QRegularExpression::CaseInsensitiveOption);
    if (reCopySuffix.match(fi.completeBaseName()).hasMatch()) {
        return -2; // Explicit duplicate copy suffix
    }
    static const QRegularExpression reMessaging(
        QStringLiteral(R"(^(?:img-\d{8}-wa\d+|wa\d+|screenshot|schermata|received_))"),
        QRegularExpression::CaseInsensitiveOption);
    if (reMessaging.match(name).hasMatch()) {
        return 0; // Re-shared / messaging filename
    }
    return 2; // Clean original camera or descriptive filename
}

int imageFormatMasterTier(const QString &extLower)
{
    static const QSet<QString> kRawExts = {
        QStringLiteral("dng"), QStringLiteral("cr2"), QStringLiteral("cr3"),
        QStringLiteral("nef"), QStringLiteral("nrw"), QStringLiteral("arw"),
        QStringLiteral("raf"), QStringLiteral("orf"), QStringLiteral("rw2"),
        QStringLiteral("pef"), QStringLiteral("raw")
    };
    if (kRawExts.contains(extLower)) return 3;
    if (extLower == QLatin1String("tiff") || extLower == QLatin1String("tif") || extLower == QLatin1String("png")) {
        return 2;
    }
    return 1;
}

struct ImageClusterCandidate {
    QString path;
    ImageSignature sig;
    qint64 sizeBytes = 0;
};

/**
 * @brief Clusters analyzed images into either SamePhoto (certified recompressed/recovered identical shot)
 *        or SimilarImage (distinct burst/near-duplicate shots) and picks the recommended keep using the
 *        matching ranking strategy (Original Master Cascade vs Photographic Best Shot Engine).
 */
QList<DuplicateGroup> buildImageDuplicateGroups(const QList<ImageClusterCandidate> &imgs,
                                                int imageSimilarityPercent,
                                                const std::atomic<bool> &cancelFlag)
{
    QList<DuplicateGroup> out;
    if (imgs.size() < 2) return out;

    // Map similarity % (80..98) -> tight multi-signal visual thresholds.
    // Stage 1 (fast): per-axis dHash, aspect ratio, color coherence, 16x16 luma NCC, and 16x16 edge-gradient NCC.
    // Stage 2 (when slider < 96%): localized 8x8 RGB P90 distance catches unrelated colored regions.
    const int simClamped = qBound(80, imageSimilarityPercent, 98);
    const double t = double(simClamped - 80) / 18.0; // 0.0 at 80%, 1.0 at 98%
    const int maxDist128 = qBound(2, qRound((100 - simClamped) * 1.28), 26);
    const int maxDist64 = qBound(2, qRound(maxDist128 * 0.62), maxDist128);
    const int maxGlobalColorDiff = qRound(62.0 - 24.0 * t); // 62 at 80% -> 38 at 98%
    const int maxQuadColorDiff = qRound(80.0 - 34.0 * t);   // 80 at 80% -> 46 at 98%
    const double minLumaNcc = 0.82 + 0.12 * t;              // 0.82 at 80% -> 0.94 at 98%
    const double minEdgeGradNcc = 0.62 + 0.24 * t;          // 0.62 at 80% -> 0.86 at 98%
    const double maxAspectDiff = 0.18 - 0.12 * t;           // 18% at 80% -> 6% at 98%
    const bool useStage2ColorGrid = (simClamped < 96);
    const int maxCellP90Diff = qRound(88.0 - 38.0 * t);     // 88 at 80% -> 50 at 98%

    QVector<bool> visited(imgs.size(), false);
    for (int i = 0; i < imgs.size(); ++i) {
        if (cancelFlag.load(std::memory_order_relaxed)) return out;
        if (visited[i]) continue;

        const double aspI = (imgs[i].sig.height > 0) ? (double(imgs[i].sig.width) / imgs[i].sig.height) : 1.0;
        QList<int> cluster;
        cluster.append(i);
        for (int j = i + 1; j < imgs.size(); ++j) {
            if (visited[j]) continue;
            const double aspJ = (imgs[j].sig.height > 0) ? (double(imgs[j].sig.width) / imgs[j].sig.height) : 1.0;
            if (qAbs(aspI - aspJ) / qMax(0.01, qMax(aspI, aspJ)) > maxAspectDiff) {
                continue;
            }
            const int distH = hammingDistance64(imgs[i].sig.dhashH, imgs[j].sig.dhashH);
            const int distV = hammingDistance64(imgs[i].sig.dhashV, imgs[j].sig.dhashV);
            const int dist128 = distH + distV;
            if (dist128 > maxDist128 || distH > maxDist64 || distV > maxDist64) {
                continue;
            }
            const int globalColorDiff = qAbs(int(imgs[i].sig.avgR) - int(imgs[j].sig.avgR))
                                      + qAbs(int(imgs[i].sig.avgG) - int(imgs[j].sig.avgG))
                                      + qAbs(int(imgs[i].sig.avgB) - int(imgs[j].sig.avgB));
            if (globalColorDiff > maxGlobalColorDiff) {
                continue;
            }
            const int quadDiff = imageMaxQuadColorDiff(imgs[i].sig, imgs[j].sig);
            if (quadDiff > maxQuadColorDiff) {
                continue;
            }
            if (imageLumaNcc16(imgs[i].sig, imgs[j].sig) < minLumaNcc) {
                continue;
            }
            if (imageEdgeGradNcc16(imgs[i].sig, imgs[j].sig) < minEdgeGradNcc) {
                continue;
            }
            if (useStage2ColorGrid && imageColorGridP90Diff(imgs[i].sig, imgs[j].sig) > maxCellP90Diff) {
                continue;
            }
            visited[j] = true;
            cluster.append(j);
        }
        if (cluster.size() < 2) continue;
        visited[i] = true;

        // Classify cluster: SamePhoto vs SimilarImage
        // 1) Anti-burst EXIF guard: if multiple distinct DateTimeOriginal timestamps exist, they are distinct shots.
        // 2) Anti-crop guard: aspect ratios must match within +-1.5%.
        // 3) Identity proof: every pair passes either (EXIF timestamp+camera + dist128<=6 + quadDiff<=40)
        //    or pure visual strict match (dist128<=2 + quadDiff<=22).
        bool isSamePhoto = true;
        const ImageSignature &refSig = imgs[cluster[0]].sig;
        const double refAspect = (refSig.height > 0) ? (double(refSig.width) / refSig.height) : 1.0;

        for (int a = 0; a < cluster.size() && isSamePhoto; ++a) {
            const ImageSignature &sa = imgs[cluster[a]].sig;
            const double aspA = (sa.height > 0) ? (double(sa.width) / sa.height) : 1.0;
            if (qAbs(aspA - refAspect) / qMax(0.01, refAspect) > 0.015) {
                isSamePhoto = false;
                break;
            }
            for (int b = a + 1; b < cluster.size(); ++b) {
                const ImageSignature &sb = imgs[cluster[b]].sig;
                const bool bothHaveDt = !sa.exifDateSec.isEmpty() && !sb.exifDateSec.isEmpty();
                if (bothHaveDt && sa.exifDateSec != sb.exifDateSec) {
                    isSamePhoto = false; // Distinct burst shots taken at different seconds
                    break;
                }
                const int d128 = hammingDistance64(sa.dhashH, sb.dhashH)
                               + hammingDistance64(sa.dhashV, sb.dhashV);
                const int qDiff = imageMaxQuadColorDiff(sa, sb);
                const int gColorDiff = qAbs(int(sa.avgR) - int(sb.avgR))
                                     + qAbs(int(sa.avgG) - int(sb.avgG))
                                     + qAbs(int(sa.avgB) - int(sb.avgB));
                // Anti-WB-bracketing guard: same-second camera bursts with distinct white balance
                // or color curves are distinct shots (SimilarImage), not recompressed copies.
                if (qAbs(sa.wbTempBias - sb.wbTempBias) > 9.0 || gColorDiff > 18) {
                    isSamePhoto = false;
                    break;
                }
                const bool sameCamera = sa.exifCameraKey.isEmpty() || sb.exifCameraKey.isEmpty()
                                     || sa.exifCameraKey == sb.exifCameraKey;
                const bool exifVisualProof = bothHaveDt && sameCamera && d128 <= 6 && qDiff <= 26;
                const bool pureVisualProof = (d128 <= 2 && qDiff <= 20);
                if (!exifVisualProof && !pureVisualProof) {
                    isSamePhoto = false;
                    break;
                }
            }
        }

        double maxPx = 1.0, maxDR = 0.01;
        qint64 maxBytes = 1;
        int minIso = 0;
        for (int idx : cluster) {
            const auto &im = imgs[idx];
            maxPx = qMax(maxPx, double(im.sig.width) * im.sig.height);
            maxDR = qMax(maxDR, im.sig.dynamicRange);
            maxBytes = qMax(maxBytes, im.sizeBytes);
            if (im.sig.isoSpeed > 0 && (minIso == 0 || im.sig.isoSpeed < minIso)) {
                minIso = im.sig.isoSpeed;
            }
        }

        DuplicateGroup grp;
        if (isSamePhoto) {
            grp.kind = DuplicateKind::SamePhoto;
            grp.title = QObject::tr("Same Photo (%1 copies)").arg(cluster.size());
            grp.detail = QObject::tr("Same photograph (recompressed/recovered) — ranked by resolution, EXIF, file size, name & date");

            // Lexicographical Original Master Cascade comparator: returns true if `a` is a better original than `b`
            auto isBetterOriginal = [&](const ImageClusterCandidate &a, const ImageClusterCandidate &b) -> bool {
                const double pxA = double(a.sig.width) * a.sig.height;
                const double pxB = double(b.sig.width) * b.sig.height;
                const int fmtA = (pxA >= maxPx * 0.90) ? imageFormatMasterTier(QFileInfo(a.path).suffix().toLower()) : 1;
                const int fmtB = (pxB >= maxPx * 0.90) ? imageFormatMasterTier(QFileInfo(b.path).suffix().toLower()) : 1;
                // 1. Master format tier (RAW > Lossless > Lossy at full resolution)
                if (fmtA != fmtB) return fmtA > fmtB;
                // 2. Resolution (outside +-3% tolerance band)
                const double pxMaxPair = qMax(1.0, qMax(pxA, pxB));
                if (qAbs(pxA - pxB) / pxMaxPair > 0.03) return pxA > pxB;
                // 3. Metadata richness (EXIF + GPS + Location/Description)
                if (a.sig.metadataRichness != b.sig.metadataRichness) {
                    return a.sig.metadataRichness > b.sig.metadataRichness;
                }
                // 4. File size (less JPEG compression / more image data, >2% difference)
                const double szMaxPair = double(qMax<qint64>(1, qMax(a.sizeBytes, b.sizeBytes)));
                if (qAbs(double(a.sizeBytes - b.sizeBytes)) / szMaxPair > 0.02) {
                    return a.sizeBytes > b.sizeBytes;
                }
                // 5. Filename authenticity (clean camera/user name > messaging > copy suffix > PhotoRec f123456.jpg)
                const int nameA = imageFilenameAuthenticityScore(a.path);
                const int nameB = imageFilenameAuthenticityScore(b.path);
                if (nameA != nameB) return nameA > nameB;
                // 6. Oldest filesystem timestamp (earlier date wins)
                if (a.sig.oldestEpochSec > 0 && b.sig.oldestEpochSec > 0 && a.sig.oldestEpochSec != b.sig.oldestEpochSec) {
                    return a.sig.oldestEpochSec < b.sig.oldestEpochSec;
                }
                // 7. Deterministic tie-break: shorter path, then alphabetical
                if (a.path.size() != b.path.size()) return a.path.size() < b.path.size();
                return a.path < b.path;
            };

            int bestIdx = 0;
            for (int k = 1; k < cluster.size(); ++k) {
                if (isBetterOriginal(imgs[cluster[k]], imgs[cluster[bestIdx]])) {
                    bestIdx = k;
                }
            }

            for (int k = 0; k < cluster.size(); ++k) {
                const auto &im = imgs[cluster[k]];
                const double mp = (double(im.sig.width) * im.sig.height) / 1000000.0;
                const double resNorm = (double(im.sig.width) * im.sig.height) / maxPx;
                const double sizeNorm = double(im.sizeBytes) / double(maxBytes);
                const int score = qBound(1, qRound(resNorm * 45.0 + sizeNorm * 30.0 + im.sig.metadataRichness * 6.0), 100);

                DuplicateItem item;
                item.path = im.path;
                item.fileName = QFileInfo(im.path).fileName();
                item.sizeBytes = im.sizeBytes;
                item.qualityScore = score;
                QString notes = QStringLiteral("%1×%2 (%3 MP)").arg(im.sig.width).arg(im.sig.height).arg(mp, 0, 'f', 1);
                if (im.sig.hasExif) notes += QStringLiteral(" • EXIF");
                if (im.sig.oldestEpochSec > 0) {
                    notes += QStringLiteral(" • %1").arg(QDateTime::fromSecsSinceEpoch(im.sig.oldestEpochSec).toString(QStringLiteral("yyyy")));
                }
                item.qualitySummary = notes;
                grp.items.append(item);
            }
            grp.items[bestIdx].recommendedKeep = true;
            grp.items[bestIdx].qualitySummary = QObject::tr("★ Original • %1").arg(grp.items[bestIdx].qualitySummary);
        } else {
            grp.kind = DuplicateKind::SimilarImage;
            grp.title = QObject::tr("Similar Shots (%1 shots)").arg(cluster.size());
            grp.detail = QObject::tr("Burst / visual match — ranked by focus, natural color, exposure & EXIF");

            // Stage-2 high-res Green-channel sharpness refinement (runs ONLY on clustered SimilarImage shots)
            QVector<double> refinedSharp(cluster.size(), 0.0);
            double refinedMaxSharp = 1e-6;
            double maxColor = 0.02;
            double minCoolCast = 1.0;
            double minWbBias = 1e9;
            double maxWbBias = -1e9;
            for (int k = 0; k < cluster.size(); ++k) {
                const auto &im = imgs[cluster[k]];
                const double s = cancelFlag.load(std::memory_order_relaxed)
                    ? im.sig.sharpness
                    : measureHighResGreenSharpness(im.path, im.sig.sharpness);
                refinedSharp[k] = s;
                refinedMaxSharp = qMax(refinedMaxSharp, s);
                maxColor = qMax(maxColor, im.sig.colorfulness);
                minCoolCast = qMin(minCoolCast, im.sig.subjectHighlightCoolCast);
                minWbBias = qMin(minWbBias, im.sig.wbTempBias);
                maxWbBias = qMax(maxWbBias, im.sig.wbTempBias);
            }
            const bool hasNotableWbShift = (maxWbBias - minWbBias) >= 9.0;

            int bestIdx = 0;
            double bestScore = -1.0;
            QVector<double> sharpNorms(cluster.size(), 1.0);
            for (int k = 0; k < cluster.size(); ++k) {
                const auto &im = imgs[cluster[k]];
                const double resNorm = (double(im.sig.width) * im.sig.height) / maxPx;
                const double sharpNorm = (refinedMaxSharp > 1e-4) ? (refinedSharp[k] / refinedMaxSharp) : 1.0;
                sharpNorms[k] = sharpNorm;
                const double drNorm = im.sig.dynamicRange / maxDR;
                // Penalize blown highlights (>8% clipped white) and crushed dark shots (>18% clipped black)
                const double hiPen = qMax(0.0, im.sig.clipHighRatio - 0.08) * 2.5;
                const double loPen = qMax(0.0, im.sig.clipLowRatio - 0.18) * 1.8;
                const double exposureNorm = qBound(0.0, 1.0 - hiPen - loPen, 1.0);
                // Color & White-Balance quality: rewards natural color richness over washed-out/blue-cast indoor shots
                const double colorNorm = (maxColor > 0.02) ? (im.sig.colorfulness / maxColor) : 1.0;
                const double coolPen = qBound(0.0, (im.sig.subjectHighlightCoolCast - minCoolCast) * 3.5, 0.35);
                const double colorQuality = qBound(0.0, colorNorm - coolPen, 1.0);
                const double isoBonus = (minIso > 0 && im.sig.isoSpeed > 0)
                    ? qBound(0.0, double(minIso) / double(im.sig.isoSpeed), 1.0) * 3.0
                    : 1.5;
                const double sizeNorm = double(im.sizeBytes) / double(maxBytes);
                const double nameTie = (imageFilenameAuthenticityScore(im.path) + 4) / 6.0; // 0..1

                const double exactScore = resNorm * 20.0
                                        + sharpNorm * 28.0
                                        + colorQuality * 22.0
                                        + exposureNorm * 14.0
                                        + drNorm * 8.0
                                        + (im.sig.metadataRichness / 4.0) * 4.0
                                        + isoBonus
                                        + sizeNorm * 0.7
                                        + nameTie * 0.3;
                const int score = qBound(1, qRound(exactScore), 100);

                DuplicateItem item;
                item.path = im.path;
                item.fileName = QFileInfo(im.path).fileName();
                item.sizeBytes = im.sizeBytes;
                item.qualityScore = score;
                const double mp = (double(im.sig.width) * im.sig.height) / 1000000.0;
                QString notes = QStringLiteral("%1×%2 (%3 MP)").arg(im.sig.width).arg(im.sig.height).arg(mp, 0, 'f', 1);
                if (im.sig.clipHighRatio > 0.18) notes += QObject::tr(" • Overexposed");
                else if (im.sig.clipLowRatio > 0.30) notes += QObject::tr(" • Dark/Underexposed");
                if (hasNotableWbShift) {
                    if (im.sig.wbTempBias <= maxWbBias - 9.0) {
                        notes += QObject::tr(" • Cooler/blue cast");
                    } else if (im.sig.wbTempBias >= minWbBias + 9.0) {
                        notes += QObject::tr(" • Warmer tones");
                    }
                }
                if (im.sig.hasExif) notes += QStringLiteral(" • EXIF");
                item.qualitySummary = notes;
                grp.items.append(item);

                if (exactScore > bestScore + 1e-6) {
                    bestScore = exactScore;
                    bestIdx = k;
                }
            }
            for (int k = 0; k < grp.items.size(); ++k) {
                if (k != bestIdx && refinedMaxSharp > 1e-4 && sharpNorms[k] < 0.65) {
                    grp.items[k].qualitySummary += QObject::tr(" • Softer/Blurry");
                }
            }
            grp.items[bestIdx].recommendedKeep = true;
            grp.items[bestIdx].qualitySummary = QObject::tr("★ Best Shot • %1").arg(grp.items[bestIdx].qualitySummary);
        }

        // Put the recommended keep first inside the group so the user always sees it on the left
        if (grp.items.size() > 1) {
            for (int k = 1; k < grp.items.size(); ++k) {
                if (grp.items[k].recommendedKeep) {
                    grp.items.swapItemsAt(0, k);
                    break;
                }
            }
        }
        out.append(std::move(grp));
    }

    return out;
}

// 64-bit SimHash over normalized alphanumeric tokens for near-duplicate document/text matching
quint64 computeTextSimHash(const QString &text, int *outWordCount = nullptr)
{
    int acc[64] = {0};
    static const QRegularExpression tokenRx(QStringLiteral(R"([a-zA-Z0-9\p{L}]{3,})"));
    auto it = tokenRx.globalMatch(text.toLower());
    int words = 0;
    while (it.hasNext() && words < 4000) {
        const QString tok = it.next().captured(0);
        // FNV-1a 64-bit hash of token
        quint64 h = 14695981039346656037ULL;
        const QByteArray utf8 = tok.toUtf8();
        for (unsigned char c : utf8) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        for (int b = 0; b < 64; ++b) {
            acc[b] += ((h >> b) & 1ULL) ? 1 : -1;
        }
        ++words;
    }
    if (outWordCount) *outWordCount = words;
    quint64 fp = 0;
    for (int b = 0; b < 64; ++b) {
        if (acc[b] > 0) fp |= (1ULL << b);
    }
    return fp;
}

// 64-bit FNV-1a fingerprint over all numeric tokens (dates, invoice IDs, amounts) in document text.
// Prevents templated invoices, receipts, or forms with identical boilerplate from matching as duplicates.
quint64 computeNumericTokensHash(const QString &text, int *outNumCount = nullptr)
{
    static const QRegularExpression numRx(QStringLiteral(R"(\d+)"));
    auto it = numRx.globalMatch(text);
    quint64 h = 14695981039346656037ULL;
    int count = 0;
    while (it.hasNext() && count < 1000) {
        const QByteArray digits = it.next().captured(0).toUtf8();
        for (unsigned char c : digits) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        h ^= 0xFFU;
        h *= 1099511628211ULL;
        ++count;
    }
    if (outNumCount) *outNumCount = count;
    return count > 0 ? h : 0ULL;
}

QString extractDocumentTextSnippet(const QString &path, FileCategory cat, bool *outHasVectorText = nullptr)
{
    if (outHasVectorText) *outHasVectorText = false;
    if (cat == FileCategory::Text) {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            if (outHasVectorText) *outHasVectorText = true;
            return QString::fromUtf8(f.read(65536));
        }
    }
#ifdef HAVE_POPPLER_QT6
    if (cat == FileCategory::Pdf) {
        QMutexLocker lock(&g_popplerMutex);
        auto doc = Poppler::Document::load(path);
        if (doc && !doc->isLocked()) {
            QString combined;
            const int pages = qMin(doc->numPages(), 3);
            for (int p = 0; p < pages; ++p) {
                auto page = doc->page(p);
                if (page) {
                    combined += page->text(QRectF()) + QLatin1Char('\n');
                }
            }
            if (!combined.trimmed().isEmpty() && outHasVectorText) {
                *outHasVectorText = true;
            }
            return combined;
        }
    }
#endif
    return QString();
}

// Peeks inside a ZIP-based container via libarchive to refine Office/EPUB magic type or find root folder name
struct ArchivePeekInfo {
    bool readable = false;
    int entryCount = 0;
    QString commonRootFolder;
    QString refinedOfficeExt; // "docx", "xlsx", "pptx", "odt", "ods", "odp", "epub"
    QString embeddedDocTitle;
};

ArchivePeekInfo peekArchive(const QString &path)
{
    ArchivePeekInfo info;
#ifdef HAVE_LIBARCHIVE
    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    if (archive_read_open_filename(a, QFile::encodeName(path).constData(), 16384) == ARCHIVE_OK) {
        struct archive_entry *entry = nullptr;
        QSet<QString> topRoots;
        bool hasWord = false, hasXl = false, hasPpt = false, hasContentXml = false, hasMimetype = false;
        QString mimetypeVal;
        int hdrStatus = ARCHIVE_OK;

        while (info.entryCount < 500 && (hdrStatus = archive_read_next_header(a, &entry)) == ARCHIVE_OK) {
            const char *rawName = archive_entry_pathname(entry);
            if (!rawName) continue;
            const QString name = QString::fromUtf8(rawName);
            ++info.entryCount;

            const QString clean = name.startsWith(QLatin1String("./")) ? name.mid(2) : name;
            const int slash = clean.indexOf(QLatin1Char('/'));
            if (slash > 0) {
                topRoots.insert(clean.left(slash));
            } else if (!clean.isEmpty()) {
                topRoots.insert(clean);
            }

            if (clean == QLatin1String("word/document.xml")) hasWord = true;
            else if (clean == QLatin1String("xl/workbook.xml")) hasXl = true;
            else if (clean == QLatin1String("ppt/presentation.xml")) hasPpt = true;
            else if (clean == QLatin1String("content.xml")) hasContentXml = true;
            else if (clean == QLatin1String("mimetype")) {
                hasMimetype = true;
                char mbuf[128] = {0};
                const la_ssize_t n = archive_read_data(a, mbuf, sizeof(mbuf) - 1);
                if (n > 0) mimetypeVal = QString::fromUtf8(mbuf, static_cast<int>(n)).trimmed();
            } else if (clean == QLatin1String("docProps/core.xml") || clean == QLatin1String("meta.xml")) {
                QByteArray xmlBuf;
                char chunk[4096];
                la_ssize_t n = 0;
                while ((n = archive_read_data(a, chunk, sizeof(chunk))) > 0 && xmlBuf.size() < 32768) {
                    xmlBuf.append(chunk, static_cast<int>(n));
                }
                static const QRegularExpression titleRx(QStringLiteral(R"(<dc:title[^>]*>([^<]+)</dc:title>)"));
                const auto m = titleRx.match(QString::fromUtf8(xmlBuf));
                if (m.hasMatch()) {
                    info.embeddedDocTitle = m.captured(1).trimmed();
                }
            } else {
                if (archive_read_data_skip(a) == ARCHIVE_FATAL) {
                    hdrStatus = ARCHIVE_FATAL;
                    break;
                }
            }
        }

        // An archive is only readable if header iteration did not fail with a fatal/failed status
        // and either at least one entry was read or libarchive reached clean EOF on a recognized format.
        info.readable = (hdrStatus == ARCHIVE_OK || hdrStatus == ARCHIVE_EOF) &&
                        (info.entryCount > 0 || archive_format(a) != 0);

        if (hasWord) info.refinedOfficeExt = QStringLiteral("docx");
        else if (hasXl) info.refinedOfficeExt = QStringLiteral("xlsx");
        else if (hasPpt) info.refinedOfficeExt = QStringLiteral("pptx");
        else if (hasMimetype && mimetypeVal.contains(QLatin1String("epub"))) info.refinedOfficeExt = QStringLiteral("epub");
        else if (hasMimetype && mimetypeVal.contains(QLatin1String("opendocument.text"))) info.refinedOfficeExt = QStringLiteral("odt");
        else if (hasMimetype && mimetypeVal.contains(QLatin1String("opendocument.spreadsheet"))) info.refinedOfficeExt = QStringLiteral("ods");
        else if (hasMimetype && mimetypeVal.contains(QLatin1String("opendocument.presentation"))) info.refinedOfficeExt = QStringLiteral("odp");
        else if (hasContentXml) info.refinedOfficeExt = QStringLiteral("odt");

        if (info.refinedOfficeExt.isEmpty() && topRoots.size() == 1) {
            const QString sole = *topRoots.begin();
            if (!sole.contains(QLatin1Char('.'))) {
                info.commonRootFolder = sole;
            }
        }
    }
    archive_read_close(a);
    archive_read_free(a);
#else
    Q_UNUSED(path);
#endif
    return info;
}

QString categoryFolderName(FileCategory cat)
{
    switch (cat) {
    case FileCategory::Pdf:     return QStringLiteral("Documents_PDF");
    case FileCategory::Office:  return QStringLiteral("Office_Documents");
    case FileCategory::Image:   return QStringLiteral("Images");
    case FileCategory::Text:    return QStringLiteral("Text_and_Code");
    case FileCategory::Archive: return QStringLiteral("Archives");
    case FileCategory::Media:   return QStringLiteral("Audio_and_Video");
    default:                    return QStringLiteral("Other_Files");
    }
}

QString normalizeMediaStem(const QString &stem)
{
    QString s = stem.toLower();
    // Strip leading track numbers (e.g. "01 - ", "02. ", "12_")
    static const QRegularExpression trackNumRx(QStringLiteral(R"(^\s*\d{1,3}[\s._-]+)"));
    s.remove(trackNumRx);
    static const QRegularExpression noiseRx(QStringLiteral(R"(\b(1080p|720p|480p|4k|2160p|320kbps|256kbps|192kbps|128kbps|flac|mp3|wav|copy|copia|final|v\d+)\b)"));
    s.remove(noiseRx);
    static const QRegularExpression sepRx(QStringLiteral(R"([^a-z0-9\p{L}]+)"));
    s.replace(sepRx, QStringLiteral(" "));
    return s.trimmed();
}

// Builds a strict, type-separated match key ("audio:..." or "video:...") for Stage 3 media deduplication.
// Prevents audio/video cross-matching and eliminates false positives on generic titles/filenames
// (e.g. "Intro", "Track 01", untagged album tracks).
QString buildSafeMediaMatchKey(const QString &filePath, const QString &extLower)
{
    static const QSet<QString> kGenericStems = {
        QStringLiteral("track"), QStringLiteral("traccia"), QStringLiteral("audio"),
        QStringLiteral("recording"), QStringLiteral("voice"), QStringLiteral("untitled"),
        QStringLiteral("unknown"), QStringLiteral("intro"), QStringLiteral("outro"),
        QStringLiteral("interlude"), QStringLiteral("bonus"), QStringLiteral("video"),
        QStringLiteral("clip"), QStringLiteral("screen"), QStringLiteral("camera"),
        QStringLiteral("movie"), QStringLiteral("vid"), QStringLiteral("mov"),
        QStringLiteral("img"), QStringLiteral("dsc"), QStringLiteral("rec")
    };

    const QFileInfo fi(filePath);
    if (studioAudioExts().contains(extLower)) {
        QString artist, title;
        readFastAudioTags(filePath, artist, title);
        const QString normArtist = normalizeMediaStem(artist);
        const QString normTitle = normalizeMediaStem(title);
        // Require BOTH artist and title from embedded tags to avoid merging unrelated tracks
        if (normArtist.length() >= 2 && normTitle.length() >= 3) {
            return QStringLiteral("audio:") + normArtist + QStringLiteral(" - ") + normTitle;
        }
        // Filename fallback ONLY when an explicit "Artist - Title" separator is present
        const QString base = fi.completeBaseName();
        const int sepIdx = base.indexOf(QLatin1String(" - "));
        if (sepIdx > 0) {
            const QString left = normalizeMediaStem(base.left(sepIdx));
            const QString right = normalizeMediaStem(base.mid(sepIdx + 3));
            if (left.length() >= 2 && right.length() >= 3 &&
                !kGenericStems.contains(left) && !kGenericStems.contains(right)) {
                return QStringLiteral("audio:") + left + QStringLiteral(" - ") + right;
            }
        }
        return QString();
    }

    if (studioVideoExts().contains(extLower)) {
        const QString norm = normalizeMediaStem(fi.completeBaseName());
        if (norm.length() >= 6 && !kGenericStems.contains(norm)) {
            return QStringLiteral("video:") + norm;
        }
    }
    return QString();
}

// Verifies via libarchive headers that an extracted sibling directory contains at least the archive's
// file count and >=95% of its uncompressed payload before flagging the archive as redundant.
bool verifyArchiveMatchesExtractedFolder(const QString &archivePath, const QString &dirPath)
{
#ifdef HAVE_LIBARCHIVE
    struct archive *a = archive_read_new();
    if (!a) return false;
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    const QByteArray pathBytes = QFile::encodeName(archivePath);
    if (archive_read_open_filename(a, pathBytes.constData(), 16384) != ARCHIVE_OK) {
        archive_read_free(a);
        return false;
    }

    int archiveFiles = 0;
    qint64 archiveBytes = 0;
    struct archive_entry *entry = nullptr;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        if (archive_entry_filetype(entry) == AE_IFREG) {
            ++archiveFiles;
            const la_int64_t sz = archive_entry_size(entry);
            if (sz > 0) archiveBytes += sz;
        }
        archive_read_data_skip(a);
        if (archiveFiles > 50000) break;
    }
    archive_read_close(a);
    archive_read_free(a);

    if (archiveFiles <= 0) return false;

    int dirFiles = 0;
    qint64 dirBytes = 0;
    QDirIterator it(dirPath, QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++dirFiles;
        dirBytes += it.fileInfo().size();
        if (dirFiles > 50000) break;
    }

    if (dirFiles < archiveFiles) return false;
    if (archiveBytes > 0 && dirBytes < (archiveBytes * 95) / 100) return false;
    return true;
#else
    Q_UNUSED(archivePath);
    Q_UNUSED(dirPath);
    return false;
#endif
}

int mediaFormatQualityScore(const QString &ext, qint64 sizeBytes)
{
    int base = 50;
    if (ext == QLatin1String("flac") || ext == QLatin1String("wav") || ext == QLatin1String("alac")) base = 95;
    else if (ext == QLatin1String("mkv") || ext == QLatin1String("mov")) base = 85;
    else if (ext == QLatin1String("mp4") || ext == QLatin1String("webm") || ext == QLatin1String("opus")) base = 78;
    else if (ext == QLatin1String("m4a") || ext == QLatin1String("ogg")) base = 70;
    else if (ext == QLatin1String("mp3") || ext == QLatin1String("avi")) base = 60;
    // Slightly favor larger bitrate file when comparing identical formats
    const int sizeBonus = static_cast<int>(qMin<qint64>(10, sizeBytes / (2 * 1024 * 1024)));
    return qBound(0, base + sizeBonus, 100);
}

QString uniqueDestinationPath(const QString &desiredPath,
                              QSet<QString> &reservedPaths,
                              const QString &selfSourcePath = QString())
{
    auto pathOccupied = [](const QString &p) {
        const QFileInfo pfi(p);
        return pfi.exists() || pfi.isSymLink();
    };
    const bool existsOnDisk = pathOccupied(desiredPath);
    const bool isSelfCaseRename = existsOnDisk && !selfSourcePath.isEmpty() &&
        QDir::cleanPath(desiredPath) != QDir::cleanPath(selfSourcePath) &&
        (QFileInfo(desiredPath) == QFileInfo(selfSourcePath));
    if ((!existsOnDisk || isSelfCaseRename) && !reservedPaths.contains(desiredPath)) {
        reservedPaths.insert(desiredPath);
        return desiredPath;
    }
    const QFileInfo fi(desiredPath);
    const QString dir = fi.absolutePath();
    const QString stem = fi.completeBaseName();
    const QString ext = fi.suffix();
    for (int i = 1; i < 10000; ++i) {
        const QString candidate = ext.isEmpty()
            ? QStringLiteral("%1/%2_%3").arg(dir, stem).arg(i, 2, 10, QLatin1Char('0'))
            : QStringLiteral("%1/%2_%3.%4").arg(dir, stem).arg(i, 2, 10, QLatin1Char('0')).arg(ext);
        if (!pathOccupied(candidate) && !reservedPaths.contains(candidate)) {
            reservedPaths.insert(candidate);
            return candidate;
        }
    }
    return desiredPath;
}

} // namespace

QString FolderStudioEngine::formatBytes(qint64 bytes)
{
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024) return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    return QStringLiteral("%1 GB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString FolderStudioEngine::sanitizeFilenameStem(const QString &raw)
{
    QString s = raw.trimmed();
    static const QRegularExpression badChars(QStringLiteral(R"([\\/:*?"<>|\r\n\t]+)"));
    s.replace(badChars, QStringLiteral("_"));
    static const QRegularExpression multiSpace(QStringLiteral(R"(\s+)"));
    s.replace(multiSpace, QStringLiteral("_"));
    static const QRegularExpression multiUnder(QStringLiteral(R"(_{2,})"));
    s.replace(multiUnder, QStringLiteral("_"));
    while (s.startsWith(QLatin1Char('_')) || s.startsWith(QLatin1Char('.'))) s.remove(0, 1);
    while (s.endsWith(QLatin1Char('_')) || s.endsWith(QLatin1Char('.'))) s.chop(1);
    if (s.length() > 64) s = s.left(64).trimmed();
    return s;
}

void FolderStudioEngine::extractInternalMetadata(const QString &filePath,
                                                 QString &outTitle,
                                                 QDateTime &outDate,
                                                 QString *outCamera)
{
    outTitle.clear();
    outDate = QDateTime();
    if (outCamera) outCamera->clear();

    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) return;
    const FileCategory cat = PluginManager::categorizeFile(filePath);

    // 1. Images: EXIF capture date + camera model
    if (cat == FileCategory::Image) {
        const ExifData exif = ExifParser::parseFile(filePath);
        if (exif.hasExif) {
            if (!exif.dateTimeOriginal.isEmpty()) {
                QDateTime dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
                if (!dt.isValid()) {
                    dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                }
                if (dt.isValid()) outDate = dt;
            }
            if (!exif.model.isEmpty()) {
                const QString cam = sanitizeFilenameStem(exif.model);
                if (outCamera) {
                    *outCamera = cam;
                } else {
                    outTitle = cam;
                }
            }
        }
        return;
    }

    // 2. PDF: Poppler metadata title/creationDate or first clean heading line of page 1
#ifdef HAVE_POPPLER_QT6
    if (cat == FileCategory::Pdf) {
        QMutexLocker lock(&g_popplerMutex);
        auto doc = Poppler::Document::load(filePath);
        if (doc && !doc->isLocked()) {
            const QString metaTitle = doc->info(QStringLiteral("Title")).trimmed();
            if (metaTitle.length() >= 3 && metaTitle.length() <= 80 && !metaTitle.startsWith(QLatin1String("Microsoft Word"))) {
                outTitle = sanitizeFilenameStem(metaTitle);
            }
            const QDateTime cDate = doc->date(QStringLiteral("CreationDate"));
            if (cDate.isValid()) outDate = cDate;

            if (outTitle.isEmpty() && doc->numPages() > 0) {
                auto page = doc->page(0);
                if (page) {
                    const QStringList lines = page->text(QRectF()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                    for (const QString &line : lines) {
                        const QString t = line.trimmed();
                        if (t.length() >= 4 && t.length() <= 72) {
                            outTitle = sanitizeFilenameStem(t);
                            break;
                        }
                    }
                }
            }
        }
        return;
    }
#endif

    // 3. Archives & Office ZIP containers (docx/xlsx/pptx/odt/epub)
    if (cat == FileCategory::Archive || cat == FileCategory::Office) {
        const ArchivePeekInfo peek = peekArchive(filePath);
        if (!peek.embeddedDocTitle.isEmpty()) {
            outTitle = sanitizeFilenameStem(peek.embeddedDocTitle);
        } else if (!peek.commonRootFolder.isEmpty()) {
            outTitle = sanitizeFilenameStem(peek.commonRootFolder);
        }
        return;
    }

    // 4. Text / Markdown / Code: extract first heading or descriptive line
    if (cat == FileCategory::Text) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QTextStream in(&f);
            for (int i = 0; i < 12 && !in.atEnd(); ++i) {
                QString line = in.readLine(140).trimmed();
                if (line.startsWith(QLatin1String("#!")) || line.isEmpty()) continue;
                while (line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char('/')) || line.startsWith(QLatin1Char('*'))) {
                    line.remove(0, 1);
                }
                line = line.trimmed();
                if (line.length() >= 4) {
                    outTitle = sanitizeFilenameStem(line);
                    break;
                }
            }
        }
        return;
    }

    // 5. Audio & Video: embedded title and release/creation date
    if (cat == FileCategory::Media) {
        const QString extLower = fi.suffix().toLower();
        if (studioAudioExts().contains(extLower)) {
            FastAudioMeta am;
            readFastAudioMetadata(filePath, am);
            if (!am.title.isEmpty()) {
                outTitle = sanitizeFilenameStem(am.title);
            }
            if (!am.year.isEmpty()) {
                bool ok = false;
                const int yr = am.year.toInt(&ok);
                if (ok && yr >= 1900 && yr <= 2099) {
                    outDate = QDateTime(QDate(yr, 1, 1), QTime(0, 0));
                }
            }
        } else if (studioVideoExts().contains(extLower)) {
            FastVideoMeta vm;
            readFastVideoMetadata(filePath, vm);
            if (!vm.title.isEmpty()) {
                outTitle = sanitizeFilenameStem(vm.title);
            }
            if (vm.creationDateTime.isValid()) {
                outDate = vm.creationDateTime;
            } else if (!vm.year.isEmpty()) {
                bool ok = false;
                const int yr = vm.year.toInt(&ok);
                if (ok && yr >= 1900 && yr <= 2099) {
                    outDate = QDateTime(QDate(yr, 1, 1), QTime(0, 0));
                }
            }
        }
        return;
    }
}

QList<DuplicateGroup> FolderStudioEngine::scanDuplicates(const QString &rootFolder,
                                                         bool recursive,
                                                         bool includeExact,
                                                         bool includeDocuments,
                                                         bool includeMedia,
                                                         bool includeImages,
                                                         bool includeArchiveFolders,
                                                         int imageSimilarityPercent,
                                                         const std::atomic<bool> &cancelFlag,
                                                         const ProgressCallback &progress)
{
    QList<DuplicateGroup> groups;
    ThrottledProgress throttled(progress, 80);
    throttled.report(0, 1, QObject::tr("Collecting user files..."), true);

    const QStringList rawFiles = collectFiles(rootFolder, recursive, cancelFlag);
    if (rawFiles.isEmpty() || cancelFlag.load(std::memory_order_relaxed)) {
        return groups;
    }

    // Single-pass classification: keep only genuine user files (photos, documents, audio/video, archives).
    // Icons (.svg/.ico/.icns), source code, system/DB/binary files are skipped immediately.
    struct ClassifiedFile {
        QString path;
        FileCategory category = FileCategory::Unknown;
        qint64 sizeBytes = 0;
        QString extLower;
    };
    QVector<ClassifiedFile> classifiedRaw(rawFiles.size());
    parallelForIndices(rawFiles.size(), cancelFlag, [&](int i) {
        const QString &p = rawFiles[i];
        const QFileInfo fi(p);
        const QString ext = fi.suffix().toLower();
        FileCategory cat = ext.isEmpty() ? classifyExtensionlessByMagic(p) : classifyUserExtension(ext);
        if (cat != FileCategory::Unknown) {
            classifiedRaw[i] = {p, cat, fi.size(), ext};
        }
    });
    if (cancelFlag.load(std::memory_order_relaxed)) {
        return groups;
    }

    QVector<ClassifiedFile> userFiles;
    userFiles.reserve(rawFiles.size());
    for (ClassifiedFile &cf : classifiedRaw) {
        if (cf.category != FileCategory::Unknown) {
            userFiles.append(std::move(cf));
        }
    }
    if (userFiles.isEmpty()) {
        return groups;
    }

    const int totalFiles = userFiles.size();
    QSet<QString> alreadyGroupedExact;

    // -------------------------------------------------------------------------
    // STAGE 1: Exact Bit-for-Bit Duplicates (User Files Only)
    // -------------------------------------------------------------------------
    if (includeExact) {
        throttled.report(0, totalFiles, QObject::tr("Grouping files by exact size..."), true);
        QHash<qint64, QVector<int>> bySize;
        for (int i = 0; i < userFiles.size(); ++i) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            const qint64 sz = userFiles[i].sizeBytes;
            if (sz > 0) {
                bySize[sz].append(i);
            }
        }

        // Narrow down with 8KB head+tail hash across worker threads before full/sampled SHA-256
        struct SizeCandidate {
            QString path;
            qint64 size = 0;
        };
        QList<SizeCandidate> partialCandidates;
        for (auto it = bySize.constBegin(); it != bySize.constEnd(); ++it) {
            if (it.value().size() < 2) continue;
            for (int idx : it.value()) {
                partialCandidates.append({userFiles[idx].path, it.key()});
            }
        }

        QVector<QByteArray> partialHashes(partialCandidates.size());
        parallelForIndices(partialCandidates.size(), cancelFlag, [&](int i) {
            partialHashes[i] = computePartialHash(partialCandidates[i].path, partialCandidates[i].size);
        });
        if (cancelFlag.load(std::memory_order_relaxed)) return groups;

        QHash<QByteArray, QList<SizeCandidate>> byPartial;
        for (int i = 0; i < partialCandidates.size(); ++i) {
            if (!partialHashes[i].isEmpty()) {
                // Include file size in key so partial hashes from different sizes never collide
                QByteArray key = QByteArray::number(partialCandidates[i].size) + ':' + partialHashes[i];
                byPartial[key].append(partialCandidates[i]);
            }
        }

        QList<SizeCandidate> fullCandidates;
        for (auto pit = byPartial.constBegin(); pit != byPartial.constEnd(); ++pit) {
            if (pit.value().size() >= 2) {
                fullCandidates.append(pit.value());
            }
        }

        QVector<QByteArray> fullHashes(fullCandidates.size());
        std::atomic<int> hashedCount{0};
        const int totalToHash = qMax(1, fullCandidates.size());
        parallelForIndices(fullCandidates.size(), cancelFlag, [&](int i) {
            fullHashes[i] = computeFullHash(fullCandidates[i].path, fullCandidates[i].size, cancelFlag);
            const int done = hashedCount.fetch_add(1, std::memory_order_relaxed) + 1;
            throttled.report(done, totalToHash, QObject::tr("Hashing exact duplicates (%1/%2)...").arg(done).arg(totalToHash));
        });
        if (cancelFlag.load(std::memory_order_relaxed)) return groups;

        QHash<QByteArray, QStringList> byFullHash;
        for (int i = 0; i < fullCandidates.size(); ++i) {
            if (!fullHashes[i].isEmpty()) {
                byFullHash[fullHashes[i]].append(fullCandidates[i].path);
            }
        }

        for (auto it = byFullHash.constBegin(); it != byFullHash.constEnd(); ++it) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            if (it.value().size() < 2) continue;
            DuplicateGroup grp;
            grp.kind = DuplicateKind::Exact;
            const qint64 sz = QFileInfo(it.value().first()).size();
            grp.title = QObject::tr("Exact Duplicate (%1 files • %2 each)").arg(it.value().size()).arg(formatBytes(sz));
            grp.detail = QObject::tr("100% identical binary content (SHA-256 verified)");

            // Prefer the oldest file (earliest creation time) with a clean path (not copy/backup)
            QVector<QDateTime> createdTimes;
            createdTimes.reserve(it.value().size());
            QDateTime earliestTime;
            for (int i = 0; i < it.value().size(); ++i) {
                const QFileInfo fi(it.value().at(i));
                QDateTime ct = fi.birthTime().isValid() ? fi.birthTime() : fi.lastModified();
                createdTimes.append(ct);
                if (ct.isValid() && (!earliestTime.isValid() || ct < earliestTime)) {
                    earliestTime = ct;
                }
            }

            int bestIdx = 0;
            int bestScore = -1;
            for (int i = 0; i < it.value().size(); ++i) {
                const QString &p = it.value().at(i);
                alreadyGroupedExact.insert(p);
                const QFileInfo fi(p);
                const QDateTime &ct = createdTimes.at(i);
                const QString dateStr = ct.isValid() ? ct.toString(QStringLiteral("yyyy-MM-dd HH:mm")) : QString();

                int score = 80;
                if (fi.fileName().contains(QLatin1String("copy"), Qt::CaseInsensitive) ||
                    fi.fileName().contains(QLatin1String("copia"), Qt::CaseInsensitive)) {
                    score -= 25;
                }
                if (ct.isValid() && earliestTime.isValid() && ct == earliestTime) {
                    // Reward earliest creation timestamp as the likely original file
                    score += 20;
                }
                score -= qMin(25, p.length() / 10);

                DuplicateItem item;
                item.path = p;
                item.fileName = fi.fileName();
                item.sizeBytes = sz;
                item.qualityScore = qBound(10, score, 100);
                item.qualitySummary = dateStr.isEmpty()
                    ? QObject::tr("Exact copy")
                    : QObject::tr("Created %1").arg(dateStr);
                grp.items.append(item);
                if (score > bestScore) {
                    bestScore = score;
                    bestIdx = i;
                }
            }
            grp.items[bestIdx].recommendedKeep = true;
            const QDateTime &bestCt = createdTimes.at(bestIdx);
            grp.items[bestIdx].qualitySummary = bestCt.isValid()
                ? QObject::tr("★ Original (Created %1)").arg(bestCt.toString(QStringLiteral("yyyy-MM-dd HH:mm")))
                : QObject::tr("★ Recommended Keep");
            groups.append(grp);
        }
    }

    // -------------------------------------------------------------------------
    // STAGE 2: Document & Text Equivalents (PDF / User Text via SimHash)
    // -------------------------------------------------------------------------
    if (includeDocuments && !cancelFlag.load(std::memory_order_relaxed)) {
        throttled.report(0, totalFiles, QObject::tr("Analyzing document & text similarity..."), true);
        struct DocEntry {
            QString path;
            FileCategory cat;
            quint64 simhash = 0;
            quint64 numericHash = 0;
            int wordCount = 0;
            bool hasVectorText = false;
            qint64 sizeBytes = 0;
        };
        QVector<int> docIndices;
        for (int i = 0; i < userFiles.size(); ++i) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            const ClassifiedFile &cf = userFiles[i];
            if (alreadyGroupedExact.contains(cf.path)) continue;
            if (cf.category == FileCategory::Pdf || cf.category == FileCategory::Text) {
                docIndices.append(i);
            }
        }

        QVector<DocEntry> docRaw(docIndices.size());
        std::atomic<int> docDone{0};
        parallelForIndices(docIndices.size(), cancelFlag, [&](int i) {
            const ClassifiedFile &cf = userFiles[docIndices[i]];
            bool hasVec = false;
            const QString txt = extractDocumentTextSnippet(cf.path, cf.category, &hasVec);
            int wc = 0;
            const quint64 sh = computeTextSimHash(txt, &wc);
            const quint64 nh = computeNumericTokensHash(txt);
            if (wc >= 20) {
                docRaw[i] = {cf.path, cf.category, sh, nh, wc, hasVec, cf.sizeBytes};
            }
            const int done = docDone.fetch_add(1, std::memory_order_relaxed) + 1;
            throttled.report(done, docIndices.size(), QObject::tr("Analyzing documents (%1/%2)...").arg(done).arg(docIndices.size()));
        });
        if (cancelFlag.load(std::memory_order_relaxed)) return groups;

        QList<DocEntry> docs;
        for (const DocEntry &d : docRaw) {
            if (d.wordCount >= 20) docs.append(d);
        }

        QVector<bool> visited(docs.size(), false);
        for (int i = 0; i < docs.size(); ++i) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            if (visited[i]) continue;
            QList<int> cluster;
            cluster.append(i);
            for (int j = i + 1; j < docs.size(); ++j) {
                if (visited[j]) continue;
                if (hammingDistance64(docs[i].simhash, docs[j].simhash) <= 2 &&
                    docs[i].numericHash == docs[j].numericHash) {
                    visited[j] = true;
                    cluster.append(j);
                }
            }
            if (cluster.size() >= 2) {
                visited[i] = true;
                DuplicateGroup grp;
                grp.kind = DuplicateKind::DocumentText;
                grp.title = QObject::tr("Equivalent Documents (%1 files)").arg(cluster.size());
                grp.detail = QObject::tr("Same internal text content across different filenames or formats");

                int bestIdx = 0;
                int bestScore = -1;
                for (int k = 0; k < cluster.size(); ++k) {
                    const DocEntry &d = docs[cluster[k]];
                    const QFileInfo fi(d.path);
                    int score = 60 + (d.cat == FileCategory::Pdf ? 15 : 0) + (d.hasVectorText ? 15 : 0);
                    score += qMin(10, d.wordCount / 100);
                    DuplicateItem item;
                    item.path = d.path;
                    item.fileName = fi.fileName();
                    item.sizeBytes = d.sizeBytes;
                    item.qualityScore = qBound(0, score, 100);
                    item.qualitySummary = QStringLiteral("%1 • %2 words")
                        .arg(fi.suffix().toUpper())
                        .arg(d.wordCount);
                    grp.items.append(item);
                    if (score > bestScore) {
                        bestScore = score;
                        bestIdx = k;
                    }
                }
                grp.items[bestIdx].recommendedKeep = true;
                grp.items[bestIdx].qualitySummary = QObject::tr("★ Best (%1)").arg(grp.items[bestIdx].qualitySummary);
                groups.append(grp);
            }
        }
    }

    // -------------------------------------------------------------------------
    // STAGE 3: Audio & Video Equivalents Across Formats/Bitrates (Zero ffprobe!)
    // -------------------------------------------------------------------------
    if (includeMedia && !cancelFlag.load(std::memory_order_relaxed)) {
        throttled.report(0, totalFiles, QObject::tr("Checking audio & video equivalents..."), true);
        QVector<int> mediaIndices;
        for (int i = 0; i < userFiles.size(); ++i) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            const ClassifiedFile &cf = userFiles[i];
            if (alreadyGroupedExact.contains(cf.path)) continue;
            if (cf.category == FileCategory::Media) {
                mediaIndices.append(i);
            }
        }

        // Compute strict, type-separated match keys in parallel using fast pure-C++ 16 KB audio tag peek
        QVector<QString> matchKeys(mediaIndices.size());
        std::atomic<int> mediaDone{0};
        parallelForIndices(mediaIndices.size(), cancelFlag, [&](int i) {
            const ClassifiedFile &cf = userFiles[mediaIndices[i]];
            matchKeys[i] = buildSafeMediaMatchKey(cf.path, cf.extLower);
            const int done = mediaDone.fetch_add(1, std::memory_order_relaxed) + 1;
            throttled.report(done, mediaIndices.size(), QObject::tr("Checking audio & video (%1/%2)...").arg(done).arg(mediaIndices.size()));
        });
        if (cancelFlag.load(std::memory_order_relaxed)) return groups;

        QHash<QString, QVector<int>> mediaByStem;
        for (int i = 0; i < mediaIndices.size(); ++i) {
            if (!matchKeys[i].isEmpty()) {
                mediaByStem[matchKeys[i]].append(mediaIndices[i]);
            }
        }

        for (auto it = mediaByStem.constBegin(); it != mediaByStem.constEnd(); ++it) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            if (it.value().size() < 2) continue;
            DuplicateGroup grp;
            grp.kind = DuplicateKind::AudioVideo;
            QString displayKey = it.key();
            if (displayKey.startsWith(QLatin1String("audio:"))) displayKey = displayKey.mid(6);
            else if (displayKey.startsWith(QLatin1String("video:"))) displayKey = displayKey.mid(6);
            grp.title = QObject::tr("Media Equivalents: %1 (%2 files)").arg(displayKey).arg(it.value().size());
            grp.detail = QObject::tr("Same track/video in multiple formats or bitrates");

            int bestIdx = 0;
            int bestScore = -1;
            for (int i = 0; i < it.value().size(); ++i) {
                const ClassifiedFile &cf = userFiles[it.value().at(i)];
                const QFileInfo fi(cf.path);
                const int score = mediaFormatQualityScore(cf.extLower, cf.sizeBytes);
                DuplicateItem item;
                item.path = fi.absoluteFilePath();
                item.fileName = fi.fileName();
                item.sizeBytes = cf.sizeBytes;
                item.qualityScore = score;
                item.qualitySummary = QStringLiteral("%1 • %2").arg(cf.extLower.toUpper(), formatBytes(cf.sizeBytes));
                grp.items.append(item);
                if (score > bestScore) {
                    bestScore = score;
                    bestIdx = i;
                }
            }
            grp.items[bestIdx].recommendedKeep = true;
            grp.items[bestIdx].qualitySummary = QObject::tr("★ Highest Quality (%1)").arg(grp.items[bestIdx].qualitySummary);
            groups.append(grp);
        }
    }

    // -------------------------------------------------------------------------
    // STAGE 4: Redundant Archives Next to Extracted Folders
    // -------------------------------------------------------------------------
    if (includeArchiveFolders && !cancelFlag.load(std::memory_order_relaxed)) {
        for (const ClassifiedFile &cf : userFiles) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            if (cf.category != FileCategory::Archive) continue;
            const QFileInfo fi(cf.path);
            QString stem = fi.fileName();
            static const QStringList arcExts = {
                ".tar.gz", ".tar.xz", ".tar.zst", ".tar.bz2",
                ".tgz", ".tbz2", ".txz", ".zip", ".7z", ".tar", ".rar"
            };
            for (const QString &e : arcExts) {
                if (stem.endsWith(e, Qt::CaseInsensitive)) {
                    stem.chop(e.length());
                    break;
                }
            }
            const QString siblingDir = fi.absolutePath() + QLatin1Char('/') + stem;
            if (!stem.isEmpty() && QDir(siblingDir).exists() &&
                verifyArchiveMatchesExtractedFolder(cf.path, siblingDir)) {
                DuplicateGroup grp;
                grp.kind = DuplicateKind::ArchiveFolder;
                grp.title = QObject::tr("Archive Already Extracted: %1").arg(fi.fileName());
                grp.detail = QObject::tr("Both the compressed archive and its extracted folder exist side by side");

                DuplicateItem dirItem;
                dirItem.path = siblingDir;
                dirItem.fileName = stem + QLatin1Char('/');
                dirItem.sizeBytes = 0;
                dirItem.qualityScore = 90;
                dirItem.recommendedKeep = true;
                dirItem.qualitySummary = QObject::tr("★ Extracted Folder (ready to use)");

                DuplicateItem arcItem;
                arcItem.path = cf.path;
                arcItem.fileName = fi.fileName();
                arcItem.sizeBytes = cf.sizeBytes;
                arcItem.qualityScore = 70;
                arcItem.recommendedKeep = false;
                arcItem.qualitySummary = QObject::tr("Compressed Archive • %1").arg(formatBytes(cf.sizeBytes));

                grp.items << dirItem << arcItem;
                groups.append(grp);
            }
        }
    }

    // -------------------------------------------------------------------------
    // STAGE 5: Visually Similar Images + Best-Shot Sharpness/Resolution Scorer
    // -------------------------------------------------------------------------
    if (includeImages && !cancelFlag.load(std::memory_order_relaxed)) {
        QVector<int> imgIndices;
        for (int i = 0; i < userFiles.size(); ++i) {
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;
            const ClassifiedFile &cf = userFiles[i];
            if (alreadyGroupedExact.contains(cf.path)) continue;
            if (cf.category == FileCategory::Image) {
                imgIndices.append(i);
            }
        }

        if (imgIndices.size() >= 2) {
            QVector<ImageClusterCandidate> imgRaw(imgIndices.size());
            std::atomic<int> imgDone{0};
            parallelForIndices(imgIndices.size(), cancelFlag, [&](int i) {
                const ClassifiedFile &cf = userFiles[imgIndices[i]];
                const ImageSignature s = analyzeImage(cf.path);
                if (s.valid) {
                    imgRaw[i] = {cf.path, s, cf.sizeBytes};
                }
                const int done = imgDone.fetch_add(1, std::memory_order_relaxed) + 1;
                throttled.report(done, imgIndices.size(), QObject::tr("Computing visual fingerprints (%1/%2)...").arg(done).arg(imgIndices.size()));
            });
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;

            QList<ImageClusterCandidate> imgs;
            imgs.reserve(imgIndices.size());
            for (const ImageClusterCandidate &im : imgRaw) {
                if (im.sig.valid) imgs.append(im);
            }
            groups.append(buildImageDuplicateGroups(imgs, imageSimilarityPercent, cancelFlag));
        }
    }

    return groups;
}

QList<RecoveryItem> FolderStudioEngine::scanRecovery(const QString &rootFolder,
                                                     bool recursive,
                                                     int junkMaxKb,
                                                     const std::atomic<bool> &cancelFlag,
                                                     const ProgressCallback &progress)
{
    Q_UNUSED(junkMaxKb);
    QList<RecoveryItem> results;
    ThrottledProgress throttled(progress, 80);

    const QStringList files = collectFiles(rootFolder, recursive, cancelFlag);
    if (files.isEmpty() || cancelFlag.load(std::memory_order_relaxed)) {
        return results;
    }

    // Strict OS temp-junk allowlist (never includes generic .ini, .db, icons, or small images)
    static const QSet<QString> strictTempExts = {
        QStringLiteral("thm"), QStringLiteral("tmp"), QStringLiteral("bak")
    };
    static const QSet<QString> strictTempNames = {
        QStringLiteral("thumbs.db"), QStringLiteral("desktop.ini"), QStringLiteral(".ds_store")
    };
    // Unambiguous binary user formats eligible for extension repair
    static const QSet<QString> repairableBinaryExts = {
        QStringLiteral("jpg"), QStringLiteral("png"), QStringLiteral("webp"), QStringLiteral("gif"),
        QStringLiteral("bmp"), QStringLiteral("tif"), QStringLiteral("avif"), QStringLiteral("heic"),
        QStringLiteral("pdf"), QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("wav"),
        QStringLiteral("ogg"), QStringLiteral("m4a"), QStringLiteral("mp4"), QStringLiteral("mkv"),
        QStringLiteral("avi"), QStringLiteral("mov"), QStringLiteral("webm"),
        QStringLiteral("zip"), QStringLiteral("7z"), QStringLiteral("rar"), QStringLiteral("gz"),
        QStringLiteral("xz"), QStringLiteral("bz2"), QStringLiteral("zst"),
        QStringLiteral("docx"), QStringLiteral("xlsx"), QStringLiteral("pptx"),
        QStringLiteral("odt"), QStringLiteral("ods"), QStringLiteral("odp"), QStringLiteral("epub")
    };
    static const QSet<QString> zipContainerExts = {
        QStringLiteral("zip"),
        QStringLiteral("docx"), QStringLiteral("docm"), QStringLiteral("dotx"), QStringLiteral("dotm"),
        QStringLiteral("xlsx"), QStringLiteral("xlsm"), QStringLiteral("xltx"), QStringLiteral("xltm"), QStringLiteral("xlam"),
        QStringLiteral("pptx"), QStringLiteral("pptm"), QStringLiteral("potx"), QStringLiteral("potm"),
        QStringLiteral("ppsx"), QStringLiteral("ppsm"), QStringLiteral("ppam"),
        QStringLiteral("odt"), QStringLiteral("ott"),
        QStringLiteral("ods"), QStringLiteral("ots"),
        QStringLiteral("odp"), QStringLiteral("otp"),
        QStringLiteral("odg"), QStringLiteral("otg"),
        QStringLiteral("epub")
    };

    QVector<RecoveryItem> out(files.size());
    QVector<bool> validMask(files.size(), false);
    std::atomic<int> inspectedCount{0};

    parallelForIndices(files.size(), cancelFlag, [&](int i) {
        thread_local QMimeDatabase mimeDb;

        const QString &path = files[i];
        const QFileInfo fi(path);
        const QString fileNameLower = fi.fileName().toLower();
        const QString curExt = fi.suffix().toLower();

        auto reportTick = [&]() {
            const int done = inspectedCount.fetch_add(1, std::memory_order_relaxed) + 1;
            throttled.report(done, files.size(), QObject::tr("Verifying user files (%1/%2)...").arg(done).arg(files.size()));
        };

        // 1. Check unmistakable OS temp junk first
        if (strictTempNames.contains(fileNameLower) || strictTempExts.contains(curExt)) {
            RecoveryItem rec;
            rec.path = path;
            rec.sizeBytes = fi.size();
            rec.status = RecoveryStatus::Junk;
            rec.reason = QObject::tr("Temporary / OS cache file");
            rec.suggestedName = fi.fileName();
            out[i] = std::move(rec);
            validMask[i] = true;
            reportTick();
            return;
        }

        // 2. Ignore known non-user/specialized container extensions (icons, packages, disk images, comic archives),
        //    but allow magic-byte fallback on unknown/malformed extensions (e.g. .jpg1, .jpg2, ".jpg extra")
        //    so genuinely valid user files with broken extensions are detected as WrongExtension.
        static const QSet<QString> knownNonUserOrSpecializedExts = {
            // Vector/icon formats (svgz has gzip magic)
            QStringLiteral("svg"), QStringLiteral("svgz"), QStringLiteral("ico"),
            QStringLiteral("icns"), QStringLiteral("cur"),
            // ZIP/RAR/7z/TAR-based app packages & comic/design containers
            QStringLiteral("apk"), QStringLiteral("jar"), QStringLiteral("war"), QStringLiteral("ear"),
            QStringLiteral("xpi"), QStringLiteral("whl"), QStringLiteral("crx"), QStringLiteral("vsix"),
            QStringLiteral("nupkg"), QStringLiteral("ipa"), QStringLiteral("aar"), QStringLiteral("egg"),
            QStringLiteral("cbz"), QStringLiteral("cbr"), QStringLiteral("cb7"), QStringLiteral("cbt"),
            QStringLiteral("cba"), QStringLiteral("kra"), QStringLiteral("ora"), QStringLiteral("kmz"),
            QStringLiteral("3mf"), QStringLiteral("ggb"), QStringLiteral("sketch"), QStringLiteral("xcf"),
            QStringLiteral("ai"), QStringLiteral("eps"), QStringLiteral("pages"), QStringLiteral("numbers"),
            QStringLiteral("key"),
            // Disk images & executables/installers
            QStringLiteral("iso"), QStringLiteral("dmg"), QStringLiteral("img"), QStringLiteral("vhd"),
            QStringLiteral("vdi"), QStringLiteral("vmdk"), QStringLiteral("qcow2"),
            QStringLiteral("appimage"), QStringLiteral("deb"), QStringLiteral("rpm"),
            QStringLiteral("flatpak"), QStringLiteral("flatpakref"), QStringLiteral("snap"),
            QStringLiteral("exe"), QStringLiteral("msi"), QStringLiteral("dll"), QStringLiteral("so"),
            QStringLiteral("dylib"), QStringLiteral("bin"), QStringLiteral("run"), QStringLiteral("pkg")
        };

        FileCategory userCat = curExt.isEmpty()
            ? classifyExtensionlessByMagic(path)
            : classifyUserExtension(curExt);
        if (userCat == FileCategory::Unknown && !curExt.isEmpty() && !knownNonUserOrSpecializedExts.contains(curExt)) {
            userCat = classifyExtensionlessByMagic(path);
        }
        if (userCat == FileCategory::Unknown) {
            reportTick();
            return;
        }

        RecoveryItem rec;
        rec.path = path;
        rec.sizeBytes = fi.size();
        rec.suggestedName = fi.fileName();

        auto finishItem = [&]() {
            out[i] = std::move(rec);
            validMask[i] = true;
            reportTick();
        };

        // 2b. Flag 0-byte user files as Junk before magic-byte inspection
        if (rec.sizeBytes == 0) {
            rec.status = RecoveryStatus::Junk;
            rec.reason = QObject::tr("Empty (0-byte) file");
            finishItem();
            return;
        }

        // 3. True Magic-Byte Content Detection
        const QMimeType contentMime = mimeDb.mimeTypeForFile(path, QMimeDatabase::MatchContent);
        rec.detectedMime = contentMime.name();
        rec.detectedExt = contentMime.preferredSuffix().toLower();

        const bool mimeIsGenericOrUnknown =
            rec.detectedMime.isEmpty() ||
            rec.detectedMime == QLatin1String("application/octet-stream") ||
            rec.detectedMime == QLatin1String("application/x-zerosize");
        const bool mimeIsArchive =
            rec.detectedMime == QLatin1String("application/zip") ||
            rec.detectedMime == QLatin1String("application/x-7z-compressed") ||
            rec.detectedMime == QLatin1String("application/x-tar") ||
            rec.detectedMime == QLatin1String("application/x-compressed-tar") ||
            rec.detectedMime == QLatin1String("application/x-bzip-compressed-tar") ||
            rec.detectedMime == QLatin1String("application/x-xz-compressed-tar");

        // Refine ZIP magic into real Office/EPUB container + check archive integrity
        // Only run archive integrity checks if the real magic bytes are an archive or unknown/generic
        // (so a healthy JPEG/PDF/MP3 with a wrong .zip/.docx extension falls through to WrongExtension).
        if (mimeIsArchive ||
            (mimeIsGenericOrUnknown &&
             (zipContainerExts.contains(curExt) || curExt == QLatin1String("7z") || curExt == QLatin1String("tar")))) {
            const ArchivePeekInfo peek = peekArchive(path);
            if (!peek.readable) {
                rec.status = RecoveryStatus::Corrupt;
                rec.reason = QObject::tr("Corrupt or truncated archive header");
                finishItem();
                return;
            }
            if (!peek.refinedOfficeExt.isEmpty()) {
                rec.detectedExt = peek.refinedOfficeExt;
            }
        }

        // 4. Integrity verification by real content type (never flags valid small images or camera RAWs as corrupt!)
        static const QSet<QString> cameraRawExts = {
            QStringLiteral("dng"), QStringLiteral("cr2"), QStringLiteral("nef"),
            QStringLiteral("arw"), QStringLiteral("orf"), QStringLiteral("rw2"),
            QStringLiteral("raf")
        };
        const bool shouldCheckImage =
            (rec.detectedMime.startsWith(QLatin1String("image/")) &&
             !rec.detectedMime.contains(QLatin1String("svg")) &&
             !rec.detectedMime.contains(QLatin1String("icon")) &&
             !cameraRawExts.contains(curExt)) ||
            (mimeIsGenericOrUnknown && studioRasterImageExts().contains(curExt) && !cameraRawExts.contains(curExt));
        if (shouldCheckImage) {
            QImageReader reader(path);
            reader.setDecideFormatFromContent(true);
            if (!reader.canRead() || !reader.size().isValid() || reader.size().width() <= 0) {
                rec.status = RecoveryStatus::Corrupt;
                rec.reason = QObject::tr("Corrupt or unreadable image data");
                finishItem();
                return;
            }
        }
#ifdef HAVE_POPPLER_QT6
        else if (rec.detectedMime == QLatin1String("application/pdf") ||
                 (curExt == QLatin1String("pdf") &&
                  (mimeIsGenericOrUnknown || rec.detectedMime.startsWith(QLatin1String("text/"))))) {
            QMutexLocker lock(&g_popplerMutex);
            auto doc = Poppler::Document::load(path);
            // Password-protected PDFs are valid (isLocked() == true) and must not be flagged as corrupt
            if (!doc || (!doc->isLocked() && doc->numPages() <= 0)) {
                rec.status = RecoveryStatus::Corrupt;
                rec.reason = QObject::tr("Damaged or unreadable PDF structure");
                finishItem();
                return;
            }
        }
#endif

        // 5. Strict binary extension mismatch check (never touches text/code/XML, never alters filename stem)
        auto normExt = [](const QString &e) {
            if (e == QLatin1String("jpeg")) return QStringLiteral("jpg");
            if (e == QLatin1String("tiff")) return QStringLiteral("tif");
            if (e == QLatin1String("oga"))  return QStringLiteral("ogg");
            if (e == QLatin1String("aif"))  return QStringLiteral("aiff");
            if (e == QLatin1String("mpeg")) return QStringLiteral("mpg");
            if (e == QLatin1String("heif")) return QStringLiteral("heic");
            return e;
        };
        const QString normCur = normExt(curExt);
        QString normDet = normExt(rec.detectedExt);
        // Some rippers prepend an ID3v2 tag to FLAC/OGG/WV/WAV/AIFF files; QMimeDatabase sees "ID3" and misreports .mp3.
        if (normDet == QLatin1String("mp3")) {
            QFile f(path);
            if (f.open(QIODevice::ReadOnly)) {
                const QByteArray hdr = f.read(10);
                if (hdr.size() == 10 && hdr.startsWith("ID3")) {
                    const quint32 tagSize = readSyncSafe32(reinterpret_cast<const uchar *>(hdr.constData() + 6));
                    const qint64 audioOff = 10 + static_cast<qint64>(tagSize);
                    if (audioOff + 4 <= f.size() && f.seek(audioOff)) {
                        const QByteArray postId3 = f.read(4);
                        if (postId3 == "fLaC")      normDet = QStringLiteral("flac");
                        else if (postId3 == "OggS") normDet = QStringLiteral("ogg");
                        else if (postId3 == "wvpk") normDet = QStringLiteral("wv");
                        else if (postId3 == "RIFF") normDet = QStringLiteral("wav");
                        else if (postId3 == "FORM") normDet = QStringLiteral("aiff");
                    }
                }
            }
        }

        // Container-equivalence guards: specializations sharing the same magic bytes are NOT wrong extensions
        static const QSet<QString> mp4Family = {
            QStringLiteral("mp4"), QStringLiteral("m4a"), QStringLiteral("m4v"),
            QStringLiteral("mov"), QStringLiteral("3gp"), QStringLiteral("3g2"),
            QStringLiteral("f4v"), QStringLiteral("alac")
        };
        static const QSet<QString> aviFamily = {
            QStringLiteral("avi"), QStringLiteral("divx")
        };
        static const QSet<QString> mpegFamily = {
            QStringLiteral("mpg"), QStringLiteral("mpeg"), QStringLiteral("m2v"),
            QStringLiteral("ts"), QStringLiteral("m2ts"), QStringLiteral("mts"),
            QStringLiteral("m2t"), QStringLiteral("vob"), QStringLiteral("mod"),
            QStringLiteral("tod")
        };
        static const QSet<QString> oggFamily = {
            QStringLiteral("ogg"), QStringLiteral("ogv"), QStringLiteral("opus")
        };
        static const QSet<QString> mkvFamily = {
            QStringLiteral("mkv"), QStringLiteral("mka"), QStringLiteral("webm")
        };
        static const QSet<QString> wordOoxmlFamily = {
            QStringLiteral("docx"), QStringLiteral("docm"), QStringLiteral("dotx"), QStringLiteral("dotm")
        };
        static const QSet<QString> excelOoxmlFamily = {
            QStringLiteral("xlsx"), QStringLiteral("xlsm"), QStringLiteral("xltx"), QStringLiteral("xltm"), QStringLiteral("xlam")
        };
        static const QSet<QString> pptOoxmlFamily = {
            QStringLiteral("pptx"), QStringLiteral("pptm"), QStringLiteral("potx"), QStringLiteral("potm"),
            QStringLiteral("ppsx"), QStringLiteral("ppsm"), QStringLiteral("ppam")
        };
        static const QSet<QString> odfTextFamily  = { QStringLiteral("odt"), QStringLiteral("ott") };
        static const QSet<QString> odfSheetFamily = { QStringLiteral("ods"), QStringLiteral("ots") };
        static const QSet<QString> odfPresFamily  = { QStringLiteral("odp"), QStringLiteral("otp") };
        static const QSet<QString> odfDrawFamily  = { QStringLiteral("odg"), QStringLiteral("otg") };

        const bool isContainerEquivalent =
            (zipContainerExts.contains(normCur) && normDet == QLatin1String("zip")) ||
            (mp4Family.contains(normCur) && mp4Family.contains(normDet)) ||
            (aviFamily.contains(normCur) && aviFamily.contains(normDet)) ||
            (mpegFamily.contains(normCur) && mpegFamily.contains(normDet)) ||
            (oggFamily.contains(normCur) && oggFamily.contains(normDet)) ||
            (mkvFamily.contains(normCur) && mkvFamily.contains(normDet)) ||
            (wordOoxmlFamily.contains(normCur) && wordOoxmlFamily.contains(normDet)) ||
            (excelOoxmlFamily.contains(normCur) && excelOoxmlFamily.contains(normDet)) ||
            (pptOoxmlFamily.contains(normCur) && pptOoxmlFamily.contains(normDet)) ||
            (odfTextFamily.contains(normCur) && odfTextFamily.contains(normDet)) ||
            (odfSheetFamily.contains(normCur) && odfSheetFamily.contains(normDet)) ||
            (odfPresFamily.contains(normCur) && odfPresFamily.contains(normDet)) ||
            (odfDrawFamily.contains(normCur) && odfDrawFamily.contains(normDet)) ||
            (cameraRawExts.contains(normCur) && normDet == QLatin1String("tif")) ||
            (normCur == QLatin1String("tgz") && normDet == QLatin1String("gz")) ||
            (normCur == QLatin1String("tbz2") && normDet == QLatin1String("bz2")) ||
            (normCur == QLatin1String("txz") && normDet == QLatin1String("xz"));

        if (!normDet.isEmpty() &&
            repairableBinaryExts.contains(normDet) &&
            !isContainerEquivalent &&
            normCur != normDet) {
            rec.status = RecoveryStatus::WrongExtension;
            rec.reason = QObject::tr("Detected as .%1 (currently .%2)")
                .arg(normDet, curExt.isEmpty() ? QStringLiteral("none") : curExt);
            // Preserve the user's original filename stem — only fix/append the extension
            const QString stem = curExt.isEmpty() ? fi.fileName() : fi.completeBaseName();
            rec.suggestedName = stem + QLatin1Char('.') + normDet;
        } else {
            rec.status = RecoveryStatus::Healthy;
            rec.reason = QObject::tr("Verified intact");
            rec.suggestedName = fi.fileName();
        }

        finishItem();
    });

    if (cancelFlag.load(std::memory_order_relaxed)) return {};
    results.reserve(files.size());
    for (int i = 0; i < files.size(); ++i) {
        if (validMask[i]) results.append(std::move(out[i]));
    }
    return results;
}

QHash<int, QStringList> FolderStudioEngine::collectCategorizedUserFiles(const QString &rootFolder,
                                                                        bool recursive,
                                                                        const std::atomic<bool> &cancelFlag)
{
    QHash<int, QStringList> grouped;
    const QStringList rawFiles = collectFiles(rootFolder, recursive, cancelFlag);
    if (rawFiles.isEmpty() || cancelFlag.load(std::memory_order_relaxed)) {
        return grouped;
    }

    QVector<int> catBuckets(rawFiles.size(), -1);
    parallelForIndices(rawFiles.size(), cancelFlag, [&](int i) {
        const QString &p = rawFiles[i];
        const QString ext = QFileInfo(p).suffix().toLower();
        const FileCategory fc = ext.isEmpty() ? classifyExtensionlessByMagic(p) : classifyUserExtension(ext);
        switch (fc) {
        case FileCategory::Image:
            catBuckets[i] = static_cast<int>(RenameCategoryFilter::Images);
            break;
        case FileCategory::Pdf:
        case FileCategory::Office:
        case FileCategory::Text:
            catBuckets[i] = static_cast<int>(RenameCategoryFilter::Documents);
            break;
        case FileCategory::Media: {
            if (studioAudioExts().contains(ext)) {
                catBuckets[i] = static_cast<int>(RenameCategoryFilter::Audio);
            } else if (studioVideoExts().contains(ext)) {
                catBuckets[i] = static_cast<int>(RenameCategoryFilter::Video);
            } else {
                thread_local QMimeDatabase mimeDb;
                const QString mname = mimeDb.mimeTypeForFile(p, QMimeDatabase::MatchContent).name();
                catBuckets[i] = mname.startsWith(QLatin1String("audio/"))
                    ? static_cast<int>(RenameCategoryFilter::Audio)
                    : static_cast<int>(RenameCategoryFilter::Video);
            }
            break;
        }
        case FileCategory::Archive:
            catBuckets[i] = static_cast<int>(RenameCategoryFilter::Archives);
            break;
        default: {
            const QString fnameLow = QFileInfo(p).fileName().toLower();
            const bool isOsJunk = (fnameLow == QLatin1String(".ds_store") ||
                                   fnameLow == QLatin1String("thumbs.db") ||
                                   fnameLow == QLatin1String("desktop.ini") ||
                                   ext == QLatin1String("tmp") ||
                                   ext == QLatin1String("part") ||
                                   ext == QLatin1String("crdownload"));
            catBuckets[i] = isOsJunk ? -1 : static_cast<int>(RenameCategoryFilter::Other);
            break;
        }
        }
    });
    if (cancelFlag.load(std::memory_order_relaxed)) {
        return {};
    }

    for (int i = 0; i < rawFiles.size(); ++i) {
        if (catBuckets[i] >= 0) {
            grouped[catBuckets[i]].append(rawFiles[i]);
        }
    }
    return grouped;
}

QVector<WizardFileRecord> FolderStudioEngine::scanCategoryFileRecords(const QStringList &filePaths,
                                                                      RenameCategoryFilter category,
                                                                      const std::atomic<bool> &cancelFlag)
{
    QVector<WizardFileRecord> records;
    if (filePaths.isEmpty() || cancelFlag.load(std::memory_order_relaxed)) {
        return records;
    }

    // Pre-scan unique parent directories once for adjacent album cover images and CUE sheets when scanning Audio
    struct CueAlbumFallback {
        QString artist;
        QString album;
        QString year;
    };
    auto parseDiscNumFromDir = [](const QString &dirName) -> int {
        static const QRegularExpression rx(QStringLiteral(R"(^(?:cd|disc|disk)[\s._-]*(\d{1,2})\b)"),
                                           QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch m = rx.match(dirName.trimmed());
        return m.hasMatch() ? m.captured(1).toInt() : 0;
    };
    auto parseCueHeaderInDir = [](const QString &dirPath) -> CueAlbumFallback {
        CueAlbumFallback out;
        const QDir d(dirPath);
        const QFileInfoList cues = d.entryInfoList({QStringLiteral("*.cue")}, QDir::Files | QDir::NoSymLinks, QDir::Name);
        if (cues.isEmpty()) return out;
        QFile f(cues.first().absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
        static const QRegularExpression perfRx(QStringLiteral(R"(^\s*PERFORMER\s+\"([^\"]+)\")"), QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression titleRx(QStringLiteral(R"(^\s*TITLE\s+\"([^\"]+)\")"), QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression dateRx(QStringLiteral(R"(^\s*REM\s+DATE\s+\"?(\d{4}))"), QRegularExpression::CaseInsensitiveOption);
        int lines = 0;
        while (!f.atEnd() && lines++ < 40) {
            const QString line = QString::fromUtf8(f.readLine()).trimmed();
            if (line.startsWith(QLatin1String("TRACK "), Qt::CaseInsensitive)) break;
            if (out.artist.isEmpty()) {
                const auto m = perfRx.match(line);
                if (m.hasMatch()) out.artist = m.captured(1).trimmed();
            }
            if (out.album.isEmpty()) {
                const auto m = titleRx.match(line);
                if (m.hasMatch()) out.album = m.captured(1).trimmed();
            }
            if (out.year.isEmpty()) {
                const auto m = dateRx.match(line);
                if (m.hasMatch()) out.year = m.captured(1).trimmed();
            }
        }
        return out;
    };

    QHash<QString, QString> dirCoverCache;
    QHash<QString, CueAlbumFallback> dirCueCache;
    const bool isAudioCat = (category == RenameCategoryFilter::Audio || category == RenameCategoryFilter::Media);
    if (isAudioCat) {
        QSet<QString> uniqueDirs;
        uniqueDirs.reserve(filePaths.size() / 4 + 4);
        for (const QString &p : filePaths) {
            uniqueDirs.insert(QFileInfo(p).absolutePath());
        }
        static const QStringList kArtSubDirs = {
            QStringLiteral("Art"), QStringLiteral("Artwork"), QStringLiteral("artwork"),
            QStringLiteral("Covers"), QStringLiteral("covers"), QStringLiteral("Scans"), QStringLiteral("scans")
        };
        for (const QString &d : uniqueDirs) {
            QString cover = findFolderCoverImage(d);
            if (cover.isEmpty()) {
                // Check dedicated artwork subdirectories (e.g. Art/, Artwork/, Covers/)
                const QDir baseD(d);
                for (const QString &sub : kArtSubDirs) {
                    const QString subPath = baseD.filePath(sub);
                    if (QDir(subPath).exists()) {
                        cover = findFolderCoverImage(subPath);
                        if (!cover.isEmpty()) break;
                    }
                }
            }
            if (cover.isEmpty() && parseDiscNumFromDir(QFileInfo(d).fileName()) > 0) {
                // Multi-disc subfolder (Cd 1, Cd 2, Cd 3, Disc 1): inherit cover from parent album folder
                QDir parentD(d);
                if (parentD.cdUp()) {
                    cover = findFolderCoverImage(parentD.absolutePath());
                }
            }
            if (!cover.isEmpty()) {
                dirCoverCache.insert(d, cover);
            }
            const CueAlbumFallback cueMeta = parseCueHeaderInDir(d);
            if (!cueMeta.artist.isEmpty() || !cueMeta.album.isEmpty() || !cueMeta.year.isEmpty()) {
                dirCueCache.insert(d, cueMeta);
            }
        }
    }

    records.resize(filePaths.size());
    parallelForIndices(filePaths.size(), cancelFlag, [&](int i) {
        const QString &p = filePaths[i];
        const QFileInfo fi(p);
        WizardFileRecord rec;
        rec.path = p;
        rec.fileNameLower = fi.fileName().toLower();
        rec.ext = fi.suffix().toLower();
        rec.sizeBytes = fi.size();
        rec.parentDirPath = QDir::cleanPath(fi.absolutePath());
        rec.parentDirName = QFileInfo(rec.parentDirPath).fileName();

        QDateTime dt;
        if (category == RenameCategoryFilter::Images) {
            // Fast header-only resolution read (zero full pixel decode)
            QImageReader reader(p);
            const QSize dim = reader.size();
            if (dim.isValid() && dim.width() > 0 && dim.height() > 0) {
                rec.megapixels = (double(dim.width()) * double(dim.height())) / 1000000.0;
            }
            const ExifData exif = ExifParser::parseFile(p);
            if (exif.hasExif) {
                if (!exif.model.isEmpty()) rec.camera = sanitizeFilenameStem(exif.model);
                if (!exif.dateTimeOriginal.isEmpty()) {
                    dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
                    if (!dt.isValid()) {
                        dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    }
                }
                if (exif.gps.hasGps) {
                    rec.hasGps = true;
                    rec.gpsLat = exif.gps.latitude;
                    rec.gpsLon = exif.gps.longitude;
                }
            }
            // Prefer user-authored XMP city/location when present, otherwise reverse-geocode GPS
            if (!exif.city.trimmed().isEmpty()) {
                const QString c = exif.city.trimmed();
                const QString cc = exif.country.trimmed();
                rec.location = (!cc.isEmpty() && cc.size() <= 3)
                    ? QStringLiteral("%1 (%2)").arg(c, cc.toUpper())
                    : c;
            } else if (!exif.location.trimmed().isEmpty()) {
                rec.location = exif.location.trimmed();
            } else if (rec.hasGps) {
                rec.location = GeoLocator::instance().resolveLocation(rec.gpsLat, rec.gpsLon);
            }
        } else if (isAudioCat && studioAudioExts().contains(rec.ext)) {
            FastAudioMeta am;
            readFastAudioMetadata(p, am);
            rec.title = am.title;
            rec.artist = am.artist;
            rec.albumArtist = am.albumArtist;
            rec.album = am.album;
            rec.genre = am.genre;
            rec.year = am.year;
            rec.trackNumber = am.trackNumber;
            rec.discNumber = am.discNumber > 0 ? am.discNumber : parseDiscNumFromDir(rec.parentDirName);
            rec.isCompilation = am.isCompilation;
            rec.hasEmbeddedCover = am.hasEmbeddedCover;
            rec.folderCoverPath = dirCoverCache.value(fi.absolutePath());
            // Fallback to adjacent .cue header (e.g. SACD / single-FLAC album rips without embedded tags)
            if (rec.artist.isEmpty() || rec.album.isEmpty() || rec.year.isEmpty()) {
                const auto cueIt = dirCueCache.constFind(fi.absolutePath());
                if (cueIt != dirCueCache.constEnd()) {
                    if (rec.artist.isEmpty() && !cueIt->artist.isEmpty()) rec.artist = cueIt->artist;
                    if (rec.album.isEmpty() && !cueIt->album.isEmpty()) rec.album = cueIt->album;
                    if (rec.year.isEmpty() && !cueIt->year.isEmpty()) rec.year = cueIt->year;
                }
            }
            // Final fallback for untagged album folders named "Artist - Album (YYYY)..."
            if (rec.artist.isEmpty() && rec.album.isEmpty() && rec.parentDirName.contains(QLatin1String(" - "))) {
                const int dashIdx = rec.parentDirName.indexOf(QLatin1String(" - "));
                const QString candArt = rec.parentDirName.left(dashIdx).trimmed();
                QString candAlb = rec.parentDirName.mid(dashIdx + 3).trimmed();
                static const QRegularExpression yrRx(QStringLiteral(R"(\((\d{4})\))"));
                const auto ym = yrRx.match(candAlb);
                if (ym.hasMatch()) {
                    if (rec.year.isEmpty()) rec.year = ym.captured(1);
                    candAlb.remove(yrRx);
                    candAlb = candAlb.simplified().trimmed();
                }
                if (candArt.length() >= 2 && !candAlb.isEmpty()) {
                    rec.artist = candArt;
                    rec.album = candAlb;
                }
            }
            rec.isLikelyRecording = isLikelyVoiceRecording(fi.completeBaseName().toLower(), rec.ext, am);
            if (!rec.year.isEmpty()) {
                bool ok = false;
                const int yr = rec.year.toInt(&ok);
                if (ok && yr >= 1900 && yr <= 2099) {
                    dt = QDateTime(QDate(yr, 1, 1), QTime(0, 0));
                }
            }
        } else if (category == RenameCategoryFilter::Video && studioVideoExts().contains(rec.ext)) {
            FastVideoMeta vm;
            readFastVideoMetadata(p, vm);
            rec.title = vm.title;
            rec.artist = vm.artist;
            rec.genre = vm.genre;
            rec.year = vm.year;
            rec.hasEmbeddedCover = vm.hasEmbeddedCover;
            if (vm.creationDateTime.isValid()) {
                dt = vm.creationDateTime;
                if (rec.year.isEmpty()) rec.year = QString::number(dt.date().year());
            } else if (!vm.year.isEmpty()) {
                bool ok = false;
                const int yr = vm.year.toInt(&ok);
                if (ok && yr >= 1900 && yr <= 2099) {
                    dt = QDateTime(QDate(yr, 1, 1), QTime(0, 0));
                }
            }
        } else if (category == RenameCategoryFilter::Documents && rec.ext == QLatin1String("pdf")) {
            QString dummyTitle;
            extractInternalMetadata(p, dummyTitle, dt);
        }

        if (!dt.isValid()) {
            dt = fi.lastModified();
        }
        if (dt.isValid()) {
            rec.date = dt.date();
        }
        records[i] = std::move(rec);
    });

    if (cancelFlag.load(std::memory_order_relaxed)) {
        return {};
    }
    return records;
}

CategoryFilterMetadata FolderStudioEngine::extractCategoryMetadata(const QStringList &filePaths,
                                                                   RenameCategoryFilter category,
                                                                   const std::atomic<bool> &cancelFlag)
{
    CategoryFilterMetadata meta;
    if (filePaths.isEmpty() || cancelFlag.load(std::memory_order_relaxed)) {
        return meta;
    }

    struct PerFileMeta {
        QString ext;
        QString camera;
        QString location;
        QString artist;
        QString year;
    };
    QVector<PerFileMeta> rows(filePaths.size());

    parallelForIndices(filePaths.size(), cancelFlag, [&](int i) {
        const QString &p = filePaths[i];
        const QFileInfo fi(p);
        PerFileMeta row;
        row.ext = fi.suffix().toLower();

        QDateTime dt;
        if (category == RenameCategoryFilter::Images) {
            const ExifData exif = ExifParser::parseFile(p);
            if (exif.hasExif) {
                if (!exif.model.isEmpty()) row.camera = sanitizeFilenameStem(exif.model);
                if (!exif.dateTimeOriginal.isEmpty()) {
                    dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
                    if (!dt.isValid()) {
                        dt = QDateTime::fromString(exif.dateTimeOriginal.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
                    }
                }
            }
            if (!exif.city.trimmed().isEmpty()) {
                const QString c = exif.city.trimmed();
                const QString cc = exif.country.trimmed();
                row.location = (!cc.isEmpty() && cc.size() <= 3)
                    ? QStringLiteral("%1 (%2)").arg(c, cc.toUpper())
                    : c;
            } else if (!exif.location.trimmed().isEmpty()) {
                row.location = exif.location.trimmed();
            } else if (exif.hasExif && exif.gps.hasGps) {
                row.location = GeoLocator::instance().resolveLocation(exif.gps.latitude, exif.gps.longitude);
            }
        } else if ((category == RenameCategoryFilter::Media || category == RenameCategoryFilter::Audio) &&
                   studioAudioExts().contains(row.ext)) {
            QString title;
            readFastAudioTags(p, row.artist, title);
            row.artist = row.artist.trimmed();
        } else if (category == RenameCategoryFilter::Documents && row.ext == QLatin1String("pdf")) {
            QString dummyTitle;
            extractInternalMetadata(p, dummyTitle, dt);
        }

        if (!dt.isValid()) {
            dt = fi.lastModified();
        }
        if (dt.isValid()) {
            row.year = dt.toString(QStringLiteral("yyyy"));
        }
        rows[i] = std::move(row);
    });
    if (cancelFlag.load(std::memory_order_relaxed)) {
        return meta;
    }

    QSet<QString> exts, cams, locs, arts, yrs;
    for (const PerFileMeta &r : rows) {
        if (!r.ext.isEmpty()) exts.insert(r.ext);
        if (!r.camera.isEmpty()) cams.insert(r.camera);
        if (!r.location.isEmpty()) locs.insert(r.location);
        if (!r.artist.isEmpty()) arts.insert(r.artist);
        if (!r.year.isEmpty()) yrs.insert(r.year);
    }

    meta.extensions = exts.values();
    meta.cameras = cams.values();
    meta.locations = locs.values();
    meta.artists = arts.values();
    meta.years = yrs.values();
    std::sort(meta.extensions.begin(), meta.extensions.end());
    std::sort(meta.cameras.begin(), meta.cameras.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    std::sort(meta.locations.begin(), meta.locations.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    std::sort(meta.artists.begin(), meta.artists.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    std::sort(meta.years.begin(), meta.years.end());
    return meta;
}

QStringList FolderStudioEngine::filterCategoryFiles(const QStringList &filePaths,
                                                    RenameCategoryFilter category,
                                                    const WizardFilterCriteria &criteria,
                                                    const std::atomic<bool> &cancelFlag)
{
    QStringList out;
    if (filePaths.isEmpty() || cancelFlag.load(std::memory_order_relaxed)) {
        return out;
    }

    const QString extTarget = criteria.extension.trimmed().toLower();
    const QString camTarget = criteria.camera.trimmed().toLower();
    const QString locTarget = criteria.location.trimmed().toLower();
    const QString artTarget = criteria.artist.trimmed().toLower();
    const QString nameTarget = criteria.nameContains.trimmed().toLower();
    const bool needYear = (criteria.yearFrom > 0 || criteria.yearTo > 0);
    const bool needCamera = !camTarget.isEmpty();
    const bool needLoc = (category == RenameCategoryFilter::Images && !locTarget.isEmpty());
    const bool needArtist = !artTarget.isEmpty();
    const bool needRes = (category == RenameCategoryFilter::Images && criteria.resolutionTier > 0);
    const bool needGps = (category == RenameCategoryFilter::Images && criteria.gpsFilter > 0);

    QVector<bool> keep(filePaths.size(), false);
    parallelForIndices(filePaths.size(), cancelFlag, [&](int i) {
        const QString &p = filePaths[i];
        const QFileInfo fi(p);
        const QString ext = fi.suffix().toLower();

        if (!extTarget.isEmpty() && ext != extTarget) return;
        if (!nameTarget.isEmpty() && !fi.fileName().toLower().contains(nameTarget)) return;

        // Fast file size tier check (zero disk reads beyond stat)
        if (criteria.fileSizeTier > 0) {
            const qint64 sz = fi.size();
            constexpr qint64 k500KB = 500LL * 1024;
            constexpr qint64 k5MB = 5LL * 1024 * 1024;
            if (criteria.fileSizeTier == 1 && sz >= k500KB) return;
            if (criteria.fileSizeTier == 2 && (sz < k500KB || sz > k5MB)) return;
            if (criteria.fileSizeTier == 3 && sz <= k5MB) return;
        }

        // Fast header-only image resolution check (no full pixel decode)
        if (needRes) {
            QImageReader reader(p);
            const QSize dim = reader.size();
            if (!dim.isValid() || dim.width() <= 0 || dim.height() <= 0) return;
            const double mp = (double(dim.width()) * double(dim.height())) / 1000000.0;
            if (criteria.resolutionTier == 1 && mp >= 1.0) return;
            if (criteria.resolutionTier == 2 && (mp < 1.0 || mp > 4.0)) return;
            if (criteria.resolutionTier == 3 && mp <= 4.0) return;
        }

        // GPS presence & resolved location check via ExifParser + GeoLocator
        if (needGps || needLoc) {
            const ExifData exif = ExifParser::parseFile(p);
            const bool hasGps = exif.hasExif && exif.gps.hasGps;
            if (needGps) {
                if (criteria.gpsFilter == 1 && !hasGps) return;
                if (criteria.gpsFilter == 2 && hasGps) return;
            }
            if (needLoc) {
                QString resolved;
                if (!exif.city.trimmed().isEmpty()) {
                    const QString c = exif.city.trimmed();
                    const QString cc = exif.country.trimmed();
                    resolved = (!cc.isEmpty() && cc.size() <= 3)
                        ? QStringLiteral("%1 (%2)").arg(c, cc.toUpper())
                        : c;
                } else if (!exif.location.trimmed().isEmpty()) {
                    resolved = exif.location.trimmed();
                } else if (hasGps) {
                    resolved = GeoLocator::instance().resolveLocation(exif.gps.latitude, exif.gps.longitude);
                }
                if (resolved.isEmpty() || !resolved.toLower().contains(locTarget)) return;
            }
        }

        QDateTime dt;
        QString cam;
        if ((needCamera || needYear) && category == RenameCategoryFilter::Images) {
            QString dummyTitle;
            extractInternalMetadata(p, dummyTitle, dt, &cam);
        } else if (needYear && category == RenameCategoryFilter::Documents && ext == QLatin1String("pdf")) {
            QString dummyTitle;
            extractInternalMetadata(p, dummyTitle, dt);
        }

        if (needCamera) {
            if (cam.isEmpty() || !cam.toLower().contains(camTarget)) return;
        }
        if (needArtist) {
            QString artist, title;
            if (studioAudioExts().contains(ext)) {
                readFastAudioTags(p, artist, title);
            }
            if (artist.isEmpty() || !artist.toLower().contains(artTarget)) return;
        }
        if (needYear) {
            if (!dt.isValid()) dt = fi.lastModified();
            if (!dt.isValid()) return;
            const int yr = dt.date().year();
            if (criteria.yearFrom > 0 && yr < criteria.yearFrom) return;
            if (criteria.yearTo > 0 && yr > criteria.yearTo) return;
        }

        keep[i] = true;
    });

    if (cancelFlag.load(std::memory_order_relaxed)) {
        return {};
    }
    out.reserve(filePaths.size());
    for (int i = 0; i < filePaths.size(); ++i) {
        if (keep[i]) out.append(filePaths[i]);
    }
    return out;
}

QList<DuplicateGroup> FolderStudioEngine::scanDuplicatesForFiles(const QStringList &candidateFiles,
                                                                 RenameCategoryFilter category,
                                                                 int imageSimilarityPercent,
                                                                 const std::atomic<bool> &cancelFlag,
                                                                 const ProgressCallback &progress)
{
    QList<DuplicateGroup> groups;
    if (candidateFiles.size() < 2 || cancelFlag.load(std::memory_order_relaxed)) {
        return groups;
    }

    ThrottledProgress throttled(progress, 80);
    QSet<QString> alreadyGroupedExact;

    // 1. Exact bit-for-bit duplicates within candidateFiles
    throttled.report(0, candidateFiles.size(), QObject::tr("Grouping files by exact size..."), true);
    QHash<qint64, QStringList> bySize;
    for (const QString &p : candidateFiles) {
        if (cancelFlag.load(std::memory_order_relaxed)) return groups;
        const qint64 sz = QFileInfo(p).size();
        if (sz > 0) bySize[sz].append(p);
    }

    struct SizeCand { QString path; qint64 size = 0; };
    QList<SizeCand> partialCands;
    for (auto it = bySize.constBegin(); it != bySize.constEnd(); ++it) {
        if (it.value().size() < 2) continue;
        for (const QString &p : it.value()) partialCands.append({p, it.key()});
    }

    QVector<QByteArray> partialHashes(partialCands.size());
    parallelForIndices(partialCands.size(), cancelFlag, [&](int i) {
        partialHashes[i] = computePartialHash(partialCands[i].path, partialCands[i].size);
    });
    if (cancelFlag.load(std::memory_order_relaxed)) return groups;

    QHash<QByteArray, QList<SizeCand>> byPartial;
    for (int i = 0; i < partialCands.size(); ++i) {
        if (!partialHashes[i].isEmpty()) {
            byPartial[QByteArray::number(partialCands[i].size) + ':' + partialHashes[i]].append(partialCands[i]);
        }
    }

    QList<SizeCand> fullCands;
    for (auto it = byPartial.constBegin(); it != byPartial.constEnd(); ++it) {
        if (it.value().size() >= 2) fullCands.append(it.value());
    }

    QVector<QByteArray> fullHashes(fullCands.size());
    std::atomic<int> hashedCount{0};
    parallelForIndices(fullCands.size(), cancelFlag, [&](int i) {
        fullHashes[i] = computeFullHash(fullCands[i].path, fullCands[i].size, cancelFlag);
        const int done = hashedCount.fetch_add(1, std::memory_order_relaxed) + 1;
        throttled.report(done, qMax(1, fullCands.size()), QObject::tr("Hashing exact duplicates (%1/%2)...").arg(done).arg(fullCands.size()));
    });
    if (cancelFlag.load(std::memory_order_relaxed)) return groups;

    QHash<QByteArray, QStringList> byFull;
    for (int i = 0; i < fullCands.size(); ++i) {
        if (!fullHashes[i].isEmpty()) byFull[fullHashes[i]].append(fullCands[i].path);
    }

    for (auto it = byFull.constBegin(); it != byFull.constEnd(); ++it) {
        if (cancelFlag.load(std::memory_order_relaxed)) return groups;
        if (it.value().size() < 2) continue;
        DuplicateGroup grp;
        grp.kind = DuplicateKind::Exact;
        const qint64 sz = QFileInfo(it.value().first()).size();
        grp.title = QObject::tr("Exact Duplicate (%1 files • %2 each)").arg(it.value().size()).arg(formatBytes(sz));
        grp.detail = QObject::tr("100% identical binary content (SHA-256 verified)");

        int bestIdx = 0;
        int bestScore = -1;
        for (int i = 0; i < it.value().size(); ++i) {
            const QString &p = it.value().at(i);
            alreadyGroupedExact.insert(p);
            const QFileInfo fi(p);
            int score = 80 - qMin(25, p.length() / 10);
            if (fi.fileName().contains(QLatin1String("copy"), Qt::CaseInsensitive) ||
                fi.fileName().contains(QLatin1String("copia"), Qt::CaseInsensitive)) {
                score -= 25;
            }
            DuplicateItem item;
            item.path = p;
            item.fileName = fi.fileName();
            item.sizeBytes = sz;
            item.qualityScore = qBound(10, score, 100);
            item.qualitySummary = QObject::tr("Exact copy");
            grp.items.append(item);
            if (score > bestScore) { bestScore = score; bestIdx = i; }
        }
        grp.items[bestIdx].recommendedKeep = true;
        grp.items[bestIdx].qualitySummary = QObject::tr("★ Recommended Keep");
        groups.append(grp);
    }

    // 2. Category-specific perceptual / content equivalents on remaining candidates
    if (category == RenameCategoryFilter::Images && !cancelFlag.load(std::memory_order_relaxed)) {
        QStringList rem;
        for (const QString &p : candidateFiles) {
            if (!alreadyGroupedExact.contains(p)) rem.append(p);
        }
        if (rem.size() >= 2) {
            QVector<ImageClusterCandidate> raw(rem.size());
            std::atomic<int> imgDone{0};
            parallelForIndices(rem.size(), cancelFlag, [&](int i) {
                const ImageSignature s = analyzeImage(rem[i]);
                if (s.valid) raw[i] = {rem[i], s, QFileInfo(rem[i]).size()};
                const int done = imgDone.fetch_add(1, std::memory_order_relaxed) + 1;
                throttled.report(done, rem.size(), QObject::tr("Computing visual fingerprints (%1/%2)...").arg(done).arg(rem.size()));
            });
            if (cancelFlag.load(std::memory_order_relaxed)) return groups;

            QList<ImageClusterCandidate> imgs;
            imgs.reserve(rem.size());
            for (const ImageClusterCandidate &im : raw) {
                if (im.sig.valid) imgs.append(im);
            }
            groups.append(buildImageDuplicateGroups(imgs, imageSimilarityPercent, cancelFlag));
        }
    } else if ((category == RenameCategoryFilter::Media ||
                category == RenameCategoryFilter::Audio ||
                category == RenameCategoryFilter::Video) && !cancelFlag.load(std::memory_order_relaxed)) {
        QStringList rem;
        for (const QString &p : candidateFiles) {
            if (!alreadyGroupedExact.contains(p)) rem.append(p);
        }
        QVector<QString> keys(rem.size());
        parallelForIndices(rem.size(), cancelFlag, [&](int i) {
            const QFileInfo fi(rem[i]);
            keys[i] = buildSafeMediaMatchKey(rem[i], fi.suffix().toLower());
        });
        if (cancelFlag.load(std::memory_order_relaxed)) return groups;
        QHash<QString, QStringList> byStem;
        for (int i = 0; i < rem.size(); ++i) if (!keys[i].isEmpty()) byStem[keys[i]].append(rem[i]);
        for (auto it = byStem.constBegin(); it != byStem.constEnd(); ++it) {
            if (it.value().size() < 2) continue;
            DuplicateGroup grp;
            grp.kind = DuplicateKind::AudioVideo;
            QString displayKey = it.key();
            if (displayKey.startsWith(QLatin1String("audio:"))) displayKey = displayKey.mid(6);
            else if (displayKey.startsWith(QLatin1String("video:"))) displayKey = displayKey.mid(6);
            grp.title = QObject::tr("Media Equivalents: %1 (%2 files)").arg(displayKey).arg(it.value().size());
            grp.detail = QObject::tr("Same track/video in multiple formats or bitrates");
            int bestIdx = 0, bestScore = -1;
            for (int i = 0; i < it.value().size(); ++i) {
                const QFileInfo fi(it.value().at(i));
                const int score = mediaFormatQualityScore(fi.suffix().toLower(), fi.size());
                DuplicateItem item;
                item.path = fi.absoluteFilePath();
                item.fileName = fi.fileName();
                item.sizeBytes = fi.size();
                item.qualityScore = score;
                item.qualitySummary = QStringLiteral("%1 • %2").arg(fi.suffix().toUpper(), formatBytes(fi.size()));
                grp.items.append(item);
                if (score > bestScore) { bestScore = score; bestIdx = i; }
            }
            grp.items[bestIdx].recommendedKeep = true;
            grp.items[bestIdx].qualitySummary = QObject::tr("★ Highest Quality (%1)").arg(grp.items[bestIdx].qualitySummary);
            groups.append(grp);
        }
    }

    return groups;
}

QList<MovePlanItem> FolderStudioEngine::planOrganizationForFiles(const QString &rootFolder,
                                                                 const QStringList &candidateFiles,
                                                                 const OrganizeOptions &options,
                                                                 const std::atomic<bool> &cancelFlag)
{
    QList<MovePlanItem> plan;
    if (candidateFiles.isEmpty() || cancelFlag.load(std::memory_order_relaxed)) {
        return plan;
    }

    const QString baseDestRoot = options.destRootFolder.trimmed().isEmpty()
        ? rootFolder
        : QDir::cleanPath(options.destRootFolder.trimmed());
    const QString cleanCustomDir = sanitizeFilenameStem(options.customFolderName.trimmed());
    const QString nameNeedle = options.nameContains.trimmed().toLower();
    const QString camNeedle = options.cameraFilter.trimmed().toLower();
    const QString yearNeedle = options.yearFilter.trimmed();
    const QString cleanRenameBase = sanitizeFilenameStem(options.renameBaseName.trimmed());

    auto matchesCategory = [](FileCategory cat, const QString &extLower, RenameCategoryFilter filter) {
        switch (filter) {
        case RenameCategoryFilter::AllFiles:  return true;
        case RenameCategoryFilter::Images:    return cat == FileCategory::Image;
        case RenameCategoryFilter::Documents: return cat == FileCategory::Text || cat == FileCategory::Pdf || cat == FileCategory::Office;
        case RenameCategoryFilter::Media:     return cat == FileCategory::Media;
        case RenameCategoryFilter::Audio:     return cat == FileCategory::Media && studioAudioExts().contains(extLower);
        case RenameCategoryFilter::Video:     return cat == FileCategory::Media && studioVideoExts().contains(extLower);
        case RenameCategoryFilter::Archives:  return cat == FileCategory::Archive;
        case RenameCategoryFilter::Other:     return cat == FileCategory::Unknown;
        }
        return true;
    };

    QSet<QString> reserved;
    int renameCounter = 0;

    for (const QString &src : candidateFiles) {
        if (cancelFlag.load(std::memory_order_relaxed)) break;

        const QFileInfo fi(src);
        if (!fi.exists() || !fi.isFile()) continue;
        const QString extLower = fi.suffix().toLower();
        const FileCategory cat = extLower.isEmpty()
            ? classifyExtensionlessByMagic(src)
            : classifyUserExtension(extLower);
        if (cat == FileCategory::Unknown &&
            options.categoryFilter != RenameCategoryFilter::Other &&
            options.categoryFilter != RenameCategoryFilter::AllFiles) {
            continue;
        }
        if (!matchesCategory(cat, extLower, options.categoryFilter)) continue;

        if (!nameNeedle.isEmpty() && !fi.fileName().toLower().contains(nameNeedle)) {
            continue;
        }

        const bool needDate = (options.mode == OrganizeMode::ByYear ||
                               options.mode == OrganizeMode::ByYearMonth ||
                               options.mode == OrganizeMode::ByCategoryAndYear ||
                               !yearNeedle.isEmpty() ||
                               (options.renameFiles && options.renameAddDate));
        const bool needCamera = (options.mode == OrganizeMode::ByCamera || !camNeedle.isEmpty());
        const bool needArtist = (options.mode == OrganizeMode::ByArtist);
        const bool needLocation = (options.mode == OrganizeMode::ByLocation);

        QString title;
        QDateTime dt;
        QString camera;
        QString artist;
        QString location;
        if (needDate || needCamera) {
            extractInternalMetadata(src, title, dt, &camera);
        }
        if (needLocation && cat == FileCategory::Image) {
            const ExifData exif = ExifParser::parseFile(src);
            if (!exif.city.trimmed().isEmpty()) {
                const QString c = exif.city.trimmed();
                const QString cc = exif.country.trimmed();
                location = sanitizeFilenameStem((!cc.isEmpty() && cc.size() <= 3)
                    ? QStringLiteral("%1 (%2)").arg(c, cc.toUpper())
                    : c);
            } else if (!exif.location.trimmed().isEmpty()) {
                location = sanitizeFilenameStem(exif.location.trimmed());
            } else if (exif.hasExif && exif.gps.hasGps) {
                location = sanitizeFilenameStem(GeoLocator::instance().resolveLocation(exif.gps.latitude, exif.gps.longitude));
            }
        }
        if (needArtist && studioAudioExts().contains(extLower)) {
            QString songTitle;
            readFastAudioTags(src, artist, songTitle);
            artist = sanitizeFilenameStem(artist);
        }
        if (needDate && !dt.isValid()) {
            dt = fi.lastModified();
        }

        if (!camNeedle.isEmpty()) {
            if (camera.isEmpty() || !camera.toLower().contains(camNeedle)) continue;
        }
        if (!yearNeedle.isEmpty()) {
            if (!dt.isValid() || dt.toString(QStringLiteral("yyyy")) != yearNeedle) continue;
        }

        QString targetSubDir;
        QString reason;
        const QString catName = categoryFolderName(cat);

        switch (options.mode) {
        case OrganizeMode::Flatten:
            targetSubDir = QString();
            reason = QObject::tr("Flatten to destination");
            break;
        case OrganizeMode::CustomFolder:
            targetSubDir = cleanCustomDir.isEmpty() ? QStringLiteral("Organized") : cleanCustomDir;
            reason = QObject::tr("Folder: %1").arg(targetSubDir);
            break;
        case OrganizeMode::ByCategory:
            targetSubDir = catName;
            reason = QObject::tr("Category: %1").arg(catName);
            break;
        case OrganizeMode::ByYearMonth:
            targetSubDir = dt.toString(QStringLiteral("yyyy/MM"));
            reason = QObject::tr("Date: %1").arg(targetSubDir);
            break;
        case OrganizeMode::ByCategoryAndYear:
            targetSubDir = catName + QLatin1Char('/') + dt.toString(QStringLiteral("yyyy"));
            reason = QObject::tr("%1 (%2)").arg(catName, dt.toString(QStringLiteral("yyyy")));
            break;
        case OrganizeMode::ByCamera:
            targetSubDir = camera.isEmpty() ? sanitizeFilenameStem(QObject::tr("Other Photos")) : camera;
            reason = camera.isEmpty()
                ? QObject::tr("No camera info")
                : QObject::tr("Camera: %1").arg(camera);
            break;
        case OrganizeMode::ByArtist:
            targetSubDir = artist.isEmpty() ? sanitizeFilenameStem(QObject::tr("Unknown Artist")) : artist;
            reason = artist.isEmpty()
                ? QObject::tr("Unknown artist")
                : QObject::tr("Artist: %1").arg(artist);
            break;
        case OrganizeMode::ByLocation:
            targetSubDir = location.isEmpty() ? sanitizeFilenameStem(QObject::tr("No Location")) : location;
            reason = location.isEmpty()
                ? QObject::tr("No location info")
                : QObject::tr("Location: %1").arg(location);
            break;
        case OrganizeMode::ByYear:
            targetSubDir = dt.toString(QStringLiteral("yyyy"));
            reason = QObject::tr("Year: %1").arg(targetSubDir);
            break;
        case OrganizeMode::ByExtension:
            targetSubDir = extLower.isEmpty() ? sanitizeFilenameStem(QObject::tr("Other")) : extLower.toUpper();
            reason = QObject::tr("Format: .%1").arg(targetSubDir);
            break;
        case OrganizeMode::BySize: {
            constexpr qint64 k10MB = 10LL * 1024 * 1024;
            constexpr qint64 k200MB = 200LL * 1024 * 1024;
            const qint64 sz = fi.size();
            if (sz < k10MB) {
                targetSubDir = sanitizeFilenameStem(QObject::tr("Small"));
                reason = QObject::tr("Size: Small (< 10 MB)");
            } else if (sz <= k200MB) {
                targetSubDir = sanitizeFilenameStem(QObject::tr("Medium"));
                reason = QObject::tr("Size: Medium (10 - 200 MB)");
            } else {
                targetSubDir = sanitizeFilenameStem(QObject::tr("Large"));
                reason = QObject::tr("Size: Large (> 200 MB)");
            }
            break;
        }
        }

        if (!cleanCustomDir.isEmpty() && options.mode != OrganizeMode::CustomFolder) {
            targetSubDir = targetSubDir.isEmpty()
                ? cleanCustomDir
                : (cleanCustomDir + QLatin1Char('/') + targetSubDir);
        }

        QString targetFileName = fi.fileName();
        if (options.renameFiles) {
            ++renameCounter;
            QString stem = cleanRenameBase.isEmpty() ? fi.completeBaseName() : cleanRenameBase;
            if (options.renameAddDate && dt.isValid()) {
                stem = dt.toString(QStringLiteral("yyyy-MM-dd")) + QLatin1Char('_') + stem;
            }
            if (!cleanRenameBase.isEmpty()) {
                stem += QStringLiteral("_%1").arg(renameCounter, 3, 10, QLatin1Char('0'));
            }
            targetFileName = extLower.isEmpty() ? stem : (stem + QLatin1Char('.') + fi.suffix());
        }

        const QString destDir = targetSubDir.isEmpty()
            ? baseDestRoot
            : (baseDestRoot + QLatin1Char('/') + targetSubDir);
        const QString desiredDest = destDir + QLatin1Char('/') + targetFileName;
        if (QDir::cleanPath(desiredDest) == QDir::cleanPath(src)) {
            continue;
        }

        const bool isSelfCaseRename = QFileInfo::exists(desiredDest) &&
            QDir::cleanPath(desiredDest) != QDir::cleanPath(src) &&
            (QFileInfo(desiredDest) == QFileInfo(src));
        if (options.conflictPolicy == OrganizeConflictPolicy::SkipExisting &&
            ((QFileInfo::exists(desiredDest) && !isSelfCaseRename) || reserved.contains(desiredDest))) {
            continue;
        }

        const QString finalDest = uniqueDestinationPath(desiredDest, reserved, options.copyInsteadOfMove ? QString() : src);
        plan.append({src, finalDest, reason, fi.size()});
    }

    return plan;
}

QList<MovePlanItem> FolderStudioEngine::planTreeOrganization(const QString &rootFolder,
                                                             OrganizeMode mode,
                                                             bool recursive,
                                                             const std::atomic<bool> &cancelFlag)
{
    OrganizeOptions opts;
    opts.mode = mode;
    opts.recursive = recursive;
    return planTreeOrganization(rootFolder, opts, cancelFlag);
}

QList<MovePlanItem> FolderStudioEngine::planTreeOrganization(const QString &rootFolder,
                                                             const OrganizeOptions &options,
                                                             const std::atomic<bool> &cancelFlag)
{
    const QStringList files = collectFiles(rootFolder, options.recursive, cancelFlag);
    return planOrganizationForFiles(rootFolder, files, options, cancelFlag);
}

namespace {

bool matchesRenameFilter(FileCategory cat, const QString &extLower, RenameCategoryFilter filter)
{
    switch (filter) {
    case RenameCategoryFilter::AllFiles:
        return true;
    case RenameCategoryFilter::Images:
        return cat == FileCategory::Image;
    case RenameCategoryFilter::Documents:
        return cat == FileCategory::Text || cat == FileCategory::Pdf || cat == FileCategory::Office;
    case RenameCategoryFilter::Media:
        return cat == FileCategory::Media;
    case RenameCategoryFilter::Audio:
        return cat == FileCategory::Media && studioAudioExts().contains(extLower);
    case RenameCategoryFilter::Video:
        return cat == FileCategory::Media && studioVideoExts().contains(extLower);
    case RenameCategoryFilter::Archives:
        return cat == FileCategory::Archive;
    case RenameCategoryFilter::Other:
        return cat == FileCategory::Unknown;
    }
    return true;
}

QString sanitizePreservingSpaces(const QString &raw)
{
    QString s = raw.trimmed();
    static const QRegularExpression badChars(QStringLiteral(R"([\\/:*?"<>|\r\n\t]+)"));
    s.replace(badChars, QStringLiteral(" "));
    static const QRegularExpression multiSpace(QStringLiteral(R"( {2,})"));
    s.replace(multiSpace, QStringLiteral(" "));
    static const QRegularExpression multiUnder(QStringLiteral(R"(_{2,})"));
    s.replace(multiUnder, QStringLiteral("_"));
    static const QRegularExpression multiDash(QStringLiteral(R"(-{2,})"));
    s.replace(multiDash, QStringLiteral("-"));
    while (!s.isEmpty() && (s.startsWith(QLatin1Char('_')) || s.startsWith(QLatin1Char('-')) ||
                            s.startsWith(QLatin1Char('.')) || s.startsWith(QLatin1Char(' ')))) {
        s.remove(0, 1);
    }
    while (!s.isEmpty() && (s.endsWith(QLatin1Char('_')) || s.endsWith(QLatin1Char('-')) ||
                            s.endsWith(QLatin1Char('.')) || s.endsWith(QLatin1Char(' ')))) {
        s.chop(1);
    }
    if (s.length() > 80) s = s.left(80).trimmed();
    return s;
}

QDateTime resolveRenameDate(const QString &filePath, const QFileInfo &fi, RenameDateSource source)
{
    if (source == RenameDateSource::FileModified) {
        return fi.lastModified();
    }
    if (source == RenameDateSource::FileCreated) {
        const QDateTime birth = fi.birthTime();
        return birth.isValid() ? birth : fi.lastModified();
    }

    // AutoMetadata: prefer internal EXIF / PDF creation date, then filesystem birth/modified
    QString dummyTitle;
    QDateTime internalDate;
    FolderStudioEngine::extractInternalMetadata(filePath, dummyTitle, internalDate);
    if (internalDate.isValid()) return internalDate;
    const QDateTime birth = fi.birthTime();
    return birth.isValid() ? birth : fi.lastModified();
}

QString formatCounterToken(int counter, RenameNumberStyle style)
{
    switch (style) {
    case RenameNumberStyle::None:
        return QString();
    case RenameNumberStyle::Plain:
        return QString::number(counter);
    case RenameNumberStyle::Pad2:
        return QStringLiteral("%1").arg(counter, 2, 10, QLatin1Char('0'));
    case RenameNumberStyle::Pad3:
        return QStringLiteral("%1").arg(counter, 3, 10, QLatin1Char('0'));
    }
    return QString();
}

QString toTitleCaseStem(const QString &input)
{
    QString out = input.toLower();
    bool newWord = true;
    for (int i = 0; i < out.size(); ++i) {
        const QChar ch = out.at(i);
        if (ch.isLetterOrNumber()) {
            if (newWord && ch.isLetter()) {
                out[i] = ch.toUpper();
            }
            newWord = false;
        } else {
            newWord = true;
        }
    }
    return out;
}

} // namespace

QList<MovePlanItem> FolderStudioEngine::planBatchRename(const QString &rootFolder,
                                                        const BatchRenameOptions &options,
                                                        const std::atomic<bool> &cancelFlag)
{
    QList<MovePlanItem> plan;
    QStringList files = collectFiles(rootFolder, options.recursive, cancelFlag);
    files.sort(Qt::CaseInsensitive);
    QSet<QString> reserved;

    QRegularExpression rx;
    if (options.useRegex && !options.findText.isEmpty()) {
        rx = QRegularExpression(options.findText);
    }

    const QString sep = options.separator.isEmpty() ? QStringLiteral("_") : options.separator;
    const bool keepSpaces = (sep == QLatin1String(" ")) ||
                            (options.mode == RenameMode::FormatCase && options.caseStyle != RenameCaseStyle::CleanSpaces) ||
                            (options.mode == RenameMode::FindReplace) ||
                            (options.mode == RenameMode::CustomPattern && options.pattern.contains(QLatin1Char(' ')));

    int counter = 1;
    for (const QString &src : files) {
        if (cancelFlag.load(std::memory_order_relaxed)) break;

        const QFileInfo fi(src);
        const QString extLower = fi.suffix().toLower();
        const FileCategory cat = PluginManager::categorizeFile(src);
        if (!matchesRenameFilter(cat, extLower, options.categoryFilter)) {
            continue;
        }

        const QString origStem = fi.completeBaseName();
        const QString ext = fi.suffix();
        QString newStem = origStem;
        QString reason = QObject::tr("Batch rename");

        switch (options.mode) {
        case RenameMode::NameAndNumber: {
            const QString core = options.baseName.trimmed().isEmpty() ? origStem : options.baseName.trimmed();
            QStringList parts;

            QString dateStr;
            if (options.datePosition != RenameDatePosition::None) {
                const QDateTime dt = resolveRenameDate(src, fi, options.dateSource);
                if (dt.isValid()) dateStr = dt.toString(QStringLiteral("yyyy-MM-dd"));
            }

            if (options.datePosition == RenameDatePosition::Prefix && !dateStr.isEmpty()) {
                parts << dateStr;
            }
            parts << core;
            if (options.datePosition == RenameDatePosition::Suffix && !dateStr.isEmpty()) {
                parts << dateStr;
            }
            const QString numStr = formatCounterToken(counter, options.numberStyle);
            if (!numStr.isEmpty()) {
                parts << numStr;
            }
            newStem = parts.join(sep);
            reason = QObject::tr("Name + sequence");
            break;
        }

        case RenameMode::AddDate: {
            const QDateTime dt = resolveRenameDate(src, fi, options.dateSource);
            const QString dateStr = dt.isValid() ? dt.toString(QStringLiteral("yyyy-MM-dd")) : QString();
            if (!dateStr.isEmpty()) {
                if (options.datePosition == RenameDatePosition::Suffix) {
                    newStem = origStem + sep + dateStr;
                } else {
                    newStem = dateStr + sep + origStem;
                }
                reason = QObject::tr("Added date (%1)").arg(dateStr);
            }
            break;
        }

        case RenameMode::FindReplace: {
            if (!options.findText.isEmpty()) {
                if (options.useRegex) {
                    if (rx.isValid()) newStem.replace(rx, options.replaceText);
                } else {
                    newStem.replace(options.findText, options.replaceText);
                }
                reason = QObject::tr("Find & replace");
            }
            break;
        }

        case RenameMode::FormatCase: {
            switch (options.caseStyle) {
            case RenameCaseStyle::Lowercase:
                newStem = origStem.toLower();
                reason = QObject::tr("Lowercase");
                break;
            case RenameCaseStyle::Uppercase:
                newStem = origStem.toUpper();
                reason = QObject::tr("Uppercase");
                break;
            case RenameCaseStyle::TitleCase:
                newStem = toTitleCaseStem(origStem);
                reason = QObject::tr("Title Case");
                break;
            case RenameCaseStyle::CleanSpaces:
                newStem = sanitizeFilenameStem(origStem);
                reason = QObject::tr("Clean spaces");
                break;
            }
            break;
        }

        case RenameMode::CustomPattern: {
            if (!options.pattern.trimmed().isEmpty()) {
                newStem = options.pattern;
                QString internalTitle;
                QString cameraModel;
                QDateTime internalDate;
                const bool hasDateToken = newStem.contains(QLatin1String("{date}"));
                const bool needsMeta = newStem.contains(QLatin1String("{title}")) ||
                                       newStem.contains(QLatin1String("{camera}")) ||
                                       (hasDateToken && options.dateSource == RenameDateSource::AutoMetadata);
                if (needsMeta) {
                    extractInternalMetadata(src, internalTitle, internalDate, &cameraModel);
                }
                if (hasDateToken) {
                    if (options.dateSource != RenameDateSource::AutoMetadata) {
                        internalDate = resolveRenameDate(src, fi, options.dateSource);
                    } else if (!internalDate.isValid()) {
                        internalDate = fi.lastModified();
                    }
                }

                const QString cleanStem = sanitizeFilenameStem(origStem);
                const QString catName = categoryFolderName(cat);

                newStem.replace(QLatin1String("{name}"), origStem);
                newStem.replace(QLatin1String("{clean}"), cleanStem);
                newStem.replace(QLatin1String("{title}"), internalTitle.isEmpty() ? cleanStem : internalTitle);
                newStem.replace(QLatin1String("{camera}"), cameraModel);
                newStem.replace(QLatin1String("{date}"), internalDate.toString(QStringLiteral("yyyy-MM-dd")));
                newStem.replace(QLatin1String("{type}"), catName);
                newStem.replace(QLatin1String("{counter:03}"), QStringLiteral("%1").arg(counter, 3, 10, QLatin1Char('0')));
                newStem.replace(QLatin1String("{counter:02}"), QStringLiteral("%1").arg(counter, 2, 10, QLatin1Char('0')));
                newStem.replace(QLatin1String("{counter}"), QString::number(counter));
                newStem.replace(QLatin1String("{ext}"), ext);
            }

            if (!options.findText.isEmpty()) {
                if (options.useRegex) {
                    if (rx.isValid()) newStem.replace(rx, options.replaceText);
                } else {
                    newStem.replace(options.findText, options.replaceText);
                }
            }
            reason = QObject::tr("Custom pattern");
            break;
        }
        }

        newStem = keepSpaces ? sanitizePreservingSpaces(newStem) : sanitizeFilenameStem(newStem);
        if (newStem.isEmpty()) newStem = origStem;

        const QString newFileName = ext.isEmpty() ? newStem : (newStem + QLatin1Char('.') + ext);
        const QString desiredDest = fi.absolutePath() + QLatin1Char('/') + newFileName;
        ++counter;

        if (QDir::cleanPath(desiredDest) == QDir::cleanPath(src)) {
            continue;
        }
        const QString uniqueDest = uniqueDestinationPath(desiredDest, reserved, src);
        plan.append({src, uniqueDest, reason, fi.size()});
    }

    return plan;
}

QList<CleanupItem> FolderStudioEngine::scanCleanup(const QString &rootFolder,
                                                   bool recursive,
                                                   const std::atomic<bool> &cancelFlag)
{
    QList<CleanupItem> items;
    if (rootFolder.isEmpty() || !QDir(rootFolder).exists()) return items;
    if (!isAllowedStudioFolder(rootFolder)) return items;

    static const QSet<QString> junkNames = {
        QStringLiteral("thumbs.db"), QStringLiteral(".ds_store"), QStringLiteral("desktop.ini")
    };
    static const QSet<QString> junkSuffixes = {
        QStringLiteral("tmp"), QStringLiteral("bak"), QStringLiteral("thm"),
        QStringLiteral("swp"), QStringLiteral("swo"), QStringLiteral("url"),
        QStringLiteral("sfv")
    };

    const QDir rootDir(rootFolder);
    const QString rootClean = QDir::cleanPath(rootFolder);
    const QDirIterator::IteratorFlags flags = recursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags;
    QDirIterator it(rootFolder, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, flags);
    QStringList subDirs;
    while (it.hasNext()) {
        if (cancelFlag.load(std::memory_order_relaxed)) return items;
        const QString p = it.next();
        const QFileInfo fi(p);
        const QString lowerName = fi.fileName().toLower();
        const QString rel = rootDir.relativeFilePath(p);

        // Always allow detecting .DS_Store, but skip hidden dot-directories (.git, .cache, etc.),
        // build/dependency directories, and mounted Windows/Linux OS system directories.
        const QStringList parts = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        bool skipProtectedPath = false;
        QString walkPath = rootClean;
        for (int i = 0; i < parts.size(); ++i) {
            const QString &seg = parts.at(i);
            const bool isLast = (i == parts.size() - 1);
            if (isIgnoredDirectorySegment(seg) || isWindowsSystemSegment(seg, walkPath) ||
                (looksLikeLinuxOsRoot(walkPath) && isLinuxRootSystemSegment(seg))) {
                skipProtectedPath = true;
                break;
            }
            if (seg.startsWith(QLatin1Char('.'))) {
                // Only permit .DS_Store as a leaf file; skip all other dotfiles and hidden folders
                if (!(isLast && !fi.isDir() && lowerName == QLatin1String(".ds_store"))) {
                    skipProtectedPath = true;
                    break;
                }
            }
            walkPath += QLatin1Char('/') + seg;
        }
        if (skipProtectedPath) continue;

        if (fi.isSymLink()) {
            if (!QFileInfo::exists(fi.symLinkTarget())) {
                items.append({p, CleanupKind::BrokenSymlink, 0});
            }
            continue;
        }
        if (fi.isDir()) {
            subDirs.append(p);
            continue;
        }

        const QString lowerExt = fi.suffix().toLower();
        if (junkNames.contains(lowerName) || junkSuffixes.contains(lowerExt) || lowerName.endsWith(QLatin1Char('~'))) {
            items.append({p, CleanupKind::TempJunk, fi.size()});
        } else if (fi.size() == 0 && classifyUserExtension(lowerExt) != FileCategory::Unknown) {
            // Only flag 0-byte files if they are genuine user media/document/archive files
            // (never code, lock files, __init__.py, .gitkeep, or system files)
            items.append({p, CleanupKind::ZeroByteFile, 0});
        }
    }

    // Check empty directories deepest-first (include QDir::System so broken symlinks/FIFOs/sockets are not ignored)
    std::sort(subDirs.begin(), subDirs.end(), [](const QString &a, const QString &b) {
        return a.length() > b.length();
    });
    for (const QString &d : subDirs) {
        if (cancelFlag.load(std::memory_order_relaxed)) return items;
        if (QDir(d).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty()) {
            items.append({d, CleanupKind::EmptyDir, 0});
        }
    }

    return items;
}

bool FolderStudioEngine::executeOrganizePlan(const QList<MovePlanItem> &plan,
                                             const QString &rootFolder,
                                             bool copyMode,
                                             bool pruneEmptyDirs,
                                             bool saveUndoManifest,
                                             int *outAppliedCount,
                                             QStringList *outErrors)
{
    int applied = 0;
    QJsonArray undoArray;
    QSet<QString> reserved;
    QSet<QString> touchedSourceDirs;
    QHash<QString, QHash<QString, QString>> renamedByDestDir;

    QSet<QString> createdDestDirs;
    auto recordCreatedDirs = [&](const QString &targetDir) {
        QString cur = QDir::cleanPath(targetDir);
        QStringList toCreate;
        while (!cur.isEmpty() && cur != QLatin1String("/") && !QDir(cur).exists()) {
            toCreate.append(cur);
            const int slash = cur.lastIndexOf(QLatin1Char('/'));
            if (slash <= 0) break;
            cur = cur.left(slash);
        }
        if (QDir().mkpath(targetDir)) {
            for (const QString &d : toCreate) {
                QString canon = QFileInfo(d).canonicalFilePath();
                if (canon.isEmpty()) canon = QDir::cleanPath(d);
                if (canon.endsWith(QLatin1Char('/')) && canon.size() > 1) canon.chop(1);
                if (!canon.isEmpty()) createdDestDirs.insert(canon);
            }
        }
    };

    auto restoreMtime = [](const QString &filePath, const QDateTime &mtime) {
        if (!mtime.isValid()) return;
        QFile dstFile(filePath);
        if (dstFile.open(QIODevice::ReadWrite)) {
            dstFile.setFileTime(mtime, QFileDevice::FileModificationTime);
            dstFile.close();
            return;
        }
        const QFileDevice::Permissions origPerms = dstFile.permissions();
        if (!(origPerms & QFileDevice::WriteOwner) && dstFile.setPermissions(origPerms | QFileDevice::WriteOwner)) {
            if (dstFile.open(QIODevice::ReadWrite)) {
                dstFile.setFileTime(mtime, QFileDevice::FileModificationTime);
                dstFile.close();
            }
            dstFile.setPermissions(origPerms);
        }
    };

    for (const MovePlanItem &item : plan) {
        if (item.sourcePath.isEmpty() || item.destPath.isEmpty()) continue;
        if (QDir::cleanPath(item.sourcePath) == QDir::cleanPath(item.destPath)) continue;

        // Guard against runtime collisions (e.g. disk changes after Dry-Run)
        const QString safeDest = uniqueDestinationPath(item.destPath, reserved, copyMode ? QString() : item.sourcePath);
        const QFileInfo destFi(safeDest);
        recordCreatedDirs(destFi.absolutePath());

        // Capture original modification timestamp before copying so Copy and cross-device Move preserve it
        const QDateTime origMtime = QFileInfo(item.sourcePath).lastModified();

        bool ok = false;
        if (copyMode) {
            ok = QFile::copy(item.sourcePath, safeDest);
        } else {
            const bool isCaseOnlySameFile = QFileInfo::exists(safeDest) &&
                QDir::cleanPath(item.sourcePath) != QDir::cleanPath(safeDest) &&
                (QFileInfo(item.sourcePath) == QFileInfo(safeDest));
            if (isCaseOnlySameFile) {
                // Two-step rename guarantees case-only renames work reliably on FAT/NTFS/exFAT
                const QString tmpCasePath = item.sourcePath + QStringLiteral(".bubez_case_tmp");
                if (QFile::rename(item.sourcePath, tmpCasePath)) {
                    ok = QFile::rename(tmpCasePath, safeDest);
                    if (!ok) {
                        QFile::rename(tmpCasePath, item.sourcePath);
                    }
                }
            } else {
                ok = QFile::rename(item.sourcePath, safeDest);
            }
            if (!ok && !isCaseOnlySameFile) {
                // Cross-device move fallback when destination is on another partition/drive
                if (QFile::copy(item.sourcePath, safeDest)) {
                    if (QFile::remove(item.sourcePath)) {
                        ok = true;
                    } else {
                        QFile::remove(safeDest);
                    }
                }
            }
        }

        if (ok && origMtime.isValid()) {
            restoreMtime(safeDest, origMtime);
        }

        if (ok) {
            ++applied;
            if (!copyMode) {
                const QString srcName = QFileInfo(item.sourcePath).fileName();
                const QString dstName = destFi.fileName();
                if (srcName.compare(dstName, Qt::CaseInsensitive) != 0) {
                    renamedByDestDir[destFi.absolutePath()].insert(srcName.toLower(), dstName);
                }
                touchedSourceDirs.insert(QFileInfo(item.sourcePath).absolutePath());
            }
            if (!copyMode && saveUndoManifest) {
                QJsonObject obj;
                obj.insert(QStringLiteral("from"), item.sourcePath);
                obj.insert(QStringLiteral("to"), safeDest);
                undoArray.append(obj);
            }
        } else if (outErrors) {
            outErrors->append(copyMode
                ? QObject::tr("Failed to copy '%1' -> '%2'").arg(item.sourcePath, safeDest)
                : QObject::tr("Failed to move '%1' -> '%2'").arg(item.sourcePath, safeDest));
        }
    }

    // Update filename references inside any existing .m3u / .m3u8 playlists in destination folders
    // when audio tracks were renamed during organization (move mode only, with undo backup).
    QJsonArray playlistBackups;
    for (auto dirIt = renamedByDestDir.cbegin(); dirIt != renamedByDestDir.cend(); ++dirIt) {
        const QDir dstDir(dirIt.key());
        const QFileInfoList playlists = dstDir.entryInfoList(
            {QStringLiteral("*.m3u"), QStringLiteral("*.m3u8")},
            QDir::Files | QDir::NoDotAndDotDot);
        for (const QFileInfo &pfi : playlists) {
            QFile pf(pfi.absoluteFilePath());
            if (!pf.open(QIODevice::ReadOnly)) continue;
            const QString content = QString::fromUtf8(pf.readAll());
            pf.close();

            const QString eol = content.contains(QStringLiteral("\r\n")) ? QStringLiteral("\r\n") : QStringLiteral("\n");
            const bool hadTrailingNewline = content.endsWith(QLatin1Char('\n'));
            QStringList lines = content.split(QRegularExpression(QStringLiteral("\r?\n")));
            if (hadTrailingNewline && !lines.isEmpty() && lines.last().isEmpty()) {
                lines.removeLast();
            }

            bool modified = false;
            for (QString &line : lines) {
                const QString trimmed = line.trimmed();
                if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) continue;
                const int lastSlash = qMax(trimmed.lastIndexOf(QLatin1Char('/')), trimmed.lastIndexOf(QLatin1Char('\\')));
                const QString prefix = (lastSlash >= 0) ? trimmed.left(lastSlash + 1) : QString();
                const QString base = (lastSlash >= 0) ? trimmed.mid(lastSlash + 1) : trimmed;
                const auto mapIt = dirIt.value().constFind(base.toLower());
                if (mapIt != dirIt.value().constEnd() && base != mapIt.value()) {
                    line = prefix + mapIt.value();
                    modified = true;
                }
            }
            if (modified) {
                QString outText = lines.join(eol);
                if (hadTrailingNewline) outText += eol;
                QSaveFile sf(pfi.absoluteFilePath());
                if (sf.open(QIODevice::WriteOnly)) {
                    sf.write(outText.toUtf8());
                    if (sf.commit() && saveUndoManifest) {
                        QJsonObject pb;
                        pb.insert(QStringLiteral("path"), pfi.absoluteFilePath());
                        pb.insert(QStringLiteral("content"), content);
                        playlistBackups.append(pb);
                    }
                }
            }
        }
    }

    auto normalizeRootKey = [](const QString &dirPath) -> QString {
        if (dirPath.trimmed().isEmpty()) return QString();
        QString canon = QFileInfo(dirPath).canonicalFilePath();
        if (canon.isEmpty()) canon = QDir::cleanPath(dirPath);
        if (canon.endsWith(QLatin1Char('/')) && canon.size() > 1) canon.chop(1);
        return canon;
    };

    if (!copyMode && saveUndoManifest && !undoArray.isEmpty()) {
        QMutexLocker undoLock(&g_undoManifestMutex);
        // Append transaction onto a multi-level, folder-scoped undo stack (up to 20 transactions)
        QJsonArray stack;
        QFile inF(undoManifestPath());
        if (inF.open(QIODevice::ReadOnly)) {
            const QJsonDocument prevDoc = QJsonDocument::fromJson(inF.readAll());
            inF.close();
            if (prevDoc.isObject() && prevDoc.object().value(QStringLiteral("stack")).isArray()) {
                stack = prevDoc.object().value(QStringLiteral("stack")).toArray();
            } else if (prevDoc.isArray() && !prevDoc.array().isEmpty()) {
                // Upgrade legacy single-level manifest transparently
                QJsonObject legacyTx;
                legacyTx.insert(QStringLiteral("root"), QString());
                legacyTx.insert(QStringLiteral("moves"), prevDoc.array());
                stack.append(legacyTx);
            }
        }

        QJsonObject tx;
        tx.insert(QStringLiteral("root"), normalizeRootKey(rootFolder));
        tx.insert(QStringLiteral("moves"), undoArray);
        if (!createdDestDirs.isEmpty()) {
            QJsonArray createdArr;
            for (const QString &d : createdDestDirs) createdArr.append(d);
            tx.insert(QStringLiteral("createdDirs"), createdArr);
        }
        if (!playlistBackups.isEmpty()) {
            tx.insert(QStringLiteral("playlistBackups"), playlistBackups);
        }
        stack.append(tx);
        while (stack.size() > 20) {
            stack.removeFirst();
        }

        QJsonObject rootObj;
        rootObj.insert(QStringLiteral("version"), 2);
        rootObj.insert(QStringLiteral("stack"), stack);
        QSaveFile f(undoManifestPath());
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument(rootObj).toJson(QJsonDocument::Compact));
            f.commit();
        }
    }

    if (!copyMode && pruneEmptyDirs && !rootFolder.isEmpty() && !touchedSourceDirs.isEmpty()) {
        // Prune ONLY directories that actually lost moved files (walking upward strictly inside rootFolder)
        // so unrelated pre-existing empty directories created by the user are never deleted.
        const QString cleanRoot = normalizeRootKey(rootFolder);
        const QString rootPrefix = cleanRoot + QLatin1Char('/');
        QStringList dirs = touchedSourceDirs.values();
        std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) {
            return a.length() > b.length();
        });
        for (const QString &startDir : dirs) {
            QString curPath = normalizeRootKey(startDir);
            while (!curPath.isEmpty() && curPath != cleanRoot && curPath.startsWith(rootPrefix)) {
                QDir dir(curPath);
                if (!dir.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty()) {
                    break;
                }
                if (!dir.rmdir(curPath)) {
                    break;
                }
                const int slash = curPath.lastIndexOf(QLatin1Char('/'));
                if (slash <= 0) break;
                curPath = curPath.left(slash);
            }
        }
    }

    if (outAppliedCount) *outAppliedCount = applied;
    return applied > 0;
}

bool FolderStudioEngine::executeMovePlan(const QList<MovePlanItem> &plan,
                                         const QString &rootFolder,
                                         bool pruneEmptyDirs,
                                         bool saveUndoManifest,
                                         int *outAppliedCount,
                                         QStringList *outErrors)
{
    return executeOrganizePlan(plan, rootFolder, false, pruneEmptyDirs, saveUndoManifest, outAppliedCount, outErrors);
}

bool FolderStudioEngine::trashItems(const QStringList &paths, int *outTrashedCount, QStringList *outErrors)
{
    int count = 0;
    for (const QString &p : paths) {
        if (p.isEmpty()) continue;
        const QFileInfo fi(p);
        if (QFile::moveToTrash(p)) {
            ++count;
        } else if (fi.isSymLink() && QFile::remove(p)) {
            // Broken symlinks may fail moveToTrash() on some platforms; unlink directly as fallback
            ++count;
        } else if (fi.isDir() && QDir(p).rmdir(p)) {
            ++count;
        } else if (outErrors) {
            outErrors->append(QObject::tr("Could not trash '%1'").arg(p));
        }
    }
    if (outTrashedCount) *outTrashedCount = count;
    return count == paths.size();
}

bool FolderStudioEngine::canUndoLastOperation(const QString &rootFolder)
{
    QMutexLocker undoLock(&g_undoManifestMutex);
    QFile f(undoManifestPath());
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();

    QJsonArray stack;
    if (doc.isObject() && doc.object().value(QStringLiteral("stack")).isArray()) {
        stack = doc.object().value(QStringLiteral("stack")).toArray();
    } else if (doc.isArray() && !doc.array().isEmpty()) {
        return true; // Legacy single-level manifest
    }
    if (stack.isEmpty()) return false;
    if (rootFolder.trimmed().isEmpty()) return true;

    QString targetRoot = QFileInfo(rootFolder).canonicalFilePath();
    if (targetRoot.isEmpty()) targetRoot = QDir::cleanPath(rootFolder);
    if (targetRoot.endsWith(QLatin1Char('/')) && targetRoot.size() > 1) targetRoot.chop(1);

    for (int i = stack.size() - 1; i >= 0; --i) {
        const QJsonObject tx = stack.at(i).toObject();
        const QString txRoot = tx.value(QStringLiteral("root")).toString();
        if ((txRoot.isEmpty() || txRoot == targetRoot) &&
            !tx.value(QStringLiteral("moves")).toArray().isEmpty()) {
            return true;
        }
    }
    return false;
}

bool FolderStudioEngine::undoLastOperation(int *outRestoredCount,
                                           QStringList *outErrors,
                                           const QString &rootFolder)
{
    QMutexLocker undoLock(&g_undoManifestMutex);
    QFile f(undoManifestPath());
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();

    QJsonArray stack;
    if (doc.isObject() && doc.object().value(QStringLiteral("stack")).isArray()) {
        stack = doc.object().value(QStringLiteral("stack")).toArray();
    } else if (doc.isArray() && !doc.array().isEmpty()) {
        QJsonObject legacyTx;
        legacyTx.insert(QStringLiteral("root"), QString());
        legacyTx.insert(QStringLiteral("moves"), doc.array());
        stack.append(legacyTx);
    }
    if (stack.isEmpty()) return false;

    QString targetRoot;
    if (!rootFolder.trimmed().isEmpty()) {
        targetRoot = QFileInfo(rootFolder).canonicalFilePath();
        if (targetRoot.isEmpty()) targetRoot = QDir::cleanPath(rootFolder);
        if (targetRoot.endsWith(QLatin1Char('/')) && targetRoot.size() > 1) targetRoot.chop(1);
    }

    int txIdx = -1;
    for (int i = stack.size() - 1; i >= 0; --i) {
        const QJsonObject tx = stack.at(i).toObject();
        const QString txRoot = tx.value(QStringLiteral("root")).toString();
        if (targetRoot.isEmpty() || txRoot.isEmpty() || txRoot == targetRoot) {
            txIdx = i;
            break;
        }
    }
    if (txIdx < 0) return false;

    const QJsonObject activeTx = stack.at(txIdx).toObject();
    const QJsonArray arr = activeTx.value(QStringLiteral("moves")).toArray();
    int restored = 0;
    QJsonArray remainingMoves;
    QSet<QString> touchedDestDirs;

    // Restore any .m3u / .m3u8 playlist files that were rewritten during the move before moving them back
    const QJsonArray playlistBackups = activeTx.value(QStringLiteral("playlistBackups")).toArray();
    for (const QJsonValue &v : playlistBackups) {
        const QJsonObject pb = v.toObject();
        const QString plPath = pb.value(QStringLiteral("path")).toString();
        if (!plPath.isEmpty() && QFileInfo::exists(plPath)) {
            QSaveFile sf(plPath);
            if (sf.open(QIODevice::WriteOnly)) {
                sf.write(pb.value(QStringLiteral("content")).toString().toUtf8());
                sf.commit();
            }
        }
    }

    auto restoreMtime = [](const QString &filePath, const QDateTime &mtime) {
        if (!mtime.isValid()) return;
        QFile dstFile(filePath);
        if (dstFile.open(QIODevice::ReadWrite)) {
            dstFile.setFileTime(mtime, QFileDevice::FileModificationTime);
            dstFile.close();
            return;
        }
        const QFileDevice::Permissions origPerms = dstFile.permissions();
        if (!(origPerms & QFileDevice::WriteOwner) && dstFile.setPermissions(origPerms | QFileDevice::WriteOwner)) {
            if (dstFile.open(QIODevice::ReadWrite)) {
                dstFile.setFileTime(mtime, QFileDevice::FileModificationTime);
                dstFile.close();
            }
            dstFile.setPermissions(origPerms);
        }
    };

    // Restore in reverse order with cross-device fallback; preserve any failed/missing entries so the user can retry
    for (int i = arr.size() - 1; i >= 0; --i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QString origFrom = obj.value(QStringLiteral("from")).toString();
        const QString movedTo = obj.value(QStringLiteral("to")).toString();
        if (origFrom.isEmpty() || movedTo.isEmpty()) continue;
        if (!QFileInfo::exists(movedTo)) {
            remainingMoves.prepend(obj);
            if (outErrors) {
                outErrors->append(QObject::tr("Could not restore '%1' (destination file is currently unavailable)").arg(origFrom));
            }
            continue;
        }

        QDir().mkpath(QFileInfo(origFrom).absolutePath());
        const QDateTime origMtime = QFileInfo(movedTo).lastModified();

        bool ok = false;
        const bool isCaseOnlySameFile = QFileInfo::exists(origFrom) &&
            QDir::cleanPath(movedTo) != QDir::cleanPath(origFrom) &&
            (QFileInfo(movedTo) == QFileInfo(origFrom));
        if (isCaseOnlySameFile) {
            // Two-step rename guarantees case-only undo works reliably on FAT/NTFS/exFAT
            const QString tmpCasePath = movedTo + QStringLiteral(".bubez_case_tmp");
            if (QFile::rename(movedTo, tmpCasePath)) {
                ok = QFile::rename(tmpCasePath, origFrom);
                if (!ok) {
                    QFile::rename(tmpCasePath, movedTo);
                }
            }
        } else {
            ok = QFile::rename(movedTo, origFrom);
        }
        if (!ok && !isCaseOnlySameFile && !QFileInfo::exists(origFrom)) {
            // Cross-device restore fallback (e.g. moving back from USB/external partition to $HOME)
            if (QFile::copy(movedTo, origFrom)) {
                if (origMtime.isValid()) {
                    restoreMtime(origFrom, origMtime);
                }
                if (QFile::remove(movedTo)) {
                    ok = true;
                } else {
                    QFile::remove(origFrom);
                }
            }
        }

        if (ok) {
            ++restored;
            touchedDestDirs.insert(QDir::cleanPath(QFileInfo(movedTo).absolutePath()));
        } else {
            remainingMoves.prepend(obj);
            if (outErrors) {
                outErrors->append(QObject::tr("Could not restore '%1'").arg(origFrom));
            }
        }
    }

    // Remove ONLY empty destination directories that were created by this operation (never pre-existing user folders!)
    if (!touchedDestDirs.isEmpty()) {
        auto normalizeStopPath = [](const QString &p) -> QString {
            if (p.trimmed().isEmpty()) return {};
            QString c = QFileInfo(p).canonicalFilePath();
            if (c.isEmpty()) c = QDir::cleanPath(p);
            if (c.endsWith(QLatin1Char('/')) && c.size() > 1) c.chop(1);
            return c;
        };
        QSet<QString> allowedCreatedDirs;
        const QJsonArray createdArr = activeTx.value(QStringLiteral("createdDirs")).toArray();
        for (const QJsonValue &v : createdArr) {
            const QString d = normalizeStopPath(v.toString());
            if (!d.isEmpty()) allowedCreatedDirs.insert(d);
        }

        QString effectiveStopRoot = targetRoot;
        if (effectiveStopRoot.isEmpty()) {
            effectiveStopRoot = normalizeStopPath(activeTx.value(QStringLiteral("root")).toString());
        }
        const QString homeStop = normalizeStopPath(QDir::homePath());

        QStringList dirs = !allowedCreatedDirs.isEmpty() ? allowedCreatedDirs.values() : touchedDestDirs.values();
        std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) {
            return a.length() > b.length();
        });
        for (const QString &startDir : dirs) {
            QString curPath = normalizeStopPath(startDir);
            if (curPath.isEmpty() || curPath == homeStop ||
                curPath == QLatin1String("/") || curPath == QLatin1String("/media") ||
                curPath == QLatin1String("/mnt") || curPath == QLatin1String("/run/media") ||
                (!effectiveStopRoot.isEmpty() && curPath == effectiveStopRoot)) {
                continue;
            }
            if (!allowedCreatedDirs.isEmpty()) {
                // New manifest format: strictly prune only directories created during executeOrganizePlan()
                QDir d(curPath);
                if (d.exists() && d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty()) {
                    d.rmdir(curPath);
                }
            } else if (!effectiveStopRoot.isEmpty() && curPath.startsWith(effectiveStopRoot + QLatin1Char('/'))) {
                // Legacy manifest fallback: only prune strictly inside the source root
                while (!curPath.isEmpty() && curPath != effectiveStopRoot &&
                       curPath.startsWith(effectiveStopRoot + QLatin1Char('/'))) {
                    QDir d(curPath);
                    if (!d.exists()) break;
                    if (!d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty()) {
                        break;
                    }
                    if (!d.rmdir(curPath)) break;
                    const int slash = curPath.lastIndexOf(QLatin1Char('/'));
                    if (slash <= 0) break;
                    curPath = curPath.left(slash);
                }
            }
        }
    }

    if (remainingMoves.isEmpty()) {
        stack.removeAt(txIdx);
    } else {
        QJsonObject updatedTx = activeTx;
        updatedTx.insert(QStringLiteral("moves"), remainingMoves);
        stack.replace(txIdx, updatedTx);
    }

    if (stack.isEmpty()) {
        QFile::remove(undoManifestPath());
    } else {
        QJsonObject rootObj;
        rootObj.insert(QStringLiteral("version"), 2);
        rootObj.insert(QStringLiteral("stack"), stack);
        QSaveFile outF(undoManifestPath());
        if (outF.open(QIODevice::WriteOnly)) {
            outF.write(QJsonDocument(rootObj).toJson(QJsonDocument::Compact));
            outF.commit();
        }
    }
    if (outRestoredCount) *outRestoredCount = restored;
    return restored > 0;
}

bool FolderStudioEngine::isAllowedStudioFolder(const QString &folderPath, QString *outReason)
{
    if (folderPath.trimmed().isEmpty()) {
        if (outReason) *outReason = QObject::tr("No folder path specified.");
        return false;
    }

    QString canon = QFileInfo(folderPath).canonicalFilePath();
    if (canon.isEmpty()) {
        // Resolve symlinks on the nearest existing ancestor when the leaf path does not exist yet
        QString probe = QDir::cleanPath(folderPath);
        QStringList tail;
        while (!probe.isEmpty() && probe != QLatin1String("/") && !QFileInfo::exists(probe)) {
            const int slash = probe.lastIndexOf(QLatin1Char('/'));
            if (slash < 0) break;
            tail.prepend(probe.mid(slash + 1));
            probe = (slash == 0) ? QStringLiteral("/") : probe.left(slash);
        }
        QString resolvedAncestor = QFileInfo(probe).canonicalFilePath();
        if (resolvedAncestor.isEmpty()) resolvedAncestor = probe;
        canon = tail.isEmpty()
            ? resolvedAncestor
            : QDir::cleanPath(resolvedAncestor + QLatin1Char('/') + tail.join(QLatin1Char('/')));
    }
    if (canon.endsWith(QLatin1Char('/')) && canon.size() > 1) {
        canon.chop(1);
    }

    QString homeCanon = QFileInfo(QDir::homePath()).canonicalFilePath();
    if (homeCanon.isEmpty()) homeCanon = QDir::cleanPath(QDir::homePath());
    if (homeCanon.endsWith(QLatin1Char('/')) && homeCanon.size() > 1) {
        homeCanon.chop(1);
    }

    // 1. Check explicit user-data allowlist: $HOME (or subfolder), /media/..., /run/media/..., /mnt/...
    const bool inHome = (!homeCanon.isEmpty() && (canon == homeCanon || canon.startsWith(homeCanon + QLatin1Char('/'))));
    const bool inMedia = canon.startsWith(QStringLiteral("/media/"));
    const bool inRunMedia = canon.startsWith(QStringLiteral("/run/media/"));
    const bool inMnt = canon.startsWith(QStringLiteral("/mnt/"));

    if (!inHome && !inMedia && !inRunMedia && !inMnt) {
        if (outReason) {
            *outReason = QObject::tr("System or root directory '%1' is protected. Folder Studio only works inside your Home folder, /media, /run/media, or /mnt.").arg(canon);
        }
        return false;
    }

    // Determine relative segments inside the allowed root to check for hidden/OS folders
    QString relInsideRoot;
    QString basePrefix;
    if (inHome) {
        basePrefix = homeCanon;
        relInsideRoot = (canon == homeCanon) ? QString() : canon.mid(homeCanon.size() + 1);
    } else if (inRunMedia) {
        basePrefix = QStringLiteral("/run/media");
        relInsideRoot = canon.mid(basePrefix.size() + 1);
    } else if (inMedia) {
        basePrefix = QStringLiteral("/media");
        relInsideRoot = canon.mid(basePrefix.size() + 1);
    } else {
        basePrefix = QStringLiteral("/mnt");
        relInsideRoot = canon.mid(basePrefix.size() + 1);
    }

    const QStringList segments = relInsideRoot.split(QLatin1Char('/'), Qt::SkipEmptyParts);

    // 2. Block hidden dot-directories (e.g. ~/.config, ~/.local, ~/.cache, ~/.ssh, ~/.gnupg)
    // 3. Block Windows OS system directories on dual-boot / external drives
    // 4. Block secondary Linux OS system directories on dual-boot mounts
    QString walkPath = basePrefix;
    for (int i = 0; i < segments.size(); ++i) {
        const QString &seg = segments[i];
        if (seg.startsWith(QLatin1Char('.'))) {
            if (outReason) {
                *outReason = QObject::tr("Hidden configuration folder '%1' is protected from batch modifications.").arg(seg);
            }
            return false;
        }
        if (isWindowsSystemSegment(seg, walkPath)) {
            if (outReason) {
                *outReason = QObject::tr("Windows system folder '%1' is protected from modifications.").arg(seg);
            }
            return false;
        }
        if (looksLikeLinuxOsRoot(walkPath) && isLinuxRootSystemSegment(seg)) {
            if (outReason) {
                *outReason = QObject::tr("Mounted Linux system folder '%1/%2' is protected from modifications.")
                    .arg(QFileInfo(walkPath).fileName(), seg);
            }
            return false;
        }
        walkPath += QLatin1Char('/') + seg;
    }

    return true;
}

bool FolderStudioEngine::isAudioExtension(const QString &extLower)
{
    return studioAudioExts().contains(extLower.toLower());
}

bool FolderStudioEngine::isVideoExtension(const QString &extLower)
{
    return studioVideoExts().contains(extLower.toLower());
}

QByteArray FolderStudioEngine::extractFastEmbeddedCoverBytes(const QString &filePath)
{
    constexpr qint64 kMaxCoverBytes = 8LL * 1024 * 1024;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return {};

    const qint64 fileSize = f.size();
    const QByteArray magic = f.read(16);
    if (magic.size() < 10) return {};

    // 1. ID3v2 APIC / PIC (MP3)
    if (magic.startsWith("ID3")) {
        const uchar verMajor = static_cast<uchar>(magic[3]);
        const quint32 tagSize = readSyncSafe32(reinterpret_cast<const uchar *>(magic.constData() + 6));
        const qint64 tagEnd = qMin(fileSize, static_cast<qint64>(10) + static_cast<qint64>(tagSize));
        qint64 pos = 10;

        if (verMajor == 2) {
            int guard = 0;
            while (pos + 6 <= tagEnd && guard < 256) {
                ++guard;
                if (!f.seek(pos)) break;
                const QByteArray fhdr = f.read(6);
                if (fhdr.size() != 6 || fhdr[0] == '\0') break;
                const quint32 fsz = (static_cast<quint32>(static_cast<uchar>(fhdr[3])) << 16) |
                                    (static_cast<quint32>(static_cast<uchar>(fhdr[4])) << 8) |
                                    static_cast<quint32>(static_cast<uchar>(fhdr[5]));
                pos += 6;
                if (fsz == 0 || pos + static_cast<qint64>(fsz) > tagEnd) break;
                if (fhdr.startsWith("PIC") && fsz > 6 && static_cast<qint64>(fsz) <= kMaxCoverBytes) {
                    const QByteArray payload = f.read(fsz);
                    if (payload.size() <= 5) { pos += fsz; continue; }
                    // PIC: 1B encoding + 3B format + 1B picType + NUL-terminated description + image bytes
                    const uchar enc = static_cast<uchar>(payload[0]);
                    int off = 5;
                    if (enc == 1 || enc == 2) {
                        while (off + 1 < payload.size() && !(payload[off] == '\0' && payload[off + 1] == '\0')) off += 2;
                        off += 2;
                    } else {
                        while (off < payload.size() && payload[off] != '\0') ++off;
                        ++off;
                    }
                    if (off < payload.size()) return payload.mid(off);
                }
                pos += fsz;
            }
            return {};
        }

        if (verMajor == 3 || verMajor == 4) {
            if ((static_cast<uchar>(magic[5]) & 0x40) && pos + 4 <= tagEnd && f.seek(pos)) {
                const QByteArray extHdr = f.read(4);
                if (extHdr.size() == 4) {
                    const quint32 extSz = (verMajor == 4)
                        ? readSyncSafe32(reinterpret_cast<const uchar *>(extHdr.constData()))
                        : readBe32(reinterpret_cast<const uchar *>(extHdr.constData()));
                    const qint64 skip = (verMajor == 4) ? static_cast<qint64>(extSz) : (4 + static_cast<qint64>(extSz));
                    if (skip > 0 && pos + skip <= tagEnd) pos += skip;
                }
            }
            int guard = 0;
            while (pos + 10 <= tagEnd && guard < 256) {
                ++guard;
                if (!f.seek(pos)) break;
                const QByteArray fhdr = f.read(10);
                if (fhdr.size() != 10 || fhdr[0] == '\0') break;
                const quint32 fsz = (verMajor == 4)
                    ? readSyncSafe32(reinterpret_cast<const uchar *>(fhdr.constData() + 4))
                    : readBe32(reinterpret_cast<const uchar *>(fhdr.constData() + 4));
                const uchar flagsLo = static_cast<uchar>(fhdr[9]);
                pos += 10;
                if (fsz == 0 || pos + static_cast<qint64>(fsz) > tagEnd) break;
                if (fhdr.startsWith("APIC") && fsz > 16 && static_cast<qint64>(fsz) <= kMaxCoverBytes) {
                    QByteArray payload = f.read(fsz);
                    if (verMajor == 4 && (flagsLo & 0x01) && payload.size() > 4) payload = payload.mid(4);
                    if (payload.size() < 4) { pos += fsz; continue; }
                    // APIC: 1B enc + NUL-term MIME + 1B picType + NUL-term desc + image bytes
                    const uchar enc = static_cast<uchar>(payload[0]);
                    int off = 1;
                    while (off < payload.size() && payload[off] != '\0') ++off;
                    off += 2; // skip NUL + picType
                    if (enc == 1 || enc == 2) {
                        while (off + 1 < payload.size() && !(payload[off] == '\0' && payload[off + 1] == '\0')) off += 2;
                        off += 2;
                    } else {
                        while (off < payload.size() && payload[off] != '\0') ++off;
                        ++off;
                    }
                    if (off < payload.size()) return payload.mid(off);
                }
                pos += fsz;
            }
        }
        return {};
    }

    // 2. FLAC METADATA_BLOCK_PICTURE (block type 6)
    if (magic.startsWith("fLaC")) {
        qint64 pos = 4;
        int guard = 0;
        while (pos + 4 <= fileSize && guard < 64) {
            ++guard;
            if (!f.seek(pos)) break;
            const QByteArray bhdr = f.read(4);
            if (bhdr.size() != 4) break;
            const uchar b0 = static_cast<uchar>(bhdr[0]);
            const bool isLast = (b0 & 0x80) != 0;
            const uchar blockType = b0 & 0x7F;
            const quint32 blockLen = (static_cast<quint32>(static_cast<uchar>(bhdr[1])) << 16) |
                                     (static_cast<quint32>(static_cast<uchar>(bhdr[2])) << 8) |
                                     static_cast<quint32>(static_cast<uchar>(bhdr[3]));
            pos += 4;
            if (pos + static_cast<qint64>(blockLen) > fileSize) break;
            if (blockType == 6 && blockLen > 32 && static_cast<qint64>(blockLen) <= kMaxCoverBytes) {
                const QByteArray blk = f.read(blockLen);
                const uchar *d = reinterpret_cast<const uchar *>(blk.constData());
                qint64 off = 4; // picture type
                if (off + 4 > blk.size()) return {};
                const quint32 mimeLen = readBe32(d + off);
                off += 4 + static_cast<qint64>(mimeLen);
                if (off + 4 > blk.size()) return {};
                const quint32 descLen = readBe32(d + off);
                off += 4 + static_cast<qint64>(descLen) + 16; // + width/height/depth/colors
                if (off + 4 > blk.size()) return {};
                const quint32 dataLen = readBe32(d + off);
                off += 4;
                if (dataLen > 0 && off + static_cast<qint64>(dataLen) <= blk.size()) {
                    return blk.mid(static_cast<int>(off), static_cast<int>(dataLen));
                }
            }
            pos += blockLen;
            if (isLast) break;
        }
        return {};
    }

    // 3. MP4 / M4A covr atom (moov -> udta -> meta -> ilst -> covr -> data)
    if (magic.size() >= 12 && magic.mid(4, 4) == "ftyp") {
        std::function<QByteArray(qint64, qint64, int)> findCovr = [&](qint64 start, qint64 end, int depth) -> QByteArray {
            if (depth > 5) return {};
            qint64 pos = start;
            int guard = 0;
            while (pos + 8 <= end && guard < 128) {
                ++guard;
                if (!f.seek(pos)) break;
                const QByteArray ahdr = f.read(8);
                if (ahdr.size() != 8) break;
                qint64 atomSize = readBe32(reinterpret_cast<const uchar *>(ahdr.constData()));
                const QByteArray atomType = ahdr.mid(4, 4);
                qint64 headerLen = 8;
                if (atomSize == 0) atomSize = end - pos;
                else if (atomSize == 1 && pos + 16 <= end) {
                    const QByteArray ext = f.read(8);
                    if (ext.size() != 8) break;
                    atomSize = (static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData()))) << 32) |
                               static_cast<qint64>(readBe32(reinterpret_cast<const uchar *>(ext.constData() + 4)));
                    headerLen = 16;
                }
                if (atomSize < headerLen || atomSize > end - pos) break;

                if (atomType == "moov" || atomType == "udta" || atomType == "ilst") {
                    const QByteArray res = findCovr(pos + headerLen, pos + atomSize, depth + 1);
                    if (!res.isEmpty()) return res;
                } else if (atomType == "meta" && atomSize > headerLen + 4) {
                    const QByteArray res = findCovr(pos + headerLen + 4, pos + atomSize, depth + 1);
                    if (!res.isEmpty()) return res;
                } else if (atomType == "covr" && atomSize > headerLen + 16 && atomSize <= kMaxCoverBytes) {
                    if (f.seek(pos + headerLen)) {
                        const QByteArray body = f.read(atomSize - headerLen);
                        if (body.size() > 16 && body.mid(4, 4) == "data") {
                            const quint32 dsz = readBe32(reinterpret_cast<const uchar *>(body.constData()));
                            if (dsz > 16 && dsz <= static_cast<quint32>(body.size())) {
                                return body.mid(16, static_cast<int>(dsz - 16));
                            }
                        }
                    }
                }
                pos += atomSize;
            }
            return {};
        };
        return findCovr(0, fileSize, 0);
    }

    return {};
}

QStringList FolderStudioEngine::listAudioFolderExtraFiles(const QString &dirPath)
{
    QStringList extras;
    if (dirPath.isEmpty()) return extras;
    const QDir dir(dirPath);
    if (!dir.exists()) return extras;

    // 1. Direct non-audio regular files inside the folder
    const QFileInfoList directFiles = dir.entryInfoList(
        QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &fi : directFiles) {
        if (!isAudioExtension(fi.suffix().toLower())) {
            extras.append(fi.absoluteFilePath());
        }
    }

    // 2. Non-audio child subdirectories (e.g. Scans/, Artwork/, Covers/, Booklet/)
    // Skip any child directory that contains audio files (those are separate album/disc folders).
    const QFileInfoList subDirs = dir.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &subFi : subDirs) {
        if (isIgnoredDirectorySegment(subFi.fileName())) continue;
        bool subHasAudio = false;
        bool subTooLarge = false;
        QStringList subExtras;
        QDirIterator it(subFi.absoluteFilePath(),
                        QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const QFileInfo f = it.fileInfo();
            if (isAudioExtension(f.suffix().toLower())) {
                subHasAudio = true;
                break;
            }
            subExtras.append(f.absoluteFilePath());
            if (subExtras.size() > 300) {
                subTooLarge = true;
                break;
            }
        }
        if (!subHasAudio && !subTooLarge && !subExtras.isEmpty()) {
            std::sort(subExtras.begin(), subExtras.end(), [](const QString &a, const QString &b) {
                return a.localeAwareCompare(b) < 0;
            });
            extras.append(subExtras);
        }
    }

    return extras;
}

QVector<AudioGroupCluster> FolderStudioEngine::buildAudioClusters(const QVector<WizardFileRecord> &records,
                                                                  const QString &scanRoot)
{
    QVector<AudioGroupCluster> result;
    if (records.isEmpty()) return result;

    QString rootClean = QFileInfo(scanRoot).canonicalFilePath();
    if (rootClean.isEmpty()) rootClean = QDir::cleanPath(scanRoot);

    // Helper: sort track records inside a cluster by disc, track number, and filename
    auto sortTrackIndices = [&records](QVector<int> &indices) {
        std::sort(indices.begin(), indices.end(), [&records](int a, int b) {
            const WizardFileRecord &ra = records[a];
            const WizardFileRecord &rb = records[b];
            const int da = ra.discNumber > 0 ? ra.discNumber : 1;
            const int db = rb.discNumber > 0 ? rb.discNumber : 1;
            if (da != db) return da < db;
            const int ta = ra.trackNumber > 0 ? ra.trackNumber : 999999;
            const int tb = rb.trackNumber > 0 ? rb.trackNumber : 999999;
            if (ta != tb) return ta < tb;
            return ra.fileNameLower.localeAwareCompare(rb.fileNameLower) < 0;
        });
    };

    // Helper: build a fully populated AudioGroupCluster with tag & cover health metrics
    auto finalizeCluster = [&records, &sortTrackIndices, &scanRoot](const QString &id,
                                                         AudioClusterKind kind,
                                                         QVector<int> indices,
                                                         const QString &forcedSourceFolder) -> AudioGroupCluster {
        sortTrackIndices(indices);
        AudioGroupCluster c;
        c.id = id;
        c.kind = kind;
        c.sourceFolder = forcedSourceFolder;

        QHash<QString, int> artistCounts;
        QHash<QString, int> albumArtistCounts;
        QHash<QString, int> albumCounts;
        QHash<QString, int> yearCounts;
        QSet<QString> uniqueArtistsLower;
        QSet<QString> uniqueParentDirs;

        int withTitle = 0;
        int withArtist = 0;
        int withAlbum = 0;
        int withYear = 0;
        int withTrackNum = 0;
        int withEmbeddedCover = 0;

        c.paths.reserve(indices.size());
        for (int idx : indices) {
            const WizardFileRecord &r = records[idx];
            c.paths.append(r.path);
            if (!r.parentDirPath.isEmpty()) uniqueParentDirs.insert(r.parentDirPath);
            if (!r.title.isEmpty()) ++withTitle;
            const QString effArtist = !r.albumArtist.isEmpty() ? r.albumArtist : r.artist;
            if (!effArtist.isEmpty()) {
                ++withArtist;
                artistCounts[r.artist.isEmpty() ? r.albumArtist : r.artist] += 1;
                uniqueArtistsLower.insert(effArtist.toLower());
            }
            if (!r.albumArtist.isEmpty()) albumArtistCounts[r.albumArtist] += 1;
            if (!r.album.isEmpty()) {
                ++withAlbum;
                albumCounts[r.album] += 1;
            }
            if (!r.year.isEmpty()) {
                ++withYear;
                yearCounts[r.year] += 1;
            }
            if (r.trackNumber > 0) ++withTrackNum;
            if (r.hasEmbeddedCover) {
                ++withEmbeddedCover;
                c.hasEmbeddedCover = true;
            }
            if (c.coverPath.isEmpty() && !r.folderCoverPath.isEmpty()) {
                c.coverPath = r.folderCoverPath;
            }
        }

        if (c.sourceFolder.isEmpty() && uniqueParentDirs.size() == 1) {
            c.sourceFolder = *uniqueParentDirs.constBegin();
        }

        auto mostFrequent = [](const QHash<QString, int> &counts) -> QString {
            QString best;
            int bestN = 0;
            for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
                if (it.value() > bestN) {
                    bestN = it.value();
                    best = it.key();
                }
            }
            return best;
        };

        const QString topAlbumArtist = mostFrequent(albumArtistCounts);
        const QString topArtist = mostFrequent(artistCounts);
        c.album = mostFrequent(albumCounts);
        c.year = mostFrequent(yearCounts);
        c.artist = !topAlbumArtist.isEmpty() ? topAlbumArtist : topArtist;

        // Evaluate unified 3-dot audio health & compilation classification via AudioAlbumAuditor FIRST
        QVector<const WizardFileRecord *> recPtrs;
        recPtrs.reserve(indices.size());
        for (int idx : indices) recPtrs.append(&records[idx]);
        evaluateAudioGroupHealth(c, recPtrs, scanRoot);

        // Apply authoritative artist after AudioAlbumAuditor has resolved true vs false compilation
        if (c.isCompilation) {
            c.artist = topAlbumArtist.isEmpty() ? QObject::tr("Various Artists") : topAlbumArtist;
        } else {
            c.artist = (!topAlbumArtist.isEmpty()
                        && topAlbumArtist.compare(QLatin1String("Various Artists"), Qt::CaseInsensitive) != 0)
                ? topAlbumArtist
                : topArtist;
        }

        // Display label
        if (kind == AudioClusterKind::Singles) {
            c.label = QObject::tr("Singles / No Album");
        } else if (kind == AudioClusterKind::Recordings) {
            c.label = QObject::tr("Recordings & Voice Notes");
        } else if (kind == AudioClusterKind::FolderGroup) {
            const QString folderName = !c.sourceFolder.isEmpty() ? QFileInfo(c.sourceFolder).fileName() : QObject::tr("Untagged Folder");
            if (!c.artist.isEmpty() && !c.album.isEmpty()) {
                c.label = c.year.isEmpty()
                    ? QStringLiteral("%1 — %2").arg(c.artist, c.album)
                    : QStringLiteral("%1 — %2 (%3)").arg(c.artist, c.album, c.year);
            } else {
                c.label = folderName;
                if (c.album.isEmpty()) c.album = folderName;
            }
        } else {
            const QString dispArtist = c.artist.isEmpty() ? QObject::tr("Unknown Artist") : c.artist;
            const QString dispAlbum = c.album.isEmpty() ? QObject::tr("Unknown Album") : c.album;
            c.label = c.year.isEmpty()
                ? QStringLiteral("%1 — %2").arg(dispArtist, dispAlbum)
                : QStringLiteral("%1 — %2 (%3)").arg(dispArtist, dispAlbum, c.year);
        }

        return c;
    };

    // Step 1: Partition files by parent directory to respect existing folder grouping
    QHash<QString, QVector<int>> byDir;
    for (int i = 0; i < records.size(); ++i) {
        QString dir = QFileInfo(records[i].parentDirPath).canonicalFilePath();
        if (dir.isEmpty()) dir = records[i].parentDirPath;
        byDir[dir].append(i);
    }

    QVector<AudioGroupCluster> albumClusters;
    QHash<QString, QVector<int>> looseAlbumBuckets; // key = normalized album key for loose/single-dir-item tracks
    QVector<int> singlesIndices;
    QVector<int> recordingIndices;

    for (auto it = byDir.constBegin(); it != byDir.constEnd(); ++it) {
        const QString &dirPath = it.key();
        const QVector<int> &idxs = it.value();
        const bool isSubfolder = (!dirPath.isEmpty() && dirPath != rootClean);

        if (isSubfolder && idxs.size() >= 2) {
            // Subfolder with 2+ audio tracks: inspect whether it holds one album/group or multiple tagged albums
            QHash<QString, QVector<int>> byAlbumInDir;
            QVector<int> untaggedInDir;
            for (int idx : idxs) {
                const QString albKey = records[idx].album.trimmed().toLower();
                if (albKey.isEmpty()) untaggedInDir.append(idx);
                else byAlbumInDir[albKey].append(idx);
            }

            // Determine whether this subfolder genuinely holds multiple distinct full albums
            // (e.g. Downloads/Music/ dump) vs a single bonus/compilation/partially-tagged album folder.
            int multiTrackAlbumCount = 0;
            QSet<QString> albumArtistsInDir;
            for (auto ait = byAlbumInDir.constBegin(); ait != byAlbumInDir.constEnd(); ++ait) {
                if (ait.value().size() >= 2) {
                    ++multiTrackAlbumCount;
                }
                for (int idx : ait.value()) {
                    const QString art = (!records[idx].albumArtist.isEmpty()
                                         ? records[idx].albumArtist
                                         : records[idx].artist).trimmed().toLower();
                    if (!art.isEmpty()) albumArtistsInDir.insert(art);
                }
            }
            const bool isMixedDumpFolder = (multiTrackAlbumCount >= 2 &&
                                            (albumArtistsInDir.size() >= 2 || idxs.size() >= 10));

            if (isMixedDumpFolder) {
                // Multiple distinct multi-track albums live inside the same subfolder (e.g. Downloads/Music/).
                // Do not duplicate shared dump-folder extra files across every split cluster.
                for (auto ait = byAlbumInDir.constBegin(); ait != byAlbumInDir.constEnd(); ++ait) {
                    const QString cid = QStringLiteral("dir:%1|alb:%2").arg(dirPath, ait.key());
                    AudioGroupCluster cl = finalizeCluster(cid, AudioClusterKind::Album, ait.value(), dirPath);
                    cl.ungroupedAudioInFolder = idxs.size() - ait.value().size();
                    if (cl.ungroupedAudioInFolder > 0) {
                        cl.folderSafetyNote = QObject::tr("%1 other track(s) in same folder").arg(cl.ungroupedAudioInFolder);
                    }
                    albumClusters.append(cl);
                }
                if (untaggedInDir.size() >= 2) {
                    const QString cid = QStringLiteral("dir:%1|untagged").arg(dirPath);
                    AudioGroupCluster cl = finalizeCluster(cid, AudioClusterKind::FolderGroup, untaggedInDir, dirPath);
                    cl.ungroupedAudioInFolder = idxs.size() - untaggedInDir.size();
                    if (cl.ungroupedAudioInFolder > 0) {
                        cl.folderSafetyNote = QObject::tr("%1 other track(s) in same folder").arg(cl.ungroupedAudioInFolder);
                    }
                    albumClusters.append(cl);
                } else {
                    for (int idx : untaggedInDir) {
                        if (records[idx].isLikelyRecording) recordingIndices.append(idx);
                        else singlesIndices.append(idx);
                    }
                }
            } else {
                // Keep the entire subfolder together as a single album or folder group!
                const bool mixedTags = (byAlbumInDir.size() >= 2) ||
                                       (!byAlbumInDir.isEmpty() && !untaggedInDir.isEmpty());
                const AudioClusterKind kind = (byAlbumInDir.isEmpty() || mixedTags)
                    ? AudioClusterKind::FolderGroup
                    : AudioClusterKind::Album;
                const QString cid = QStringLiteral("dir:%1").arg(dirPath);
                AudioGroupCluster cl = finalizeCluster(cid, kind, idxs, dirPath);
                cl.extraFolderPaths = listAudioFolderExtraFiles(dirPath);
                cl.hasMixedAlbumTags = mixedTags;
                if (mixedTags) {
                    QStringList parts;
                    if (!byAlbumInDir.isEmpty()) parts << QObject::tr("%1 album tag(s)").arg(byAlbumInDir.size());
                    if (!untaggedInDir.isEmpty()) parts << QObject::tr("%1 untagged").arg(untaggedInDir.size());
                    cl.folderSafetyNote = QObject::tr("Mixed tags (%1)").arg(parts.join(QStringLiteral(", ")));
                }
                albumClusters.append(cl);
            }
        } else if (isSubfolder && idxs.size() == 1) {
            // Single audio file inside its own subfolder (e.g. single-FLAC + .cue rip):
            // preserve sourceFolder and companion extraFolderPaths when it represents an album or has extras.
            const int idx = idxs.first();
            const WizardFileRecord &r = records[idx];
            const QStringList extras = listAudioFolderExtraFiles(dirPath);
            if (!r.album.trimmed().isEmpty() || !extras.isEmpty()) {
                const AudioClusterKind kind = r.album.trimmed().isEmpty()
                    ? AudioClusterKind::FolderGroup
                    : AudioClusterKind::Album;
                const QString cid = QStringLiteral("dir:%1").arg(dirPath);
                AudioGroupCluster cl = finalizeCluster(cid, kind, idxs, dirPath);
                cl.extraFolderPaths = extras;
                albumClusters.append(cl);
            } else if (r.isLikelyRecording) {
                recordingIndices.append(idx);
            } else {
                singlesIndices.append(idx);
            }
        } else {
            // Files directly in scanRoot
            for (int idx : idxs) {
                const WizardFileRecord &r = records[idx];
                const QString albKey = r.album.trimmed().toLower();
                if (!albKey.isEmpty()) {
                    const QString artKey = r.isCompilation
                        ? QStringLiteral("__compilation__")
                        : (!r.albumArtist.isEmpty() ? r.albumArtist.trimmed().toLower()
                                                    : r.artist.trimmed().toLower());
                    const QString bucketKey = QStringLiteral("alb:%1|%2").arg(albKey, artKey);
                    looseAlbumBuckets[bucketKey].append(idx);
                } else if (r.isLikelyRecording) {
                    recordingIndices.append(idx);
                } else {
                    singlesIndices.append(idx);
                }
            }
        }
    }

    // Finalize loose-file album buckets
    for (auto it = looseAlbumBuckets.constBegin(); it != looseAlbumBuckets.constEnd(); ++it) {
        albumClusters.append(finalizeCluster(it.key(), AudioClusterKind::Album, it.value(), QString()));
    }

    // Sort album/folder clusters cleanly: Albums & FolderGroups alphabetically by label
    std::sort(albumClusters.begin(), albumClusters.end(), [](const AudioGroupCluster &a, const AudioGroupCluster &b) {
        return a.label.localeAwareCompare(b.label) < 0;
    });

    result = std::move(albumClusters);
    if (!singlesIndices.isEmpty()) {
        result.append(finalizeCluster(QStringLiteral("__singles__"), AudioClusterKind::Singles, singlesIndices, QString()));
    }
    if (!recordingIndices.isEmpty()) {
        result.append(finalizeCluster(QStringLiteral("__recordings__"), AudioClusterKind::Recordings, recordingIndices, QString()));
    }

    return result;
}

QVector<AudioGroupCluster> FolderStudioEngine::buildAudioFolderClusters(const QVector<WizardFileRecord> &records,
                                                                        const QString &scanRoot)
{
    QVector<AudioGroupCluster> result;
    if (records.isEmpty()) return result;

    QString rootClean = QFileInfo(scanRoot).canonicalFilePath();
    if (rootClean.isEmpty()) rootClean = QDir::cleanPath(scanRoot);

    QHash<QString, QVector<int>> byDir;
    for (int i = 0; i < records.size(); ++i) {
        QString dir = QFileInfo(records[i].parentDirPath).canonicalFilePath();
        if (dir.isEmpty()) dir = records[i].parentDirPath;
        byDir[dir].append(i);
    }

    const QDir rootDir(rootClean);
    for (auto it = byDir.constBegin(); it != byDir.constEnd(); ++it) {
        const QString &dirPath = it.key();
        QVector<int> idxs = it.value();

        std::sort(idxs.begin(), idxs.end(), [&records](int a, int b) {
            const WizardFileRecord &ra = records[a];
            const WizardFileRecord &rb = records[b];
            const int da = ra.discNumber > 0 ? ra.discNumber : 1;
            const int db = rb.discNumber > 0 ? rb.discNumber : 1;
            if (da != db) return da < db;
            const int ta = ra.trackNumber > 0 ? ra.trackNumber : 999999;
            const int tb = rb.trackNumber > 0 ? rb.trackNumber : 999999;
            if (ta != tb) return ta < tb;
            return ra.fileNameLower.localeAwareCompare(rb.fileNameLower) < 0;
        });

        AudioGroupCluster c;
        c.id = QStringLiteral("fdir:") + dirPath;
        c.kind = AudioClusterKind::FolderGroup;
        c.sourceFolder = dirPath;

        QString relLabel = (!dirPath.isEmpty() && dirPath != rootClean)
            ? rootDir.relativeFilePath(dirPath)
            : QFileInfo(rootClean).fileName();
        if (relLabel.isEmpty() || relLabel == QLatin1String(".")) {
            relLabel = QFileInfo(dirPath).fileName();
        }
        c.label = relLabel;

        QHash<QString, int> artistCounts;
        QHash<QString, int> albumArtistCounts;
        QHash<QString, int> albumCounts;
        QHash<QString, int> yearCounts;
        QSet<QString> uniqueAlbumsLower;
        int withTitle = 0, withArtist = 0, withAlbum = 0, withYear = 0, withTrackNum = 0, withEmbeddedCover = 0;
        int untaggedAlbumCount = 0;

        c.paths.reserve(idxs.size());
        for (int idx : idxs) {
            const WizardFileRecord &r = records[idx];
            c.paths.append(r.path);
            if (!r.title.isEmpty()) ++withTitle;
            const QString effArt = !r.albumArtist.isEmpty() ? r.albumArtist : r.artist;
            if (!effArt.isEmpty()) {
                ++withArtist;
                artistCounts[r.artist.isEmpty() ? r.albumArtist : r.artist] += 1;
            }
            if (!r.albumArtist.isEmpty()) albumArtistCounts[r.albumArtist] += 1;
            if (!r.album.trimmed().isEmpty()) {
                ++withAlbum;
                albumCounts[r.album.trimmed()] += 1;
                uniqueAlbumsLower.insert(r.album.trimmed().toLower());
            } else {
                ++untaggedAlbumCount;
            }
            if (!r.year.isEmpty()) {
                ++withYear;
                yearCounts[r.year] += 1;
            }
            if (r.trackNumber > 0) ++withTrackNum;
            if (r.hasEmbeddedCover) {
                ++withEmbeddedCover;
                c.hasEmbeddedCover = true;
            }
            if (c.coverPath.isEmpty() && !r.folderCoverPath.isEmpty()) {
                c.coverPath = r.folderCoverPath;
            }
        }

        auto mostFrequent = [](const QHash<QString, int> &counts) -> QString {
            QString best;
            int bestN = 0;
            for (auto cit = counts.constBegin(); cit != counts.constEnd(); ++cit) {
                if (cit.value() > bestN) { bestN = cit.value(); best = cit.key(); }
            }
            return best;
        };

        const QString topAlbumArtist = mostFrequent(albumArtistCounts);
        const QString topArtist = mostFrequent(artistCounts);
        c.artist = !topAlbumArtist.isEmpty() ? topAlbumArtist : topArtist;
        c.album = mostFrequent(albumCounts);
        if (c.album.isEmpty()) c.album = QFileInfo(dirPath).fileName();
        c.year = mostFrequent(yearCounts);

        // Always list every non-audio file inside the folder (and non-audio artwork/scans subfolders)
        // when it's a subfolder OR when the user directly opened a single album folder.
        if (dirPath != rootClean || byDir.size() == 1) {
            c.extraFolderPaths = listAudioFolderExtraFiles(dirPath);
        }

        // Unified 3-dot health evaluation (Tags, Cover, Files/Folder)
        QVector<const WizardFileRecord *> recPtrs;
        recPtrs.reserve(idxs.size());
        for (int idx : idxs) recPtrs.append(&records[idx]);
        evaluateAudioGroupHealth(c, recPtrs, scanRoot);

        result.append(c);
    }

    std::sort(result.begin(), result.end(), [](const AudioGroupCluster &a, const AudioGroupCluster &b) {
        return a.label.localeAwareCompare(b.label) < 0;
    });
    return result;
}

void FolderStudioEngine::evaluateAudioGroupHealth(AudioGroupCluster &cluster,
                                                  const QVector<const WizardFileRecord *> &records,
                                                  const QString &scanRoot)
{
    cluster.tagHealthNotes.clear();
    cluster.fileHealthNotes.clear();
    cluster.cuePresent = false;
    cluster.cueValid = false;
    cluster.cueTrackCount = 0;
    cluster.cuePath.clear();
    cluster.cueIsCompilation = false;
    cluster.cueNeedsSupervision = false;
    cluster.cueWarnings.clear();
    cluster.needsArtistSupervision = false;
    cluster.needsCompilationTag = false;
    cluster.hasOutlierArtist = false;
    cluster.hasYearIssue = false;
    cluster.hasTrackNumIssue = false;
    cluster.hasGenericFilenames = false;
    cluster.hasFolderStructureIssue = false;

    const int n = records.size();
    if (n == 0) {
        cluster.tagHealth = AudioHealthLevel::Missing;
        cluster.tagHealthDetail = QObject::tr("No tracks");
        cluster.coverHealth = AudioHealthLevel::Missing;
        cluster.coverHealthDetail = QObject::tr("No cover");
        cluster.fileHealth = AudioHealthLevel::Good;
        cluster.fileHealthDetail = QObject::tr("Files OK");
        return;
    }

    const bool isAlbumLike = (cluster.kind == AudioClusterKind::Album || cluster.kind == AudioClusterKind::FolderGroup);

    int corruptFileCount = 0;
    int withEmbeddedCover = 0;
    QSet<QString> uniqueExts;
    QList<AudioAlbumAuditor::TrackInput> inputs;
    inputs.reserve(n);

    for (const WizardFileRecord *r : records) {
        if (!r) continue;
        if (r->sizeBytes <= 0) ++corruptFileCount;
        if (!r->ext.isEmpty()) uniqueExts.insert(r->ext.toLower());
        if (r->hasEmbeddedCover) ++withEmbeddedCover;
        if (cluster.coverPath.isEmpty() && !r->folderCoverPath.isEmpty()) {
            cluster.coverPath = r->folderCoverPath;
        }

        AudioAlbumAuditor::TrackInput ti;
        ti.filePath = r->path;
        ti.hasCover = r->hasEmbeddedCover;
        ti.metadata.album = r->album;
        ti.metadata.artist = r->artist;
        ti.metadata.albumArtist = r->albumArtist;
        ti.metadata.title = r->title;
        ti.metadata.year = r->year;
        ti.metadata.trackNumber = r->trackNumber > 0 ? QString::number(r->trackNumber) : QString();
        ti.metadata.discNumber = r->discNumber > 0 ? QString::number(r->discNumber) : QString();
        ti.metadata.isCompilation = r->isCompilation;
        ti.metadata.hasEmbeddedCover = r->hasEmbeddedCover;
        inputs.append(ti);
    }

    AudioAlbumAuditor::AuditOptions opts;
    opts.rootFolderPath = scanRoot;
    opts.albumFolderPath = cluster.sourceFolder;
    opts.checkFolderCover = true;
    opts.checkCueSheets = false; // Handled below with best-match CUE selection for unsplit images
    opts.treatAsAlbum = isAlbumLike;

    const AudioAlbumAuditor::AuditReport rep = AudioAlbumAuditor::audit(inputs, opts);

    if (cluster.coverPath.isEmpty() && !rep.folderCoverPath.isEmpty()) {
        cluster.coverPath = rep.folderCoverPath;
    }

    // --- 1. TAG HEALTH (unified via AudioAlbumAuditor) ---
    cluster.isCompilation = rep.isCompilation;
    cluster.hasMixedAlbumTags = rep.hasMixedAlbums;
    cluster.needsArtistSupervision = rep.needsArtistSupervision;
    cluster.needsCompilationTag = (rep.artistMode == AudioAlbumAuditor::ArtistMode::Compilation
                                   && rep.dominantAlbumArtist.compare(QLatin1String("Various Artists"), Qt::CaseInsensitive) != 0);
    cluster.hasOutlierArtist = rep.hasOutlierArtist;
    cluster.hasYearIssue = rep.hasYearIssue;
    cluster.hasTrackNumIssue = rep.hasTrackNumIssue;
    cluster.tagHealthNotes = rep.tagNotes;
    if (rep.hasMixedAlbums && !rep.tagNotes.isEmpty()) {
        cluster.folderSafetyNote = rep.tagNotes.first();
    }

    if (rep.tracksWithMissingArtist == n && rep.tracksWithMissingAlbum == n) {
        cluster.tagHealth = AudioHealthLevel::Missing;
        cluster.tagHealthDetail = QObject::tr("No tags");
    } else if (isAlbumLike && (rep.tracksWithMissingAlbum == n || rep.tracksWithMissingArtist == n)) {
        cluster.tagHealth = AudioHealthLevel::Missing;
        cluster.tagHealthDetail = (rep.tracksWithMissingAlbum == n) ? QObject::tr("Missing album") : QObject::tr("Missing artist");
    } else if (rep.tagHealth == AudioAlbumAuditor::Health::Critical) {
        cluster.tagHealth = AudioHealthLevel::Missing;
        cluster.tagHealthDetail = rep.tagNotes.isEmpty() ? QObject::tr("Missing tags") : rep.tagNotes.first();
    } else if (rep.tagHealth == AudioAlbumAuditor::Health::Warning) {
        cluster.tagHealth = AudioHealthLevel::Warning;
        cluster.tagHealthDetail = rep.tagNotes.isEmpty() ? QObject::tr("Tag issues") : rep.tagNotes.first();
    } else {
        cluster.tagHealth = AudioHealthLevel::Good;
        cluster.tagHealthDetail = rep.isCompilation
            ? QObject::tr("Tags OK (Compilation)")
            : QObject::tr("Tags OK");
    }

    // --- 2. COVER HEALTH ---
    const QString folderName = !cluster.sourceFolder.isEmpty() ? QFileInfo(cluster.sourceFolder).fileName() : cluster.label;
    bool coverLowQuality = false;
    if (withEmbeddedCover < n && !cluster.coverPath.isEmpty() && QFileInfo::exists(cluster.coverPath)) {
        const QString covStem = QFileInfo(cluster.coverPath).completeBaseName().toLower();
        const bool isSecondaryArt = covStem.contains(QLatin1String("back")) || covStem.contains(QLatin1String("inlay"))
            || covStem.contains(QLatin1String("booklet")) || covStem.contains(QLatin1String("cd"))
            || covStem.contains(QLatin1String("disc"));
        if (!isSecondaryArt) {
            const QSize sz = QImageReader(cluster.coverPath).size();
            if (sz.isValid() && sz.width() > 0 && sz.height() > 0) {
                const int minSide = qMin(sz.width(), sz.height());
                const int maxSide = qMax(sz.width(), sz.height());
                if (minSide < 300 || (static_cast<double>(maxSide) / static_cast<double>(minSide)) > 1.35) {
                    coverLowQuality = true;
                }
            }
        }
    }

    if (withEmbeddedCover == n && !coverLowQuality) {
        cluster.coverHealth = AudioHealthLevel::Good;
        cluster.coverHealthDetail = QObject::tr("Cover OK");
    } else if (withEmbeddedCover == n && coverLowQuality) {
        cluster.coverHealth = AudioHealthLevel::Warning;
        cluster.coverHealthDetail = QObject::tr("Low-res / non-square cover");
    } else if (withEmbeddedCover > 0) {
        cluster.coverHealth = AudioHealthLevel::Warning;
        cluster.coverHealthDetail = QObject::tr("Partial cover (%1/%2)").arg(withEmbeddedCover).arg(n);
    } else if (!cluster.coverPath.isEmpty()) {
        cluster.coverHealth = AudioHealthLevel::Warning;
        cluster.coverHealthDetail = coverLowQuality
            ? QObject::tr("Low-res folder cover")
            : QObject::tr("Folder cover (not embedded)");
    } else if (AudioProcessor::isAlbumCoverExempt(cluster.artist, cluster.album, folderName)) {
        cluster.coverHealth = AudioHealthLevel::Good;
        cluster.coverHealthDetail = QObject::tr("No cover (ignored)");
    } else {
        cluster.coverHealth = AudioHealthLevel::Missing;
        cluster.coverHealthDetail = QObject::tr("No cover");
    }

    // --- 3. FILES & FOLDER HEALTH ---
    QString primaryFileIssue;
    if (corruptFileCount > 0) {
        cluster.fileHealth = AudioHealthLevel::Missing;
        cluster.fileHealthDetail = QObject::tr("%1 corrupt/0-byte file(s)").arg(corruptFileCount);
        cluster.fileHealthNotes << cluster.fileHealthDetail;
        return;
    }

    // Single-image + CUE sheet detection & strict pre-validation (Director is the sole authority)
    bool invalidCueFound = false;
    if (n == 1 && !cluster.sourceFolder.isEmpty()) {
        const QFileInfo audioFi(records.first()->path);
        const QDir dir(cluster.sourceFolder);
        const QFileInfoList cues = dir.entryInfoList({QStringLiteral("*.cue")}, QDir::Files | QDir::NoSymLinks, QDir::Name);
        if (!cues.isEmpty()) {
            const QString fileLower = audioFi.fileName().toLower();
            const QString baseLower = audioFi.completeBaseName().toLower();
            QString bestCue;
            int bestPrio = 0;
            for (const QFileInfo &cfi : cues) {
                const QString cp = cfi.absoluteFilePath();
                QFile cf(cp);
                QString targetName;
                if (cf.open(QIODevice::ReadOnly)) {
                    const QByteArray raw = cf.read(8192);
                    QString txt = QString::fromUtf8(raw);
                    if (txt.contains(QChar(0xFFFD))) txt = QString::fromLatin1(raw);
                    static const QRegularExpression reFile(
                        QStringLiteral(R"cue(^\s*FILE\s+"([^"]+)"\s+\w+)cue"),
                        QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
                    const auto m = reFile.match(txt);
                    if (m.hasMatch()) targetName = QFileInfo(m.captured(1).trimmed()).fileName();
                }
                const QString tLow = targetName.toLower();
                const QString tBase = QFileInfo(targetName).completeBaseName().toLower();
                const QString cBase = cfi.completeBaseName().toLower();
                int prio = 1;
                if (!tLow.isEmpty() && tLow == fileLower) prio = 4;
                else if (!tBase.isEmpty() && tBase == baseLower) prio = 3;
                else if (cBase == baseLower || cBase == fileLower) prio = 2;
                if (prio > bestPrio) {
                    bestPrio = prio;
                    bestCue = cp;
                }
            }
            if (!bestCue.isEmpty()) {
                const CueValidationResult cv = AudioProcessor::validateCueSheet(bestCue, records.first()->path);
                cluster.cuePresent = true;
                cluster.cuePath = bestCue;
                cluster.cueValid = cv.valid;
                cluster.cueTrackCount = cv.trackCount;
                cluster.cueIsCompilation = cv.isCompilation;
                cluster.cueNeedsSupervision = cv.needsArtistSupervision;
                cluster.cueWarnings = cv.warnings;
                if (!cv.valid) {
                    invalidCueFound = true;
                    const QString msg = QObject::tr("Invalid CUE sheet");
                    cluster.fileHealthNotes << msg;
                    for (const QString &w : cv.warnings) cluster.fileHealthNotes << w;
                    if (primaryFileIssue.isEmpty()) primaryFileIssue = msg;
                } else {
                    const QString msg = QObject::tr("CUE album (%1 tracks, unsplit)").arg(cv.trackCount);
                    cluster.fileHealthNotes << msg;
                    if (primaryFileIssue.isEmpty()) primaryFileIssue = msg;
                }
            }
        }
    }

    if (isAlbumLike && uniqueExts.size() >= 2) {
        QStringList extsUpper;
        for (const QString &e : uniqueExts) extsUpper << e.toUpper();
        std::sort(extsUpper.begin(), extsUpper.end());
        const QString msg = QObject::tr("Mixed formats (%1)").arg(extsUpper.join(QLatin1Char('/')));
        cluster.fileHealthNotes << msg;
        if (primaryFileIssue.isEmpty()) primaryFileIssue = msg;
    }

    cluster.hasGenericFilenames = rep.hasGenericFilenames;
    for (const QString &fn : rep.fileNotes) {
        cluster.fileHealthNotes << fn;
        if (primaryFileIssue.isEmpty()) primaryFileIssue = fn;
    }

    cluster.hasFolderStructureIssue = rep.hasFolderStructureIssue;
    if (!cluster.sourceFolder.isEmpty()) {
        QString rootClean = QFileInfo(scanRoot).canonicalFilePath();
        if (rootClean.isEmpty()) rootClean = QDir::cleanPath(scanRoot);
        QString dirClean = QFileInfo(cluster.sourceFolder).canonicalFilePath();
        if (dirClean.isEmpty()) dirClean = QDir::cleanPath(cluster.sourceFolder);
        if (isAlbumLike && !rootClean.isEmpty() && dirClean == rootClean && n > 1) {
            cluster.hasFolderStructureIssue = true;
            const QString msg = QObject::tr("Loose tracks in root folder");
            cluster.fileHealthNotes << msg;
            if (primaryFileIssue.isEmpty()) primaryFileIssue = msg;
        }
    }
    for (const QString &fn : rep.folderNotes) {
        cluster.fileHealthNotes << fn;
        if (primaryFileIssue.isEmpty()) primaryFileIssue = fn;
    }

    if (invalidCueFound) {
        cluster.fileHealth = AudioHealthLevel::Missing; // Red dot: broken/malformed CUE
        cluster.fileHealthDetail = primaryFileIssue;
    } else if (!primaryFileIssue.isEmpty()) {
        cluster.fileHealth = AudioHealthLevel::Warning;
        cluster.fileHealthDetail = primaryFileIssue;
    } else {
        cluster.fileHealth = AudioHealthLevel::Good;
        cluster.fileHealthDetail = QObject::tr("Files OK");
    }

    // If the user explicitly marked this album/folder to ignore warnings, treat all health axes as OK
    // so it disappears from "Problems only" and is skipped by Auto-Fix.
    if (AudioProcessor::isAlbumWarningsIgnored(cluster.artist, cluster.album, folderName)) {
        cluster.tagHealth = AudioHealthLevel::Good;
        cluster.tagHealthDetail = QObject::tr("Ignored");
        cluster.tagHealthNotes.clear();
        cluster.coverHealth = AudioHealthLevel::Good;
        cluster.coverHealthDetail = QObject::tr("Ignored");
        cluster.fileHealth = AudioHealthLevel::Good;
        cluster.fileHealthDetail = QObject::tr("Ignored");
        cluster.fileHealthNotes.clear();
        cluster.hasMixedAlbumTags = false;
        cluster.hasGenericFilenames = false;
        cluster.hasFolderStructureIssue = false;
        cluster.needsArtistSupervision = false;
    }
}
