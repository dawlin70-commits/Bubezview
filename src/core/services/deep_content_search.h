/**
 * @file deep_content_search.h
 * @brief Shared deep-content file matcher used by both FolderViewer and FolderOrganizeWizard.
 *
 * Inspects text/code files, PDF metadata and initial pages (Poppler), compressed archive
 * entry listings (libarchive), and photo EXIF/XMP metadata (including city, landmark,
 * description, author, camera, and GPS coordinates) without duplicating parsing logic.
 */

#pragma once

#include "core/services/plugin_manager.h"
#include "core/services/exif_parser.h"

#include <QFile>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <memory>

#ifdef HAVE_POPPLER_QT6
#include <poppler/qt6/poppler-qt6.h>
#endif

#ifdef HAVE_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

namespace BubezDeepSearch {

/**
 * @brief Extracts a lowercase searchable text blob from the deep content/metadata of @p path.
 * @param path Absolute file path on disk.
 * @param cat Categorized file type (Text, Pdf, Archive, Image).
 * @return Lowercase searchable text corpus (empty if unsupported or unreadable).
 */
inline QString extractDeepSearchCorpus(const QString &path, FileCategory cat)
{
    if (cat == FileCategory::Text) {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            return QString::fromUtf8(f.read(128 * 1024)).toLower();
        }
        return {};
    }

#ifdef HAVE_POPPLER_QT6
    if (cat == FileCategory::Pdf) {
        std::unique_ptr<Poppler::Document> doc = Poppler::Document::load(path);
        if (doc && !doc->isLocked()) {
            QString corpus = (doc->info(QStringLiteral("Title")) + QLatin1Char(' ')
                            + doc->info(QStringLiteral("Author")) + QLatin1Char(' ')
                            + doc->info(QStringLiteral("Subject"))).toLower();
            const int maxPages = qMin(2, doc->numPages());
            for (int p = 0; p < maxPages; ++p) {
                std::unique_ptr<Poppler::Page> page(doc->page(p));
                if (page) {
                    corpus.append(QLatin1Char(' '));
                    corpus.append(page->text(QRectF()).toLower());
                }
            }
            return corpus;
        }
        return {};
    }
#endif

#ifdef HAVE_LIBARCHIVE
    if (cat == FileCategory::Archive) {
        struct archive *a = archive_read_new();
        archive_read_support_filter_all(a);
        archive_read_support_format_all(a);
        QString corpus;
        if (archive_read_open_filename(a, QFile::encodeName(path).constData(), 16384) == ARCHIVE_OK) {
            struct archive_entry *entry = nullptr;
            int inspected = 0;
            while (inspected < 400 && archive_read_next_header(a, &entry) == ARCHIVE_OK) {
                ++inspected;
                const char *ep = archive_entry_pathname(entry);
                if (ep) {
                    corpus.append(QString::fromUtf8(ep).toLower());
                    corpus.append(QLatin1Char('\n'));
                }
                archive_read_data_skip(a);
            }
        }
        archive_read_close(a);
        archive_read_free(a);
        return corpus;
    }
#endif

    if (cat == FileCategory::Image) {
        const ExifData exif = ExifParser::parseFile(path);
        if (exif.hasExif || !exif.city.isEmpty() || !exif.location.isEmpty() || !exif.description.isEmpty() || !exif.author.isEmpty()) {
            return (exif.make + QLatin1Char(' ')
                  + exif.model + QLatin1Char(' ')
                  + exif.lensModel + QLatin1Char(' ')
                  + exif.software + QLatin1Char(' ')
                  + exif.dateTimeOriginal + QLatin1Char(' ')
                  + exif.fNumber + QLatin1Char(' ')
                  + (exif.isoSpeed > 0 ? QStringLiteral("iso %1").arg(exif.isoSpeed) : QString())
                  + QLatin1Char(' ')
                  + (exif.gps.hasGps ? exif.gps.formattedDecimal() : QString())
                  + QLatin1Char(' ')
                  + exif.city + QLatin1Char(' ')
                  + exif.country + QLatin1Char(' ')
                  + exif.location + QLatin1Char(' ')
                  + exif.description + QLatin1Char(' ')
                  + exif.author).toLower();
        }
    }

    return {};
}

/**
 * @brief Checks if a single lowercase substring matches the deep content/metadata of @p path.
 * @param path Absolute file path on disk.
 * @param cat Categorized file type.
 * @param needleLower Lowercase substring to search for.
 * @return True if @p needleLower is found in the extracted corpus.
 */
inline bool deepContentMatchesFile(const QString &path, FileCategory cat, const QString &needleLower)
{
    if (needleLower.isEmpty()) return false;
    const QString corpus = extractDeepSearchCorpus(path, cat);
    return !corpus.isEmpty() && corpus.contains(needleLower);
}

/**
 * @brief Checks whether a combined in-memory + deep-content corpus satisfies multi-word include/exclude terms.
 * @param baseCorpusLower Already-known lowercase metadata/filename string.
 * @param path Absolute file path on disk.
 * @param cat Categorized file type.
 * @param includeTerms Lowercase positive terms (all must match across baseCorpusLower or deep corpus).
 * @param excludeTerms Lowercase negative terms (none may appear in baseCorpusLower or deep corpus).
 * @return True if all @p includeTerms match and no @p excludeTerms match.
 */
inline bool matchesMultiTermDeep(const QString &baseCorpusLower,
                                 const QString &path,
                                 FileCategory cat,
                                 const QStringList &includeTerms,
                                 const QStringList &excludeTerms)
{
    for (const QString &ex : excludeTerms) {
        if (baseCorpusLower.contains(ex)) return false;
    }
    const QString deepCorpus = extractDeepSearchCorpus(path, cat);
    if (deepCorpus.isEmpty()) {
        for (const QString &inc : includeTerms) {
            if (!baseCorpusLower.contains(inc)) return false;
        }
        return true;
    }
    for (const QString &ex : excludeTerms) {
        if (deepCorpus.contains(ex)) return false;
    }
    for (const QString &inc : includeTerms) {
        if (!baseCorpusLower.contains(inc) && !deepCorpus.contains(inc)) {
            return false;
        }
    }
    return true;
}

} // namespace BubezDeepSearch
