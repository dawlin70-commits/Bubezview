/**
 * @file test_audio_tags.cpp
 * @brief Level 1 automated unit tests for AudioProcessor tag reading, writing, cover art embedding, and renaming.
 *
 * All test fixtures are synthesized offline inside a QTemporaryDir using tiny 0.2s silent streams
 * so the suite remains fast, deterministic, and 100% self-contained.
 */

#include <QtTest/QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QTemporaryDir>

#include "core/audio/audio_processor.h"

namespace {

/**
 * @brief Generates a tiny 0.2s silent audio file in the requested format via ffmpeg.
 * @param outPath Destination file path (extension determines codec/container).
 * @param codecArgs Codec-specific ffmpeg arguments (e.g. {"-c:a", "libmp3lame"}).
 * @return True if ffmpeg created a non-empty file successfully.
 */
bool createSilentAudio(const QString &outPath, const QStringList &codecArgs)
{
    QStringList args;
    args << QStringLiteral("-y")
         << QStringLiteral("-hide_banner")
         << QStringLiteral("-loglevel") << QStringLiteral("error")
         << QStringLiteral("-f") << QStringLiteral("lavfi")
         << QStringLiteral("-i") << QStringLiteral("anullsrc=r=44100:cl=stereo")
         << QStringLiteral("-t") << QStringLiteral("0.2");
    args << codecArgs << outPath;

    QProcess proc;
    proc.start(QStringLiteral("ffmpeg"), args);
    if (!proc.waitForFinished(10000)) {
        proc.kill();
        return false;
    }
    return proc.exitCode() == 0 && QFileInfo::exists(outPath) && QFileInfo(outPath).size() > 0;
}

/**
 * @brief Generates a solid-color test cover image on disk.
 * @param outPath Destination image path.
 * @param color Fill color.
 * @param fmt Qt image format string ("JPG" or "PNG").
 * @return True if saved successfully.
 */
bool createTestCover(const QString &outPath, const QColor &color, const char *fmt)
{
    QImage img(64, 64, QImage::Format_RGB32);
    img.fill(color);
    return img.save(outPath, fmt);
}

/**
 * @brief Builds a rich sample AudioMetadata struct including Unicode characters.
 * @return Populated AudioMetadata instance.
 */
AudioMetadata sampleMetadata()
{
    AudioMetadata m;
    m.title = QStringLiteral("Été à Paris — Café");
    m.artist = QStringLiteral("Les Étoiles");
    m.album = QStringLiteral("Nuit d'Été");
    m.albumArtist = QStringLiteral("Various Artists");
    m.genre = QStringLiteral("Jazz");
    m.year = QStringLiteral("2024");
    m.trackNumber = QStringLiteral("3");
    m.discNumber = QStringLiteral("1");
    m.comment = QStringLiteral("Remastered edition");
    m.isCompilation = true;
    return m;
}

} // namespace

/**
 * @class TestAudioTags
 * @brief QTest harness validating AudioProcessor metadata & cover art persistence across formats.
 */
class TestAudioTags : public QObject {
    Q_OBJECT

private slots:
    /**
     * @brief Verifies full tag round-trip (including Unicode and compilation flag) on MP3.
     */
    void testWriteAndReadTagsMp3()
    {
        if (!AudioProcessor::isFfmpegAvailable() || !AudioProcessor::isFfprobeAvailable()) {
            QSKIP("ffmpeg/ffprobe not available in test environment");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString mp3 = tmp.filePath(QStringLiteral("track.mp3"));
        if (!createSilentAudio(mp3, {QStringLiteral("-c:a"), QStringLiteral("libmp3lame"), QStringLiteral("-b:a"), QStringLiteral("128k")})) {
            QSKIP("libmp3lame encoder unavailable in ffmpeg build");
        }

        const AudioMetadata expected = sampleMetadata();
        QVERIFY(AudioProcessor::writeMetadata(mp3, expected));

        const AudioMetadata actual = AudioProcessor::readMetadata(mp3);
        QVERIFY(actual.probeSucceeded);
        QCOMPARE(actual.title, expected.title);
        QCOMPARE(actual.artist, expected.artist);
        QCOMPARE(actual.album, expected.album);
        QCOMPARE(actual.albumArtist, expected.albumArtist);
        QCOMPARE(actual.genre, expected.genre);
        QCOMPARE(actual.year, expected.year);
        QVERIFY(actual.trackNumber.startsWith(expected.trackNumber));
        QVERIFY(actual.discNumber.startsWith(expected.discNumber));
        QCOMPARE(actual.comment, expected.comment);
        QVERIFY(actual.isCompilation);
    }

    /**
     * @brief Verifies full tag round-trip (Vorbis comments) on FLAC.
     */
    void testWriteAndReadTagsFlac()
    {
        if (!AudioProcessor::isFfmpegAvailable() || !AudioProcessor::isFfprobeAvailable()) {
            QSKIP("ffmpeg/ffprobe not available in test environment");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString flac = tmp.filePath(QStringLiteral("track.flac"));
        QVERIFY(createSilentAudio(flac, {QStringLiteral("-c:a"), QStringLiteral("flac")}));

        const AudioMetadata expected = sampleMetadata();
        QVERIFY(AudioProcessor::writeMetadata(flac, expected));

        const AudioMetadata actual = AudioProcessor::readMetadata(flac);
        QVERIFY(actual.probeSucceeded);
        QCOMPARE(actual.title, expected.title);
        QCOMPARE(actual.artist, expected.artist);
        QCOMPARE(actual.album, expected.album);
        QCOMPARE(actual.albumArtist, expected.albumArtist);
        QCOMPARE(actual.genre, expected.genre);
        QCOMPARE(actual.year, expected.year);
        QVERIFY(actual.trackNumber.startsWith(expected.trackNumber));
        QCOMPARE(actual.comment, expected.comment);
        QVERIFY(actual.isCompilation);
    }

    /**
     * @brief Verifies full tag round-trip on M4A (MP4/AAC container).
     */
    void testWriteAndReadTagsM4a()
    {
        if (!AudioProcessor::isFfmpegAvailable() || !AudioProcessor::isFfprobeAvailable()) {
            QSKIP("ffmpeg/ffprobe not available in test environment");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString m4a = tmp.filePath(QStringLiteral("track.m4a"));
        QVERIFY(createSilentAudio(m4a, {QStringLiteral("-c:a"), QStringLiteral("aac"), QStringLiteral("-b:a"), QStringLiteral("128k")}));

        const AudioMetadata expected = sampleMetadata();
        QVERIFY(AudioProcessor::writeMetadata(m4a, expected));

        const AudioMetadata actual = AudioProcessor::readMetadata(m4a);
        QVERIFY(actual.probeSucceeded);
        QCOMPARE(actual.title, expected.title);
        QCOMPARE(actual.artist, expected.artist);
        QCOMPARE(actual.album, expected.album);
        QCOMPARE(actual.genre, expected.genre);
        QCOMPARE(actual.year, expected.year);
        QVERIFY(actual.trackNumber.startsWith(expected.trackNumber));
    }

    /**
     * @brief Verifies full tag round-trip on OGG Vorbis.
     */
    void testWriteAndReadTagsOgg()
    {
        if (!AudioProcessor::isFfmpegAvailable() || !AudioProcessor::isFfprobeAvailable()) {
            QSKIP("ffmpeg/ffprobe not available in test environment");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString ogg = tmp.filePath(QStringLiteral("track.ogg"));
        if (!createSilentAudio(ogg, {QStringLiteral("-c:a"), QStringLiteral("libvorbis")})) {
            QSKIP("libvorbis encoder unavailable in ffmpeg build");
        }

        const AudioMetadata expected = sampleMetadata();
        QVERIFY(AudioProcessor::writeMetadata(ogg, expected));

        const AudioMetadata actual = AudioProcessor::readMetadata(ogg);
        QVERIFY(actual.probeSucceeded);
        QCOMPARE(actual.title, expected.title);
        QCOMPARE(actual.artist, expected.artist);
        QCOMPARE(actual.album, expected.album);
        QCOMPARE(actual.genre, expected.genre);
        QCOMPARE(actual.year, expected.year);
    }

    /**
     * @brief Verifies updating some fields and clearing others does not leave stale values behind.
     */
    void testUpdateAndClearFields()
    {
        if (!AudioProcessor::isFfmpegAvailable() || !AudioProcessor::isFfprobeAvailable()) {
            QSKIP("ffmpeg/ffprobe not available in test environment");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString flac = tmp.filePath(QStringLiteral("update.flac"));
        QVERIFY(createSilentAudio(flac, {QStringLiteral("-c:a"), QStringLiteral("flac")}));

        AudioMetadata m = sampleMetadata();
        QVERIFY(AudioProcessor::writeMetadata(flac, m));

        m.title = QStringLiteral("Updated Title");
        m.comment.clear();
        m.genre.clear();
        m.isCompilation = false;
        QVERIFY(AudioProcessor::writeMetadata(flac, m));

        const AudioMetadata actual = AudioProcessor::readMetadata(flac);
        QCOMPARE(actual.title, QStringLiteral("Updated Title"));
        QCOMPARE(actual.artist, m.artist);
        QVERIFY(actual.comment.isEmpty());
        QVERIFY(actual.genre.isEmpty());
        QVERIFY(!actual.isCompilation);
    }

    /**
     * @brief Verifies embedding, appending a second cover, selectively removing one, and stripping all covers on MP3.
     */
    void testEmbedAppendAndRemoveCoverMp3()
    {
        if (!AudioProcessor::isFfmpegAvailable() || !AudioProcessor::isFfprobeAvailable()) {
            QSKIP("ffmpeg/ffprobe not available in test environment");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString mp3 = tmp.filePath(QStringLiteral("cover_test.mp3"));
        if (!createSilentAudio(mp3, {QStringLiteral("-c:a"), QStringLiteral("libmp3lame"), QStringLiteral("-b:a"), QStringLiteral("128k")})) {
            QSKIP("libmp3lame encoder unavailable in ffmpeg build");
        }

        const QString redCover = tmp.filePath(QStringLiteral("red.jpg"));
        const QString blueCover = tmp.filePath(QStringLiteral("blue.png"));
        QVERIFY(createTestCover(redCover, Qt::red, "JPG"));
        QVERIFY(createTestCover(blueCover, Qt::blue, "PNG"));

        AudioMetadata m;
        m.title = QStringLiteral("Cover Track");
        m.artist = QStringLiteral("Cover Artist");

        // 1. Embed primary cover
        QVERIFY(AudioProcessor::writeMetadata(mp3, m, redCover, false, -1));
        AudioMetadata afterEmbed = AudioProcessor::readMetadata(mp3);
        QVERIFY(afterEmbed.hasEmbeddedCover);
        QCOMPARE(afterEmbed.title, m.title);
        QCOMPARE(AudioProcessor::extractAllEmbeddedCovers(mp3, 128).size(), 1);
        QVERIFY(!AudioProcessor::extractCoverArt(mp3, 128).isNull());

        // 2. Append secondary cover (targetCoverStreamIndex = -2)
        QVERIFY(AudioProcessor::writeMetadata(mp3, m, blueCover, false, -2));
        QCOMPARE(AudioProcessor::extractAllEmbeddedCovers(mp3, 128).size(), 2);

        // 3. Remove only the secondary cover (index 1)
        QVERIFY(AudioProcessor::writeMetadata(mp3, m, QString(), true, 1));
        QCOMPARE(AudioProcessor::extractAllEmbeddedCovers(mp3, 128).size(), 1);

        // 4. Strip all covers
        QVERIFY(AudioProcessor::writeMetadata(mp3, m, QString(), true, -1));
        AudioMetadata afterStrip = AudioProcessor::readMetadata(mp3);
        QVERIFY(!afterStrip.hasEmbeddedCover);
        QVERIFY(AudioProcessor::extractAllEmbeddedCovers(mp3, 128).isEmpty());
        QCOMPARE(afterStrip.title, m.title);
    }

    /**
     * @brief Verifies cover embedding and removal on FLAC preserves metadata.
     */
    void testEmbedAndRemoveCoverFlac()
    {
        if (!AudioProcessor::isFfmpegAvailable() || !AudioProcessor::isFfprobeAvailable()) {
            QSKIP("ffmpeg/ffprobe not available in test environment");
        }

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString flac = tmp.filePath(QStringLiteral("cover_test.flac"));
        QVERIFY(createSilentAudio(flac, {QStringLiteral("-c:a"), QStringLiteral("flac")}));

        const QString cover = tmp.filePath(QStringLiteral("cover.jpg"));
        QVERIFY(createTestCover(cover, Qt::darkGreen, "JPG"));

        AudioMetadata m;
        m.title = QStringLiteral("FLAC Cover");
        m.album = QStringLiteral("Lossless Album");

        QVERIFY(AudioProcessor::writeMetadata(flac, m, cover, false, -1));
        AudioMetadata afterEmbed = AudioProcessor::readMetadata(flac);
        QVERIFY(afterEmbed.hasEmbeddedCover);
        QCOMPARE(afterEmbed.title, m.title);

        QVERIFY(AudioProcessor::writeMetadata(flac, m, QString(), true, -1));
        AudioMetadata afterStrip = AudioProcessor::readMetadata(flac);
        QVERIFY(!afterStrip.hasEmbeddedCover);
        QCOMPARE(afterStrip.title, m.title);
    }

    /**
     * @brief Verifies writeMetadata fails cleanly on a non-existent path without crashing.
     */
    void testNonExistentFileFailsGracefully()
    {
        AudioMetadata m;
        m.title = QStringLiteral("Ghost");
        QVERIFY(!AudioProcessor::writeMetadata(QStringLiteral("/nonexistent/dir/ghost.mp3"), m));
    }

    /**
     * @brief Verifies renameAudioFile renames safely and rejects collisions.
     */
    void testRenameAudioFile()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString p1 = tmp.filePath(QStringLiteral("old.mp3"));
        const QString p2 = tmp.filePath(QStringLiteral("existing.mp3"));
        {
            QFile f1(p1);
            QVERIFY(f1.open(QIODevice::WriteOnly));
            f1.write("audio-bytes");
            QFile f2(p2);
            QVERIFY(f2.open(QIODevice::WriteOnly));
            f2.write("other-bytes");
        }

        QString newPath;
        QString err;
        // Collision must fail safely
        QVERIFY(!AudioProcessor::renameAudioFile(p1, QStringLiteral("existing.mp3"), newPath, err));
        QVERIFY(QFileInfo::exists(p1));

        // Valid rename must succeed
        QVERIFY(AudioProcessor::renameAudioFile(p1, QStringLiteral("01 - New Name.mp3"), newPath, err));
        QVERIFY(!QFileInfo::exists(p1));
        QVERIFY(QFileInfo::exists(newPath));
        QCOMPARE(QFileInfo(newPath).fileName(), QStringLiteral("01 - New Name.mp3"));
    }
};

QTEST_MAIN(TestAudioTags)
#include "test_audio_tags.moc"
