#pragma once

#include <QString>
#include <QStringList>
#include <QMap>
#include <QPixmap>
#include <QVector>
#include <QObject>
#include <functional>
#include "equalizer_manager.h"

/**
 * @struct AudioMetadata
 * @brief Container for standard audio/media tag metadata and track properties.
 */
struct AudioMetadata {
    QString title;          ///< Song or track title
    QString artist;         ///< Artist or performer name
    QString album;          ///< Album name
    QString albumArtist;    ///< Album artist if distinct
    QString genre;          ///< Genre (e.g. Rock, Pop, Classical)
    QString year;           ///< Release year (e.g. 2024)
    QString date;           ///< Publication / release date (e.g. 2024-05-18)
    QString trackNumber;    ///< Track sequence number
    QString discNumber;     ///< Disc number (e.g. 1, 1/2)
    QString comment;        ///< Track comment / notes
    bool isCompilation = false; ///< True if the album is a compilation or soundtrack (TCMP / COMPILATION)
    qint64 durationMs = 0;  ///< Total duration in milliseconds
    int sampleRate = 0;     ///< Audio sample rate in Hz (e.g. 44100, 48000, 96000)
    int channels = 0;       ///< Number of audio channels (1 = mono, 2 = stereo, etc.)
    int bitRate = 0;        ///< Audio bitrate in kbps (e.g. 320)
    int bitsPerSample = 0;  ///< Bit depth (e.g. 16, 24, 32)
    QString codecName;      ///< Audio codec identifier (e.g. flac, mp3, aac, opus)
    bool hasEmbeddedCover = false; ///< True if cover art exists inside the file
    bool probeSucceeded = false;   ///< True if ffprobe successfully inspected the file
    QMap<QString, QString> extraTags; ///< Additional non-standard container/stream metadata tags
};

/**
 * @enum ChannelMode
 * @brief Spatial and channel routing modes.
 */
enum class ChannelMode {
    Original = 0,   ///< Unmodified stereo / multi-channel audio
    StereoToMono,   ///< Downmix Stereo -> Mono
    SwapChannels,   ///< Swap Left and Right channels
    LeftOnly,       ///< Left channel isolated on both stereo ears
    RightOnly,      ///< Right channel isolated on both stereo ears
    VocalRemover    ///< Center cancellation / Karaoke mode (removes vocals)
};

/**
 * @struct EmbeddedCoverInfo
 * @brief Represents one embedded attached_pic image stream inside an audio file (Front, Back, Media, Booklet, etc.).
 */
struct EmbeddedCoverInfo {
    int videoStreamIndex = 0; ///< 0-based index among attached_pic/video streams (0:v:0, 0:v:1, ...)
    QString roleLabel;        ///< Human-readable image role/comment (e.g. "Cover (front)", "Cover (back)", "Image #2")
    QString codecName;        ///< Image codec name (e.g. "mjpeg", "png")
    int width = 0;            ///< Original image width in pixels
    int height = 0;           ///< Original image height in pixels
    QPixmap pixmap;           ///< Scaled preview pixmap
};

/**
 * @struct CueTrack
 * @brief Represents an individual song or movement parsed from a CUE sheet.
 */
struct CueTrack {
    int trackNumber = 0;       ///< Track sequence index
    QString title;             ///< Song title
    QString performer;         ///< Artist / performer
    qint64 startMs = 0;        ///< Track start offset in milliseconds
    qint64 durationMs = 0;     ///< Track duration in milliseconds (0 = until next or EOF)
};

/**
 * @struct CueValidationResult
 * @brief Result of pre-validating a CUE sheet against its target audio image before splitting.
 */
struct CueValidationResult {
    bool valid = false;                  ///< True when timestamps, encoding, and track durations pass integrity checks
    int trackCount = 0;                  ///< Number of parsed tracks in the CUE sheet
    bool isCompilation = false;          ///< True when >= 4 distinct performers exist with no dominant primary artist
    bool needsArtistSupervision = false; ///< True when 2-3 distinct performers exist (e.g. collection/session needing review)
    QStringList warnings;                ///< Human-readable blocking or advisory diagnostic messages
};

/**
 * @struct AudioTrimOptions
 * @brief Options for trimming audio or saving a sub-clip.
 */
struct AudioTrimOptions {
    qint64 startMs = 0;             ///< Clip start position in milliseconds
    qint64 endMs = 0;               ///< Clip end position in milliseconds
    double fadeInSec = 0.0;         ///< Fade-in duration in seconds (0 = none)
    double fadeOutSec = 0.0;        ///< Fade-out duration in seconds (0 = none)
    bool normalizeLoudness = false; ///< True to apply EBU R128 loudness normalization
    bool voiceFilter = false;       ///< True to apply vocal enhancer / highpass+lowpass filter (legacy)
    int lowCutHz = 0;               ///< Low-cut / high-pass filter frequency in Hz (0 = disabled, e.g. 110 for traffic)
    int denoiseDb = 0;              ///< Spectral FFT denoise attenuation in dB (0 = disabled, e.g. 14 for fan hiss)
    int dehumHz = 0;                ///< De-hum notch filter (0 = disabled, 50 = EU 50Hz, 60 = US 60Hz)
    bool declick = false;           ///< True to apply de-clicker / de-pop for vinyl scratches or microphone pops (adeclick)
    bool deesser = false;           ///< True to apply de-esser for sharp harsh vocal sibilants (deesser)
    bool voiceEnhancer = false;     ///< Speech normalization + 3 kHz vocal presence boost
    bool noiseGate = false;         ///< Silence background room noise during pauses between words
    ChannelMode channelMode = ChannelMode::Original; ///< Spatial/channel remix mode
    int pitchSemitones = 0;         ///< Pitch shift in semitones (-12 to +12, 0 = unaltered)
    double timeStretch = 1.0;       ///< Time stretch speed factor (0.5 to 2.0, 1.0 = normal)
    bool reverseAudio = false;      ///< Reverse audio playback (areverse)
    bool removeSilence = false;     ///< Intelligent silence removal (silenceremove)
    int removeSilenceDb = -50;      ///< Threshold in dB for internal silence removal (-70 to -15)
    double removeSilenceMinSec = 0.5; ///< Minimum pause duration in seconds to trim (0.1 to 5.0)
    int targetSampleRate = 0;       ///< Target sample rate in Hz (0 = keep original, 44100, 48000, 96000, 192000)
    int targetBitrateKbps = 0;      ///< Target bitrate in kbps (0 = auto/default, 128, 192, 256, 320)
    int highCutHz = 0;              ///< High-cut / low-pass filter frequency in Hz (0 = disabled, e.g. 16000)
    int voiceFreqHz = 3000;         ///< Voice presence center frequency in Hz
    double voiceGainDb = 3.5;       ///< Voice presence boost gain in dB
    int deessFreqHz = 6500;         ///< De-esser center frequency in Hz
    double deessDepthDb = -6.0;     ///< De-esser attenuation depth in dB
    bool equalizerEnabled = false;  ///< True if 10-band equalizer is applied
    EqualizerPreset equalizerPreset; ///< Equalizer preset / curve data
    bool losslessCopy = true;       ///< True to use fast stream-copy without re-encoding (if no filters)
    QString outputFormat;           ///< Output format: "copy", "mp3", "flac", "wav", "aac", "ogg"
};

/**
 * @class AudioProcessor
 * @brief Core engine and utility provider for BubezView audio suite.
 *
 * Implements high-performance, non-blocking asynchronous operations using
 * the system's ffmpeg / ffprobe tools for lossless trimming, audio extraction,
 * normalization, waveform rendering, tag reading/writing, and cover art retrieval.
 */
class AudioProcessor : public QObject {
    Q_OBJECT

public:
    explicit AudioProcessor(QObject *parent = nullptr);
    ~AudioProcessor() override;

    /**
     * @brief Checks if ffmpeg is available in the current execution environment.
     * @return True if ffmpeg executable is found in PATH; false otherwise.
     */
    static bool isFfmpegAvailable();

    /**
     * @brief Checks if ffprobe is available in the current execution environment.
     * @return True if ffprobe executable is found in PATH; false otherwise.
     */
    static bool isFfprobeAvailable();

    /**
     * @brief Reads metadata tags and technical properties from an audio or video file.
     * @param filePath Absolute path to the media file.
     * @return Populated AudioMetadata structure.
     */
    static AudioMetadata readMetadata(const QString &filePath);

    /**
     * @brief Extracts cover art pixmap from embedded audio tags or adjacent directory image files.
     * @param filePath Absolute path to audio file.
     * @param maxDimension Maximum width/height for the returned pixmap.
     * @return Scaled QPixmap if cover was found; null QPixmap otherwise.
     */
    static QPixmap extractCoverArt(const QString &filePath, int maxDimension = 300);

    /**
     * @brief Extracts all embedded image streams (attached_pic) from an audio file (Front, Back, Disc, Booklet, etc.).
     * @param filePath Absolute path to the audio file.
     * @param maxDimension Maximum width/height for each returned preview pixmap.
     * @return Ordered list of EmbeddedCoverInfo entries (empty if no embedded images exist).
     */
    static QList<EmbeddedCoverInfo> extractAllEmbeddedCovers(const QString &filePath, int maxDimension = 300);

    /**
     * @brief Extracts secondary vinyl disc label or CD artwork from adjacent folders, falling back to primary cover art.
     * @param filePath Absolute path to audio file.
     * @param maxDimension Maximum width/height for the returned pixmap.
     * @return Scaled QPixmap for the center vinyl record label; null QPixmap if no artwork exists.
     */
    static QPixmap extractVinylLabelArt(const QString &filePath, int maxDimension = 160);

    /**
     * @brief Generates normalized amplitude peaks (0.0 to 1.0) for fast waveform display.
     * @param filePath Absolute path to audio file.
     * @param numSamples Number of waveform bar peaks to produce (e.g. 200).
     * @return Vector of float amplitudes between 0.0f and 1.0f.
     */
    static QVector<float> generateWaveformPeaks(const QString &filePath, int numSamples = 200);

    /**
     * @brief Generates stereo amplitude peaks (0.0 to 1.0) for dual-channel (L and R) waveform display.
     * @param filePath Absolute path to audio file.
     * @param numSamples Number of waveform samples per channel to produce (e.g. 150).
     * @return Pair of vectors: first = Left channel peaks, second = Right channel peaks.
     */
    static QPair<QVector<float>, QVector<float>> generateStereoWaveformPeaks(const QString &filePath, int numSamples = 150);

    /**
     * @brief Extracts a continuous mono float PCM stream (-1.0f to 1.0f) from audio file for waveform and real-time FFT visualization.
     * @param filePath Path to media file.
     * @param targetSampleRate Target sample rate (e.g. 22050 Hz).
     * @param maxDurationSec Maximum duration to extract in seconds (default 300 = 5 min).
     * @return Vector of normalized float samples.
     */
    static QVector<float> extractPcmData(const QString &filePath, int targetSampleRate = 22050, int maxDurationSec = 300);

    /**
     * @brief Computes frequency band magnitudes (e.g. 36 logarithmic bands) for real-time FFT spectrum display.
     * @param pcmSamples Vector of normalized mono float samples (-1.0 to 1.0).
     * @param sampleRate Sampling rate of PCM samples (e.g. 44100).
     * @param numBands Number of output frequency bands (e.g. 36).
     * @return Vector of normalized band energies (0.0f to 1.0f).
     */
    static QVector<float> computeFftMagnitudes(const QVector<float> &pcmSamples, int sampleRate = 44100, int numBands = 36);

    /**
     * @brief Trims an audio file with the specified options and outputs to destination path.
     * @param inputPath Source file path.
     * @param outputPath Destination file path.
     * @param options Trim options (start/end points, fades, normalization, format).
     * @param progressCallback Optional progress reporter callback (0 to 100).
     * @return True if processing finished successfully; false otherwise.
     */
    static bool trimAudio(const QString &inputPath,
                          const QString &outputPath,
                          const AudioTrimOptions &options,
                          std::function<void(int)> progressCallback = nullptr);

    /**
     * @brief Extracts audio track from a video file and saves it in target format.
     * @param videoPath Source video path.
     * @param outputPath Destination audio file path.
     * @param format Audio format: "mp3", "flac", "wav", "aac", "ogg".
     * @param progressCallback Optional progress callback.
     * @return True on success; false on failure.
     */
    static bool extractAudioFromVideo(const QString &videoPath,
                                      const QString &outputPath,
                                      const QString &format = "mp3",
                                      std::function<void(int)> progressCallback = nullptr);

    /**
     * @brief Writes updated metadata tags and optional album cover image into a file.
     * @param filePath Target media file.
     * @param metadata Updated tags to write.
     * @param coverImagePath Optional path to new cover image (.jpg or .png) to embed, or empty.
     * @param removeCover True if cover art should be stripped.
     * @param targetCoverStreamIndex Controls multi-image behavior:
     *        -1 = replace primary cover (0:v:0) while preserving any additional embedded images (or remove ALL if removeCover is true);
     *        -2 = append coverImagePath as an additional embedded image stream;
     *        >=0 = replace or remove ONLY that specific 0-based embedded image stream, preserving all others.
     * @return True on success; false on error.
     */
    static bool writeMetadata(const QString &filePath,
                              const AudioMetadata &metadata,
                              const QString &coverImagePath = QString(),
                              bool removeCover = false,
                              int targetCoverStreamIndex = -1);

    /**
     * @brief Renames an audio file on disk to a new file name within the same folder.
     * @param oldPath Current full path to the file.
     * @param newFileName Target new filename (e.g. "01 - Master of Puppets.mp3").
     * @param outNewPath Populated with the new absolute path upon success.
     * @param outError Populated with error message if renaming fails.
     * @return True if renamed successfully; false otherwise.
     */
    static bool renameAudioFile(const QString &oldPath,
                                const QString &newFileName,
                                QString &outNewPath,
                                QString &outError);

    /**
     * @brief Detects non-silent audio boundaries (leading and trailing silence) using ffmpeg silencedetect.
     * @param filePath Absolute path to media file.
     * @param outStartMs Populated with start position in milliseconds where sound begins.
     * @param outEndMs Populated with end position in milliseconds where sound ends.
     * @param silenceThresholdDb Silence threshold in dB (default -45 dB).
     * @return True if sound boundaries were successfully detected; false otherwise.
     */
    /**
     * @brief Detects leading and trailing silence boundaries using FFmpeg silencedetect.
     * Only trims genuine silence at the start (<= 0.15s) and end (within 0.25s of EOF),
     * preserving internal pauses inside the track.
     * @param filePath Absolute path to the audio file.
     * @param outStartMs Output start trim position in milliseconds.
     * @param outEndMs Output end trim position in milliseconds.
     * @param silenceThresholdDb Noise threshold in dB (e.g. -60 gentle, -50 standard, -40 strong).
     * @param minSilenceDurationSec Minimum silence duration in seconds (e.g. 0.5).
     * @param paddingMs Safety margin in milliseconds kept around detected boundaries.
     * @return True if leading and/or trailing silence was detected and trimmed.
     */
    static bool detectAudioBoundaries(const QString &filePath,
                                      qint64 &outStartMs,
                                      qint64 &outEndMs,
                                      int silenceThresholdDb = -50,
                                      double minSilenceDurationSec = 0.5,
                                      int paddingMs = 100);

    /**
     * @brief Parses a standard CD/Hi-Res CUE sheet (.cue) into individual track markers.
     * @param cuePath Absolute path to .cue file.
     * @param totalAudioDurationMs Optional total duration of associated audio file in milliseconds.
     * @return List of parsed CueTrack structures.
     */
    static QList<CueTrack> parseCueSheet(const QString &cuePath, qint64 totalAudioDurationMs = 0);

    /**
     * @brief Validates a CUE sheet's timestamps, duration bounds, text encoding, track titles,
     *        and performer distribution before allowing an automated split.
     * @param cuePath Absolute path to the .cue file.
     * @param audioPath Absolute path to the target single-image audio file.
     * @return Detailed CueValidationResult with integrity status, compilation classification, and warnings.
     */
    static CueValidationResult validateCueSheet(const QString &cuePath, const QString &audioPath);

    /**
     * @brief Splits an audio file into individual tracks according to a CUE sheet.
     * @param audioPath Absolute path to the source audio file.
     * @param cuePath Absolute path to the CUE sheet file.
     * @param outputDir Destination directory for split tracks.
     * @param progressCallback Optional progress reporter callback: (currentTrack, totalTracks, trackTitle).
     * @param createSubfolder When true (default), creates an album-named subfolder inside outputDir;
     *                        when false, writes split tracks directly into outputDir.
     * @param outCreatedFiles Optional output list populated with the absolute paths of created tracks.
     * @return True if all tracks were split successfully and verified non-empty; false otherwise.
     */
    static bool splitCueSheet(const QString &audioPath,
                              const QString &cuePath,
                              const QString &outputDir,
                              std::function<void(int, int, const QString&)> progressCallback = nullptr,
                              bool createSubfolder = true,
                              QStringList *outCreatedFiles = nullptr);

    /**
     * @brief Checks whether an album or folder has been marked by the user as having no cover art
     *        available (e.g. bootlegs, live recordings, personal audio) so missing-cover warnings
     *        and Auto-Fix prompts are suppressed.
     * @param artist Album artist or track artist (optional).
     * @param album Album title (optional).
     * @param folderName Fallback folder name used when album tag is empty (optional).
     * @return True if this album/folder is exempt from missing-cover warnings.
     */
    static bool isAlbumCoverExempt(const QString &artist,
                                   const QString &album,
                                   const QString &folderName = QString());

    /**
     * @brief Persists or clears the "no cover available" exemption for an album or folder
     *        in application settings (survives folder moves and sessions without modifying audio files).
     * @param artist Album artist or track artist (optional).
     * @param album Album title (optional).
     * @param folderName Fallback folder name used when album tag is empty (optional).
     * @param exempt True to mark as exempt; false to re-enable missing-cover warnings.
     */
    static void setAlbumCoverExempt(const QString &artist,
                                    const QString &album,
                                    const QString &folderName,
                                    bool exempt);

    /**
     * @brief Checks whether the user marked this album/folder to ignore all health warnings
     *        (tags, cover art, mixed formats, file/folder naming) in the Organizer and Auto-Fix.
     * @param artist Album artist or dominant artist (optional).
     * @param album Album title (optional).
     * @param folderName Fallback folder name used when album tag is empty (optional).
     * @return True if warnings are ignored for this album/folder.
     */
    static bool isAlbumWarningsIgnored(const QString &artist,
                                       const QString &album,
                                       const QString &folderName = QString());

    /**
     * @brief Persists or clears the general "ignore warnings" flag for an album/folder.
     * @param artist Album artist or dominant artist (optional).
     * @param album Album title (optional).
     * @param folderName Fallback folder name used when album tag is empty (optional).
     * @param ignored True to ignore all warnings for this album/folder; false to re-enable checks.
     */
    static void setAlbumWarningsIgnored(const QString &artist,
                                        const QString &album,
                                        const QString &folderName,
                                        bool ignored);
};
