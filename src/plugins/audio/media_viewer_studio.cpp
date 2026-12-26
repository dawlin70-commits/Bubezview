/**
 * @file media_viewer_studio.cpp
 * @brief MediaViewer menus, responsive audio layout, Audio Studio workspace bridge, tracklist drawer & libmpv events.
 */

#include "media_viewer.h"
#include "audio_trim_dialog.h"
#include "audio_tag_dialog.h"
#include "audio_processor.h"
#include "stereo_oscilloscope_widget.h"
#include "smooth_waveform_scrubber.h"
#include "vinyl_sleeve_widget.h"
#include "theme_manager.h"
#include "vector_icons.h"
#include <QAction>
#include <QApplication>
#include <QDebug>
#include <QFileDialog>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QPropertyAnimation>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>
#include <cstring>

void MediaViewer::showSpeedMenu()
{
    QMenu menu(this);
    const QList<double> speeds = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0};

    for (double s : speeds) {
        QAction *act = menu.addAction(QString("%1x").arg(s, 0, 'f', 2));
        act->setCheckable(true);
        act->setChecked(qFuzzyCompare(m_playbackRate, s));
        connect(act, &QAction::triggered, this, [this, s]() {
            setPlaybackSpeed(s);
        });
    }

    QPoint pos = m_btnSpeed->mapToGlobal(QPoint(0, -menu.sizeHint().height()));
    menu.exec(pos);
}

void MediaViewer::setEditMode(bool editMode)
{
    m_isEditMode = editMode;
    if (m_btnTags) m_btnTags->setVisible(editMode && m_isAudioOnly);
    if (m_btnTrim) m_btnTrim->setVisible(editMode && m_isAudioOnly);
    if (m_btnEqualizer) m_btnEqualizer->setVisible(editMode && m_isAudioOnly);
    if (m_audioOscilloscope) m_audioOscilloscope->setVisible(false);

    if (!editMode && isAudioStudioActive()) {
        switchAudioWorkspace(0);
    }
    if (!editMode && m_workspaceOverlay) {
        m_workspaceOverlay->hide();
        m_workspaceOverlay->setPixmap(QPixmap());
    }

    if (m_isAudioOnly) {
        const bool showPassivePlayer = !editMode && (m_currentWorkspaceIndex == 0);
        if (m_waveformContainer) {
            m_waveformContainer->setVisible(showPassivePlayer);
            m_waveformContainer->setFixedHeight(64);
        }
        if (m_controlsWidget) {
            m_controlsWidget->setVisible(showPassivePlayer);
            if (m_controlsWidget->layout()) {
                m_controlsWidget->layout()->setContentsMargins(12, 2, 12, 6);
            }
        }
        if (editMode && m_mpv && m_isPlaying) {
            int pause = 1;
            mpv_set_property(m_mpv, "pause", MPV_FORMAT_FLAG, &pause);
            updatePlaybackStateUi(false);
        }
    }
}

void MediaViewer::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_workspaceOverlay && m_workspaceOverlay->isVisible() && m_audioStackedWidget) {
        m_workspaceOverlay->setGeometry(m_audioStackedWidget->geometry());
    }
    if (m_isAudioOnly) {
        updateAudioResponsiveLayout();
    }
}

void MediaViewer::updateAudioResponsiveLayout(int forceW, int forceH)
{
    if (!m_isAudioOnly || !m_audioTopLayout || !m_metaCard || !m_vinylSleeveWidget) {
        return;
    }

    const int w = (forceW > 0) ? forceW : width();
    const int h = (forceH > 0) ? forceH : height();
    if (w <= 0) return;

    // Responsive Breakpoint: below 660px, transition smoothly from horizontal
    // (analog vinyl sleeve left, metadata right) to vertical stacked layout:
    // 1A: Album centered on top, metadata centered below.
    // 2B: Square album cover centered, vinyl disc fully retracted.
    // 3A: Adaptive priority badges (essential tags visible, secondary tags hidden in tight spaces).
    const bool isCompact = (w < 660);

    if (isCompact) {
        m_isCompactAudioLayout = true;
        m_audioTopLayout->setDirection(QBoxLayout::TopToBottom);
        m_audioTopLayout->setSpacing(4);

        if (m_audioCoverWidget && m_audioCoverWidget->layout()) {
            m_audioCoverWidget->layout()->setContentsMargins(12, 4, 12, 2);
        }

        // Option 2B: Centered square album cover without peeking vinyl disc
        m_vinylSleeveWidget->setCompactMode(true);
        m_vinylSleeveWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        const int maxCoverH = (h > 0 && h < 460) ? 120 : 150;
        m_vinylSleeveWidget->setMaximumSize(280, maxCoverH);
        m_vinylSleeveWidget->setMinimumSize(60, 60);
        m_audioTopLayout->setAlignment(m_vinylSleeveWidget, Qt::AlignHCenter);
        m_audioTopLayout->setAlignment(m_metaCard, Qt::Alignment());

        // Option 1A: Centered text alignments
        if (m_metaCard) {
            m_metaCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }
        if (m_metaLayout) {
            m_metaLayout->setAlignment(Qt::AlignCenter);
            m_metaLayout->setContentsMargins(0, 2, 0, 2);
            m_metaLayout->setSpacing(3);
        }

        if (m_audioQualityBadge) {
            m_audioQualityBadge->setAlignment(Qt::AlignCenter);
        }
        if (m_badgeLayout) {
            m_badgeLayout->setAlignment(Qt::AlignCenter);
            m_badgeLayout->setContentsMargins(0, 0, 0, 4);
        }

        if (m_audioTitleLabel) {
            m_audioTitleLabel->setAlignment(Qt::AlignCenter);
            m_audioTitleLabel->setStyleSheet(QStringLiteral("font-size: 15px; font-weight: bold; color: #ffffff; border: none; background: transparent; padding: 0px;"));
            m_audioTitleLabel->setMaximumHeight(48);
            m_audioTitleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }

        if (m_audioArtistLabel) {
            m_audioArtistLabel->setAlignment(Qt::AlignCenter);
            m_audioArtistLabel->setStyleSheet(QStringLiteral("font-size: 13px; font-weight: 600; color: #38bdf8; border: none; background: transparent; padding: 0px;"));
            m_audioArtistLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }

        if (m_audioAlbumLabel) {
            m_audioAlbumLabel->setAlignment(Qt::AlignCenter);
            m_audioAlbumLabel->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: normal; color: #cbd5e1; border: none; background: transparent; padding: 0px;"));
            m_audioAlbumLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }

        if (m_audioSpecsLabel) {
            m_audioSpecsLabel->setAlignment(Qt::AlignCenter);
            m_audioSpecsLabel->setStyleSheet(QStringLiteral("font-size: 10px; font-weight: normal; color: #64748b; border: none; background: transparent; padding-top: 1px;"));
            m_audioSpecsLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        }

        if (m_tagsBadgeLayout) {
            m_tagsBadgeLayout->setContentsMargins(0, 2, 0, 0);
        }
        if (m_tagsBadgeRow1Layout) m_tagsBadgeRow1Layout->setAlignment(Qt::AlignCenter);
        if (m_tagsBadgeRow2Layout) m_tagsBadgeRow2Layout->setAlignment(Qt::AlignCenter);

        // Adaptive tag health badges in compact height
        const bool lowHeight = (h > 0 && h < 420);
        const bool showRow2 = !lowHeight && (h >= 460);
        if (m_tagsBadgeContainer) {
            m_tagsBadgeContainer->setVisible(!lowHeight);
        }
        if (m_badgeTitle) m_badgeTitle->setVisible(!lowHeight && !m_badgeTitle->text().isEmpty());
        if (m_badgeArtist) m_badgeArtist->setVisible(!lowHeight && !m_badgeArtist->text().isEmpty());
        if (m_badgeAlbumArtist) m_badgeAlbumArtist->setVisible(!lowHeight && !m_badgeAlbumArtist->text().isEmpty());
        if (m_badgeDate) m_badgeDate->setVisible(showRow2 && !m_badgeDate->text().isEmpty());
        if (m_badgeGenre) m_badgeGenre->setVisible(showRow2 && !m_badgeGenre->text().isEmpty());
        if (m_badgeTrack) m_badgeTrack->setVisible(showRow2 && !m_badgeTrack->text().isEmpty());
        if (m_badgeTech) m_badgeTech->setVisible(false);

    } else {
        m_isCompactAudioLayout = false;
        m_audioTopLayout->setDirection(QBoxLayout::LeftToRight);
        m_audioTopLayout->setSpacing(14);

        if (m_audioCoverWidget && m_audioCoverWidget->layout()) {
            m_audioCoverWidget->layout()->setContentsMargins(16, 8, 16, 4);
        }

        // Wide mode: Analog Vinyl Sleeve on left + Grooved disc peeking out on right
        m_vinylSleeveWidget->setCompactMode(false);
        m_vinylSleeveWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
        m_vinylSleeveWidget->setMaximumSize(400, 280);
        m_vinylSleeveWidget->setMinimumSize(200, 130);
        m_audioTopLayout->setAlignment(m_vinylSleeveWidget, Qt::AlignVCenter);
        m_audioTopLayout->setAlignment(m_metaCard, Qt::AlignVCenter);

        if (m_metaCard) {
            m_metaCard->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        }
        if (m_metaLayout) {
            m_metaLayout->setAlignment(Qt::AlignVCenter);
            m_metaLayout->setContentsMargins(4, 8, 4, 8);
            m_metaLayout->setSpacing(6);
        }

        if (m_audioQualityBadge) {
            m_audioQualityBadge->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        }
        if (m_badgeLayout) {
            m_badgeLayout->setAlignment(Qt::AlignLeft);
            m_badgeLayout->setContentsMargins(0, 0, 0, 6);
        }

        if (m_audioTitleLabel) {
            m_audioTitleLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            m_audioTitleLabel->setStyleSheet(QStringLiteral("font-size: 21px; font-weight: bold; color: #ffffff; border: none; background: transparent; padding: 0px;"));
            m_audioTitleLabel->setMaximumHeight(58);
            m_audioTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        }

        if (m_audioArtistLabel) {
            m_audioArtistLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            m_audioArtistLabel->setStyleSheet(QStringLiteral("font-size: 14px; font-weight: 600; color: #38bdf8; border: none; background: transparent; padding: 0px;"));
            m_audioArtistLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        }

        if (m_audioAlbumLabel) {
            m_audioAlbumLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            m_audioAlbumLabel->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: normal; color: #cbd5e1; border: none; background: transparent; padding: 0px;"));
            m_audioAlbumLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        }

        if (m_audioSpecsLabel) {
            m_audioSpecsLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            m_audioSpecsLabel->setStyleSheet(QStringLiteral("font-size: 10px; font-weight: normal; color: #64748b; border: none; background: transparent; padding-top: 2px;"));
            m_audioSpecsLabel->setVisible(!m_audioSpecsLabel->text().isEmpty());
            m_audioSpecsLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        }

        if (m_tagsBadgeContainer) {
            m_tagsBadgeContainer->setVisible(true);
        }
        if (m_tagsBadgeLayout) {
            m_tagsBadgeLayout->setContentsMargins(0, 4, 0, 0);
        }
        if (m_tagsBadgeRow1Layout) m_tagsBadgeRow1Layout->setAlignment(Qt::AlignLeft);
        if (m_tagsBadgeRow2Layout) m_tagsBadgeRow2Layout->setAlignment(Qt::AlignLeft);

        // Restore all valid badges in wide mode
        if (m_badgeTitle) m_badgeTitle->setVisible(!m_badgeTitle->text().isEmpty());
        if (m_badgeArtist) m_badgeArtist->setVisible(!m_badgeArtist->text().isEmpty());
        if (m_badgeAlbumArtist) m_badgeAlbumArtist->setVisible(!m_badgeAlbumArtist->text().isEmpty());
        if (m_badgeDate) m_badgeDate->setVisible(!m_badgeDate->text().isEmpty());
        if (m_badgeGenre) m_badgeGenre->setVisible(!m_badgeGenre->text().isEmpty());
        if (m_badgeTrack) m_badgeTrack->setVisible(!m_badgeTrack->text().isEmpty());
        if (m_badgeTech) m_badgeTech->setVisible(!m_badgeTech->text().isEmpty());
    }

    if (m_audioCoverWidget) {
        m_audioCoverWidget->updateGeometry();
    }
    if (m_audioStackedWidget) {
        m_audioStackedWidget->updateGeometry();
    }
    updateGeometry();
}

void MediaViewer::switchAudioWorkspace(int targetIndex)
{
    if (!m_audioStackedWidget) return;
    if (targetIndex < 0 || targetIndex > 6) return;

    // Workspace 5 (Tags) is now a standalone core tool launched directly from the main bar
    if (targetIndex == 5) {
        openAudioTagDialog();
        return;
    }

    const int targetStackPage = (targetIndex == 0) ? 0 : 1;

    if (m_currentWorkspaceIndex == targetIndex && m_audioStackedWidget->currentIndex() == targetStackPage) {
        if (targetIndex >= 1 && targetIndex <= 4 && m_embeddedTrimDialog) {
            m_embeddedTrimDialog->setCurrentTabIndex(targetIndex - 1);
        } else if (targetIndex == 6 && m_embeddedTrimDialog) {
            m_embeddedTrimDialog->setCurrentTabIndex(4);
        }
        return;
    }

    // Capture previous page snapshot before switching (only if laid out with non-empty geometry)
    const bool canGrabSnapshot = isVisible() && m_audioStackedWidget->isVisible() &&
                                 m_audioStackedWidget->width() > 0 && m_audioStackedWidget->height() > 0;
    QPixmap oldPix = canGrabSnapshot ? m_audioStackedWidget->grab() : QPixmap();

    m_currentWorkspaceIndex = targetIndex;
    emit audioWorkspaceChanged(targetIndex);
    if (m_audioWorkspaceChangedCallback) m_audioWorkspaceChangedCallback(targetIndex);

    bool deferTrimLoad = false;

    if (m_isAudioOnly) {
        const bool showPassivePlayer = (targetIndex == 0);
        if (m_waveformContainer) m_waveformContainer->setVisible(showPassivePlayer);
        if (m_controlsWidget) m_controlsWidget->setVisible(showPassivePlayer);

        if (targetIndex == 0) {
            if (m_embeddedTrimDialog) {
                m_embeddedTrimDialog->stopStudioPreview();
            }
        } else {
            // Pause passive player when entering any editing workspace (1..4, 6)
            if (m_mpv && m_isPlaying) {
                int pause = 1;
                mpv_set_property(m_mpv, "pause", MPV_FORMAT_FLAG, &pause);
                updatePlaybackStateUi(false);
            }
            if ((targetIndex >= 1 && targetIndex <= 4) || targetIndex == 6) {
                if (m_embeddedTrimDialog) {
                    m_embeddedTrimDialog->setCurrentTabIndex(targetIndex == 6 ? 4 : targetIndex - 1);
                    if (!m_currentFilePath.isEmpty() && m_embeddedTrimDialog->currentFilePath() != m_currentFilePath) {
                        deferTrimLoad = true;
                    }
                }
            }
        }
    }

    // Switch to target page immediately before running heavy ffmpeg loading
    // so entering Audio Studio never freezes the UI transition.
    m_audioStackedWidget->setCurrentIndex(targetStackPage);

    if (deferTrimLoad) {
        const QString targetPath = m_currentFilePath;
        QPointer<MediaViewer> self(this);
        QTimer::singleShot(0, this, [self, targetPath]() {
            if (!self || !self->m_embeddedTrimDialog) return;
            if (self->m_currentFilePath != targetPath) return;
            if (self->m_embeddedTrimDialog->currentFilePath() == targetPath) return;
            self->m_embeddedTrimDialog->loadAudioFile(targetPath);
            if (self->m_currentWorkspaceIndex == 6) {
                self->m_embeddedTrimDialog->setCurrentTabIndex(4);
            }
        });
    }

    if (!isVisible()) {
        return;
    }

    // Cross-dissolve: fade out old snapshot overlay to reveal the live new page
    if (targetIndex == 0) {
        if (m_audioTransitionAnim) {
            m_audioTransitionAnim->stop();
            m_audioTransitionAnim = nullptr;
        }
        if (m_workspaceOverlay) {
            m_workspaceOverlay->hide();
            m_workspaceOverlay->setPixmap(QPixmap());
            m_workspaceOverlay->setGraphicsEffect(nullptr);
        }
    } else if (!oldPix.isNull() && m_workspaceOverlay) {
        m_workspaceOverlay->setPixmap(oldPix);
        m_workspaceOverlay->setGeometry(m_audioStackedWidget->geometry());
        m_workspaceOverlay->show();
        m_workspaceOverlay->raise();

        if (m_audioTransitionAnim) {
            QPropertyAnimation *oldAnim = m_audioTransitionAnim;
            m_audioTransitionAnim = nullptr;
            oldAnim->disconnect(this);
            oldAnim->stop();
            oldAnim->deleteLater();
        }

        auto *effect = new QGraphicsOpacityEffect(m_workspaceOverlay);
        m_workspaceOverlay->setGraphicsEffect(effect);

        auto *anim = new QPropertyAnimation(effect, "opacity", m_workspaceOverlay);
        m_audioTransitionAnim = anim;
        anim->setDuration(160);
        anim->setStartValue(1.0);
        anim->setEndValue(0.0);
        anim->setEasingCurve(QEasingCurve::InOutQuad);
        connect(anim, &QPropertyAnimation::finished, this, [this, anim]() {
            if (m_audioTransitionAnim == anim) {
                m_audioTransitionAnim = nullptr;
                if (m_workspaceOverlay) {
                    m_workspaceOverlay->hide();
                    m_workspaceOverlay->setGraphicsEffect(nullptr);
                }
            }
            anim->deleteLater();
        });
        anim->start();
    }
}

int MediaViewer::audioWorkspaceIndex() const
{
    return m_currentWorkspaceIndex;
}

void MediaViewer::openAudioTrimDialog()
{
    if (!m_isAudioOnly || m_currentFilePath.isEmpty()) return;
    switchAudioWorkspace(audioWorkspaceIndex() == 1 ? 0 : 1);
}

void MediaViewer::toggleAudioStudio()
{
    if (!m_isAudioOnly || m_currentFilePath.isEmpty()) return;
    if (isAudioStudioActive()) {
        switchAudioWorkspace(0);
    } else {
        switchAudioWorkspace(1);
    }
}

bool MediaViewer::isAudioStudioActive() const
{
    return m_currentWorkspaceIndex > 0;
}

void MediaViewer::toggleEqualizerDialog()
{
    switchAudioWorkspace(audioWorkspaceIndex() == 4 ? 0 : 4);
}

void MediaViewer::openAudioTagDialog()
{
    if (!m_isAudioOnly || m_currentFilePath.isEmpty()) return;
    if (m_audioSiblingFiles.isEmpty()) {
        scanAudioSiblings();
    }

    const bool wasPlaying = m_isPlaying;
    const QString oldPath = m_currentFilePath;
    QString renamedPath;
    bool siblingsUpdated = false;
    bool tagsUpdated = false;

    AudioTagDialog dlg(m_currentFilePath, m_audioSiblingFiles, this, false);
    connect(&dlg, &AudioTagDialog::pathsRenamed, this, [this, oldPath, &renamedPath, &siblingsUpdated](const QString &newCurrentPath, const QStringList &updatedSiblings) {
        if (!newCurrentPath.isEmpty() && newCurrentPath != oldPath) {
            renamedPath = newCurrentPath;
        }
        if (!updatedSiblings.isEmpty()) {
            m_audioSiblingFiles = updatedSiblings;
            siblingsUpdated = true;
        }
    });
    connect(&dlg, &AudioTagDialog::tagsSaved, this, [this, &tagsUpdated]() {
        tagsUpdated = true;
        updateAudioBadgeAndCover();
    });
    connect(&dlg, &AudioTagDialog::coverArtChanged, this, [this, &tagsUpdated](const QString &) {
        tagsUpdated = true;
        updateAudioBadgeAndCover();
    });

    dlg.exec();

    if (!renamedPath.isEmpty()) {
        if (wasPlaying) m_autoPlayNextLoad = true;
        emit trackChangeRequested(renamedPath);
    } else if ((siblingsUpdated || tagsUpdated) && m_tracklistDrawer && m_tracklistDrawer->isVisible()) {
        updateTracklistDrawer();
    }
}

void MediaViewer::undoActiveWorkspace()
{
    if (m_embeddedTrimDialog) {
        m_embeddedTrimDialog->undoLastEdit();
    }
}

void MediaViewer::resetAudioStudioEdits()
{
    if (m_embeddedTrimDialog) {
        m_embeddedTrimDialog->resetAll();
    }
}

bool MediaViewer::hasAudioStudioModifications() const
{
    return m_embeddedTrimDialog && m_embeddedTrimDialog->hasAnyModifications();
}

bool MediaViewer::saveAudioStudio()
{
    if (!m_embeddedTrimDialog) return false;
    const bool ok = m_embeddedTrimDialog->triggerOverwrite(false);
    if (ok && m_embeddedTrimDialog->savedFilePath() == m_currentFilePath) {
        // Refresh main player metadata and reload the updated audio file paused
        updateAudioBadgeAndCover();
        if (m_mpv && !m_currentFilePath.isEmpty()) {
            int pause = 1;
            mpv_set_property(m_mpv, "pause", MPV_FORMAT_FLAG, &pause);
            QByteArray pathUtf8 = m_currentFilePath.toUtf8();
            const char *cmd[] = {"loadfile", pathUtf8.constData(), "replace", nullptr};
            mpv_command(m_mpv, cmd);
            updatePlaybackStateUi(false);
        }
        if (m_waveformScrubber) {
            m_waveformScrubber->loadAudioWaveform(m_currentFilePath);
        }
    }
    return ok;
}

bool MediaViewer::saveAsAudioStudio()
{
    if (!m_embeddedTrimDialog) return false;
    return m_embeddedTrimDialog->triggerSaveAs();
}

void MediaViewer::loadWorkspaceMetadata(const QString &filePath)
{
    if (filePath.isEmpty()) return;

    if (((m_currentWorkspaceIndex >= 1 && m_currentWorkspaceIndex <= 4) || m_currentWorkspaceIndex == 6) && m_embeddedTrimDialog) {
        m_embeddedTrimDialog->loadAudioFile(filePath);
        m_embeddedTrimDialog->setCurrentTabIndex(m_currentWorkspaceIndex == 6 ? 4 : m_currentWorkspaceIndex - 1);
    }
}

void MediaViewer::toggleTracklistDrawer()
{
    if (!m_tracklistDrawer) return;
    bool willShow = !m_tracklistDrawer->isVisible();
    if (willShow) {
        updateTracklistDrawer();
    }
    m_tracklistDrawer->setVisible(willShow);
}

void MediaViewer::updateTracklistDrawer()
{
    if (!m_tracklistWidget) return;
    if (m_audioSiblingFiles.isEmpty() && !m_currentFilePath.isEmpty()) {
        scanAudioSiblings();
    }

    m_tracklistWidget->clear();
    int currentIndex = -1;

    for (int i = 0; i < m_audioSiblingFiles.size(); ++i) {
        const QString &path = m_audioSiblingFiles.at(i);
        QFileInfo fi(path);
        auto *item = new QListWidgetItem(m_tracklistWidget);
        item->setData(Qt::UserRole, path);
        item->setText(QString("%1. %2").arg(i + 1, 2, 10, QChar('0')).arg(fi.fileName()));
        item->setToolTip(path);
        if (path == m_currentFilePath) {
            currentIndex = i;
            item->setForeground(QBrush(QColor("#38bdf8")));
            QFont f = item->font();
            f.setBold(true);
            item->setFont(f);
        } else {
            item->setForeground(QBrush(QColor("#cbd5e1")));
        }
    }

    if (currentIndex >= 0) {
        m_tracklistWidget->setCurrentRow(currentIndex);
    }
}

void MediaViewer::processMpvEvents()
{
    if (!m_mpv) return;

    while (true) {
        mpv_event *event = mpv_wait_event(m_mpv, 0);
        if (event->event_id == MPV_EVENT_NONE) {
            break;
        }

        if (event->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            auto *prop = static_cast<mpv_event_property *>(event->data);
            handleMpvPropertyChange(prop);
        } else if (event->event_id == MPV_EVENT_END_FILE) {
            auto *endFile = static_cast<mpv_event_end_file *>(event->data);
            qDebug() << "[BubezView-Audio] MPV_EVENT_END_FILE reason:" << (endFile ? endFile->reason : -1) << "error:" << (endFile ? endFile->error : 0);
            if (endFile && endFile->reason == MPV_END_FILE_REASON_EOF) {
                if (m_isLooping) {
                    if (m_mpv) {
                        const char *seekCmd[] = {"seek", "0", "absolute", nullptr};
                        mpv_command(m_mpv, seekCmd);
                    }
                } else if (m_isAudioOnly && m_isAutoAdvance) {
                    // Track finished naturally while playing: auto-advance must continue playback
                    m_autoPlayNextLoad = true;
                    playNextTrack();
                } else {
                    stop();
                    m_positionMs = 0;
                    if (m_waveTimeLeftLabel) {
                        m_waveTimeLeftLabel->setText("0:00");
                    }
                    if (m_waveTimeRightLabel) {
                        m_waveTimeRightLabel->setText(QString("-%1").arg(formatTime(m_durationMs)));
                    }
                    if (m_audioOscilloscope) {
                        m_audioOscilloscope->setPlaybackPosition(0, m_durationMs);
                        m_audioOscilloscope->setPlaying(false);
                    }
                    if (m_waveformScrubber) {
                        m_waveformScrubber->setPlaybackPosition(0, m_durationMs);
                    }
                }
            } else {
                updatePlaybackStateUi(false);
            }
        } else if (event->event_id == MPV_EVENT_FILE_LOADED) {
            qDebug() << "[BubezView-Audio] MPV_EVENT_FILE_LOADED received!";
            int pause = (m_desiredPlayOnLoad && !(m_isAudioOnly && m_currentWorkspaceIndex > 0)) ? 0 : 1;
            mpv_set_property(m_mpv, "pause", MPV_FORMAT_FLAG, &pause);
            updatePlaybackStateUi(pause == 0);
        }
    }
}

void MediaViewer::handleMpvPropertyChange(mpv_event_property *prop)
{
    if (!prop || !prop->name) return;

    if (std::strcmp(prop->name, "time-pos") == 0) {
        if (prop->format == MPV_FORMAT_DOUBLE && prop->data) {
            double sec = *static_cast<double *>(prop->data);
            onPositionChanged(static_cast<qint64>(sec * 1000.0));
        }
    } else if (std::strcmp(prop->name, "duration") == 0) {
        if (prop->format == MPV_FORMAT_DOUBLE && prop->data) {
            double sec = *static_cast<double *>(prop->data);
            onDurationChanged(static_cast<qint64>(sec * 1000.0));
        }
    } else if (std::strcmp(prop->name, "pause") == 0) {
        if (prop->format == MPV_FORMAT_FLAG && prop->data) {
            int paused = *static_cast<int *>(prop->data);
            updatePlaybackStateUi(paused == 0);
        }
    } else if (std::strcmp(prop->name, "media-title") == 0) {
        if (m_isAudioOnly && prop->format == MPV_FORMAT_STRING && prop->data) {
            QString title = QString::fromUtf8(*static_cast<char **>(prop->data));
            if (!title.isEmpty() && m_audioTitleLabel) {
                m_audioTitleLabel->setText(title);
            }
        }
    } else if (std::strcmp(prop->name, "metadata") == 0) {
        if (m_isAudioOnly && prop->format == MPV_FORMAT_NODE && prop->data) {
            auto *node = static_cast<mpv_node *>(prop->data);
            if (node->format == MPV_FORMAT_NODE_MAP) {
                QString title, artist, album;
                for (int i = 0; i < node->u.list->num; ++i) {
                    const char *key = node->u.list->keys[i];
                    if (node->u.list->values[i].format != MPV_FORMAT_STRING) continue;
                    const char *val = node->u.list->values[i].u.string;
                    if (strcasecmp(key, "title") == 0) title = QString::fromUtf8(val);
                    else if (strcasecmp(key, "artist") == 0) artist = QString::fromUtf8(val);
                    else if (strcasecmp(key, "album") == 0) album = QString::fromUtf8(val);
                }
                if (!title.isEmpty() && m_audioTitleLabel) {
                    m_audioTitleLabel->setText(title);
                }
                if (!artist.isEmpty() && m_audioArtistLabel) {
                    m_audioArtistLabel->setText(artist);
                }
                if (!album.isEmpty() && m_audioAlbumLabel) {
                    m_audioAlbumLabel->setText(album);
                }
            }
        }
    }
}

void MediaViewer::onPositionChanged(qint64 position)
{
    // Ignore external updates while user is seeking
    if (m_isUserSeeking) {
        return;
    }

    m_positionMs = position;

    // 1. Only format and repaint timestamp text when the second changes
    qint64 currentSec = position / 1000;
    if (currentSec != m_lastReportedSec) {
        m_lastReportedSec = currentSec;
        if (m_waveTimeLeftLabel) {
            m_waveTimeLeftLabel->setText(formatTime(position));
        }
        if (m_waveTimeRightLabel) {
            qint64 remMs = qMax<qint64>(0, m_durationMs - position);
            m_waveTimeRightLabel->setText(QString("-%1").arg(formatTime(remMs)));
        }
    }

    // 2. Update oscilloscope & waveform scrubber progress
    if (m_audioOscilloscope) {
        m_audioOscilloscope->setPlaybackPosition(position, m_durationMs);
    }
    if (m_waveformScrubber) {
        m_waveformScrubber->setPlaybackPosition(position, m_durationMs);
    }
}

void MediaViewer::onDurationChanged(qint64 duration)
{
    m_durationMs = duration;
    if (m_waveTimeLeftLabel) {
        m_waveTimeLeftLabel->setText(formatTime(m_positionMs));
    }
    if (m_waveTimeRightLabel) {
        qint64 remMs = qMax<qint64>(0, duration - m_positionMs);
        m_waveTimeRightLabel->setText(QString("-%1").arg(formatTime(remMs)));
    }
    if (m_waveformScrubber) {
        m_waveformScrubber->setPlaybackPosition(m_positionMs, duration);
    }
    if (m_audioOscilloscope) {
        m_audioOscilloscope->setPlaybackPosition(m_positionMs, duration);
    }
}

QString MediaViewer::formatTime(qint64 ms) const
{
    qint64 totalSeconds = ms / 1000;
    qint64 minutes = totalSeconds / 60;
    qint64 seconds = totalSeconds % 60;

    if (minutes >= 60) {
        qint64 hours = minutes / 60;
        minutes = minutes % 60;
        return QString("%1:%2:%3")
            .arg(hours)
            .arg(minutes, 2, 10, QChar('0'))
            .arg(seconds, 2, 10, QChar('0'));
    }

    return QString("%1:%2")
        .arg(minutes, 2, 10, QChar('0'))
        .arg(seconds, 2, 10, QChar('0'));
}
