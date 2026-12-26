/**
 * @file test_folder_studio_engine.cpp
 * @brief Level 1 offline unit test suite for FolderStudioEngine (bubez_folder.so),
 *        verifying the Organize Wizard Page 0 inventory scan, macro-category
 *        classification, directory pruning, safety boundaries, cancellation,
 *        and tile formatting helpers using isolated QTemporaryDir fixtures.
 */

#include <QtTest/QtTest>

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimeZone>
#include <atomic>
#include <memory>

#include "folder_studio_engine.h"

namespace {

/**
 * @brief Creates a regular file at @p path with the specified @p content,
 *        automatically creating any missing parent directories.
 * @param path Absolute file path to create.
 * @param content Raw bytes to write into the file.
 * @return True on success.
 */
bool writeFixtureFile(const QString &path, const QByteArray &content = QByteArrayLiteral("fixture"))
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    if (!content.isEmpty() && f.write(content) != content.size()) {
        return false;
    }
    f.close();
    return true;
}

/**
 * @brief Extracts sorted file basenames from a list of absolute paths.
 * @param paths List of absolute file paths.
 * @return Sorted list of file names for deterministic assertions.
 */
QStringList sortedFileNames(const QStringList &paths)
{
    QStringList names;
    names.reserve(paths.size());
    for (const QString &p : paths) {
        names.append(QFileInfo(p).fileName());
    }
    names.sort();
    return names;
}

/**
 * @brief Convenience helper to look up a macro-category bucket by enum value.
 * @param grouped Result map returned by FolderStudioEngine::collectCategorizedUserFiles().
 * @param cat Target RenameCategoryFilter enum value.
 * @return Sorted file basenames belonging to @p cat.
 */
QStringList bucketNames(const QHash<int, QStringList> &grouped, RenameCategoryFilter cat)
{
    return sortedFileNames(grouped.value(static_cast<int>(cat)));
}

/**
 * @brief Minimal valid 1x1 PNG binary payload (for magic-byte detection tests).
 */
QByteArray minimalPngBytes()
{
    static const unsigned char kPng[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53,
        0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41,
        0x54, 0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00,
        0x00, 0x03, 0x01, 0x01, 0x00, 0x18, 0xDD, 0x8D,
        0xB0, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
        0x44, 0xAE, 0x42, 0x60, 0x82
    };
    return QByteArray(reinterpret_cast<const char *>(kPng), sizeof(kPng));
}

/**
 * @brief Minimal valid ZIP local-file-header payload (for magic-byte detection tests).
 */
QByteArray minimalZipBytes()
{
    static const unsigned char kZip[] = {
        0x50, 0x4B, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x21, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 'a', '.', 't', 'x', 't',
        0x50, 0x4B, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    return QByteArray(reinterpret_cast<const char *>(kZip), sizeof(kZip));
}

/**
 * @brief Sets a deterministic UTC modification time on an existing file.
 * @param path Absolute path to the target file.
 * @param year 4-digit year.
 * @param month Month (1..12).
 * @param day Day of month (1..31).
 * @return True if the timestamp was applied successfully.
 */
bool setFileModifiedDate(const QString &path, int year, int month, int day)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadWrite)) {
        return false;
    }
    const QDateTime dt(QDate(year, month, day), QTime(12, 0, 0), QTimeZone::utc());
    const bool ok = f.setFileTime(dt, QFileDevice::FileModificationTime);
    f.close();
    return ok;
}

/**
 * @brief Writes a real solid-color PNG image of @p width x @p height pixels to @p path.
 * @param path Absolute file path to write.
 * @param width Image width in pixels.
 * @param height Image height in pixels.
 * @return True if saved successfully.
 */
bool writePngImage(const QString &path, int width, int height)
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        return false;
    }
    QImage img(width, height, QImage::Format_RGB32);
    img.fill(Qt::darkCyan);
    return img.save(path, "PNG");
}

} // namespace

/**
 * @class TestFolderStudioEngine
 * @brief Offline QtTest suite covering FolderStudioEngine methods backing
 *        Organize Wizard Page 0 (macro-category inventory & safety checks).
 */
class TestFolderStudioEngine : public QObject {
    Q_OBJECT

private slots:
    /**
     * @brief Redirects HOME to an isolated QTemporaryDir so all tests run
     *        completely offline inside a disposable sandbox without touching
     *        the real user home directory.
     */
    void initTestCase();

    /**
     * @brief Restores the original HOME environment variable and cleans up the sandbox.
     */
    void cleanupTestCase();

    /** @brief Verifies FolderStudioEngine::isAllowedStudioFolder() allow/deny rules. */
    void testIsAllowedStudioFolder();

    /** @brief Verifies all 6 macro-category buckets on Organize Page 0. */
    void testCollectCategorizedAllMacroCategories();

    /** @brief Verifies extensionless file classification via magic-byte inspection. */
    void testCollectCategorizedExtensionlessMagicBytes();

    /** @brief Verifies exclusion of hidden dotfiles and OS temporary/junk files. */
    void testCollectCategorizedExcludesHiddenAndOsJunk();

    /** @brief Verifies recursive vs. non-recursive scan toggle (Include subfolders). */
    void testCollectCategorizedRecursiveVsNonRecursive();

    /** @brief Verifies pruning of ignored build/VCS, hidden, OS system dirs, and symlinks. */
    void testCollectCategorizedPrunesProtectedDirsAndSymlinks();

    /** @brief Verifies immediate abort when the atomic cancellation flag is set. */
    void testCollectCategorizedCancellation();

    /** @brief Verifies empty, non-existent, and blocked folder edge cases. */
    void testCollectCategorizedEmptyAndBlockedFolders();

    /** @brief Verifies tile size formatting and audio/video extension predicates. */
    void testPage0FormattingAndExtensionHelpers();

    /** @brief Verifies dynamic extension & year discovery via extractCategoryMetadata(). */
    void testExtractCategoryMetadataExtensionsAndYears();

    /** @brief Verifies choosing specific file extensions to organize via filterCategoryFiles(). */
    void testFilterCategoryFilesByExtensionSelection();

    /** @brief Verifies extension selection combined with name, size tier, year range, and resolution. */
    void testFilterCategoryFilesCombinedCriteria();

    /** @brief Verifies end-to-end Inventory -> Extension Choice -> Organize Plan scoping. */
    void testPlanOrganizationForChosenExtensions();

private:
    /**
     * @brief Creates a fresh disposable subdirectory inside the fake HOME sandbox.
     * @param name Subdirectory name under fake HOME.
     * @return Absolute path to the created directory.
     */
    QString makeSandboxDir(const QString &name) const;

    QByteArray m_originalHome;
    bool m_hadOriginalHome = false;
    std::unique_ptr<QTemporaryDir> m_fakeHome;
};

void TestFolderStudioEngine::initTestCase()
{
    m_hadOriginalHome = qEnvironmentVariableIsSet("HOME");
    m_originalHome = qgetenv("HOME");

    m_fakeHome = std::make_unique<QTemporaryDir>();
    QVERIFY2(m_fakeHome->isValid(), "Failed to create temporary fake HOME directory");

    // Redirect HOME into the disposable QTemporaryDir so isAllowedStudioFolder()
    // accepts test subdirectories while still rejecting host system paths like /etc.
    QVERIFY(qputenv("HOME", m_fakeHome->path().toUtf8()));
    QCOMPARE(QDir::homePath(), m_fakeHome->path());
}

void TestFolderStudioEngine::cleanupTestCase()
{
    if (m_hadOriginalHome) {
        qputenv("HOME", m_originalHome);
    } else {
        qunsetenv("HOME");
    }
    m_fakeHome.reset();
}

QString TestFolderStudioEngine::makeSandboxDir(const QString &name) const
{
    const QString path = m_fakeHome->path() + QLatin1Char('/') + name;
    QDir().mkpath(path);
    return path;
}

void TestFolderStudioEngine::testIsAllowedStudioFolder()
{
    QString reason;

    // Empty / whitespace paths must be rejected with a diagnostic reason.
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(QString(), &reason));
    QVERIFY(!reason.isEmpty());
    reason.clear();
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(QStringLiteral("   "), &reason));
    QVERIFY(!reason.isEmpty());

    // Host OS system directories outside HOME must be rejected.
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(QStringLiteral("/"), &reason));
    QVERIFY(!reason.isEmpty());
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(QStringLiteral("/etc"), &reason));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(QStringLiteral("/usr"), &reason));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(QStringLiteral("/var"), &reason));

    // Normal user folders inside HOME (existing and not-yet-created descendants) must be allowed.
    const QString userDir = makeSandboxDir(QStringLiteral("UserPhotos"));
    QVERIFY(FolderStudioEngine::isAllowedStudioFolder(userDir, &reason));
    QVERIFY(FolderStudioEngine::isAllowedStudioFolder(userDir + QStringLiteral("/NewAlbum_2025"), &reason));

    // Hidden dot-directories inside HOME must be blocked.
    const QString hiddenCfg = makeSandboxDir(QStringLiteral(".config/bubezview"));
    reason.clear();
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(hiddenCfg, &reason));
    QVERIFY(!reason.isEmpty());

    const QString nestedHidden = makeSandboxDir(QStringLiteral("Docs/.secret"));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(nestedHidden, &reason));

    // Strict Windows system folders must be blocked anywhere inside user roots.
    const QString winProgramFiles = makeSandboxDir(QStringLiteral("Program Files"));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(winProgramFiles, &reason));
    const QString winRecycle = makeSandboxDir(QStringLiteral("$Recycle.Bin"));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(winRecycle, &reason));

    // Contextual "Windows" folder: blocked when parent looks like a Windows OS root,
    // allowed when it is a regular user folder (e.g. architecture photos named "Windows").
    const QString normalWindowsDir = makeSandboxDir(QStringLiteral("Architecture/Windows"));
    QVERIFY(FolderStudioEngine::isAllowedStudioFolder(normalWindowsDir));

    const QString winRoot = makeSandboxDir(QStringLiteral("MountedWinDrive"));
    QDir().mkpath(winRoot + QStringLiteral("/Windows"));
    QDir().mkpath(winRoot + QStringLiteral("/Users"));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(winRoot + QStringLiteral("/Windows"), &reason));

    // Contextual Linux OS root: "etc" inside a mounted Linux root is blocked,
    // while a normal user folder named "etc" is allowed.
    const QString normalEtc = makeSandboxDir(QStringLiteral("Notes/etc"));
    QVERIFY(FolderStudioEngine::isAllowedStudioFolder(normalEtc));

    const QString linuxRoot = makeSandboxDir(QStringLiteral("MountedLinuxDrive"));
    QDir().mkpath(linuxRoot + QStringLiteral("/etc"));
    QDir().mkpath(linuxRoot + QStringLiteral("/usr"));
    QDir().mkpath(linuxRoot + QStringLiteral("/bin"));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(linuxRoot + QStringLiteral("/etc"), &reason));
    QVERIFY(!FolderStudioEngine::isAllowedStudioFolder(linuxRoot + QStringLiteral("/usr"), &reason));
}

void TestFolderStudioEngine::testCollectCategorizedAllMacroCategories()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_all_categories"));

    // Images (including mixed-case extensions)
    QVERIFY(writeFixtureFile(root + QStringLiteral("/photo_01.JPG")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/diagram.png")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/shot.webp")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/raw_frame.dng")));

    // Documents (PDF, Office, and plain text/data)
    QVERIFY(writeFixtureFile(root + QStringLiteral("/invoice.pdf")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/report.docx")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/budget.xlsx")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/notes.txt")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/table.csv")));

    // Audio
    QVERIFY(writeFixtureFile(root + QStringLiteral("/track01.mp3")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/master.FLAC")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/voice.opus")));

    // Video
    QVERIFY(writeFixtureFile(root + QStringLiteral("/clip.mp4")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/movie.mkv")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/camera.MOV")));

    // Archives
    QVERIFY(writeFixtureFile(root + QStringLiteral("/backup.zip")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/bundle.7z")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/release.tar.gz")));

    // Other (genuine user files that do not belong to the 5 primary categories)
    QVERIFY(writeFixtureFile(root + QStringLiteral("/distro.iso")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/BubezView.AppImage")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/vector_logo.svg")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/main.cpp")));

    std::atomic<bool> cancel{false};
    const QHash<int, QStringList> grouped =
        FolderStudioEngine::collectCategorizedUserFiles(root, false, cancel);

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Images),
             (QStringList{QStringLiteral("diagram.png"), QStringLiteral("photo_01.JPG"),
                          QStringLiteral("raw_frame.dng"), QStringLiteral("shot.webp")}));

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Documents),
             (QStringList{QStringLiteral("budget.xlsx"), QStringLiteral("invoice.pdf"),
                          QStringLiteral("notes.txt"), QStringLiteral("report.docx"),
                          QStringLiteral("table.csv")}));

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Audio),
             (QStringList{QStringLiteral("master.FLAC"), QStringLiteral("track01.mp3"),
                          QStringLiteral("voice.opus")}));

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Video),
             (QStringList{QStringLiteral("camera.MOV"), QStringLiteral("clip.mp4"),
                          QStringLiteral("movie.mkv")}));

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Archives),
             (QStringList{QStringLiteral("backup.zip"), QStringLiteral("bundle.7z"),
                          QStringLiteral("release.tar.gz")}));

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Other),
             (QStringList{QStringLiteral("BubezView.AppImage"), QStringLiteral("distro.iso"),
                          QStringLiteral("main.cpp"), QStringLiteral("vector_logo.svg")}));
}

void TestFolderStudioEngine::testCollectCategorizedExtensionlessMagicBytes()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_magic_bytes"));

    // Extensionless files whose real type must be inferred from magic bytes
    QVERIFY(writeFixtureFile(root + QStringLiteral("/recovered_image"), minimalPngBytes()));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/recovered_pdf"),
                             QByteArrayLiteral("%PDF-1.4\n1 0 obj\n<<>>\nendobj\n%%EOF\n")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/recovered_zip"), minimalZipBytes()));

    // Extensionless arbitrary data should fall back to Other (not dropped)
    QVERIFY(writeFixtureFile(root + QStringLiteral("/mystery_blob"),
                             QByteArrayLiteral("PLAIN_CUSTOM_PAYLOAD_12345")));

    std::atomic<bool> cancel{false};
    const QHash<int, QStringList> grouped =
        FolderStudioEngine::collectCategorizedUserFiles(root, false, cancel);

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Images),
             (QStringList{QStringLiteral("recovered_image")}));
    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Documents),
             (QStringList{QStringLiteral("recovered_pdf")}));
    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Archives),
             (QStringList{QStringLiteral("recovered_zip")}));
    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Other),
             (QStringList{QStringLiteral("mystery_blob")}));
}

void TestFolderStudioEngine::testCollectCategorizedExcludesHiddenAndOsJunk()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_junk_filter"));

    // Valid user file
    QVERIFY(writeFixtureFile(root + QStringLiteral("/valid_photo.jpg")));

    // Hidden dotfiles must be skipped at traversal time
    QVERIFY(writeFixtureFile(root + QStringLiteral("/.hidden_photo.jpg")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/.DS_Store")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/.gitignore")));

    // OS thumbnail/metadata and partial-download junk must be excluded from all buckets
    QVERIFY(writeFixtureFile(root + QStringLiteral("/Thumbs.db")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/desktop.ini")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/cache.tmp")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/download.part")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/archive.crdownload")));

    std::atomic<bool> cancel{false};
    const QHash<int, QStringList> grouped =
        FolderStudioEngine::collectCategorizedUserFiles(root, false, cancel);

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Images),
             (QStringList{QStringLiteral("valid_photo.jpg")}));
    QVERIFY(bucketNames(grouped, RenameCategoryFilter::Other).isEmpty());

    int totalFiles = 0;
    for (auto it = grouped.constBegin(); it != grouped.constEnd(); ++it) {
        totalFiles += it.value().size();
    }
    QCOMPARE(totalFiles, 1);
}

void TestFolderStudioEngine::testCollectCategorizedRecursiveVsNonRecursive()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_recursive"));

    QVERIFY(writeFixtureFile(root + QStringLiteral("/root_pic.jpg")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/SubA/sub_pic.png")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/SubA/DeepB/deep_doc.pdf")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/SubB/song.mp3")));

    std::atomic<bool> cancel{false};

    // Non-recursive (default Page 0 state when "Include subfolders" is unchecked)
    const QHash<int, QStringList> shallow =
        FolderStudioEngine::collectCategorizedUserFiles(root, false, cancel);
    QCOMPARE(bucketNames(shallow, RenameCategoryFilter::Images),
             (QStringList{QStringLiteral("root_pic.jpg")}));
    QVERIFY(bucketNames(shallow, RenameCategoryFilter::Documents).isEmpty());
    QVERIFY(bucketNames(shallow, RenameCategoryFilter::Audio).isEmpty());

    // Recursive (when "Include subfolders" checkbox is checked on Page 0)
    const QHash<int, QStringList> deep =
        FolderStudioEngine::collectCategorizedUserFiles(root, true, cancel);
    QCOMPARE(bucketNames(deep, RenameCategoryFilter::Images),
             (QStringList{QStringLiteral("root_pic.jpg"), QStringLiteral("sub_pic.png")}));
    QCOMPARE(bucketNames(deep, RenameCategoryFilter::Documents),
             (QStringList{QStringLiteral("deep_doc.pdf")}));
    QCOMPARE(bucketNames(deep, RenameCategoryFilter::Audio),
             (QStringList{QStringLiteral("song.mp3")}));
}

void TestFolderStudioEngine::testCollectCategorizedPrunesProtectedDirsAndSymlinks()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_pruning"));

    // Legitimate nested user file
    QVERIFY(writeFixtureFile(root + QStringLiteral("/Trips/beach.jpg")));

    // Hidden directories must be pruned
    QVERIFY(writeFixtureFile(root + QStringLiteral("/.git/objects_pic.jpg")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/.cache/thumb.png")));

    // Build / VCS / dependency directories must be pruned
    QVERIFY(writeFixtureFile(root + QStringLiteral("/node_modules/pkg/icon.png")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/__pycache__/cached.txt")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/venv/readme.txt")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/CMakeFiles/log.txt")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/build_deb/output.pdf")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/build-release/output.zip")));

    // Windows system subdirectories must be pruned
    QVERIFY(writeFixtureFile(root + QStringLiteral("/ProgramData/sys.pdf")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/$Recycle.Bin/deleted.jpg")));

    // Symlinked file and symlinked directory must NOT be followed
    const QString externalDir = makeSandboxDir(QStringLiteral("page0_symlink_target"));
    QVERIFY(writeFixtureFile(externalDir + QStringLiteral("/outside.jpg")));
    QVERIFY(QFile::link(externalDir + QStringLiteral("/outside.jpg"),
                        root + QStringLiteral("/linked_file.jpg")));
    QVERIFY(QFile::link(externalDir, root + QStringLiteral("/linked_dir")));

    std::atomic<bool> cancel{false};
    const QHash<int, QStringList> grouped =
        FolderStudioEngine::collectCategorizedUserFiles(root, true, cancel);

    QCOMPARE(bucketNames(grouped, RenameCategoryFilter::Images),
             (QStringList{QStringLiteral("beach.jpg")}));
    QVERIFY(bucketNames(grouped, RenameCategoryFilter::Documents).isEmpty());
    QVERIFY(bucketNames(grouped, RenameCategoryFilter::Archives).isEmpty());
}

void TestFolderStudioEngine::testCollectCategorizedCancellation()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_cancel"));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/a.jpg")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/b.pdf")));

    std::atomic<bool> cancel{true};
    const QHash<int, QStringList> grouped =
        FolderStudioEngine::collectCategorizedUserFiles(root, true, cancel);

    QVERIFY(grouped.isEmpty());
}

void TestFolderStudioEngine::testCollectCategorizedEmptyAndBlockedFolders()
{
    std::atomic<bool> cancel{false};

    // Empty directory -> empty map (Page 0 displays "No files found")
    const QString emptyDir = makeSandboxDir(QStringLiteral("page0_empty"));
    QVERIFY(FolderStudioEngine::collectCategorizedUserFiles(emptyDir, true, cancel).isEmpty());

    // Non-existent directory -> empty map without errors
    const QString missingDir = m_fakeHome->path() + QStringLiteral("/does_not_exist_xyz");
    QVERIFY(FolderStudioEngine::collectCategorizedUserFiles(missingDir, true, cancel).isEmpty());

    // Blocked host system directory (/etc) -> empty map
    QVERIFY(FolderStudioEngine::collectCategorizedUserFiles(QStringLiteral("/etc"), false, cancel).isEmpty());

    // Blocked hidden directory inside HOME -> empty map even if it contains files
    const QString hiddenDir = makeSandboxDir(QStringLiteral(".local/share/app"));
    QVERIFY(writeFixtureFile(hiddenDir + QStringLiteral("/secret.pdf")));
    QVERIFY(FolderStudioEngine::collectCategorizedUserFiles(hiddenDir, true, cancel).isEmpty());
}

void TestFolderStudioEngine::testPage0FormattingAndExtensionHelpers()
{
    // formatBytes() powers the macro-category tile size summaries on Page 0
    QCOMPARE(FolderStudioEngine::formatBytes(0), QStringLiteral("0 B"));
    QCOMPARE(FolderStudioEngine::formatBytes(512), QStringLiteral("512 B"));
    QCOMPARE(FolderStudioEngine::formatBytes(1023), QStringLiteral("1023 B"));
    QCOMPARE(FolderStudioEngine::formatBytes(1024), QStringLiteral("1.0 KB"));
    QCOMPARE(FolderStudioEngine::formatBytes(1536), QStringLiteral("1.5 KB"));
    QCOMPARE(FolderStudioEngine::formatBytes(1024LL * 1024), QStringLiteral("1.0 MB"));
    QCOMPARE(FolderStudioEngine::formatBytes(1024LL * 1024 * 1024), QStringLiteral("1.00 GB"));
    QCOMPARE(FolderStudioEngine::formatBytes(2560LL * 1024 * 1024), QStringLiteral("2.50 GB"));

    // isAudioExtension() / isVideoExtension() case-insensitivity and disjointness
    QVERIFY(FolderStudioEngine::isAudioExtension(QStringLiteral("mp3")));
    QVERIFY(FolderStudioEngine::isAudioExtension(QStringLiteral("FLAC")));
    QVERIFY(FolderStudioEngine::isAudioExtension(QStringLiteral("Opus")));
    QVERIFY(!FolderStudioEngine::isAudioExtension(QStringLiteral("mp4")));
    QVERIFY(!FolderStudioEngine::isAudioExtension(QStringLiteral("jpg")));
    QVERIFY(!FolderStudioEngine::isAudioExtension(QString()));

    QVERIFY(FolderStudioEngine::isVideoExtension(QStringLiteral("mp4")));
    QVERIFY(FolderStudioEngine::isVideoExtension(QStringLiteral("MKV")));
    QVERIFY(FolderStudioEngine::isVideoExtension(QStringLiteral("WebM")));
    QVERIFY(!FolderStudioEngine::isVideoExtension(QStringLiteral("mp3")));
    QVERIFY(!FolderStudioEngine::isVideoExtension(QStringLiteral("pdf")));
    QVERIFY(!FolderStudioEngine::isVideoExtension(QString()));
}

void TestFolderStudioEngine::testExtractCategoryMetadataExtensionsAndYears()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_ext_metadata"));

    const QString fJpgUpper = root + QStringLiteral("/IMG_01.JPG");
    const QString fJpgLower = root + QStringLiteral("/img_02.jpg");
    const QString fPngMixed = root + QStringLiteral("/chart.Png");
    const QString fWebp     = root + QStringLiteral("/banner.webp");
    const QString fNoExt    = root + QStringLiteral("/raw_png_no_ext");

    QVERIFY(writeFixtureFile(fJpgUpper));
    QVERIFY(writeFixtureFile(fJpgLower));
    QVERIFY(writeFixtureFile(fPngMixed));
    QVERIFY(writeFixtureFile(fWebp));
    QVERIFY(writeFixtureFile(fNoExt, minimalPngBytes()));

    QVERIFY(setFileModifiedDate(fJpgUpper, 2022, 6, 15));
    QVERIFY(setFileModifiedDate(fJpgLower, 2024, 3, 10));
    QVERIFY(setFileModifiedDate(fPngMixed, 2024, 8, 20));
    QVERIFY(setFileModifiedDate(fWebp, 2023, 1, 5));
    QVERIFY(setFileModifiedDate(fNoExt, 2024, 11, 1));

    const QStringList imageFiles = {fJpgUpper, fJpgLower, fPngMixed, fWebp, fNoExt};
    std::atomic<bool> cancel{false};

    // Unique sorted lowercase extensions (deduplicating .JPG/.jpg, ignoring extensionless)
    const CategoryFilterMetadata meta =
        FolderStudioEngine::extractCategoryMetadata(imageFiles, RenameCategoryFilter::Images, cancel);
    QCOMPARE(meta.extensions,
             (QStringList{QStringLiteral("jpg"), QStringLiteral("png"), QStringLiteral("webp")}));
    QCOMPARE(meta.years,
             (QStringList{QStringLiteral("2022"), QStringLiteral("2023"), QStringLiteral("2024")}));

    // Empty input and cancelled calls must return empty metadata cleanly
    const CategoryFilterMetadata emptyMeta =
        FolderStudioEngine::extractCategoryMetadata({}, RenameCategoryFilter::Images, cancel);
    QVERIFY(emptyMeta.extensions.isEmpty());
    QVERIFY(emptyMeta.years.isEmpty());

    std::atomic<bool> cancelled{true};
    const CategoryFilterMetadata cancelledMeta =
        FolderStudioEngine::extractCategoryMetadata(imageFiles, RenameCategoryFilter::Images, cancelled);
    QVERIFY(cancelledMeta.extensions.isEmpty());
    QVERIFY(cancelledMeta.years.isEmpty());
}

void TestFolderStudioEngine::testFilterCategoryFilesByExtensionSelection()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_ext_filter"));

    const QString fPdf  = root + QStringLiteral("/contract.pdf");
    const QString fDocx = root + QStringLiteral("/letter.DOCX");
    const QString fTxt1 = root + QStringLiteral("/notes.txt");
    const QString fTxt2 = root + QStringLiteral("/todo.TXT");
    const QString fCsv  = root + QStringLiteral("/expenses.csv");

    QVERIFY(writeFixtureFile(fPdf));
    QVERIFY(writeFixtureFile(fDocx));
    QVERIFY(writeFixtureFile(fTxt1));
    QVERIFY(writeFixtureFile(fTxt2));
    QVERIFY(writeFixtureFile(fCsv));

    const QStringList docFiles = {fPdf, fDocx, fTxt1, fTxt2, fCsv};
    std::atomic<bool> cancel{false};

    // Empty extension criteria = "All extensions" (preserves input order)
    WizardFilterCriteria allCriteria;
    QCOMPARE(FolderStudioEngine::filterCategoryFiles(docFiles, RenameCategoryFilter::Documents, allCriteria, cancel),
             docFiles);

    // Exact lowercase extension selection
    WizardFilterCriteria pdfOnly;
    pdfOnly.extension = QStringLiteral("pdf");
    QCOMPARE(sortedFileNames(FolderStudioEngine::filterCategoryFiles(
                 docFiles, RenameCategoryFilter::Documents, pdfOnly, cancel)),
             (QStringList{QStringLiteral("contract.pdf")}));

    // Case-insensitive and whitespace-trimmed extension selection
    WizardFilterCriteria txtMixed;
    txtMixed.extension = QStringLiteral("  TxT ");
    QCOMPARE(sortedFileNames(FolderStudioEngine::filterCategoryFiles(
                 docFiles, RenameCategoryFilter::Documents, txtMixed, cancel)),
             (QStringList{QStringLiteral("notes.txt"), QStringLiteral("todo.TXT")}));

    WizardFilterCriteria docxLower;
    docxLower.extension = QStringLiteral("docx");
    QCOMPARE(sortedFileNames(FolderStudioEngine::filterCategoryFiles(
                 docFiles, RenameCategoryFilter::Documents, docxLower, cancel)),
             (QStringList{QStringLiteral("letter.DOCX")}));

    // Selecting an extension absent from the folder yields an empty list
    WizardFilterCriteria absentExt;
    absentExt.extension = QStringLiteral("odt");
    QVERIFY(FolderStudioEngine::filterCategoryFiles(
                docFiles, RenameCategoryFilter::Documents, absentExt, cancel).isEmpty());

    // Cancellation aborts filtering immediately
    std::atomic<bool> cancelled{true};
    QVERIFY(FolderStudioEngine::filterCategoryFiles(
                docFiles, RenameCategoryFilter::Documents, pdfOnly, cancelled).isEmpty());
}

void TestFolderStudioEngine::testFilterCategoryFilesCombinedCriteria()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_ext_combined"));

    // Small (< 1 MP, < 500 KB) PNG from 2022
    const QString imgSmallOld = root + QStringLiteral("/vacation_thumb.png");
    QVERIFY(writePngImage(imgSmallOld, 200, 200));
    QVERIFY(setFileModifiedDate(imgSmallOld, 2022, 7, 10));

    // HD (1..4 MP) PNG from 2024
    const QString imgHdNew = root + QStringLiteral("/vacation_hd.png");
    QVERIFY(writePngImage(imgHdNew, 1600, 1200)); // 1.92 MP
    QVERIFY(setFileModifiedDate(imgHdNew, 2024, 7, 12));

    // Medium-size (600 KB) binary-padded JPG from 2024 (same name prefix, different extension)
    const QString imgMedJpg = root + QStringLiteral("/vacation_medium.jpg");
    QVERIFY(writeFixtureFile(imgMedJpg, QByteArray(600 * 1024, 'A')));
    QVERIFY(setFileModifiedDate(imgMedJpg, 2024, 7, 15));

    // Unrelated PNG from 2024
    const QString imgOtherName = root + QStringLiteral("/receipt_scan.png");
    QVERIFY(writePngImage(imgOtherName, 1600, 1200));
    QVERIFY(setFileModifiedDate(imgOtherName, 2024, 9, 1));

    const QStringList allImgs = {imgSmallOld, imgHdNew, imgMedJpg, imgOtherName};
    std::atomic<bool> cancel{false};

    // Combine extension ("png") + nameContains ("vacation") + year range (2023..2024) + resolutionTier (HD 1-4 MP)
    WizardFilterCriteria cPngHd;
    cPngHd.extension = QStringLiteral("png");
    cPngHd.nameContains = QStringLiteral("VACATION");
    cPngHd.yearFrom = 2023;
    cPngHd.yearTo = 2024;
    cPngHd.resolutionTier = 2; // HD / Full HD (1-4 MP)

    QCOMPARE(sortedFileNames(FolderStudioEngine::filterCategoryFiles(
                 allImgs, RenameCategoryFilter::Images, cPngHd, cancel)),
             (QStringList{QStringLiteral("vacation_hd.png")}));

    // Combine extension ("jpg") + fileSizeTier = 2 (Medium: 500 KB - 5 MB)
    WizardFilterCriteria cJpgMed;
    cJpgMed.extension = QStringLiteral("jpg");
    cJpgMed.fileSizeTier = 2;

    QCOMPARE(sortedFileNames(FolderStudioEngine::filterCategoryFiles(
                 allImgs, RenameCategoryFilter::Images, cJpgMed, cancel)),
             (QStringList{QStringLiteral("vacation_medium.jpg")}));

    // Same fileSizeTier = 1 (Light: < 500 KB) on "jpg" must exclude the 600 KB file
    WizardFilterCriteria cJpgLight;
    cJpgLight.extension = QStringLiteral("jpg");
    cJpgLight.fileSizeTier = 1;
    QVERIFY(FolderStudioEngine::filterCategoryFiles(
                allImgs, RenameCategoryFilter::Images, cJpgLight, cancel).isEmpty());
}

void TestFolderStudioEngine::testPlanOrganizationForChosenExtensions()
{
    const QString root = makeSandboxDir(QStringLiteral("page0_ext_plan"));

    QVERIFY(writeFixtureFile(root + QStringLiteral("/sunset.jpg")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/portrait.JPG")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/icon.png")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/diagram.webp")));
    QVERIFY(writeFixtureFile(root + QStringLiteral("/report.pdf")));

    std::atomic<bool> cancel{false};

    // 1. Page 0 inventory scan
    const QHash<int, QStringList> grouped =
        FolderStudioEngine::collectCategorizedUserFiles(root, false, cancel);
    const QStringList imageFiles = grouped.value(static_cast<int>(RenameCategoryFilter::Images));
    QCOMPARE(imageFiles.size(), 4);

    // 2. Discover available extensions inside Images
    const CategoryFilterMetadata meta =
        FolderStudioEngine::extractCategoryMetadata(imageFiles, RenameCategoryFilter::Images, cancel);
    QCOMPARE(meta.extensions,
             (QStringList{QStringLiteral("jpg"), QStringLiteral("png"), QStringLiteral("webp")}));

    // 3. User chooses ONLY "jpg" to organize
    WizardFilterCriteria chosenExt;
    chosenExt.extension = QStringLiteral("jpg");
    const QStringList selectedFiles =
        FolderStudioEngine::filterCategoryFiles(imageFiles, RenameCategoryFilter::Images, chosenExt, cancel);
    QCOMPARE(sortedFileNames(selectedFiles),
             (QStringList{QStringLiteral("portrait.JPG"), QStringLiteral("sunset.jpg")}));

    // 4a. Dry-run organization by extension: only the chosen JPGs are planned into JPG/
    OrganizeOptions byExtOpts;
    byExtOpts.mode = OrganizeMode::ByExtension;
    byExtOpts.categoryFilter = RenameCategoryFilter::Images;
    const QList<MovePlanItem> byExtPlan =
        FolderStudioEngine::planOrganizationForFiles(root, selectedFiles, byExtOpts, cancel);

    QCOMPARE(byExtPlan.size(), 2);
    QStringList plannedDestRel;
    for (const MovePlanItem &item : byExtPlan) {
        plannedDestRel.append(QDir(root).relativeFilePath(item.destPath));
    }
    plannedDestRel.sort();
    QCOMPARE(plannedDestRel,
             (QStringList{QStringLiteral("JPG/portrait.JPG"), QStringLiteral("JPG/sunset.jpg")}));

    // 4b. Dry-run organization into a custom folder: unselected PNG/WebP/PDF remain untouched
    OrganizeOptions customOpts;
    customOpts.mode = OrganizeMode::CustomFolder;
    customOpts.customFolderName = QStringLiteral("Selected_JPGs");
    customOpts.categoryFilter = RenameCategoryFilter::Images;
    const QList<MovePlanItem> customPlan =
        FolderStudioEngine::planOrganizationForFiles(root, selectedFiles, customOpts, cancel);

    QCOMPARE(customPlan.size(), 2);
    QStringList customDestRel;
    for (const MovePlanItem &item : customPlan) {
        customDestRel.append(QDir(root).relativeFilePath(item.destPath));
    }
    customDestRel.sort();
    QCOMPARE(customDestRel,
             (QStringList{QStringLiteral("Selected_JPGs/portrait.JPG"),
                          QStringLiteral("Selected_JPGs/sunset.jpg")}));
}

QTEST_MAIN(TestFolderStudioEngine)
#include "test_folder_studio_engine.moc"
