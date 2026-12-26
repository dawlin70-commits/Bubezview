#include "audio_processor.h"
#include <QProcess>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QImage>
#include <QRegularExpression>
#include <QHash>
#include <QSet>
#include <QSettings>
#include <QMutex>
#include <QMutexLocker>
#include <QCoreApplication>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <complex>
#include <vector>
#include <algorithm>

namespace {
/**
 * @brief Safely replaces targetPath with tempPath without ever losing targetPath on failure.
 * Uses POSIX atomic rename() when on the same filesystem, falling back to a .bubez_bak
 * backup swap across filesystems.
 */
bool atomicReplaceFile(const QString &tempPath, const QString &targetPath)
{
    const QByteArray srcEnc = QFile::encodeName(tempPath);
    const QByteArray dstEnc = QFile::encodeName(targetPath);
    if (std::rename(srcEnc.constData(), dstEnc.constData()) == 0) {
        return true;
    }

    // Cross-device fallback (EXDEV): keep a backup of targetPath until copy succeeds
    const QString backupPath = targetPath + QStringLiteral(".bubez_bak");
    QFile::remove(backupPath);
    if (!QFile::rename(targetPath, backupPath)) {
        QFile::remove(tempPath);
        return false;
    }
    if (QFile::copy(tempPath, targetPath)) {
        QFile::remove(tempPath);
        QFile::remove(backupPath);
        return true;
    }
    // Restore original file on failure so user data is never lost
    QFile::remove(targetPath);
    QFile::rename(backupPath, targetPath);
    QFile::remove(tempPath);
    return false;
}
} // namespace

AudioProcessor::AudioProcessor(QObject *parent)
    : QObject(parent)
{
}

AudioProcessor::~AudioProcessor() = default;

bool AudioProcessor::isFfmpegAvailable()
{
    static int s_available = -1;
    if (s_available != -1) {
        return s_available == 1;
    }

    QProcess proc;
    proc.start("ffmpeg", QStringList() << "-version");
    if (proc.waitForFinished(1000) && proc.exitCode() == 0) {
        s_available = 1;
    } else {
        s_available = 0;
    }
    return s_available == 1;
}

bool AudioProcessor::isFfprobeAvailable()
{
    static int s_available = -1;
    if (s_available != -1) {
        return s_available == 1;
    }

    QProcess proc;
    proc.start("ffprobe", QStringList() << "-version");
    if (proc.waitForFinished(1000) && proc.exitCode() == 0) {
        s_available = 1;
    } else {
        s_available = 0;
    }
    return s_available == 1;
}

AudioMetadata AudioProcessor::readMetadata(const QString &filePath)
{
    AudioMetadata meta;
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return meta;
    }

    // Execute ffprobe with JSON output format
    QProcess proc;
    QStringList args;
    args << "-v" << "quiet"
         << "-print_format" << "json"
         << "-show_format"
         << "-show_streams"
         << filePath;

    proc.start("ffprobe", args);
    if (!proc.waitForFinished(3000) || proc.exitCode() != 0) {
        return meta;
    }

    QByteArray output = proc.readAllStandardOutput();
    QJsonDocument doc = QJsonDocument::fromJson(output);
    if (!doc.isObject()) return meta;

    meta.probeSucceeded = true;

    QJsonObject root = doc.object();
    QJsonObject formatObj = root["format"].toObject();
    QJsonObject tagsObj = formatObj["tags"].toObject();

    // Helper to map a tag object (container or stream) into standard fields and extraTags
    auto ingestTags = [&meta](const QJsonObject &obj) {
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            const QString rawKey = it.key().trimmed();
            const QString key = rawKey.toLower();
            const QString val = it.value().toString().trimmed();
            if (rawKey.isEmpty() || val.isEmpty()) continue;

            if (key == "title") {
                if (meta.title.isEmpty()) meta.title = val;
            } else if (key == "artist") {
                if (meta.artist.isEmpty()) meta.artist = val;
            } else if (key == "album") {
                if (meta.album.isEmpty()) meta.album = val;
            } else if (key == "album_artist" || key == "albumartist") {
                if (meta.albumArtist.isEmpty()) meta.albumArtist = val;
            } else if (key == "genre") {
                if (meta.genre.isEmpty()) meta.genre = val;
            } else if (key == "date") {
                if (meta.date.isEmpty()) meta.date = val;
                if (meta.year.isEmpty()) meta.year = val.left(4);
            } else if (key == "year") {
                if (meta.year.isEmpty()) meta.year = val;
                if (meta.date.isEmpty()) meta.date = val;
            } else if (key == "track") {
                if (meta.trackNumber.isEmpty()) meta.trackNumber = val;
            } else if (key == "disc" || key == "discnumber" || key == "tpos") {
                if (meta.discNumber.isEmpty()) meta.discNumber = val;
            } else if (key == "compilation" || key == "tcmp") {
                if (val == QLatin1String("1") || val.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0) {
                    meta.isCompilation = true;
                }
            } else if (key == "comment" || key == "description") {
                if (meta.comment.isEmpty()) meta.comment = val;
            } else if (!meta.extraTags.contains(rawKey)) {
                // Avoid case-insensitive duplicates across container and stream tags
                bool alreadyPresent = false;
                for (auto et = meta.extraTags.cbegin(); et != meta.extraTags.cend(); ++et) {
                    if (et.key().compare(rawKey, Qt::CaseInsensitive) == 0) {
                        alreadyPresent = true;
                        break;
                    }
                }
                if (!alreadyPresent) {
                    meta.extraTags.insert(rawKey, val);
                }
            }
        }
    };

    // Duration & Bitrate from format container
    if (formatObj.contains("duration")) {
        meta.durationMs = static_cast<qint64>(formatObj["duration"].toString().toDouble() * 1000.0);
    }
    if (formatObj.contains("bit_rate")) {
        meta.bitRate = static_cast<int>(formatObj["bit_rate"].toString().toLongLong() / 1000);
    }

    // Read container-level format tags first (authoritative when present)
    ingestTags(tagsObj);

    // Stream properties (Sample rate, channels, bit depth) and stream-level tags (e.g. OGG Vorbis)
    QJsonArray streams = root["streams"].toArray();
    for (const QJsonValue &v : streams) {
        QJsonObject st = v.toObject();
        QString codecType = st["codec_type"].toString();
        if (codecType == "audio" && meta.sampleRate == 0) {
            meta.codecName = st["codec_name"].toString().toUpper();
            meta.sampleRate = st["sample_rate"].toString().toInt();
            meta.channels = st["channels"].toInt();
            if (st.contains("bits_per_raw_sample") && !st["bits_per_raw_sample"].toString().isEmpty()) {
                meta.bitsPerSample = st["bits_per_raw_sample"].toString().toInt();
            } else if (st.contains("bits_per_sample")) {
                meta.bitsPerSample = st["bits_per_sample"].toInt();
            }
            if (meta.bitsPerSample == 0 && (meta.codecName == "FLAC" || meta.codecName == "WAV")) {
                QString sampleFmt = st["sample_fmt"].toString();
                if (sampleFmt.contains("32")) meta.bitsPerSample = 32;
                else if (sampleFmt.contains("24")) meta.bitsPerSample = 24;
                else meta.bitsPerSample = 16;
            }
        } else if (codecType == "video") {
            // Attached picture indicates embedded cover
            QJsonObject disp = st["disposition"].toObject();
            if (disp["attached_pic"].toInt() == 1) {
                meta.hasEmbeddedCover = true;
            }
        }

        // Check tags within the stream itself (e.g. OGG Vorbis streams)
        if (st.contains("tags")) {
            ingestTags(st["tags"].toObject());
        }
    }

    return meta;
}

static QPixmap tryLoadScaledCover(const QString &path, int maxDimension)
{
    if (path.isEmpty() || !QFileInfo::exists(path)) return QPixmap();
    QPixmap pix(path);
    if (!pix.isNull()) {
        return pix.scaled(maxDimension, maxDimension, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return QPixmap();
}

static QString findBestCoverInDir(const QDir &dir)
{
    if (!dir.exists()) return QString();

    const QStringList imgFilters = {"*.jpg", "*.jpeg", "*.png", "*.webp"};
    const QFileInfoList files = dir.entryInfoList(imgFilters, QDir::Files, QDir::Name);
    if (files.isEmpty()) return QString();

    // Priority 1: Exact matches like cover.jpg, front.jpg, folder.jpg, album.jpg
    const QStringList exactNames = {"cover", "front", "folder", "album"};
    for (const QFileInfo &fi : files) {
        if (exactNames.contains(fi.baseName().toLower())) {
            return fi.absoluteFilePath();
        }
    }

    // Priority 2: Front sleeve / primary cover keywords (e.g. darkquad_f.jpg, front_cover.jpg)
    for (const QFileInfo &fi : files) {
        const QString lower = fi.baseName().toLower();
        if (lower.contains("front") || lower.endsWith("_f") || lower.contains("_front") ||
            lower.contains("cover") || lower.contains("folder") || lower.contains("frontcover") ||
            lower.startsWith("front")) {
            return fi.absoluteFilePath();
        }
    }

    // Priority 3: Disc 1 / Side A labels (e.g. darkquad_1.jpg, disc_1.jpg)
    for (const QFileInfo &fi : files) {
        const QString lower = fi.baseName().toLower();
        if (lower.endsWith("_1") || lower.endsWith("_a") || lower.endsWith("-1")) {
            return fi.absoluteFilePath();
        }
    }

    // Priority 4: First valid image file
    return files.first().absoluteFilePath();
}

QPixmap AudioProcessor::extractCoverArt(const QString &filePath, int maxDimension)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return QPixmap();
    }

    QFileInfo fi(filePath);
    QDir dir = fi.dir();

    // 1. Search in current directory (fastest, no process execution)
    QString coverPath = findBestCoverInDir(dir);
    if (!coverPath.isEmpty()) {
        QPixmap pix = tryLoadScaledCover(coverPath, maxDimension);
        if (!pix.isNull()) return pix;
    }

    // 2. Search in dedicated artwork / scans / covers subdirectories
    const QStringList subDirNames = {
        "_artwork", "artwork", "Artwork", "covers", "Covers", "Cover", "cover",
        "Cover Art", "cover art", "scans", "Scans", "scan", "info+covers", "INFO+COVERS"
    };
    for (const QString &subName : subDirNames) {
        QDir subDir(dir.filePath(subName));
        if (subDir.exists()) {
            QString subCover = findBestCoverInDir(subDir);
            if (!subCover.isEmpty()) {
                QPixmap pix = tryLoadScaledCover(subCover, maxDimension);
                if (!pix.isNull()) return pix;
            }
        }
    }

    // 3. If in a disc subfolder (e.g. CD1, Disc 1), check parent folder
    QString dirName = dir.dirName().toLower();
    if (dirName.startsWith("cd") || dirName.startsWith("disc") || dirName.startsWith("disk")) {
        QDir parentDir = dir;
        if (parentDir.cdUp()) {
            QString parentCover = findBestCoverInDir(parentDir);
            if (!parentCover.isEmpty()) {
                QPixmap pix = tryLoadScaledCover(parentCover, maxDimension);
                if (!pix.isNull()) return pix;
            }
        }
    }

    // 4. Extract embedded cover from stream with ffmpeg
    QTemporaryFile tempFile(QDir::tempPath() + "/bubez_cover_XXXXXX.jpg");
    tempFile.setAutoRemove(false);
    if (!tempFile.open()) {
        return QPixmap();
    }
    QString tempPath = tempFile.fileName();
    tempFile.close();

    QProcess proc;
    QStringList args;
    args << "-y"
         << "-v" << "quiet"
         << "-i" << filePath
         << "-map" << "0:v:0?"
         << "-frames:v" << "1"
         << "-f" << "image2"
         << tempPath;

    proc.start("ffmpeg", args);
    if (proc.waitForFinished(2500) && proc.exitCode() == 0 && QFileInfo::exists(tempPath)) {
        QPixmap pix = tryLoadScaledCover(tempPath, maxDimension);
        QFile::remove(tempPath);
        if (!pix.isNull()) {
            return pix;
        }
    }
    QFile::remove(tempPath);
    return QPixmap();
}

QList<EmbeddedCoverInfo> AudioProcessor::extractAllEmbeddedCovers(const QString &filePath, int maxDimension)
{
    QList<EmbeddedCoverInfo> result;
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) return result;

    // 1. Enumerate all embedded video / attached_pic streams via ffprobe
    QProcess probe;
    probe.start("ffprobe", {
        "-v", "quiet",
        "-print_format", "json",
        "-show_streams",
        "-select_streams", "v",
        filePath
    });
    if (!probe.waitForFinished(3000) || probe.exitCode() != 0) {
        return result;
    }

    const QJsonObject root = QJsonDocument::fromJson(probe.readAllStandardOutput()).object();
    const QJsonArray streams = root.value(QStringLiteral("streams")).toArray();
    const int streamCount = qMin(streams.size(), 12);

    for (int vIdx = 0; vIdx < streamCount; ++vIdx) {
        const QJsonObject st = streams.at(vIdx).toObject();
        EmbeddedCoverInfo info;
        info.videoStreamIndex = vIdx;
        info.codecName = st.value(QStringLiteral("codec_name")).toString();
        info.width = st.value(QStringLiteral("width")).toInt();
        info.height = st.value(QStringLiteral("height")).toInt();

        const QJsonObject tags = st.value(QStringLiteral("tags")).toObject();
        QString role = tags.value(QStringLiteral("comment")).toString().trimmed();
        if (role.isEmpty()) role = tags.value(QStringLiteral("title")).toString().trimmed();
        if (role.isEmpty()) {
            role = (vIdx == 0) ? QStringLiteral("Cover (front)") : QStringLiteral("Image #%1").arg(vIdx + 1);
        }
        info.roleLabel = role;

        // Extract this specific stream 0:v:<vIdx> into a temporary image
        QTemporaryFile tempFile(QDir::tempPath() + QStringLiteral("/bubez_cover_%1_XXXXXX.jpg").arg(vIdx));
        tempFile.setAutoRemove(false);
        if (!tempFile.open()) continue;
        const QString tempPath = tempFile.fileName();
        tempFile.close();

        QProcess extProc;
        extProc.start("ffmpeg", {
            "-y", "-v", "quiet",
            "-i", filePath,
            "-map", QStringLiteral("0:v:%1").arg(vIdx),
            "-frames:v", "1",
            "-f", "image2",
            tempPath
        });
        if (extProc.waitForFinished(2500) && extProc.exitCode() == 0 && QFileInfo::exists(tempPath)) {
            info.pixmap = tryLoadScaledCover(tempPath, maxDimension);
        }
        QFile::remove(tempPath);

        if (!info.pixmap.isNull()) {
            if (info.width <= 0) info.width = info.pixmap.width();
            if (info.height <= 0) info.height = info.pixmap.height();
            result.append(info);
        }
    }
    return result;
}

static QString findVinylLabelInDir(const QDir &dir, const QString &primaryCoverPath)
{
    if (!dir.exists()) return QString();

    const QStringList imgFilters = {"*.jpg", "*.jpeg", "*.png", "*.webp"};
    const QFileInfoList files = dir.entryInfoList(imgFilters, QDir::Files, QDir::Name);
    if (files.isEmpty()) return QString();

    // Priority 1: Disc / Side A / Vinyl label naming patterns (e.g. darkquad_1.jpg, disc_1.jpg, label.jpg)
    for (const QFileInfo &fi : files) {
        if (fi.absoluteFilePath() == primaryCoverPath) continue;
        const QString lower = fi.baseName().toLower();
        if (lower.endsWith("_1") || lower.endsWith("_a") || lower.endsWith("-1") ||
            lower.contains("label") || lower.contains("vinyl") || lower.contains("disc") ||
            lower.contains("disk") || lower.contains("cd") || lower.contains("side_a") ||
            lower.contains("sidea")) {
            return fi.absoluteFilePath();
        }
    }

    return QString();
}

QPixmap AudioProcessor::extractVinylLabelArt(const QString &filePath, int maxDimension)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return QPixmap();
    }

    QFileInfo fi(filePath);
    QDir dir = fi.dir();

    // Determine primary sleeve cover path so we prefer a distinct disc/label image if available
    QString primaryCover = findBestCoverInDir(dir);

    // 1. Check current directory for dedicated disc/label art
    QString labelPath = findVinylLabelInDir(dir, primaryCover);
    if (!labelPath.isEmpty()) {
        QPixmap pix = tryLoadScaledCover(labelPath, maxDimension);
        if (!pix.isNull()) return pix;
    }

    // 2. Check artwork subdirectories (_artwork, artwork, covers, scans, etc.)
    const QStringList subDirNames = {
        "_artwork", "artwork", "Artwork", "covers", "Covers", "Cover", "cover",
        "Cover Art", "cover art", "scans", "Scans", "scan", "info+covers", "INFO+COVERS"
    };
    for (const QString &subName : subDirNames) {
        QDir subDir(dir.filePath(subName));
        if (subDir.exists()) {
            QString subPrimary = findBestCoverInDir(subDir);
            QString subLabel = findVinylLabelInDir(subDir, subPrimary);
            if (!subLabel.isEmpty()) {
                QPixmap pix = tryLoadScaledCover(subLabel, maxDimension);
                if (!pix.isNull()) return pix;
            }
        }
    }

    // 3. Fallback to primary cover art so the vinyl label always displays album artwork
    return extractCoverArt(filePath, maxDimension);
}

QVector<float> AudioProcessor::generateWaveformPeaks(const QString &filePath, int numSamples)
{
    QVector<float> peaks;
    peaks.fill(0.05f, numSamples);

    if (filePath.isEmpty() || !QFileInfo::exists(filePath) || numSamples <= 0) {
        return peaks;
    }

    // Fast 2kHz 8-bit mono single-threaded raw audio dump via ffmpeg for non-contending peak computing
    QProcess proc;
    QStringList args;
    args << "-v" << "quiet"
         << "-threads" << "1"
         << "-i" << filePath
         << "-vn"
         << "-ac" << "1"
         << "-ar" << "2000"
         << "-f" << "u8"
         << "-";

    proc.start("ffmpeg", args);
    if (!proc.waitForStarted(2000)) {
        return peaks;
    }

    QByteArray rawData;
    while (proc.waitForReadyRead(300)) {
        rawData.append(proc.readAllStandardOutput());
    }
    rawData.append(proc.readAllStandardOutput());
    if (!proc.waitForFinished(1000) && proc.state() != QProcess::NotRunning) {
        proc.kill();
        proc.waitForFinished(200);
    }

    if (rawData.isEmpty()) {
        return peaks;
    }

    const quint8 *bytes = reinterpret_cast<const quint8 *>(rawData.constData());
    int totalBytes = rawData.size();
    int chunkSize = totalBytes / numSamples;
    if (chunkSize < 1) chunkSize = 1;

    float maxAmp = 0.001f;
    for (int i = 0; i < numSamples; ++i) {
        int startIdx = i * chunkSize;
        int endIdx = qMin(startIdx + chunkSize, totalBytes);
        float peak = 0.0f;
        for (int k = startIdx; k < endIdx; ++k) {
            float amp = std::abs(static_cast<float>(bytes[k]) - 128.0f) / 128.0f;
            if (amp > peak) peak = amp;
        }
        peaks[i] = peak;
        if (peak > maxAmp) maxAmp = peak;
    }

    // Normalize peaks between 0.05 and 1.0
    for (int i = 0; i < numSamples; ++i) {
        peaks[i] = qMax(0.05f, peaks[i] / maxAmp);
    }

    return peaks;
}

QPair<QVector<float>, QVector<float>> AudioProcessor::generateStereoWaveformPeaks(const QString &filePath, int numSamples)
{
    QVector<float> peaksL;
    QVector<float> peaksR;
    peaksL.fill(0.04f, numSamples);
    peaksR.fill(0.04f, numSamples);

    if (filePath.isEmpty() || !QFileInfo::exists(filePath) || numSamples <= 0) {
        return qMakePair(peaksL, peaksR);
    }

    // Fast 8kHz 8-bit stereo raw audio dump via ffmpeg for instant peak computing
    QProcess proc;
    QStringList args;
    args << "-v" << "quiet"
         << "-i" << filePath
         << "-vn"
         << "-ac" << "2"
         << "-ar" << "8000"
         << "-f" << "u8"
         << "-";

    proc.start("ffmpeg", args);
    if (!proc.waitForStarted(2000)) {
        return qMakePair(peaksL, peaksR);
    }

    QByteArray rawData;
    while (proc.waitForReadyRead(300)) {
        rawData.append(proc.readAllStandardOutput());
    }
    rawData.append(proc.readAllStandardOutput());
    if (!proc.waitForFinished(1000) && proc.state() != QProcess::NotRunning) {
        proc.kill();
        proc.waitForFinished(200);
    }

    if (rawData.isEmpty()) {
        return qMakePair(peaksL, peaksR);
    }

    const quint8 *bytes = reinterpret_cast<const quint8 *>(rawData.constData());
    int totalFrames = rawData.size() / 2; // 2 bytes per stereo frame (L, R)
    int chunkSize = totalFrames / numSamples;
    if (chunkSize < 1) chunkSize = 1;

    float maxAmpL = 0.001f;
    float maxAmpR = 0.001f;

    for (int i = 0; i < numSamples; ++i) {
        int startFrame = i * chunkSize;
        int endFrame = qMin(startFrame + chunkSize, totalFrames);
        float peakL = 0.0f;
        float peakR = 0.0f;

        for (int f = startFrame; f < endFrame; ++f) {
            float ampL = std::abs(static_cast<float>(bytes[f * 2]) - 128.0f) / 128.0f;
            float ampR = std::abs(static_cast<float>(bytes[f * 2 + 1]) - 128.0f) / 128.0f;
            if (ampL > peakL) peakL = ampL;
            if (ampR > peakR) peakR = ampR;
        }

        peaksL[i] = peakL;
        peaksR[i] = peakR;
        if (peakL > maxAmpL) maxAmpL = peakL;
        if (peakR > maxAmpR) maxAmpR = peakR;
    }

    // Normalize peaks between 0.04 and 1.0
    for (int i = 0; i < numSamples; ++i) {
        peaksL[i] = qMax(0.04f, peaksL[i] / maxAmpL);
        peaksR[i] = qMax(0.04f, peaksR[i] / maxAmpR);
    }

    return qMakePair(peaksL, peaksR);
}

QVector<float> AudioProcessor::extractPcmData(const QString &filePath, int targetSampleRate, int maxDurationSec)
{
    QVector<float> pcm;
    if (filePath.isEmpty() || !QFileInfo::exists(filePath) || targetSampleRate <= 0) {
        return pcm;
    }

    QProcess proc;
    QStringList args;
    args << "-v" << "quiet";
    if (maxDurationSec > 0) {
        args << "-t" << QString::number(maxDurationSec);
    }
    args << "-i" << filePath
         << "-vn"
         << "-ac" << "1"
         << "-ar" << QString::number(targetSampleRate)
         << "-f" << "s16le"
         << "-";

    proc.start("ffmpeg", args);
    if (!proc.waitForFinished(6000) || proc.exitCode() != 0) {
        return pcm;
    }

    QByteArray raw = proc.readAllStandardOutput();
    int numSamples = raw.size() / 2;
    if (numSamples <= 0) return pcm;

    pcm.resize(numSamples);
    const qint16 *s16 = reinterpret_cast<const qint16 *>(raw.constData());
    for (int i = 0; i < numSamples; ++i) {
        pcm[i] = static_cast<float>(s16[i]) / 32768.0f;
    }

    return pcm;
}

QVector<float> AudioProcessor::computeFftMagnitudes(const QVector<float> &pcmSamples, int sampleRate, int numBands)
{
    QVector<float> bands(numBands, 0.0f);
    int N = pcmSamples.size();
    if (N < 64 || sampleRate <= 0 || numBands <= 0) {
        return bands;
    }

    // Ensure power of 2 size up to 1024 for high-speed computation
    int fftSize = 1;
    while (fftSize * 2 <= N && fftSize < 1024) {
        fftSize *= 2;
    }

    // Apply Hann window and copy real/imaginary parts
    std::vector<std::complex<double>> x(fftSize);
    for (int i = 0; i < fftSize; ++i) {
        double w = 0.5 * (1.0 - std::cos(2.0 * M_PI * i / (fftSize - 1)));
        x[i] = std::complex<double>(pcmSamples[i] * w, 0.0);
    }

    // In-place Cooley-Tukey Radix-2 FFT
    // 1. Bit-reversal permutation
    for (int i = 1, j = 0; i < fftSize; ++i) {
        int bit = fftSize >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(x[i], x[j]);
        }
    }

    // 2. Butterfly computations
    for (int len = 2; len <= fftSize; len <<= 1) {
        double angle = -2.0 * M_PI / len;
        std::complex<double> wlen(std::cos(angle), std::sin(angle));
        for (int i = 0; i < fftSize; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (int j = 0; j < len / 2; ++j) {
                std::complex<double> u = x[i + j];
                std::complex<double> v = x[i + j + len / 2] * w;
                x[i + j] = u + v;
                x[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }

    // Compute magnitudes and bin into logarithmic frequency bands (20Hz to 20kHz)
    double minLog = std::log10(20.0);
    double maxLog = std::log10(20000.0);
    double freqPerBin = static_cast<double>(sampleRate) / fftSize;

    QVector<int> binCounts(numBands, 0);
    int halfSize = fftSize / 2;

    for (int k = 1; k < halfSize; ++k) {
        double freq = k * freqPerBin;
        if (freq < 20.0 || freq > 20000.0) continue;

        double logF = std::log10(freq);
        double frac = (logF - minLog) / (maxLog - minLog);
        int bandIdx = static_cast<int>(frac * numBands);
        bandIdx = std::clamp(bandIdx, 0, numBands - 1);

        double mag = std::abs(x[k]) / (fftSize / 2);
        bands[bandIdx] += static_cast<float>(mag);
        binCounts[bandIdx]++;
    }

    // Normalize and scale with psychoacoustic logarithmic boost
    for (int b = 0; b < numBands; ++b) {
        if (binCounts[b] > 0) {
            bands[b] /= binCounts[b];
        }
        // Gain boost for visual punch
        float val = bands[b] * 3.5f;
        bands[b] = std::clamp(val, 0.0f, 1.0f);
    }

    return bands;
}

bool AudioProcessor::trimAudio(const QString &inputPath,
                              const QString &outputPath,
                              const AudioTrimOptions &options,
                              std::function<void(int)> progressCallback)
{
    if (inputPath.isEmpty() || outputPath.isEmpty() || !QFileInfo::exists(inputPath)) {
        return false;
    }

    QProcess proc;
    QStringList args;
    args << "-y";

    // Start time offset
    double startSec = static_cast<double>(options.startMs) / 1000.0;
    args << "-ss" << QString::number(startSec, 'f', 3);

    // If duration specified
    if (options.endMs > options.startMs) {
        double durationSec = static_cast<double>(options.endMs - options.startMs) / 1000.0;
        args << "-t" << QString::number(durationSec, 'f', 3);
    }

    args << "-i" << inputPath;

    // Filters check (Fade in, Fade out, Loudnorm, Voice filter)
    QStringList filters;
    double durationSec = (options.endMs > options.startMs) ? static_cast<double>(options.endMs - options.startMs) / 1000.0 : 0.0;

    if (options.fadeInSec > 0.0) {
        filters << QString("afade=t=in:ss=0:d=%1").arg(options.fadeInSec, 0, 'f', 2);
    }
    if (options.fadeOutSec > 0.0 && durationSec > options.fadeOutSec) {
        double fadeStart = durationSec - options.fadeOutSec;
        filters << QString("afade=t=out:st=%1:d=%2").arg(fadeStart, 0, 'f', 2).arg(options.fadeOutSec, 0, 'f', 2);
    }
    // 1. Acoustic low-cut filter (traffic, wind, desk handling rumble)
    if (options.lowCutHz > 0) {
        filters << QString("highpass=f=%1").arg(options.lowCutHz);
    }
    // 1b. Acoustic high-cut filter (low-pass to remove ultrasonic noise / harsh highs)
    if (options.highCutHz > 0 && options.highCutHz < 20000) {
        filters << QString("lowpass=f=%1").arg(options.highCutHz);
    }
    // 2. Electrical hum notch filter (50Hz EU / 60Hz US mains hum)
    if (options.dehumHz > 0) {
        filters << QString("bandreject=f=%1:w=5").arg(options.dehumHz);
    }
    // 3. De-clicker / De-pop for vinyl scratches or microphone pops
    if (options.declick) {
        filters << "adeclick=w=55:o=75:a=2:m=a";
    }
    // 4. Adaptive FFT spectral denoiser (PC fan whine, microphone hiss, continuous static)
    if (options.denoiseDb > 0) {
        filters << QString("afftdn=nr=%1:nf=-25:tn=1").arg(options.denoiseDb);
    }
    // 5. De-esser (parametric attenuation for sharp harsh vocal sibilants)
    if (options.deesser) {
        int dFreq = options.deessFreqHz > 0 ? options.deessFreqHz : 6500;
        double dDepth = options.deessDepthDb < 0 ? options.deessDepthDb : -6.0;
        filters << QString("equalizer=f=%1:width_type=q:w=1.5:g=%2").arg(dFreq).arg(dDepth, 0, 'f', 1);
    }
    // 6. Noise gate (suppresses background ambient hiss during pauses between words;
    //    FFmpeg agate expects linear 0..1 values: -35 dB ~= 0.0178, -40 dB = 0.01)
    if (options.noiseGate) {
        filters << "agate=threshold=0.0178:ratio=3:range=0.01:attack=10:release=150";
    }
    // 7. Speech clarity & vocal presence enhancement (parametric presence boost)
    if (options.voiceEnhancer) {
        int vFreq = options.voiceFreqHz > 0 ? options.voiceFreqHz : 3000;
        double vGain = options.voiceGainDb > 0 ? options.voiceGainDb : 3.5;
        filters << QString("equalizer=f=%1:width_type=q:w=1:g=%2").arg(vFreq).arg(vGain, 0, 'f', 1);
    } else if (options.voiceFilter && options.lowCutHz == 0 && options.denoiseDb == 0) {
        // Fallback for legacy caller
        filters << "highpass=f=80,lowpass=f=8000";
    }
    // 8. EBU R128 loudness normalization
    if (options.normalizeLoudness) {
        filters << "loudnorm=I=-16:TP=-1.5:LRA=11";
    }

    // 9. Spatial and channel remix mode
    switch (options.channelMode) {
    case ChannelMode::StereoToMono:
        filters << "pan=mono|c0=0.5*c0+0.5*c1";
        break;
    case ChannelMode::SwapChannels:
        filters << "pan=stereo|c0=c1|c1=c0";
        break;
    case ChannelMode::LeftOnly:
        filters << "pan=stereo|c0=c0|c1=c0";
        break;
    case ChannelMode::RightOnly:
        filters << "pan=stereo|c0=c1|c1=c1";
        break;
    case ChannelMode::VocalRemover:
        filters << "pan=stereo|c0=c0-c1|c1=c1-c0";
        break;
    default:
        break;
    }

    // 10. Pitch Shift in semitones (without altering speed)
    if (options.pitchSemitones != 0) {
        double scale = std::pow(2.0, static_cast<double>(options.pitchSemitones) / 12.0);
        filters << QString("rubberband=pitch=%1").arg(scale, 0, 'f', 4);
    }

    // 11. Time Stretch / Speed factor (without altering pitch)
    if (std::abs(options.timeStretch - 1.0) > 0.01) {
        double speed = std::clamp(options.timeStretch, 0.5, 2.0);
        filters << QString("atempo=%1").arg(speed, 0, 'f', 2);
    }

    // 12. Audio Reverse (playback backwards)
    if (options.reverseAudio) {
        filters << "areverse";
    }

    // 13. Automatic silence removal (stop_periods=-1 removes ALL internal pauses, not just the first)
    if (options.removeSilence) {
        const int db = qBound(-70, options.removeSilenceDb, -15);
        const double dur = qBound(0.1, options.removeSilenceMinSec, 5.0);
        filters << QString("silenceremove=start_periods=1:start_duration=0.1:start_threshold=%1dB:stop_periods=-1:stop_duration=%2:stop_threshold=%1dB")
                       .arg(db).arg(dur, 0, 'f', 2);
    }

    // 14. 10-Band Graphic Equalizer, Pre-Amp, True-Peak Limiter, & Stereo Widener
    if (options.equalizerEnabled) {
        QString eqFilter = EqualizerManager::buildFfmpegFilterString(options.equalizerPreset);
        if (!eqFilter.isEmpty()) {
            filters << eqFilter;
        }
    }

    bool hasAudioFilters = !filters.isEmpty();
    if (!hasAudioFilters && options.losslessCopy && options.outputFormat == "copy") {
        args << "-c" << "copy";
    } else {
        QString outFmt = options.outputFormat.toLower();
        if (outFmt.isEmpty() || outFmt == QLatin1String("copy")) {
            outFmt = QFileInfo(outputPath).suffix().toLower();
        }

        // Preserve attached cover art on containers that support it; strip video streams on WAV/OGG/Opus
        if (outFmt == QLatin1String("mp3") || outFmt == QLatin1String("flac") ||
            outFmt == QLatin1String("aac") || outFmt == QLatin1String("m4a")) {
            args << "-map" << "0:a" << "-map" << "0:v?" << "-c:v" << "copy" << "-disposition:v:0" << "attached_pic";
        } else {
            args << "-vn";
        }

        if (hasAudioFilters) {
            args << "-af" << filters.join(",");
        }

        // Custom Sample Rate override
        if (options.targetSampleRate > 0) {
            args << "-ar" << QString::number(options.targetSampleRate);
        }

        // Custom Bitrate determination
        int bitrate = options.targetBitrateKbps > 0 ? options.targetBitrateKbps : 320;

        if (outFmt == "mp3") {
            args << "-c:a" << "libmp3lame" << "-b:a" << QString("%1k").arg(bitrate);
        } else if (outFmt == "flac") {
            args << "-c:a" << "flac";
        } else if (outFmt == "wav") {
            args << "-c:a" << "pcm_s16le";
        } else if (outFmt == "aac" || outFmt == "m4a") {
            int aacBitrate = options.targetBitrateKbps > 0 ? options.targetBitrateKbps : 256;
            args << "-c:a" << "aac" << "-b:a" << QString("%1k").arg(aacBitrate);
        } else if (outFmt == "ogg") {
            args << "-c:a" << "libvorbis";
            if (options.targetBitrateKbps > 0) {
                args << "-b:a" << QString("%1k").arg(options.targetBitrateKbps);
            } else {
                args << "-q:a" << "6";
            }
        } else if (outFmt == "opus") {
            int opusBitrate = options.targetBitrateKbps > 0 ? options.targetBitrateKbps : 192;
            args << "-c:a" << "libopus" << "-b:a" << QString("%1k").arg(opusBitrate);
        }
    }

    QFileInfo inFi(inputPath);
    QFileInfo outFi(outputPath);
    const bool isSameFile = (!inFi.canonicalFilePath().isEmpty() &&
                             inFi.canonicalFilePath() == outFi.canonicalFilePath()) ||
                            (inFi.absoluteFilePath() == outFi.absoluteFilePath());
    const QString actualOutPath = isSameFile
        ? outFi.dir().filePath(QString(".bubez_trim_%1.%2").arg(outFi.completeBaseName(), outFi.suffix()))
        : outputPath;

    args << actualOutPath;

    if (progressCallback) progressCallback(10);
    proc.start("ffmpeg", args);
    if (!proc.waitForFinished(60000)) {
        proc.kill();
        if (isSameFile) QFile::remove(actualOutPath);
        return false;
    }
    if (progressCallback) progressCallback(100);

    if (proc.exitCode() != 0 || !QFileInfo::exists(actualOutPath)) {
        if (isSameFile) QFile::remove(actualOutPath);
        return false;
    }

    if (isSameFile) {
        if (!atomicReplaceFile(actualOutPath, outputPath)) {
            return false;
        }
    }

    return QFileInfo::exists(outputPath);
}

bool AudioProcessor::extractAudioFromVideo(const QString &videoPath,
                                          const QString &outputPath,
                                          const QString &format,
                                          std::function<void(int)> progressCallback)
{
    if (videoPath.isEmpty() || outputPath.isEmpty() || !QFileInfo::exists(videoPath)) {
        return false;
    }

    QProcess proc;
    QStringList args;
    args << "-y" << "-i" << videoPath << "-vn";

    QString fmt = format.toLower();
    if (fmt == "copy") {
        args << "-c:a" << "copy";
    } else if (fmt == "mp3") {
        args << "-c:a" << "libmp3lame" << "-b:a" << "320k";
    } else if (fmt == "flac") {
        args << "-c:a" << "flac";
    } else if (fmt == "wav") {
        args << "-c:a" << "pcm_s16le";
    } else if (fmt == "aac" || fmt == "m4a") {
        args << "-c:a" << "aac" << "-b:a" << "256k";
    } else if (fmt == "ogg") {
        args << "-c:a" << "libvorbis" << "-q:a" << "6";
    } else {
        args << "-c:a" << "libmp3lame" << "-b:a" << "320k";
    }

    args << outputPath;

    if (progressCallback) progressCallback(20);
    proc.start("ffmpeg", args);
    if (!proc.waitForFinished(120000)) {
        proc.kill();
        return false;
    }
    if (progressCallback) progressCallback(100);

    return (proc.exitCode() == 0 && QFileInfo::exists(outputPath));
}

namespace {

quint32 readLe32Local(const char *p)
{
    const auto *u = reinterpret_cast<const uchar *>(p);
    return static_cast<quint32>(u[0]) |
           (static_cast<quint32>(u[1]) << 8) |
           (static_cast<quint32>(u[2]) << 16) |
           (static_cast<quint32>(u[3]) << 24);
}

void appendLe32Local(QByteArray &out, quint32 v)
{
    out.append(static_cast<char>(v & 0xFF));
    out.append(static_cast<char>((v >> 8) & 0xFF));
    out.append(static_cast<char>((v >> 16) & 0xFF));
    out.append(static_cast<char>((v >> 24) & 0xFF));
}

bool writeApev2Metadata(const QString &filePath,
                        const QString &tempOut,
                        const AudioMetadata &metadata,
                        const QString &coverImagePath,
                        bool removeCover)
{
    QFile in(filePath);
    if (!in.open(QIODevice::ReadOnly)) return false;

    const qint64 fileSize = in.size();
    qint64 audioEnd = fileSize;

    // Check for trailing ID3v1 (128 bytes starting with "TAG")
    qint64 apeFooterSearchEnd = fileSize;
    if (fileSize >= 128 && in.seek(fileSize - 128)) {
        if (in.read(3) == "TAG") {
            apeFooterSearchEnd = fileSize - 128;
            audioEnd = apeFooterSearchEnd;
        }
    }

    // Parse and strip any existing trailing APEv2 tag block, preserving Cover Art (Front) if needed
    QByteArray preservedCoverItem;
    if (apeFooterSearchEnd >= 32 && in.seek(apeFooterSearchEnd - 32)) {
        const QByteArray footer = in.read(32);
        if (footer.size() == 32 && footer.startsWith("APETAGEX")) {
            const quint32 version = readLe32Local(footer.constData() + 8);
            const quint32 tagSize = readLe32Local(footer.constData() + 12);
            const quint32 itemCount = readLe32Local(footer.constData() + 16);
            const quint32 flags = readLe32Local(footer.constData() + 20);
            const bool hasHeader = (flags & 0x80000000u) != 0;
            const qint64 totalBlockBytes = static_cast<qint64>(tagSize) + (hasHeader ? 32 : 0);

            if (version >= 1000 && tagSize >= 32 && totalBlockBytes <= apeFooterSearchEnd) {
                const qint64 itemsStart = apeFooterSearchEnd - static_cast<qint64>(tagSize);
                const qint64 itemsLen = static_cast<qint64>(tagSize) - 32;
                audioEnd = apeFooterSearchEnd - totalBlockBytes;

                if (!removeCover && coverImagePath.isEmpty() && itemsLen > 0 && itemsLen <= 25 * 1024 * 1024) {
                    if (in.seek(itemsStart)) {
                        const QByteArray oldItems = in.read(itemsLen);
                        qint64 off = 0;
                        for (quint32 i = 0; i < itemCount && off + 8 <= oldItems.size(); ++i) {
                            const quint32 valSize = readLe32Local(oldItems.constData() + off);
                            const quint32 itemFlags = readLe32Local(oldItems.constData() + off + 4);
                            off += 8;
                            const int nul = oldItems.indexOf('\0', static_cast<int>(off));
                            if (nul < 0) break;
                            const QByteArray key = oldItems.mid(static_cast<int>(off), nul - static_cast<int>(off));
                            const qint64 valStart = nul + 1;
                            if (valStart + static_cast<qint64>(valSize) > oldItems.size()) break;
                            if (key.compare("Cover Art (Front)", Qt::CaseInsensitive) == 0 && (itemFlags & 0x06u) == 0x02u) {
                                preservedCoverItem = oldItems.mid(static_cast<int>(valStart), static_cast<int>(valSize));
                                break;
                            }
                            off = valStart + static_cast<qint64>(valSize);
                        }
                    }
                }
            }
        }
    }

    QByteArray itemsData;
    quint32 outItemCount = 0;
    auto addTextItem = [&](const QByteArray &key, const QString &val) {
        const QString trimmed = val.trimmed();
        if (trimmed.isEmpty()) return;
        const QByteArray utf8 = trimmed.toUtf8();
        appendLe32Local(itemsData, static_cast<quint32>(utf8.size()));
        appendLe32Local(itemsData, 0u);
        itemsData.append(key);
        itemsData.append('\0');
        itemsData.append(utf8);
        ++outItemCount;
    };

    addTextItem("Title", metadata.title);
    addTextItem("Artist", metadata.artist);
    addTextItem("Album", metadata.album);
    addTextItem("Album Artist", metadata.albumArtist);
    addTextItem("Genre", metadata.genre);
    const QString effDate = !metadata.date.isEmpty() ? metadata.date : metadata.year;
    addTextItem("Year", effDate);
    addTextItem("Track", metadata.trackNumber);
    addTextItem("Disc", metadata.discNumber);
    if (metadata.isCompilation) addTextItem("Compilation", QStringLiteral("1"));
    addTextItem("Comment", metadata.comment);

    if (!removeCover) {
        QByteArray coverPayload;
        if (!coverImagePath.isEmpty() && QFileInfo::exists(coverImagePath)) {
            QFile cf(coverImagePath);
            if (cf.open(QIODevice::ReadOnly)) {
                const QByteArray imgBytes = cf.readAll();
                if (!imgBytes.isEmpty()) {
                    const QString ext = QFileInfo(coverImagePath).suffix().toLower();
                    const QByteArray desc = (ext == QLatin1String("png")) ? QByteArray("cover.png") : QByteArray("cover.jpg");
                    coverPayload = desc + '\0' + imgBytes;
                }
            }
        } else if (!preservedCoverItem.isEmpty()) {
            coverPayload = preservedCoverItem;
        }
        if (!coverPayload.isEmpty()) {
            appendLe32Local(itemsData, static_cast<quint32>(coverPayload.size()));
            appendLe32Local(itemsData, 2u); // Binary item
            itemsData.append("Cover Art (Front)");
            itemsData.append('\0');
            itemsData.append(coverPayload);
            ++outItemCount;
        }
    }

    QFile out(tempOut);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;

    // Copy raw audio bitstream up to audioEnd
    if (!in.seek(0)) {
        out.close();
        QFile::remove(tempOut);
        return false;
    }
    qint64 remaining = audioEnd;
    QByteArray buf;
    buf.resize(65536);
    while (remaining > 0) {
        const qint64 chunk = in.read(buf.data(), qMin<qint64>(buf.size(), remaining));
        if (chunk <= 0 || out.write(buf.constData(), chunk) != chunk) {
            out.close();
            QFile::remove(tempOut);
            return false;
        }
        remaining -= chunk;
    }
    in.close();

    if (outItemCount > 0) {
        const quint32 tagSize = static_cast<quint32>(itemsData.size() + 32);
        auto buildHeaderOrFooter = [&](bool isHeader) -> QByteArray {
            QByteArray b;
            b.reserve(32);
            b.append("APETAGEX", 8);
            appendLe32Local(b, 2000u);
            appendLe32Local(b, tagSize);
            appendLe32Local(b, outItemCount);
            appendLe32Local(b, isHeader ? (0x80000000u | 0x20000000u) : 0x80000000u);
            b.append(8, '\0');
            return b;
        };
        const QByteArray hdr = buildHeaderOrFooter(true);
        const QByteArray ftr = buildHeaderOrFooter(false);
        if (out.write(hdr) != hdr.size() ||
            out.write(itemsData) != itemsData.size() ||
            out.write(ftr) != ftr.size()) {
            out.close();
            QFile::remove(tempOut);
            return false;
        }
    }

    out.flush();
    out.close();
    return true;
}

} // namespace

bool AudioProcessor::writeMetadata(const QString &filePath,
                                  const AudioMetadata &metadata,
                                  const QString &coverImagePath,
                                  bool removeCover,
                                  int targetCoverStreamIndex)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return false;
    }

    QFileInfo fi(filePath);
    QString ext = fi.suffix();
    const QString extLower = ext.toLower();
    // Place the temporary file in the same directory on disk as the target file
    // (avoids filling /tmp RAM tmpfs on large files and allows atomic same-filesystem rename).
    QDir targetDir = fi.dir();
    QString tempOut = targetDir.filePath(QString(".bubez_meta_%1.%2").arg(fi.completeBaseName(), ext));
    {
        QFile testWrite(tempOut);
        if (!testWrite.open(QIODevice::WriteOnly)) {
            tempOut = QDir::tempPath() + QString("/bubez_meta_%1.%2").arg(fi.baseName(), ext);
        } else {
            testWrite.close();
            testWrite.remove();
        }
    }

    // FFmpeg has no muxer for Musepack (.mpc); write a clean APEv2 tag block natively in C++.
    if (extLower == QLatin1String("mpc")) {
        if (!writeApev2Metadata(filePath, tempOut, metadata, coverImagePath, removeCover)) {
            QFile::remove(tempOut);
            return false;
        }
        return atomicReplaceFile(tempOut, filePath);
    }

    // Containers whose FFmpeg muxers reject raw -c copy attached_pic video streams
    static const QSet<QString> noEmbeddedCoverExts = {
        QStringLiteral("wav"), QStringLiteral("ogg"), QStringLiteral("oga"),
        QStringLiteral("opus"), QStringLiteral("ape"), QStringLiteral("wv")
    };
    const bool containerSupportsCover = !noEmbeddedCoverExts.contains(extLower);
    bool embeddingCover = containerSupportsCover && !coverImagePath.isEmpty() && QFileInfo::exists(coverImagePath);

    // Convert non-JPEG/PNG cover images (e.g. WebP/BMP) to temporary JPEG so MP3/M4A/FLAC muxers accept -c copy
    QString effectiveCoverPath = coverImagePath;
    QString convertedTempCover;
    if (embeddingCover) {
        const QString covExt = QFileInfo(coverImagePath).suffix().toLower();
        if (covExt != QLatin1String("jpg") && covExt != QLatin1String("jpeg") && covExt != QLatin1String("png")) {
            QImage img(coverImagePath);
            if (!img.isNull()) {
                QTemporaryFile tmpCov(QDir::tempPath() + QStringLiteral("/bubez_cov_XXXXXX.jpg"));
                tmpCov.setAutoRemove(false);
                if (tmpCov.open()) {
                    const QString tmpCovPath = tmpCov.fileName();
                    tmpCov.close();
                    if (img.save(tmpCovPath, "JPG", 92)) {
                        convertedTempCover = tmpCovPath;
                        effectiveCoverPath = tmpCovPath;
                    } else {
                        QFile::remove(tmpCovPath);
                    }
                }
            }
        }
    }

    // Probe existing embedded image stream count so replacing/removing one image preserves all others
    int existingVStreams = 0;
    if (embeddingCover || (removeCover && containerSupportsCover && targetCoverStreamIndex >= 0)) {
        QProcess probe;
        probe.start("ffprobe", {
            "-v", "quiet",
            "-select_streams", "v",
            "-show_entries", "stream=index",
            "-of", "csv=p=0",
            filePath
        });
        if (probe.waitForFinished(2000) && probe.exitCode() == 0) {
            const QString out = QString::fromUtf8(probe.readAllStandardOutput()).trimmed();
            if (!out.isEmpty()) {
                existingVStreams = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts).size();
            }
        }
    }

    QProcess proc;
    QStringList args;
    args << "-y" << "-i" << filePath;

    if (embeddingCover) {
        args << "-i" << effectiveCoverPath;
        args << "-map" << "0:a";
        int outVCount = 0;
        if (targetCoverStreamIndex == -2) {
            // Append new image as an additional embedded cover stream while keeping all existing ones
            for (int j = 0; j < existingVStreams; ++j) {
                args << "-map" << QStringLiteral("0:v:%1").arg(j);
                ++outVCount;
            }
            args << "-map" << "1:0";
            ++outVCount;
        } else {
            // Replace target stream (default 0 = Front Cover) while preserving all other embedded images
            const int replaceIdx = qMax(0, targetCoverStreamIndex);
            if (existingVStreams == 0 || replaceIdx >= existingVStreams) {
                for (int j = 0; j < existingVStreams; ++j) {
                    args << "-map" << QStringLiteral("0:v:%1").arg(j);
                    ++outVCount;
                }
                args << "-map" << "1:0";
                ++outVCount;
            } else {
                for (int j = 0; j < existingVStreams; ++j) {
                    if (j == replaceIdx) {
                        args << "-map" << "1:0";
                    } else {
                        args << "-map" << QStringLiteral("0:v:%1").arg(j);
                    }
                    ++outVCount;
                }
            }
        }
        args << "-c" << "copy";
        for (int j = 0; j < outVCount; ++j) {
            args << QStringLiteral("-disposition:v:%1").arg(j) << "attached_pic";
        }
    } else if (removeCover && containerSupportsCover) {
        if (targetCoverStreamIndex >= 0 && existingVStreams > 1 && targetCoverStreamIndex < existingVStreams) {
            // Remove ONLY the targeted embedded image stream, preserving all other embedded images
            args << "-map" << "0:a";
            int outVCount = 0;
            for (int j = 0; j < existingVStreams; ++j) {
                if (j == targetCoverStreamIndex) continue;
                args << "-map" << QStringLiteral("0:v:%1").arg(j);
                ++outVCount;
            }
            args << "-c" << "copy";
            for (int j = 0; j < outVCount; ++j) {
                args << QStringLiteral("-disposition:v:%1").arg(j) << "attached_pic";
            }
        } else {
            args << "-vn" << "-c:a" << "copy";
        }
    } else {
        // Preserve audio AND all existing embedded image streams untouched
        args << "-map" << "0:a" << "-map" << "0:v?" << "-c" << "copy";
    }

    // Metadata tags (always emit standard keys so clearing a field in the editor removes the tag).
    // For OGG/Opus containers, Vorbis comments reside on stream 0:a:0, so emit -metadata:s:a:0 as well.
    const bool isVorbisStreamContainer = (extLower == QLatin1String("ogg") ||
                                          extLower == QLatin1String("oga") ||
                                          extLower == QLatin1String("opus"));
    auto addTag = [&](const QString &key, const QString &val) {
        const QString kv = QStringLiteral("%1=%2").arg(key, val);
        args << QStringLiteral("-metadata") << kv;
        if (isVorbisStreamContainer) {
            args << QStringLiteral("-metadata:s:a:0") << kv;
        }
    };

    addTag(QStringLiteral("title"), metadata.title);
    addTag(QStringLiteral("artist"), metadata.artist);
    addTag(QStringLiteral("album"), metadata.album);
    addTag(QStringLiteral("album_artist"), metadata.albumArtist);
    // Clear legacy duplicate alias keys (e.g. "ALBUM ARTIST" with space or "ALBUMARTIST")
    // so stale per-track values never coexist alongside the authoritative album_artist tag.
    addTag(QStringLiteral("ALBUM ARTIST"), QString());
    addTag(QStringLiteral("ALBUMARTIST"), QString());
    addTag(QStringLiteral("genre"), metadata.genre);
    const QString effDate = !metadata.date.isEmpty() ? metadata.date : metadata.year;
    const QString effYear = !metadata.year.isEmpty() ? metadata.year : metadata.date.left(4);
    addTag(QStringLiteral("date"), effDate);
    addTag(QStringLiteral("year"), effYear);
    addTag(QStringLiteral("track"), metadata.trackNumber);
    addTag(QStringLiteral("disc"), metadata.discNumber);
    addTag(QStringLiteral("compilation"), metadata.isCompilation ? QStringLiteral("1") : QString());
    addTag(QStringLiteral("comment"), metadata.comment);

    args << tempOut;

    proc.start("ffmpeg", args);
    const bool ok = proc.waitForFinished(30000) && proc.exitCode() == 0;
    if (!convertedTempCover.isEmpty()) {
        QFile::remove(convertedTempCover);
    }
    if (!ok) {
        QFile::remove(tempOut);
        return false;
    }

    // Atomically replace original file without risking data loss on rename failure
    return atomicReplaceFile(tempOut, filePath);
}

bool AudioProcessor::renameAudioFile(const QString &oldPath,
                                    const QString &newFileName,
                                    QString &outNewPath,
                                    QString &outError)
{
    if (oldPath.isEmpty() || !QFileInfo::exists(oldPath)) {
        outError = "Original file does not exist.";
        return false;
    }

    // Sanitize new file name: remove path separators and invalid characters
    QString cleanName = QFileInfo(newFileName).fileName().trimmed();
    static const QRegularExpression invalidChars(R"([<>:"/\\|?*])");
    cleanName.remove(invalidChars);
    if (cleanName.isEmpty()) {
        outError = "New file name is invalid.";
        return false;
    }

    QFileInfo fi(oldPath);
    QDir parentDir = fi.dir();
    QString targetPath = parentDir.filePath(cleanName);

    if (fi.fileName() == cleanName) {
        // Exact same filename already on disk
        outNewPath = oldPath;
        return true;
    }

    const QString oldCanon = QFileInfo(oldPath).canonicalFilePath();
    const QString targetCanon = QFileInfo(targetPath).canonicalFilePath();
    if (!oldCanon.isEmpty() && oldCanon == targetCanon) {
        // Case-only rename on a case-insensitive filesystem requires a two-step rename via temp name
        const QString tmpPath = parentDir.filePath(
            QStringLiteral(".bubez_case_%1_%2").arg(QCoreApplication::applicationPid()).arg(cleanName));
        QFile::remove(tmpPath);
        if (!QFile::rename(oldPath, tmpPath)) {
            outError = QCoreApplication::translate("AudioProcessor", "Failed to stage case-only rename for: %1").arg(cleanName);
            return false;
        }
        if (!QFile::rename(tmpPath, targetPath)) {
            QFile::rename(tmpPath, oldPath);
            outError = QCoreApplication::translate("AudioProcessor", "Failed to complete case-only rename to: %1").arg(cleanName);
            return false;
        }
        outNewPath = targetPath;
        return true;
    }

    if (QFileInfo::exists(targetPath)) {
        outError = QCoreApplication::translate("AudioProcessor", "Target file already exists: %1").arg(cleanName);
        return false;
    }

    if (!QFile::rename(oldPath, targetPath)) {
        outError = QCoreApplication::translate("AudioProcessor", "Failed to rename file to: %1").arg(cleanName);
        return false;
    }

    outNewPath = targetPath;
    return true;
}

bool AudioProcessor::detectAudioBoundaries(const QString &filePath,
                                          qint64 &outStartMs,
                                          qint64 &outEndMs,
                                          int silenceThresholdDb,
                                          double minSilenceDurationSec,
                                          int paddingMs)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return false;
    }

    AudioMetadata meta = readMetadata(filePath);
    if (meta.durationMs <= 0) {
        return false;
    }

    outStartMs = 0;
    outEndMs = meta.durationMs;

    const double clampedDur = qBound(0.05, minSilenceDurationSec, 10.0);
    const int clampedDb = qBound(-80, silenceThresholdDb, -10);
    const int clampedPad = qBound(0, paddingMs, 1000);

    QProcess proc;
    QStringList args;
    args << "-i" << filePath
         << "-af" << QString("silencedetect=noise=%1dB:d=%2").arg(clampedDb).arg(clampedDur, 0, 'f', 2)
         << "-f" << "null" << "-";

    proc.start("ffmpeg", args);
    if (!proc.waitForFinished(30000)) {
        proc.kill();
        return false;
    }

    const QString output = QString::fromUtf8(proc.readAllStandardError());
    const QStringList lines = output.split('\n');

    struct SilenceInterval {
        double startSec = -1.0;
        double endSec = -1.0; // -1.0 means open until EOF
    };
    QVector<SilenceInterval> intervals;

    static const QRegularExpression reStart(QStringLiteral("silence_start:\\s*(-?[0-9.]+)"));
    static const QRegularExpression reEnd(QStringLiteral("silence_end:\\s*([0-9.]+)"));

    for (const QString &line : lines) {
        auto mStart = reStart.match(line);
        if (mStart.hasMatch()) {
            SilenceInterval iv;
            iv.startSec = qMax(0.0, mStart.captured(1).toDouble());
            intervals.append(iv);
        }
        auto mEnd = reEnd.match(line);
        if (mEnd.hasMatch()) {
            const double endVal = mEnd.captured(1).toDouble();
            if (!intervals.isEmpty() && intervals.last().endSec < 0.0) {
                intervals.last().endSec = endVal;
            } else {
                // FFmpeg occasionally emits silence_end without silence_start when silence starts at 0.0
                SilenceInterval iv;
                iv.startSec = 0.0;
                iv.endSec = endVal;
                intervals.append(iv);
            }
        }
    }

    if (intervals.isEmpty()) {
        return false;
    }

    const double totalSec = static_cast<double>(meta.durationMs) / 1000.0;

    // 1. Trim leading silence ONLY if the first silent interval actually starts at the beginning of the track
    const SilenceInterval &firstIv = intervals.first();
    if (firstIv.startSec <= 0.15 && firstIv.endSec > 0.0 && firstIv.endSec < totalSec - 0.1) {
        const qint64 detectedStartMs = static_cast<qint64>(firstIv.endSec * 1000.0);
        outStartMs = qMax<qint64>(0, detectedStartMs - clampedPad);
    }

    // 2. Trim trailing silence ONLY if the last silent interval reaches the end of the track
    const SilenceInterval &lastIv = intervals.last();
    const bool reachesEnd = (lastIv.endSec < 0.0) || (lastIv.endSec >= totalSec - 0.25);
    if (reachesEnd && lastIv.startSec > 0.0) {
        const qint64 detectedEndMs = static_cast<qint64>(lastIv.startSec * 1000.0);
        const qint64 candidateEndMs = qMin<qint64>(meta.durationMs, detectedEndMs + clampedPad);
        if (candidateEndMs > outStartMs + 100) {
            outEndMs = candidateEndMs;
        }
    }

    return (outStartMs > 0 || outEndMs < meta.durationMs) && (outStartMs < outEndMs);
}

QList<CueTrack> AudioProcessor::parseCueSheet(const QString &cuePath, qint64 totalAudioDurationMs)
{
    QList<CueTrack> tracks;
    QFile file(cuePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return tracks;
    }

    // Decode CUE text safely: prefer UTF-8 (stripping optional BOM), fall back to Latin-1 for legacy EAC/Windows CUE files
    const QByteArray rawBytes = file.readAll();
    QString decoded = QString::fromUtf8(rawBytes);
    if (decoded.contains(QChar(0xFFFD))) {
        decoded = QString::fromLatin1(rawBytes);
    }
    if (decoded.startsWith(QChar(0xFEFF))) {
        decoded.remove(0, 1);
    }

    QTextStream in(&decoded, QIODevice::ReadOnly);
    QString globalPerformer;
    CueTrack currentTrack;
    bool inTrack = false;

    static const QRegularExpression rePerformer("^\\s*PERFORMER\\s+\"?(.*?)\"?\\s*$", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reTitle("^\\s*TITLE\\s+\"?(.*?)\"?\\s*$", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reTrack("^\\s*TRACK\\s+(\\d+)\\s+AUDIO", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reIndex("^\\s*INDEX\\s+01\\s+(\\d+):(\\d+):(\\d+)", QRegularExpression::CaseInsensitiveOption);

    while (!in.atEnd()) {
        QString line = in.readLine().trimmed();

        auto mPerf = rePerformer.match(line);
        if (mPerf.hasMatch()) {
            if (!inTrack) {
                globalPerformer = mPerf.captured(1).trimmed();
            } else {
                currentTrack.performer = mPerf.captured(1).trimmed();
            }
            continue;
        }

        auto mTrk = reTrack.match(line);
        if (mTrk.hasMatch()) {
            if (inTrack) {
                if (currentTrack.performer.isEmpty()) {
                    currentTrack.performer = globalPerformer;
                }
                tracks.append(currentTrack);
            }
            currentTrack = CueTrack();
            currentTrack.trackNumber = mTrk.captured(1).toInt();
            currentTrack.performer = globalPerformer;
            inTrack = true;
            continue;
        }

        auto mTit = reTitle.match(line);
        if (mTit.hasMatch() && inTrack) {
            currentTrack.title = mTit.captured(1).trimmed();
            continue;
        }

        auto mIdx = reIndex.match(line);
        if (mIdx.hasMatch() && inTrack) {
            int mm = mIdx.captured(1).toInt();
            int ss = mIdx.captured(2).toInt();
            int ff = mIdx.captured(3).toInt(); // 75 frames per second
            qint64 ms = (static_cast<qint64>(mm) * 60 + ss) * 1000 + (static_cast<qint64>(ff) * 1000 / 75);
            currentTrack.startMs = ms;
            continue;
        }
    }

    if (inTrack) {
        if (currentTrack.performer.isEmpty()) {
            currentTrack.performer = globalPerformer;
        }
        tracks.append(currentTrack);
    }

    // Calculate durations from track offsets
    for (int i = 0; i < tracks.size(); ++i) {
        if (i + 1 < tracks.size()) {
            tracks[i].durationMs = tracks[i + 1].startMs - tracks[i].startMs;
        } else if (totalAudioDurationMs > tracks[i].startMs) {
            tracks[i].durationMs = totalAudioDurationMs - tracks[i].startMs;
        }
    }

    return tracks;
}

CueValidationResult AudioProcessor::validateCueSheet(const QString &cuePath, const QString &audioPath)
{
    CueValidationResult res;
    if (!QFileInfo::exists(cuePath) || !QFileInfo::exists(audioPath)) {
        res.warnings << QObject::tr("CUE or audio file not found");
        return res;
    }

    // Check raw file for encoding corruption (replacement character U+FFFD or NUL bytes)
    QFile f(cuePath);
    if (!f.open(QIODevice::ReadOnly)) {
        res.warnings << QObject::tr("Cannot read CUE file");
        return res;
    }
    const QByteArray raw = f.readAll();
    if (raw.contains('\0')) {
        res.warnings << QObject::tr("CUE file appears binary or corrupted");
        return res;
    }

    const AudioMetadata meta = readMetadata(audioPath);
    const QList<CueTrack> tracks = parseCueSheet(cuePath, meta.durationMs);
    res.trackCount = tracks.size();
    if (tracks.size() < 2) {
        res.warnings << QObject::tr("CUE sheet has fewer than 2 tracks (%1)").arg(tracks.size());
        return res;
    }

    // Verify strictly increasing INDEX timestamps and audio duration bounds
    for (int i = 1; i < tracks.size(); ++i) {
        if (tracks[i].startMs <= tracks[i - 1].startMs) {
            res.warnings << QObject::tr("Non-increasing or duplicate INDEX timestamps at track %1").arg(i + 1);
            return res;
        }
    }
    if (meta.durationMs > 0) {
        if (tracks.last().startMs >= meta.durationMs) {
            res.warnings << QObject::tr("Last track start time exceeds audio duration");
            return res;
        }
    }

    // Inspect track durations, encoding, generic titles, and performer distribution
    QVector<qint64> durations;
    durations.reserve(tracks.size());
    int badEncodingCount = 0;
    int emptyOrGenericTitles = 0;
    int ultraShortTracks = 0;

    static const QRegularExpression reGenericTitle(
        QStringLiteral(R"(^(?:track|traccia|pista|audiotrack)?\s*\d{1,3}$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reGuestSplit(
        QStringLiteral(R"(\s+(?:feat\.?|ft\.?|featuring|with|pres\.?|presents)\s+.*$)"),
        QRegularExpression::CaseInsensitiveOption);

    QHash<QString, int> baseArtistCounts;
    int tracksWithPerformer = 0;

    for (int i = 0; i < tracks.size(); ++i) {
        const CueTrack &t = tracks[i];
        if (t.durationMs > 0) {
            durations.append(t.durationMs);
            if (i > 0 && t.durationMs < 5000) {
                ++ultraShortTracks;
            }
        }
        if (t.title.contains(QChar(0xFFFD)) || t.performer.contains(QChar(0xFFFD))) {
            ++badEncodingCount;
        }
        const QString titleTrim = t.title.trimmed();
        if (titleTrim.isEmpty() || reGenericTitle.match(titleTrim).hasMatch()) {
            ++emptyOrGenericTitles;
        }
        QString perf = t.performer.trimmed();
        if (!perf.isEmpty()) {
            ++tracksWithPerformer;
            QString base = perf;
            base.remove(reGuestSplit);
            base = base.simplified().toLower();
            if (!base.isEmpty() && base != QLatin1String("various artists") && base != QLatin1String("various")) {
                baseArtistCounts[base]++;
            }
        }
    }

    if (badEncodingCount > 0) {
        res.warnings << QObject::tr("Corrupted text encoding in %1 CUE track(s)").arg(badEncodingCount);
    }
    if (ultraShortTracks > 0) {
        res.warnings << QObject::tr("%1 track(s) shorter than 5 seconds (possible bad INDEX)").arg(ultraShortTracks);
    }
    if (durations.size() >= 3) {
        QVector<qint64> sortedDur = durations;
        std::sort(sortedDur.begin(), sortedDur.end());
        const qint64 medianDur = sortedDur[sortedDur.size() / 2];
        const qint64 lastDur = tracks.last().durationMs;
        if (medianDur > 30000 && lastDur > 25LL * 60LL * 1000LL && lastDur > medianDur * 4) {
            res.warnings << QObject::tr("Last track is unusually long (%1 min) — CUE may be truncated")
                .arg(lastDur / 60000);
        }
    }
    if (emptyOrGenericTitles * 2 >= tracks.size()) {
        res.warnings << QObject::tr("%1/%2 tracks have missing or generic titles")
            .arg(emptyOrGenericTitles).arg(tracks.size());
    }

    // Classify performers: single/guest session vs Compilation vs 2-3 artist supervision
    if (tracksWithPerformer >= 2 && baseArtistCounts.size() >= 2) {
        int maxCount = 0;
        for (auto it = baseArtistCounts.constBegin(); it != baseArtistCounts.constEnd(); ++it) {
            if (it.value() > maxCount) maxCount = it.value();
        }
        const bool hasDominant = (maxCount * 10 >= tracksWithPerformer * 6); // >= 60%
        if (!hasDominant) {
            if (baseArtistCounts.size() >= 4) {
                res.isCompilation = true;
            } else {
                res.needsArtistSupervision = true;
            }
        }
    }

    res.valid = res.warnings.isEmpty();
    return res;
}

bool AudioProcessor::splitCueSheet(const QString &audioPath,
                                  const QString &cuePath,
                                  const QString &outputDir,
                                  std::function<void(int, int, const QString&)> progressCallback,
                                  bool createSubfolder,
                                  QStringList *outCreatedFiles)
{
    if (outCreatedFiles) outCreatedFiles->clear();
    if (!QFileInfo::exists(audioPath) || !QFileInfo::exists(cuePath)) {
        return false;
    }

    AudioMetadata meta = readMetadata(audioPath);
    QList<CueTrack> tracks = parseCueSheet(cuePath, meta.durationMs);
    if (tracks.isEmpty()) {
        return false;
    }

    // Reject multi-FILE per-track CUE sheets where INDEX 01 resets to 00:00:00 for each track,
    // which would otherwise re-encode the entire audio file once per track.
    for (int i = 1; i < tracks.size(); ++i) {
        if (tracks[i].startMs <= tracks[i - 1].startMs) {
            return false;
        }
    }

    // Parse album-level metadata from CUE header (PERFORMER, TITLE, REM DATE, REM GENRE)
    QString cuePerformer;
    QString cueAlbum;
    QString cueYear;
    QString cueGenre;
    {
        QFile cueFile(cuePath);
        if (cueFile.open(QIODevice::ReadOnly)) {
            const QByteArray rawBytes = cueFile.readAll();
            QString decoded = QString::fromUtf8(rawBytes);
            if (decoded.contains(QChar(0xFFFD))) {
                decoded = QString::fromLatin1(rawBytes);
            }
            if (decoded.startsWith(QChar(0xFEFF))) {
                decoded.remove(0, 1);
            }
            QTextStream in(&decoded, QIODevice::ReadOnly);
            static const QRegularExpression rePerf("^\\s*PERFORMER\\s+\"?(.*?)\"?\\s*$", QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression reTit("^\\s*TITLE\\s+\"?(.*?)\"?\\s*$", QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression reDate("^\\s*REM\\s+DATE\\s+\"?(\\d{4}).*?\"?\\s*$", QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression reGenre("^\\s*REM\\s+GENRE\\s+\"?(.*?)\"?\\s*$", QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression reTrack("^\\s*TRACK\\s+\\d+\\s+AUDIO", QRegularExpression::CaseInsensitiveOption);
            while (!in.atEnd()) {
                const QString line = in.readLine().trimmed();
                if (reTrack.match(line).hasMatch()) break; // Header ends at first TRACK
                if (auto m = rePerf.match(line); m.hasMatch() && cuePerformer.isEmpty()) cuePerformer = m.captured(1).trimmed();
                else if (auto m = reTit.match(line); m.hasMatch() && cueAlbum.isEmpty()) cueAlbum = m.captured(1).trimmed();
                else if (auto m = reDate.match(line); m.hasMatch() && cueYear.isEmpty()) cueYear = m.captured(1).trimmed();
                else if (auto m = reGenre.match(line); m.hasMatch() && cueGenre.isEmpty()) cueGenre = m.captured(1).trimmed();
            }
        }
    }

    // Detect disc number from CUE header title, CUE filename, or parent folder (e.g. "Disc 2", "[CD1]")
    int cueDiscNumber = 0;
    {
        static const QRegularExpression reDiscNum(
            QStringLiteral(R"(\b(?:disc|cd|disk)\s*0?([1-9]\d?)\b)"),
            QRegularExpression::CaseInsensitiveOption);
        const QStringList discSources = {
            cueAlbum,
            QFileInfo(cuePath).completeBaseName(),
            QFileInfo(audioPath).dir().dirName()
        };
        for (const QString &src : discSources) {
            const auto m = reDiscNum.match(src);
            if (m.hasMatch()) {
                cueDiscNumber = m.captured(1).toInt();
                break;
            }
        }
        // Strip bracketed/trailing "[Disc1]" / "(CD 2)" markers from album title so multi-disc albums stay united
        if (!cueAlbum.isEmpty()) {
            static const QRegularExpression reStripDisc(
                QStringLiteral(R"(\s*(?:\[(?:disc|cd|disk)\s*\d+\]|\((?:disc|cd|disk)\s*\d+\)|[-–—]\s*(?:disc|cd|disk)\s*\d+)\s*$)"),
                QRegularExpression::CaseInsensitiveOption);
            const QString cleanedAlbum = cueAlbum.trimmed().remove(reStripDisc).trimmed();
            if (!cleanedAlbum.isEmpty()) {
                cueAlbum = cleanedAlbum;
            }
        }
    }

    QDir outDir(outputDir);
    if (createSubfolder) {
        // Automatically create an album-named subfolder using CUE header info (avoiding double-nesting)
        auto sanitizeName = [](QString s) {
            s.remove(QRegularExpression(R"([<>:"/\\|?*])"));
            return s.simplified();
        };
        const QString safePerf = sanitizeName(cuePerformer);
        const QString safeAlbum = sanitizeName(cueAlbum);
        const QString safeYear = sanitizeName(cueYear);

        QString subFolderName;
        if (!safePerf.isEmpty() && !safeYear.isEmpty() && !safeAlbum.isEmpty()) {
            subFolderName = QStringLiteral("%1 - (%2) %3").arg(safePerf, safeYear, safeAlbum);
        } else if (!safePerf.isEmpty() && !safeAlbum.isEmpty()) {
            subFolderName = QStringLiteral("%1 - %2").arg(safePerf, safeAlbum);
        } else if (!safeAlbum.isEmpty()) {
            subFolderName = safeAlbum;
        } else {
            subFolderName = sanitizeName(QFileInfo(cuePath).completeBaseName());
        }

        if (!subFolderName.isEmpty() && outDir.dirName().compare(subFolderName, Qt::CaseInsensitive) != 0) {
            outDir = QDir(outDir.filePath(subFolderName));
        }
    }
    if (!outDir.exists() && !outDir.mkpath(".")) {
        return false;
    }

    QFileInfo audioFi(audioPath);
    const QString srcExt = audioFi.suffix().toLower();
    // Convert lossless image containers (FLAC/WAV/APE/WV) to FLAC so ffmpeg always has a native
    // lossless encoder, writes exact per-track STREAMINFO durations, and supports full TagLib tags + cover art.
    const bool encodeAsFlac = (srcExt == QLatin1String("flac") || srcExt == QLatin1String("wav") ||
                               srcExt == QLatin1String("ape") || srcExt == QLatin1String("wv"));
    QString outExt = encodeAsFlac ? QStringLiteral("flac") : (srcExt.isEmpty() ? QStringLiteral("mp3") : srcExt);

    QStringList created;
    created.reserve(tracks.size());

    for (int i = 0; i < tracks.size(); ++i) {
        const CueTrack &trk = tracks[i];
        if (progressCallback) {
            progressCallback(i + 1, tracks.size(), trk.title);
        }

        QString safeTitle = trk.title;
        safeTitle.replace(QRegularExpression("[/\\\\:*?\"<>|]"), "_");
        safeTitle = safeTitle.trimmed();
        if (safeTitle.isEmpty()) {
            safeTitle = QString("Track_%1").arg(trk.trackNumber, 2, 10, QChar('0'));
        }

        QString outFileName = QString("%1 - %2.%3")
            .arg(trk.trackNumber, 2, 10, QChar('0'))
            .arg(safeTitle)
            .arg(outExt);
        QString outFilePath = outDir.absoluteFilePath(outFileName);

        QProcess proc;
        QStringList args;
        args << "-y";

        double startSec = static_cast<double>(trk.startMs) / 1000.0;
        args << "-ss" << QString::number(startSec, 'f', 3);
        args << "-i" << audioPath;

        if (trk.durationMs > 0) {
            double durSec = static_cast<double>(trk.durationMs) / 1000.0;
            args << "-t" << QString::number(durSec, 'f', 3);
        }

        if (encodeAsFlac) {
            args << "-vn" << "-c:a" << "flac";
        } else {
            args << "-vn" << "-c" << "copy";
        }

        args << "-metadata" << QString("title=%1").arg(trk.title)
             << "-metadata" << QString("artist=%1").arg(trk.performer.isEmpty() ? cuePerformer : trk.performer)
             << "-metadata" << QString("track=%1/%2").arg(trk.trackNumber, 2, 10, QChar('0')).arg(tracks.size(), 2, 10, QChar('0'));
        if (!cuePerformer.isEmpty()) args << "-metadata" << QString("album_artist=%1").arg(cuePerformer);
        if (!cueAlbum.isEmpty()) args << "-metadata" << QString("album=%1").arg(cueAlbum);
        if (!cueYear.isEmpty()) args << "-metadata" << QString("date=%1").arg(cueYear);
        if (!cueGenre.isEmpty()) args << "-metadata" << QString("genre=%1").arg(cueGenre);
        if (cueDiscNumber > 0) args << "-metadata" << QString("disc=%1").arg(cueDiscNumber);
        args << outFilePath;

        proc.start("ffmpeg", args);
        if (!proc.waitForFinished(120000)) {
            proc.kill();
            proc.waitForFinished(3000);
            return false;
        }
        if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0 || QFileInfo(outFilePath).size() <= 0) {
            return false;
        }
        created.append(outFilePath);
    }

    if (outCreatedFiles) {
        *outCreatedFiles = std::move(created);
    }
    return true;
}

namespace {

QMutex &noCoverExemptMutex()
{
    static QMutex mtx;
    return mtx;
}

QSet<QString> &noCoverExemptCache(bool &loaded)
{
    static QSet<QString> cache;
    static bool isLoaded = false;
    if (!isLoaded) {
        QSettings settings(QStringLiteral("BubezView"), QStringLiteral("BubezView"));
        const QStringList list = settings.value(QStringLiteral("AudioLibrary/NoCoverExemptAlbums")).toStringList();
        for (const QString &k : list) {
            if (!k.trimmed().isEmpty()) cache.insert(k.trimmed());
        }
        isLoaded = true;
    }
    loaded = isLoaded;
    return cache;
}

QSet<QString> &ignoredAlbumsCache(bool &loaded)
{
    static QSet<QString> cache;
    static bool isLoaded = false;
    if (!isLoaded) {
        QSettings settings(QStringLiteral("BubezView"), QStringLiteral("BubezView"));
        const QStringList list = settings.value(QStringLiteral("AudioLibrary/IgnoredWarningAlbums")).toStringList();
        for (const QString &k : list) {
            if (!k.trimmed().isEmpty()) cache.insert(k.trimmed());
        }
        isLoaded = true;
    }
    loaded = isLoaded;
    return cache;
}

QString normalizeExemptField(const QString &raw)
{
    return raw.simplified().toLower();
}

QString normalizeExemptArtist(const QString &raw)
{
    const QString a = normalizeExemptField(raw);
    if (a == QLatin1String("various artists") || a == QLatin1String("artisti vari") ||
        a == QLatin1String("various") || a == QLatin1String("va")) {
        return QString();
    }
    return a;
}

} // namespace

bool AudioProcessor::isAlbumCoverExempt(const QString &artist,
                                        const QString &album,
                                        const QString &folderName)
{
    const QString normArtist = normalizeExemptArtist(artist);
    const QString normAlbum = normalizeExemptField(album);
    const QString normFolder = normalizeExemptField(folderName);
    if (normAlbum.isEmpty() && normFolder.isEmpty()) return false;

    QMutexLocker lock(&noCoverExemptMutex());
    bool loaded = false;
    const QSet<QString> &cache = noCoverExemptCache(loaded);
    if (cache.isEmpty()) return false;

    if (!normAlbum.isEmpty()) {
        if (cache.contains(QStringLiteral("alb:%1|%2").arg(normArtist, normAlbum))) {
            return true;
        }
        if (cache.contains(QStringLiteral("alb:|%1").arg(normAlbum))) {
            return true;
        }
    }
    if (!normFolder.isEmpty() && cache.contains(QStringLiteral("dir:%1").arg(normFolder))) {
        return true;
    }
    return false;
}

void AudioProcessor::setAlbumCoverExempt(const QString &artist,
                                         const QString &album,
                                         const QString &folderName,
                                         bool exempt)
{
    const QString normArtist = normalizeExemptArtist(artist);
    const QString normAlbum = normalizeExemptField(album);
    const QString normFolder = normalizeExemptField(folderName);
    if (normAlbum.isEmpty() && normFolder.isEmpty()) return;

    QMutexLocker lock(&noCoverExemptMutex());
    bool loaded = false;
    QSet<QString> &cache = noCoverExemptCache(loaded);

    if (exempt) {
        const QString key = !normAlbum.isEmpty()
            ? QStringLiteral("alb:%1|%2").arg(normArtist, normAlbum)
            : QStringLiteral("dir:%1").arg(normFolder);
        cache.insert(key);
    } else {
        if (!normAlbum.isEmpty()) {
            cache.remove(QStringLiteral("alb:%1|%2").arg(normArtist, normAlbum));
            cache.remove(QStringLiteral("alb:|%1").arg(normAlbum));
        }
        if (!normFolder.isEmpty()) {
            cache.remove(QStringLiteral("dir:%1").arg(normFolder));
        }
    }

    QStringList sorted = cache.values();
    sorted.sort();
    QSettings settings(QStringLiteral("BubezView"), QStringLiteral("BubezView"));
    settings.setValue(QStringLiteral("AudioLibrary/NoCoverExemptAlbums"), sorted);
}

bool AudioProcessor::isAlbumWarningsIgnored(const QString &artist,
                                            const QString &album,
                                            const QString &folderName)
{
    const QString normArtist = normalizeExemptArtist(artist);
    const QString normAlbum = normalizeExemptField(album);
    const QString normFolder = normalizeExemptField(folderName);
    if (normAlbum.isEmpty() && normFolder.isEmpty()) return false;

    QMutexLocker lock(&noCoverExemptMutex());
    bool loaded = false;
    const QSet<QString> &cache = ignoredAlbumsCache(loaded);
    if (cache.isEmpty()) return false;

    if (!normAlbum.isEmpty()) {
        if (cache.contains(QStringLiteral("alb:%1|%2").arg(normArtist, normAlbum))) {
            return true;
        }
        if (cache.contains(QStringLiteral("alb:|%1").arg(normAlbum))) {
            return true;
        }
    }
    if (!normFolder.isEmpty() && cache.contains(QStringLiteral("dir:%1").arg(normFolder))) {
        return true;
    }
    return false;
}

void AudioProcessor::setAlbumWarningsIgnored(const QString &artist,
                                             const QString &album,
                                             const QString &folderName,
                                             bool ignored)
{
    const QString normArtist = normalizeExemptArtist(artist);
    const QString normAlbum = normalizeExemptField(album);
    const QString normFolder = normalizeExemptField(folderName);
    if (normAlbum.isEmpty() && normFolder.isEmpty()) return;

    QMutexLocker lock(&noCoverExemptMutex());
    bool loaded = false;
    QSet<QString> &cache = ignoredAlbumsCache(loaded);

    if (ignored) {
        const QString key = !normAlbum.isEmpty()
            ? QStringLiteral("alb:%1|%2").arg(normArtist, normAlbum)
            : QStringLiteral("dir:%1").arg(normFolder);
        cache.insert(key);
        if (!normFolder.isEmpty()) {
            cache.insert(QStringLiteral("dir:%1").arg(normFolder));
        }
    } else {
        if (!normAlbum.isEmpty()) {
            cache.remove(QStringLiteral("alb:%1|%2").arg(normArtist, normAlbum));
            cache.remove(QStringLiteral("alb:|%1").arg(normAlbum));
        }
        if (!normFolder.isEmpty()) {
            cache.remove(QStringLiteral("dir:%1").arg(normFolder));
        }
    }

    QStringList sorted = cache.values();
    sorted.sort();
    QSettings settings(QStringLiteral("BubezView"), QStringLiteral("BubezView"));
    settings.setValue(QStringLiteral("AudioLibrary/IgnoredWarningAlbums"), sorted);
}
