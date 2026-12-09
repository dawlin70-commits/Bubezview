#pragma once

#include "frameless_dialog.h"
#include <QImage>
#include <QSize>
#include <QString>
#include <QList>
#include <QPair>
#include "core/services/exif_parser.h"
#include "core/audio/audio_processor.h"

class QTabWidget;
class QLabel;
class QPushButton;

/**
 * @brief Unified property inspector dialog for files, folders, media, and images.
 * Displays general filesystem/MIME metadata and permissions for any item, adds
 * technical image metrics, camera EXIF parameters, and GPS location tabs for images,
 * and adds a dedicated Tags tab (plus stream properties) for audio and video files.
 */
class ImageInspectorDialog : public FramelessDialog {
    Q_OBJECT

public:
    /**
     * @brief Constructs the inspector dialog.
     * @param filePath Absolute path to the inspected file or folder.
     * @param image Optional already-loaded QImage instance (used for dimensions, format, and color depth).
     * @param parent Optional parent widget.
     * @param extraFields Optional additional key/value metadata rows (e.g. text lines/chars or PDF fields).
     */
    explicit ImageInspectorDialog(const QString &filePath,
                                  const QImage &image = QImage(),
                                  QWidget *parent = nullptr,
                                  const QList<QPair<QString, QString>> &extraFields = {});

private:
    /**
     * @brief Checks whether the given file path refers to a taggable audio or video media file.
     * @param filePath Absolute path to the file.
     * @return True if the file is an audio or video file supporting embedded metadata tags.
     */
    static bool isTaggableMediaFile(const QString &filePath);

    void setupUi();
    QWidget *createGeneralTab();
    QWidget *createCameraTab();
    QWidget *createGpsTab();
    QWidget *createTagsTab();

    QString m_filePath;
    QImage m_image;
    QSize m_imageSize;
    bool m_isImageFile = false;
    bool m_isMediaFile = false;
    ExifData m_exif;
    AudioMetadata m_mediaMeta;
    QList<QPair<QString, QString>> m_extraFields;

    QTabWidget *m_tabWidget = nullptr;
};
