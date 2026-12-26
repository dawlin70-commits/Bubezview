/**
 * @file audio_tag_dialog_organize.cpp
 * @brief Album folder/file naming patterns, live previews, health badges, Title Case & batch save for AudioTagDialog.
 */

#include "audio_tag_dialog.h"
#include "core/audio/audio_album_auditor.h"
#include "theme_manager.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHash>
#include <QPainter>
#include <QProgressDialog>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSemaphore>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <algorithm>

namespace {
constexpr int kFolderArtistSubdirIdx = 2;
constexpr int kFolderCustomTemplateIdx = 6;

/**
 * @brief Updates audio filename references inside any existing .m3u / .m3u8 playlists
 *        located in dirPath after tracks are renamed, preserving comments and line endings.
 * @param dirPath Directory containing the renamed audio tracks and optional playlists.
 * @param renamedFiles Map of lowercase old filename -> new filename.
 * @return Number of playlist files modified on disk.
 */
int updatePlaylistsInDirectory(const QString &dirPath, const QHash<QString, QString> &renamedFiles)
{
    if (dirPath.isEmpty() || renamedFiles.isEmpty()) return 0;
    const QDir dir(dirPath);
    const QFileInfoList playlists = dir.entryInfoList(
        {QStringLiteral("*.m3u"), QStringLiteral("*.m3u8")},
        QDir::Files | QDir::NoDotAndDotDot);
    int updatedCount = 0;

    for (const QFileInfo &pfi : playlists) {
        QFile f(pfi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray raw = f.readAll();
        f.close();

        const QString content = QString::fromUtf8(raw);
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
            const auto it = renamedFiles.constFind(base.toLower());
            if (it != renamedFiles.constEnd() && base != it.value()) {
                line = prefix + it.value();
                modified = true;
            }
        }

        if (modified) {
            QString outText = lines.join(eol);
            if (hadTrailingNewline) outText += eol;
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(outText.toUtf8());
                f.close();
                ++updatedCount;
            }
        }
    }
    return updatedCount;
}
} // namespace

bool AudioTagDialog::folderMatchesAnyPreset(const QString &folderName) const
{
    if (folderName.trimmed().isEmpty()) return false;
    for (int p = 0; p <= kFolderCustomTemplateIdx; ++p) {
        const QString cand = computePatternFolderName(p);
        if (!cand.isEmpty() && folderName.compare(cand, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

void AudioTagDialog::autoDetectFolderPattern()
{
    if (m_tracks.isEmpty()) return;
    const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();

    for (int p = 0; p <= kFolderCustomTemplateIdx; ++p) {
        const QString cand = computePatternFolderName(p);
        if (!cand.isEmpty() && curFolder.compare(cand, Qt::CaseInsensitive) == 0) {
            m_cmbFolderPattern->setCurrentIndex(p);
            if (m_customFolderContainer) m_customFolderContainer->setVisible(p == kFolderCustomTemplateIdx);
            m_txtDirectFolderName->setText(curFolder);
            m_folderManuallyEdited = false;
            setFolderActionStaged(false);
            return;
        }
    }

    // Use the user's saved default folder naming preset for future reorganizations
    QSettings settings(QStringLiteral("Bubez"), QStringLiteral("BubezView"));
    const int savedDefault = qBound(0, settings.value(QStringLiteral("audio_tag/default_folder_pattern"), 1).toInt(), kFolderCustomTemplateIdx);
    m_cmbFolderPattern->setCurrentIndex(savedDefault);
    if (m_customFolderContainer) m_customFolderContainer->setVisible(savedDefault == kFolderCustomTemplateIdx);
    const QString suggested = computePatternFolderName(savedDefault);
    m_txtDirectFolderName->setText(suggested.isEmpty() ? curFolder : suggested);
    m_folderManuallyEdited = false;
    setFolderActionStaged(false);
}

void AudioTagDialog::autoDetectFilePattern()
{
    if (m_tracks.isEmpty()) return;

    int bestPattern = m_chkCompilation->isChecked() ? 2 : 0;
    bool bestDiscPrefix = false;
    int bestMatches = -1;
    const QList<int> patterns = (m_tracks.size() == 1)
        ? QList<int>{0, 1, 2, 3, 4}
        : QList<int>{0, 1, 2, 4};

    for (bool discPref : {false, true}) {
        for (int p : patterns) {
            int matches = 0;
            for (int i = 0; i < m_tracks.size(); ++i) {
                if (QFileInfo(m_tracks[i].filePath).fileName().compare(
                        computeTargetFileName(i, p, discPref, true), Qt::CaseInsensitive) == 0) {
                    matches++;
                }
            }
            if (matches > bestMatches) {
                bestMatches = matches;
                bestPattern = p;
                bestDiscPrefix = discPref;
            }
        }
    }

    if (bestMatches >= qMax(1, m_tracks.size() / 2)) {
        m_cmbFilePattern->setCurrentIndex(bestPattern);
        m_chkPrefixDiscNumber->setChecked(bestDiscPrefix);
    } else {
        m_cmbFilePattern->setCurrentIndex(m_chkCompilation->isChecked() ? 2 : 0);
        m_chkPrefixDiscNumber->setChecked(m_hasMixedDiscs);
    }
    setFilesActionStaged(false);
}

void AudioTagDialog::syncDirectFolderNameFromPattern()
{
    if (!m_txtDirectFolderName || !m_cmbFolderPattern) return;
    const QString target = computePatternFolderName(m_cmbFolderPattern->currentIndex());
    const bool prevUpdating = m_isUpdatingUi;
    m_isUpdatingUi = true;
    m_txtDirectFolderName->setText(target.isEmpty() ? m_initialFolderName : target);
    m_isUpdatingUi = prevUpdating;
}

void AudioTagDialog::setFolderActionStaged(bool staged)
{
    m_folderActionStaged = staged;
    if (m_chkApplyFolderRename) {
        const bool prevUpdating = m_isUpdatingUi;
        m_isUpdatingUi = true;
        m_chkApplyFolderRename->setChecked(staged);
        m_isUpdatingUi = prevUpdating;
    }
}

void AudioTagDialog::setFilesActionStaged(bool staged)
{
    m_filesActionStaged = staged;
    if (m_chkApplyFileRename) {
        const bool prevUpdating = m_isUpdatingUi;
        m_isUpdatingUi = true;
        m_chkApplyFileRename->setChecked(staged);
        m_isUpdatingUi = prevUpdating;
    }
}

QString AudioTagDialog::effectiveAlbumArtist() const
{
    const QString aa = sanitizePathComponent(m_txtAlbumArtist ? m_txtAlbumArtist->text() : QString());
    if (!aa.isEmpty()) return aa;
    if (m_chkCompilation && m_chkCompilation->isChecked()) return QStringLiteral("Various Artists");
    return sanitizePathComponent(m_txtArtist ? m_txtArtist->text() : QString());
}

QString AudioTagDialog::sanitizePathComponent(const QString &raw) const
{
    QString s = raw.trimmed();
    static const QRegularExpression invalidChars(R"([<>:"/\\|?*])");
    s.remove(invalidChars);
    return s.simplified();
}

QString AudioTagDialog::expandFolderTemplate(const QString &tmpl) const
{
    QString out = tmpl;
    const QString albumArtist = effectiveAlbumArtist();
    const QString album = sanitizePathComponent(m_txtAlbum ? m_txtAlbum->text() : QString());
    const QString year = sanitizePathComponent(m_txtYear ? m_txtYear->text() : QString());
    const QString genre = sanitizePathComponent(m_txtGenre ? m_txtGenre->text() : QString());

    out.replace(QStringLiteral("{album_artist}"), albumArtist, Qt::CaseInsensitive);
    out.replace(QStringLiteral("{artist}"), albumArtist, Qt::CaseInsensitive);
    out.replace(QStringLiteral("{album}"), album, Qt::CaseInsensitive);
    out.replace(QStringLiteral("{year}"), year, Qt::CaseInsensitive);
    out.replace(QStringLiteral("{genre}"), genre, Qt::CaseInsensitive);

    out.remove(QRegularExpression(R"(\(\s*\)|\[\s*\])"));
    out.remove(QRegularExpression(R"(^[\s\-_\.]+|[\s\-_]+$)"));
    return sanitizePathComponent(out);
}

QString AudioTagDialog::computePatternFolderName(int patternIdx) const
{
    if (m_tracks.isEmpty()) return QString();
    if (patternIdx == kFolderCustomTemplateIdx) {
        return expandFolderTemplate(m_txtCustomFolderFormat ? m_txtCustomFolderFormat->text() : QString());
    }

    const QString artist = effectiveAlbumArtist();
    const QString album = sanitizePathComponent(m_txtAlbum ? m_txtAlbum->text() : QString());
    const QString year = sanitizePathComponent(m_txtYear ? m_txtYear->text() : QString());

    QString result;
    switch (patternIdx) {
    case 0:
        if (!artist.isEmpty() && !album.isEmpty()) result = QStringLiteral("%1 - %2").arg(artist, album);
        else result = !album.isEmpty() ? album : artist;
        break;
    case 1:
        if (!artist.isEmpty() && !year.isEmpty() && !album.isEmpty())
            result = QStringLiteral("%1 - (%2) %3").arg(artist, year, album);
        else if (!artist.isEmpty() && !album.isEmpty())
            result = QStringLiteral("%1 - %2").arg(artist, album);
        else
            result = !album.isEmpty() ? album : artist;
        break;
    case 2: {
        // 2-level hierarchy: Artist / Year - Album (anti-duplicate if already inside Artist folder)
        const QString leaf = (!year.isEmpty() && !album.isEmpty())
                                 ? QStringLiteral("%1 - %2").arg(year, album)
                                 : album;
        if (!artist.isEmpty() && !leaf.isEmpty()) {
            QDir parentDir = QFileInfo(m_tracks[0].filePath).dir();
            if (parentDir.cdUp() && parentDir.dirName().compare(artist, Qt::CaseInsensitive) == 0) {
                return sanitizePathComponent(leaf);
            }
            return sanitizePathComponent(artist) + QLatin1Char('/') + sanitizePathComponent(leaf);
        }
        result = !leaf.isEmpty() ? leaf : artist;
        break;
    }
    case 3:
        if (!year.isEmpty() && !album.isEmpty()) result = QStringLiteral("%1 - %2").arg(year, album);
        else result = album;
        break;
    case 4:
        result = artist;
        break;
    case 5:
        result = album;
        break;
    default:
        break;
    }
    return sanitizePathComponent(result);
}

QString AudioTagDialog::computeTargetFolderName() const
{
    if (m_txtDirectFolderName && !m_txtDirectFolderName->text().trimmed().isEmpty()) {
        const QString raw = m_txtDirectFolderName->text().trimmed();
        if (raw.contains(QLatin1Char('/'))) {
            const QStringList rawParts = raw.split(QLatin1Char('/'), Qt::SkipEmptyParts);
            QStringList cleanParts;
            for (const QString &p : rawParts) {
                const QString c = sanitizePathComponent(p);
                if (!c.isEmpty() && c != QLatin1String(".") && c != QLatin1String("..")) {
                    cleanParts << c;
                }
            }
            return cleanParts.join(QLatin1Char('/'));
        }
        return sanitizePathComponent(raw);
    }
    return computePatternFolderName(m_cmbFolderPattern ? m_cmbFolderPattern->currentIndex() : 1);
}

QString AudioTagDialog::computeTargetFileName(int trackIndex, int patternIdx, bool forceDiscPrefix, bool useOverrideDisc) const
{
    if (trackIndex < 0 || trackIndex >= m_tracks.size()) return QString();
    if (patternIdx < 0 && !useOverrideDisc && !m_tracks[trackIndex].customFileName.isEmpty()) {
        return m_tracks[trackIndex].customFileName;
    }

    const QString ext = QFileInfo(m_tracks[trackIndex].filePath).suffix();

    int trackNum = trackIndex + 1;
    if (auto *numItem = m_tableTracks->item(trackIndex, 0)) {
        bool ok = false;
        const int n = numItem->text().trimmed().toInt(&ok);
        if (ok && n > 0) trackNum = n;
    }
    QString numStr = QStringLiteral("%1").arg(trackNum, 2, 10, QChar('0'));

    const bool prefixDisc = useOverrideDisc ? forceDiscPrefix : (m_chkPrefixDiscNumber && m_chkPrefixDiscNumber->isChecked());
    if (prefixDisc) {
        // Extract leading disc number BEFORE sanitizePathComponent (which strips '/' from "1/3" -> "13"!)
        QString discRaw = m_txtDisc ? m_txtDisc->text().trimmed() : QString();
        if (discRaw.isEmpty()) discRaw = m_tracks[trackIndex].metadata.discNumber.trimmed();
        if (discRaw.contains(QLatin1Char('/'))) discRaw = discRaw.section(QLatin1Char('/'), 0, 0).trimmed();
        bool discOk = false;
        const int discNum = discRaw.toInt(&discOk);
        const QString discPrefix = (discOk && discNum > 0) ? QString::number(discNum) : QStringLiteral("1");
        numStr = QStringLiteral("%1-%2").arg(discPrefix, numStr);
    }

    QString title;
    if (auto *titleItem = m_tableTracks->item(trackIndex, 1)) {
        title = sanitizePathComponent(titleItem->text());
    }
    if (title.isEmpty()) {
        // Fall back to cleaned filename stem when the track has no Title tag yet
        static const QRegularExpression reLeadingNum(
            R"(^\s*(?:\[\d{1,2}(?:-\d{1,2})?\]|\d{1,2}(?:-\d{1,2})?(?!\.\d{3}))\s*(?:[\.\-_]\s*|\s+))");
        QString stem = QFileInfo(m_tracks[trackIndex].filePath).completeBaseName();
        stem.remove(reLeadingNum);
        title = sanitizePathComponent(stem);
    }
    if (title.isEmpty()) title = QStringLiteral("Track %1").arg(numStr);

    QString artist;
    if (auto *artItem = m_tableTracks->item(trackIndex, 2)) {
        artist = sanitizePathComponent(artItem->text());
    }
    if (artist.isEmpty()) artist = effectiveAlbumArtist();

    const int pattern = (patternIdx >= 0) ? patternIdx : (m_cmbFilePattern ? m_cmbFilePattern->currentIndex() : 0);
    QString baseName;
    switch (pattern) {
    case 0: baseName = QStringLiteral("%1 - %2").arg(numStr, title); break;
    case 1: baseName = QStringLiteral("%1. %2").arg(numStr, title); break;
    case 2: baseName = artist.isEmpty() ? QStringLiteral("%1 - %2").arg(numStr, title)
                                        : QStringLiteral("%1 - %2 - %3").arg(numStr, artist, title); break;
    case 3:
        if (m_tracks.size() <= 1 && !prefixDisc) {
            baseName = artist.isEmpty() ? title : QStringLiteral("%1 - %2").arg(artist, title);
        } else {
            baseName = QStringLiteral("%1 - %2").arg(numStr, title);
        }
        break;
    case 4: baseName = QStringLiteral("%1 %2").arg(numStr, title); break;
    default: baseName = QStringLiteral("%1 - %2").arg(numStr, title); break;
    }

    baseName = sanitizePathComponent(baseName);
    return ext.isEmpty() ? baseName : QStringLiteral("%1.%2").arg(baseName, ext);
}

bool AudioTagDialog::hasPendingFolderRename() const
{
    if (m_tracks.isEmpty() || m_trackEditMode || m_headlessAutoBatch) return false;
    const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
    const QString targetFolder = computeTargetFolderName();
    return m_folderActionStaged && !targetFolder.isEmpty() && targetFolder != curFolder;
}

int AudioTagDialog::pendingFileRenameCount() const
{
    if (!m_filesActionStaged || m_trackEditMode || m_headlessAutoBatch) return 0;
    int count = 0;
    for (int i = 0; i < m_tracks.size(); ++i) {
        if (QFileInfo(m_tracks[i].filePath).fileName() != computeTargetFileName(i)) count++;
    }
    return count;
}

bool AudioTagDialog::hasTagFieldChanges() const
{
    if (m_txtAlbumArtist && m_txtAlbumArtist->text().trimmed() != m_initialAlbumArtist.trimmed()) return true;
    if (m_txtArtist && m_txtArtist->isEnabled() && m_txtArtist->text().trimmed() != m_initialArtist.trimmed()) return true;
    if (m_txtAlbum && m_txtAlbum->text().trimmed() != m_initialAlbum.trimmed()) return true;
    if (m_txtYear && m_txtYear->text().trimmed() != m_initialYear.trimmed()) return true;
    if (m_txtGenre && m_txtGenre->text().trimmed() != m_initialGenre.trimmed()) return true;
    if (m_txtDisc && m_txtDisc->text().trimmed() != m_initialDisc.trimmed()) return true;
    if (m_txtComment && m_txtComment->text().trimmed() != m_initialComment.trimmed()) return true;
    if (m_chkCompilation && m_chkCompilation->isChecked() != m_initialCompilation) return true;

    if (m_tableTracks) {
        const QString curAlbumArtist = effectiveAlbumArtist();
        const bool albumArtistEdited = m_txtAlbumArtist
            && (m_txtAlbumArtist->text().trimmed() != m_initialAlbumArtist.trimmed());
        const bool curComp = (m_chkCompilation && m_chkCompilation->isChecked());
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            const AudioMetadata &orig = m_tracks[i].originalMetadata;
            // Only flag albumArtist differences when the user/Auto-Fix actually edited Album Artist,
            // so opening a clean album whose tracks have empty ALBUMARTIST on disk never falsely marks it dirty.
            if (!m_trackEditMode && albumArtistEdited && !curAlbumArtist.isEmpty() &&
                orig.albumArtist.trimmed() != curAlbumArtist) {
                return true;
            }
            if (!m_trackEditMode && orig.isCompilation != curComp) return true;
            if (m_tracks[i].metadata.comment.trimmed() != orig.comment.trimmed()) return true;
            if (m_tracks[i].metadata.discNumber.trimmed() != orig.discNumber.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 1); it && it->text().trimmed() != orig.title.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 2); it && it->text().trimmed() != orig.artist.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 3); it && it->text().trimmed() != orig.album.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 4); it && it->text().trimmed() != orig.year.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 5); it && it->text().trimmed() != orig.genre.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 0)) {
                QString curNum = it->text().trimmed();
                QString origNum = orig.trackNumber.trimmed();
                if (origNum.contains('/')) origNum = origNum.split('/').first().trimmed();
                if (curNum.isEmpty() != origNum.isEmpty()) return true;
                if (!origNum.isEmpty()) {
                    bool curOk = false, origOk = false;
                    const int curInt = curNum.toInt(&curOk);
                    const int origInt = origNum.toInt(&origOk);
                    if (curOk && origOk) {
                        if (curInt != origInt) return true;
                    } else if (curNum != origNum) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

void AudioTagDialog::setTitlePrefix(const QString &prefix)
{
    m_titlePrefix = prefix;
    updateDynamicDialogTitle();
}

void AudioTagDialog::updateDynamicDialogTitle()
{
    if (m_tracks.isEmpty()) {
        setDialogTitle(m_titlePrefix + tr("Album, Folder & Tag Organizer - BubezView"));
        return;
    }

    const QFileInfo firstFi(m_tracks[0].filePath);
    QString title;
    if (m_trackEditMode) {
        const QString art = m_txtArtist ? m_txtArtist->text().trimmed() : m_tracks[0].metadata.artist.trimmed();
        const QString trkTitle = (m_tableTracks && m_tableTracks->item(0, 1))
            ? m_tableTracks->item(0, 1)->text().trimmed()
            : m_tracks[0].metadata.title.trimmed();
        if (!art.isEmpty() && !trkTitle.isEmpty()) {
            title = QStringLiteral("%1 — %2").arg(art, trkTitle);
        } else if (!trkTitle.isEmpty()) {
            title = trkTitle;
        } else {
            title = firstFi.fileName();
        }
    } else {
        QString art = effectiveAlbumArtist();
        if (art.isEmpty() && m_txtArtist) art = m_txtArtist->text().trimmed();
        const QString alb = m_txtAlbum ? m_txtAlbum->text().trimmed() : QString();
        const QString yr = m_txtYear ? m_txtYear->text().trimmed() : QString();

        if (!art.isEmpty() && !alb.isEmpty()) {
            title = QStringLiteral("%1 — %2").arg(art, alb);
        } else if (!alb.isEmpty()) {
            title = alb;
        } else if (!art.isEmpty()) {
            title = art;
        } else {
            title = firstFi.dir().dirName();
        }
        if (!yr.isEmpty() && !title.contains(yr)) {
            title += QStringLiteral(" (%1)").arg(yr);
        }
    }

    if (!title.isEmpty()) {
        setDialogTitle(m_titlePrefix + title);
    }
}

void AudioTagDialog::updateLivePreviews()
{
    if (m_isUpdatingUi) return;
    m_isUpdatingUi = true;

    updateDynamicDialogTitle();

    if (!m_tracks.isEmpty()) {
        const QDir albumDir = QFileInfo(m_tracks[0].filePath).dir();
        QDir parentDir = albumDir;
        parentDir.cdUp();
        const QString currentFolder = albumDir.dirName();
        const QString targetFolder = computeTargetFolderName();

        if (m_lblParentPath) m_lblParentPath->setText(parentDir.absolutePath());
        if (m_lblCurrentFolder) m_lblCurrentFolder->setText(currentFolder);
        if (m_lblTargetFolder) {
            if (!targetFolder.isEmpty() && targetFolder != currentFolder) {
                m_lblTargetFolder->setText(targetFolder);
                m_lblTargetFolder->setStyleSheet(m_folderActionStaged
                                                     ? QStringLiteral("color: #22c55e; font-weight: bold;")
                                                     : QStringLiteral("color: #fbbf24; font-weight: bold;"));
            } else {
                m_lblTargetFolder->setText(tr("(Unchanged)"));
                m_lblTargetFolder->setStyleSheet(QStringLiteral("color: #94a3b8;"));
            }
        }
        if (m_lblFolderSummaryInfo) {
            QSet<QString> exts;
            for (const auto &t : m_tracks) {
                const QString ext = QFileInfo(t.filePath).suffix().toUpper();
                if (!ext.isEmpty()) exts.insert(ext);
            }
            const QString fmtStr = exts.isEmpty() ? QString() : (QStringList(exts.begin(), exts.end()).join(QStringLiteral("/")) + QLatin1Char(' '));
            m_lblFolderSummaryInfo->setText(
                tr("%1 %2track(s) • Non-audio files in this folder (covers, logs, CUE, booklets) stay intact.")
                    .arg(m_tracks.size()).arg(fmtStr));
        }
    }

    if (m_lblTracksCount) {
        const bool isComp = m_chkCompilation && m_chkCompilation->isChecked();
        m_lblTracksCount->setText(isComp
            ? tr("Tracks (%1) • Compilation").arg(m_tracks.size())
            : tr("Tracks (%1)").arg(m_tracks.size()));
    }
    if (m_lblFilesCount) {
        m_lblFilesCount->setText(tr("Rename Preview • %1 file(s)").arg(m_tracks.size()));
    }

    if (m_tableFilesPreview) {
        m_tableFilesPreview->setRowCount(m_tracks.size());
        for (int i = 0; i < m_tracks.size(); ++i) {
            const QString curName = QFileInfo(m_tracks[i].filePath).fileName();
            const QString newName = computeTargetFileName(i);
            const QString numText = m_tableTracks->item(i, 0) ? m_tableTracks->item(i, 0)->text() : QString::number(i + 1);

            auto *nItem = new QTableWidgetItem(numText);
            nItem->setFlags(nItem->flags() & ~Qt::ItemIsEditable);
            nItem->setTextAlignment(Qt::AlignCenter);
            m_tableFilesPreview->setItem(i, 0, nItem);

            auto *curItem = new QTableWidgetItem(curName);
            curItem->setFlags(curItem->flags() & ~Qt::ItemIsEditable);
            m_tableFilesPreview->setItem(i, 1, curItem);

            m_tableFilesPreview->setItem(i, 2, new QTableWidgetItem(newName));

            const bool differs = (!newName.isEmpty() && newName != curName);
            QString statusTxt = tr("OK");
            QColor statusCol(QStringLiteral("#94a3b8"));
            if (differs && m_filesActionStaged && !m_trackEditMode) {
                statusTxt = tr("Rename");
                statusCol = QColor(QStringLiteral("#22c55e"));
            } else if (differs) {
                statusTxt = tr("Suggested");
                statusCol = QColor(QStringLiteral("#f59e0b"));
            }
            auto *sItem = new QTableWidgetItem(statusTxt);
            sItem->setFlags(sItem->flags() & ~Qt::ItemIsEditable);
            sItem->setTextAlignment(Qt::AlignCenter);
            sItem->setForeground(statusCol);
            m_tableFilesPreview->setItem(i, 3, sItem);
        }
    }

    m_isUpdatingUi = false;
    updateHealthBadges();
    updateActionSummary();
}

void AudioTagDialog::updateHealthBadges()
{
    if (m_tracks.isEmpty()) return;

    const bool isLightTheme = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString tabText = isLightTheme ? QStringLiteral("#0f172a") : QStringLiteral("#eff0f1");
    const QString tabSubText = isLightTheme ? QStringLiteral("#475569") : QStringLiteral("#94a3b8");
    const QString tabAccent = isLightTheme ? QStringLiteral("#0284c7") : QStringLiteral("#3b82f6");

    auto styleBadge = [&](QPushButton *btn, const QString &state, bool active) {
        if (!btn) return;
        QString dotColor;
        if (state == QLatin1String("ok")) {
            dotColor = isLightTheme ? QStringLiteral("#16a34a") : QStringLiteral("#4ade80");
        } else if (state == QLatin1String("warn")) {
            dotColor = isLightTheme ? QStringLiteral("#d97706") : QStringLiteral("#fbbf24");
        } else {
            dotColor = isLightTheme ? QStringLiteral("#dc2626") : QStringLiteral("#f87171");
        }
        // Crisp antialiased 8x8 status dot icon
        QPixmap dotPix(10, 10);
        dotPix.fill(Qt::transparent);
        {
            QPainter p(&dotPix);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(dotColor));
            p.drawEllipse(1, 1, 8, 8);
        }
        btn->setIcon(QIcon(dotPix));
        btn->setIconSize(QSize(10, 10));

        const QString fg = active ? tabText : tabSubText;
        const QString borderBottom = active
            ? QStringLiteral("2px solid %1").arg(tabAccent)
            : QStringLiteral("2px solid transparent");
        const QString weight = active ? QStringLiteral("700") : QStringLiteral("600");
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { background: transparent; color: %1; border: none; border-bottom: %2; "
            "border-radius: 0px; padding: 6px 12px 8px 12px; font-size: 12px; font-weight: %3; }"
            "QPushButton:hover { color: %4; border-bottom-color: %5; }")
            .arg(fg, borderBottom, weight, tabText, dotColor));
    };

    // Unified live audit via runLiveAlbumAudit() (single source of truth for Folder, Files, Tags, Cover, Extras, CUE)
    const int total = m_tracks.size();
    const AudioAlbumAuditor::AuditReport rep = runLiveAlbumAudit(true);

    int filesDiff = 0;
    for (int i = 0; i < total; ++i) {
        if (QFileInfo(m_tracks[i].filePath).fileName() != computeTargetFileName(i)) filesDiff++;
    }
    const bool filesOk = (rep.fileHealth == AudioAlbumAuditor::Health::Good) && !(m_filesActionStaged && filesDiff > 0);
    if (m_filesActionStaged && filesDiff > 0) {
        m_badgeFiles->setText(tr("Files: %1 to rename").arg(filesDiff));
        m_badgeFiles->setToolTip(tr("%1 of %2 track filename(s) staged for rename on Apply.").arg(filesDiff).arg(total));
        styleBadge(m_badgeFiles, QStringLiteral("warn"), m_activeSection == 1);
    } else if (rep.fileHealth == AudioAlbumAuditor::Health::Good) {
        m_badgeFiles->setText(tr("Files: %1/%1 OK").arg(total));
        m_badgeFiles->setToolTip(tr("All %1 track filenames are clean, numbered, and coherent.").arg(total));
        styleBadge(m_badgeFiles, QStringLiteral("ok"), m_activeSection == 1);
    } else if (rep.fileHealth == AudioAlbumAuditor::Health::Critical) {
        m_badgeFiles->setText(tr("Files: Issues"));
        m_badgeFiles->setToolTip(rep.fileNotes.join(QLatin1Char('\n')));
        styleBadge(m_badgeFiles, QStringLiteral("err"), m_activeSection == 1);
    } else {
        m_badgeFiles->setText(tr("Files: Review"));
        m_badgeFiles->setToolTip(rep.fileNotes.join(QLatin1Char('\n')));
        styleBadge(m_badgeFiles, QStringLiteral("warn"), m_activeSection == 1);
    }

    const bool tagsOk = (rep.tagHealth == AudioAlbumAuditor::Health::Good);
    if (tagsOk) {
        m_badgeTags->setText(tr("Tags: %1/%1 Complete").arg(total));
        m_badgeTags->setToolTip(tr("All %1 tracks have consistent Title, Artist, Album, Year, and Track # tags.").arg(total));
        styleBadge(m_badgeTags, QStringLiteral("ok"), m_activeSection == 2);
    } else if (rep.tagHealth == AudioAlbumAuditor::Health::Critical) {
        m_badgeTags->setText(tr("Tags: Missing"));
        m_badgeTags->setToolTip(rep.tagNotes.isEmpty()
                                    ? tr("Essential metadata is missing. Use 'Auto-Fix Album' or 'Recognize Tracks (AcoustID)'.")
                                    : rep.tagNotes.join(QLatin1Char('\n')));
        styleBadge(m_badgeTags, QStringLiteral("err"), m_activeSection == 2);
    } else {
        m_badgeTags->setText(rep.hasMixedAlbums ? tr("Tags: Mixed Albums") : tr("Tags: Review"));
        m_badgeTags->setToolTip(rep.tagNotes.join(QLatin1Char('\n')));
        styleBadge(m_badgeTags, QStringLiteral("warn"), m_activeSection == 2);
    }

    int covCount = 0;
    for (const auto &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover) covCount++;
    }
    const bool noCoverExempt = (m_chkNoCoverAvailable && m_chkNoCoverAvailable->isChecked());
    if (!m_newCoverPath.isEmpty()) {
        m_badgeCover->setText(tr("Cover: Staged"));
        m_badgeCover->setToolTip(tr("New cover art '%1' is ready to be embedded on Apply.").arg(QFileInfo(m_newCoverPath).fileName()));
        styleBadge(m_badgeCover, QStringLiteral("ok"), m_activeSection == 3);
    } else if (m_removeCover) {
        m_badgeCover->setText(tr("Cover: Remove"));
        m_badgeCover->setToolTip(tr("Embedded cover art will be removed on Apply."));
        styleBadge(m_badgeCover, QStringLiteral("warn"), m_activeSection == 3);
    } else if (covCount == total) {
        m_badgeCover->setText(tr("Cover: %1/%1 OK").arg(total));
        m_badgeCover->setToolTip(tr("Cover art is embedded in all %1 tracks.").arg(total));
        styleBadge(m_badgeCover, QStringLiteral("ok"), m_activeSection == 3);
    } else if (covCount > 0) {
        m_badgeCover->setText(tr("Cover: %1/%2 Embedded").arg(covCount).arg(total));
        m_badgeCover->setToolTip(tr("Only %1 of %2 tracks have embedded cover art. Open the Cover tab to embed it on all tracks.").arg(covCount).arg(total));
        styleBadge(m_badgeCover, QStringLiteral("warn"), m_activeSection == 3);
    } else if (noCoverExempt) {
        m_badgeCover->setText(tr("Cover: Exempt"));
        m_badgeCover->setToolTip(tr("Marked as having no official cover art available (ignored in issue checks)."));
        styleBadge(m_badgeCover, QStringLiteral("ok"), m_activeSection == 3);
    } else {
        m_badgeCover->setText(tr("Cover: Missing"));
        m_badgeCover->setToolTip(tr("No cover art is embedded inside the audio files. Open the Cover tab to browse a folder image or download one online."));
        styleBadge(m_badgeCover, QStringLiteral("err"), m_activeSection == 3);
    }

    const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
    const bool ignoreWarnings = (m_chkIgnoreWarnings && m_chkIgnoreWarnings->isChecked());
    const bool folderOk = ignoreWarnings || (!hasPendingFolderRename() && (rep.folderHealth == AudioAlbumAuditor::Health::Good));
    const bool coverOk = ignoreWarnings || (!m_newCoverPath.isEmpty() || (!m_removeCover && (covCount == total || noCoverExempt)));
    const bool allGood = ignoreWarnings || (folderOk && filesOk && tagsOk && coverOk);

    if (ignoreWarnings) {
        m_badgeFolder->setText(tr("Info: Ignored"));
        m_badgeFolder->setToolTip(tr("Warnings are ignored for this folder (excluded from 'Problems only' and Auto-Fix)."));
        styleBadge(m_badgeFolder, QStringLiteral("ok"), m_activeSection == 0);
    } else if (hasPendingFolderRename()) {
        m_badgeFolder->setText(tr("Info: Rename"));
        m_badgeFolder->setToolTip(tr("Album folder will be renamed to '%1' on Apply.").arg(computeTargetFolderName()));
        styleBadge(m_badgeFolder, QStringLiteral("warn"), m_activeSection == 0);
    } else if (allGood) {
        m_badgeFolder->setText(tr("Info: OK"));
        m_badgeFolder->setToolTip(tr("Album overview: tags, cover, files, and folder are all in order."));
        styleBadge(m_badgeFolder, QStringLiteral("ok"), m_activeSection == 0);
    } else if (rep.overallHealth == AudioAlbumAuditor::Health::Critical && !coverOk && !noCoverExempt) {
        m_badgeFolder->setText(tr("Info: Issues"));
        m_badgeFolder->setToolTip(rep.summaryNotes.join(QLatin1Char('\n')));
        styleBadge(m_badgeFolder, QStringLiteral("err"), m_activeSection == 0);
    } else {
        m_badgeFolder->setText(tr("Info: Check"));
        m_badgeFolder->setToolTip(rep.summaryNotes.isEmpty()
                                      ? tr("Album overview and folder naming")
                                      : rep.summaryNotes.join(QLatin1Char('\n')));
        styleBadge(m_badgeFolder, QStringLiteral("warn"), m_activeSection == 0);
    }

    // Populate the Info & Album Diagnosis dashboard on Right Page 0
    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString colOk   = isLight ? QStringLiteral("#15803d") : QStringLiteral("#4ade80");
    const QString colWarn = isLight ? QStringLiteral("#b45309") : QStringLiteral("#fbbf24");
    const QString colErr  = isLight ? QStringLiteral("#b91c1c") : QStringLiteral("#f87171");
    const QString colMute = isLight ? QStringLiteral("#475569") : QStringLiteral("#94a3b8");

    const bool hasFolderImageOnly = (covCount == 0 && !m_tracks.isEmpty()
                                     && (!m_tracks[0].originalCover.isNull() || rep.hasFolderCover));

    if (m_lblDiagTags) {
        if (tagsOk) {
            QString msg = tr("✅ Tags complete and consistent across all %1 tracks.").arg(total);
            if (rep.isGreatestHitsOrMultiYear) {
                msg += QStringLiteral(" ") + tr("(Multi-year collection / Greatest Hits)");
            }
            m_lblDiagTags->setText(msg);
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else if (rep.tagHealth == AudioAlbumAuditor::Health::Critical) {
            m_lblDiagTags->setText(tr("❌ Tags: %1").arg(rep.tagNotes.join(QStringLiteral(" • "))));
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colErr));
        } else {
            m_lblDiagTags->setText(tr("⚠️ Tags: %1").arg(rep.tagNotes.join(QStringLiteral(" • "))));
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        }
    }

    if (m_lblDiagCover) {
        if (!m_newCoverPath.isEmpty()) {
            m_lblDiagCover->setText(tr("✅ New cover art staged ('%1') — will be embedded on Apply.").arg(QFileInfo(m_newCoverPath).fileName()));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else if (m_removeCover) {
            m_lblDiagCover->setText(tr("⚠️ Embedded cover art will be removed on Apply."));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (covCount == total) {
            m_lblDiagCover->setText(tr("✅ Cover art embedded in all %1 tracks.").arg(total));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else if (covCount > 0) {
            m_lblDiagCover->setText(tr("⚠️ Cover art embedded on only %1/%2 tracks — open the Cover tab to embed on all.").arg(covCount).arg(total));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (hasFolderImageOnly) {
            m_lblDiagCover->setText(tr("⚠️ Image found in folder, but not embedded in audio files — open the Cover tab to embed it."));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (noCoverExempt) {
            m_lblDiagCover->setText(tr("✅ Marked as no cover available (ignored in issue checks)."));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else {
            m_lblDiagCover->setText(tr("❌ Cover art not found — search the web from the Cover tab or use 'Auto-Fix Album'."));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colErr));
        }
    }

    if (m_lblDiagFiles) {
        if (m_filesActionStaged && filesDiff > 0) {
            m_lblDiagFiles->setText(tr("⚠️ Files: %1 file(s) staged for rename on Apply.").arg(filesDiff));
            m_lblDiagFiles->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (rep.fileHealth == AudioAlbumAuditor::Health::Good) {
            m_lblDiagFiles->setText(tr("✅ All %1 track filenames are clean and coherent.").arg(total));
            m_lblDiagFiles->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else {
            m_lblDiagFiles->setText(tr("⚠️ Files: %1.").arg(rep.fileNotes.join(QStringLiteral(" • "))));
            m_lblDiagFiles->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        }
    }

    if (m_lblDiagFolder) {
        const QString targetFolder = computeTargetFolderName();
        if (rep.hasMixedAlbums && !targetFolder.isEmpty() && targetFolder != curFolder) {
            m_lblDiagFolder->setText(
                tr("⚠️ Suggested folder '%1' only uses the first track's album — unify the Album tag first.")
                    .arg(targetFolder));
            m_lblDiagFolder->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (folderOk) {
            m_lblDiagFolder->setText(tr("✅ Album folder name '%1' is clean and coherent.").arg(curFolder));
            m_lblDiagFolder->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else if (!rep.folderNotes.isEmpty()) {
            m_lblDiagFolder->setText(tr("⚠️ Folder: %1.").arg(rep.folderNotes.join(QStringLiteral(" • "))));
            m_lblDiagFolder->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else {
            m_lblDiagFolder->setText(tr("⚠️ Folder name '%1' can be uniformed to '%2'.")
                                         .arg(curFolder, targetFolder.isEmpty() ? curFolder : targetFolder));
            m_lblDiagFolder->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        }
    }

    if (m_lblDiagExtras) {
        if (rep.extraFiles.isEmpty()) {
            m_lblDiagExtras->setVisible(false);
        } else {
            const int showCount = qMin(4, rep.extraFiles.size());
            QString preview = rep.extraFiles.mid(0, showCount).join(QStringLiteral(", "));
            if (rep.extraFiles.size() > showCount) {
                preview += tr(" (+%1 more)").arg(rep.extraFiles.size() - showCount);
            }
            m_lblDiagExtras->setText(tr("📎 %1 extra non-audio file(s) in folder (preserved): %2")
                                         .arg(rep.extraFiles.size()).arg(preview));
            m_lblDiagExtras->setStyleSheet(QStringLiteral("color: %1;").arg(colMute));
            m_lblDiagExtras->setVisible(true);
        }
    }

    if (m_lblDiagAllOk) {
        m_lblDiagAllOk->setVisible(allGood);
        if (allGood) {
            m_lblDiagAllOk->setText(tr("🎉 Everything is in order! Folder, files, tags, and cover art are ready."));
            m_lblDiagAllOk->setStyleSheet(QStringLiteral("color: %1; font-weight: 700; margin-top: 2px;").arg(colOk));
        }
    }

    const bool hasAlbumDups = static_cast<bool>(m_duplicateResolver) && (m_duplicateGroupCount > 0);
    if (m_btnResolveDuplicates) {
        m_btnResolveDuplicates->setText(tr("🔴 Duplicates (%1) →").arg(m_duplicateGroupCount));
        m_btnResolveDuplicates->setVisible(hasAlbumDups);
    }
    if (m_btnJumpTags) m_btnJumpTags->setVisible(!tagsOk && !hasAlbumDups);
    if (m_btnJumpCover) m_btnJumpCover->setVisible(!coverOk);
    if (m_btnJumpFiles) m_btnJumpFiles->setVisible(!filesOk);
    if (m_btnJumpFolder) m_btnJumpFolder->setVisible(!folderOk);

    if (m_btnUnifyCompilation) {
        m_btnUnifyCompilation->setVisible(rep.hasMixedAlbums || rep.needsArtistSupervision);
    }
}

void AudioTagDialog::onUnifyCompilationClicked()
{
    if (m_tracks.isEmpty()) return;

    const QString folderName = QFileInfo(m_tracks[0].filePath).dir().dirName();
    QString cleanedFolder = folderName;
    cleanedFolder.replace(QRegularExpression(QStringLiteral(R"(\[[^\]]*\])")), QStringLiteral(" "));
    cleanedFolder.replace(QRegularExpression(QStringLiteral(R"(\{[^\}]*\})")), QStringLiteral(" "));
    cleanedFolder.remove(QRegularExpression(
        QStringLiteral(R"(\b(?:flac|mp3|wav|ape|alac|aac|ogg|opus|dsd|sacd|lossless|hi-?res|24\s*bit|16\s*bit|320\s*kbps|vbr|cbr|remaster(?:ed)?|rip|eac)\b)"),
        QRegularExpression::CaseInsensitiveOption));
    cleanedFolder.replace(QRegularExpression(QStringLiteral(R"([_]+)")), QStringLiteral(" "));
    cleanedFolder = cleanedFolder.simplified();
    if (cleanedFolder.isEmpty()) cleanedFolder = folderName;

    // Strip leading year prefix (e.g. "2014 - Dire Straits & Mark Knopfler" -> "Dire Straits & Mark Knopfler")
    QString folderNoYear = cleanedFolder;
    folderNoYear.remove(QRegularExpression(QStringLiteral(R"(^(?:\(?\d{4}\)?\s*[-–—]\s*))")));
    folderNoYear = folderNoYear.trimmed();

    // Prefer an already-uniform Album name across tracks; otherwise fall back to cleaned folder name
    QSet<QString> distinctAlbums;
    QHash<QString, int> artistFreq;
    QHash<QString, QString> artistDisplay;
    QString existingAlbumArtist;
    for (const auto &trk : m_tracks) {
        const QString alb = trk.metadata.album.trimmed();
        if (!alb.isEmpty()) distinctAlbums.insert(alb);

        const QString aa = trk.metadata.albumArtist.trimmed();
        if (!aa.isEmpty() && aa.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) != 0
            && existingAlbumArtist.isEmpty()) {
            existingAlbumArtist = aa;
        }

        const QString art = trk.metadata.artist.trimmed();
        if (!art.isEmpty() && art.compare(QStringLiteral("Various Artists"), Qt::CaseInsensitive) != 0) {
            const QString key = art.toLower();
            artistFreq[key] += 1;
            if (!artistDisplay.contains(key)) artistDisplay[key] = art;
        }
    }

    QString suggestedAlbum = (distinctAlbums.size() == 1) ? *distinctAlbums.constBegin() : cleanedFolder;
    if (suggestedAlbum.isEmpty()) suggestedAlbum = cleanedFolder;

    QString dominantArtist;
    int bestArtistCount = 0;
    for (auto it = artistFreq.cbegin(); it != artistFreq.cend(); ++it) {
        if (it.value() > bestArtistCount) {
            bestArtistCount = it.value();
            dominantArtist = artistDisplay.value(it.key());
        }
    }

    QString suggestedAlbumArtist = existingAlbumArtist;
    if (suggestedAlbumArtist.isEmpty()) {
        // If the folder name looks like a band/soloist pair (contains "&" or "+"), suggest it directly
        if (!folderNoYear.isEmpty() && (folderNoYear.contains(QLatin1Char('&')) || folderNoYear.contains(QLatin1Char('+')))) {
            suggestedAlbumArtist = folderNoYear;
        } else if (!dominantArtist.isEmpty()) {
            suggestedAlbumArtist = dominantArtist;
        } else {
            suggestedAlbumArtist = folderNoYear.isEmpty() ? cleanedFolder : folderNoYear;
        }
    }

    // Build a themed FramelessDialog letting the user choose between Collection/Best Of and Compilation
    FramelessDialog dlg(this);
    dlg.setDialogTitle(tr("Unify as Collection or Compilation"));
    dlg.setModal(true);
    dlg.setResizable(false);
    dlg.setMinimumWidth(520);

    const bool isDark = ThemeManager::isDarkTheme();
    const QString mutedColor = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString inputBg = isDark ? QStringLiteral("#1e293b") : QStringLiteral("#ffffff");
    const QString inputFg = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString inputBorder = isDark ? QStringLiteral("rgba(255,255,255,0.18)") : QStringLiteral("rgba(15,23,42,0.20)");

    auto *lay = dlg.contentLayout();
    lay->setContentsMargins(20, 16, 20, 18);
    lay->setSpacing(10);

    auto *lblIntro = new QLabel(
        tr("Choose how to organize these %1 tracks. Each track keeps its individual Artist tag.").arg(m_tracks.size()),
        &dlg);
    lblIntro->setWordWrap(true);
    lblIntro->setStyleSheet(QStringLiteral("background: transparent;"));
    lay->addWidget(lblIntro);

    const QString radioStyle = QStringLiteral("QRadioButton { font-weight: 700; background: transparent; spacing: 8px; padding: 2px 0px; }");
    const QString hintStyle = QStringLiteral("QLabel { color: %1; font-size: 11px; background: transparent; padding-left: 24px; padding-bottom: 4px; }").arg(mutedColor);

    auto *radioCollection = new QRadioButton(tr("Collection / Best Of (related artists, e.g. Band && Soloist)"), &dlg);
    radioCollection->setChecked(true);
    radioCollection->setStyleSheet(radioStyle);
    lay->addWidget(radioCollection);

    auto *lblColHint = new QLabel(
        tr("Sets a shared Album Artist, clears the Compilation flag, and keeps each track's Artist intact."),
        &dlg);
    lblColHint->setWordWrap(true);
    lblColHint->setStyleSheet(hintStyle);
    lay->addWidget(lblColHint);

    auto *radioCompilation = new QRadioButton(tr("Compilation (Various Artists)"), &dlg);
    radioCompilation->setStyleSheet(radioStyle);
    lay->addWidget(radioCompilation);

    auto *lblCompHint = new QLabel(
        tr("Sets Album Artist to 'Various Artists' and enables the Compilation flag (TCMP=1) on all tracks."),
        &dlg);
    lblCompHint->setWordWrap(true);
    lblCompHint->setStyleSheet(hintStyle);
    lay->addWidget(lblCompHint);

    lay->addSpacing(4);

    auto *form = new QFormLayout();
    form->setContentsMargins(0, 4, 0, 4);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(12);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    const QString editStyle = QStringLiteral(
        "QLineEdit { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 5px 10px; min-height: 24px; }"
        "QLineEdit:disabled { opacity: 0.65; }").arg(inputBg, inputFg, inputBorder);

    auto *lblAlbumField = new QLabel(tr("Album:"), &dlg);
    lblAlbumField->setStyleSheet(QStringLiteral("background: transparent; font-weight: 600;"));
    auto *editAlbum = new QLineEdit(suggestedAlbum, &dlg);
    editAlbum->setStyleSheet(editStyle);
    editAlbum->setMinimumHeight(34);
    editAlbum->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    form->addRow(lblAlbumField, editAlbum);

    auto *lblArtistField = new QLabel(tr("Album Artist:"), &dlg);
    lblArtistField->setStyleSheet(QStringLiteral("background: transparent; font-weight: 600;"));
    auto *editAlbumArtist = new QLineEdit(suggestedAlbumArtist, &dlg);
    editAlbumArtist->setStyleSheet(editStyle);
    editAlbumArtist->setMinimumHeight(34);
    editAlbumArtist->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    form->addRow(lblArtistField, editAlbumArtist);
    lay->addLayout(form);

    lay->addSpacing(10);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(10);
    btnRow->addStretch();

    auto *btnCancel = new QPushButton(tr("Cancel"), &dlg);
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setMinimumHeight(32);
    auto *btnApply = new QPushButton(tr("Apply"), &dlg);
    btnApply->setCursor(Qt::PointingHandCursor);
    btnApply->setMinimumHeight(32);
    btnApply->setDefault(true);
    btnApply->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: #0284c7; color: #ffffff; border: 1px solid #0369a1; "
        "border-radius: 6px; padding: 6px 18px; font-weight: 700; }"
        "QPushButton:hover { background-color: #0369a1; }"
        "QPushButton:disabled { background-color: rgba(148,163,184,0.35); color: rgba(255,255,255,0.6); border-color: transparent; }"));

    btnRow->addWidget(btnCancel);
    btnRow->addWidget(btnApply);
    lay->addLayout(btnRow);

    dlg.adjustSize();

    QString savedCollectionArtist = suggestedAlbumArtist;
    auto updateApplyEnabled = [&]() {
        const bool isComp = radioCompilation->isChecked();
        const bool canApply = !editAlbum->text().trimmed().isEmpty()
            && (isComp || !editAlbumArtist->text().trimmed().isEmpty());
        btnApply->setEnabled(canApply);
    };
    auto onModeToggled = [&]() {
        const bool isComp = radioCompilation->isChecked();
        if (isComp) {
            if (editAlbumArtist->isEnabled()) {
                savedCollectionArtist = editAlbumArtist->text();
            }
            editAlbumArtist->setText(QStringLiteral("Various Artists"));
            editAlbumArtist->setEnabled(false);
        } else {
            editAlbumArtist->setEnabled(true);
            editAlbumArtist->setText(savedCollectionArtist);
        }
        updateApplyEnabled();
    };

    connect(radioCompilation, &QRadioButton::toggled, &dlg, onModeToggled);
    connect(editAlbum, &QLineEdit::textChanged, &dlg, updateApplyEnabled);
    connect(editAlbumArtist, &QLineEdit::textChanged, &dlg, [&]() {
        if (editAlbumArtist->isEnabled()) {
            savedCollectionArtist = editAlbumArtist->text();
        }
        updateApplyEnabled();
    });
    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnApply, &QPushButton::clicked, &dlg, &QDialog::accept);
    updateApplyEnabled();

    if (dlg.exec() != QDialog::Accepted) return;

    const bool asCompilation = radioCompilation->isChecked();
    const QString cleanAlbum = editAlbum->text().trimmed();
    const QString cleanAlbumArtist = asCompilation
        ? QStringLiteral("Various Artists")
        : editAlbumArtist->text().trimmed();

    m_isUpdatingUi = true;
    if (m_txtAlbum) m_txtAlbum->setText(cleanAlbum);
    if (m_txtAlbumArtist) m_txtAlbumArtist->setText(cleanAlbumArtist);
    if (m_chkCompilation) m_chkCompilation->setChecked(asCompilation);
    for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
        m_tracks[i].metadata.album = cleanAlbum;
        m_tracks[i].metadata.albumArtist = cleanAlbumArtist;
        m_tracks[i].metadata.isCompilation = asCompilation;
        if (auto *it = m_tableTracks->item(i, 3)) {
            it->setText(cleanAlbum);
        }
    }
    m_isUpdatingUi = false;

    if (!m_folderManuallyEdited) {
        syncDirectFolderNameFromPattern();
    }
    syncTrackEditorFromCurrentRow();
    updateLivePreviews();
    checkIfModified();
}

void AudioTagDialog::updateActionSummary()
{
    if (!m_lblActionSummary || m_tracks.isEmpty()) return;
    QStringList actions;

    if (hasPendingFolderRename()) actions << tr("Folder");

    const int fileRenames = pendingFileRenameCount();
    if (fileRenames > 0) actions << tr("%1 Files").arg(fileRenames);
    if (hasTagFieldChanges()) actions << tr("Tags");
    if (!m_newCoverPath.isEmpty()) actions << (m_trackEditMode ? tr("Track Cover") : tr("Album Cover"));
    else if (m_removeCover) actions << (m_trackEditMode ? tr("Remove Track Cover") : tr("Remove Album Cover"));
    if (m_chkNoCoverAvailable && (m_chkNoCoverAvailable->isChecked() != m_initialNoCoverExempt)) actions << tr("Cover Exemption");
    if (m_chkIgnoreWarnings && (m_chkIgnoreWarnings->isChecked() != m_initialIgnoreWarnings)) actions << tr("Ignore Warnings");

    if (actions.isEmpty()) {
        m_lblActionSummary->setText(tr("No pending changes"));
    } else {
        m_lblActionSummary->setText(tr("Ready to apply: %1").arg(actions.join(QStringLiteral(" + "))));
    }
}


QString AudioTagDialog::toTitleCase(const QString &input)
{
    if (input.isEmpty()) return input;

    static const QStringList minorWords = {
        "a", "an", "the", "and", "but", "or", "for", "nor", "on", "at",
        "to", "from", "by", "in", "of", "with", "de", "del", "della", "di",
        "da", "e", "ed", "il", "lo", "la", "i", "gli", "le", "un", "una", "uno"
    };

    QStringList words = input.split(QRegularExpression(R"(\s+)"), Qt::SkipEmptyParts);
    for (int i = 0; i < words.size(); ++i) {
        QString w = words[i].toLower();
        if (i == 0 || !minorWords.contains(w)) {
            if (!w.isEmpty()) w[0] = w[0].toUpper();
        }
        words[i] = w;
    }
    return words.join(" ");
}

void AudioTagDialog::onTitleCaseClicked()
{
    m_isUpdatingUi = true;
    for (int i = 0; i < m_tableTracks->rowCount(); ++i) {
        if (QTableWidgetItem *item = m_tableTracks->item(i, 1)) {
            const QString tc = toTitleCase(item->text());
            item->setText(tc);
            if (i < m_tracks.size()) m_tracks[i].metadata.title = tc;
        }
    }
    m_isUpdatingUi = false;
    syncTrackEditorFromCurrentRow();
    updateLivePreviews();
    checkIfModified();
}

void AudioTagDialog::onSaveClicked()
{
    if (m_tracks.isEmpty()) return;

    const bool doWriteTags = hasTagFieldChanges();
    const bool doCover = (!m_newCoverPath.isEmpty() || m_removeCover);
    const bool doSaveFolderCover = true;
    const bool doRemoveFolderCover = true;

    // File/folder renames are already gated by m_filesActionStaged / m_folderActionStaged, so headless batch
    // Auto-Fix can explicitly stage them when the user opts in via the Auto-Fix checkboxes.
    const bool doRenameFiles = (pendingFileRenameCount() > 0);
    const bool doRenameFolder = hasPendingFolderRename();
    const bool noCoverExemptChanged =
        m_chkNoCoverAvailable && (m_chkNoCoverAvailable->isChecked() != m_initialNoCoverExempt);
    const bool ignoreWarningsChanged =
        m_chkIgnoreWarnings && (m_chkIgnoreWarnings->isChecked() != m_initialIgnoreWarnings);

    if (!doWriteTags && !doCover && !doRenameFiles && !doRenameFolder && !noCoverExemptChanged && !ignoreWarningsChanged) {
        if (!m_headlessAutoBatch) {
            FramelessDialog::showMessage(
                this,
                tr("Nothing to Apply"),
                tr("No pending changes were detected."),
                FramelessDialog::MessageSeverity::Info);
        }
        return;
    }

    m_btnSave->setEnabled(false);
    qApp->processEvents();

    const QString commonAlbumArtist = m_txtAlbumArtist->text().trimmed();
    const bool albumArtistEdited = (commonAlbumArtist != m_initialAlbumArtist.trimmed());
    const QString commonDisc = m_txtDisc->text().trimmed();
    const bool discEdited = (commonDisc != m_initialDisc.trimmed());
    const QString commonComment = m_txtComment ? m_txtComment->text().trimmed() : QString();
    const bool commentChanged = m_txtComment && (commonComment != m_initialComment.trimmed());
    const bool isCompilation = m_chkCompilation->isChecked();
    const bool compilationChanged = (isCompilation != m_initialCompilation);

    // Persist new cover image to folder when requested (in Album mode)
    QString persistedCoverPath = m_newCoverPath;
    if (doCover && !persistedCoverPath.isEmpty() && !m_removeCover && !m_trackEditMode &&
        QFileInfo::exists(persistedCoverPath) && doSaveFolderCover) {
        const QString savedPath = saveCoverToAlbumFolder(persistedCoverPath);
        if (savedPath != persistedCoverPath && persistedCoverPath.startsWith(QDir::tempPath())) {
            QFile::remove(persistedCoverPath);
        }
        persistedCoverPath = savedPath;
    }

    // When removing album cover, also move folder cover images (cover.*, Folder.*, front.*, album.*) to Trash
    int trashedFolderCovers = 0;
    if (m_removeCover && !m_trackEditMode && doRemoveFolderCover) {
        const QDir albumDir = QFileInfo(m_tracks[0].filePath).dir();
        static const QStringList coverBaseNames = {
            QStringLiteral("cover"), QStringLiteral("folder"),
            QStringLiteral("front"), QStringLiteral("album")
        };
        static const QStringList imgExts = {
            QStringLiteral("jpg"), QStringLiteral("jpeg"),
            QStringLiteral("png"), QStringLiteral("webp")
        };
        for (const QFileInfo &fi : albumDir.entryInfoList(QDir::Files)) {
            if (coverBaseNames.contains(fi.baseName().toLower()) &&
                imgExts.contains(fi.suffix().toLower())) {
                if (QFile::moveToTrash(fi.absoluteFilePath())) {
                    trashedFolderCovers++;
                }
            }
        }
    }

    int tagSuccessCount = 0;
    int fileRenameCount = 0;
    bool folderRenamed = false;
    bool anyPathChanged = false;
    bool tagWriteHadErrors = false;
    bool fileRenameHadErrors = false;
    bool folderRenameHadErrors = false;
    QStringList errors;

    const QPixmap newCoverPix = (!persistedCoverPath.isEmpty() && !m_removeCover)
                                    ? QPixmap(persistedCoverPath).scaled(240, 240, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                    : QPixmap();

    auto trackMetadataDiffers = [](const AudioMetadata &a, const AudioMetadata &b) -> bool {
        return a.trackNumber.trimmed() != b.trackNumber.trimmed() ||
               a.title.trimmed() != b.title.trimmed() ||
               a.artist.trimmed() != b.artist.trimmed() ||
               a.album.trimmed() != b.album.trimmed() ||
               a.year.trimmed() != b.year.trimmed() ||
               a.date.trimmed() != b.date.trimmed() ||
               a.genre.trimmed() != b.genre.trimmed() ||
               a.albumArtist.trimmed() != b.albumArtist.trimmed() ||
               a.discNumber.trimmed() != b.discNumber.trimmed() ||
               a.comment.trimmed() != b.comment.trimmed() ||
               a.isCompilation != b.isCompilation;
    };

    // 1. Write Tags and/or Cover Art in parallel across CPU cores (leaving >= 2 cores free for OS & UI)
    if (doWriteTags || doCover) {
        struct TrackWriteJob {
            int trackIdx = -1;
            QString filePath;
            AudioMetadata updated;
            QString coverToApply;
            bool stripCover = false;
            int targetCoverStream = -1;
            bool canEmbedCover = true;
            QStringList extraCovers;
            bool ok = false;
        };

        static const QSet<QString> kNoEmbedExts = {
            QStringLiteral("wav"), QStringLiteral("ogg"), QStringLiteral("oga"),
            QStringLiteral("opus"), QStringLiteral("ape"), QStringLiteral("wv")
        };

        QStringList validExtraCovers;
        for (const QString &extraImg : m_extraCoverPaths) {
            if (!extraImg.isEmpty() && QFileInfo::exists(extraImg)) {
                validExtraCovers.append(extraImg);
            }
        }

        QVector<TrackWriteJob> jobs;
        jobs.reserve(m_tracks.size());

        // Phase 1a (UI thread): collect per-track write plans safely from widgets and track items.
        for (int i = 0; i < m_tracks.size(); ++i) {
            const bool applyCoverToThisTrack = doCover && (!m_trackEditMode || i == m_currentTrackIdx);
            AudioTrackItem &track = m_tracks[i];
            AudioMetadata updated = track.metadata;

            if (doWriteTags) {
                if (auto *it = m_tableTracks->item(i, 0)) updated.trackNumber = it->text().trimmed();
                if (auto *it = m_tableTracks->item(i, 1)) updated.title = it->text().trimmed();
                if (auto *it = m_tableTracks->item(i, 2)) updated.artist = it->text().trimmed();
                if (auto *it = m_tableTracks->item(i, 3)) updated.album = it->text().trimmed();
                if (auto *it = m_tableTracks->item(i, 4)) {
                    updated.year = it->text().trimmed();
                    updated.date = updated.year;
                }
                if (auto *it = m_tableTracks->item(i, 5)) updated.genre = it->text().trimmed();
                if (albumArtistEdited || (!m_hasMixedAlbumArtists && !commonAlbumArtist.isEmpty() && updated.albumArtist.trimmed().isEmpty())) {
                    updated.albumArtist = commonAlbumArtist;
                }
                if (discEdited || (!m_hasMixedDiscs && !commonDisc.isEmpty() && updated.discNumber.trimmed().isEmpty())) {
                    updated.discNumber = commonDisc;
                }
                if (!m_trackEditMode && commentChanged) updated.comment = commonComment;
                if (compilationChanged || (!m_trackEditMode && updated.isCompilation != isCompilation)) {
                    updated.isCompilation = isCompilation;
                }
            }

            const bool metadataChanged = doWriteTags && trackMetadataDiffers(updated, track.originalMetadata);
            const QString coverToApply = (applyCoverToThisTrack && !m_removeCover) ? persistedCoverPath : QString();
            const bool trackHasEmbedded = (track.metadata.hasEmbeddedCover || track.originalHadCover);
            const bool stripCover = (applyCoverToThisTrack && m_removeCover && trackHasEmbedded);

            if (!metadataChanged && coverToApply.isEmpty() && !stripCover) {
                if (applyCoverToThisTrack && m_removeCover && !trackHasEmbedded && trashedFolderCovers > 0) {
                    track.originalCover = QPixmap();
                }
                continue;
            }

            int targetCoverStream = -1;
            if (!coverToApply.isEmpty()) {
                targetCoverStream = m_appendNewCover ? -2 : (m_selectedCoverStreamIdx >= 0 ? m_selectedCoverStreamIdx : -1);
            } else if (stripCover && m_selectedCoverStreamIdx >= 0 && m_embeddedCovers.size() > 1) {
                targetCoverStream = m_selectedCoverStreamIdx;
            }

            TrackWriteJob job;
            job.trackIdx = i;
            job.filePath = track.filePath;
            job.updated = updated;
            job.coverToApply = coverToApply;
            job.stripCover = stripCover;
            job.targetCoverStream = targetCoverStream;
            job.canEmbedCover = !kNoEmbedExts.contains(QFileInfo(track.filePath).suffix().toLower());
            if (!coverToApply.isEmpty() && job.canEmbedCover) {
                job.extraCovers = validExtraCovers;
            }
            jobs.append(std::move(job));
        }

        // Phase 1b (worker pool): execute ffmpeg/TagLib writes in parallel while leaving >= 2 cores free.
        auto runWriteJob = [](TrackWriteJob &job) {
            if (AudioProcessor::writeMetadata(job.filePath, job.updated, job.coverToApply, job.stripCover, job.targetCoverStream)) {
                if (!job.coverToApply.isEmpty() && job.canEmbedCover) {
                    job.updated.hasEmbeddedCover = true;
                    for (const QString &extraImg : job.extraCovers) {
                        AudioProcessor::writeMetadata(job.filePath, job.updated, extraImg, false, -2);
                    }
                }
                job.ok = true;
            }
        };

        if (jobs.size() == 1) {
            runWriteJob(jobs[0]);
        } else if (jobs.size() >= 2) {
            const int maxWorkers = qBound(1, QThread::idealThreadCount() - 2, 8);
            QThreadPool writePool;
            writePool.setMaxThreadCount(qMin(maxWorkers, static_cast<int>(jobs.size())));
            QSemaphore doneSem(0);
            for (int j = 0; j < jobs.size(); ++j) {
                writePool.start([&jobs, j, &runWriteJob, &doneSem]() {
                    runWriteJob(jobs[j]);
                    doneSem.release();
                });
            }
            int completed = 0;
            while (completed < jobs.size()) {
                if (doneSem.tryAcquire(1, 25)) {
                    ++completed;
                } else {
                    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
                }
            }
            writePool.waitForDone();
        }

        // Phase 1c (UI thread): merge write results back into m_tracks & QPixmap caches safely.
        for (const TrackWriteJob &job : jobs) {
            AudioTrackItem &track = m_tracks[job.trackIdx];
            if (job.ok) {
                AudioMetadata finalMeta = job.updated;
                if (!job.coverToApply.isEmpty()) {
                    if (job.canEmbedCover) {
                        finalMeta.hasEmbeddedCover = true;
                        if (!m_appendNewCover && (job.targetCoverStream <= 0)) {
                            track.originalCover = newCoverPix;
                        }
                        track.originalHadCover = true;
                    } else if (!newCoverPix.isNull()) {
                        track.originalCover = newCoverPix;
                    }
                } else if (job.stripCover) {
                    const bool removedOnlySecondary = (job.targetCoverStream >= 0 && m_embeddedCovers.size() > 1);
                    if (!removedOnlySecondary) {
                        finalMeta.hasEmbeddedCover = false;
                        track.originalCover = QPixmap();
                        track.originalHadCover = false;
                    }
                }
                track.metadata = finalMeta;
                track.originalMetadata = finalMeta;
                tagSuccessCount++;
            } else {
                tagWriteHadErrors = true;
                errors << tr("Failed to write tags for %1").arg(QFileInfo(track.filePath).fileName());
            }
        }
    }

    // 2. Rename individual audio files via 2-phase staging (prevents swap/shift collisions and supports case-only renames)
    int playlistsUpdated = 0;
    if (doRenameFiles) {
        struct PendingFileRename {
            int trackIdx = -1;
            QString oldPath;
            QString oldDir;
            QString oldName;
            QString targetName;
            QString stagedPath;
        };
        QVector<PendingFileRename> plan;
        plan.reserve(m_tracks.size());
        QHash<QString, QSet<QString>> usedTargetsByDir;

        for (int i = 0; i < m_tracks.size(); ++i) {
            const QString oldPath = m_tracks[i].filePath;
            const QFileInfo oldFi(oldPath);
            const QString dirPath = oldFi.absolutePath();
            const QString oldName = oldFi.fileName();
            QString desired = computeTargetFileName(i);
            if (desired.isEmpty()) desired = oldName;

            // Disambiguate duplicate target filenames within the same directory
            QSet<QString> &usedSet = usedTargetsByDir[dirPath];
            if (usedSet.contains(desired.toLower())) {
                const QFileInfo dfi(desired);
                const QString base = dfi.completeBaseName();
                const QString ext = dfi.suffix();
                int suffixNum = 2;
                QString candidate;
                do {
                    candidate = ext.isEmpty()
                                    ? QStringLiteral("%1 (%2)").arg(base).arg(suffixNum++)
                                    : QStringLiteral("%1 (%2).%3").arg(base).arg(suffixNum++).arg(ext);
                } while (usedSet.contains(candidate.toLower()));
                desired = candidate;
            }
            usedSet.insert(desired.toLower());

            if (desired != oldName) {
                plan.append({i, oldPath, dirPath, oldName, desired, oldPath});
            }
        }

        // Phase 1: move any pending source whose target collides with another pending source (or is a case-only change) to a temp file
        QHash<QString, QSet<QString>> pendingSourceNamesByDir;
        for (const PendingFileRename &item : plan) {
            pendingSourceNamesByDir[item.oldDir].insert(item.oldName.toLower());
        }
        const qint64 pid = QCoreApplication::applicationPid();
        for (int p = 0; p < plan.size(); ++p) {
            PendingFileRename &item = plan[p];
            const bool collidesWithBatch = pendingSourceNamesByDir.value(item.oldDir).contains(item.targetName.toLower());
            if (!collidesWithBatch) continue;
            const QString ext = QFileInfo(item.oldName).suffix();
            const QString tmpName = ext.isEmpty()
                                        ? QStringLiteral(".bubez_ren_%1_%2").arg(pid).arg(item.trackIdx)
                                        : QStringLiteral(".bubez_ren_%1_%2.%3").arg(pid).arg(item.trackIdx).arg(ext);
            QString tmpOut, tmpErr;
            if (AudioProcessor::renameAudioFile(item.oldPath, tmpName, tmpOut, tmpErr)) {
                item.stagedPath = tmpOut;
            } else {
                fileRenameHadErrors = true;
                errors << QStringLiteral("%1: %2").arg(item.targetName, tmpErr);
                item.stagedPath.clear();
            }
        }

        // Phase 2: rename to final target names
        QHash<QString, QHash<QString, QString>> renamedByDir;
        for (const PendingFileRename &item : plan) {
            if (item.stagedPath.isEmpty()) continue;
            QString outNewPath;
            QString err;
            if (AudioProcessor::renameAudioFile(item.stagedPath, item.targetName, outNewPath, err)) {
                if (m_initialFilePath == item.oldPath) m_initialFilePath = outNewPath;
                m_tracks[item.trackIdx].filePath = outNewPath;
                m_tracks[item.trackIdx].customFileName.clear();
                renamedByDir[item.oldDir].insert(item.oldName.toLower(), item.targetName);
                fileRenameCount++;
                anyPathChanged = true;
            } else {
                // Restore temp file to its original path if final rename failed
                if (item.stagedPath != item.oldPath) {
                    QString restorePath, restoreErr;
                    AudioProcessor::renameAudioFile(item.stagedPath, item.oldName, restorePath, restoreErr);
                }
                fileRenameHadErrors = true;
                errors << QStringLiteral("%1: %2").arg(item.targetName, err);
            }
        }
        for (auto it = renamedByDir.cbegin(); it != renamedByDir.cend(); ++it) {
            playlistsUpdated += updatePlaylistsInDirectory(it.key(), it.value());
        }
    }

    // 3. Rename or move parent album directory ONLY when explicitly staged
    if (doRenameFolder) {
        const QString targetFolderName = computeTargetFolderName();
        const QDir albumDir = QFileInfo(m_tracks[0].filePath).dir();
        const QString oldDirName = albumDir.dirName();
        QDir parentDir = albumDir;
        if (parentDir.cdUp()) {
            const QString oldAbsDir = QDir::cleanPath(albumDir.absolutePath());
            const QString newAbsDir = QDir::cleanPath(parentDir.filePath(targetFolderName));
            const QString oldAbsPrefix = oldAbsDir + QLatin1Char('/');
            bool moveOk = false;
            if (QFileInfo::exists(newAbsDir)) {
                folderRenameHadErrors = true;
                errors << tr("Target folder '%1' already exists.").arg(targetFolderName);
            } else if (newAbsDir.startsWith(oldAbsPrefix)) {
                // Moving folder into a subdirectory whose top component equals oldDirName (e.g. Artist -> Artist/Year - Album)
                const QString tmpDirName = QStringLiteral(".bubez_dir_tmp_%1").arg(QCoreApplication::applicationPid());
                const QString tmpAbsDir = QDir::cleanPath(parentDir.filePath(tmpDirName));
                if (!QDir().rename(oldAbsDir, tmpAbsDir)) {
                    folderRenameHadErrors = true;
                    errors << tr("Could not move folder '%1' to '%2'.").arg(oldDirName, targetFolderName);
                } else {
                    const int slashIdx = targetFolderName.lastIndexOf(QLatin1Char('/'));
                    const QString subParentRel = (slashIdx > 0) ? targetFolderName.left(slashIdx) : QString();
                    if (!subParentRel.isEmpty() && !parentDir.mkpath(subParentRel)) {
                        QDir().rename(tmpAbsDir, oldAbsDir);
                        folderRenameHadErrors = true;
                        errors << tr("Could not create parent folder '%1'.").arg(subParentRel);
                    } else if (!QDir().rename(tmpAbsDir, newAbsDir)) {
                        if (!subParentRel.isEmpty()) parentDir.rmpath(subParentRel);
                        QDir().rename(tmpAbsDir, oldAbsDir);
                        folderRenameHadErrors = true;
                        errors << tr("Could not move folder '%1' to '%2'.").arg(oldDirName, targetFolderName);
                    } else {
                        moveOk = true;
                    }
                }
            } else if (targetFolderName.contains(QLatin1Char('/'))) {
                const int slashIdx = targetFolderName.lastIndexOf(QLatin1Char('/'));
                const QString subParentRel = targetFolderName.left(slashIdx);
                if (!subParentRel.isEmpty() && !parentDir.mkpath(subParentRel)) {
                    folderRenameHadErrors = true;
                    errors << tr("Could not create parent folder '%1'.").arg(subParentRel);
                } else {
                    moveOk = QDir().rename(oldAbsDir, newAbsDir);
                    if (!moveOk) {
                        folderRenameHadErrors = true;
                        errors << tr("Could not move folder '%1' to '%2'.").arg(oldDirName, targetFolderName);
                    }
                }
            } else {
                moveOk = parentDir.rename(oldDirName, targetFolderName);
                if (!moveOk) {
                    folderRenameHadErrors = true;
                    errors << tr("Could not rename folder '%1' to '%2'.").arg(oldDirName, targetFolderName);
                }
            }
            if (moveOk) {
                folderRenamed = true;
                anyPathChanged = true;
                for (AudioTrackItem &t : m_tracks) {
                    if (t.filePath.startsWith(oldAbsPrefix)) {
                        t.filePath = newAbsDir + QLatin1Char('/') + t.filePath.mid(oldAbsPrefix.size());
                    }
                }
                if (m_initialFilePath.startsWith(oldAbsPrefix)) {
                    m_initialFilePath = newAbsDir + QLatin1Char('/') + m_initialFilePath.mid(oldAbsPrefix.size());
                }
                if (!persistedCoverPath.isEmpty() && persistedCoverPath.startsWith(oldAbsPrefix)) {
                    persistedCoverPath = newAbsDir + QLatin1Char('/') + persistedCoverPath.mid(oldAbsPrefix.size());
                }
            }
        }
    }

    m_candidateFiles.clear();
    for (const AudioTrackItem &t : m_tracks) m_candidateFiles.append(t.filePath);

    m_btnSave->setEnabled(true);

    // Preserve unsaved state for any sub-operation that failed; only advance baselines for succeeded parts
    if (!folderRenameHadErrors) {
        m_initialFolderName = QFileInfo(m_tracks[0].filePath).dir().dirName();
        m_initialFolderPatternIdx = m_cmbFolderPattern->currentIndex();
        setFolderActionStaged(false);
        m_folderManuallyEdited = false;
        m_isUpdatingUi = true;
        m_txtDirectFolderName->setText(m_initialFolderName);
        m_isUpdatingUi = false;
    }
    if (!fileRenameHadErrors) {
        m_initialFilePatternIdx = m_cmbFilePattern->currentIndex();
        m_initialDiscPrefix = m_chkPrefixDiscNumber->isChecked();
        setFilesActionStaged(false);
    }
    if (!tagWriteHadErrors) {
        m_initialAlbumArtist = commonAlbumArtist;
        m_initialArtist = m_txtArtist->text().trimmed();
        m_initialAlbum = m_txtAlbum->text().trimmed();
        m_initialYear = m_txtYear->text().trimmed();
        m_initialGenre = m_txtGenre->text().trimmed();
        m_initialDisc = commonDisc;
        m_initialComment = m_txtComment->text().trimmed();
        m_initialCompilation = isCompilation;
        if (discEdited) m_hasMixedDiscs = false;
        if (albumArtistEdited) m_hasMixedAlbumArtists = false;
    }

    const bool hadCoverChange = doCover && (!tagWriteHadErrors || tagSuccessCount > 0 || trashedFolderCovers > 0);
    const bool wasRemoved = m_removeCover;
    if (!tagWriteHadErrors) {
        m_newCoverPath.clear();
        m_extraCoverPaths.clear();
        m_removeCover = false;
        m_appendNewCover = false;
        m_selectedCoverStreamIdx = -1;
        m_embeddedCoversTrackPath.clear();
    }

    // Persist "no cover available" preference (automatically cleared if a new cover was embedded)
    const bool embeddedNewCover = (doCover && !wasRemoved && !tagWriteHadErrors);
    bool desiredNoCoverExempt = m_chkNoCoverAvailable ? m_chkNoCoverAvailable->isChecked() : false;
    if (embeddedNewCover) {
        desiredNoCoverExempt = false;
        if (m_chkNoCoverAvailable) {
            m_isUpdatingUi = true;
            m_chkNoCoverAvailable->setChecked(false);
            m_isUpdatingUi = false;
        }
    }
    if (noCoverExemptChanged || embeddedNewCover) {
        const QString finalFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
        const QString finalAlbum = m_txtAlbum ? m_txtAlbum->text().trimmed() : m_initialAlbum;
        AudioProcessor::setAlbumCoverExempt(effectiveAlbumArtist(), finalAlbum, finalFolder, desiredNoCoverExempt);
        m_initialNoCoverExempt = desiredNoCoverExempt;
    }

    const bool desiredIgnoreWarnings = m_chkIgnoreWarnings ? m_chkIgnoreWarnings->isChecked() : false;
    if (ignoreWarningsChanged) {
        const QString finalFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
        const QString finalAlbum = m_txtAlbum ? m_txtAlbum->text().trimmed() : m_initialAlbum;
        AudioProcessor::setAlbumWarningsIgnored(effectiveAlbumArtist(), finalAlbum, finalFolder, desiredIgnoreWarnings);
        m_initialIgnoreWarnings = desiredIgnoreWarnings;
    }

    syncTrackEditorFromCurrentRow();
    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();

    if (anyPathChanged) emit pathsRenamed(m_initialFilePath, m_candidateFiles);
    if (hadCoverChange) emit coverArtChanged(wasRemoved ? QString() : persistedCoverPath);
    if (tagSuccessCount > 0 || anyPathChanged || trashedFolderCovers > 0 || noCoverExemptChanged || ignoreWarningsChanged) emit tagsSaved();

    if (errors.isEmpty()) {
        if (!m_headlessAutoBatch) {
            QStringList summary;
            if (tagSuccessCount > 0) summary << tr("%1 file(s) updated").arg(tagSuccessCount);
            if (trashedFolderCovers > 0) summary << tr("%1 folder cover file(s) moved to Trash").arg(trashedFolderCovers);
            if (fileRenameCount > 0) summary << tr("%1 files renamed").arg(fileRenameCount);
            if (playlistsUpdated > 0) summary << tr("%1 playlist(s) updated").arg(playlistsUpdated);
            if (folderRenamed) summary << tr("album folder renamed");
            if (noCoverExemptChanged) {
                summary << (desiredNoCoverExempt
                                ? tr("Album marked as having no cover art available")
                                : tr("Missing-cover warning re-enabled for this album"));
            }
            if (ignoreWarningsChanged) {
                summary << (desiredIgnoreWarnings
                                ? tr("Warnings ignored for this folder")
                                : tr("Warnings re-enabled for this folder"));
            }
            if (summary.isEmpty()) summary << tr("No disk changes were needed");
            FramelessDialog::showMessage(
                this,
                tr("Changes Applied"),
                summary.join(QStringLiteral("\n")),
                FramelessDialog::MessageSeverity::Info);
        }
        if (!m_isEmbedded) accept();
    } else if (!m_headlessAutoBatch) {
        FramelessDialog::showMessage(
            this,
            tr("Completed with Notices"),
            errors.join(QStringLiteral("\n")),
            FramelessDialog::MessageSeverity::Warning);
    }
}

