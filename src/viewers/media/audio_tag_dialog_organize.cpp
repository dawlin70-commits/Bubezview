/**
 * @file audio_tag_dialog_organize.cpp
 * @brief Album folder/file naming patterns, live previews, health badges, Title Case & batch save for AudioTagDialog.
 */

#include "audio_tag_dialog.h"
#include "theme_manager.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>

namespace {
constexpr int kFolderCustomTemplateIdx = 5;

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
            m_folderActionStaged = false;
            return;
        }
    }

    m_cmbFolderPattern->setCurrentIndex(1);
    if (m_customFolderContainer) m_customFolderContainer->setVisible(false);
    const QString suggested = computePatternFolderName(1);
    m_txtDirectFolderName->setText(suggested.isEmpty() ? curFolder : suggested);
    m_folderManuallyEdited = false;
    m_folderActionStaged = false;
}

void AudioTagDialog::autoDetectFilePattern()
{
    if (m_tracks.isEmpty()) return;

    int bestPattern = m_chkCompilation->isChecked() ? 2 : 0;
    bool bestDiscPrefix = false;
    int bestMatches = -1;

    for (bool discPref : {false, true}) {
        for (int p = 0; p < 4; ++p) {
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
        m_chkPrefixDiscNumber->setChecked(false);
    }
    m_filesActionStaged = false;
}

void AudioTagDialog::syncDirectFolderNameFromPattern()
{
    if (!m_txtDirectFolderName || !m_cmbFolderPattern) return;
    const QString target = computePatternFolderName(m_cmbFolderPattern->currentIndex());
    m_isUpdatingUi = true;
    m_txtDirectFolderName->setText(target.isEmpty() ? m_initialFolderName : target);
    m_isUpdatingUi = false;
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
    case 2:
        if (!year.isEmpty() && !album.isEmpty()) result = QStringLiteral("%1 - %2").arg(year, album);
        else result = album;
        break;
    case 3:
        result = artist;
        break;
    case 4:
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
        return sanitizePathComponent(m_txtDirectFolderName->text());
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
        QString disc = sanitizePathComponent(m_txtDisc ? m_txtDisc->text() : QString());
        if (disc.isEmpty()) disc = sanitizePathComponent(m_tracks[trackIndex].metadata.discNumber);
        if (disc.contains('/')) disc = disc.split('/').first().trimmed();
        bool discOk = false;
        const int discNum = disc.toInt(&discOk);
        const QString discPrefix = (discOk && discNum > 0) ? QString::number(discNum) : QStringLiteral("1");
        numStr = QStringLiteral("%1-%2").arg(discPrefix, numStr);
    }

    QString title;
    if (auto *titleItem = m_tableTracks->item(trackIndex, 1)) {
        title = sanitizePathComponent(titleItem->text());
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
    case 3: baseName = prefixDisc ? QStringLiteral("%1 - %2").arg(numStr, title) : title; break;
    default: baseName = QStringLiteral("%1 - %2").arg(numStr, title); break;
    }

    baseName = sanitizePathComponent(baseName);
    return ext.isEmpty() ? baseName : QStringLiteral("%1.%2").arg(baseName, ext);
}

bool AudioTagDialog::hasPendingFolderRename() const
{
    if (m_tracks.isEmpty()) return false;
    const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
    const QString targetFolder = computeTargetFolderName();
    return m_folderActionStaged && !targetFolder.isEmpty() && targetFolder != curFolder;
}

int AudioTagDialog::pendingFileRenameCount() const
{
    if (!m_filesActionStaged) return 0;
    int count = 0;
    for (int i = 0; i < m_tracks.size(); ++i) {
        if (QFileInfo(m_tracks[i].filePath).fileName().compare(computeTargetFileName(i), Qt::CaseInsensitive) != 0) count++;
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
        for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
            const AudioMetadata &orig = m_tracks[i].originalMetadata;
            if (m_tracks[i].metadata.comment.trimmed() != orig.comment.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 1)) {
                QString origTitle = orig.title.trimmed();
                if (origTitle.isEmpty()) origTitle = QFileInfo(m_tracks[i].filePath).completeBaseName().trimmed();
                if (it->text().trimmed() != origTitle) return true;
            }
            if (auto *it = m_tableTracks->item(i, 2); it && it->text().trimmed() != orig.artist.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 3); it && it->text().trimmed() != orig.album.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 4); it && it->text().trimmed() != orig.year.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 5); it && it->text().trimmed() != orig.genre.trimmed()) return true;
            if (auto *it = m_tableTracks->item(i, 0)) {
                QString origNum = orig.trackNumber.trimmed();
                if (origNum.contains('/')) origNum = origNum.split('/').first().trimmed();
                if (!origNum.isEmpty() && it->text().trimmed().toInt() != origNum.toInt()) return true;
            }
        }
    }
    return false;
}

void AudioTagDialog::updateLivePreviews()
{
    if (m_isUpdatingUi) return;
    m_isUpdatingUi = true;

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

            const bool differs = (!newName.isEmpty() && newName.compare(curName, Qt::CaseInsensitive) != 0);
            QString statusTxt = tr("OK");
            QColor statusCol(QStringLiteral("#94a3b8"));
            if (differs && m_filesActionStaged) {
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

    auto styleBadge = [](QPushButton *btn, const QString &state, bool active) {
        if (!btn) return;
        QString bg, fg, bd;
        if (state == QLatin1String("ok")) {
            bg = active ? QStringLiteral("rgba(34, 197, 94, 0.30)") : QStringLiteral("rgba(34, 197, 94, 0.14)");
            fg = QStringLiteral("#4ade80");
            bd = active ? QStringLiteral("#4ade80") : QStringLiteral("rgba(34, 197, 94, 0.40)");
        } else if (state == QLatin1String("warn")) {
            bg = active ? QStringLiteral("rgba(245, 158, 11, 0.30)") : QStringLiteral("rgba(245, 158, 11, 0.14)");
            fg = QStringLiteral("#fbbf24");
            bd = active ? QStringLiteral("#fbbf24") : QStringLiteral("rgba(245, 158, 11, 0.40)");
        } else {
            bg = active ? QStringLiteral("rgba(239, 68, 68, 0.30)") : QStringLiteral("rgba(239, 68, 68, 0.14)");
            fg = QStringLiteral("#f87171");
            bd = active ? QStringLiteral("#f87171") : QStringLiteral("rgba(239, 68, 68, 0.40)");
        }
        const QString borderWidth = active ? QStringLiteral("2px") : QStringLiteral("1px");
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: %2; border: %4 solid %3; "
            "border-radius: 12px; padding: 4px 11px; font-size: 11px; font-weight: 700; }"
            "QPushButton:hover { border-color: %2; }")
            .arg(bg, fg, bd, borderWidth));
    };

    const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
    if (hasPendingFolderRename()) {
        m_badgeFolder->setText(tr("Folder: Rename"));
        m_badgeFolder->setToolTip(tr("Album folder will be renamed to '%1' on Apply.").arg(computeTargetFolderName()));
        styleBadge(m_badgeFolder, QStringLiteral("warn"), m_activeSection == 0);
    } else if (folderMatchesAnyPreset(curFolder)) {
        m_badgeFolder->setText(tr("Folder: OK"));
        m_badgeFolder->setToolTip(tr("Folder name already matches a standard naming preset."));
        styleBadge(m_badgeFolder, QStringLiteral("ok"), m_activeSection == 0);
    } else {
        m_badgeFolder->setText(tr("Folder: To Uniform"));
        m_badgeFolder->setToolTip(tr("Folder name '%1' does not match the selected naming preset (suggested: '%2').")
                                      .arg(curFolder, computeTargetFolderName()));
        styleBadge(m_badgeFolder, QStringLiteral("warn"), m_activeSection == 0);
    }

    int filesDiff = 0;
    for (int i = 0; i < m_tracks.size(); ++i) {
        if (QFileInfo(m_tracks[i].filePath).fileName().compare(computeTargetFileName(i), Qt::CaseInsensitive) != 0) filesDiff++;
    }
    const int total = m_tracks.size();
    if (filesDiff == 0) {
        m_badgeFiles->setText(tr("Files: %1/%1 OK").arg(total));
        m_badgeFiles->setToolTip(tr("All %1 track filenames match the active naming pattern.").arg(total));
        styleBadge(m_badgeFiles, QStringLiteral("ok"), m_activeSection == 1);
    } else {
        m_badgeFiles->setText(tr("Files: %1 to rename").arg(filesDiff));
        m_badgeFiles->setToolTip(tr("%1 of %2 track filename(s) differ from the selected pattern. Open the Files tab to review.").arg(filesDiff).arg(total));
        styleBadge(m_badgeFiles, QStringLiteral("warn"), m_activeSection == 1);
    }

    int tagsComplete = 0;
    int missingTitle = 0, missingArtist = 0, missingAlbum = 0, missingYear = 0, missingTrackNum = 0;
    QSet<QString> uniqueAlbumsLower;
    QSet<QString> uniqueArtistsLower;
    QStringList sampleAlbums;
    for (int i = 0; i < total; ++i) {
        const QString tTitle = m_tableTracks->item(i, 1) ? m_tableTracks->item(i, 1)->text().trimmed() : QString();
        const QString tArtist = m_tableTracks->item(i, 2) ? m_tableTracks->item(i, 2)->text().trimmed() : QString();
        const QString tAlbum = m_tableTracks->item(i, 3) ? m_tableTracks->item(i, 3)->text().trimmed() : QString();
        const QString tYear = m_tableTracks->item(i, 4) ? m_tableTracks->item(i, 4)->text().trimmed() : QString();
        const QString tNum = m_tableTracks->item(i, 0) ? m_tableTracks->item(i, 0)->text().trimmed() : QString();

        const bool hasTitle = !tTitle.isEmpty();
        const bool hasArtist = !tArtist.isEmpty() || !effectiveAlbumArtist().isEmpty();
        const bool hasAlbum = !tAlbum.isEmpty();
        const bool hasYear = !tYear.isEmpty();
        if (!hasTitle) ++missingTitle;
        if (!hasArtist) ++missingArtist;
        if (!hasAlbum) ++missingAlbum;
        if (!hasYear) ++missingYear;
        if (tNum.isEmpty()) ++missingTrackNum;
        if (!tArtist.isEmpty()) uniqueArtistsLower.insert(tArtist.toLower());
        if (hasAlbum) {
            const QString low = tAlbum.toLower();
            if (!uniqueAlbumsLower.contains(low)) {
                uniqueAlbumsLower.insert(low);
                if (sampleAlbums.size() < 4) sampleAlbums << tAlbum;
            }
        }
        if (hasTitle && hasArtist && hasAlbum && hasYear) tagsComplete++;
    }
    const bool hasMixedAlbums = (uniqueAlbumsLower.size() >= 2);
    QStringList missingDetails;
    if (missingAlbum > 0) missingDetails << tr("album (%1)").arg(missingAlbum);
    if (missingArtist > 0) missingDetails << tr("artist (%1)").arg(missingArtist);
    if (missingTitle > 0) missingDetails << tr("title (%1)").arg(missingTitle);
    if (missingYear > 0) missingDetails << tr("year (%1)").arg(missingYear);
    if (missingTrackNum > 0) missingDetails << tr("track # (%1)").arg(missingTrackNum);

    if (tagsComplete == total && !hasMixedAlbums && missingTrackNum == 0) {
        m_badgeTags->setText(tr("Tags: %1/%1 Complete").arg(total));
        m_badgeTags->setToolTip(tr("All %1 tracks have consistent Title, Artist, Album, Year, and Track # tags.").arg(total));
        styleBadge(m_badgeTags, QStringLiteral("ok"), m_activeSection == 2);
    } else if (tagsComplete == total && hasMixedAlbums) {
        m_badgeTags->setText(tr("Tags: %1 Mixed Albums").arg(uniqueAlbumsLower.size()));
        m_badgeTags->setToolTip(
            tr("Tracks in this folder have %1 different Album tags (%2).\n"
               "Set one shared Album title (and check Compilation if needed) to keep the album together.")
                .arg(uniqueAlbumsLower.size())
                .arg(sampleAlbums.join(QStringLiteral(", "))));
        styleBadge(m_badgeTags, QStringLiteral("warn"), m_activeSection == 2);
    } else if (tagsComplete > 0 || missingTrackNum > 0) {
        m_badgeTags->setText(tr("Tags: %1/%2 Incomplete").arg(tagsComplete).arg(total));
        QString tip = tr("Missing fields: %1.").arg(missingDetails.join(QStringLiteral(", ")));
        if (hasMixedAlbums) {
            tip += QLatin1Char('\n') + tr("Also found %1 different Album tags (%2).")
                       .arg(uniqueAlbumsLower.size()).arg(sampleAlbums.join(QStringLiteral(", ")));
        }
        m_badgeTags->setToolTip(tip);
        styleBadge(m_badgeTags, QStringLiteral("warn"), m_activeSection == 2);
    } else {
        m_badgeTags->setText(tr("Tags: Missing"));
        m_badgeTags->setToolTip(tr("All %1 tracks are missing essential metadata (%2).\nUse 'Search Tags Online' or 'Auto-Fix Album' to populate them.")
                                    .arg(total).arg(missingDetails.join(QStringLiteral(", "))));
        styleBadge(m_badgeTags, QStringLiteral("err"), m_activeSection == 2);
    }

    int covCount = 0;
    for (const auto &t : m_tracks) {
        if (t.metadata.hasEmbeddedCover || t.originalHadCover) covCount++;
    }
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
    } else {
        m_badgeCover->setText(tr("Cover: Missing"));
        m_badgeCover->setToolTip(tr("No cover art is embedded inside the audio files. Open the Cover tab to browse a folder image or download one online."));
        styleBadge(m_badgeCover, QStringLiteral("err"), m_activeSection == 3);
    }

    // Populate the Album Health & Diagnosis card on the right side of the Folder tab
    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString colOk   = isLight ? QStringLiteral("#15803d") : QStringLiteral("#4ade80");
    const QString colWarn = isLight ? QStringLiteral("#b45309") : QStringLiteral("#fbbf24");
    const QString colErr  = isLight ? QStringLiteral("#b91c1c") : QStringLiteral("#f87171");

    const bool folderOk = !hasPendingFolderRename() && folderMatchesAnyPreset(curFolder);
    const bool tagsOk = (tagsComplete == total && !hasMixedAlbums && missingTrackNum == 0);
    const bool coverOk = (!m_newCoverPath.isEmpty() || (!m_removeCover && covCount == total));
    const bool hasFolderImageOnly = (covCount == 0 && !m_tracks.isEmpty() && !m_tracks[0].originalCover.isNull());

    if (m_lblDiagTags) {
        if (tagsOk) {
            m_lblDiagTags->setText(tr("✅ Tags complete and consistent across all %1 tracks.").arg(total));
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else if (hasMixedAlbums && uniqueArtistsLower.size() <= 1) {
            m_lblDiagTags->setText(
                tr("⚠️ Mixed album by the same artist (%1 different albums: %2) — click 'Unify as Compilation' or set one shared Album name.")
                    .arg(uniqueAlbumsLower.size())
                    .arg(sampleAlbums.join(QStringLiteral(", "))));
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (hasMixedAlbums) {
            m_lblDiagTags->setText(
                tr("⚠️ Multi-artist compilation (%1 artists, %2 different albums) — click 'Unify as Compilation' to assign one shared Album name.")
                    .arg(uniqueArtistsLower.size())
                    .arg(uniqueAlbumsLower.size()));
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (tagsComplete > 0 || missingTrackNum > 0) {
            m_lblDiagTags->setText(
                tr("⚠️ Incomplete tags — missing: %1. Use 'Auto-Fix Album' or edit in the Tags tab.")
                    .arg(missingDetails.join(QStringLiteral(", "))));
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else {
            m_lblDiagTags->setText(
                tr("❌ No tags found in audio files — click 'Search Tags Online' or 'Auto-Fix Album' to populate them."));
            m_lblDiagTags->setStyleSheet(QStringLiteral("color: %1;").arg(colErr));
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
        } else {
            m_lblDiagCover->setText(tr("❌ Cover art not found — search the web from the Cover tab or use 'Auto-Fix Album'."));
            m_lblDiagCover->setStyleSheet(QStringLiteral("color: %1;").arg(colErr));
        }
    }

    if (m_lblDiagFiles) {
        const QString targetFolder = computeTargetFolderName();
        if (hasMixedAlbums && !targetFolder.isEmpty() && targetFolder != curFolder) {
            m_lblDiagFiles->setText(
                tr("⚠️ Suggested folder '%1' only uses the first track's album — unify the Album tag first.")
                    .arg(targetFolder));
            m_lblDiagFiles->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        } else if (folderOk && filesDiff == 0) {
            m_lblDiagFiles->setText(tr("✅ Folder name and all %1 track filenames match the selected preset.").arg(total));
            m_lblDiagFiles->setStyleSheet(QStringLiteral("color: %1;").arg(colOk));
        } else {
            QStringList nameIssues;
            if (!folderOk) nameIssues << tr("folder name to uniform");
            if (filesDiff > 0) nameIssues << tr("%1 file(s) to rename").arg(filesDiff);
            m_lblDiagFiles->setText(tr("⚠️ Naming: %1.").arg(nameIssues.join(QStringLiteral(" • "))));
            m_lblDiagFiles->setStyleSheet(QStringLiteral("color: %1;").arg(colWarn));
        }
    }

    if (m_lblDiagAllOk) {
        const bool allGood = folderOk && filesDiff == 0 && tagsOk && coverOk;
        m_lblDiagAllOk->setVisible(allGood);
        if (allGood) {
            m_lblDiagAllOk->setText(tr("🎉 Everything is in order! Folder, files, tags, and cover art are ready."));
            m_lblDiagAllOk->setStyleSheet(QStringLiteral("color: %1; font-weight: 700; margin-top: 2px;").arg(colOk));
        }
    }

    if (m_btnUnifyCompilation) {
        m_btnUnifyCompilation->setVisible(hasMixedAlbums);
    }
}

void AudioTagDialog::onUnifyCompilationClicked()
{
    if (m_tracks.isEmpty()) return;

    const QString folderName = QFileInfo(m_tracks[0].filePath).dir().dirName();
    QString suggested = folderName;
    suggested.replace(QRegularExpression(QStringLiteral(R"(\[[^\]]*\])")), QStringLiteral(" "));
    suggested.replace(QRegularExpression(QStringLiteral(R"(\{[^\}]*\})")), QStringLiteral(" "));
    suggested.remove(QRegularExpression(
        QStringLiteral(R"(\b(?:flac|mp3|wav|ape|alac|aac|ogg|opus|dsd|sacd|lossless|hi-?res|24\s*bit|16\s*bit|320\s*kbps|vbr|cbr|remaster(?:ed)?|rip|eac)\b)"),
        QRegularExpression::CaseInsensitiveOption));
    suggested.replace(QRegularExpression(QStringLiteral(R"([_]+)")), QStringLiteral(" "));
    suggested = suggested.simplified();
    if (suggested.isEmpty()) suggested = folderName;

    bool ok = false;
    const QString chosenAlbum = FramelessDialog::getTextInput(
        this,
        tr("Unify as Compilation"),
        tr("Enter the single Album name to apply to all %1 tracks\n(suggested from the folder name):").arg(m_tracks.size()),
        suggested,
        false,
        &ok);
    if (!ok || chosenAlbum.trimmed().isEmpty()) return;

    const QString cleanAlbum = chosenAlbum.trimmed();
    m_isUpdatingUi = true;
    if (m_txtAlbum) m_txtAlbum->setText(cleanAlbum);
    if (m_chkCompilation) m_chkCompilation->setChecked(true);
    for (int i = 0; i < m_tracks.size() && i < m_tableTracks->rowCount(); ++i) {
        m_tracks[i].metadata.album = cleanAlbum;
        m_tracks[i].metadata.isCompilation = true;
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

    // When the user is actively viewing the Folder or Files tab, the currently selected
    // preset/target is immediately actionable on Apply without requiring a combo-box toggle.
    const QString curFolder = QFileInfo(m_tracks[0].filePath).dir().dirName();
    const QString targetFolder = computeTargetFolderName();
    const bool folderActionReady = hasPendingFolderRename() ||
        (m_activeSection == 0 && !targetFolder.isEmpty() && targetFolder != curFolder);
    if (folderActionReady) actions << tr("Folder");

    int fileRenames = pendingFileRenameCount();
    if (fileRenames == 0 && m_activeSection == 1) {
        for (int i = 0; i < m_tracks.size(); ++i) {
            if (QFileInfo(m_tracks[i].filePath).fileName().compare(computeTargetFileName(i), Qt::CaseInsensitive) != 0) fileRenames++;
        }
    }
    if (fileRenames > 0) actions << tr("%1 Files").arg(fileRenames);
    if (hasTagFieldChanges()) actions << tr("Tags");
    if (!m_newCoverPath.isEmpty()) actions << (m_trackEditMode ? tr("Track Cover") : tr("Album Cover"));
    else if (m_removeCover) actions << (m_trackEditMode ? tr("Remove Track Cover") : tr("Remove Album Cover"));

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
    const bool doSaveFolderCover = m_chkSaveFolderCover && m_chkSaveFolderCover->isChecked();
    const bool doRemoveFolderCover = m_chkRemoveFolderCover && m_chkRemoveFolderCover->isChecked();

    // Allow Apply to act directly on the active Folder or Files section even when the user
    // keeps the default naming preset without toggling the combo box first.
    bool doRenameFiles = (pendingFileRenameCount() > 0);
    if (!doRenameFiles && m_activeSection == 1) {
        for (int i = 0; i < m_tracks.size(); ++i) {
            if (QFileInfo(m_tracks[i].filePath).fileName().compare(computeTargetFileName(i), Qt::CaseInsensitive) != 0) {
                doRenameFiles = true;
                break;
            }
        }
    }
    const QString curFolderName = QFileInfo(m_tracks[0].filePath).dir().dirName();
    const QString targetFolderName = computeTargetFolderName();
    const bool doRenameFolder = hasPendingFolderRename() ||
        (m_activeSection == 0 && !targetFolderName.isEmpty() && targetFolderName != curFolderName);

    if (!doWriteTags && !doCover && !doRenameFiles && !doRenameFolder) {
        FramelessDialog::showMessage(
            this,
            tr("Nothing to Apply"),
            tr("No pending changes were detected."),
            FramelessDialog::MessageSeverity::Info);
        return;
    }

    m_btnSave->setEnabled(false);
    qApp->processEvents();

    const QString commonAlbumArtist = m_txtAlbumArtist->text().trimmed();
    const QString commonDisc = m_txtDisc->text().trimmed();
    const QString commonComment = m_txtComment ? m_txtComment->text().trimmed() : QString();
    const bool commentChanged = m_txtComment && (commonComment != m_initialComment.trimmed());
    const bool isCompilation = m_chkCompilation->isChecked();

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
    QStringList errors;

    const QPixmap newCoverPix = (!persistedCoverPath.isEmpty() && !m_removeCover)
                                    ? QPixmap(persistedCoverPath).scaled(240, 240, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                    : QPixmap();

    // 1. Write Tags and/or Cover Art
    if (doWriteTags || doCover) {
        for (int i = 0; i < m_tracks.size(); ++i) {
            const bool applyCoverToThisTrack = doCover && (!m_trackEditMode || i == m_currentTrackIdx);
            if (!doWriteTags && !applyCoverToThisTrack) continue;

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
                if (commonAlbumArtist != m_initialAlbumArtist.trimmed() || !commonAlbumArtist.isEmpty()) {
                    updated.albumArtist = commonAlbumArtist;
                }
                if (commonDisc != m_initialDisc.trimmed() || !commonDisc.isEmpty()) {
                    updated.discNumber = commonDisc;
                }
                if (!m_trackEditMode && commentChanged) updated.comment = commonComment;
                updated.isCompilation = isCompilation;
            }

            const QString coverToApply = (applyCoverToThisTrack && !m_removeCover) ? persistedCoverPath : QString();
            const bool stripCover = (applyCoverToThisTrack && m_removeCover);
            int targetCoverStream = -1;
            if (!coverToApply.isEmpty()) {
                targetCoverStream = m_appendNewCover ? -2 : (m_selectedCoverStreamIdx >= 0 ? m_selectedCoverStreamIdx : -1);
            } else if (stripCover && m_selectedCoverStreamIdx >= 0 && m_embeddedCovers.size() > 1) {
                targetCoverStream = m_selectedCoverStreamIdx;
            }

            if (AudioProcessor::writeMetadata(track.filePath, updated, coverToApply, stripCover, targetCoverStream)) {
                if (!coverToApply.isEmpty()) {
                    updated.hasEmbeddedCover = true;
                    if (!m_appendNewCover && (targetCoverStream <= 0)) {
                        track.originalCover = newCoverPix;
                    }
                    track.originalHadCover = true;
                    // Append any additional staged folder images (back cover, disc, booklet scans)
                    for (const QString &extraImg : m_extraCoverPaths) {
                        if (!extraImg.isEmpty() && QFileInfo::exists(extraImg)) {
                            AudioProcessor::writeMetadata(track.filePath, updated, extraImg, false, -2);
                        }
                    }
                } else if (stripCover) {
                    const bool removedOnlySecondary = (targetCoverStream >= 0 && m_embeddedCovers.size() > 1);
                    if (!removedOnlySecondary) {
                        updated.hasEmbeddedCover = false;
                        track.originalCover = QPixmap();
                        track.originalHadCover = false;
                    }
                }
                track.metadata = updated;
                track.originalMetadata = updated;
                tagSuccessCount++;
            } else {
                errors << tr("Failed to write tags for %1").arg(QFileInfo(track.filePath).fileName());
            }
        }
    }

    // 2. Rename individual audio files ONLY when staged in the Files tab
    int playlistsUpdated = 0;
    if (doRenameFiles) {
        QHash<QString, QHash<QString, QString>> renamedByDir;
        for (int i = 0; i < m_tracks.size(); ++i) {
            const QString oldPath = m_tracks[i].filePath;
            const QFileInfo oldFi(oldPath);
            const QString oldName = oldFi.fileName();
            const QString newName = computeTargetFileName(i);
            if (newName.isEmpty() || oldName.compare(newName, Qt::CaseInsensitive) == 0) continue;

            QString outNewPath;
            QString err;
            if (AudioProcessor::renameAudioFile(oldPath, newName, outNewPath, err)) {
                if (m_initialFilePath == oldPath) m_initialFilePath = outNewPath;
                m_tracks[i].filePath = outNewPath;
                m_tracks[i].customFileName.clear();
                renamedByDir[oldFi.absolutePath()].insert(oldName.toLower(), newName);
                fileRenameCount++;
                anyPathChanged = true;
            } else {
                errors << QStringLiteral("%1: %2").arg(newName, err);
            }
        }
        for (auto it = renamedByDir.cbegin(); it != renamedByDir.cend(); ++it) {
            playlistsUpdated += updatePlaylistsInDirectory(it.key(), it.value());
        }
    }

    // 3. Rename parent album directory ONLY when staged in the Folder tab
    if (doRenameFolder) {
        const QString targetFolderName = computeTargetFolderName();
        const QDir albumDir = QFileInfo(m_tracks[0].filePath).dir();
        const QString oldDirName = albumDir.dirName();
        QDir parentDir = albumDir;
        if (parentDir.cdUp()) {
            const QString oldAbsDir = albumDir.absolutePath();
            const QString newAbsDir = parentDir.filePath(targetFolderName);
            if (QFileInfo::exists(newAbsDir)) {
                errors << tr("Target folder '%1' already exists.").arg(targetFolderName);
            } else if (parentDir.rename(oldDirName, targetFolderName)) {
                folderRenamed = true;
                anyPathChanged = true;
                for (AudioTrackItem &t : m_tracks) {
                    if (t.filePath.startsWith(oldAbsDir)) {
                        t.filePath = newAbsDir + t.filePath.mid(oldAbsDir.size());
                    }
                }
                if (m_initialFilePath.startsWith(oldAbsDir)) {
                    m_initialFilePath = newAbsDir + m_initialFilePath.mid(oldAbsDir.size());
                }
                if (!persistedCoverPath.isEmpty() && persistedCoverPath.startsWith(oldAbsDir)) {
                    persistedCoverPath = newAbsDir + persistedCoverPath.mid(oldAbsDir.size());
                }
            } else {
                errors << tr("Could not rename folder '%1' to '%2'.").arg(oldDirName, targetFolderName);
            }
        }
    }

    m_candidateFiles.clear();
    for (const AudioTrackItem &t : m_tracks) m_candidateFiles.append(t.filePath);

    m_btnSave->setEnabled(true);

    m_initialFolderName = QFileInfo(m_tracks[0].filePath).dir().dirName();
    m_initialFolderPatternIdx = m_cmbFolderPattern->currentIndex();
    m_initialFilePatternIdx = m_cmbFilePattern->currentIndex();
    m_initialDiscPrefix = m_chkPrefixDiscNumber->isChecked();
    m_initialAlbumArtist = commonAlbumArtist;
    m_initialArtist = m_txtArtist->text().trimmed();
    m_initialAlbum = m_txtAlbum->text().trimmed();
    m_initialYear = m_txtYear->text().trimmed();
    m_initialGenre = m_txtGenre->text().trimmed();
    m_initialDisc = commonDisc;
    m_initialComment = m_txtComment->text().trimmed();
    m_initialCompilation = isCompilation;
    m_folderActionStaged = false;
    m_filesActionStaged = false;
    m_folderManuallyEdited = false;

    const bool hadCoverChange = doCover;
    const bool wasRemoved = m_removeCover;
    m_newCoverPath.clear();
    m_extraCoverPaths.clear();
    m_removeCover = false;
    m_appendNewCover = false;
    m_selectedCoverStreamIdx = -1;
    m_embeddedCoversTrackPath.clear();

    m_isUpdatingUi = true;
    m_txtDirectFolderName->setText(m_initialFolderName);
    m_isUpdatingUi = false;

    syncTrackEditorFromCurrentRow();
    updateCoverPreview();
    updateLivePreviews();
    checkIfModified();

    if (anyPathChanged) emit pathsRenamed(m_initialFilePath, m_candidateFiles);
    if (hadCoverChange) emit coverArtChanged(wasRemoved ? QString() : persistedCoverPath);
    if (tagSuccessCount > 0 || anyPathChanged || trashedFolderCovers > 0) emit tagsSaved();

    if (errors.isEmpty()) {
        if (!m_headlessAutoBatch) {
            QStringList summary;
            if (tagSuccessCount > 0) summary << tr("%1 file(s) updated").arg(tagSuccessCount);
            if (trashedFolderCovers > 0) summary << tr("%1 folder cover file(s) moved to Trash").arg(trashedFolderCovers);
            if (fileRenameCount > 0) summary << tr("%1 files renamed").arg(fileRenameCount);
            if (playlistsUpdated > 0) summary << tr("%1 playlist(s) updated").arg(playlistsUpdated);
            if (folderRenamed) summary << tr("album folder renamed");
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

