/**
 * @file folder_studio_engine.h
 * @brief Multi-format analysis, deduplication, PhotoRec/TestDisk recovery,
 *        smart tree organization, batch rename, and undo rollback engine.
 */

#pragma once

#include <QString>
#include <QStringList>
#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QList>
#include <QVector>
#include <atomic>
#include <functional>

/**
 * @brief Category of a detected duplicate or equivalent group.
 */
enum class DuplicateKind {
    Exact,          ///< Bit-for-bit identical files (any format)
    SamePhoto,      ///< Same exact photograph recompressed, resized, or recovered (non-identical bytes)
    DocumentText,   ///< Equivalent text/PDF/Office documents with same content
    AudioVideo,     ///< Same audio/video track in different formats or quality
    SimilarImage,   ///< Distinct burst or visually similar shots
    ArchiveFolder   ///< Archive file sitting next to an already-extracted folder
};

/**
 * @brief Represents one candidate file inside a duplicate/equivalent cluster.
 */
struct DuplicateItem {
    QString path;
    QString fileName;
    qint64 sizeBytes = 0;
    int qualityScore = 0;       ///< Heuristic quality score (0..100)
    QString qualitySummary;     ///< Human-readable quality summary (e.g. "12 MP • Sharp • EXIF")
    bool recommendedKeep = false;
};

/**
 * @brief Cluster of exact or content-equivalent files.
 */
struct DuplicateGroup {
    DuplicateKind kind = DuplicateKind::Exact;
    QString title;
    QString detail;
    QList<DuplicateItem> items;
};

/**
 * @brief Integrity and classification status of a file inspected during Recovery scan.
 */
enum class RecoveryStatus {
    Healthy,        ///< Valid file with matching extension
    WrongExtension, ///< Valid file whose real magic-byte format differs from its extension
    Corrupt,        ///< Truncated or unreadable file header/structure
    Junk            ///< Recovery noise (0-byte, tiny cache icon/thumbnail, OS temp junk)
};

/**
 * @brief Analysis record for a single file in Recovery & Repair mode.
 */
struct RecoveryItem {
    QString path;
    QString detectedMime;
    QString detectedExt;
    RecoveryStatus status = RecoveryStatus::Healthy;
    QString suggestedName;
    QString internalTitle;
    QDateTime internalDate;
    qint64 sizeBytes = 0;
    QString reason;
};

/**
 * @brief Strategy for Smart Tree Organization.
 */
enum class OrganizeMode {
    ByCategory,        ///< Group into Documents_PDF/, Office/, Images/, Audio/, Video/, Archives/, Text_Code/
    ByYearMonth,       ///< Group into YYYY/MM/ using internal metadata date or mtime
    ByCategoryAndYear, ///< Group into Category/YYYY/
    Flatten,           ///< Flatten nested folders into root and clean empty dirs
    CustomFolder,      ///< Place all matched files into a user-named destination folder
    ByCamera,          ///< Group photos by EXIF camera model (fallback to Other Photos)
    ByArtist,          ///< Group audio files by embedded Artist tag (fallback to Unknown Artist)
    ByLocation,        ///< Group photos by resolved GPS city/location (fallback to No Location)
    ByYear,            ///< Group into YYYY/ using internal metadata date or mtime
    ByExtension,       ///< Group by uppercase file extension (e.g. ZIP/, PDF/, PNG/)
    BySize             ///< Group by file size bucket (Small / Medium / Large)
};

/**
 * @brief Policy when a planned destination filename already exists on disk.
 */
enum class OrganizeConflictPolicy {
    AutoRename,   ///< Automatically append _01, _02 suffix to avoid overwriting
    SkipExisting  ///< Skip files whose destination path already exists
};

/**
 * @brief Planned filesystem move/copy/rename operation for Dry-Run preview and execution.
 */
struct MovePlanItem {
    QString sourcePath;
    QString destPath;
    QString reason;
    qint64 sizeBytes = 0;
};

/**
 * @brief Classification of a cleanup candidate item.
 */
enum class CleanupKind {
    EmptyDir,
    BrokenSymlink,
    ZeroByteFile,
    TempJunk
};

/**
 * @brief Candidate item detected by Folder Cleanup scan.
 */
struct CleanupItem {
    QString path;
    CleanupKind kind = CleanupKind::TempJunk;
    qint64 sizeBytes = 0;
};

/**
 * @enum RenameCategoryFilter
 * @brief Filters which file categories are included in a Batch Rename or Organize operation.
 */
enum class RenameCategoryFilter {
    AllFiles,  ///< Include every file regardless of category
    Images,    ///< Raster/vector images (FileCategory::Image)
    Documents, ///< Text, PDF, and Office documents
    Media,     ///< Combined audio and video files (FileCategory::Media)
    Archives,  ///< Compressed archives (FileCategory::Archive)
    Audio,     ///< Audio and music files only
    Video,     ///< Video files only
    Other      ///< All remaining user files (ISO, installers, packages, extensionless files, etc.)
};

/**
 * @enum RenameMode
 * @brief High-level renaming strategy for Batch Rename.
 */
enum class RenameMode {
    NameAndNumber, ///< Base name with optional numbering and optional date
    AddDate,       ///< Prepend or append a date to the existing filename
    FindReplace,   ///< Substring or regular-expression replacement in filename
    FormatCase,    ///< Case conversion or space/punctuation cleanup
    CustomPattern  ///< Token-based pattern with optional find/replace
};

/**
 * @enum RenameDateSource
 * @brief Selects which timestamp source to use for date-based renaming.
 */
enum class RenameDateSource {
    AutoMetadata, ///< EXIF / PDF CreationDate if available, else file modified date
    FileModified, ///< Filesystem lastModified() timestamp
    FileCreated   ///< Filesystem birthTime() (fallback to lastModified())
};

/**
 * @enum RenameDatePosition
 * @brief Controls where a date is placed relative to the filename stem.
 */
enum class RenameDatePosition {
    None,   ///< Do not insert a date
    Prefix, ///< Place YYYY-MM-DD before the name
    Suffix  ///< Place YYYY-MM-DD after the name
};

/**
 * @enum RenameNumberStyle
 * @brief Controls sequential counter formatting in NameAndNumber mode.
 */
enum class RenameNumberStyle {
    None,  ///< No sequential counter
    Plain, ///< 1, 2, 3
    Pad2,  ///< 01, 02, 03
    Pad3   ///< 001, 002, 003
};

/**
 * @enum RenameCaseStyle
 * @brief Controls filename case/whitespace normalization in FormatCase mode.
 */
enum class RenameCaseStyle {
    Lowercase,  ///< Convert filename stem to lowercase
    Uppercase,  ///< Convert filename stem to UPPERCASE
    TitleCase,  ///< Capitalize the first letter of each word
    CleanSpaces ///< Replace spaces and special characters with underscores
};

/**
 * @struct BatchRenameOptions
 * @brief Configuration parameters for FolderStudioEngine::planBatchRename().
 */
struct BatchRenameOptions {
    RenameCategoryFilter categoryFilter = RenameCategoryFilter::AllFiles;
    RenameMode mode = RenameMode::NameAndNumber;
    bool recursive = false;

    QString baseName;
    RenameNumberStyle numberStyle = RenameNumberStyle::Plain;
    RenameDatePosition datePosition = RenameDatePosition::None;
    QString separator = QStringLiteral("_");

    RenameDateSource dateSource = RenameDateSource::AutoMetadata;

    QString pattern;
    QString findText;
    QString replaceText;
    bool useRegex = false;

    RenameCaseStyle caseStyle = RenameCaseStyle::Lowercase;
};

/**
 * @struct WizardFileRecord
 * @brief Pre-extracted in-memory metadata record for instant (<1ms) faceted/cascading filtering in the Organize Wizard.
 */
struct WizardFileRecord {
    QString path;
    QString fileNameLower;
    QString ext;
    QString camera;
    QString location;
    QString artist;
    QDate date;
    qint64 sizeBytes = 0;
    double megapixels = 0.0;
    bool hasGps = false;
    double gpsLat = 0.0;
    double gpsLon = 0.0;

    // Audio metadata & folder-awareness fields (populated for RenameCategoryFilter::Audio)
    QString title;                  ///< Embedded track title
    QString album;                  ///< Embedded album name
    QString albumArtist;            ///< Embedded album artist (TPE2 / aART / ALBUMARTIST)
    QString genre;                  ///< Embedded music genre
    QString year;                   ///< Embedded 4-digit release year
    int trackNumber = 0;            ///< Parsed track sequence number (0 if absent)
    int discNumber = 0;             ///< Parsed disc number (0 if absent)
    bool isCompilation = false;     ///< True if compilation flag (TCMP / cpil / COMPILATION) is set
    bool hasEmbeddedCover = false;  ///< True if embedded cover artwork was detected
    QString folderCoverPath;        ///< Path to adjacent cover image in the same folder (cover.jpg, folder.jpg, etc.)
    QString parentDirPath;          ///< Canonical/clean path of the immediate parent directory
    QString parentDirName;          ///< Base name of the immediate parent directory
    bool isLikelyRecording = false; ///< True for untagged voice memos / recordings (PTT-*, REC_*, etc.)
};

/**
 * @enum AudioClusterKind
 * @brief Semantic classification of an audio group cluster in the Organize Wizard.
 */
enum class AudioClusterKind {
    Album,       ///< Recognized music album (by Album tag or tagged multi-track subfolder)
    FolderGroup, ///< Multi-track subfolder without album tags (preserves existing folder grouping)
    Singles,     ///< Loose music tracks without an album tag
    Recordings   ///< Untagged voice memos, recordings, or non-music audio clips
};

/**
 * @enum AudioHealthLevel
 * @brief Traffic-light completeness level for tags or cover art in an audio cluster.
 */
enum class AudioHealthLevel {
    Good,    ///< Complete (all required tags present / cover art present)
    Warning, ///< Partial (e.g. missing year/track numbers, or partial cover art)
    Missing  ///< Missing (untagged or no cover art)
};

/**
 * @struct AudioGroupCluster
 * @brief Folder-aware audio group (Album, FolderGroup, Singles, or Recordings) with tag and cover health.
 */
struct AudioGroupCluster {
    QString id;                                       ///< Unique cluster key
    AudioClusterKind kind = AudioClusterKind::Album;  ///< Semantic group kind
    QString label;                                    ///< Primary display label
    QString artist;                                   ///< Resolved album artist (or "Various Artists")
    QString album;                                    ///< Resolved album name (or folder name)
    QString year;                                     ///< Resolved 4-digit release year (if any)
    QString sourceFolder;                             ///< Shared source subfolder path (empty if mixed)
    QString coverPath;                                ///< Folder cover image path if available
    bool hasEmbeddedCover = false;                    ///< True if at least one track has embedded artwork
    bool isCompilation = false;                       ///< True if compilation / multi-artist album
    AudioHealthLevel tagHealth = AudioHealthLevel::Missing;   ///< Tag completeness & consistency health level
    QString tagHealthDetail;                          ///< Short human-readable tag status
    QStringList tagHealthNotes;                       ///< Detailed list of tag anomalies for tooltips
    AudioHealthLevel coverHealth = AudioHealthLevel::Missing; ///< Cover art availability & quality health level
    QString coverHealthDetail;                        ///< Short human-readable cover status
    AudioHealthLevel fileHealth = AudioHealthLevel::Good;     ///< Filenames, folder structure, format & CUE health level
    QString fileHealthDetail;                         ///< Short human-readable files/folder status
    QStringList fileHealthNotes;                      ///< Detailed list of file/folder anomalies for tooltips

    // Structured Director diagnostic flags (single source of truth for AudioTagDialog & Auto-Fix)
    bool cuePresent = false;                          ///< True when a single-image audio file is paired with a .cue sheet
    bool cueValid = false;                            ///< True when the paired .cue passed AudioProcessor::validateCueSheet()
    int cueTrackCount = 0;                            ///< Parsed track count inside cuePath
    QString cuePath;                                  ///< Absolute path to the best matching .cue sheet (if cuePresent)
    bool cueIsCompilation = false;                    ///< True when CUE performers indicate a Compilation (>=4 artists)
    bool cueNeedsSupervision = false;                 ///< True when CUE performers indicate 2-3 artists needing supervision
    QStringList cueWarnings;                          ///< Blocking CUE validation errors when cuePresent && !cueValid
    bool needsArtistSupervision = false;              ///< True when 2-3 distinct artists exist without a dominant artist
    bool needsCompilationTag = false;                 ///< True when >=4 distinct artists exist without Compilation flag
    bool hasOutlierArtist = false;                    ///< True when 1+ tracks have an anomalous artist differing from the dominant one
    bool hasYearIssue = false;                        ///< True when year is invalid, inconsistent, or mixed (Best Of)
    bool hasTrackNumIssue = false;                    ///< True when track numbers are missing, duplicated, or have gaps
    bool hasGenericFilenames = false;                 ///< True when generic/numeric filenames (01, Track 01...) were detected
    bool hasFolderStructureIssue = false;             ///< True when folder name is generic or tracks are loose in scan root
    QStringList paths;                                ///< Ordered absolute track paths in this cluster
    QStringList extraFolderPaths;                     ///< Non-audio files living in sourceFolder (covers, booklet, cue/log, scans)
    int ungroupedAudioInFolder = 0;                   ///< Count of other audio files in sourceFolder NOT in this cluster
    bool hasMixedAlbumTags = false;                   ///< True when folder mixes multiple album tags or tagged + untagged tracks
    QString folderSafetyNote;                         ///< Human-readable safety/cohesion badge note (mixed tags or ungrouped files)
};

/**
 * @struct CategoryFilterMetadata
 * @brief Dynamic filter values discovered from the actual files of a category.
 */
struct CategoryFilterMetadata {
    QStringList extensions; ///< Sorted unique lowercase extensions present
    QStringList cameras;    ///< Sorted unique EXIF camera models (for Images)
    QStringList locations;  ///< Sorted unique resolved GPS cities/places (for Images)
    QStringList artists;    ///< Sorted unique embedded audio artists (for Media)
    QStringList years;      ///< Sorted unique 4-digit years present (from EXIF/metadata/mtime)
};

/**
 * @struct WizardFilterCriteria
 * @brief Filter criteria chosen by the user for a single category inside the Organize Wizard.
 */
struct WizardFilterCriteria {
    QString extension;    ///< Empty = all extensions, otherwise exact lowercase extension (e.g. "jpg")
    QString camera;       ///< Empty = all cameras, otherwise exact/substring EXIF camera match
    QString location;     ///< Empty = all locations, otherwise resolved GPS place match
    QString artist;       ///< Empty = all artists, otherwise exact/substring audio artist match
    int yearFrom = 0;     ///< 0 = no lower bound, otherwise 4-digit year inclusive
    int yearTo = 0;       ///< 0 = no upper bound, otherwise 4-digit year inclusive
    QString nameContains; ///< Optional case-insensitive filename substring
    int resolutionTier = 0; ///< Images only: 0 = All, 1 = Small (<1 MP), 2 = HD/Full HD (1-4 MP), 3 = High Res (>4 MP)
    int gpsFilter = 0;      ///< Images only: 0 = All, 1 = With GPS only, 2 = Without GPS only
    int fileSizeTier = 0;   ///< 0 = All, 1 = Light (<500 KB), 2 = Medium (500 KB - 5 MB), 3 = Large (>5 MB)
};

/**
 * @struct OrganizeOptions
 * @brief Full configuration for filtered, customizable folder organization (move or copy + optional rename).
 */
struct OrganizeOptions {
    OrganizeMode mode = OrganizeMode::ByCategory;
    bool recursive = false;
    QString destRootFolder;        ///< Target root directory (empty = source rootFolder)
    QString customFolderName;      ///< Optional custom subfolder name (e.g. "Vacation_2024")
    RenameCategoryFilter categoryFilter = RenameCategoryFilter::AllFiles;
    QString nameContains;          ///< Optional case-insensitive filename substring filter
    QString cameraFilter;          ///< Optional case-insensitive EXIF camera model filter
    QString yearFilter;            ///< Optional 4-digit year filter (e.g. "2024")
    bool renameFiles = false;      ///< Whether to rename files during organization
    QString renameBaseName;        ///< Optional base stem for renamed files (empty = original stem)
    bool renameAddDate = false;    ///< Prepend YYYY-MM-DD_ to renamed files
    bool copyInsteadOfMove = false;///< Copy files instead of moving them
    OrganizeConflictPolicy conflictPolicy = OrganizeConflictPolicy::AutoRename;
    bool pruneEmptyDirs = true;    ///< Prune empty source dirs after moving (ignored in copy mode)
};

/**
 * @class FolderStudioEngine
 * @brief Stateless multi-format folder processing algorithms with cancellation and rollback support.
 */
class FolderStudioEngine {
public:
    using ProgressCallback = std::function<void(int current, int total, const QString &statusText)>;

    /**
     * @brief Scans a folder for exact duplicates and multi-format content equivalents.
     * @param rootFolder Target directory path.
     * @param recursive Whether to descend into subdirectories.
     * @param includeExact Enable bit-for-bit duplicate detection across all file types.
     * @param includeDocuments Enable PDF/Text content SimHash duplicate detection.
     * @param includeMedia Enable Audio/Video cross-format equivalent detection.
     * @param includeImages Enable perceptual dHash visual similarity & best-shot scoring.
     * @param includeArchiveFolders Enable redundant archive-vs-extracted-folder detection.
     * @param imageSimilarityPercent Similarity threshold for visual images (80..98).
     * @param cancelFlag Atomic cancellation flag.
     * @param progress Optional progress callback.
     * @return List of detected DuplicateGroup clusters.
     */
    static QList<DuplicateGroup> scanDuplicates(const QString &rootFolder,
                                                bool recursive,
                                                bool includeExact,
                                                bool includeDocuments,
                                                bool includeMedia,
                                                bool includeImages,
                                                bool includeArchiveFolders,
                                                int imageSimilarityPercent,
                                                const std::atomic<bool> &cancelFlag,
                                                const ProgressCallback &progress = nullptr);

    /**
     * @brief Analyzes a folder (e.g. PhotoRec/TestDisk dump) via magic bytes, integrity checks, and internal metadata.
     * @param rootFolder Target directory path.
     * @param recursive Whether to descend into subdirectories (e.g. recup_dir.*).
     * @param junkMaxKb Maximum size in KB below which tiny recovered images/fragments are flagged as junk.
     * @param cancelFlag Atomic cancellation flag.
     * @param progress Optional progress callback.
     * @return List of RecoveryItem analysis records.
     */
    static QList<RecoveryItem> scanRecovery(const QString &rootFolder,
                                            bool recursive,
                                            int junkMaxKb,
                                            const std::atomic<bool> &cancelFlag,
                                            const ProgressCallback &progress = nullptr);

    /**
     * @brief Collects genuine user files in a single pass, grouped by RenameCategoryFilter (Images, Documents, Media, Archives).
     * @param rootFolder Source root directory.
     * @param recursive Whether to descend into subdirectories.
     * @param cancelFlag Atomic cancellation flag.
     * @return Map from static_cast<int>(RenameCategoryFilter) to matching absolute file paths.
     */
    static QHash<int, QStringList> collectCategorizedUserFiles(const QString &rootFolder,
                                                               bool recursive,
                                                               const std::atomic<bool> &cancelFlag);

    /**
     * @brief Extracts per-file metadata records in a single parallel pass for instant in-RAM faceted filtering.
     */
    static QVector<WizardFileRecord> scanCategoryFileRecords(const QStringList &filePaths,
                                                             RenameCategoryFilter category,
                                                             const std::atomic<bool> &cancelFlag);

    /**
     * @brief Extracts dynamic filter options (actual extensions, EXIF cameras, audio artists, years) from a file list.
     */
    static CategoryFilterMetadata extractCategoryMetadata(const QStringList &filePaths,
                                                          RenameCategoryFilter category,
                                                          const std::atomic<bool> &cancelFlag);

    /**
     * @brief Filters a category's file list using dynamic WizardFilterCriteria.
     */
    static QStringList filterCategoryFiles(const QStringList &filePaths,
                                           RenameCategoryFilter category,
                                           const WizardFilterCriteria &criteria,
                                           const std::atomic<bool> &cancelFlag);

    /**
     * @brief Scans an explicit subset of filtered files for exact and category-specific duplicates.
     */
    static QList<DuplicateGroup> scanDuplicatesForFiles(const QStringList &candidateFiles,
                                                        RenameCategoryFilter category,
                                                        int imageSimilarityPercent,
                                                        const std::atomic<bool> &cancelFlag,
                                                        const ProgressCallback &progress = nullptr);

    /**
     * @brief Generates a Dry-Run organize plan strictly for an explicit subset of filtered/deduplicated files.
     */
    static QList<MovePlanItem> planOrganizationForFiles(const QString &rootFolder,
                                                        const QStringList &candidateFiles,
                                                        const OrganizeOptions &options,
                                                        const std::atomic<bool> &cancelFlag);

    /**
     * @brief Generates a Dry-Run move/copy plan using full OrganizeOptions (filters, destination, rename, conflicts).
     * @param rootFolder Source root directory.
     * @param options Full organization, filter, destination, and rename options.
     * @param cancelFlag Atomic cancellation flag.
     * @return Planned list of MovePlanItem entries (no disk writes performed).
     */
    static QList<MovePlanItem> planTreeOrganization(const QString &rootFolder,
                                                    const OrganizeOptions &options,
                                                    const std::atomic<bool> &cancelFlag);

    /**
     * @brief Convenience overload generating a Dry-Run move plan with default OrganizeOptions.
     */
    static QList<MovePlanItem> planTreeOrganization(const QString &rootFolder,
                                                    OrganizeMode mode,
                                                    bool recursive,
                                                    const std::atomic<bool> &cancelFlag);

    /**
     * @brief Generates a Dry-Run batch rename plan from structured BatchRenameOptions.
     * @param rootFolder Target root directory.
     * @param options Rename mode, category filter, numbering, date, and pattern options.
     * @param cancelFlag Atomic cancellation flag.
     * @return Planned list of MovePlanItem rename operations.
     */
    static QList<MovePlanItem> planBatchRename(const QString &rootFolder,
                                               const BatchRenameOptions &options,
                                               const std::atomic<bool> &cancelFlag);

    /**
     * @brief Scans a folder for empty directories, broken symlinks, 0-byte files, and OS temp junk.
     * @param rootFolder Target directory.
     * @param recursive Whether to scan recursively.
     * @param cancelFlag Atomic cancellation flag.
     * @return List of CleanupItem candidates.
     */
    static QList<CleanupItem> scanCleanup(const QString &rootFolder,
                                          bool recursive,
                                          const std::atomic<bool> &cancelFlag);

    /**
     * @brief Executes a Dry-Run organize plan (move with cross-device fallback, or copy) with optional Undo manifest.
     * @param plan List of planned operations to apply.
     * @param rootFolder Source root directory (used for empty-dir pruning in move mode).
     * @param copyMode If true, copies files instead of moving them (source files untouched, no empty-dir pruning).
     * @param pruneEmptyDirs If true (and copyMode is false), removes directories left empty after moving files.
     * @param saveUndoManifest If true (and copyMode is false), writes a rollback manifest for undoLastOperation().
     * @param outAppliedCount Populated with number of successfully moved/copied items.
     * @param outErrors Populated with human-readable error messages, if any.
     * @return True if at least one operation succeeded with zero fatal errors.
     */
    static bool executeOrganizePlan(const QList<MovePlanItem> &plan,
                                    const QString &rootFolder,
                                    bool copyMode,
                                    bool pruneEmptyDirs,
                                    bool saveUndoManifest,
                                    int *outAppliedCount = nullptr,
                                    QStringList *outErrors = nullptr);

    /**
     * @brief Executes a Dry-Run move/rename plan safely, resolving collisions and persisting an Undo manifest.
     * @param plan List of move/rename operations to apply.
     * @param rootFolder Root directory (used for empty-dir pruning when flattening/organizing).
     * @param pruneEmptyDirs If true, removes directories left empty after moving files.
     * @param saveUndoManifest If true, writes a rollback manifest for undoLastOperation().
     * @param outAppliedCount Populated with number of successfully moved/renamed items.
     * @param outErrors Populated with human-readable error messages, if any.
     * @return True if at least one operation succeeded with zero fatal errors.
     */
    static bool executeMovePlan(const QList<MovePlanItem> &plan,
                                const QString &rootFolder,
                                bool pruneEmptyDirs,
                                bool saveUndoManifest,
                                int *outAppliedCount = nullptr,
                                QStringList *outErrors = nullptr);

    /**
     * @brief Moves a list of files or directories safely to the system Trash.
     * @param paths Absolute paths to trash.
     * @param outTrashedCount Populated with count of trashed items.
     * @param outErrors Populated with failure details.
     * @return True if all requested items were trashed.
     */
    static bool trashItems(const QStringList &paths, int *outTrashedCount = nullptr, QStringList *outErrors = nullptr);

    /**
     * @brief Checks whether a saved rollback transaction exists from a recent organize/rename operation.
     * @param rootFolder Optional target folder scope (empty matches any folder's undo stack).
     * @return True if undoLastOperation() can revert a previous transaction for @p rootFolder.
     */
    static bool canUndoLastOperation(const QString &rootFolder = QString());

    /**
     * @brief Reverts the most recent recorded organize/rename/recovery move transaction.
     * @param outRestoredCount Populated with number of files moved back to their original paths.
     * @param outErrors Populated with any paths that could not be restored.
     * @param rootFolder Optional target folder scope (empty pops the latest transaction globally).
     * @return True if rollback succeeded.
     */
    static bool undoLastOperation(int *outRestoredCount = nullptr,
                                  QStringList *outErrors = nullptr,
                                  const QString &rootFolder = QString());

    /**
     * @brief Extracts a meaningful internal title, camera model, and real creation date from inside a file
     *        (PDF metadata/page 1, Office XML, Archive root folder, EXIF, or Text heading).
     * @param filePath Target file path.
     * @param outTitle Populated with sanitized human-readable title (empty if unavailable).
     * @param outDate Populated with internal creation/capture date (invalid if unavailable).
     * @param outCamera Optional pointer populated with sanitized EXIF camera model for images.
     *        When nullptr (legacy Recovery/Organize behavior), camera model falls back into outTitle.
     */
    static void extractInternalMetadata(const QString &filePath,
                                        QString &outTitle,
                                        QDateTime &outDate,
                                        QString *outCamera = nullptr);

    /**
     * @brief Builds folder-aware audio clusters (Albums, FolderGroups, Singles, Recordings) with tag & cover health.
     *
     * Respects existing subfolder structure: multi-track subfolders remain united even when tags are missing or
     * mixed-artist (compilations), while loose files in the scan root are separated into Singles or Recordings.
     *
     * @param records Pre-scanned audio WizardFileRecord list.
     * @param scanRoot Path of the root folder being organized.
     * @return Ordered vector of AudioGroupCluster entries (Albums/FolderGroups, then Singles, then Recordings).
     */
    static QVector<AudioGroupCluster> buildAudioClusters(const QVector<WizardFileRecord> &records,
                                                         const QString &scanRoot);

    /**
     * @brief Builds strict 1-to-1 physical folder clusters for Audio Organize ("By folder" view).
     *
     * Never splits a folder regardless of mixed/missing tags, reports tag cohesion (aligned vs mixed),
     * and populates extraFolderPaths with every non-audio file in each folder (plus non-audio artwork/scans
     * subdirectories) so the user can see and manage 100% of each folder's contents.
     *
     * @param records Pre-scanned audio WizardFileRecord list.
     * @param scanRoot Path of the root folder being organized.
     * @return Ordered vector of folder-based AudioGroupCluster entries.
     */
    static QVector<AudioGroupCluster> buildAudioFolderClusters(const QVector<WizardFileRecord> &records,
                                                               const QString &scanRoot);

    /**
     * @brief Evaluates unified 3-dot audio health (Tags, Cover, Files/Folder) for a cluster.
     *
     * Checks tag completeness & consistency (outlier/mixed artists, unmarked compilations,
     * 2-3 artist supervision, inconsistent vs Best Of years, duplicate/missing track numbers,
     * multi-disc missing Disc #, junk/mojibake values), cover art quality (embedded coverage,
     * resolution >= 300px, square aspect ratio), and file/folder integrity (0-byte files,
     * mixed audio formats, generic filenames, folder structure, and CUE validation).
     *
     * @param cluster Target AudioGroupCluster whose health fields are populated in place.
     * @param records Track records belonging to @p cluster.
     * @param scanRoot Canonical root folder being organized (for loose-root detection).
     */
    static void evaluateAudioGroupHealth(AudioGroupCluster &cluster,
                                         const QVector<const WizardFileRecord *> &records,
                                         const QString &scanRoot = QString());

    /**
     * @brief Lists all non-audio companion/extra files inside an audio album directory.
     *
     * Includes all non-audio regular files directly in @p dirPath plus files inside non-audio
     * subdirectories (such as Scans/, Artwork/, Covers/, Booklet/), while skipping subdirectories
     * that contain their own audio tracks.
     *
     * @param dirPath Canonical or absolute path of the album directory.
     * @return Sorted list of absolute file paths for all non-audio extras inside @p dirPath.
     */
    static QStringList listAudioFolderExtraFiles(const QString &dirPath);

    /**
     * @brief Checks whether @p folderPath is within the safe user-data scope for Folder Studio.
     *
     * Allows user directories inside $HOME, /media, /run/media, and /mnt while blocking:
     * - Host OS system directories (/, /etc, /usr, /var, /bin, /boot, /proc, /sys, /tmp, etc.)
     * - Bare mount/home roots (/home, /media, /run/media, /mnt)
     * - Hidden dot-directories (e.g. ~/.config, ~/.local, ~/.cache, ~/.ssh)
     * - Mounted Windows OS directories (Windows, Program Files, ProgramData, AppData, $Recycle.Bin, System Volume Information)
     * - Mounted secondary Linux OS root directories (etc, usr, var, bin, sbin, lib*, boot, opt, proc, sys, dev, root, snap, srv)
     *
     * @param folderPath Target folder path (resolved canonically).
     * @param outReason Optional human-readable explanation populated when access is denied.
     * @return True if Folder Studio is allowed to scan or modify files inside @p folderPath.
     */
    static bool isAllowedStudioFolder(const QString &folderPath, QString *outReason = nullptr);

    /**
     * @brief Returns true if @p extLower is a recognized audio file extension.
     */
    static bool isAudioExtension(const QString &extLower);

    /**
     * @brief Returns true if @p extLower is a recognized video file extension.
     */
    static bool isVideoExtension(const QString &extLower);

    /**
     * @brief Extracts embedded cover image bytes in pure C++ (ID3v2 APIC/PIC, FLAC PICTURE, MP4 covr) without spawning ffmpeg.
     * @param filePath Absolute path to the audio file.
     * @return Raw JPEG/PNG/WebP image bytes if found (capped at 8 MB), or empty QByteArray if unavailable.
     */
    static QByteArray extractFastEmbeddedCoverBytes(const QString &filePath);

    /**
     * @brief Formats a byte count into human-readable units (B, KB, MB, GB).
     */
    static QString formatBytes(qint64 bytes);

    /**
     * @brief Sanitizes a string so it is safe to use as a cross-platform filename stem.
     */
    static QString sanitizeFilenameStem(const QString &raw);
};
