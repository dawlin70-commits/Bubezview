#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include "core/audio/audio_processor.h"

/**
 * @class AudioAlbumAuditor
 * @brief Single source of truth for auditing audio album/folder health, tags, covers, filenames, and folder structure.
 *
 * Centralizes all diagnostic and classification rules previously duplicated across
 * FolderStudioEngine, AudioTagDialog, and FolderSavePlannerPage. Guarantees consistent
 * evaluation of:
 * - Tag completeness and junk/placeholder values
 * - Artist vs. Session/Collection vs. True Compilation vs. Outlier artist detection (including false TCMP=1)
 * - Release year consistency and multi-year Greatest Hits / Anthology recognition
 * - Track numbering and album/disc consistency
 * - Embedded and folder cover art availability
 * - Filename cleanliness and track-number prefix enforcement for multi-track albums
 * - Folder naming cleanliness, CUE sheet validation, and non-audio extra files
 */
class AudioAlbumAuditor
{
public:
    /**
     * @enum Health
     * @brief Overall severity level for each audit dimension.
     */
    enum class Health {
        Good,       ///< Dimension satisfies all quality rules
        Warning,    ///< Minor inconsistencies, missing optional metadata, or needs supervision
        Critical    ///< Missing essential tags/covers or unusable generic filenames
    };

    /**
     * @enum ArtistMode
     * @brief Classification of the album's artist structure.
     */
    enum class ArtistMode {
        SingleArtist,           ///< All tracks belong to one main artist (even with feat. guests)
        SessionOrCollection,    ///< Related artists / collaborations under one consistent album artist
        Compilation,            ///< True multi-artist compilation or soundtrack (Various Artists)
        NeedsSupervision        ///< Ambiguous multi-artist split (2-3 distinct artists) requiring user review
    };

    /**
     * @struct TrackInput
     * @brief Lightweight per-track input passed to AudioAlbumAuditor::audit().
     */
    struct TrackInput {
        QString filePath;       ///< Full path to the audio file on disk
        QString fileName;       ///< Optional filename override (defaults to QFileInfo(filePath).fileName())
        AudioMetadata metadata; ///< Current in-memory or probed metadata for the track
        bool hasCover = false;  ///< Effective cover art presence (embedded or staged cover)
    };

    /**
     * @struct AuditOptions
     * @brief Controls optional filesystem checks during an audit run.
     */
    struct AuditOptions {
        QString rootFolderPath;     ///< Optional library root path for folder hierarchy context
        QString albumFolderPath;    ///< Optional explicit album folder path (derived from first track if empty)
        bool checkFolderCover = true; ///< Inspect albumFolderPath for cover.jpg/folder.jpg/front.jpg
        bool checkCueSheets = true;   ///< Validate any .cue sheets found in albumFolderPath
        bool treatAsAlbum = true;     ///< False for virtual "All Audio" views or standalone ungrouped tracks
    };

    /**
     * @struct AuditReport
     * @brief Complete diagnostic report produced by AudioAlbumAuditor::audit().
     */
    struct AuditReport {
        int totalTracks = 0;                        ///< Number of tracks evaluated
        Health tagHealth = Health::Good;            ///< Health of tag metadata
        Health coverHealth = Health::Good;          ///< Health of embedded/folder cover art
        Health fileHealth = Health::Good;           ///< Health of audio filenames
        Health folderHealth = Health::Good;         ///< Health of parent/album folder naming
        Health overallHealth = Health::Good;        ///< Worst Health across all dimensions

        ArtistMode artistMode = ArtistMode::SingleArtist; ///< Detected artist structure
        QString dominantArtist;                     ///< Most frequent raw track artist
        QString dominantBaseArtist;                 ///< Normalized base artist of dominantArtist
        QString dominantAlbumArtist;                ///< Most frequent non-empty albumArtist
        QString dominantAlbum;                      ///< Most frequent non-empty album title
        QString dominantYear;                       ///< Most frequent valid 4-digit release year
        QString dominantGenre;                      ///< Most frequent non-empty genre

        bool isCompilation = false;                 ///< True ONLY for genuine multi-artist compilations
        bool isGreatestHitsOrMultiYear = false;     ///< True for single-artist/collection releases spanning >=2 valid years
        bool hasFalseCompilationFlag = false;       ///< True when TCMP=1 or "Various Artists" is set on a single-artist release
        bool needsArtistSupervision = false;        ///< True when 2-3 artists or CUE issues need human confirmation
        bool hasOutlierArtist = false;              ///< True when 1-2 tracks have a stray artist in a single-artist album
        bool hasMixedAlbumArtists = false;          ///< True when >=2 distinct non-empty albumArtists exist
        bool hasMixedAlbums = false;                ///< True when >=2 distinct non-empty album names exist
        bool hasMixedDiscs = false;                 ///< True when >=2 distinct disc numbers exist
        bool hasYearIssue = false;                  ///< True when year is missing or contains invalid/outlier values
        bool hasTrackNumIssue = false;              ///< True when track numbers are missing or duplicated in an album
        bool hasDuplicateTrackNumbers = false;      ///< True when two or more tracks share the same track number in one disc
        bool hasGenericFilenames = false;           ///< True when filenames look like placeholders ("Track 01", "Untitled")
        bool hasMissingTrackNumInFilename = false;  ///< True when multi-track album files omit leading track numbers
        bool hasMissingDiscPrefixInFilename = false; ///< True when multi-disc album files in one folder omit a disc prefix (CD1/1-01)
        bool hasFilenameTitleMismatch = false;      ///< True when a track filename title diverges completely from its Title tag
        bool hasFilenameTrackNumMismatch = false;   ///< True when a track filename leading track# differs from its Track # tag
        bool hasFolderStructureIssue = false;       ///< True when the album folder name is generic, noisy, or mismatches album tags

        int tracksWithCompleteTags = 0;             ///< Tracks having non-junk title, artist, and (for albums) album/track#
        int tracksWithMissingTitle = 0;             ///< Tracks missing or having junk title
        int tracksWithMissingArtist = 0;            ///< Tracks missing or having junk artist
        int tracksWithMissingAlbum = 0;             ///< Tracks missing or having junk album
        int tracksWithMissingTrackNum = 0;          ///< Tracks missing or invalid trackNumber
        int tracksWithJunkTags = 0;                 ///< Tracks containing placeholder tag values
        int tracksWithFilenameMismatch = 0;         ///< Tracks whose filename stem diverges from their Title tag
        int tracksWithFilenameTrackNumMismatch = 0; ///< Tracks whose filename leading track# differs from their Track # tag
        int tracksWithMissingDiscPrefix = 0;        ///< Tracks in a multi-disc folder missing a disc prefix in filename
        int tracksWithEmbeddedCover = 0;            ///< Tracks with cover art available
        bool hasFolderCover = false;                ///< True if a readable folder cover image was found on disk
        QString folderCoverPath;                    ///< Path to the detected folder cover image, if any
        int coversOkCount = 0;                      ///< Tracks with cover art (embedded or covered by folder art)
        int filesOkCount = 0;                       ///< Tracks whose filenames satisfy naming & track# rules

        bool hasCueSheet = false;                   ///< True if at least one .cue file exists in the album folder
        bool cueValid = true;                       ///< False if any .cue file failed validation
        int cueCount = 0;                           ///< Number of .cue files found
        QStringList cueWarnings;                    ///< Aggregated warnings from AudioProcessor::validateCueSheet()

        QStringList extraFiles;                     ///< Non-audio extra files in album folder (excluding cover images)

        QStringList tagNotes;                       ///< Concise human-readable tag diagnostic notes
        QStringList coverNotes;                     ///< Concise human-readable cover diagnostic notes
        QStringList fileNotes;                      ///< Concise human-readable filename diagnostic notes
        QStringList folderNotes;                    ///< Concise human-readable folder diagnostic notes
        QStringList summaryNotes;                   ///< Combined prioritized diagnostic notes
    };

    /**
     * @brief Runs a complete, deterministic audit over an album or folder track list using default options.
     * @param tracks List of TrackInput items representing the album/group tracks.
     * @return Populated AuditReport summarizing all health dimensions and notes.
     */
    static AuditReport audit(const QList<TrackInput> &tracks);

    /**
     * @brief Runs a complete, deterministic audit over an album or folder track list.
     * @param tracks List of TrackInput items representing the album/group tracks.
     * @param options Filesystem inspection settings.
     * @return Populated AuditReport summarizing all health dimensions and notes.
     */
    static AuditReport audit(const QList<TrackInput> &tracks,
                             const AuditOptions &options);

    /**
     * @brief Checks whether a tag value is empty or a known junk/placeholder string.
     * @param value Raw tag string (title, artist, album, etc.).
     * @return True if empty or placeholder (e.g. "Unknown", "Track 01", "Untitled", "N/A").
     */
    static bool isJunkTagValue(const QString &value);

    /**
     * @brief Validates a release year or date string for a plausible 4-digit year (1900-2100).
     * @param yearStr Raw year or date string (e.g. "1988" or "1988-05-12").
     * @return True if a valid 4-digit year between 1900 and 2100 can be extracted.
     */
    static bool isValidReleaseYear(const QString &yearStr);

    /**
     * @brief Extracts the normalized primary/base artist name by stripping featuring/guest suffixes.
     * @param artist Raw artist string.
     * @return Lowercased, trimmed base artist name suitable for grouping comparisons.
     */
    static QString extractBaseArtist(const QString &artist);

    /**
     * @brief Checks whether a filename base (without extension) starts with a valid track number prefix.
     * @param baseName Filename without extension (e.g. "01 - Dancing Queen", "1-02. Intro").
     * @return True if a leading track or disc-track number prefix is present.
     */
    static bool filenameHasTrackNumber(const QString &baseName);

    /**
     * @brief Checks whether a filename base looks like a generic/placeholder name.
     * @param baseName Filename without extension.
     * @return True if generic (e.g. "Track 01", "Untitled", "Audio 2", "01").
     */
    static bool isGenericFilename(const QString &baseName);

    /**
     * @brief Evaluates whether a folder name is clean and meaningful for an album or artist directory.
     * @param folderName Base directory name (not full path).
     * @return True if non-empty, not a generic root/temp name, and free of download-site clutter.
     */
    static bool isCleanFolderName(const QString &folderName);

    /**
     * @brief Scans an album directory for non-audio extra files (booklets, logs, cues, etc.).
     * @param dirPath Absolute path to the album directory.
     * @param outFolderCoverPath Optional output parameter receiving the first valid cover image path if found.
     * @return Sorted list of extra filenames (relative to dirPath), excluding audio files and standard cover art.
     */
    static QStringList findExtraFilesInFolder(const QString &dirPath,
                                              QString *outFolderCoverPath = nullptr);
};
