/**
 * @file folder_organize_wizard.cpp
 * @brief Implementation of FolderOrganizeWizard: Macro-categories → Continuous Event/Folder Preview & Save.
 */

#include "folder_organize_wizard.h"
#include "folder_save_planner_page.h"
#include "studio_duplicates_gallery.h"
#include "video_tag_dialog.h"
#include "core/services/deep_content_search.h"
#include "core/services/exif_parser.h"
#include "core/services/gemini_location_service.h"
#include "core/services/geo_locator.h"
#include "ui/dialogs/gemini_api_key_dialog.h"
#include "core/audio/audio_processor.h"
#include "audio_tag_dialog.h"
#include "cover_selection_dialog.h"

#include <QProcess>
#include <QFormLayout>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QUrlQuery>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QRegularExpression>
#include <QPointer>
#include <QTextDocumentFragment>
#include <cstdio>

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLayout>
#include <QFrame>
#include <QHeaderView>
#include <QListView>
#include <QTreeWidget>
#include <QProgressBar>
#include <QScrollBar>
#include <QFileDialog>
#include <QDialog>
#include <QMenu>
#include <QShortcut>
#include <QCursor>
#include <QDateEdit>
#include <QRadioButton>
#include "theme_manager.h"
#include "ui/vector_icons.h"
#include <QClipboard>
#include <QDesktopServices>
#include <QDrag>
#include <QMimeData>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QPainterPath>
#include <QStyle>
#include <QApplication>
#include <QLocale>
#include <QUrl>
#include <QFileInfo>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QCryptographicHash>
#include <QMouseEvent>
#include <QShowEvent>
#include <QImageReader>
#include <QTransform>
#include <QPainter>
#include <QPainterPath>
#include <QStyledItemDelegate>
#include <QThreadPool>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QMetaObject>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace {

bool isSupportedImagePath(const QString &filePath)
{
    const QString ext = QFileInfo(filePath).suffix().toLower();
    static const QSet<QString> kImgExts = {
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"), QStringLiteral("webp"),
        QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("tif"), QStringLiteral("tiff"),
        QStringLiteral("avif"), QStringLiteral("heic"), QStringLiteral("heif"), QStringLiteral("svg")
    };
    return kImgExts.contains(ext);
}

// Compact responsive wrapping layout for clickable filter chips
class WizardChipFlowLayout : public QLayout {
public:
    explicit WizardChipFlowLayout(QWidget *parent = nullptr, int hSpace = 6, int vSpace = 6)
        : QLayout(parent), m_hSpace(hSpace), m_vSpace(vSpace)
    {
        setContentsMargins(0, 0, 0, 0);
    }

    ~WizardChipFlowLayout() override
    {
        while (QLayoutItem *it = takeAt(0)) delete it;
    }

    void addItem(QLayoutItem *item) override { m_items.append(item); }
    int count() const override { return m_items.size(); }
    QLayoutItem *itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem *takeAt(int index) override
    {
        return (index >= 0 && index < m_items.size()) ? m_items.takeAt(index) : nullptr;
    }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return doLayout(QRect(0, 0, width, 0), true); }
    void setGeometry(const QRect &rect) override
    {
        QLayout::setGeometry(rect);
        doLayout(rect, false);
    }
    QSize sizeHint() const override
    {
        const int w = (parentWidget() && parentWidget()->width() > 0) ? parentWidget()->width() : 260;
        return QSize(minimumSize().width(), qMax(minimumSize().height(), heightForWidth(w)));
    }
    QSize minimumSize() const override
    {
        QSize sz;
        for (const QLayoutItem *it : m_items) sz = sz.expandedTo(it->minimumSize());
        if (parentWidget() && parentWidget()->width() > 0) {
            sz.setHeight(qMax(sz.height(), heightForWidth(parentWidget()->width())));
        }
        return sz;
    }

private:
    int doLayout(const QRect &rect, bool testOnly) const
    {
        if (m_items.isEmpty()) return 0;
        int x = rect.x();
        int y = rect.y();
        int lineH = 0;
        for (QLayoutItem *it : m_items) {
            const QSize hint = it->sizeHint();
            int nextX = x + hint.width() + m_hSpace;
            if (nextX - m_hSpace > rect.right() + 1 && lineH > 0) {
                x = rect.x();
                y += lineH + m_vSpace;
                nextX = x + hint.width() + m_hSpace;
                lineH = 0;
            }
            if (!testOnly) it->setGeometry(QRect(QPoint(x, y), hint));
            x = nextX;
            lineH = qMax(lineH, hint.height());
        }
        return y + lineH - rect.y();
    }

    QList<QLayoutItem *> m_items;
    int m_hSpace = 6;
    int m_vSpace = 6;
};

void clearChipContainer(QWidget *host)
{
    if (!host) return;
    if (QLayout *lay = host->layout()) {
        while (QLayoutItem *it = lay->takeAt(0)) {
            if (QWidget *w = it->widget()) w->deleteLater();
            delete it;
        }
    }
}

QImage renderWizardThumb(const QString &filePath, const QSize &targetSize,
                         const QString &audioCoverHint = QString(),
                         bool audioHasEmbeddedCover = false)
{
    const QFileInfo fi(filePath);
    if (!fi.exists() || fi.isDir()) return QImage();

    // Audio files: prefer adjacent folder cover (fast, zero process), then embedded cover via ffmpeg, then styled badge
    if (FolderStudioEngine::isAudioExtension(fi.suffix().toLower())) {
        if (!audioCoverHint.isEmpty() && QFileInfo::exists(audioCoverHint)) {
            QImageReader reader(audioCoverHint);
            reader.setAutoTransform(true);
            if (reader.canRead()) {
                const QSize orig = reader.size();
                if (orig.isValid() && (orig.width() > targetSize.width() * 2 || orig.height() > targetSize.height() * 2)) {
                    reader.setScaledSize(orig.scaled(targetSize * 2, Qt::KeepAspectRatio));
                }
                const QImage img = reader.read();
                if (!img.isNull()) {
                    return img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
            }
        }
        if (audioHasEmbeddedCover) {
            // 1. Fast pure-C++ extraction (ID3v2 APIC/PIC, FLAC PICTURE, MP4 covr) — <1ms, zero process spawn
            const QByteArray rawBytes = FolderStudioEngine::extractFastEmbeddedCoverBytes(filePath);
            if (!rawBytes.isEmpty()) {
                QImage img;
                if (img.loadFromData(rawBytes) && !img.isNull()) {
                    return img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
            }
            // 2. Fallback to ffmpeg for exotic containers (OGG/OPUS/WMA/etc.)
            if (AudioProcessor::isFfmpegAvailable()) {
                QProcess proc;
                proc.start(QStringLiteral("ffmpeg"), {
                    QStringLiteral("-v"), QStringLiteral("quiet"),
                    QStringLiteral("-i"), filePath,
                    QStringLiteral("-an"), QStringLiteral("-vcodec"), QStringLiteral("mjpeg"),
                    QStringLiteral("-frames:v"), QStringLiteral("1"),
                    QStringLiteral("-f"), QStringLiteral("image2pipe"), QStringLiteral("-")
                });
                if (proc.waitForFinished(1800) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
                    const QByteArray bytes = proc.readAllStandardOutput();
                    if (!bytes.isEmpty()) {
                        QImage img;
                        if (img.loadFromData(bytes) && !img.isNull()) {
                            return img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                        }
                    }
                } else if (proc.state() != QProcess::NotRunning) {
                    proc.kill();
                    proc.waitForFinished(500);
                }
            }
        }
        return renderStudioThumbnail(filePath, targetSize);
    }

    // Video files: extract a fast preview frame via ffmpeg (seek 1s, fallback 0s for short clips)
    if (FolderStudioEngine::isVideoExtension(fi.suffix().toLower())) {
        if (AudioProcessor::isFfmpegAvailable()) {
            const int maxSide = qMax(160, qMax(targetSize.width(), targetSize.height()) * 2);
            auto tryExtractFrame = [&](const QString &seekSec) -> QImage {
                QProcess proc;
                proc.start(QStringLiteral("ffmpeg"), {
                    QStringLiteral("-v"), QStringLiteral("quiet"),
                    QStringLiteral("-ss"), seekSec,
                    QStringLiteral("-i"), filePath,
                    QStringLiteral("-an"), QStringLiteral("-sn"), QStringLiteral("-dn"),
                    QStringLiteral("-frames:v"), QStringLiteral("1"),
                    QStringLiteral("-vf"), QStringLiteral("scale=%1:%1:force_original_aspect_ratio=decrease").arg(maxSide),
                    QStringLiteral("-vcodec"), QStringLiteral("mjpeg"),
                    QStringLiteral("-q:v"), QStringLiteral("5"),
                    QStringLiteral("-f"), QStringLiteral("image2pipe"), QStringLiteral("-")
                });
                if (proc.waitForFinished(2200) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
                    const QByteArray bytes = proc.readAllStandardOutput();
                    if (!bytes.isEmpty()) {
                        QImage img;
                        if (img.loadFromData(bytes) && !img.isNull()) {
                            return img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                        }
                    }
                } else if (proc.state() != QProcess::NotRunning) {
                    proc.kill();
                    proc.waitForFinished(400);
                }
                return QImage();
            };

            QImage frame = tryExtractFrame(QStringLiteral("1"));
            if (frame.isNull()) {
                frame = tryExtractFrame(QStringLiteral("0"));
            }
            if (!frame.isNull()) {
                return frame;
            }
        }
        return renderStudioThumbnail(filePath, targetSize);
    }

    if (isSupportedImagePath(filePath)) {
        QImageReader reader(filePath);
        reader.setAutoTransform(true);
        if (reader.canRead()) {
            const QSize orig = reader.size();
            if (orig.isValid() && (orig.width() > targetSize.width() * 2 || orig.height() > targetSize.height() * 2)) {
                reader.setScaledSize(orig.scaled(targetSize * 2, Qt::KeepAspectRatio));
            }
            QImage img = reader.read();
            if (!img.isNull()) {
                return img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
        }
    }
    return renderStudioThumbnail(filePath, targetSize);
}

QString audioHealthDot(AudioHealthLevel level)
{
    switch (level) {
    case AudioHealthLevel::Good:    return QStringLiteral("🟢");
    case AudioHealthLevel::Warning: return QStringLiteral("🟡");
    case AudioHealthLevel::Missing: return QStringLiteral("🔴");
    }
    return QStringLiteral("🔴");
}

QString audioClusterIcon(AudioClusterKind kind)
{
    switch (kind) {
    case AudioClusterKind::Album:       return QStringLiteral("💿");
    case AudioClusterKind::FolderGroup: return QStringLiteral("📁");
    case AudioClusterKind::Singles:     return QStringLiteral("🎵");
    case AudioClusterKind::Recordings:  return QStringLiteral("🎙");
    }
    return QStringLiteral("🎵");
}

QString audioHealthPillStyle(AudioHealthLevel level, bool asButton = false)
{
    const QString sel = asButton ? QStringLiteral("QPushButton") : QStringLiteral("QLabel");
    QString bg;
    QString hoverBg;
    QString col;
    QString brd;
    switch (level) {
    case AudioHealthLevel::Good:
        bg = QStringLiteral("rgba(34, 197, 94, 0.16)");
        hoverBg = QStringLiteral("rgba(34, 197, 94, 0.28)");
        col = QStringLiteral("#22c55e");
        brd = QStringLiteral("rgba(34, 197, 94, 0.35)");
        break;
    case AudioHealthLevel::Warning:
        bg = QStringLiteral("rgba(245, 158, 11, 0.16)");
        hoverBg = QStringLiteral("rgba(245, 158, 11, 0.28)");
        col = QStringLiteral("#f59e0b");
        brd = QStringLiteral("rgba(245, 158, 11, 0.35)");
        break;
    case AudioHealthLevel::Missing:
        bg = QStringLiteral("rgba(239, 68, 68, 0.16)");
        hoverBg = QStringLiteral("rgba(239, 68, 68, 0.28)");
        col = QStringLiteral("#ef4444");
        brd = QStringLiteral("rgba(239, 68, 68, 0.35)");
        break;
    }
    QString css = QStringLiteral("%1 { background: %2; color: %3; border: 1px solid %4; border-radius: 9px; padding: 1px 8px; font-size: 11px; font-weight: 600; }")
                      .arg(sel, bg, col, brd);
    if (asButton) {
        css += QStringLiteral(" QPushButton:hover { background: %1; }").arg(hoverBg);
    }
    return css;
}

struct SubcatDef {
    QString key;
    QString label;
};

SubcatDef classifyFileSubcategory(RenameCategoryFilter cat, const QString &extLower)
{
    if (cat == RenameCategoryFilter::Images) {
        static const QSet<QString> kPhotos = {
            QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("heic"), QStringLiteral("heif"),
            QStringLiteral("avif"), QStringLiteral("webp"), QStringLiteral("tif"), QStringLiteral("tiff"),
            QStringLiteral("dng"), QStringLiteral("cr2"), QStringLiteral("nef"), QStringLiteral("arw"),
            QStringLiteral("raf"), QStringLiteral("orf"), QStringLiteral("rw2")
        };
        static const QSet<QString> kGraphics = {
            QStringLiteral("png"), QStringLiteral("svg"), QStringLiteral("gif"), QStringLiteral("bmp"),
            QStringLiteral("ico")
        };
        if (kPhotos.contains(extLower)) return {QStringLiteral("photos"), QObject::tr("Photos")};
        if (kGraphics.contains(extLower)) return {QStringLiteral("graphics"), QObject::tr("PNG & Graphics")};
        return {QStringLiteral("other_img"), QObject::tr("Other Images")};
    }
    if (cat == RenameCategoryFilter::Documents) {
        if (extLower == QLatin1String("pdf")) return {QStringLiteral("pdf"), QObject::tr("PDF")};
        static const QSet<QString> kOffice = {
            QStringLiteral("doc"), QStringLiteral("docx"), QStringLiteral("docm"),
            QStringLiteral("dot"), QStringLiteral("dotx"), QStringLiteral("dotm"),
            QStringLiteral("xls"), QStringLiteral("xlsx"), QStringLiteral("xlsm"), QStringLiteral("xlsb"),
            QStringLiteral("xlt"), QStringLiteral("xltx"), QStringLiteral("xltm"),
            QStringLiteral("ppt"), QStringLiteral("pptx"), QStringLiteral("pptm"),
            QStringLiteral("pot"), QStringLiteral("potx"), QStringLiteral("potm"),
            QStringLiteral("pps"), QStringLiteral("ppsx"), QStringLiteral("ppsm"),
            QStringLiteral("odt"), QStringLiteral("ott"), QStringLiteral("ods"), QStringLiteral("ots"),
            QStringLiteral("odp"), QStringLiteral("otp"), QStringLiteral("odg"),
            QStringLiteral("rtf"), QStringLiteral("epub"), QStringLiteral("pub"), QStringLiteral("vsdx")
        };
        if (kOffice.contains(extLower)) return {QStringLiteral("office"), QObject::tr("Office")};
        return {QStringLiteral("text"), QObject::tr("Text & Code")};
    }
    if (cat == RenameCategoryFilter::Audio) {
        static const QSet<QString> kLossless = {
            QStringLiteral("flac"), QStringLiteral("wav"), QStringLiteral("alac"),
            QStringLiteral("aiff"), QStringLiteral("aif"), QStringLiteral("wv"),
            QStringLiteral("ape"), QStringLiteral("dsf"), QStringLiteral("dff")
        };
        static const QSet<QString> kModernLossy = {
            QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("ogg"),
            QStringLiteral("oga"), QStringLiteral("opus")
        };
        if (kLossless.contains(extLower)) return {QStringLiteral("lossless"), QObject::tr("Lossless (FLAC / WAV)")};
        if (extLower == QLatin1String("mp3")) return {QStringLiteral("mp3"), QObject::tr("MP3")};
        if (kModernLossy.contains(extLower)) return {QStringLiteral("lossy"), QObject::tr("M4A / AAC / OGG / OPUS")};
        return {QStringLiteral("other_audio"), QObject::tr("Other Audio")};
    }
    if (cat == RenameCategoryFilter::Video) {
        static const QSet<QString> kCommonVideo = {
            QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("mov"), QStringLiteral("m4v")
        };
        if (kCommonVideo.contains(extLower)) return {QStringLiteral("common_vid"), QObject::tr("MP4 / MKV / MOV")};
        return {QStringLiteral("other_vid"), QObject::tr("Other Video")};
    }
    if (cat == RenameCategoryFilter::Media) {
        if (FolderStudioEngine::isAudioExtension(extLower)) return {QStringLiteral("audio"), QObject::tr("Audio / Music")};
        return {QStringLiteral("video"), QObject::tr("Video")};
    }
    if (cat == RenameCategoryFilter::Archives) {
        if (extLower == QLatin1String("zip")) return {QStringLiteral("zip"), QObject::tr("ZIP")};
        static const QSet<QString> kTar = {
            QStringLiteral("tar"), QStringLiteral("gz"), QStringLiteral("tgz"),
            QStringLiteral("xz"), QStringLiteral("bz2"), QStringLiteral("zst")
        };
        if (kTar.contains(extLower)) return {QStringLiteral("tar"), QObject::tr("TAR / GZ / XZ")};
        static const QSet<QString> kRar7z = {QStringLiteral("7z"), QStringLiteral("rar")};
        if (kRar7z.contains(extLower)) return {QStringLiteral("rar7z"), QObject::tr("7Z / RAR")};
        return {QStringLiteral("other_arc"), QObject::tr("Other Archives")};
    }
    if (cat == RenameCategoryFilter::Other) {
        static const QSet<QString> kDiskImg = {
            QStringLiteral("iso"), QStringLiteral("dmg"), QStringLiteral("img"), QStringLiteral("vhd"), QStringLiteral("vdi")
        };
        static const QSet<QString> kInstallers = {
            QStringLiteral("appimage"), QStringLiteral("deb"), QStringLiteral("rpm"), QStringLiteral("flatpak"),
            QStringLiteral("flatpakref"), QStringLiteral("snap"), QStringLiteral("exe"), QStringLiteral("msi"),
            QStringLiteral("bin"), QStringLiteral("run"), QStringLiteral("pkg"), QStringLiteral("apk")
        };
        if (kDiskImg.contains(extLower)) return {QStringLiteral("disk_img"), QObject::tr("Disk Images (ISO / DMG)")};
        if (kInstallers.contains(extLower)) return {QStringLiteral("installers"), QObject::tr("Apps & Installers")};
        if (extLower.isEmpty()) return {QStringLiteral("no_ext"), QObject::tr("No Extension")};
        return {QStringLiteral("misc"), QObject::tr("Other Files")};
    }
    return {QStringLiteral("other"), QObject::tr("Other")};
}

// Lightweight BubezView gallery-style card delegate with checkbox, folder badge, quick Rotate, and Trash button
class WizardGalleryDelegate : public QStyledItemDelegate {
public:
    static constexpr int kRolePath = Qt::UserRole;
    static constexpr int kRoleSubtitle = Qt::UserRole + 1;
    static constexpr int kRoleThumb = Qt::UserRole + 2;
    static constexpr int kRoleExt = Qt::UserRole + 3;
    static constexpr int kRoleFolderBadge = Qt::UserRole + 4;
    static constexpr int kRoleCanRotate = Qt::UserRole + 5;

    explicit WizardGalleryDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    std::function<void()> onCheckChanged;
    std::function<void(const QString &)> onRotateSingle;
    std::function<void(const QString &)> onTrashSingle;
    std::function<void(const QString &)> onPreview;
    bool hideThumbnails = false;

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        return QSize(148, 162);
    }

    static QRect checkRectFor(const QRect &card)
    {
        return QRect(card.left() + 8, card.top() + 8, 18, 18);
    }

    static QRect rotateRectFor(const QRect &card)
    {
        return QRect(card.right() - 54, card.top() + 6, 22, 22);
    }

    static QRect trashRectFor(const QRect &card)
    {
        return QRect(card.right() - 28, card.top() + 6, 22, 22);
    }

    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override
    {
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);

        const QRect card = opt.rect.adjusted(2, 2, -2, -2);
        const bool hovered = (opt.state & QStyle::State_MouseOver);
        const bool checked = (idx.data(Qt::CheckStateRole).toInt() == Qt::Checked);

        const QColor baseBg = opt.palette.color(QPalette::Base);
        const bool isDark = baseBg.lightness() < 128;
        const QColor cardBg = checked
            ? (isDark ? QColor(37, 62, 92) : QColor(224, 242, 254))
            : (isDark ? baseBg.lighter(116) : QColor(248, 250, 252));
        const QColor borderColor = (checked || hovered)
            ? QColor(56, 189, 248)
            : (isDark ? QColor(255, 255, 255, 28) : QColor(15, 23, 42, 28));

        p->setPen(QPen(borderColor, (checked || hovered) ? 1.5 : 1.0));
        p->setBrush(cardBg);
        p->drawRoundedRect(card, 10, 10);

        const QRect thumbBox(card.left() + 8, card.top() + 30, card.width() - 16, 86);
        const QColor thumbBg = isDark ? QColor(20, 24, 32) : QColor(226, 232, 240);
        p->setPen(Qt::NoPen);
        p->setBrush(thumbBg);
        p->drawRoundedRect(thumbBox, 6, 6);

        const QPixmap pix = hideThumbnails ? QPixmap() : idx.data(kRoleThumb).value<QPixmap>();
        if (!pix.isNull()) {
            const QPixmap scaled = pix.scaled(thumbBox.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            const QRect target(
                thumbBox.center().x() - scaled.width() / 2,
                thumbBox.center().y() - scaled.height() / 2,
                scaled.width(), scaled.height());
            QPainterPath clip;
            clip.addRoundedRect(thumbBox, 6, 6);
            p->save();
            p->setClipPath(clip);
            p->drawPixmap(target, scaled);
            p->restore();
        } else {
            const QString ext = idx.data(kRoleExt).toString();
            p->setPen(isDark ? QColor(148, 163, 184) : QColor(71, 85, 105));
            QFont ef = opt.font;
            ef.setBold(true);
            ef.setPixelSize(11);
            p->setFont(ef);
            p->drawText(thumbBox, Qt::AlignCenter, ext.isEmpty() ? QStringLiteral("FILE") : ext);
        }

        // Visual destination folder badge overlaid at bottom of thumbnail when grouping into subfolders
        const QString folderBadge = idx.data(kRoleFolderBadge).toString();
        if (!folderBadge.isEmpty()) {
            QFont bf = opt.font;
            bf.setPixelSize(10);
            bf.setBold(true);
            p->setFont(bf);
            const QString pillText = p->fontMetrics().elidedText(
                QStringLiteral("📁 ") + folderBadge, Qt::ElideMiddle, thumbBox.width() - 12);
            const int pw = qMin(thumbBox.width() - 6, p->fontMetrics().horizontalAdvance(pillText) + 12);
            const QRect pillR(thumbBox.left() + 3, thumbBox.bottom() - 20, pw, 18);
            p->setPen(Qt::NoPen);
            p->setBrush(QColor(2, 132, 199, 225));
            p->drawRoundedRect(pillR, 5, 5);
            p->setPen(Qt::white);
            p->drawText(pillR, Qt::AlignCenter, pillText);
        }

        // Top-left selection checkbox
        const QRect chkR = checkRectFor(card);
        if (checked) {
            p->setPen(QPen(QColor(56, 189, 248), 1.5));
            p->setBrush(QColor(37, 99, 235));
            p->drawRoundedRect(chkR, 4, 4);
            p->setPen(QPen(Qt::white, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p->drawLine(chkR.left() + 4, chkR.center().y(), chkR.center().x() - 1, chkR.bottom() - 4);
            p->drawLine(chkR.center().x() - 1, chkR.bottom() - 4, chkR.right() - 4, chkR.top() + 5);
        } else {
            p->setPen(QPen(isDark ? QColor(148, 163, 184) : QColor(100, 116, 139), 1.4));
            p->setBrush(isDark ? QColor(15, 23, 42, 160) : QColor(255, 255, 255, 210));
            p->drawRoundedRect(chkR, 4, 4);
        }

        // Top-right quick Rotate 90° CW button (for rotatable images)
        if (idx.data(kRoleCanRotate).toBool()) {
            const QRect rotR = rotateRectFor(card);
            p->setPen(Qt::NoPen);
            p->setBrush(hovered ? QColor(56, 189, 248, 42) : QColor(148, 163, 184, 24));
            p->drawRoundedRect(rotR, 5, 5);
            const QColor rotStroke = hovered ? QColor(56, 189, 248) : (isDark ? QColor(148, 163, 184) : QColor(100, 116, 139));
            p->setPen(QPen(rotStroke, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p->setBrush(Qt::NoBrush);
            const QRectF arcR(rotR.left() + 5.0, rotR.top() + 5.0, 12.0, 12.0);
            // Draw ~270° clockwise arc with small arrowhead at top-right
            p->drawArc(arcR, 50 * 16, 260 * 16);
            const QPointF tip(arcR.right() - 1.5, arcR.top() + 3.2);
            p->drawLine(tip, QPointF(tip.x() - 3.6, tip.y() - 0.8));
            p->drawLine(tip, QPointF(tip.x() - 0.6, tip.y() - 3.6));
        }

        // Top-right quick Trash icon button
        const QRect trR = trashRectFor(card);
        p->setPen(Qt::NoPen);
        p->setBrush(hovered ? QColor(239, 68, 68, 42) : QColor(148, 163, 184, 24));
        p->drawRoundedRect(trR, 5, 5);
        const QColor trashStroke = hovered ? QColor(239, 68, 68) : (isDark ? QColor(148, 163, 184) : QColor(100, 116, 139));
        p->setPen(QPen(trashStroke, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p->setBrush(Qt::NoBrush);
        const int cx = trR.center().x();
        const int top = trR.top() + 5;
        p->drawLine(cx - 5, top + 2, cx + 5, top + 2);
        p->drawLine(cx - 2, top, cx + 2, top);
        p->drawRect(QRect(cx - 4, top + 2, 8, 9));
        p->drawLine(cx - 1, top + 4, cx - 1, top + 9);
        p->drawLine(cx + 2, top + 4, cx + 2, top + 9);

        // Filename & subtitle below thumbnail
        const QRect nameR(card.left() + 6, thumbBox.bottom() + 4, card.width() - 12, 16);
        const QRect subR(card.left() + 6, nameR.bottom() + 1, card.width() - 12, 14);
        const QColor textCol = opt.palette.color(QPalette::WindowText);
        const QColor subCol = isDark ? QColor(148, 163, 184) : QColor(100, 116, 139);

        QFont nf = opt.font;
        nf.setPixelSize(11);
        nf.setWeight(QFont::Medium);
        p->setFont(nf);
        p->setPen(textCol);
        const QString name = idx.data(Qt::DisplayRole).toString();
        // Elide on the right so the readable start of the filename is preserved instead of truncating it for the extension
        p->drawText(nameR, Qt::AlignHCenter | Qt::AlignVCenter,
                    p->fontMetrics().elidedText(name, Qt::ElideRight, nameR.width()));

        QFont sf = opt.font;
        sf.setPixelSize(10);
        p->setFont(sf);
        p->setPen(subCol);
        const QString sub = idx.data(kRoleSubtitle).toString();
        p->drawText(subR, Qt::AlignHCenter | Qt::AlignVCenter,
                    p->fontMetrics().elidedText(sub, Qt::ElideRight, subR.width()));

        p->restore();
    }

    bool editorEvent(QEvent *ev, QAbstractItemModel *model, const QStyleOptionViewItem &opt, const QModelIndex &idx) override
    {
        if (!ev || !model || !idx.isValid()) return false;
        if (ev->type() == QEvent::MouseButtonRelease) {
            auto *me = static_cast<QMouseEvent *>(ev);
            if (me->button() == Qt::LeftButton) {
                const QRect card = opt.rect.adjusted(2, 2, -2, -2);
                const QPoint pos = me->pos();
                if (trashRectFor(card).adjusted(-2, -2, 2, 2).contains(pos)) {
                    if (onTrashSingle) onTrashSingle(idx.data(kRolePath).toString());
                    return true;
                }
                if (idx.data(kRoleCanRotate).toBool() && rotateRectFor(card).adjusted(-2, -2, 2, 2).contains(pos)) {
                    if (onRotateSingle) onRotateSingle(idx.data(kRolePath).toString());
                    return true;
                }
                if (checkRectFor(card).adjusted(-4, -4, 4, 4).contains(pos)) {
                    const int cur = idx.data(Qt::CheckStateRole).toInt();
                    model->setData(idx, cur == Qt::Checked ? Qt::Unchecked : Qt::Checked, Qt::CheckStateRole);
                    if (onCheckChanged) onCheckChanged();
                    return true;
                }
            }
        } else if (ev->type() == QEvent::MouseButtonDblClick) {
            auto *me = static_cast<QMouseEvent *>(ev);
            if (me->button() == Qt::LeftButton) {
                const QRect card = opt.rect.adjusted(2, 2, -2, -2);
                const QPoint pos = me->pos();
                if (idx.data(kRoleCanRotate).toBool() && rotateRectFor(card).adjusted(-2, -2, 2, 2).contains(pos)) {
                    // Swallow double-click on the rotate button; the accompanying MouseButtonRelease already rotates once per click
                    return true;
                }
                if (!trashRectFor(card).adjusted(-2, -2, 2, 2).contains(pos)
                    && !checkRectFor(card).adjusted(-4, -4, 4, 4).contains(pos)) {
                    if (onPreview) onPreview(idx.data(kRolePath).toString());
                    return true;
                }
            }
        }
        return QStyledItemDelegate::editorEvent(ev, model, opt, idx);
    }
};

/**
 * @brief Displays a BubezView-themed modal information or warning dialog (Rule 8).
 */
void showThemedMessage(QWidget *parent, const QString &title, const QString &message, bool isWarning = false)
{
    FramelessDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.setResizable(false);
    dlg.setMinimumWidth(420);
    dlg.setMaximumWidth(520);

    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString textColor = isLight ? QStringLiteral("#1e293b") : QStringLiteral("#e2e8f0");

    QVBoxLayout *lay = dlg.contentLayout();
    lay->setContentsMargins(16, 12, 16, 14);
    lay->setSpacing(14);

    auto *lbl = new QLabel(message, &dlg);
    lbl->setWordWrap(true);
    lbl->setTextFormat(Qt::PlainText);
    lbl->setStyleSheet(QStringLiteral("color: %1; font-size: 13px;").arg(textColor));
    lay->addWidget(lbl);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *btnOk = new QPushButton(QObject::tr("OK"), &dlg);
    btnOk->setCursor(Qt::PointingHandCursor);
    btnOk->setMinimumHeight(32);
    btnOk->setMinimumWidth(88);
    btnOk->setDefault(true);
    btnOk->setStyleSheet(isWarning
        ? QStringLiteral("QPushButton { background: #d97706; color: #ffffff; border: none; border-radius: 8px; padding: 5px 16px; font-weight: 600; }"
                         "QPushButton:hover { background: #b45309; }")
        : QStringLiteral("QPushButton { background: #3b82f6; color: #ffffff; border: none; border-radius: 8px; padding: 5px 16px; font-weight: 600; }"
                         "QPushButton:hover { background: #2563eb; }"));
    QObject::connect(btnOk, &QPushButton::clicked, &dlg, &QDialog::accept);
    btnRow->addWidget(btnOk);
    lay->addLayout(btnRow);

    dlg.adjustSize();
    dlg.exec();
}

/**
 * @brief Displays a BubezView-themed confirmation dialog with optional "Don't ask again" checkbox (Rule 8).
 */
bool askThemedConfirm(QWidget *parent,
                      const QString &title,
                      const QString &message,
                      const QString &confirmText,
                      bool isDanger = false,
                      bool defaultConfirm = false,
                      bool *dontAskAgainOut = nullptr)
{
    FramelessDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.setResizable(false);
    dlg.setMinimumWidth(430);
    dlg.setMaximumWidth(540);

    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    const QString textColor = isLight ? QStringLiteral("#1e293b") : QStringLiteral("#e2e8f0");
    const QString secBg = isLight ? QStringLiteral("rgba(15, 23, 42, 0.06)") : QStringLiteral("rgba(255, 255, 255, 0.08)");
    const QString secHover = isLight ? QStringLiteral("rgba(15, 23, 42, 0.12)") : QStringLiteral("rgba(255, 255, 255, 0.15)");
    const QString borderCol = isLight ? QStringLiteral("rgba(148, 163, 184, 0.55)") : QStringLiteral("rgba(148, 163, 184, 0.28)");

    QVBoxLayout *lay = dlg.contentLayout();
    lay->setContentsMargins(16, 12, 16, 14);
    lay->setSpacing(12);

    auto *lbl = new QLabel(message, &dlg);
    lbl->setWordWrap(true);
    lbl->setTextFormat(Qt::PlainText);
    lbl->setStyleSheet(QStringLiteral("color: %1; font-size: 13px;").arg(textColor));
    lay->addWidget(lbl);

    QCheckBox *chkDontAsk = nullptr;
    if (dontAskAgainOut) {
        chkDontAsk = new QCheckBox(QObject::tr("Don't ask me again in this session"), &dlg);
        chkDontAsk->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(textColor));
        lay->addWidget(chkDontAsk);
    }

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *btnCancel = new QPushButton(QObject::tr("Cancel"), &dlg);
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setMinimumHeight(32);
    btnCancel->setMinimumWidth(90);
    btnCancel->setDefault(!defaultConfirm);
    btnCancel->setStyleSheet(QStringLiteral(
        "QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 5px 14px; font-weight: 500; }"
        "QPushButton:hover { background: %4; }"
    ).arg(secBg, textColor, borderCol, secHover));
    QObject::connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);

    auto *btnConfirm = new QPushButton(confirmText, &dlg);
    btnConfirm->setCursor(Qt::PointingHandCursor);
    btnConfirm->setMinimumHeight(32);
    btnConfirm->setMinimumWidth(100);
    btnConfirm->setDefault(defaultConfirm);
    btnConfirm->setStyleSheet(isDanger
        ? QStringLiteral("QPushButton { background: #dc2626; color: #ffffff; border: none; border-radius: 8px; padding: 5px 16px; font-weight: 600; }"
                         "QPushButton:hover { background: #b91c1c; }")
        : QStringLiteral("QPushButton { background: #3b82f6; color: #ffffff; border: none; border-radius: 8px; padding: 5px 16px; font-weight: 600; }"
                         "QPushButton:hover { background: #2563eb; }"));
    QObject::connect(btnConfirm, &QPushButton::clicked, &dlg, &QDialog::accept);

    btnRow->addWidget(btnCancel);
    btnRow->addWidget(btnConfirm);
    lay->addLayout(btnRow);

    dlg.adjustSize();
    const bool accepted = (dlg.exec() == QDialog::Accepted);
    if (accepted && dontAskAgainOut && chkDontAsk && chkDontAsk->isChecked()) {
        *dontAskAgainOut = true;
    }
    return accepted;
}

/**
 * @brief Renders a crisp, soft-duotone vector icon for a Folder Studio macro-category card.
 * @param cat Target macro-category.
 * @param color Primary stroke/tint color for the category.
 * @param size Target logical pixel size (rendered at 2x DPR for HiDPI displays).
 * @return Transparent QPixmap with the scaled duotone icon.
 */
QPixmap renderCategoryVectorIcon(RenameCategoryFilter cat, const QColor &color, int size = 32)
{
    const qreal dpr = 2.0;
    QPixmap pm(qRound(size * dpr), qRound(size * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    // Scale normalized 48x48 design space cleanly to any target logical size
    const qreal scaleFactor = static_cast<qreal>(size) / 48.0;
    p.scale(scaleFactor, scaleFactor);

    QColor softFill = color;
    softFill.setAlphaF(0.18);
    QColor midFill = color;
    midFill.setAlphaF(0.40);
    QColor strongFill = color;
    strongFill.setAlphaF(0.60);

    QPen pen(color, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);

    switch (cat) {
    case RenameCategoryFilter::Images: {
        p.setBrush(softFill);
        p.drawRoundedRect(QRectF(6, 10, 36, 28), 6, 6);

        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(QPointF(16.5, 18.5), 3.0, 3.0);

        QPainterPath mtn;
        mtn.moveTo(9, 35);
        mtn.lineTo(18.5, 25);
        mtn.lineTo(25.0, 31.5);
        mtn.lineTo(30.0, 26.0);
        mtn.lineTo(39.0, 35.0);
        mtn.closeSubpath();
        p.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(midFill);
        p.drawPath(mtn);
        break;
    }
    case RenameCategoryFilter::Documents: {
        QPainterPath doc;
        doc.moveTo(12, 7);
        doc.lineTo(28, 7);
        doc.lineTo(37, 16);
        doc.lineTo(37, 41);
        doc.lineTo(12, 41);
        doc.closeSubpath();
        p.setBrush(softFill);
        p.drawPath(doc);

        QPainterPath fold;
        fold.moveTo(28, 7);
        fold.lineTo(28, 16);
        fold.lineTo(37, 16);
        fold.closeSubpath();
        p.setBrush(midFill);
        p.drawPath(fold);

        p.setBrush(Qt::NoBrush);
        p.drawLine(QPointF(16, 23), QPointF(31, 23));
        p.drawLine(QPointF(16, 29), QPointF(31, 29));
        p.drawLine(QPointF(16, 35), QPointF(25, 35));
        break;
    }
    case RenameCategoryFilter::Audio: {
        p.setBrush(midFill);
        p.drawEllipse(QPointF(15.0, 34.0), 5.0, 4.2);
        p.drawEllipse(QPointF(33.0, 31.0), 5.0, 4.2);

        p.setBrush(Qt::NoBrush);
        QPen stemPen(color, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(stemPen);
        QPainterPath stems;
        stems.moveTo(20.0, 33.0);
        stems.lineTo(20.0, 13.0);
        stems.lineTo(38.0, 9.5);
        stems.lineTo(38.0, 30.0);
        p.drawPath(stems);
        p.drawLine(QPointF(20.0, 18.5), QPointF(38.0, 15.0));
        break;
    }
    case RenameCategoryFilter::Video: {
        p.setBrush(softFill);
        p.drawRoundedRect(QRectF(6, 10, 36, 28), 6, 6);

        QPainterPath tri;
        tri.moveTo(20.0, 17.0);
        tri.lineTo(32.0, 24.0);
        tri.lineTo(20.0, 31.0);
        tri.closeSubpath();
        p.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(strongFill);
        p.drawPath(tri);
        break;
    }
    case RenameCategoryFilter::Archives: {
        p.setBrush(softFill);
        p.drawRoundedRect(QRectF(8, 15, 32, 25), 4, 4);

        p.setBrush(midFill);
        p.drawRoundedRect(QRectF(6, 9, 36, 7), 2.5, 2.5);

        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(QRectF(20, 23, 8, 3.5), 1.5, 1.5);
        break;
    }
    default: {
        QPainterPath doc;
        doc.moveTo(12, 7);
        doc.lineTo(28, 7);
        doc.lineTo(37, 16);
        doc.lineTo(37, 41);
        doc.lineTo(12, 41);
        doc.closeSubpath();
        p.setBrush(softFill);
        p.drawPath(doc);

        QPainterPath fold;
        fold.moveTo(28, 7);
        fold.lineTo(28, 16);
        fold.lineTo(37, 16);
        fold.closeSubpath();
        p.setBrush(midFill);
        p.drawPath(fold);

        p.setBrush(Qt::NoBrush);
        QPainterPath lt;
        lt.moveTo(20, 25);
        lt.lineTo(16, 29);
        lt.lineTo(20, 33);
        p.drawPath(lt);
        QPainterPath gt;
        gt.moveTo(28, 25);
        gt.lineTo(32, 29);
        gt.lineTo(28, 33);
        p.drawPath(gt);
        break;
    }
    }
    return pm;
}

class WizardCategoryCard : public QPushButton {
public:
    WizardCategoryCard(RenameCategoryFilter cat, const QString &title, QWidget *parent = nullptr)
        : QPushButton(parent), m_cat(cat)
    {
        setObjectName(QStringLiteral("StudioCategoryCard"));
        setCursor(Qt::PointingHandCursor);
        setFixedSize(184, 126);
        setAccessibleName(title);

        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(12, 10, 12, 10);
        lay->setSpacing(4);

        m_lblTitle = new QLabel(title, this);
        m_lblTitle->setObjectName(QStringLiteral("StudioCatCardTitle"));
        m_lblTitle->setAlignment(Qt::AlignCenter);
        m_lblTitle->setAttribute(Qt::WA_TransparentForMouseEvents);
        lay->addWidget(m_lblTitle);

        lay->addStretch(1);

        m_lblIcon = new QLabel(this);
        m_lblIcon->setAlignment(Qt::AlignCenter);
        m_lblIcon->setFixedHeight(34);
        m_lblIcon->setAttribute(Qt::WA_TransparentForMouseEvents);
        lay->addWidget(m_lblIcon);

        lay->addStretch(1);

        m_lblStats = new QLabel(this);
        m_lblStats->setObjectName(QStringLiteral("StudioCatCardStats"));
        m_lblStats->setAlignment(Qt::AlignCenter);
        m_lblStats->setAttribute(Qt::WA_TransparentForMouseEvents);
        lay->addWidget(m_lblStats);

        m_lblExts = new QLabel(this);
        m_lblExts->setObjectName(QStringLiteral("StudioCatCardExts"));
        m_lblExts->setAlignment(Qt::AlignCenter);
        m_lblExts->setAttribute(Qt::WA_TransparentForMouseEvents);
        lay->addWidget(m_lblExts);

        refreshIcon();
    }

    void setCardData(const QString &title, const QString &stats, const QString &exts)
    {
        m_lblTitle->setText(title);
        setAccessibleName(title);
        m_lblStats->setText(stats);
        m_lblExts->setText(exts);
        m_lblExts->setVisible(!exts.isEmpty());
        refreshIcon();
    }

    QString cardTitle() const { return m_lblTitle ? m_lblTitle->text() : QString(); }

protected:
    void enterEvent(QEnterEvent *e) override
    {
        QPushButton::enterEvent(e);
        m_hovered = true;
        m_lblStats->setProperty("hovered", true);
        m_lblStats->style()->unpolish(m_lblStats);
        m_lblStats->style()->polish(m_lblStats);
        refreshIcon();
    }

    void leaveEvent(QEvent *e) override
    {
        QPushButton::leaveEvent(e);
        m_hovered = false;
        m_lblStats->setProperty("hovered", false);
        m_lblStats->style()->unpolish(m_lblStats);
        m_lblStats->style()->polish(m_lblStats);
        refreshIcon();
    }

    void changeEvent(QEvent *e) override
    {
        QPushButton::changeEvent(e);
        if (e->type() == QEvent::StyleChange || e->type() == QEvent::PaletteChange) {
            refreshIcon();
        }
    }

private:
    void refreshIcon()
    {
        if (!m_lblIcon) return;
        const bool isDark = ThemeManager::isDark(ThemeManager::effectivePreset(ThemeManager::currentPreset()));
        QColor baseCol;
        switch (m_cat) {
        case RenameCategoryFilter::Audio:
            baseCol = isDark ? QColor(QStringLiteral("#a78bfa")) : QColor(QStringLiteral("#7c3aed"));
            break;
        case RenameCategoryFilter::Images:
            baseCol = isDark ? QColor(QStringLiteral("#38bdf8")) : QColor(QStringLiteral("#0284c7"));
            break;
        case RenameCategoryFilter::Video:
            baseCol = isDark ? QColor(QStringLiteral("#fb7185")) : QColor(QStringLiteral("#e11d48"));
            break;
        case RenameCategoryFilter::Documents:
            baseCol = isDark ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#2563eb"));
            break;
        case RenameCategoryFilter::Archives:
            baseCol = isDark ? QColor(QStringLiteral("#fbbf24")) : QColor(QStringLiteral("#d97706"));
            break;
        default:
            baseCol = isDark ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#475569"));
            break;
        }
        const QColor col = m_hovered ? (isDark ? baseCol.lighter(115) : baseCol.darker(110)) : baseCol;
        m_lblIcon->setPixmap(renderCategoryVectorIcon(m_cat, col, 32));
    }

    RenameCategoryFilter m_cat;
    bool m_hovered = false;
    QLabel *m_lblTitle = nullptr;
    QLabel *m_lblIcon = nullptr;
    QLabel *m_lblStats = nullptr;
    QLabel *m_lblExts = nullptr;
};

} // namespace

FolderOrganizeWizard::FolderOrganizeWizard(QWidget *parent)
    : QWidget(parent)
    , m_aliveFlag(std::make_shared<std::atomic<bool>>(true))
    , m_cancelFlag(std::make_shared<std::atomic<bool>>(false))
    , m_dupCancelFlag(std::make_shared<std::atomic<bool>>(false))
    , m_thumbGeneration(std::make_shared<std::atomic<uint64_t>>(0))
    , m_sidebarDeepGeneration(std::make_shared<std::atomic<quint64>>(0))
{
    m_planRefreshTimer = new QTimer(this);
    m_planRefreshTimer->setSingleShot(true);
    m_planRefreshTimer->setInterval(220);
    connect(m_planRefreshTimer, &QTimer::timeout, this, &FolderOrganizeWizard::refreshGroupSavePreview);

    setupUi();
}

FolderOrganizeWizard::~FolderOrganizeWizard()
{
    if (m_aliveFlag) m_aliveFlag->store(false, std::memory_order_release);
    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    if (m_dupCancelFlag) m_dupCancelFlag->store(true, std::memory_order_relaxed);
    if (m_thumbGeneration) m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
}

QString FolderOrganizeWizard::defaultSiblingDestRoot() const
{
    if (m_currentFolder.isEmpty()) return QString();
    QDir d(m_currentFolder);
    if (d.cdUp()) return d.absolutePath();
    return m_currentFolder;
}

void FolderOrganizeWizard::setTargetFolder(const QString &folderPath)
{
    cancelOperations();

    QString canonical = QDir(folderPath).canonicalPath();
    if (canonical.isEmpty()) canonical = folderPath;
    m_currentFolder = canonical;
    m_destRootFolder.clear();
    m_thumbCache.clear();
    m_dragSourcePath.clear();
    m_dragSourceGroupId.clear();
    m_dragSourceList = nullptr;
    m_inventoryByCategory.clear();
    m_selectedMacroCategory = -1;
    m_selectedSubcatKeys.clear();
    m_activeSubcatFiles.clear();
    m_activeCategoryAllFiles.clear();
    m_categoryRecords.clear();
    m_activeWorkingFiles.clear();
    m_photoGroupView = PhotoGroupView::Events;
    m_audioGroupView = AudioGroupView::Folder;
    m_genericGroupView = GenericGroupView::Primary;
    if (m_comboSidebarView) {
        m_comboSidebarView->blockSignals(true);
        m_comboSidebarView->setCurrentIndex(0);
        m_comboSidebarView->blockSignals(false);
    }
    m_photoEvents.clear();
    m_selectedEventIds.clear();
    m_audioGroups.clear();
    m_selectedAudioGroupIds.clear();
    m_genericGroups.clear();
    m_selectedGenericGroupIds.clear();
    m_cachedDupGroups.clear();
    m_activePlan.clear();
    m_finalCleanupItems.clear();
    m_lastSavedDestDir.clear();
    m_remainingEntryPaths.clear();
    m_totalOrganizedInSession = 0;

    auto resetTile = [](QPushButton *tile) {
        if (!tile) return;
        tile->blockSignals(true);
        tile->setChecked(false);
        tile->setVisible(false);
        tile->blockSignals(false);
    };
    resetTile(m_tileCatImages);
    resetTile(m_tileCatDocs);
    resetTile(m_tileCatAudio);
    resetTile(m_tileCatVideo);
    resetTile(m_tileCatArchives);
    resetTile(m_tileCatOther);
    if (m_subcatPanel) m_subcatPanel->setVisible(false);
    if (m_subcatChipsHost) clearChipContainer(m_subcatChipsHost);
    if (m_btnStartWizard) {
        m_btnStartWizard->setEnabled(false);
        m_btnStartWizard->setText(tr("Next →"));
    }

    if (m_groupsSidebar) m_groupsSidebar->setVisible(false);
    resetSidebarSearch();
    setSidebarDropHighlight(nullptr);
    if (m_groupsList) m_groupsList->clear();
    if (m_btnSetLocation) m_btnSetLocation->setVisible(false);
    if (m_btnChangeDate) m_btnChangeDate->setVisible(false);
    if (m_btnEditAudioTags) m_btnEditAudioTags->setVisible(false);
    if (m_btnAutoOrganizeAudio) m_btnAutoOrganizeAudio->setVisible(false);
    if (m_btnEditVideoTags) m_btnEditVideoTags->setVisible(false);
    if (m_btnReviewDuplicates) m_btnReviewDuplicates->setVisible(false);

    if (m_dupGallery) {
        m_dupGallery->setBaseFolder(m_currentFolder);
        m_dupGallery->clearThumbCache();
        m_dupGallery->clear();
    }
    if (m_planGallery) {
        m_planGallery->clear();
        if (m_planGallery->verticalScrollBar()) m_planGallery->verticalScrollBar()->setValue(0);
    }
    if (m_groupedScroll && m_groupedScroll->verticalScrollBar()) m_groupedScroll->verticalScrollBar()->setValue(0);
    if (m_groupsList && m_groupsList->verticalScrollBar()) m_groupsList->verticalScrollBar()->setValue(0);
    clearGroupedPhotoSections();
    if (m_groupedScroll) m_groupedScroll->setVisible(false);
    if (m_planGallery) m_planGallery->setVisible(true);
    if (m_tableRemaining) m_tableRemaining->setRowCount(0);
    if (m_tableFinalCleanup) m_tableFinalCleanup->setRowCount(0);

    if (m_pages) m_pages->setCurrentIndex(0);
    updateHeaderBreadcrumb();
    refreshUndoState();

    if (!m_currentFolder.isEmpty()) {
        startInventoryScan();
    }
}

bool FolderOrganizeWizard::needsInventoryRefresh(const QString &canonicalFolder) const
{
    if (m_currentFolder.isEmpty() || m_currentFolder != canonicalFolder) return true;
    if (!m_isBusy && m_inventoryByCategory.isEmpty()) return true;
    return false;
}

void FolderOrganizeWizard::cancelOperations()
{
    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    if (m_dupCancelFlag) m_dupCancelFlag->store(true, std::memory_order_relaxed);
    m_dupCancelFlag = std::make_shared<std::atomic<bool>>(false);
    if (m_thumbGeneration) m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    if (m_dupGallery) m_dupGallery->cancelThumbnailLoads();
    if (m_thumbScrollTimer) m_thumbScrollTimer->stop();
    if (m_planRefreshTimer) m_planRefreshTimer->stop();
    m_isBusy = false;
    setWizardStatus(false, tr("Ready"));
}

void FolderOrganizeWizard::setOnFolderModified(std::function<void()> cb)
{
    m_onFolderModified = std::move(cb);
}

void FolderOrganizeWizard::setOnPreviewFileRequested(std::function<void(const QString &, const QStringList &)> cb)
{
    m_onPreviewFileRequested = std::move(cb);
}

void FolderOrganizeWizard::setOnStatusChanged(std::function<void(bool, const QString &)> cb)
{
    m_onStatusChanged = std::move(cb);
}

void FolderOrganizeWizard::setOnOpenFolderRequested(std::function<void(const QString &)> cb)
{
    m_onOpenFolderRequested = std::move(cb);
}

void FolderOrganizeWizard::refreshUndoState()
{
    if (m_btnFinalUndo) {
        m_btnFinalUndo->setEnabled(!m_isBusy && FolderStudioEngine::canUndoLastOperation(m_currentFolder));
    }
}

void FolderOrganizeWizard::openPreviewForPath(const QString &filePath, const QStringList &contextPaths)
{
    if (filePath.isEmpty()) return;
    if (m_onPreviewFileRequested) {
        m_onPreviewFileRequested(filePath, contextPaths);
    }
}

void FolderOrganizeWizard::invalidateThumbnailCacheAndReload()
{
    m_thumbCache.clear();
    if (m_thumbGeneration) {
        m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    }
    for (QListWidget *lw : activeGalleryLists()) {
        if (!lw) continue;
        for (int i = 0; i < lw->count(); ++i) {
            if (QListWidgetItem *it = lw->item(i)) {
                it->setData(WizardGalleryDelegate::kRoleThumb, QPixmap());
            }
        }
        lw->viewport()->update();
    }
    scheduleVisiblePlanThumbnails();
}

void FolderOrganizeWizard::notifyFileRemoved(const QString &filePath)
{
    const QString targetAbs = QFileInfo(filePath).absoluteFilePath();
    if (targetAbs.isEmpty()) return;

    m_thumbCache.remove(filePath);
    m_thumbCache.remove(targetAbs);

    auto samePath = [&targetAbs](const QString &p) {
        return p == targetAbs || QFileInfo(p).absoluteFilePath() == targetAbs;
    };

    bool changed = false;
    QVector<WizardFileRecord> remainingRecords;
    remainingRecords.reserve(m_categoryRecords.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (samePath(r.path)) { changed = true; continue; }
        remainingRecords.append(r);
    }
    m_categoryRecords = std::move(remainingRecords);

    auto pruneList = [&samePath, &changed](QStringList &list) {
        for (int i = list.size() - 1; i >= 0; --i) {
            if (samePath(list.at(i))) { list.removeAt(i); changed = true; }
        }
    };
    pruneList(m_activeCategoryAllFiles);
    pruneList(m_activeSubcatFiles);
    pruneList(m_activeWorkingFiles);
    pruneList(m_lastSavePlannerPaths);
    for (auto it = m_inventoryByCategory.begin(); it != m_inventoryByCategory.end(); ++it) {
        pruneList(it.value());
    }

    // Prune active plan items immediately so returning from viewer never shows a stale trashed photo
    QList<MovePlanItem> remPlan;
    remPlan.reserve(m_activePlan.size());
    for (const MovePlanItem &m : m_activePlan) {
        if (samePath(m.sourcePath)) { changed = true; continue; }
        remPlan.append(m);
    }
    m_activePlan = std::move(remPlan);

    if (m_dupGallery && m_dupGallery->removeFilePath(targetAbs)) {
        if (m_dupReturnPage != 2) {
            m_cachedDupGroups = m_dupGallery->groups();
            if (m_btnReviewDuplicates) {
                m_btnReviewDuplicates->setVisible(m_activeCategory != RenameCategoryFilter::Audio && !m_cachedDupGroups.isEmpty());
                if (!m_cachedDupGroups.isEmpty()) {
                    m_btnReviewDuplicates->setText(tr("Duplicates (%1)").arg(m_cachedDupGroups.size()));
                }
            }
        }
        changed = true;
    }

    if (!changed) return;

    updateHeaderBreadcrumb();
    const int page = m_pages ? m_pages->currentIndex() : 0;
    if (page == 0) {
        startInventoryScan();
    } else if (page == 1) {
        if (m_activeWorkingFiles.isEmpty()) {
            enterFinalSummaryStep();
        } else if (!m_isBusy) {
            rebuildPhotoEvents();
            rebuildAudioGroups();
            rebuildGenericGroups();
            populatePlanGallery(m_activePlan);
            runBackgroundDuplicatesCheck();
        }
    } else if (page == 2) {
        if (m_lastSavePlannerPaths.isEmpty()) {
            if (m_pages) m_pages->setCurrentIndex(1);
            updateHeaderBreadcrumb();
            refreshGroupSavePreview();
        } else if (m_savePlannerPage) {
            QSet<QString> keepSet(m_lastSavePlannerPaths.begin(), m_lastSavePlannerPaths.end());
            QVector<WizardFileRecord> remRecs;
            for (const WizardFileRecord &r : m_categoryRecords) {
                if (keepSet.contains(r.path)) remRecs.append(r);
            }
            m_savePlannerPage->updateRecordsPreservingSettings(remRecs);
        }
    } else if (page == 3) {
        const bool hasGroups = m_dupGallery && !m_dupGallery->groups().isEmpty();
        if (m_btnDupSelectRec) {
            m_btnDupSelectRec->setVisible(hasGroups);
            m_btnDupSelectRec->setEnabled(!m_isBusy && hasGroups);
        }
        if (m_btnDupTrash) {
            m_btnDupTrash->setVisible(hasGroups);
            m_btnDupTrash->setEnabled(!m_isBusy && m_dupGallery && m_dupGallery->checkedCount() > 0);
        }
        setWizardStatus(false, hasGroups
            ? tr("Found %1 duplicate group(s). Checked copies go to Trash (double-click to preview).").arg(m_dupGallery->groups().size())
            : tr("No duplicates remaining."));
    } else if (page == 4) {
        runFinalSummaryScan();
    }
}

void FolderOrganizeWizard::setWizardStatus(bool busy, const QString &text)
{
    if (m_topProgressHost && m_lblTopStatus) {
        m_topProgressHost->setVisible(busy);
        m_lblTopStatus->setVisible(!busy);
        if (busy) {
            if (m_topProgressBar) m_topProgressBar->setRange(0, 0);
            if (m_lblTopProgress) {
                m_lblTopProgress->setText(text.isEmpty() ? tr("Working...") : text);
            }
        } else if (!text.isEmpty()) {
            m_lblTopStatus->setText(text);
            m_lblTopStatus->setToolTip(m_currentFolder);
        }
    }
    if (m_onStatusChanged) {
        m_onStatusChanged(busy, text);
    }
}

void FolderOrganizeWizard::setupUi()
{
    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(6);

    // Single unified top bar shared across all 5 Organize steps (left actions | center status/progress | right actions)
    m_topBarCard = new QFrame(this);
    m_topBarCard->setObjectName(QStringLiteral("StudioCard"));
    m_topBarCard->setFixedHeight(40);
    auto *topRow = new QHBoxLayout(m_topBarCard);
    topRow->setContentsMargins(10, 5, 10, 5);
    topRow->setSpacing(8);

    for (int i = 0; i < 5; ++i) {
        m_topLeftSlots[i] = new QWidget(m_topBarCard);
        auto *l = new QHBoxLayout(m_topLeftSlots[i]);
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(6);
        m_topLeftSlots[i]->setVisible(false);
        topRow->addWidget(m_topLeftSlots[i]);
    }

    // Center slot: idle status text OR inline progress bar + Cancel button (zero vertical jump)
    auto *centerHost = new QWidget(m_topBarCard);
    centerHost->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *centerLay = new QHBoxLayout(centerHost);
    centerLay->setContentsMargins(4, 0, 4, 0);
    centerLay->setSpacing(0);

    m_lblTopStatus = new QLabel(tr("Ready"), centerHost);
    m_lblTopStatus->setObjectName(QStringLiteral("StudioHintLabel"));
    m_lblTopStatus->setAlignment(Qt::AlignCenter);
    m_lblTopStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    centerLay->addWidget(m_lblTopStatus, 1);

    m_topProgressHost = new QWidget(centerHost);
    m_topProgressHost->setVisible(false);
    auto *progLay = new QHBoxLayout(m_topProgressHost);
    progLay->setContentsMargins(0, 0, 0, 0);
    progLay->setSpacing(8);
    progLay->addStretch(1);

    m_lblTopProgress = new QLabel(tr("Working..."), m_topProgressHost);
    m_lblTopProgress->setObjectName(QStringLiteral("StudioHintLabel"));
    progLay->addWidget(m_lblTopProgress);

    m_topProgressBar = new QProgressBar(m_topProgressHost);
    m_topProgressBar->setObjectName(QStringLiteral("StudioInlineProgress"));
    m_topProgressBar->setFixedHeight(8);
    m_topProgressBar->setMinimumWidth(110);
    m_topProgressBar->setMaximumWidth(220);
    m_topProgressBar->setTextVisible(false);
    progLay->addWidget(m_topProgressBar);

    m_btnTopCancel = new QPushButton(m_topProgressHost);
    m_btnTopCancel->setObjectName(QStringLiteral("StudioInlineCancelBtn"));
    m_btnTopCancel->setCursor(Qt::PointingHandCursor);
    m_btnTopCancel->setFixedSize(24, 24);
    m_btnTopCancel->setIconSize(QSize(14, 14));
    m_btnTopCancel->setToolTip(tr("Cancel"));
    connect(m_btnTopCancel, &QPushButton::clicked, this, &FolderOrganizeWizard::cancelOperations);
    progLay->addWidget(m_btnTopCancel);
    progLay->addStretch(1);

    centerLay->addWidget(m_topProgressHost, 1);
    topRow->addWidget(centerHost, 1);

    for (int i = 0; i < 5; ++i) {
        m_topRightSlots[i] = new QWidget(m_topBarCard);
        auto *r = new QHBoxLayout(m_topRightSlots[i]);
        r->setContentsMargins(0, 0, 0, 0);
        r->setSpacing(6);
        m_topRightSlots[i]->setVisible(false);
        topRow->addWidget(m_topRightSlots[i]);
    }

    rootLay->addWidget(m_topBarCard);

    m_savePlannerPage = new FolderSavePlannerPage(this);
    connect(m_savePlannerPage, &FolderSavePlannerPage::backRequested, this, [this]() {
        if (m_pages) m_pages->setCurrentIndex(1);
        updateHeaderBreadcrumb();
    });
    connect(m_savePlannerPage, &FolderSavePlannerPage::includeAllRequested, this, [this]() {
        openSavePlannerStep(m_activeWorkingFiles);
    });
    connect(m_savePlannerPage, &FolderSavePlannerPage::confirmMoveRequested,
            this, &FolderOrganizeWizard::executePlannedMove);
    m_savePlannerPage->populateTopBar(
        m_topLeftSlots[2], qobject_cast<QHBoxLayout *>(m_topLeftSlots[2]->layout()),
        m_topRightSlots[2], qobject_cast<QHBoxLayout *>(m_topRightSlots[2]->layout()));

    m_pages = new QStackedWidget(this);
    m_pages->addWidget(buildStep1CategoryPage());   // 0: Macro-categories → Subcategories
    m_pages->addWidget(buildStep2OrganizePage());   // 1: Prepare Files (events/groups, rotate, location, date, trash)
    m_pages->addWidget(m_savePlannerPage);          // 2: Save Planner (new/existing folder, subfolders, rename, live tree schema)
    m_pages->addWidget(buildStep3DuplicatesPage()); // 3: Shared StudioDuplicatesGallery (on demand)
    m_pages->addWidget(buildStep4SummaryPage());    // 4: Final Summary & Cleanup
    connect(m_pages, &QStackedWidget::currentChanged, this, [this](int idx) {
        syncTopBarForPage(idx);
    });
    rootLay->addWidget(m_pages, 1);

    syncTopBarForPage(0);
    applyThemeIcons();
}

void FolderOrganizeWizard::syncTopBarForPage(int pageIndex)
{
    for (int i = 0; i < 5; ++i) {
        if (m_topLeftSlots[i]) m_topLeftSlots[i]->setVisible(i == pageIndex);
        if (m_topRightSlots[i]) m_topRightSlots[i]->setVisible(i == pageIndex);
    }
}

void FolderOrganizeWizard::updateTheme()
{
    applyThemeIcons();
    if (m_savePlannerPage) {
        m_savePlannerPage->updateThemeIcons();
    }
    if (m_comboSidebarView) {
        const int curData = m_comboSidebarView->currentData().toInt();
        syncSidebarViewCombo();
        const int restored = m_comboSidebarView->findData(curData);
        if (restored >= 0) {
            m_comboSidebarView->blockSignals(true);
            m_comboSidebarView->setCurrentIndex(restored);
            m_comboSidebarView->blockSignals(false);
        }
    }
}

void FolderOrganizeWizard::applyThemeIcons()
{
    const bool isDark = ThemeManager::isDark(ThemeManager::effectivePreset(ThemeManager::currentPreset()));
    const QColor neutralCol = isDark ? QColor("#cbd5e1") : QColor("#334155");
    const QColor blueAccent = isDark ? QColor("#38bdf8") : QColor("#0284c7");
    const QColor amberAccent = isDark ? QColor("#fbbf24") : QColor("#d97706");
    const QColor redAccent = QColor("#ef4444");

    if (m_btnTopCancel) {
        m_btnTopCancel->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Close, redAccent, 14));
    }
    if (m_btnPlanBack) {
        m_btnPlanBack->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::ArrowLeft, neutralCol, 15));
    }
    if (m_btnAutoOrganizeAudio) {
        m_btnAutoOrganizeAudio->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Sparkles, amberAccent, 15));
    }
    if (m_btnReviewDuplicates) {
        m_btnReviewDuplicates->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::AlertTriangle, amberAccent, 15));
    }
    if (m_chkHideThumbs) {
        m_chkHideThumbs->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Image, blueAccent, 15));
    }
    if (m_btnPlanSelectAll) {
        m_btnPlanSelectAll->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Close, neutralCol, 14));
    }
    if (m_btnPlanTrashSelected) {
        m_btnPlanTrashSelected->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Trash, redAccent, 15));
    }
    if (m_btnPlanApply) {
        m_btnPlanApply->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::ArrowRight, Qt::white, 15));
    }
    if (m_btnDupBack) {
        m_btnDupBack->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::ArrowLeft, neutralCol, 15));
    }
    if (m_chkDupHideThumbs) {
        m_chkDupHideThumbs->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Image, blueAccent, 15));
    }
    if (m_btnDupScan) {
        m_btnDupScan->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Refresh, neutralCol, 15));
    }
    if (m_btnDupTrash) {
        m_btnDupTrash->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Trash, redAccent, 15));
    }
    if (m_btnRestart) {
        m_btnRestart->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Refresh, neutralCol, 15));
    }
    if (m_chkAudioOnlyIssues) {
        m_chkAudioOnlyIssues->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::AlertTriangle, amberAccent, 14));
    }
}

QWidget *FolderOrganizeWizard::buildStep1CategoryPage()
{
    auto *page = new QWidget(this);
    auto *pageLay = new QVBoxLayout(page);
    pageLay->setContentsMargins(0, 0, 0, 0);
    pageLay->setSpacing(6);

    if (m_topRightSlots[0]) {
        auto *rLay = qobject_cast<QHBoxLayout *>(m_topRightSlots[0]->layout());
        m_chkRecursive = new QCheckBox(tr("Include subfolders"), m_topRightSlots[0]);
        m_chkRecursive->setChecked(true);
        connect(m_chkRecursive, &QCheckBox::toggled, this, [this](bool) {
            startInventoryScan();
        });
        if (rLay) rLay->addWidget(m_chkRecursive);
    }

    // Step 1 uses 1-click direct entry on soft cards; subcategories are filtered directly in Step 2
    m_btnStartWizard = nullptr;
    m_subcatPanel = nullptr;
    m_lblSubcatTitle = nullptr;
    m_subcatChipsHost = nullptr;

    auto *scrollArea = new QScrollArea(page);
    scrollArea->setObjectName(QStringLiteral("StudioGalleryScroll"));
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->viewport()->setAutoFillBackground(false);

    auto *scrollContent = new QWidget(scrollArea);
    scrollContent->setObjectName(QStringLiteral("StudioGalleryCanvas"));
    scrollContent->setAutoFillBackground(false);
    auto *outerLay = new QVBoxLayout(scrollContent);
    outerLay->setContentsMargins(24, 18, 24, 18);
    outerLay->setSpacing(10);

    outerLay->addStretch(1);

    auto *title = new QLabel(tr("What do you want to organize?"), scrollContent);
    title->setObjectName(QStringLiteral("StudioHeroTitle"));
    title->setAlignment(Qt::AlignCenter);
    outerLay->addWidget(title);

    m_lblInventoryHint = new QLabel(tr("Scanning folder..."), scrollContent);
    m_lblInventoryHint->setObjectName(QStringLiteral("StudioHeroSub"));
    m_lblInventoryHint->setAlignment(Qt::AlignCenter);
    m_lblInventoryHint->setWordWrap(true);
    outerLay->addWidget(m_lblInventoryHint);

    outerLay->addSpacing(12);

    auto makeCard = [scrollContent](RenameCategoryFilter cat, const QString &label) -> QPushButton * {
        return new WizardCategoryCard(cat, label, scrollContent);
    };

    m_tileCatImages   = makeCard(RenameCategoryFilter::Images,    tr("Images / Photos"));
    m_tileCatDocs     = makeCard(RenameCategoryFilter::Documents, tr("Documents & PDF"));
    m_tileCatAudio    = makeCard(RenameCategoryFilter::Audio,     tr("Audio / Music"));
    m_tileCatVideo    = makeCard(RenameCategoryFilter::Video,     tr("Video"));
    m_tileCatArchives = makeCard(RenameCategoryFilter::Archives,  tr("Archives"));
    m_tileCatOther    = makeCard(RenameCategoryFilter::Other,     tr("Other Files"));

    connect(m_tileCatImages,   &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Images); });
    connect(m_tileCatDocs,     &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Documents); });
    connect(m_tileCatAudio,    &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Audio); });
    connect(m_tileCatVideo,    &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Video); });
    connect(m_tileCatArchives, &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Archives); });
    connect(m_tileCatOther,    &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Other); });

    m_catRowTop = new QHBoxLayout();
    m_catRowTop->setSpacing(12);
    m_catRowTop->setContentsMargins(0, 0, 0, 0);
    outerLay->addLayout(m_catRowTop);

    outerLay->addSpacing(6);

    m_catRowBottom = new QHBoxLayout();
    m_catRowBottom->setSpacing(12);
    m_catRowBottom->setContentsMargins(0, 0, 0, 0);
    outerLay->addLayout(m_catRowBottom);

    outerLay->addStretch(2);
    scrollArea->setWidget(scrollContent);
    pageLay->addWidget(scrollArea, 1);
    return page;
}

QWidget *FolderOrganizeWizard::buildStep2OrganizePage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);

    QWidget *leftHost = m_topLeftSlots[1] ? m_topLeftSlots[1] : page;
    auto *leftRow = m_topLeftSlots[1] ? qobject_cast<QHBoxLayout *>(m_topLeftSlots[1]->layout()) : nullptr;
    QWidget *rightHost = m_topRightSlots[1] ? m_topRightSlots[1] : page;
    auto *rightRow = m_topRightSlots[1] ? qobject_cast<QHBoxLayout *>(m_topRightSlots[1]->layout()) : nullptr;

    m_btnPlanBack = new QPushButton(tr("Back"), leftHost);
    m_btnPlanBack->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnPlanBack->setCursor(Qt::PointingHandCursor);
    m_btnPlanBack->setFixedHeight(26);
    m_btnPlanBack->setIconSize(QSize(15, 15));
    m_btnPlanBack->setToolTip(tr("Back to category selection"));
    connect(m_btnPlanBack, &QPushButton::clicked, this, [this]() {
        cancelOperations();
        if (m_pages) m_pages->setCurrentIndex(0);
        updateHeaderBreadcrumb();
        startInventoryScan();
    });
    if (leftRow) leftRow->addWidget(m_btnPlanBack);

    // Per-group actions (Edit Tags, Location, Date, Video Tags) live inside each group card
    // so the top bar stays uncluttered with global-only actions.
    m_btnSetLocation = nullptr;
    m_btnChangeDate = nullptr;
    m_btnEditAudioTags = nullptr;
    m_btnEditVideoTags = nullptr;

    m_btnAutoOrganizeAudio = new QPushButton(tr("Auto-Fix"), leftHost);
    m_btnAutoOrganizeAudio->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnAutoOrganizeAudio->setCursor(Qt::PointingHandCursor);
    m_btnAutoOrganizeAudio->setFixedHeight(26);
    m_btnAutoOrganizeAudio->setIconSize(QSize(15, 15));
    m_btnAutoOrganizeAudio->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    m_btnAutoOrganizeAudio->setVisible(false);
    m_btnAutoOrganizeAudio->setToolTip(tr("Automatically fetch missing tags & cover art folder by folder, then open Save Planner"));
    connect(m_btnAutoOrganizeAudio, &QPushButton::clicked, this, &FolderOrganizeWizard::runAutoOrganizeAudio);
    if (leftRow) leftRow->addWidget(m_btnAutoOrganizeAudio);

    m_btnReviewDuplicates = new QPushButton(leftHost);
    m_btnReviewDuplicates->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnReviewDuplicates->setCursor(Qt::PointingHandCursor);
    m_btnReviewDuplicates->setFixedHeight(26);
    m_btnReviewDuplicates->setIconSize(QSize(15, 15));
    m_btnReviewDuplicates->setVisible(false);
    connect(m_btnReviewDuplicates, &QPushButton::clicked, this, &FolderOrganizeWizard::openDuplicatesPage);
    if (leftRow) leftRow->addWidget(m_btnReviewDuplicates);

    m_chkHideThumbs = new QCheckBox(tr("No thumbs"), rightHost);
    m_chkHideThumbs->setToolTip(tr("Hide card thumbnails"));
    m_chkHideThumbs->setIconSize(QSize(15, 15));
    m_chkHideThumbs->setChecked(false);
    if (rightRow) rightRow->addWidget(m_chkHideThumbs);

    // Selection actions in top bar appear ONLY when the user has manually checked at least 1 file
    m_btnPlanSelectAll = new QPushButton(tr("Deselect"), rightHost);
    m_btnPlanSelectAll->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnPlanSelectAll->setCursor(Qt::PointingHandCursor);
    m_btnPlanSelectAll->setFixedHeight(26);
    m_btnPlanSelectAll->setIconSize(QSize(14, 14));
    m_btnPlanSelectAll->setVisible(false);
    connect(m_btnPlanSelectAll, &QPushButton::clicked, this, [this]() {
        for (QListWidget *lw : activeGalleryLists()) {
            if (!lw) continue;
            lw->setUpdatesEnabled(false);
            for (int i = 0; i < lw->count(); ++i) lw->item(i)->setCheckState(Qt::Unchecked);
            lw->setUpdatesEnabled(true);
        }
        updatePlanGallerySelectionControls();
    });
    if (rightRow) rightRow->addWidget(m_btnPlanSelectAll);

    m_btnPlanTrashSelected = new QPushButton(tr("Trash"), rightHost);
    m_btnPlanTrashSelected->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnPlanTrashSelected->setCursor(Qt::PointingHandCursor);
    m_btnPlanTrashSelected->setFixedHeight(26);
    m_btnPlanTrashSelected->setIconSize(QSize(15, 15));
    m_btnPlanTrashSelected->setVisible(false);
    m_btnPlanTrashSelected->setEnabled(false);
    m_btnPlanTrashSelected->setToolTip(tr("Move selected items to Trash"));
    connect(m_btnPlanTrashSelected, &QPushButton::clicked, this, [this]() {
        QStringList checkedPaths;
        for (QListWidget *lw : activeGalleryLists()) {
            if (!lw) continue;
            for (int i = 0; i < lw->count(); ++i) {
                if (QListWidgetItem *it = lw->item(i)) {
                    if (it->checkState() == Qt::Checked) {
                        checkedPaths.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
            }
        }
        if (!checkedPaths.isEmpty()) trashWorkingFiles(checkedPaths);
    });
    if (rightRow) rightRow->addWidget(m_btnPlanTrashSelected);

    // Keep-in-place completion is offered directly in the Save Planner step so the toolbar stays uncluttered
    m_btnPlanDone = nullptr;

    m_btnPlanApply = new QPushButton(tr("Next"), rightHost);
    m_btnPlanApply->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnPlanApply->setCursor(Qt::PointingHandCursor);
    m_btnPlanApply->setFixedHeight(26);
    m_btnPlanApply->setIconSize(QSize(15, 15));
    m_btnPlanApply->setLayoutDirection(Qt::RightToLeft);
    m_btnPlanApply->setToolTip(tr("Plan Save"));
    connect(m_btnPlanApply, &QPushButton::clicked, this, [this]() { openSavePlannerStep(); });
    if (rightRow) rightRow->addWidget(m_btnPlanApply);

    // Main split workspace: Scrollable left sidebar (Groups) + full-height Gallery
    auto *bodyRow = new QHBoxLayout();
    bodyRow->setContentsMargins(0, 0, 0, 0);
    bodyRow->setSpacing(8);

    // 1. Scrollable Events / Destination Folders sidebar (zero vertical height stolen from thumbnails!)
    m_groupsSidebar = new QFrame(page);
    m_groupsSidebar->setObjectName(QStringLiteral("StudioCard"));
    m_groupsSidebar->setFixedWidth(240);
    auto *gsLay = new QVBoxLayout(m_groupsSidebar);
    gsLay->setContentsMargins(10, 10, 10, 10);
    gsLay->setSpacing(6);

    m_comboSidebarView = new QComboBox(m_groupsSidebar);
    m_comboSidebarView->setView(new QListView(m_comboSidebarView));
    m_comboSidebarView->setFixedHeight(28);
    connect(m_comboSidebarView, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        // Explicit view mode switch resets vertical scroll to top
        if (m_groupedScroll && m_groupedScroll->verticalScrollBar()) m_groupedScroll->verticalScrollBar()->setValue(0);
        if (m_planGallery && m_planGallery->verticalScrollBar()) m_planGallery->verticalScrollBar()->setValue(0);
        if (m_activeCategory == RenameCategoryFilter::Images) {
            m_photoGroupView = static_cast<PhotoGroupView>(m_comboSidebarView->currentData().toInt());
            m_selectedEventIds.clear();
            resetCardSubgroupModes();
            rebuildPhotoEvents();
            populatePlanGallery(m_activePlan);
        } else if (m_activeCategory == RenameCategoryFilter::Audio) {
            m_audioGroupView = static_cast<AudioGroupView>(m_comboSidebarView->currentData().toInt());
            m_selectedAudioGroupIds.clear();
            resetCardSubgroupModes();
            rebuildAudioGroups();
            populatePlanGallery(m_activePlan);
        } else if (usesGenericSidebarCategory()) {
            m_genericGroupView = static_cast<GenericGroupView>(m_comboSidebarView->currentData().toInt());
            m_selectedGenericGroupIds.clear();
            resetCardSubgroupModes();
            rebuildGenericGroups();
            populatePlanGallery(m_activePlan);
        }
    });
    gsLay->addWidget(m_comboSidebarView);

    // Compact custom search filter row (multi-word AND + "-exclude") with optional Deep content toggle
    auto *searchRow = new QHBoxLayout();
    searchRow->setContentsMargins(0, 0, 0, 0);
    searchRow->setSpacing(4);

    m_editSidebarSearch = new QLineEdit(m_groupsSidebar);
    m_editSidebarSearch->setPlaceholderText(tr("Filter files, tags…"));
    m_editSidebarSearch->setClearButtonEnabled(true);
    m_editSidebarSearch->setFixedHeight(26);
    m_editSidebarSearch->setToolTip(
        tr("Filter by filename, folder, or metadata tags.\n"
           "Supports multiple words (e.g. \"2024 tolmezzo\") and exclusions with '-' (e.g. \"-whatsapp\")."));
    searchRow->addWidget(m_editSidebarSearch, 1);

    m_btnSidebarDeepSearch = new QPushButton(tr("Deep"), m_groupsSidebar);
    m_btnSidebarDeepSearch->setObjectName(QStringLiteral("StudioMicroPill"));
    m_btnSidebarDeepSearch->setCheckable(true);
    m_btnSidebarDeepSearch->setCursor(Qt::PointingHandCursor);
    m_btnSidebarDeepSearch->setFixedHeight(26);
    m_btnSidebarDeepSearch->setToolTip(
        tr("Deep search inside PDF text, text/code files, archive contents, and EXIF landmarks/descriptions"));
    m_btnSidebarDeepSearch->setVisible(false);
    searchRow->addWidget(m_btnSidebarDeepSearch, 0);
    gsLay->addLayout(searchRow);

    m_sidebarSearchTimer = new QTimer(this);
    m_sidebarSearchTimer->setSingleShot(true);
    m_sidebarSearchTimer->setInterval(120);
    connect(m_sidebarSearchTimer, &QTimer::timeout, this, &FolderOrganizeWizard::onSidebarSearchChanged);

    m_sidebarDeepTimer = new QTimer(this);
    m_sidebarDeepTimer->setSingleShot(true);
    m_sidebarDeepTimer->setInterval(220);
    connect(m_sidebarDeepTimer, &QTimer::timeout, this, &FolderOrganizeWizard::triggerAsyncSidebarDeepSearch);

    connect(m_editSidebarSearch, &QLineEdit::textChanged, this, [this](const QString &) {
        if (m_sidebarSearchTimer) m_sidebarSearchTimer->start();
    });
    connect(m_btnSidebarDeepSearch, &QPushButton::toggled, this, [this](bool) {
        onSidebarSearchChanged();
    });

    m_chkAudioOnlyIssues = new QCheckBox(tr("Only issues"), m_groupsSidebar);
    m_chkAudioOnlyIssues->setIconSize(QSize(14, 14));
    m_chkAudioOnlyIssues->setToolTip(tr("Show only albums/folders with missing or mixed tags or missing cover art"));
    m_chkAudioOnlyIssues->setVisible(false);
    connect(m_chkAudioOnlyIssues, &QCheckBox::toggled, this, [this](bool) {
        if (m_activeCategory == RenameCategoryFilter::Audio) {
            m_selectedAudioGroupIds.clear();
            populatePlanGallery(m_activePlan);
        }
    });
    gsLay->addWidget(m_chkAudioOnlyIssues);

    m_lblGroupsSidebarTitle = new QLabel(tr("Photo Events"), m_groupsSidebar);
    m_lblGroupsSidebarTitle->setObjectName(QStringLiteral("StudioContextLabel"));
    gsLay->addWidget(m_lblGroupsSidebarTitle);

    m_groupsList = new QListWidget(m_groupsSidebar);
    m_groupsList->setObjectName(QStringLiteral("StudioGroupsList"));
    m_groupsList->setSelectionMode(QAbstractItemView::MultiSelection);
    m_groupsList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_groupsList->setWordWrap(true);
    m_groupsList->setSpacing(2);
    m_groupsList->setAcceptDrops(true);
    m_groupsList->viewport()->setAcceptDrops(true);
    m_groupsList->viewport()->installEventFilter(this);

    // Lightweight translucent drop-target highlight overlay painted above QSS-styled sidebar items
    m_sidebarDropOverlay = new QFrame(m_groupsList->viewport());
    m_sidebarDropOverlay->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_sidebarDropOverlay->setStyleSheet(QStringLiteral(
        "QFrame { background-color: rgba(56, 189, 248, 0.22); "
        "border: 2px solid #38bdf8; border-radius: 9px; }"));
    m_sidebarDropOverlay->hide();
    auto handleGroupItemTrigger = [this](QListWidgetItem *item) {
        if (!item) return;
        const QString kind = item->data(Qt::UserRole + 1).toString();
        const QString key = item->data(Qt::UserRole).toString();
        if (kind == QLatin1String("event") || kind == QLatin1String("audio_group") || kind == QLatin1String("generic_group")) {
            QSet<QString> &selSet = (kind == QLatin1String("audio_group"))
                ? m_selectedAudioGroupIds
                : (kind == QLatin1String("generic_group") ? m_selectedGenericGroupIds : m_selectedEventIds);
            if (key.isEmpty()) {
                selSet.clear();
            } else {
                // Single click selects that group (clicking again resets to All); Ctrl+Click multi-selects groups
                const bool ctrl = QGuiApplication::keyboardModifiers() & Qt::ControlModifier;
                if (ctrl) {
                    if (selSet.contains(key)) selSet.remove(key);
                    else selSet.insert(key);
                } else {
                    if (selSet.size() == 1 && selSet.contains(key)) {
                        selSet.clear();
                    } else {
                        selSet.clear();
                        selSet.insert(key);
                    }
                }
            }
            // Explicit group switch starts cleanly at the top of the selected group
            if (m_groupedScroll && m_groupedScroll->verticalScrollBar()) m_groupedScroll->verticalScrollBar()->setValue(0);
            if (m_planGallery && m_planGallery->verticalScrollBar()) m_planGallery->verticalScrollBar()->setValue(0);
            populatePlanGallery(m_activePlan);
        }
    };
    connect(m_groupsList, &QListWidget::itemClicked, this, handleGroupItemTrigger);
    connect(m_groupsList, &QListWidget::itemActivated, this, handleGroupItemTrigger);
    gsLay->addWidget(m_groupsList, 1);
    m_groupsSidebar->setVisible(false);
    bodyRow->addWidget(m_groupsSidebar);

    // 2. Full-height BubezView gallery-style grid
    m_planGallery = new QListWidget(page);
    m_planGallery->setObjectName(QStringLiteral("StudioWizardGallery"));
    m_planGallery->setViewMode(QListView::IconMode);
    m_planGallery->setResizeMode(QListView::Adjust);
    m_planGallery->setMovement(QListView::Static);
    m_planGallery->setWrapping(true);
    m_planGallery->setUniformItemSizes(true);
    m_planGallery->setSpacing(8);
    m_planGallery->setSelectionMode(QAbstractItemView::NoSelection);
    m_planGallery->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_planGallery->viewport()->setMouseTracking(true);
    m_planGallery->viewport()->installEventFilter(this);
    m_planGallery->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_planGallery, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pt) {
        if (m_activeCategory != RenameCategoryFilter::Images || m_isBusy) return;
        QListWidgetItem *hit = m_planGallery->itemAt(pt);
        if (!hit) return;
        const QString hitPath = hit->data(WizardGalleryDelegate::kRolePath).toString();
        if (hitPath.isEmpty()) return;

        // If right-clicked item is checked, operate on all checked items; otherwise just this item
        QStringList targets;
        if (hit->checkState() == Qt::Checked) {
            for (int i = 0; i < m_planGallery->count(); ++i) {
                if (QListWidgetItem *it = m_planGallery->item(i)) {
                    if (it->checkState() == Qt::Checked) {
                        targets.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
            }
        }
        if (targets.isEmpty()) targets.append(hitPath);

        QMenu menu(this);
        auto addLocationAct = [&]() {
            QAction *actLoc = menu.addAction(
                targets.size() > 1
                    ? tr("📍 Set Location for %1 photos...").arg(targets.size())
                    : tr("📍 Set Location..."));
            connect(actLoc, &QAction::triggered, this, [this, targets]() {
                openSetLocationDialog(targets);
            });
        };
        auto addDateAct = [&]() {
            QAction *actDate = menu.addAction(
                targets.size() > 1
                    ? tr("📅 Move %1 photos to another event / Change date...").arg(targets.size())
                    : tr("📅 Move to another event / Change date..."));
            connect(actDate, &QAction::triggered, this, [this, targets]() {
                openChangeDateEventDialog(targets);
            });
        };

        if (m_photoGroupView == PhotoGroupView::Location) {
            addLocationAct();
            addDateAct();
        } else {
            addDateAct();
            addLocationAct();
        }

        if (hit->data(WizardGalleryDelegate::kRoleCanRotate).toBool() && targets.size() == 1) {
            QAction *actRot = menu.addAction(tr("↻ Rotate 90° Clockwise"));
            connect(actRot, &QAction::triggered, this, [this, hitPath]() {
                rotateWorkingPhoto(hitPath);
            });
        }

        menu.addSeparator();
        QAction *actTrash = menu.addAction(
            targets.size() > 1
                ? tr("🗑 Move %1 photos to Trash").arg(targets.size())
                : tr("🗑 Move to Trash"));
        connect(actTrash, &QAction::triggered, this, [this, targets]() {
            trashWorkingFiles(targets);
        });

        menu.exec(m_planGallery->viewport()->mapToGlobal(pt));
    });

    auto *delegate = new WizardGalleryDelegate(m_planGallery);
    delegate->onCheckChanged = [this]() { updatePlanGallerySelectionControls(); };
    delegate->onRotateSingle = [this](const QString &path) {
        if (!path.isEmpty()) {
            QTimer::singleShot(0, this, [this, path]() { rotateWorkingPhoto(path); });
        }
    };
    delegate->onTrashSingle = [this](const QString &path) {
        if (!path.isEmpty()) {
            QTimer::singleShot(0, this, [this, path]() { trashWorkingFiles({path}); });
        }
    };
    delegate->onPreview = [this](const QString &path) {
        const QList<MovePlanItem> vis = visibleActivePlanItems();
        QStringList paths;
        paths.reserve(vis.size());
        for (const MovePlanItem &m : vis) paths.append(m.sourcePath);
        openPreviewForPath(path, paths.isEmpty() ? m_activeWorkingFiles : paths);
    };
    m_planGallery->setItemDelegate(delegate);

    connect(m_chkHideThumbs, &QCheckBox::toggled, this, [this, delegate](bool hidden) {
        delegate->hideThumbnails = hidden;
        for (const auto &sec : m_groupSections) {
            if (!sec.list) continue;
            if (auto *secDel = dynamic_cast<WizardGalleryDelegate *>(sec.list->itemDelegate())) {
                secDel->hideThumbnails = hidden;
            }
            sec.list->viewport()->update();
        }
        if (hidden) {
            if (m_thumbScrollTimer) m_thumbScrollTimer->stop();
        } else {
            scheduleVisiblePlanThumbnails();
        }
        if (m_planGallery) m_planGallery->viewport()->update();
    });

    m_thumbScrollTimer = new QTimer(this);
    m_thumbScrollTimer->setSingleShot(true);
    m_thumbScrollTimer->setInterval(100);
    connect(m_thumbScrollTimer, &QTimer::timeout, this, &FolderOrganizeWizard::loadVisiblePlanThumbnails);
    if (QScrollBar *vbar = m_planGallery->verticalScrollBar()) {
        connect(vbar, &QScrollBar::valueChanged, this, [this]() {
            if (m_chkHideThumbs && !m_chkHideThumbs->isChecked()) scheduleVisiblePlanThumbnails();
        });
    }

    bodyRow->addWidget(m_planGallery, 1);

    // 3. Grouped Photo Sections scroll area (shown when viewing "All Photos" with 2+ groups)
    m_groupedScroll = new QScrollArea(page);
    m_groupedScroll->setObjectName(QStringLiteral("StudioGalleryScroll"));
    m_groupedScroll->setWidgetResizable(true);
    m_groupedScroll->setFrameShape(QFrame::NoFrame);
    m_groupedScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_groupedScroll->setVisible(false);
    m_groupedScroll->viewport()->setAutoFillBackground(false);
    m_groupedScroll->viewport()->installEventFilter(this);

    m_groupedContainer = new QWidget(m_groupedScroll);
    m_groupedContainer->setObjectName(QStringLiteral("StudioGalleryCanvas"));
    m_groupedContainer->setAutoFillBackground(false);
    m_groupedLayout = new QVBoxLayout(m_groupedContainer);
    m_groupedLayout->setContentsMargins(0, 0, 4, 0);
    m_groupedLayout->setSpacing(10);
    m_groupedLayout->addStretch(1);
    m_groupedScroll->setWidget(m_groupedContainer);

    if (QScrollBar *gvbar = m_groupedScroll->verticalScrollBar()) {
        connect(gvbar, &QScrollBar::valueChanged, this, [this]() {
            if (m_chkHideThumbs && !m_chkHideThumbs->isChecked()) scheduleVisiblePlanThumbnails();
        });
    }
    bodyRow->addWidget(m_groupedScroll, 1);

    lay->addLayout(bodyRow, 1);
    return page;
}

QWidget *FolderOrganizeWizard::buildStep3DuplicatesPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);

    QWidget *leftHost = m_topLeftSlots[3] ? m_topLeftSlots[3] : page;
    auto *leftRow = m_topLeftSlots[3] ? qobject_cast<QHBoxLayout *>(m_topLeftSlots[3]->layout()) : nullptr;
    QWidget *rightHost = m_topRightSlots[3] ? m_topRightSlots[3] : page;
    auto *rightRow = m_topRightSlots[3] ? qobject_cast<QHBoxLayout *>(m_topRightSlots[3]->layout()) : nullptr;

    m_lblDupHeader = nullptr;

    m_btnDupBack = new QPushButton(tr("Back"), leftHost);
    m_btnDupBack->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnDupBack->setCursor(Qt::PointingHandCursor);
    m_btnDupBack->setFixedHeight(26);
    m_btnDupBack->setIconSize(QSize(15, 15));
    connect(m_btnDupBack, &QPushButton::clicked, this, [this]() {
        if (m_dupReturnPage == 2) {
            // Return to Save Planner preserving all user-configured options, excluding any files trashed during conflict resolution
            QStringList remainingPaths;
            for (const QString &p : m_lastSavePlannerPaths) {
                if (QFileInfo::exists(p)) remainingPaths.append(p);
            }
            m_lastSavePlannerPaths = remainingPaths;
            if (!remainingPaths.isEmpty() && m_savePlannerPage) {
                QSet<QString> keepSet(remainingPaths.begin(), remainingPaths.end());
                QVector<WizardFileRecord> remRecs;
                for (const WizardFileRecord &r : m_categoryRecords) {
                    if (keepSet.contains(r.path)) remRecs.append(r);
                }
                m_savePlannerPage->updateRecordsPreservingSettings(remRecs);
                if (m_pages) m_pages->setCurrentIndex(2);
                updateHeaderBreadcrumb();
                return;
            }
            if (m_pages) m_pages->setCurrentIndex(1);
            updateHeaderBreadcrumb();
            refreshGroupSavePreview();
            return;
        }
        if (m_pages) m_pages->setCurrentIndex(m_dupReturnPage);
        updateHeaderBreadcrumb();
        if (m_dupReturnPage == 1) refreshGroupSavePreview();
    });
    if (leftRow) leftRow->addWidget(m_btnDupBack);

    m_chkDupHideThumbs = new QCheckBox(tr("No thumbs"), rightHost);
    m_chkDupHideThumbs->setToolTip(tr("Hide card thumbnails"));
    m_chkDupHideThumbs->setIconSize(QSize(15, 15));
    m_chkDupHideThumbs->setChecked(false);
    connect(m_chkDupHideThumbs, &QCheckBox::toggled, this, [this](bool hidden) {
        if (m_dupGallery) m_dupGallery->setThumbnailsHidden(hidden);
    });
    if (rightRow) rightRow->addWidget(m_chkDupHideThumbs);

    m_btnDupScan = new QPushButton(tr("Rescan"), rightHost);
    m_btnDupScan->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnDupScan->setCursor(Qt::PointingHandCursor);
    m_btnDupScan->setFixedHeight(26);
    m_btnDupScan->setIconSize(QSize(15, 15));
    connect(m_btnDupScan, &QPushButton::clicked, this, [this]() {
        if (m_dupReturnPage == 2) return; // Destination-conflict mode is scoped to the pending move batch
        runBackgroundDuplicatesCheck();
    });
    if (rightRow) rightRow->addWidget(m_btnDupScan);

    m_btnDupSelectRec = new QPushButton(tr("Select Recommended"), rightHost);
    m_btnDupSelectRec->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnDupSelectRec->setCursor(Qt::PointingHandCursor);
    m_btnDupSelectRec->setFixedHeight(26);
    m_btnDupSelectRec->setVisible(false);
    m_btnDupSelectRec->setToolTip(tr("Bulk-select recommended copies to trash while keeping each group's ★ Keep original"));
    connect(m_btnDupSelectRec, &QPushButton::clicked, this, [this]() {
        if (!m_dupGallery || m_dupGallery->groupCount() == 0) return;
        QMenu menu(this);
        QAction *actExact = menu.addAction(tr("Exact && Same Photo only"));
        connect(actExact, &QAction::triggered, this, [this]() {
            if (m_dupGallery) m_dupGallery->selectRecommended(false);
        });
        QAction *actAll = menu.addAction(tr("All Recommended (incl. Similar Shots)"));
        connect(actAll, &QAction::triggered, this, [this]() {
            if (m_dupGallery) m_dupGallery->selectRecommended(true);
        });
        menu.addSeparator();
        QAction *actNone = menu.addAction(tr("Deselect All"));
        connect(actNone, &QAction::triggered, this, [this]() {
            if (m_dupGallery) m_dupGallery->deselectAll();
        });
        menu.exec(m_btnDupSelectRec->mapToGlobal(QPoint(0, m_btnDupSelectRec->height() + 2)));
    });
    if (rightRow) rightRow->addWidget(m_btnDupSelectRec);

    m_btnDupTrash = new QPushButton(tr("Trash Checked Duplicates"), rightHost);
    m_btnDupTrash->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnDupTrash->setCursor(Qt::PointingHandCursor);
    m_btnDupTrash->setFixedHeight(26);
    m_btnDupTrash->setIconSize(QSize(15, 15));
    m_btnDupTrash->setVisible(false);
    connect(m_btnDupTrash, &QPushButton::clicked, this, &FolderOrganizeWizard::trashCheckedWizardDuplicates);
    if (rightRow) rightRow->addWidget(m_btnDupTrash);

    m_dupGallery = new StudioDuplicatesGallery(page);
    connect(m_dupGallery, &StudioDuplicatesGallery::checkedCountChanged, this, [this](int count) {
        if (m_btnDupTrash) {
            m_btnDupTrash->setEnabled(!m_isBusy && count > 0);
            m_btnDupTrash->setText(count > 0
                ? tr("Trash Checked (%1)").arg(count)
                : tr("Trash Checked Duplicates"));
        }
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::groupCountChanged, this, [this](int gCount) {
        const bool hasGroups = (gCount > 0);
        if (m_btnDupSelectRec) {
            m_btnDupSelectRec->setVisible(hasGroups);
            m_btnDupSelectRec->setEnabled(!m_isBusy && hasGroups);
        }
        if (m_btnDupTrash) {
            m_btnDupTrash->setVisible(hasGroups);
        }
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::statusMessageRequested, this, [this](const QString &msg) {
        if (!m_isBusy) setWizardStatus(false, msg);
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::previewFileRequested, this, [this](const QString &p, const QStringList &grp) {
        openPreviewForPath(p, grp.isEmpty() ? m_activeWorkingFiles : grp);
    });
    lay->addWidget(m_dupGallery, 1);

    return page;
}

QWidget *FolderOrganizeWizard::buildStep4SummaryPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(8);

    auto *remCard = new QFrame(page);
    remCard->setObjectName(QStringLiteral("StudioCard"));
    auto *remLay = new QVBoxLayout(remCard);
    remLay->setContentsMargins(14, 10, 14, 10);
    remLay->setSpacing(6);

    auto *summaryHdr = new QHBoxLayout();
    summaryHdr->setSpacing(8);
    m_lblFinalSummary = new QLabel(tr("Organization complete!"), remCard);
    m_lblFinalSummary->setObjectName(QStringLiteral("StudioGroupTitle"));
    summaryHdr->addWidget(m_lblFinalSummary, 1);

    QWidget *restartHost = m_topLeftSlots[4] ? m_topLeftSlots[4] : remCard;
    m_btnRestart = new QPushButton(tr("Restart"), restartHost);
    m_btnRestart->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnRestart->setCursor(Qt::PointingHandCursor);
    m_btnRestart->setFixedHeight(26);
    m_btnRestart->setIconSize(QSize(15, 15));
    connect(m_btnRestart, &QPushButton::clicked, this, [this]() {
        if (!m_currentFolder.isEmpty()) setTargetFolder(m_currentFolder);
    });
    if (m_topLeftSlots[4]) {
        if (auto *l4 = qobject_cast<QHBoxLayout *>(m_topLeftSlots[4]->layout())) {
            l4->addWidget(m_btnRestart);
        }
    } else {
        summaryHdr->addWidget(m_btnRestart);
    }
    remLay->addLayout(summaryHdr);

    m_lblRemainingFiles = new QLabel(tr("Checking remaining files..."), remCard);
    m_lblRemainingFiles->setObjectName(QStringLiteral("StudioHintLabel"));
    m_lblRemainingFiles->setWordWrap(true);
    remLay->addWidget(m_lblRemainingFiles);

    auto *remBtns = new QHBoxLayout();
    remBtns->setSpacing(8);

    m_btnOpenDest = new QPushButton(tr("Open Destination Folder"), remCard);
    m_btnOpenDest->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnOpenDest->setCursor(Qt::PointingHandCursor);
    m_btnOpenDest->setFixedHeight(30);
    m_btnOpenDest->setVisible(false);
    connect(m_btnOpenDest, &QPushButton::clicked, this, [this]() {
        if (!m_onOpenFolderRequested) return;
        const QString target = (!m_lastSavedDestDir.isEmpty() && QDir(m_lastSavedDestDir).exists())
            ? m_lastSavedDestDir
            : m_destRootFolder;
        if (!target.isEmpty() && QDir(target).exists()) {
            m_onOpenFolderRequested(target);
        }
    });
    remBtns->addWidget(m_btnOpenDest);

    m_btnOrganizeRemaining = new QPushButton(tr("Organize Remaining Files"), remCard);
    m_btnOrganizeRemaining->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnOrganizeRemaining->setCursor(Qt::PointingHandCursor);
    m_btnOrganizeRemaining->setFixedHeight(30);
    connect(m_btnOrganizeRemaining, &QPushButton::clicked, this, [this]() {
        if (!m_currentFolder.isEmpty()) setTargetFolder(m_currentFolder);
    });
    remBtns->addWidget(m_btnOrganizeRemaining);

    m_btnFinalUndo = new QPushButton(tr("Undo Last Move"), remCard);
    m_btnFinalUndo->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnFinalUndo->setCursor(Qt::PointingHandCursor);
    m_btnFinalUndo->setFixedHeight(30);
    connect(m_btnFinalUndo, &QPushButton::clicked, this, &FolderOrganizeWizard::triggerUndo);
    remBtns->addWidget(m_btnFinalUndo);

    remBtns->addStretch(1);

    m_btnTrashSourceFolder = new QPushButton(tr("Trash Empty Folder"), remCard);
    m_btnTrashSourceFolder->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnTrashSourceFolder->setCursor(Qt::PointingHandCursor);
    m_btnTrashSourceFolder->setFixedHeight(30);
    m_btnTrashSourceFolder->setVisible(false);
    m_btnTrashSourceFolder->setEnabled(false);
    connect(m_btnTrashSourceFolder, &QPushButton::clicked, this, &FolderOrganizeWizard::trashSourceFolder);
    remBtns->addWidget(m_btnTrashSourceFolder);

    remLay->addLayout(remBtns);
    lay->addWidget(remCard);

    m_lblRemainingEmpty = new QLabel(tr("✓ This folder is completely empty — safe to move to Trash."), page);
    m_lblRemainingEmpty->setObjectName(QStringLiteral("StudioCard"));
    m_lblRemainingEmpty->setAlignment(Qt::AlignCenter);
    m_lblRemainingEmpty->setWordWrap(true);
    m_lblRemainingEmpty->setMinimumHeight(90);
    m_lblRemainingEmpty->setVisible(false);
    lay->addWidget(m_lblRemainingEmpty, 1);

    m_tableRemaining = new QTableWidget(0, 3, page);
    m_tableRemaining->setHorizontalHeaderLabels({tr("Remaining Item"), tr("Type"), tr("Size")});
    m_tableRemaining->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableRemaining->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tableRemaining->setAlternatingRowColors(true);
    m_tableRemaining->verticalHeader()->setVisible(false);
    m_tableRemaining->verticalHeader()->setDefaultSectionSize(26);
    m_tableRemaining->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tableRemaining->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    m_tableRemaining->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    m_tableRemaining->setColumnWidth(1, 110);
    m_tableRemaining->setColumnWidth(2, 100);
    m_tableRemaining->setVisible(false);
    connect(m_tableRemaining, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row < 0 || row >= m_remainingEntryPaths.size()) return;
        const QString path = m_remainingEntryPaths.at(row);
        if (!QFileInfo(path).isFile()) return;
        QStringList filePaths;
        for (const QString &p : m_remainingEntryPaths) {
            if (QFileInfo(p).isFile()) filePaths.append(p);
        }
        openPreviewForPath(path, filePaths);
    });
    lay->addWidget(m_tableRemaining, 1);

    m_cleanupSection = new QWidget(page);
    auto *clnSecLay = new QVBoxLayout(m_cleanupSection);
    clnSecLay->setContentsMargins(0, 0, 0, 0);
    clnSecLay->setSpacing(6);

    auto *clnHdr = new QHBoxLayout();
    auto *lblCln = new QLabel(tr("Empty folders, broken links & temporary junk left behind:"), m_cleanupSection);
    lblCln->setObjectName(QStringLiteral("StudioGroupTitle"));
    clnHdr->addWidget(lblCln, 1);

    m_btnCleanFinal = new QPushButton(tr("Clean Selected Junk & Empty Folders"), m_cleanupSection);
    m_btnCleanFinal->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnCleanFinal->setCursor(Qt::PointingHandCursor);
    m_btnCleanFinal->setFixedHeight(30);
    m_btnCleanFinal->setEnabled(false);
    connect(m_btnCleanFinal, &QPushButton::clicked, this, &FolderOrganizeWizard::trashCheckedFinalCleanup);
    clnHdr->addWidget(m_btnCleanFinal);
    clnSecLay->addLayout(clnHdr);

    m_tableFinalCleanup = new QTableWidget(0, 3, m_cleanupSection);
    m_tableFinalCleanup->setHorizontalHeaderLabels({tr("Category"), tr("Path"), tr("Size")});
    m_tableFinalCleanup->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableFinalCleanup->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tableFinalCleanup->setAlternatingRowColors(true);
    m_tableFinalCleanup->verticalHeader()->setVisible(false);
    m_tableFinalCleanup->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_tableFinalCleanup->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_tableFinalCleanup->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    m_tableFinalCleanup->setColumnWidth(0, 140);
    m_tableFinalCleanup->setColumnWidth(2, 90);
    clnSecLay->addWidget(m_tableFinalCleanup, 1);

    m_cleanupSection->setVisible(false);
    lay->addWidget(m_cleanupSection, 1);

    return page;
}

void FolderOrganizeWizard::startInventoryScan()
{
    if (m_currentFolder.isEmpty()) return;
    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    const QString folder = m_currentFolder;
    const bool recursive = m_chkRecursive && m_chkRecursive->isChecked();

    m_isBusy = true;
    if (m_btnStartWizard) m_btnStartWizard->setEnabled(false);
    if (m_lblInventoryHint) m_lblInventoryHint->setText(tr("Scanning folder..."));
    if (m_onStatusChanged) m_onStatusChanged(true, tr("Scanning folder inventory..."));

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, folder, recursive]() {
        const auto grouped = FolderStudioEngine::collectCategorizedUserFiles(folder, recursive, *cancel);

        QHash<int, CategorySummary> summaries;
        for (auto it = grouped.constBegin(); it != grouped.constEnd(); ++it) {
            if (cancel->load(std::memory_order_relaxed)) break;
            CategorySummary s;
            s.count = it.value().size();
            QHash<QString, int> extCounts;
            for (const QString &p : it.value()) {
                if (cancel->load(std::memory_order_relaxed)) break;
                const QFileInfo fi(p);
                s.totalBytes += fi.size();
                const QString ext = fi.suffix().toUpper();
                if (!ext.isEmpty()) extCounts[ext]++;
            }
            QStringList exts = extCounts.keys();
            std::sort(exts.begin(), exts.end(), [&](const QString &a, const QString &b) {
                return extCounts[a] != extCounts[b] ? extCounts[a] > extCounts[b] : a < b;
            });
            QStringList parts;
            const int showMax = qMin(3, exts.size());
            for (int i = 0; i < showMax; ++i) {
                parts << QStringLiteral(".%1").arg(exts.at(i));
            }
            if (exts.size() > showMax) {
                parts << QStringLiteral("+%1").arg(exts.size() - showMax);
            }
            s.extSummary = parts.join(QStringLiteral(" · "));
            summaries.insert(it.key(), s);
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, grouped, summaries]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                if (cancel->load(std::memory_order_relaxed)) {
                    if (rawSelf->m_onStatusChanged) rawSelf->m_onStatusChanged(false, tr("Ready"));
                    return;
                }
                rawSelf->onInventoryReady(grouped, summaries);
                rawSelf->updateHeaderBreadcrumb();
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::onInventoryReady(const QHash<int, QStringList> &grouped,
                                            const QHash<int, CategorySummary> &summaries)
{
    m_inventoryByCategory = grouped;
    m_selectedMacroCategory = -1;
    m_selectedSubcatKeys.clear();
    m_activeSubcatFiles.clear();

    const auto sImg = summaries.value(static_cast<int>(RenameCategoryFilter::Images));
    const auto sDoc = summaries.value(static_cast<int>(RenameCategoryFilter::Documents));
    const auto sAud = summaries.value(static_cast<int>(RenameCategoryFilter::Audio));
    const auto sVid = summaries.value(static_cast<int>(RenameCategoryFilter::Video));
    const auto sArc = summaries.value(static_cast<int>(RenameCategoryFilter::Archives));
    const auto sOth = summaries.value(static_cast<int>(RenameCategoryFilter::Other));
    const int total = sImg.count + sDoc.count + sAud.count + sVid.count + sArc.count + sOth.count;

    auto setupCard = [](QPushButton *btn, const QString &label, const CategorySummary &s) {
        if (!btn) return;
        btn->blockSignals(true);
        btn->setVisible(s.count > 0);
        if (auto *card = static_cast<WizardCategoryCard *>(btn)) {
            const QString filesTxt = (s.count == 1)
                ? tr("1 file")
                : tr("%1 files").arg(s.count);
            const QString stats = QStringLiteral("%1 · %2")
                .arg(filesTxt, FolderStudioEngine::formatBytes(s.totalBytes));
            card->setCardData(label, stats, s.extSummary);
        }
        btn->blockSignals(false);
    };
    setupCard(m_tileCatImages,   tr("Images / Photos"), sImg);
    setupCard(m_tileCatDocs,     tr("Documents & PDF"), sDoc);
    setupCard(m_tileCatAudio,    tr("Audio / Music"),   sAud);
    setupCard(m_tileCatVideo,    tr("Video"),           sVid);
    setupCard(m_tileCatArchives, tr("Archives"),        sArc);
    setupCard(m_tileCatOther,    tr("Other Files"),     sOth);

    // Dynamically reflow visible soft cards into 1 or 2 balanced, centered rows
    if (m_catRowTop && m_catRowBottom) {
        auto clearRow = [](QHBoxLayout *row) {
            while (QLayoutItem *it = row->takeAt(0)) {
                if (!it->widget()) delete it;
            }
        };
        clearRow(m_catRowTop);
        clearRow(m_catRowBottom);

        struct RankedCard {
            QPushButton *card = nullptr;
            int count = 0;
            qint64 bytes = 0;
        };
        const QVector<RankedCard> allCards = {
            {m_tileCatImages,   sImg.count, sImg.totalBytes},
            {m_tileCatDocs,     sDoc.count, sDoc.totalBytes},
            {m_tileCatAudio,    sAud.count, sAud.totalBytes},
            {m_tileCatVideo,    sVid.count, sVid.totalBytes},
            {m_tileCatArchives, sArc.count, sArc.totalBytes},
            {m_tileCatOther,    sOth.count, sOth.totalBytes}
        };
        QVector<RankedCard> visibleRanked;
        for (const RankedCard &rc : allCards) {
            if (rc.card && !rc.card->isHidden()) visibleRanked.append(rc);
        }
        // Sort categories by file count descending (largest total size breaks ties)
        std::stable_sort(visibleRanked.begin(), visibleRanked.end(), [](const RankedCard &a, const RankedCard &b) {
            if (a.count != b.count) return a.count > b.count;
            return a.bytes > b.bytes;
        });

        const int n = visibleRanked.size();
        const int topCount = (n <= 3) ? n : (n == 4 ? 2 : 3);

        m_catRowTop->addStretch(1);
        for (int i = 0; i < topCount; ++i) {
            m_catRowTop->addWidget(visibleRanked.at(i).card);
        }
        m_catRowTop->addStretch(1);

        if (n > topCount) {
            m_catRowBottom->addStretch(1);
            for (int i = topCount; i < n; ++i) {
                m_catRowBottom->addWidget(visibleRanked.at(i).card);
            }
            m_catRowBottom->addStretch(1);
        }
    }

    const QString folderName = QFileInfo(m_currentFolder).fileName().isEmpty()
        ? m_currentFolder : QFileInfo(m_currentFolder).fileName();

    if (total == 0) {
        m_lblInventoryHint->setText(tr("No files found in %1. Try enabling 'Include subfolders' or open another folder.").arg(folderName));
    } else {
        m_lblInventoryHint->setText(tr("%1 file(s) found in %2 · Choose a category").arg(total).arg(folderName));
    }
    updateCategorySelectionControls();
}

void FolderOrganizeWizard::onMacroCategoryClicked(RenameCategoryFilter cat)
{
    if (m_isBusy) return;
    const int catInt = static_cast<int>(cat);
    const QStringList catFiles = m_inventoryByCategory.value(catInt);
    if (catFiles.isEmpty()) return;

    m_selectedMacroCategory = catInt;
    m_selectedSubcatKeys.clear();
    m_activeSubcatFiles = catFiles;
    startCategoryQueue();
}

void FolderOrganizeWizard::rebuildSubcategoryChips(RenameCategoryFilter cat, bool selectAllByDefault)
{
    if (!m_subcatPanel || !m_subcatChipsHost) return;

    const QStringList catFiles = m_inventoryByCategory.value(static_cast<int>(cat));
    QHash<QString, QStringList> filesBySubcat;
    QHash<QString, QString> labelsBySubcat;
    QStringList orderedKeys;

    for (const QString &p : catFiles) {
        const QString ext = QFileInfo(p).suffix().toLower();
        const SubcatDef def = classifyFileSubcategory(cat, ext);
        if (!filesBySubcat.contains(def.key)) {
            orderedKeys.append(def.key);
            labelsBySubcat.insert(def.key, def.label);
        }
        filesBySubcat[def.key].append(p);
    }

    std::sort(orderedKeys.begin(), orderedKeys.end(), [&](const QString &a, const QString &b) {
        const int ca = filesBySubcat.value(a).size();
        const int cb = filesBySubcat.value(b).size();
        return ca != cb ? ca > cb : labelsBySubcat.value(a) < labelsBySubcat.value(b);
    });

    if (selectAllByDefault) {
        m_selectedSubcatKeys.clear();
        for (const QString &key : orderedKeys) {
            m_selectedSubcatKeys.insert(key);
        }
    } else if (orderedKeys.size() == 1 && m_selectedSubcatKeys.isEmpty()) {
        m_selectedSubcatKeys.insert(orderedKeys.first());
    }

    m_lblSubcatTitle->setText(tr("Subcategories in %1:").arg(categoryDisplayName(cat)));
    m_subcatChipsHost->setUpdatesEnabled(false);
    clearChipContainer(m_subcatChipsHost);
    QLayout *lay = m_subcatChipsHost->layout();

    if (orderedKeys.size() >= 2) {
        const bool allSel = (m_selectedSubcatKeys.size() == orderedKeys.size());
        auto *allChip = new QPushButton(tr("All %1 (%2)").arg(categoryDisplayName(cat)).arg(catFiles.size()), m_subcatChipsHost);
        allChip->setObjectName(QStringLiteral("StudioFilterChip"));
        allChip->setCheckable(true);
        allChip->setChecked(allSel);
        allChip->setCursor(Qt::PointingHandCursor);
        allChip->setFixedHeight(32);
        connect(allChip, &QPushButton::clicked, this, [this, cat, orderedKeys, allSel]() {
            m_selectedSubcatKeys.clear();
            if (!allSel) {
                for (const QString &k : orderedKeys) m_selectedSubcatKeys.insert(k);
            }
            rebuildSubcategoryChips(cat);
        });
        lay->addWidget(allChip);
    }

    for (const QString &key : orderedKeys) {
        const int cnt = filesBySubcat.value(key).size();
        auto *chip = new QPushButton(QStringLiteral("%1 (%2)").arg(labelsBySubcat.value(key)).arg(cnt), m_subcatChipsHost);
        chip->setObjectName(QStringLiteral("StudioFilterChip"));
        chip->setCheckable(true);
        chip->setChecked(m_selectedSubcatKeys.contains(key));
        chip->setCursor(Qt::PointingHandCursor);
        chip->setFixedHeight(32);
        connect(chip, &QPushButton::clicked, this, [this, cat, key]() {
            if (m_selectedSubcatKeys.contains(key)) m_selectedSubcatKeys.remove(key);
            else m_selectedSubcatKeys.insert(key);
            rebuildSubcategoryChips(cat);
        });
        lay->addWidget(chip);
    }

    m_subcatChipsHost->setUpdatesEnabled(true);
    m_subcatChipsHost->updateGeometry();
    m_subcatPanel->updateGeometry();
    m_subcatPanel->setVisible(true);

    m_activeSubcatFiles.clear();
    for (const QString &key : orderedKeys) {
        if (m_selectedSubcatKeys.contains(key)) {
            m_activeSubcatFiles.append(filesBySubcat.value(key));
        }
    }
    updateCategorySelectionControls();
}

void FolderOrganizeWizard::updateCategorySelectionControls()
{
    if (!m_btnStartWizard) return;
    const int count = m_activeSubcatFiles.size();
    m_btnStartWizard->setEnabled(m_selectedMacroCategory >= 0 && count > 0 && !m_isBusy);
    m_btnStartWizard->setText(count > 0
        ? tr("Next (%1) →").arg(count)
        : tr("Next →"));
}

void FolderOrganizeWizard::startCategoryQueue()
{
    if (m_selectedMacroCategory < 0 || m_activeSubcatFiles.isEmpty()) return;
    m_activeCategory = static_cast<RenameCategoryFilter>(m_selectedMacroCategory);
    m_totalOrganizedInSession = 0;
    enterOrganizePage();
}

void FolderOrganizeWizard::enterOrganizePage()
{
    m_activeCategoryAllFiles.clear();
    for (const QString &p : m_activeSubcatFiles) {
        if (QFileInfo::exists(p)) m_activeCategoryAllFiles.append(p);
    }
    if (m_activeCategoryAllFiles.isEmpty()) {
        enterFinalSummaryStep();
        return;
    }

    m_activeWorkingFiles = m_activeCategoryAllFiles;
    m_categoryRecords.clear();
    m_photoGroupView = PhotoGroupView::Events;
    m_audioGroupView = AudioGroupView::Folder;
    m_genericGroupView = GenericGroupView::Primary;
    syncSidebarViewCombo();
    m_photoEvents.clear();
    m_selectedEventIds.clear();
    m_audioGroups.clear();
    m_selectedAudioGroupIds.clear();
    m_genericGroups.clear();
    m_selectedGenericGroupIds.clear();
    m_cachedDupGroups.clear();
    m_activePlan.clear();

    // Clear stale widgets/buttons from any previous category before switching to Page 1
    clearGroupedPhotoSections();
    if (m_planGallery) m_planGallery->clear();
    resetSidebarSearch();
    setSidebarDropHighlight(nullptr);
    if (m_groupsList) m_groupsList->clear();
    if (m_btnPlanSelectAll) m_btnPlanSelectAll->setVisible(false);
    if (m_btnPlanTrashSelected) {
        m_btnPlanTrashSelected->setVisible(false);
        m_btnPlanTrashSelected->setEnabled(false);
    }
    if (m_btnAutoOrganizeAudio) m_btnAutoOrganizeAudio->setVisible(false);
    if (m_groupsSidebar) m_groupsSidebar->setVisible(false);
    if (m_btnReviewDuplicates) m_btnReviewDuplicates->setVisible(false);
    if (m_groupedScroll && m_groupedScroll->verticalScrollBar()) m_groupedScroll->verticalScrollBar()->setValue(0);
    if (m_planGallery && m_planGallery->verticalScrollBar()) m_planGallery->verticalScrollBar()->setValue(0);
    if (m_groupsList && m_groupsList->verticalScrollBar()) m_groupsList->verticalScrollBar()->setValue(0);

    refreshGroupModeOptions();
    m_pages->setCurrentIndex(1);
    updateHeaderBreadcrumb();

    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    const QStringList files = m_activeCategoryAllFiles;
    const RenameCategoryFilter cat = m_activeCategory;

    m_isBusy = true;
    m_btnPlanApply->setEnabled(false);
    setWizardStatus(true, tr("Inspecting file details..."));

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, files, cat]() {
        const QVector<WizardFileRecord> records = FolderStudioEngine::scanCategoryFileRecords(files, cat, *cancel);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, records]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                rawSelf->setWizardStatus(false, tr("Ready"));
                if (cancel->load(std::memory_order_relaxed)) return;
                if (!rawSelf->m_pages || rawSelf->m_pages->currentIndex() != 1) return;

                rawSelf->m_categoryRecords = records;
                rawSelf->rebuildPhotoEvents();
                rawSelf->rebuildAudioGroups();
                rawSelf->rebuildGenericGroups();
                rawSelf->refreshGroupModeOptions();
                rawSelf->updateHeaderBreadcrumb();
                rawSelf->refreshGroupSavePreview();
                rawSelf->runBackgroundDuplicatesCheck();
            }, Qt::QueuedConnection);
        }
    });
}

bool FolderOrganizeWizard::usesGenericSidebarCategory() const
{
    return m_activeCategory == RenameCategoryFilter::Documents ||
           m_activeCategory == RenameCategoryFilter::Video ||
           m_activeCategory == RenameCategoryFilter::Archives ||
           m_activeCategory == RenameCategoryFilter::Other;
}

void FolderOrganizeWizard::syncSidebarViewCombo()
{
    if (!m_comboSidebarView) return;
    const bool isDark = ThemeManager::isDark(ThemeManager::effectivePreset(ThemeManager::currentPreset()));
    const QColor blueAccent = isDark ? QColor("#38bdf8") : QColor("#0284c7");
    const QColor neutralCol = isDark ? QColor("#cbd5e1") : QColor("#334155");
    auto ico = [&](VectorIcons::UiIcon type, bool accent = true) {
        return VectorIcons::createDuotoneUiIcon(type, accent ? blueAccent : neutralCol, 15);
    };

    m_comboSidebarView->blockSignals(true);
    m_comboSidebarView->clear();
    if (m_activeCategory == RenameCategoryFilter::Audio) {
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Folder), tr("By folder"), static_cast<int>(AudioGroupView::Folder));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Disc), tr("Albums & other"), static_cast<int>(AudioGroupView::AlbumsAndOther));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::User), tr("By artist"), static_cast<int>(AudioGroupView::Artist));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Calendar), tr("By year"), static_cast<int>(AudioGroupView::Year));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Music), tr("By format"), static_cast<int>(AudioGroupView::Format));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::HardDrive, false), tr("By file size"), static_cast<int>(AudioGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_audioGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Documents) {
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::File), tr("By type (PDF, Office, Text)"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Tag), tr("By format (PDF, DOCX, TXT...)"), static_cast<int>(GenericGroupView::Format));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Calendar), tr("By year"), static_cast<int>(GenericGroupView::Year));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Folder), tr("By source folder"), static_cast<int>(GenericGroupView::Folder));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::HardDrive, false), tr("By file size"), static_cast<int>(GenericGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Video) {
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Calendar), tr("By year & month"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Film), tr("By format"), static_cast<int>(GenericGroupView::Format));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Folder), tr("By source folder"), static_cast<int>(GenericGroupView::Folder));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::HardDrive, false), tr("By file size"), static_cast<int>(GenericGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Archives) {
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Archive), tr("By format (ZIP, TAR, 7Z)"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Calendar), tr("By year"), static_cast<int>(GenericGroupView::Year));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Folder), tr("By source folder"), static_cast<int>(GenericGroupView::Folder));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::HardDrive, false), tr("By file size"), static_cast<int>(GenericGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Other) {
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Grid), tr("By type (ISO, Apps, Other)"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Tag), tr("By extension"), static_cast<int>(GenericGroupView::Format));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::HardDrive, false), tr("By file size"), static_cast<int>(GenericGroupView::Size));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Calendar), tr("By year"), static_cast<int>(GenericGroupView::Year));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Folder), tr("By source folder"), static_cast<int>(GenericGroupView::Folder));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else {
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Calendar), tr("By date (events)"), static_cast<int>(PhotoGroupView::Events));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::MapPin), tr("By location"), static_cast<int>(PhotoGroupView::Location));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Folder), tr("By folder"), static_cast<int>(PhotoGroupView::Folder));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::Camera), tr("By camera"), static_cast<int>(PhotoGroupView::Camera));
        m_comboSidebarView->addItem(ico(VectorIcons::UiIcon::HardDrive, false), tr("By file size"), static_cast<int>(PhotoGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_photoGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    m_comboSidebarView->blockSignals(false);
}

void FolderOrganizeWizard::refreshGroupModeOptions()
{
    const bool isImages = (m_activeCategory == RenameCategoryFilter::Images);
    const bool isAudio = (m_activeCategory == RenameCategoryFilter::Audio);
    const bool isVideo = (m_activeCategory == RenameCategoryFilter::Video);
    if (m_chkHideThumbs) {
        if (isImages && m_chkHideThumbs->isChecked()) {
            m_chkHideThumbs->setChecked(false);
        }
        m_chkHideThumbs->setVisible(!isImages);
    }
    if (m_btnSetLocation) m_btnSetLocation->setVisible(isImages);
    if (m_btnChangeDate) m_btnChangeDate->setVisible(isImages);
    if (m_btnEditAudioTags) m_btnEditAudioTags->setVisible(isAudio);
    if (m_btnAutoOrganizeAudio) m_btnAutoOrganizeAudio->setVisible(isAudio);
    if (m_btnEditVideoTags) m_btnEditVideoTags->setVisible(isVideo);
}

void FolderOrganizeWizard::rebuildPhotoEvents()
{
    m_photoEvents.clear();
    if (m_activeCategory != RenameCategoryFilter::Images) return;

    const QSet<QString> workingSet = filteredWorkingFileSet();
    const QSet<QString> &activeSet = workingSet;

    if (m_photoGroupView == PhotoGroupView::Events) {
        QVector<const WizardFileRecord *> dated;
        QStringList undated;
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (!workingSet.contains(r.path)) continue;
            if (r.date.isValid()) dated.append(&r);
            else undated.append(r.path);
        }

        std::sort(dated.begin(), dated.end(), [](const WizardFileRecord *a, const WizardFileRecord *b) {
            return a->date != b->date ? a->date < b->date : a->path < b->path;
        });

        constexpr qint64 kEventGapDays = 2;
        QVector<PhotoEventCluster> clusters;
        int i = 0;
        while (i < dated.size()) {
            int j = i;
            QDate startD = dated.at(i)->date;
            QDate endD = startD;
            QHash<QString, int> locFreq;
            QStringList paths;

            while (j < dated.size()) {
                const WizardFileRecord *rec = dated.at(j);
                if (endD.daysTo(rec->date) > kEventGapDays) break;
                endD = rec->date;
                paths.append(rec->path);
                if (!rec->location.isEmpty()) locFreq[rec->location]++;
                ++j;
            }

            QString topLoc;
            int topCnt = 0;
            for (auto it = locFreq.constBegin(); it != locFreq.constEnd(); ++it) {
                if (it.value() > topCnt) { topCnt = it.value(); topLoc = it.key(); }
            }
            const QLocale loc;
            const QString dateStr = (startD == endD)
                ? loc.toString(startD, QStringLiteral("dd MMM yyyy"))
                : (startD.year() == endD.year() && startD.month() == endD.month()
                    ? QStringLiteral("%1–%2").arg(loc.toString(startD, QStringLiteral("dd")), loc.toString(endD, QStringLiteral("dd MMM yyyy")))
                    : QStringLiteral("%1 – %2").arg(loc.toString(startD, QStringLiteral("dd MMM")), loc.toString(endD, QStringLiteral("dd MMM yyyy"))));

            PhotoEventCluster ev;
            ev.id = QStringLiteral("%1_%2").arg(startD.toString(Qt::ISODate), endD.toString(Qt::ISODate));
            ev.label = topLoc.isEmpty() ? dateStr : QStringLiteral("%1\n%2").arg(dateStr, topLoc);
            ev.startDate = startD;
            ev.endDate = endD;
            ev.topLocation = topLoc;
            ev.paths = std::move(paths);
            clusters.append(std::move(ev));
            i = j;
        }

        std::reverse(clusters.begin(), clusters.end());
        m_photoEvents = std::move(clusters);

        if (!undated.isEmpty()) {
            PhotoEventCluster noDate;
            noDate.id = QStringLiteral("no_date");
            noDate.label = tr("No date");
            noDate.paths = std::move(undated);
            m_photoEvents.append(std::move(noDate));
        }
    } else if (m_photoGroupView == PhotoGroupView::Location) {
        QHash<QString, QStringList> byLoc;
        QStringList noLoc;
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (!workingSet.contains(r.path)) continue;
            if (!r.location.isEmpty()) byLoc[r.location].append(r.path);
            else noLoc.append(r.path);
        }
        QStringList keys = byLoc.keys();
        std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) {
            return a.compare(b, Qt::CaseInsensitive) < 0;
        });
        for (const QString &k : keys) {
            PhotoEventCluster ev;
            ev.id = QStringLiteral("loc:") + k;
            ev.label = k;
            ev.topLocation = k;
            ev.paths = byLoc.value(k);
            m_photoEvents.append(std::move(ev));
        }
        if (!noLoc.isEmpty()) {
            PhotoEventCluster ev;
            ev.id = QStringLiteral("loc:__none__");
            ev.label = tr("No location");
            ev.paths = std::move(noLoc);
            m_photoEvents.append(std::move(ev));
        }
    } else if (m_photoGroupView == PhotoGroupView::Camera) {
        QHash<QString, QStringList> byCam;
        QStringList noCam;
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (!workingSet.contains(r.path)) continue;
            if (!r.camera.isEmpty()) {
                QString cleanCam = r.camera;
                cleanCam.replace(QLatin1Char('_'), QLatin1Char(' '));
                byCam[cleanCam].append(r.path);
            } else {
                noCam.append(r.path);
            }
        }
        QStringList keys = byCam.keys();
        std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) {
            return a.compare(b, Qt::CaseInsensitive) < 0;
        });
        for (const QString &k : keys) {
            PhotoEventCluster ev;
            ev.id = QStringLiteral("cam:") + k;
            ev.label = k;
            ev.paths = byCam.value(k);
            m_photoEvents.append(std::move(ev));
        }
        if (!noCam.isEmpty()) {
            PhotoEventCluster ev;
            ev.id = QStringLiteral("cam:__none__");
            ev.label = tr("Other Photos (no camera)");
            ev.paths = std::move(noCam);
            m_photoEvents.append(std::move(ev));
        }
    } else if (m_photoGroupView == PhotoGroupView::Size) {
        constexpr qint64 k2MB = 2LL * 1024 * 1024;
        constexpr qint64 k10MB = 10LL * 1024 * 1024;
        QVector<const WizardFileRecord *> largeRecs, medRecs, smallRecs;
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (!workingSet.contains(r.path)) continue;
            if (r.sizeBytes > k10MB) largeRecs.append(&r);
            else if (r.sizeBytes >= k2MB) medRecs.append(&r);
            else smallRecs.append(&r);
        }
        auto sortBySizeDesc = [](QVector<const WizardFileRecord *> &recs) -> QStringList {
            std::sort(recs.begin(), recs.end(), [](const WizardFileRecord *a, const WizardFileRecord *b) {
                if (a->sizeBytes != b->sizeBytes) return a->sizeBytes > b->sizeBytes;
                return QFileInfo(a->path).fileName().localeAwareCompare(QFileInfo(b->path).fileName()) < 0;
            });
            QStringList out;
            out.reserve(recs.size());
            for (const WizardFileRecord *r : recs) out.append(r->path);
            return out;
        };
        QStringList large = sortBySizeDesc(largeRecs);
        QStringList med = sortBySizeDesc(medRecs);
        QStringList small = sortBySizeDesc(smallRecs);
        if (!large.isEmpty()) {
            PhotoEventCluster ev;
            ev.id = QStringLiteral("size:large");
            ev.label = tr("Large (> 10 MB)");
            ev.paths = std::move(large);
            m_photoEvents.append(std::move(ev));
        }
        if (!med.isEmpty()) {
            PhotoEventCluster ev;
            ev.id = QStringLiteral("size:medium");
            ev.label = tr("Medium (2–10 MB)");
            ev.paths = std::move(med);
            m_photoEvents.append(std::move(ev));
        }
        if (!small.isEmpty()) {
            PhotoEventCluster ev;
            ev.id = QStringLiteral("size:small");
            ev.label = tr("Small (< 2 MB)");
            ev.paths = std::move(small);
            m_photoEvents.append(std::move(ev));
        }
    } else if (m_photoGroupView == PhotoGroupView::Folder) {
        const QDir rootDir(m_currentFolder);
        QHash<QString, PhotoEventCluster> buckets;
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (!activeSet.contains(r.path)) continue;
            const QString rel = rootDir.relativeFilePath(QFileInfo(r.path).absolutePath());
            QString key, label;
            if (rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String(".."))) {
                key = QStringLiteral("dir:__root__");
                label = tr("Main folder");
            } else {
                key = QStringLiteral("dir:") + rel;
                label = rel;
            }
            auto &ev = buckets[key];
            if (ev.id.isEmpty()) {
                ev.id = key;
                ev.label = label;
            }
            ev.paths.append(r.path);
        }
        for (auto it = buckets.begin(); it != buckets.end(); ++it) {
            std::sort(it.value().paths.begin(), it.value().paths.end(), [](const QString &a, const QString &b) {
                return QFileInfo(a).fileName().localeAwareCompare(QFileInfo(b).fileName()) < 0;
            });
            m_photoEvents.append(std::move(it.value()));
        }
        std::sort(m_photoEvents.begin(), m_photoEvents.end(), [](const PhotoEventCluster &a, const PhotoEventCluster &b) {
            const bool aRoot = (a.id == QLatin1String("dir:__root__"));
            const bool bRoot = (b.id == QLatin1String("dir:__root__"));
            if (aRoot != bRoot) return aRoot;
            return a.label.localeAwareCompare(b.label) < 0;
        });
    }

    // Prune stale group selections
    QSet<QString> validIds;
    for (const auto &ev : m_photoEvents) validIds.insert(ev.id);
    for (auto it = m_selectedEventIds.begin(); it != m_selectedEventIds.end(); ) {
        if (!validIds.contains(*it)) it = m_selectedEventIds.erase(it);
        else ++it;
    }

    // Auto-select ONLY when there is a single photo group; if 2+ groups exist, require explicit selection
    if (m_photoEvents.size() == 1 && m_selectedEventIds.isEmpty()) {
        m_selectedEventIds.insert(m_photoEvents.first().id);
    }
}

void FolderOrganizeWizard::rebuildAudioGroups()
{
    m_audioGroups.clear();
    if (m_activeCategory != RenameCategoryFilter::Audio) return;

    const QSet<QString> activeSet = filteredWorkingFileSet();
    QVector<WizardFileRecord> activeRecs;
    activeRecs.reserve(m_activeWorkingFiles.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (activeSet.contains(r.path)) activeRecs.append(r);
    }
    if (activeRecs.isEmpty()) return;

    if (m_audioGroupView == AudioGroupView::Folder) {
        m_audioGroups = FolderStudioEngine::buildAudioFolderClusters(activeRecs, m_currentFolder);
    } else {
        // Group by Album (merging tracks with the same album title across folders, while keeping
        // tracks without an Album tag grouped by their parent folder), Artist, Year, Format, or Size tier.
        QHash<QString, QVector<const WizardFileRecord *>> buckets;
        QHash<QString, QString> displayLabels;
        constexpr qint64 k5MB = 5LL * 1024 * 1024;
        constexpr qint64 k25MB = 25LL * 1024 * 1024;

        for (const WizardFileRecord &r : activeRecs) {
            QString key;
            QString label;
            if (m_audioGroupView == AudioGroupView::AlbumsAndOther) {
                const QString alb = r.album.trimmed();
                if (!alb.isEmpty()) {
                    key = QStringLiteral("alb:") + alb.toLower();
                    label = alb;
                } else {
                    const QString dir = QDir::cleanPath(r.parentDirPath);
                    const QString dirName = r.parentDirName.isEmpty() ? tr("Root") : r.parentDirName;
                    key = QStringLiteral("noalb:") + dir;
                    label = tr("%1 (No Album)").arg(dirName);
                }
            } else if (m_audioGroupView == AudioGroupView::Artist) {
                const QString art = !r.albumArtist.isEmpty() ? r.albumArtist : r.artist;
                key = art.isEmpty() ? QStringLiteral("art:__none__") : (QStringLiteral("art:") + art.toLower());
                label = art.isEmpty() ? tr("Unknown Artist") : art;
            } else if (m_audioGroupView == AudioGroupView::Year) {
                key = r.year.isEmpty() ? QStringLiteral("yr:__none__") : (QStringLiteral("yr:") + r.year);
                label = r.year.isEmpty() ? tr("No Year") : r.year;
            } else if (m_audioGroupView == AudioGroupView::Format) {
                const QString ext = r.ext.toUpper();
                key = QStringLiteral("fmt:") + ext;
                label = ext.isEmpty() ? tr("Other") : ext;
            } else {
                if (r.sizeBytes > k25MB) {
                    key = QStringLiteral("asize:2_large");
                    label = tr("Large (> 25 MB)");
                } else if (r.sizeBytes >= k5MB) {
                    key = QStringLiteral("asize:1_medium");
                    label = tr("Medium (5–25 MB)");
                } else {
                    key = QStringLiteral("asize:0_small");
                    label = tr("Small (< 5 MB)");
                }
            }
            buckets[key].append(&r);
            if (!displayLabels.contains(key)) displayLabels.insert(key, label);
        }

        for (auto it = buckets.constBegin(); it != buckets.constEnd(); ++it) {
            AudioGroupCluster c;
            c.id = it.key();
            c.kind = AudioClusterKind::Album;
            c.label = displayLabels.value(it.key());
            int withTag = 0, withAlbum = 0, withCov = 0;
            QVector<const WizardFileRecord *> vec = it.value();
            if (m_audioGroupView == AudioGroupView::Size) {
                std::sort(vec.begin(), vec.end(), [](const WizardFileRecord *a, const WizardFileRecord *b) {
                    if (a->sizeBytes != b->sizeBytes) return a->sizeBytes > b->sizeBytes;
                    return QFileInfo(a->path).fileName().localeAwareCompare(QFileInfo(b->path).fileName()) < 0;
                });
            }
            c.paths.reserve(vec.size());
            for (const WizardFileRecord *r : vec) {
                c.paths.append(r->path);
                if (!r->artist.isEmpty() && !r->title.isEmpty()) ++withTag;
                if (!r->album.trimmed().isEmpty()) ++withAlbum;
                if (r->hasEmbeddedCover || !r->folderCoverPath.isEmpty()) ++withCov;
                if (r->hasEmbeddedCover) c.hasEmbeddedCover = true;
                if (c.coverPath.isEmpty() && !r->folderCoverPath.isEmpty()) c.coverPath = r->folderCoverPath;
            }
            if (!vec.isEmpty() && c.sourceFolder.isEmpty()) {
                c.sourceFolder = QDir::cleanPath(vec.first()->parentDirPath);
            }
            FolderStudioEngine::evaluateAudioGroupHealth(c, vec, m_currentFolder);
            if (m_audioGroupView == AudioGroupView::AlbumsAndOther && c.id.startsWith(QLatin1String("alb:"))) {
                c.album = c.label;
                if (c.isCompilation) {
                    c.artist = tr("Various Artists");
                }
            }

            m_audioGroups.append(std::move(c));
        }

        const bool isSizeView = (m_audioGroupView == AudioGroupView::Size);
        std::sort(m_audioGroups.begin(), m_audioGroups.end(), [isSizeView](const AudioGroupCluster &a, const AudioGroupCluster &b) {
            if (isSizeView) return a.id > b.id;
            const bool aNone = a.id.endsWith(QLatin1String("__none__"));
            const bool bNone = b.id.endsWith(QLatin1String("__none__"));
            if (aNone != bNone) return !aNone;
            return a.label.localeAwareCompare(b.label) < 0;
        });
    }

    // Prune stale selections
    QSet<QString> validIds;
    for (const auto &g : m_audioGroups) validIds.insert(g.id);
    for (auto it = m_selectedAudioGroupIds.begin(); it != m_selectedAudioGroupIds.end(); ) {
        if (!validIds.contains(*it)) it = m_selectedAudioGroupIds.erase(it);
        else ++it;
    }

    // Auto-select ONLY when there is a single audio group
    if (m_audioGroups.size() == 1 && m_selectedAudioGroupIds.isEmpty()) {
        m_selectedAudioGroupIds.insert(m_audioGroups.first().id);
    }
}

void FolderOrganizeWizard::rebuildGenericGroups()
{
    m_genericGroups.clear();
    if (!usesGenericSidebarCategory()) return;

    const QSet<QString> activeSet = filteredWorkingFileSet();
    QVector<const WizardFileRecord *> activeRecs;
    activeRecs.reserve(m_activeWorkingFiles.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (activeSet.contains(r.path)) activeRecs.append(&r);
    }
    if (activeRecs.isEmpty()) return;

    const QDir rootDir(m_currentFolder);
    const bool isVideo = (m_activeCategory == RenameCategoryFilter::Video);
    const qint64 kSmallLim = isVideo ? (50LL * 1024 * 1024) : (2LL * 1024 * 1024);
    const qint64 kLargeLim = isVideo ? (500LL * 1024 * 1024) : (20LL * 1024 * 1024);

    QHash<QString, GenericGroupCluster> buckets;
    for (const WizardFileRecord *r : activeRecs) {
        QString key, icon, label;
        const QString ext = r->ext.toLower();

        if (m_genericGroupView == GenericGroupView::Primary) {
            if (m_activeCategory == RenameCategoryFilter::Documents) {
                const SubcatDef sd = classifyFileSubcategory(RenameCategoryFilter::Documents, ext);
                key = QStringLiteral("doc:") + sd.key;
                label = sd.label;
                icon = (sd.key == QLatin1String("pdf")) ? QStringLiteral("📕")
                     : (sd.key == QLatin1String("office") ? QStringLiteral("📊") : QStringLiteral("📝"));
            } else if (m_activeCategory == RenameCategoryFilter::Video) {
                if (r->date.isValid()) {
                    key = QStringLiteral("ym:") + r->date.toString(QStringLiteral("yyyy-MM"));
                    label = QLocale().toString(r->date, QStringLiteral("MMM yyyy"));
                } else {
                    key = QStringLiteral("ym:__none__");
                    label = tr("No date");
                }
                icon = QStringLiteral("📅");
            } else if (m_activeCategory == RenameCategoryFilter::Other) {
                const SubcatDef sd = classifyFileSubcategory(RenameCategoryFilter::Other, ext);
                key = QStringLiteral("oth:") + sd.key;
                label = sd.label;
                icon = (sd.key == QLatin1String("disk_img")) ? QStringLiteral("💿")
                     : (sd.key == QLatin1String("installers") ? QStringLiteral("⚙") : QStringLiteral("🧩"));
            } else {
                const SubcatDef sd = classifyFileSubcategory(RenameCategoryFilter::Archives, ext);
                key = QStringLiteral("arc:") + sd.key;
                label = sd.label;
                icon = QStringLiteral("📦");
            }
        } else if (m_genericGroupView == GenericGroupView::Year) {
            if (r->date.isValid()) {
                key = QStringLiteral("yr:") + r->date.toString(QStringLiteral("yyyy"));
                label = r->date.toString(QStringLiteral("yyyy"));
            } else {
                key = QStringLiteral("yr:__none__");
                label = tr("No date");
            }
            icon = QStringLiteral("📅");
        } else if (m_genericGroupView == GenericGroupView::Format) {
            const QString up = ext.isEmpty() ? tr("Other") : ext.toUpper();
            key = QStringLiteral("fmt:") + up;
            label = up;
            icon = isVideo ? QStringLiteral("🎬") : QStringLiteral("📄");
        } else if (m_genericGroupView == GenericGroupView::Folder) {
            const QString rel = rootDir.relativeFilePath(QFileInfo(r->path).absolutePath());
            if (rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String(".."))) {
                key = QStringLiteral("dir:__root__");
                label = tr("Main folder");
            } else {
                key = QStringLiteral("dir:") + rel;
                label = rel;
            }
            icon = QStringLiteral("📁");
        } else {
            if (r->sizeBytes > kLargeLim) {
                key = QStringLiteral("sz:2_large");
                label = isVideo ? tr("Large (> 500 MB)") : tr("Large (> 20 MB)");
            } else if (r->sizeBytes >= kSmallLim) {
                key = QStringLiteral("sz:1_medium");
                label = isVideo ? tr("Medium (50–500 MB)") : tr("Medium (2–20 MB)");
            } else {
                key = QStringLiteral("sz:0_small");
                label = isVideo ? tr("Small (< 50 MB)") : tr("Small (< 2 MB)");
            }
            icon = QStringLiteral("💾");
        }

        auto &c = buckets[key];
        if (c.id.isEmpty()) {
            c.id = key;
            c.icon = icon;
            c.label = label;
        }
        c.paths.append(r->path);
    }

    QHash<QString, qint64> sizeByPath;
    if (m_genericGroupView == GenericGroupView::Size) {
        sizeByPath.reserve(activeRecs.size());
        for (const WizardFileRecord *r : activeRecs) {
            sizeByPath.insert(r->path, r->sizeBytes);
        }
    }

    for (auto it = buckets.begin(); it != buckets.end(); ++it) {
        if (m_genericGroupView == GenericGroupView::Size) {
            std::sort(it.value().paths.begin(), it.value().paths.end(), [&sizeByPath](const QString &a, const QString &b) {
                const qint64 sa = sizeByPath.value(a, 0);
                const qint64 sb = sizeByPath.value(b, 0);
                if (sa != sb) return sa > sb;
                return QFileInfo(a).fileName().localeAwareCompare(QFileInfo(b).fileName()) < 0;
            });
        } else {
            std::sort(it.value().paths.begin(), it.value().paths.end(), [](const QString &a, const QString &b) {
                return QFileInfo(a).fileName().localeAwareCompare(QFileInfo(b).fileName()) < 0;
            });
        }
        m_genericGroups.append(std::move(it.value()));
    }

    std::sort(m_genericGroups.begin(), m_genericGroups.end(), [this](const GenericGroupCluster &a, const GenericGroupCluster &b) {
        const bool aNone = a.id.endsWith(QLatin1String("__none__"));
        const bool bNone = b.id.endsWith(QLatin1String("__none__"));
        if (aNone != bNone) return !aNone;
        if (m_genericGroupView == GenericGroupView::Year ||
            (m_genericGroupView == GenericGroupView::Primary && m_activeCategory == RenameCategoryFilter::Video)) {
            return a.id > b.id; // Newest first
        }
        if (m_genericGroupView == GenericGroupView::Size) {
            return a.id > b.id; // Large -> Medium -> Small
        }
        return a.label.localeAwareCompare(b.label) < 0;
    });

    // Prune stale selections
    QSet<QString> validIds;
    for (const auto &g : m_genericGroups) validIds.insert(g.id);
    for (auto it = m_selectedGenericGroupIds.begin(); it != m_selectedGenericGroupIds.end(); ) {
        if (!validIds.contains(*it)) it = m_selectedGenericGroupIds.erase(it);
        else ++it;
    }

    if (m_genericGroups.size() == 1 && m_selectedGenericGroupIds.isEmpty()) {
        m_selectedGenericGroupIds.insert(m_genericGroups.first().id);
    }
}

bool FolderOrganizeWizard::isSidebarSearchActive() const
{
    return m_editSidebarSearch && !m_editSidebarSearch->text().trimmed().isEmpty();
}

QString FolderOrganizeWizard::buildSearchCorpusForRecord(const WizardFileRecord &r) const
{
    const QFileInfo fi(r.path);
    QStringList parts;
    parts.reserve(10);
    parts << fi.fileName() << r.parentDirName << r.ext;
    if (!r.location.isEmpty())    parts << r.location;
    if (!r.camera.isEmpty())      parts << r.camera;
    if (r.date.isValid())         parts << r.date.toString(QStringLiteral("yyyy-MM-dd yyyy"));
    if (!r.title.isEmpty())       parts << r.title;
    if (!r.artist.isEmpty())      parts << r.artist;
    if (!r.albumArtist.isEmpty()) parts << r.albumArtist;
    if (!r.album.isEmpty())       parts << r.album;
    if (!r.genre.isEmpty())       parts << r.genre;
    if (!r.year.isEmpty())        parts << r.year;
    return parts.join(QLatin1Char(' ')).toLower();
}

bool FolderOrganizeWizard::matchesSidebarSearch(const QString &path, const WizardFileRecord *rec) const
{
    if (!isSidebarSearchActive()) return true;
    const QString rawQuery = m_editSidebarSearch->text().trimmed().toLower();
    const QStringList tokens = rawQuery.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (tokens.isEmpty()) return true;

    QStringList includeTerms;
    QStringList excludeTerms;
    for (const QString &tok : tokens) {
        if (tok.startsWith(QLatin1Char('-')) && tok.size() > 1) {
            excludeTerms.append(tok.mid(1));
        } else if (tok != QLatin1String("-")) {
            includeTerms.append(tok);
        }
    }

    const QString corpus = rec
        ? buildSearchCorpusForRecord(*rec)
        : (QFileInfo(path).fileName() + QLatin1Char(' ') + QFileInfo(path).dir().dirName()).toLower();

    for (const QString &ex : excludeTerms) {
        if (corpus.contains(ex)) return false;
    }

    const bool deepActive = (m_btnSidebarDeepSearch && m_btnSidebarDeepSearch->isVisible() &&
                             m_btnSidebarDeepSearch->isChecked() && m_sidebarHasDeepResults);
    if (deepActive && m_sidebarDeepExcludedPaths.contains(path)) {
        return false;
    }

    bool allIncluded = true;
    for (const QString &inc : includeTerms) {
        if (!corpus.contains(inc)) {
            allIncluded = false;
            break;
        }
    }
    if (allIncluded) return true;

    if (deepActive && m_sidebarDeepMatchedPaths.contains(path)) {
        return true;
    }
    return false;
}

QSet<QString> FolderOrganizeWizard::filteredWorkingFileSet() const
{
    if (!isSidebarSearchActive()) {
        return QSet<QString>(m_activeWorkingFiles.begin(), m_activeWorkingFiles.end());
    }
    QHash<QString, const WizardFileRecord *> recByPath;
    recByPath.reserve(m_categoryRecords.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        recByPath.insert(r.path, &r);
    }
    QSet<QString> out;
    out.reserve(m_activeWorkingFiles.size());
    for (const QString &p : m_activeWorkingFiles) {
        if (matchesSidebarSearch(p, recByPath.value(p, nullptr))) {
            out.insert(p);
        }
    }
    return out;
}

void FolderOrganizeWizard::resetSidebarSearch()
{
    resetCardSubgroupModes();
    if (m_sidebarSearchTimer) m_sidebarSearchTimer->stop();
    if (m_sidebarDeepTimer) m_sidebarDeepTimer->stop();
    if (m_sidebarDeepGeneration) m_sidebarDeepGeneration->fetch_add(1, std::memory_order_relaxed);
    m_sidebarDeepMatchedPaths.clear();
    m_sidebarDeepExcludedPaths.clear();
    m_sidebarHasDeepResults = false;
    if (m_editSidebarSearch) {
        m_editSidebarSearch->blockSignals(true);
        m_editSidebarSearch->clear();
        m_editSidebarSearch->blockSignals(false);
    }
    if (m_btnSidebarDeepSearch) {
        m_btnSidebarDeepSearch->blockSignals(true);
        m_btnSidebarDeepSearch->setChecked(false);
        m_btnSidebarDeepSearch->blockSignals(false);
    }
}

void FolderOrganizeWizard::onSidebarSearchChanged()
{
    if (m_sidebarDeepGeneration) m_sidebarDeepGeneration->fetch_add(1, std::memory_order_relaxed);
    if (m_sidebarDeepTimer) m_sidebarDeepTimer->stop();
    m_sidebarDeepMatchedPaths.clear();
    m_sidebarDeepExcludedPaths.clear();
    m_sidebarHasDeepResults = false;

    if (m_activeCategory == RenameCategoryFilter::Images) {
        rebuildPhotoEvents();
    } else if (m_activeCategory == RenameCategoryFilter::Audio) {
        rebuildAudioGroups();
    } else if (usesGenericSidebarCategory()) {
        rebuildGenericGroups();
    }
    populatePlanGallery(m_activePlan);

    if (isSidebarSearchActive() && m_btnSidebarDeepSearch &&
        m_btnSidebarDeepSearch->isVisible() && m_btnSidebarDeepSearch->isChecked()) {
        if (m_sidebarDeepTimer) m_sidebarDeepTimer->start();
    }
}

void FolderOrganizeWizard::triggerAsyncSidebarDeepSearch()
{
    if (!isSidebarSearchActive() || !m_btnSidebarDeepSearch ||
        !m_btnSidebarDeepSearch->isVisible() || !m_btnSidebarDeepSearch->isChecked()) {
        return;
    }

    const QString rawQuery = m_editSidebarSearch->text().trimmed().toLower();
    const QStringList tokens = rawQuery.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    QStringList includeTerms;
    QStringList excludeTerms;
    for (const QString &tok : tokens) {
        if (tok.startsWith(QLatin1Char('-')) && tok.size() > 1) {
            excludeTerms.append(tok.mid(1));
        } else if (tok != QLatin1String("-")) {
            includeTerms.append(tok);
        }
    }
    if (includeTerms.isEmpty() && excludeTerms.isEmpty()) return;

    const quint64 gen = m_sidebarDeepGeneration->fetch_add(1, std::memory_order_relaxed) + 1;

    QHash<QString, const WizardFileRecord *> recByPath;
    recByPath.reserve(m_categoryRecords.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        recByPath.insert(r.path, &r);
    }

    struct DeepCandidate {
        QString path;
        FileCategory cat;
        QString baseCorpus;
        bool alreadyMatchedInMemory = false;
    };
    QList<DeepCandidate> candidates;
    candidates.reserve(m_activeWorkingFiles.size());
    for (const QString &p : m_activeWorkingFiles) {
        const WizardFileRecord *rec = recByPath.value(p, nullptr);
        const bool alreadyMatched = matchesSidebarSearch(p, rec);
        // When there are no exclusion terms, skip files already matched by fast in-memory metadata
        // to avoid redundant disk I/O. When excludeTerms are present, still verify deep content so
        // excluded terms inside PDF/text/EXIF properly filter out filename-matched files.
        if (alreadyMatched && excludeTerms.isEmpty()) continue;
        const QString ext = QFileInfo(p).suffix().toLower();
        FileCategory fcat = PluginManager::categorizeByExtensionFast(ext);
        if (fcat == FileCategory::Unknown && m_activeCategory == RenameCategoryFilter::Documents) {
            fcat = FileCategory::Text;
        }
        if (fcat != FileCategory::Text && fcat != FileCategory::Pdf &&
            fcat != FileCategory::Archive && fcat != FileCategory::Image) {
            continue;
        }
        const QString baseCorpus = rec
            ? buildSearchCorpusForRecord(*rec)
            : (QFileInfo(p).fileName() + QLatin1Char(' ') + QFileInfo(p).dir().dirName()).toLower();
        candidates.append({p, fcat, baseCorpus, alreadyMatched});
    }

    if (candidates.isEmpty()) return;

    auto genPtr = m_sidebarDeepGeneration;
    auto alive = m_aliveFlag;
    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, genPtr, gen, includeTerms, excludeTerms, candidates]() {
        QSet<QString> matched;
        QSet<QString> excluded;
        for (const DeepCandidate &c : candidates) {
            if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) {
                return;
            }
            const bool deepOk = BubezDeepSearch::matchesMultiTermDeep(
                c.baseCorpus, c.path, c.cat, includeTerms, excludeTerms);
            if (c.alreadyMatchedInMemory) {
                if (!deepOk) {
                    excluded.insert(c.path);
                }
            } else if (deepOk) {
                matched.insert(c.path);
            }
        }
        if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) {
            return;
        }
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, genPtr, gen, matched, excluded]() {
                if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) return;
                rawSelf->m_sidebarDeepMatchedPaths = matched;
                rawSelf->m_sidebarDeepExcludedPaths = excluded;
                rawSelf->m_sidebarHasDeepResults = true;
                if (rawSelf->m_activeCategory == RenameCategoryFilter::Images) {
                    rawSelf->rebuildPhotoEvents();
                } else if (rawSelf->usesGenericSidebarCategory()) {
                    rawSelf->rebuildGenericGroups();
                }
                rawSelf->populatePlanGallery(rawSelf->m_activePlan);
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::updateLeftSidebarVisibility()
{
    if (m_comboSidebarView) {
        m_comboSidebarView->setVisible(m_activeCategory == RenameCategoryFilter::Images ||
                                       m_activeCategory == RenameCategoryFilter::Audio ||
                                       usesGenericSidebarCategory());
    }
    if (m_btnSidebarDeepSearch) {
        // Show Deep toggle only where disk content/EXIF adds value beyond already-loaded in-memory tags
        const bool supportsDeep = (m_activeCategory == RenameCategoryFilter::Documents ||
                                   m_activeCategory == RenameCategoryFilter::Archives ||
                                   m_activeCategory == RenameCategoryFilter::Images);
        m_btnSidebarDeepSearch->setVisible(supportsDeep);
        if (!supportsDeep && m_btnSidebarDeepSearch->isChecked()) {
            m_btnSidebarDeepSearch->blockSignals(true);
            m_btnSidebarDeepSearch->setChecked(false);
            m_btnSidebarDeepSearch->blockSignals(false);
        }
    }
    if (m_chkAudioOnlyIssues) {
        m_chkAudioOnlyIssues->setVisible(m_activeCategory == RenameCategoryFilter::Audio);
    }
    if (m_groupsSidebar) {
        const bool audioFilterActive = (m_activeCategory == RenameCategoryFilter::Audio &&
                                        m_chkAudioOnlyIssues && m_chkAudioOnlyIssues->isChecked() &&
                                        !m_audioGroups.isEmpty());
        const bool hasGroups = isSidebarSearchActive() || audioFilterActive ||
                               (m_groupsList && m_groupsList->count() > 1);
        m_groupsSidebar->setVisible(hasGroups);
    }
}

void FolderOrganizeWizard::scheduleRefreshPreview()
{
    if (m_planRefreshTimer) m_planRefreshTimer->start();
}

void FolderOrganizeWizard::refreshGroupSavePreview()
{
    if (m_activeWorkingFiles.isEmpty()) {
        populatePlanGallery({});
        return;
    }

    OrganizeOptions opts;
    opts.mode = OrganizeMode::Flatten;
    opts.destRootFolder = m_destRootFolder.isEmpty() ? defaultSiblingDestRoot() : m_destRootFolder;
    opts.customFolderName = QString();
    opts.categoryFilter = m_activeCategory;
    opts.renameFiles = false;
    opts.copyInsteadOfMove = false;
    opts.conflictPolicy = OrganizeConflictPolicy::AutoRename;

    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    const QString folder = m_currentFolder;
    const QStringList files = m_activeWorkingFiles;

    m_isBusy = true;
    if (m_onStatusChanged) m_onStatusChanged(true, tr("Building preview..."));

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, folder, files, opts]() {
        const QList<MovePlanItem> plan = FolderStudioEngine::planOrganizationForFiles(folder, files, opts, *cancel);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, plan]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                if (rawSelf->m_onStatusChanged) rawSelf->m_onStatusChanged(false, tr("Ready"));
                if (cancel->load(std::memory_order_relaxed)) return;
                if (!rawSelf->m_pages || rawSelf->m_pages->currentIndex() != 1) return;
                rawSelf->populatePlanGallery(plan);
            }, Qt::QueuedConnection);
        }
    });
}

QList<MovePlanItem> FolderOrganizeWizard::visibleActivePlanItems() const
{
    const bool usePhotoEvents = (m_activeCategory == RenameCategoryFilter::Images);
    const bool useAudioGroups = (m_activeCategory == RenameCategoryFilter::Audio);

    if (usePhotoEvents && !m_selectedEventIds.isEmpty()) {
        QSet<QString> allowed;
        for (const auto &ev : m_photoEvents) {
            if (m_selectedEventIds.contains(ev.id)) {
                for (const QString &p : ev.paths) allowed.insert(p);
            }
        }
        QList<MovePlanItem> out;
        for (const MovePlanItem &m : m_activePlan) {
            if (allowed.contains(m.sourcePath)) out.append(m);
        }
        return out;
    }

    if (useAudioGroups && !m_selectedAudioGroupIds.isEmpty()) {
        QSet<QString> allowed;
        for (const auto &g : m_audioGroups) {
            if (m_selectedAudioGroupIds.contains(g.id)) {
                for (const QString &p : g.paths) allowed.insert(p);
            }
        }
        QList<MovePlanItem> out;
        for (const MovePlanItem &m : m_activePlan) {
            if (allowed.contains(m.sourcePath)) out.append(m);
        }
        return out;
    }

    const bool useGenericGroups = usesGenericSidebarCategory();
    if (useGenericGroups && !m_selectedGenericGroupIds.isEmpty()) {
        QSet<QString> allowed;
        for (const auto &g : m_genericGroups) {
            if (m_selectedGenericGroupIds.contains(g.id)) {
                for (const QString &p : g.paths) allowed.insert(p);
            }
        }
        QList<MovePlanItem> out;
        for (const MovePlanItem &m : m_activePlan) {
            if (allowed.contains(m.sourcePath)) out.append(m);
        }
        return out;
    }

    const bool searchActive = isSidebarSearchActive();
    if (searchActive) {
        const QSet<QString> matchedSet = filteredWorkingFileSet();
        QList<MovePlanItem> out;
        out.reserve(matchedSet.size());
        for (const MovePlanItem &m : m_activePlan) {
            if (matchedSet.contains(m.sourcePath)) out.append(m);
        }
        return out;
    }

    return m_activePlan;
}

void FolderOrganizeWizard::populatePlanGallery(const QList<MovePlanItem> &plan)
{
    m_activePlan = plan;
    if (m_thumbGeneration) m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    if (!m_planGallery) return;

    // Preserve scroll positions across gallery rebuilds (e.g. after trashing or rotating a file)
    const int savedGroupedScrollY = (m_groupedScroll && m_groupedScroll->verticalScrollBar())
                                        ? m_groupedScroll->verticalScrollBar()->value()
                                        : 0;
    const int savedFlatScrollY = (m_planGallery && m_planGallery->verticalScrollBar())
                                     ? m_planGallery->verticalScrollBar()->value()
                                     : 0;
    const int savedSidebarScrollY = (m_groupsList && m_groupsList->verticalScrollBar())
                                        ? m_groupsList->verticalScrollBar()->value()
                                        : 0;

    auto restoreScrollDeferred = [](QAbstractScrollArea *area, int targetY) {
        if (!area || !area->verticalScrollBar()) return;
        QScrollBar *vbar = area->verticalScrollBar();
        vbar->setValue(std::clamp(targetY, vbar->minimum(), vbar->maximum()));
        QPointer<QAbstractScrollArea> safeArea(area);
        QTimer::singleShot(0, area, [safeArea, targetY]() {
            if (!safeArea || !safeArea->verticalScrollBar()) return;
            QScrollBar *vb = safeArea->verticalScrollBar();
            vb->setValue(std::clamp(targetY, vb->minimum(), vb->maximum()));
        });
    };

    QSet<QString> prevChecked;
    for (QListWidget *lw : activeGalleryLists()) {
        if (!lw) continue;
        for (int i = 0; i < lw->count(); ++i) {
            if (QListWidgetItem *it = lw->item(i)) {
                if (it->checkState() == Qt::Checked) {
                    prevChecked.insert(it->data(WizardGalleryDelegate::kRolePath).toString());
                }
            }
        }
    }

    const bool usePhotoEvents = (m_activeCategory == RenameCategoryFilter::Images);
    const bool useAudioGroups = (m_activeCategory == RenameCategoryFilter::Audio);
    const bool useGenericGroups = usesGenericSidebarCategory();

    struct PlanEntry {
        const MovePlanItem *item = nullptr;
        QString relDir;
    };
    QVector<PlanEntry> entries;
    entries.reserve(plan.size());
    for (const MovePlanItem &m : plan) {
        entries.append({&m, QString()});
    }

    const bool searchActive = isSidebarSearchActive();
    const QSet<QString> searchMatchedSet = searchActive ? filteredWorkingFileSet() : QSet<QString>();
    const int displayedTotalCount = searchActive ? searchMatchedSet.size() : plan.size();

    // Populate clean scrollable LEFT sidebar (Photo Events, Audio Groups, or Category Groups)
    if (m_groupsList) {
        m_groupsList->setUpdatesEnabled(false);
        setSidebarDropHighlight(nullptr);
        m_groupsList->clear();

        if (usePhotoEvents && !m_photoEvents.isEmpty()) {
            QString groupIcon = QStringLiteral("📅 ");
            QString titleText = tr("Events (%1) • Ctrl+Click to combine").arg(m_photoEvents.size());
            if (m_photoGroupView == PhotoGroupView::Location) {
                groupIcon = QStringLiteral("📍 ");
                titleText = tr("Locations (%1) • Ctrl+Click to combine").arg(m_photoEvents.size());
            } else if (m_photoGroupView == PhotoGroupView::Camera) {
                groupIcon = QStringLiteral("📷 ");
                titleText = tr("Cameras (%1) • Ctrl+Click to combine").arg(m_photoEvents.size());
            } else if (m_photoGroupView == PhotoGroupView::Size) {
                groupIcon = QStringLiteral("💾 ");
                titleText = tr("File Sizes (%1) • Ctrl+Click to combine").arg(m_photoEvents.size());
            } else if (m_photoGroupView == PhotoGroupView::Folder) {
                groupIcon = QStringLiteral("📁 ");
                titleText = tr("Folders (%1) • Ctrl+Click to combine").arg(m_photoEvents.size());
            }
            m_lblGroupsSidebarTitle->setText(titleText);
            auto *allIt = new QListWidgetItem(tr("All Photos (%1)").arg(displayedTotalCount));
            allIt->setData(Qt::UserRole, QString());
            allIt->setData(Qt::UserRole + 1, QStringLiteral("event"));
            m_groupsList->addItem(allIt);
            if (m_selectedEventIds.isEmpty()) allIt->setSelected(true);

            for (const auto &ev : m_photoEvents) {
                const bool sel = m_selectedEventIds.contains(ev.id);
                const QString prefix = sel ? QStringLiteral("✓ ") : groupIcon;
                auto *it = new QListWidgetItem(QStringLiteral("%1%2 (%3)").arg(prefix, ev.label).arg(ev.paths.size()));
                it->setData(Qt::UserRole, ev.id);
                it->setData(Qt::UserRole + 1, QStringLiteral("event"));
                m_groupsList->addItem(it);
                if (sel) it->setSelected(true);
            }
        } else if (useAudioGroups && !m_audioGroups.isEmpty()) {
            auto countDupGroupsForCluster = [&](const AudioGroupCluster &g) -> int {
                if (m_cachedDupGroups.isEmpty()) return 0;
                const QSet<QString> gSet(g.paths.begin(), g.paths.end());
                int cnt = 0;
                for (const DuplicateGroup &dg : m_cachedDupGroups) {
                    for (const DuplicateItem &dfi : dg.items) {
                        if (gSet.contains(dfi.path)) {
                            ++cnt;
                            break;
                        }
                    }
                }
                return cnt;
            };

            // Count distinct album directories per cluster (ignoring CD1/Disc2 subfolders of the same album)
            static const QRegularExpression reDiscSub(
                QStringLiteral(R"(^(?:cd|disc|disk)[\s._-]*\d{1,2}\b)"),
                QRegularExpression::CaseInsensitiveOption);
            auto countSplitDirsForCluster = [&](const AudioGroupCluster &g) -> int {
                if (m_audioGroupView != AudioGroupView::AlbumsAndOther || g.id.startsWith(QLatin1String("noalb:"))) {
                    return 0;
                }
                QSet<QString> dirs;
                for (const QString &p : g.paths) {
                    QDir d = QFileInfo(p).dir();
                    if (reDiscSub.match(d.dirName()).hasMatch()) {
                        d.cdUp();
                    }
                    dirs.insert(QDir::cleanPath(d.absolutePath()));
                }
                return dirs.size() > 1 ? dirs.size() : 0;
            };

            const bool onlyIssues = (m_chkAudioOnlyIssues && m_chkAudioOnlyIssues->isChecked());
            QVector<const AudioGroupCluster *> shownGroups;
            QHash<QString, int> dupGroupsByClusterId;
            QHash<QString, int> splitDirsByClusterId;
            shownGroups.reserve(m_audioGroups.size());
            for (const auto &g : m_audioGroups) {
                const int dupCnt = countDupGroupsForCluster(g);
                if (dupCnt > 0) dupGroupsByClusterId.insert(g.id, dupCnt);
                const int splitCnt = countSplitDirsForCluster(g);
                if (splitCnt > 0) splitDirsByClusterId.insert(g.id, splitCnt);
                const bool hasIssue = (g.tagHealth != AudioHealthLevel::Good) ||
                                      (g.coverHealth != AudioHealthLevel::Good) ||
                                      (g.fileHealth != AudioHealthLevel::Good) ||
                                      g.hasMixedAlbumTags ||
                                      (dupCnt > 0) ||
                                      (splitCnt > 0);
                if (!onlyIssues || hasIssue) {
                    shownGroups.append(&g);
                }
            }

            QString titleText = tr("Audio (%1) • Ctrl+Click").arg(shownGroups.size());
            if (m_audioGroupView == AudioGroupView::Folder) {
                titleText = tr("Folders (%1) • Ctrl+Click").arg(shownGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Artist) {
                titleText = tr("Artists (%1) • Ctrl+Click").arg(shownGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Year) {
                titleText = tr("Years (%1) • Ctrl+Click").arg(shownGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Format) {
                titleText = tr("Formats (%1) • Ctrl+Click").arg(shownGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Size) {
                titleText = tr("Sizes (%1) • Ctrl+Click").arg(shownGroups.size());
            }
            m_lblGroupsSidebarTitle->setText(titleText);
            auto *allIt = new QListWidgetItem(QStringLiteral("🎵 ") + tr("All Audio (%1)").arg(displayedTotalCount));
            allIt->setData(Qt::UserRole, QString());
            allIt->setData(Qt::UserRole + 1, QStringLiteral("audio_group"));
            m_groupsList->addItem(allIt);
            if (m_selectedAudioGroupIds.isEmpty()) allIt->setSelected(true);

            for (const AudioGroupCluster *gp : shownGroups) {
                const auto &g = *gp;
                const bool sel = m_selectedAudioGroupIds.contains(g.id);
                const int dupCnt = dupGroupsByClusterId.value(g.id, 0);
                const int splitCnt = splitDirsByClusterId.value(g.id, 0);
                const QString icon = sel ? QStringLiteral("✓ ") : (audioClusterIcon(g.kind) + QLatin1Char(' '));
                QString healthLine = QStringLiteral("%1 %2  %3 %4  %5 %6")
                    .arg(audioHealthDot(g.tagHealth), tr("Tags"),
                         audioHealthDot(g.fileHealth), tr("Files"),
                         audioHealthDot(g.coverHealth), tr("Cover"));
                if (splitCnt > 0) {
                    healthLine += QStringLiteral("  🟠 %1").arg(tr("Split (%1)").arg(splitCnt));
                }
                if (dupCnt > 0) {
                    healthLine += QStringLiteral("  🔴 %1").arg(tr("Dup (%1)").arg(dupCnt));
                }
                const QString itemText = QStringLiteral("%1%2 (%3)\n   %4")
                    .arg(icon, g.label).arg(g.paths.size()).arg(healthLine);
                auto *it = new QListWidgetItem(itemText);
                it->setData(Qt::UserRole, g.id);
                it->setData(Qt::UserRole + 1, QStringLiteral("audio_group"));
                QString tip = QStringLiteral("%1\n• %2\n• %3\n• %4")
                    .arg(g.label, g.tagHealthDetail, g.coverHealthDetail, g.fileHealthDetail);
                if (g.tagHealthNotes.size() > 1) {
                    tip += QStringLiteral("\n  ↳ %1").arg(g.tagHealthNotes.join(QStringLiteral(" • ")));
                }
                if (g.fileHealthNotes.size() > 1) {
                    tip += QStringLiteral("\n  ↳ %1").arg(g.fileHealthNotes.join(QStringLiteral(" • ")));
                }
                if (splitCnt > 0) {
                    tip += QStringLiteral("\n• %1").arg(tr("Album tracks are scattered across %1 folders").arg(splitCnt));
                }
                if (dupCnt > 0) {
                    tip += QStringLiteral("\n• %1").arg(tr("%1 duplicate track group(s) inside this album").arg(dupCnt));
                }
                it->setToolTip(tip);
                m_groupsList->addItem(it);
                if (sel) it->setSelected(true);
            }
        } else if (useGenericGroups && !m_genericGroups.isEmpty()) {
            m_lblGroupsSidebarTitle->setText(tr("Groups (%1) • Ctrl+Click").arg(m_genericGroups.size()));
            const QString allIcon = (m_activeCategory == RenameCategoryFilter::Documents) ? QStringLiteral("📄 ")
                                  : (m_activeCategory == RenameCategoryFilter::Video ? QStringLiteral("🎬 ")
                                  : (m_activeCategory == RenameCategoryFilter::Other ? QStringLiteral("🧩 ") : QStringLiteral("📦 ")));
            auto *allIt = new QListWidgetItem(allIcon + tr("All %1 (%2)").arg(categoryDisplayName(m_activeCategory)).arg(displayedTotalCount));
            allIt->setData(Qt::UserRole, QString());
            allIt->setData(Qt::UserRole + 1, QStringLiteral("generic_group"));
            m_groupsList->addItem(allIt);
            if (m_selectedGenericGroupIds.isEmpty()) allIt->setSelected(true);

            for (const auto &g : m_genericGroups) {
                const bool sel = m_selectedGenericGroupIds.contains(g.id);
                const QString prefix = sel ? QStringLiteral("✓ ") : (g.icon + QLatin1Char(' '));
                auto *it = new QListWidgetItem(QStringLiteral("%1%2 (%3)").arg(prefix, g.label).arg(g.paths.size()));
                it->setData(Qt::UserRole, g.id);
                it->setData(Qt::UserRole + 1, QStringLiteral("generic_group"));
                m_groupsList->addItem(it);
                if (sel) it->setSelected(true);
            }
        } else if (searchActive && displayedTotalCount == 0 && m_lblGroupsSidebarTitle) {
            m_lblGroupsSidebarTitle->setText(tr("No matches (0)"));
        }

        m_groupsList->setUpdatesEnabled(true);
        if (QScrollBar *sb = m_groupsList->verticalScrollBar()) {
            sb->setValue(std::clamp(savedSidebarScrollY, sb->minimum(), sb->maximum()));
        }
    }
    updateLeftSidebarVisibility();

    // Filter displayed gallery items by selected event(s), audio group(s), or destination folder
    QSet<QString> allowedEventPaths;
    if (usePhotoEvents && !m_selectedEventIds.isEmpty()) {
        for (const auto &ev : m_photoEvents) {
            if (m_selectedEventIds.contains(ev.id)) {
                for (const QString &p : ev.paths) allowedEventPaths.insert(p);
            }
        }
    } else if (useAudioGroups && !m_selectedAudioGroupIds.isEmpty()) {
        for (const auto &g : m_audioGroups) {
            if (m_selectedAudioGroupIds.contains(g.id)) {
                for (const QString &p : g.paths) allowedEventPaths.insert(p);
            }
        }
    }

    // Build fast path -> WizardFileRecord lookup for card labels and per-card secondary subdivisions
    QHash<QString, const WizardFileRecord *> recByPath;
    if (m_activeCategory == RenameCategoryFilter::Images || m_activeCategory == RenameCategoryFilter::Audio || usesGenericSidebarCategory()) {
        recByPath.reserve(m_categoryRecords.size());
        for (const WizardFileRecord &r : m_categoryRecords) {
            recByPath.insert(r.path, &r);
        }
    }

    // Always show grouped photo section cards (even with 1 event or sidebar filter) so per-group
    // Location, Date, Select All, and Drag & Drop controls remain consistently accessible.
    const bool showGroupedPhotoSections = (usePhotoEvents && !m_photoEvents.isEmpty());
    if (showGroupedPhotoSections && m_groupedScroll) {
        m_planGallery->clear();
        m_planGallery->setVisible(false);
        m_groupedScroll->setVisible(true);
        populateGroupedPhotoSections(recByPath, prevChecked);
        if (m_groupedContainer && m_groupedContainer->layout()) {
            m_groupedContainer->layout()->activate();
        }
        restoreScrollDeferred(m_groupedScroll, savedGroupedScrollY);
        updatePlanGallerySelectionControls();
        updatePlanSummary();
        if (m_chkHideThumbs && !m_chkHideThumbs->isChecked()) {
            scheduleVisiblePlanThumbnails();
        }
        return;
    }

    // For Audio: ALWAYS show grouped section card(s) with Tag & Cover health badges + "Tags & Cover" button!
    if (useAudioGroups && !m_audioGroups.isEmpty() && m_groupedScroll) {
        m_planGallery->clear();
        m_planGallery->setVisible(false);
        m_groupedScroll->setVisible(true);
        populateGroupedAudioSections(recByPath, prevChecked);
        if (m_groupedContainer && m_groupedContainer->layout()) {
            m_groupedContainer->layout()->activate();
        }
        restoreScrollDeferred(m_groupedScroll, savedGroupedScrollY);
        updatePlanGallerySelectionControls();
        updatePlanSummary();
        if (m_chkHideThumbs && !m_chkHideThumbs->isChecked()) {
            scheduleVisiblePlanThumbnails();
        }
        return;
    }

    // For Documents, Video, and Archives: unified grouped section card(s) matching Photos & Audio!
    if (useGenericGroups && !m_genericGroups.isEmpty() && m_groupedScroll) {
        recByPath.reserve(m_categoryRecords.size());
        for (const WizardFileRecord &r : m_categoryRecords) {
            recByPath.insert(r.path, &r);
        }
        m_planGallery->clear();
        m_planGallery->setVisible(false);
        m_groupedScroll->setVisible(true);
        populateGroupedGenericSections(recByPath, prevChecked);
        if (m_groupedContainer && m_groupedContainer->layout()) {
            m_groupedContainer->layout()->activate();
        }
        restoreScrollDeferred(m_groupedScroll, savedGroupedScrollY);
        updatePlanGallerySelectionControls();
        updatePlanSummary();
        if (m_chkHideThumbs && !m_chkHideThumbs->isChecked()) {
            scheduleVisiblePlanThumbnails();
        }
        return;
    }

    // Standard single flat gallery (for a selected event/group, or non-Image categories)
    clearGroupedPhotoSections();
    if (m_groupedScroll) m_groupedScroll->setVisible(false);
    m_planGallery->setVisible(true);

    m_planGallery->setUpdatesEnabled(false);
    m_planGallery->clear();

    for (const PlanEntry &e : entries) {
        if (searchActive && !searchMatchedSet.contains(e.item->sourcePath)) continue;
        if (usePhotoEvents && !allowedEventPaths.isEmpty() && !allowedEventPaths.contains(e.item->sourcePath)) continue;

        const MovePlanItem &m = *e.item;
        const QFileInfo srcFi(m.sourcePath);
        const QFileInfo dstFi(m.destPath);
        QString primaryTitle = dstFi.fileName();
        QString subtitle = FolderStudioEngine::formatBytes(m.sizeBytes);
        QString tooltipMeta;
        const bool canRotate = (m_activeCategory == RenameCategoryFilter::Images)
            && isSupportedImagePath(m.sourcePath)
            && !ExifParser::isReadOnlyImageFormat(m.sourcePath);
        if (m_activeCategory == RenameCategoryFilter::Images) {
            if (const WizardFileRecord *rec = recByPath.value(m.sourcePath, nullptr)) {
                QString cleanLoc = rec->location;
                const int paren = cleanLoc.indexOf(QLatin1String(" ("));
                if (paren > 0) cleanLoc = cleanLoc.left(paren);
                const QString dateStr = rec->date.isValid()
                    ? QLocale().toString(rec->date, QStringLiteral("dd MMM yyyy"))
                    : tr("No date");
                // For Photos: Line 1 = Location (or "No location"), Line 2 = Capture Date
                primaryTitle = cleanLoc.isEmpty() ? tr("No location") : cleanLoc;
                subtitle = dateStr;
                tooltipMeta = QStringLiteral("\n%1 • %2 (%3)")
                    .arg(primaryTitle, dateStr, FolderStudioEngine::formatBytes(m.sizeBytes));
            }
        }

        auto *it = new QListWidgetItem(primaryTitle);
        it->setData(WizardGalleryDelegate::kRolePath, m.sourcePath);
        it->setData(WizardGalleryDelegate::kRoleSubtitle, subtitle);
        it->setData(WizardGalleryDelegate::kRoleExt, srcFi.suffix().toUpper());
        it->setData(WizardGalleryDelegate::kRoleFolderBadge, e.relDir);
        it->setData(WizardGalleryDelegate::kRoleCanRotate, canRotate);
        it->setCheckState(prevChecked.contains(m.sourcePath) ? Qt::Checked : Qt::Unchecked);
        it->setToolTip(tr("%1%2\nDouble-click to preview").arg(srcFi.fileName(), tooltipMeta));

        auto cacheIt = m_thumbCache.constFind(m.sourcePath);
        if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
            it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
        }
        m_planGallery->addItem(it);
    }

    m_planGallery->setUpdatesEnabled(true);
    restoreScrollDeferred(m_planGallery, savedFlatScrollY);
    updatePlanGallerySelectionControls();
    updatePlanSummary();

    if (m_chkHideThumbs && !m_chkHideThumbs->isChecked() && m_planGallery->count() > 0) {
        scheduleVisiblePlanThumbnails();
    }
}

QVector<QListWidget *> FolderOrganizeWizard::activeGalleryLists() const
{
    QVector<QListWidget *> out;
    // Use !isHidden() rather than isVisible() so grouped mode remains active even when
    // the wizard is temporarily hidden behind the main viewer (e.g. during notifyFileRemoved).
    if (m_groupedScroll && !m_groupedScroll->isHidden() && !m_groupSections.isEmpty()) {
        out.reserve(m_groupSections.size());
        for (const auto &sec : m_groupSections) {
            if (sec.list) out.append(sec.list);
        }
        return out;
    }
    if (m_planGallery) out.append(m_planGallery);
    return out;
}

QStringList FolderOrganizeWizard::checkedGalleryPaths() const
{
    QStringList out;
    QSet<QString> seen;
    for (QListWidget *lw : activeGalleryLists()) {
        if (!lw) continue;
        for (int i = 0; i < lw->count(); ++i) {
            if (QListWidgetItem *it = lw->item(i)) {
                if (it->checkState() == Qt::Checked) {
                    const QString p = it->data(WizardGalleryDelegate::kRolePath).toString();
                    if (!p.isEmpty() && !seen.contains(p)) {
                        seen.insert(p);
                        out.append(p);
                    }
                }
            }
        }
    }
    return out;
}

void FolderOrganizeWizard::clearGroupedPhotoSections()
{
    QSet<QFrame *> removedCards;
    for (const auto &sec : m_groupSections) {
        if (sec.card && !removedCards.contains(sec.card)) {
            removedCards.insert(sec.card);
            if (m_groupedLayout) m_groupedLayout->removeWidget(sec.card);
            sec.card->hide();
            sec.card->deleteLater();
        }
    }
    m_groupSections.clear();
}

void FolderOrganizeWizard::reflowGroupedSectionHeights()
{
    if (!m_groupedScroll || m_groupSections.isEmpty()) return;
    // Compute exact content height for every grouped QListWidget so there is never an oversized
    // empty gap between groups (neither on first show nor after window resizes).
    const int vpW = m_groupedScroll->viewport()->width();
    if (vpW > 120 && m_groupedContainer) {
        // Hard-cap grouped container to viewport width so long titles or pills never push cards/thumbnails off-screen
        m_groupedContainer->setMaximumWidth(vpW);
    }
    const int baseW = (vpW > 120) ? vpW : qMax(180, width() - 260);
    const int availW = qMax(180, baseW - 44);
    constexpr int kCellW = 156; // 148 card + 8 spacing
    constexpr int kCellH = 170; // 162 card + 8 spacing
    const int fallbackCols = qMax(1, availW / kCellW);

    for (const auto &sec : m_groupSections) {
        if (!sec.list) continue;
        const int count = sec.list->count();
        if (count <= 0) {
            sec.list->setFixedHeight(24);
            continue;
        }
        sec.list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        // Prefer Qt's actual laid-out bottom of the last item when the list has a real width
        int exactH = 0;
        const int listVpW = sec.list->viewport()->width();
        if (listVpW > 120) {
            sec.list->doItemsLayout();
            const QRect lastRect = sec.list->visualRect(sec.list->model()->index(count - 1, 0));
            if (lastRect.isValid() && lastRect.bottom() > 0) {
                exactH = lastRect.bottom() + 12;
            }
        }
        if (exactH <= 0) {
            const int cols = (listVpW > 120) ? qMax(1, listVpW / kCellW) : fallbackCols;
            const int rows = qMax(1, (count + cols - 1) / cols);
            exactH = rows * kCellH + 12;
        }
        sec.list->setFixedHeight(exactH);
    }
    if (m_groupedContainer) {
        m_groupedContainer->adjustSize();
        m_groupedContainer->updateGeometry();
    }
}

void FolderOrganizeWizard::resetCardSubgroupModes()
{
    m_cardSubgroupMode.clear();
    m_globalSubgroupMode = -1;
}

int FolderOrganizeWizard::effectiveSubgroupModeForCard(const QString &groupId) const
{
    const int mode = m_cardSubgroupMode.contains(groupId)
        ? m_cardSubgroupMode.value(groupId)
        : m_globalSubgroupMode;
    if (mode < 0) return -1;
    if (m_activeCategory == RenameCategoryFilter::Images && mode == static_cast<int>(m_photoGroupView)) return -1;
    if (m_activeCategory == RenameCategoryFilter::Audio && mode == static_cast<int>(m_audioGroupView)) return -1;
    if (usesGenericSidebarCategory() && mode == static_cast<int>(m_genericGroupView)) return -1;
    return mode;
}

QList<QPair<int, QString>> FolderOrganizeWizard::availableSubgroupModes() const
{
    QList<QPair<int, QString>> opts;
    if (m_activeCategory == RenameCategoryFilter::Images) {
        const QList<QPair<PhotoGroupView, QString>> all = {
            {PhotoGroupView::Events,   tr("By date")},
            {PhotoGroupView::Location, tr("By location")},
            {PhotoGroupView::Folder,   tr("By folder")},
            {PhotoGroupView::Camera,   tr("By camera")},
            {PhotoGroupView::Size,     tr("By file size")}
        };
        for (const auto &p : all) {
            if (p.first != m_photoGroupView) opts.append({static_cast<int>(p.first), p.second});
        }
    } else if (m_activeCategory == RenameCategoryFilter::Audio) {
        const QList<QPair<AudioGroupView, QString>> all = {
            {AudioGroupView::Folder,         tr("By folder")},
            {AudioGroupView::AlbumsAndOther, tr("By album")},
            {AudioGroupView::Artist,         tr("By artist")},
            {AudioGroupView::Year,           tr("By year")},
            {AudioGroupView::Format,         tr("By format")},
            {AudioGroupView::Size,           tr("By file size")}
        };
        for (const auto &p : all) {
            if (p.first == m_audioGroupView) continue;
            // Artist and Year primary views already group cards by album internally
            if (p.first == AudioGroupView::AlbumsAndOther &&
                (m_audioGroupView == AudioGroupView::Artist || m_audioGroupView == AudioGroupView::Year)) {
                continue;
            }
            opts.append({static_cast<int>(p.first), p.second});
        }
    } else if (usesGenericSidebarCategory()) {
        const QString primaryLabel = (m_activeCategory == RenameCategoryFilter::Documents) ? tr("By type")
                                   : (m_activeCategory == RenameCategoryFilter::Video ? tr("By date")
                                   : (m_activeCategory == RenameCategoryFilter::Other ? tr("By type") : tr("By format")));
        const QList<QPair<GenericGroupView, QString>> all = {
            {GenericGroupView::Primary, primaryLabel},
            {GenericGroupView::Year,    tr("By year")},
            {GenericGroupView::Format,  tr("By extension")},
            {GenericGroupView::Folder,  tr("By folder")},
            {GenericGroupView::Size,    tr("By file size")}
        };
        for (const auto &p : all) {
            if (p.first != m_genericGroupView) opts.append({static_cast<int>(p.first), p.second});
        }
    }
    return opts;
}

QVector<FolderOrganizeWizard::SubgroupSlice> FolderOrganizeWizard::splitPathsBySubgroup(
    const QStringList &paths, int mode, const QHash<QString, const WizardFileRecord *> &recByPath) const
{
    if (mode < 0 || paths.size() <= 1) return {};

    const QDir rootDir(m_currentFolder);
    QHash<QString, SubgroupSlice> buckets;

    for (const QString &p : paths) {
        const WizardFileRecord *r = recByPath.value(p, nullptr);
        const QFileInfo fi(p);
        const qint64 sz = r ? r->sizeBytes : fi.size();
        const QString ext = r ? r->ext.toLower() : fi.suffix().toLower();
        QString key, label;

        if (m_activeCategory == RenameCategoryFilter::Images) {
            const auto pv = static_cast<PhotoGroupView>(mode);
            if (pv == PhotoGroupView::Events) {
                if (r && r->date.isValid()) {
                    key = QStringLiteral("dt:") + r->date.toString(QStringLiteral("yyyy-MM-dd"));
                    label = QStringLiteral("📅 ") + QLocale().toString(r->date, QStringLiteral("dd MMM yyyy"));
                } else {
                    key = QStringLiteral("dt:__none__");
                    label = QStringLiteral("📅 ") + tr("No date");
                }
            } else if (pv == PhotoGroupView::Location) {
                const QString loc = r ? r->location.trimmed() : QString();
                if (!loc.isEmpty()) {
                    key = QStringLiteral("loc:") + loc.toLower();
                    label = QStringLiteral("📍 ") + loc;
                } else {
                    key = QStringLiteral("loc:__none__");
                    label = QStringLiteral("📍 ") + tr("No location");
                }
            } else if (pv == PhotoGroupView::Camera) {
                const QString cam = r ? r->camera.trimmed() : QString();
                if (!cam.isEmpty()) {
                    key = QStringLiteral("cam:") + cam.toLower();
                    label = QStringLiteral("📷 ") + cam;
                } else {
                    key = QStringLiteral("cam:__none__");
                    label = QStringLiteral("📷 ") + tr("Unknown camera");
                }
            } else if (pv == PhotoGroupView::Folder) {
                const QString rel = rootDir.relativeFilePath(fi.absolutePath());
                if (rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String(".."))) {
                    key = QStringLiteral("dir:__root__");
                    label = QStringLiteral("📁 ") + tr("Main folder");
                } else {
                    key = QStringLiteral("dir:") + rel;
                    label = QStringLiteral("📁 ") + rel;
                }
            } else {
                constexpr qint64 k10MB = 10LL * 1024 * 1024;
                constexpr qint64 k2MB = 2LL * 1024 * 1024;
                if (sz > k10MB)      { key = QStringLiteral("sz:2"); label = QStringLiteral("💾 ") + tr("Large (> 10 MB)"); }
                else if (sz >= k2MB) { key = QStringLiteral("sz:1"); label = QStringLiteral("💾 ") + tr("Medium (2–10 MB)"); }
                else                 { key = QStringLiteral("sz:0"); label = QStringLiteral("💾 ") + tr("Small (< 2 MB)"); }
            }
        } else if (m_activeCategory == RenameCategoryFilter::Audio) {
            const auto av = static_cast<AudioGroupView>(mode);
            if (av == AudioGroupView::Folder) {
                const QString rel = rootDir.relativeFilePath(fi.absolutePath());
                if (rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String(".."))) {
                    key = QStringLiteral("dir:__root__");
                    label = QStringLiteral("📁 ") + tr("Main folder");
                } else {
                    key = QStringLiteral("dir:") + rel;
                    label = QStringLiteral("📁 ") + rel;
                }
            } else if (av == AudioGroupView::AlbumsAndOther) {
                const QString alb = r ? r->album.trimmed() : QString();
                if (!alb.isEmpty()) {
                    key = QStringLiteral("alb:") + alb.toLower();
                    label = QStringLiteral("💿 ") + alb;
                } else {
                    key = QStringLiteral("alb:__none__");
                    label = QStringLiteral("💿 ") + tr("No album");
                }
            } else if (av == AudioGroupView::Artist) {
                const QString art = r ? (!r->albumArtist.trimmed().isEmpty() ? r->albumArtist.trimmed() : r->artist.trimmed()) : QString();
                if (!art.isEmpty()) {
                    key = QStringLiteral("art:") + art.toLower();
                    label = QStringLiteral("🎤 ") + art;
                } else {
                    key = QStringLiteral("art:__none__");
                    label = QStringLiteral("🎤 ") + tr("Unknown Artist");
                }
            } else if (av == AudioGroupView::Year) {
                const QString yr = r ? r->year.trimmed() : QString();
                if (!yr.isEmpty()) {
                    key = QStringLiteral("yr:") + yr;
                    label = QStringLiteral("📅 ") + yr;
                } else {
                    key = QStringLiteral("yr:__none__");
                    label = QStringLiteral("📅 ") + tr("No Year");
                }
            } else if (av == AudioGroupView::Format) {
                const QString up = ext.isEmpty() ? tr("Other") : ext.toUpper();
                key = QStringLiteral("fmt:") + up;
                label = QStringLiteral("🎵 ") + up;
            } else {
                constexpr qint64 k25MB = 25LL * 1024 * 1024;
                constexpr qint64 k5MB = 5LL * 1024 * 1024;
                if (sz > k25MB)      { key = QStringLiteral("sz:2"); label = QStringLiteral("💾 ") + tr("Large (> 25 MB)"); }
                else if (sz >= k5MB) { key = QStringLiteral("sz:1"); label = QStringLiteral("💾 ") + tr("Medium (5–25 MB)"); }
                else                 { key = QStringLiteral("sz:0"); label = QStringLiteral("💾 ") + tr("Small (< 5 MB)"); }
            }
        } else {
            const auto gv = static_cast<GenericGroupView>(mode);
            const bool isVid = (m_activeCategory == RenameCategoryFilter::Video);
            if (gv == GenericGroupView::Primary) {
                if (isVid) {
                    if (r && r->date.isValid()) {
                        key = QStringLiteral("ym:") + r->date.toString(QStringLiteral("yyyy-MM"));
                        label = QStringLiteral("📅 ") + QLocale().toString(r->date, QStringLiteral("MMM yyyy"));
                    } else {
                        key = QStringLiteral("ym:__none__");
                        label = QStringLiteral("📅 ") + tr("No date");
                    }
                } else {
                    const SubcatDef sd = classifyFileSubcategory(m_activeCategory, ext);
                    key = QStringLiteral("sub:") + sd.key;
                    label = sd.label;
                }
            } else if (gv == GenericGroupView::Year) {
                if (r && r->date.isValid()) {
                    const QString yr = r->date.toString(QStringLiteral("yyyy"));
                    key = QStringLiteral("yr:") + yr;
                    label = QStringLiteral("📅 ") + yr;
                } else {
                    key = QStringLiteral("yr:__none__");
                    label = QStringLiteral("📅 ") + tr("No date");
                }
            } else if (gv == GenericGroupView::Format) {
                const QString up = ext.isEmpty() ? tr("Other") : ext.toUpper();
                key = QStringLiteral("fmt:") + up;
                label = (isVid ? QStringLiteral("🎬 ") : QStringLiteral("📄 ")) + up;
            } else if (gv == GenericGroupView::Folder) {
                const QString rel = rootDir.relativeFilePath(fi.absolutePath());
                if (rel.isEmpty() || rel == QLatin1String(".") || rel.startsWith(QLatin1String(".."))) {
                    key = QStringLiteral("dir:__root__");
                    label = QStringLiteral("📁 ") + tr("Main folder");
                } else {
                    key = QStringLiteral("dir:") + rel;
                    label = QStringLiteral("📁 ") + rel;
                }
            } else {
                const qint64 kLarge = isVid ? (500LL * 1024 * 1024) : (20LL * 1024 * 1024);
                const qint64 kSmall = isVid ? (50LL * 1024 * 1024) : (2LL * 1024 * 1024);
                if (sz > kLarge)      { key = QStringLiteral("sz:2"); label = QStringLiteral("💾 ") + (isVid ? tr("Large (> 500 MB)") : tr("Large (> 20 MB)")); }
                else if (sz >= kSmall){ key = QStringLiteral("sz:1"); label = QStringLiteral("💾 ") + (isVid ? tr("Medium (50–500 MB)") : tr("Medium (2–20 MB)")); }
                else                  { key = QStringLiteral("sz:0"); label = QStringLiteral("💾 ") + (isVid ? tr("Small (< 50 MB)") : tr("Small (< 2 MB)")); }
            }
        }

        auto &sl = buckets[key];
        if (sl.key.isEmpty()) {
            sl.key = key;
            sl.label = label;
        }
        sl.paths.append(p);
    }

    QVector<SubgroupSlice> out;
    out.reserve(buckets.size());
    for (auto it = buckets.begin(); it != buckets.end(); ++it) {
        out.append(std::move(it.value()));
    }
    std::sort(out.begin(), out.end(), [](const SubgroupSlice &a, const SubgroupSlice &b) {
        const bool aNone = a.key.endsWith(QLatin1String("__none__"));
        const bool bNone = b.key.endsWith(QLatin1String("__none__"));
        if (aNone != bNone) return !aNone;
        if (a.key.startsWith(QLatin1String("sz:")) && b.key.startsWith(QLatin1String("sz:"))) return a.key > b.key;
        if ((a.key.startsWith(QLatin1String("dt:")) && b.key.startsWith(QLatin1String("dt:"))) ||
            (a.key.startsWith(QLatin1String("ym:")) && b.key.startsWith(QLatin1String("ym:"))) ||
            (a.key.startsWith(QLatin1String("yr:")) && b.key.startsWith(QLatin1String("yr:")))) {
            return a.key > b.key;
        }
        return a.label.localeAwareCompare(b.label) < 0;
    });
    return out;
}

QPushButton *FolderOrganizeWizard::createCardSubgroupButton(QWidget *card, const QString &groupId,
                                                            const QColor &neutralCol, const QColor &accentCol)
{
    const int activeMode = effectiveSubgroupModeForCard(groupId);
    auto *btn = new QPushButton(card);
    btn->setObjectName(QStringLiteral("StudioIconBtn"));
    if (activeMode >= 0) {
        btn->setProperty("tone", QStringLiteral("accent"));
    }
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFixedSize(26, 24);
    btn->setIconSize(QSize(14, 14));
    btn->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Grid, activeMode >= 0 ? accentCol : neutralCol, 14));
    btn->setToolTip(activeMode >= 0
        ? tr("Subdivided — click to change or clear subdivision for this card")
        : tr("Subdivide this card by a secondary criterion"));

    connect(btn, &QPushButton::clicked, this, [this, btn, groupId]() {
        const int curMode = effectiveSubgroupModeForCard(groupId);
        QMenu menu(this);
        QAction *actNone = menu.addAction(tr("No subdivision"));
        actNone->setCheckable(true);
        actNone->setChecked(curMode < 0);
        connect(actNone, &QAction::triggered, this, [this, groupId]() {
            if (m_globalSubgroupMode >= 0) {
                m_cardSubgroupMode.insert(groupId, -1);
            } else {
                m_cardSubgroupMode.remove(groupId);
            }
            populatePlanGallery(m_activePlan);
        });

        menu.addSeparator();
        const auto modes = availableSubgroupModes();
        for (const auto &m : modes) {
            QAction *act = menu.addAction(m.second);
            act->setCheckable(true);
            act->setChecked(curMode == m.first);
            const int modeId = m.first;
            connect(act, &QAction::triggered, this, [this, groupId, modeId]() {
                m_cardSubgroupMode.insert(groupId, modeId);
                populatePlanGallery(m_activePlan);
            });
        }

        if (curMode >= 0) {
            menu.addSeparator();
            QAction *actAll = menu.addAction(tr("Apply to all groups"));
            connect(actAll, &QAction::triggered, this, [this, curMode]() {
                m_cardSubgroupMode.clear();
                m_globalSubgroupMode = curMode;
                populatePlanGallery(m_activePlan);
            });
        } else if (m_globalSubgroupMode >= 0) {
            menu.addSeparator();
            QAction *actClearAll = menu.addAction(tr("Clear subdivision on all groups"));
            connect(actClearAll, &QAction::triggered, this, [this]() {
                resetCardSubgroupModes();
                populatePlanGallery(m_activePlan);
            });
        }

        menu.exec(btn->mapToGlobal(QPoint(0, btn->height() + 2)));
    });
    return btn;
}

void FolderOrganizeWizard::toggleGroupSelection(const QString &groupId)
{
    const QString prefix = groupId + QLatin1Char('|');
    bool hasAny = false;
    bool allChecked = true;
    for (const auto &sec : m_groupSections) {
        if (!sec.list) continue;
        if (sec.groupId != groupId && !sec.groupId.startsWith(prefix)) continue;
        for (int i = 0; i < sec.list->count(); ++i) {
            hasAny = true;
            if (sec.list->item(i)->checkState() != Qt::Checked) {
                allChecked = false;
                break;
            }
        }
        if (!allChecked) break;
    }
    const Qt::CheckState target = (hasAny && allChecked) ? Qt::Unchecked : Qt::Checked;
    for (const auto &sec : m_groupSections) {
        if (!sec.list) continue;
        if (sec.groupId != groupId && !sec.groupId.startsWith(prefix)) continue;
        sec.list->setUpdatesEnabled(false);
        for (int i = 0; i < sec.list->count(); ++i) {
            sec.list->item(i)->setCheckState(target);
        }
        sec.list->setUpdatesEnabled(true);
    }
    updatePlanGallerySelectionControls();
}

void FolderOrganizeWizard::populateGroupedPhotoSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                                        const QSet<QString> &prevChecked)
{
    if (!m_groupedLayout || !m_groupedContainer) return;

    clearGroupedPhotoSections();

    QString groupIcon = QStringLiteral("📅 ");
    if (m_photoGroupView == PhotoGroupView::Location) groupIcon = QStringLiteral("📍 ");
    else if (m_photoGroupView == PhotoGroupView::Camera) groupIcon = QStringLiteral("📷 ");
    else if (m_photoGroupView == PhotoGroupView::Size) groupIcon = QStringLiteral("💾 ");
    else if (m_photoGroupView == PhotoGroupView::Folder) groupIcon = QStringLiteral("📁 ");

    const bool dropAllowedView = isDropSupportedInCurrentView();

    // Insert each group card above the trailing stretch
    int insertPos = 0;
    for (const auto &ev : m_photoEvents) {
        if (ev.paths.isEmpty()) continue;
        if (!m_selectedEventIds.isEmpty() && !m_selectedEventIds.contains(ev.id)) continue;

        auto *card = new QFrame(m_groupedContainer);
        card->setObjectName(QStringLiteral("StudioCard"));
        card->setProperty("groupId", ev.id);
        card->setAcceptDrops(dropAllowedView);
        card->installEventFilter(this);

        auto *cLay = new QVBoxLayout(card);
        cLay->setContentsMargins(10, 8, 10, 8);
        cLay->setSpacing(6);

        const bool isDark = ThemeManager::isDark(ThemeManager::effectivePreset(ThemeManager::currentPreset()));
        const QColor neutralCol = isDark ? QColor("#cbd5e1") : QColor("#334155");
        const QColor blueAccent = isDark ? QColor("#38bdf8") : QColor("#0284c7");
        const QColor tealAccent = isDark ? QColor("#2dd4bf") : QColor("#0d9488");

        const QString evId = ev.id;
        const QStringList evPaths = ev.paths;

        // Single compact header row: group title (left) + category pills + icon-only Select All (right).
        // Trash and Next live in the top action bar once files are selected.
        auto *hdr = new QHBoxLayout();
        hdr->setContentsMargins(2, 0, 2, 0);
        hdr->setSpacing(6);

        QString flatLabel = ev.label;
        flatLabel.replace(QLatin1Char('\n'), QStringLiteral(" • "));
        auto *lblTitle = new QLabel(QStringLiteral("%1%2 (%3)").arg(groupIcon, flatLabel).arg(ev.paths.size()), card);
        lblTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
        lblTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lblTitle->setMinimumWidth(80);
        lblTitle->setToolTip(lblTitle->text());
        hdr->addWidget(lblTitle, 1);

        auto collectCheckedOrAllInEvent = [this, evId, evPaths]() -> QStringList {
            QStringList checkedInGroup;
            const QString prefix = evId + QLatin1Char('|');
            for (const auto &sec : m_groupSections) {
                if (!sec.list) continue;
                if (sec.groupId != evId && !sec.groupId.startsWith(prefix)) continue;
                for (int i = 0; i < sec.list->count(); ++i) {
                    if (QListWidgetItem *it = sec.list->item(i); it && it->checkState() == Qt::Checked) {
                        checkedInGroup.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
            }
            return checkedInGroup.isEmpty() ? evPaths : checkedInGroup;
        };

        auto *btnLoc = new QPushButton(tr("Location"), card);
        btnLoc->setObjectName(QStringLiteral("StudioMicroPill"));
        btnLoc->setProperty("tone", QStringLiteral("teal"));
        btnLoc->setCursor(Qt::PointingHandCursor);
        btnLoc->setFixedHeight(24);
        btnLoc->setIconSize(QSize(14, 14));
        btnLoc->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::MapPin, tealAccent, 14));
        btnLoc->setToolTip(tr("Set or auto-recognize location / GPS metadata for photos in this group"));
        connect(btnLoc, &QPushButton::clicked, this, [this, collectCheckedOrAllInEvent]() {
            openSetLocationDialog(collectCheckedOrAllInEvent());
        });
        hdr->addWidget(btnLoc);

        auto *btnDate = new QPushButton(tr("Date"), card);
        btnDate->setObjectName(QStringLiteral("StudioMicroPill"));
        btnDate->setProperty("tone", QStringLiteral("accent"));
        btnDate->setCursor(Qt::PointingHandCursor);
        btnDate->setFixedHeight(24);
        btnDate->setIconSize(QSize(14, 14));
        btnDate->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Calendar, blueAccent, 14));
        btnDate->setToolTip(tr("Change date / event for photos in this group"));
        connect(btnDate, &QPushButton::clicked, this, [this, collectCheckedOrAllInEvent]() {
            openChangeDateEventDialog(collectCheckedOrAllInEvent());
        });
        hdr->addWidget(btnDate);

        hdr->addWidget(createCardSubgroupButton(card, evId, neutralCol, blueAccent));

        auto *btnSelect = new QPushButton(card);
        btnSelect->setObjectName(QStringLiteral("StudioIconBtn"));
        btnSelect->setCursor(Qt::PointingHandCursor);
        btnSelect->setFixedSize(26, 24);
        btnSelect->setIconSize(QSize(15, 15));
        btnSelect->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::CheckList, neutralCol, 15));
        btnSelect->setToolTip(tr("Select / deselect all files in this group"));
        connect(btnSelect, &QPushButton::clicked, this, [this, evId]() {
            toggleGroupSelection(evId);
        });
        hdr->addWidget(btnSelect);
        cLay->addLayout(hdr);

        const int subMode = effectiveSubgroupModeForCard(evId);
        QVector<SubgroupSlice> slices = splitPathsBySubgroup(ev.paths, subMode, recByPath);
        const bool isSubdivided = !slices.isEmpty();
        if (!isSubdivided) {
            slices.append({QString(), QString(), ev.paths});
        }

        const QStringList groupPaths = ev.paths;
        for (int sliceIdx = 0; sliceIdx < slices.size(); ++sliceIdx) {
            const SubgroupSlice &slice = slices.at(sliceIdx);
            const QString secId = isSubdivided ? (evId + QLatin1Char('|') + slice.key) : evId;

            if (isSubdivided) {
                auto *subHdr = new QHBoxLayout();
                subHdr->setContentsMargins(4, sliceIdx > 0 ? 4 : 0, 2, 0);
                subHdr->setSpacing(6);
                auto *lblSub = new QLabel(QStringLiteral("%1 (%2)").arg(slice.label).arg(slice.paths.size()), card);
                lblSub->setObjectName(QStringLiteral("StudioHintLabel"));
                subHdr->addWidget(lblSub, 1);

                auto *btnSubSel = new QPushButton(card);
                btnSubSel->setObjectName(QStringLiteral("StudioIconBtn"));
                btnSubSel->setCursor(Qt::PointingHandCursor);
                btnSubSel->setFixedSize(22, 20);
                btnSubSel->setIconSize(QSize(13, 13));
                btnSubSel->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::CheckList, neutralCol, 13));
                btnSubSel->setToolTip(tr("Select / deselect all files in this subgroup"));
                connect(btnSubSel, &QPushButton::clicked, this, [this, secId]() {
                    toggleGroupSelection(secId);
                });
                subHdr->addWidget(btnSubSel);
                cLay->addLayout(subHdr);
            }

            auto *lw = new QListWidget(card);
            lw->setObjectName(QStringLiteral("StudioWizardGallery"));
            lw->setViewMode(QListView::IconMode);
            lw->setResizeMode(QListView::Adjust);
            lw->setMovement(QListView::Static);
            lw->setWrapping(true);
            lw->setUniformItemSizes(true);
            lw->setSpacing(8);
            lw->setSelectionMode(QAbstractItemView::NoSelection);
            lw->setFocusPolicy(Qt::NoFocus);
            lw->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            lw->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            lw->setProperty("groupId", secId);
            lw->viewport()->setProperty("groupId", secId);
            lw->viewport()->setMouseTracking(true);
            lw->viewport()->setAcceptDrops(dropAllowedView);
            lw->setAcceptDrops(dropAllowedView);
            lw->viewport()->installEventFilter(this);
            lw->setContextMenuPolicy(Qt::CustomContextMenu);

            connect(lw, &QListWidget::customContextMenuRequested, this, [this, lw](const QPoint &pt) {
                if (m_isBusy) return;
                QListWidgetItem *hit = lw->itemAt(pt);
                if (!hit) return;
                const QString hitPath = hit->data(WizardGalleryDelegate::kRolePath).toString();
                if (hitPath.isEmpty()) return;

                QStringList targets;
                if (hit->checkState() == Qt::Checked) {
                    for (QListWidget *anyLw : activeGalleryLists()) {
                        if (!anyLw) continue;
                        for (int i = 0; i < anyLw->count(); ++i) {
                            if (QListWidgetItem *it = anyLw->item(i)) {
                                if (it->checkState() == Qt::Checked) {
                                    targets.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                                }
                            }
                        }
                    }
                }
                if (targets.isEmpty()) targets.append(hitPath);

                QMenu menu(this);
                auto addLocationAct = [&]() {
                    QAction *actLoc = menu.addAction(
                        targets.size() > 1
                            ? tr("📍 Set Location for %1 photos...").arg(targets.size())
                            : tr("📍 Set Location..."));
                    connect(actLoc, &QAction::triggered, this, [this, targets]() {
                        openSetLocationDialog(targets);
                    });
                };
                auto addDateAct = [&]() {
                    QAction *actDate = menu.addAction(
                        targets.size() > 1
                            ? tr("📅 Move %1 photos to another event / Change date...").arg(targets.size())
                            : tr("📅 Move to another event / Change date..."));
                    connect(actDate, &QAction::triggered, this, [this, targets]() {
                        openChangeDateEventDialog(targets);
                    });
                };
                if (m_photoGroupView == PhotoGroupView::Location) {
                    addLocationAct();
                    addDateAct();
                } else {
                    addDateAct();
                    addLocationAct();
                }
                if (hit->data(WizardGalleryDelegate::kRoleCanRotate).toBool() && targets.size() == 1) {
                    QAction *actRot = menu.addAction(tr("↻ Rotate 90° Clockwise"));
                    connect(actRot, &QAction::triggered, this, [this, hitPath]() {
                        rotateWorkingPhoto(hitPath);
                    });
                }
                menu.addSeparator();
                QAction *actTrash = menu.addAction(
                    targets.size() > 1
                        ? tr("🗑 Move %1 photos to Trash").arg(targets.size())
                        : tr("🗑 Move to Trash"));
                connect(actTrash, &QAction::triggered, this, [this, targets]() {
                    trashWorkingFiles(targets);
                });
                menu.exec(lw->viewport()->mapToGlobal(pt));
            });

            auto *del = new WizardGalleryDelegate(lw);
            del->hideThumbnails = m_chkHideThumbs && m_chkHideThumbs->isChecked();
            del->onCheckChanged = [this]() { updatePlanGallerySelectionControls(); };
            del->onRotateSingle = [this](const QString &path) {
                if (!path.isEmpty()) {
                    QTimer::singleShot(0, this, [this, path]() { rotateWorkingPhoto(path); });
                }
            };
            del->onTrashSingle = [this](const QString &path) {
                if (!path.isEmpty()) {
                    QTimer::singleShot(0, this, [this, path]() { trashWorkingFiles({path}); });
                }
            };
            del->onPreview = [this, groupPaths](const QString &path) {
                openPreviewForPath(path, groupPaths);
            };
            lw->setItemDelegate(del);

            lw->setUpdatesEnabled(false);
            for (const QString &p : slice.paths) {
                const QFileInfo srcFi(p);
                const WizardFileRecord *rec = recByPath.value(p, nullptr);
                QString cleanLoc;
                if (rec && !rec->location.isEmpty()) {
                    cleanLoc = rec->location;
                    const int paren = cleanLoc.indexOf(QLatin1String(" ("));
                    if (paren > 0) cleanLoc = cleanLoc.left(paren);
                }
                const QString dateStr = (rec && rec->date.isValid())
                    ? QLocale().toString(rec->date, QStringLiteral("dd MMM yyyy"))
                    : tr("No date");
                const QString primaryTitle = cleanLoc.isEmpty() ? tr("No location") : cleanLoc;
                const qint64 sz = rec ? rec->sizeBytes : srcFi.size();
                const QString tooltipMeta = QStringLiteral("\n%1 • %2 (%3)")
                    .arg(primaryTitle, dateStr, FolderStudioEngine::formatBytes(sz));
                const bool canRotate = isSupportedImagePath(p) && !ExifParser::isReadOnlyImageFormat(p);

                auto *it = new QListWidgetItem(primaryTitle);
                it->setData(WizardGalleryDelegate::kRolePath, p);
                it->setData(WizardGalleryDelegate::kRoleSubtitle, dateStr);
                it->setData(WizardGalleryDelegate::kRoleExt, srcFi.suffix().toUpper());
                it->setData(WizardGalleryDelegate::kRoleCanRotate, canRotate);
                it->setCheckState(prevChecked.contains(p) ? Qt::Checked : Qt::Unchecked);
                it->setToolTip(tr("%1%2\nDouble-click to preview").arg(srcFi.fileName(), tooltipMeta));

                auto cacheIt = m_thumbCache.constFind(p);
                if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
                    it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
                }
                lw->addItem(it);
            }
            lw->setUpdatesEnabled(true);

            cLay->addWidget(lw);
            m_groupSections.append({secId, card, lw});
        }
        m_groupedLayout->insertWidget(insertPos++, card);
    }

    reflowGroupedSectionHeights();
}

void FolderOrganizeWizard::populateGroupedAudioSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                                        const QSet<QString> &prevChecked)
{
    if (!m_groupedLayout || !m_groupedContainer) return;

    clearGroupedPhotoSections();

    // Respect the "⚠ Only issues" filter in the thumbnail gallery too — even when "All Audio" is selected
    const bool onlyIssues = (m_chkAudioOnlyIssues && m_chkAudioOnlyIssues->isChecked());
    QSet<QString> audioDupPaths;
    if (onlyIssues) {
        for (const DuplicateGroup &dg : m_cachedDupGroups) {
            if (dg.items.size() < 2) continue;
            for (const DuplicateItem &df : dg.items) {
                audioDupPaths.insert(df.path);
            }
        }
    }
    auto clusterHasIssue = [&](const AudioGroupCluster &g) -> bool {
        if (g.tagHealth != AudioHealthLevel::Good ||
            g.coverHealth != AudioHealthLevel::Good ||
            g.fileHealth != AudioHealthLevel::Good ||
            g.hasMixedAlbumTags) {
            return true;
        }
        if (!audioDupPaths.isEmpty()) {
            for (const QString &p : g.paths) {
                if (audioDupPaths.contains(p)) return true;
            }
        }
        if (m_audioGroupView == AudioGroupView::AlbumsAndOther && g.id.startsWith(QLatin1String("alb:"))) {
            QSet<QString> dirs;
            for (const QString &p : g.paths) {
                QDir d = QFileInfo(p).dir();
                const QString leaf = d.dirName().toLower();
                if (leaf.startsWith(QLatin1String("cd")) || leaf.startsWith(QLatin1String("disc")) || leaf.startsWith(QLatin1String("disk"))) {
                    d.cdUp();
                }
                dirs.insert(QDir::cleanPath(d.absolutePath()));
                if (dirs.size() > 1) return true;
            }
        }
        return false;
    };

    // For Artist and Year views, subdivide each selected group's thumbnails by Album
    // (or by source folder when Album tag is missing) so each album gets its own card & actions.
    QVector<AudioGroupCluster> displayGroups;
    const bool subdivideByAlbum = (m_audioGroupView == AudioGroupView::Artist ||
                                   m_audioGroupView == AudioGroupView::Year);
    if (subdivideByAlbum) {
        for (const AudioGroupCluster &parentGrp : m_audioGroups) {
            if (!m_selectedAudioGroupIds.isEmpty() && !m_selectedAudioGroupIds.contains(parentGrp.id)) {
                continue;
            }
            if (parentGrp.paths.isEmpty()) continue;

            QHash<QString, QVector<const WizardFileRecord *>> subBuckets;
            QHash<QString, QString> subLabels;
            QStringList subOrder;
            for (const QString &p : parentGrp.paths) {
                const WizardFileRecord *r = recByPath.value(p, nullptr);
                if (!r) continue;
                const QString alb = r->album.trimmed();
                QString subKey;
                QString subLabel;
                if (!alb.isEmpty()) {
                    subKey = QStringLiteral("alb:") + alb.toLower();
                    subLabel = !r->year.trimmed().isEmpty()
                        ? QStringLiteral("%1 - %2").arg(r->year.trimmed(), alb)
                        : alb;
                    if (m_audioGroupView == AudioGroupView::Year) {
                        const QString art = !r->albumArtist.trimmed().isEmpty() ? r->albumArtist.trimmed() : r->artist.trimmed();
                        if (!art.isEmpty()) subLabel = QStringLiteral("%1 — %2").arg(art, alb);
                    }
                } else {
                    const QString dir = QDir::cleanPath(r->parentDirPath);
                    const QString dirName = r->parentDirName.isEmpty() ? tr("Root") : r->parentDirName;
                    subKey = QStringLiteral("noalb:") + dir;
                    subLabel = tr("%1 (No Album)").arg(dirName);
                }
                if (!subBuckets.contains(subKey)) {
                    subOrder.append(subKey);
                    subLabels.insert(subKey, subLabel);
                }
                subBuckets[subKey].append(r);
            }

            std::sort(subOrder.begin(), subOrder.end(), [&](const QString &a, const QString &b) {
                return subLabels.value(a).localeAwareCompare(subLabels.value(b)) < 0;
            });

            for (const QString &sk : subOrder) {
                const QVector<const WizardFileRecord *> &vec = subBuckets.value(sk);
                AudioGroupCluster sub;
                sub.id = parentGrp.id + QLatin1Char('|') + sk;
                sub.kind = AudioClusterKind::Album;
                sub.label = subLabels.value(sk);
                for (const WizardFileRecord *r : vec) {
                    sub.paths.append(r->path);
                    if (r->hasEmbeddedCover) sub.hasEmbeddedCover = true;
                    if (sub.coverPath.isEmpty() && !r->folderCoverPath.isEmpty()) sub.coverPath = r->folderCoverPath;
                }
                if (!vec.isEmpty()) {
                    sub.sourceFolder = QDir::cleanPath(vec.first()->parentDirPath);
                    sub.artist = !vec.first()->albumArtist.isEmpty() ? vec.first()->albumArtist : vec.first()->artist;
                    sub.album = vec.first()->album;
                }
                FolderStudioEngine::evaluateAudioGroupHealth(sub, vec, m_currentFolder);

                if (onlyIssues && !clusterHasIssue(sub)) {
                    continue;
                }
                displayGroups.append(std::move(sub));
            }
        }
    } else {
        for (const AudioGroupCluster &grp : m_audioGroups) {
            if (!m_selectedAudioGroupIds.isEmpty() && !m_selectedAudioGroupIds.contains(grp.id)) {
                continue;
            }
            if (onlyIssues && !clusterHasIssue(grp)) {
                continue;
            }
            displayGroups.append(grp);
        }
    }

    const bool dropAllowedView = isDropSupportedInCurrentView();
    int insertPos = 0;
    for (const AudioGroupCluster &grp : displayGroups) {
        if (grp.paths.isEmpty()) continue;

        auto *card = new QFrame(m_groupedContainer);
        card->setObjectName(QStringLiteral("StudioCard"));
        card->setProperty("audioGroupId", grp.id);
        card->setAcceptDrops(dropAllowedView);
        card->installEventFilter(this);
        auto *cLay = new QVBoxLayout(card);
        cLay->setContentsMargins(10, 8, 10, 10);
        cLay->setSpacing(6);

        // Single compact header row: group title (left) + clickable diagnostic pills + Select-All icon (right)
        auto *hdr = new QHBoxLayout();
        hdr->setContentsMargins(2, 0, 2, 0);
        hdr->setSpacing(6);

        const QString icon = audioClusterIcon(grp.kind);
        const QString fullTitle = QStringLiteral("%1 %2 (%3)").arg(icon, grp.label).arg(grp.paths.size());
        auto *lblTitle = new QLabel(fullTitle, card);
        lblTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
        lblTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lblTitle->setMinimumWidth(80);
        lblTitle->setToolTip(fullTitle);
        hdr->addWidget(lblTitle, 1);

        const bool isDark = ThemeManager::isDark(ThemeManager::effectivePreset(ThemeManager::currentPreset()));
        const QColor neutralCol = isDark ? QColor("#cbd5e1") : QColor("#334155");

        const QStringList grpPaths = grp.paths;
        const QString grpId = grp.id;

        // Compact diagnostic pills (Tag, File/Folder, Cover, Extra, Dup) inline in the header row.
        // Detailed explanations live in tooltips and inside the Info tab.
        auto *pillTag = new QPushButton(QStringLiteral("%1 %2").arg(audioHealthDot(grp.tagHealth), tr("Tags")), card);
        pillTag->setStyleSheet(audioHealthPillStyle(grp.tagHealth, true));
        pillTag->setCursor(Qt::PointingHandCursor);
        if (!grp.tagHealthNotes.isEmpty()) {
            pillTag->setToolTip(tr("Tag diagnostics:\n• %1\n\nClick to open Info dashboard.").arg(grp.tagHealthNotes.join(QStringLiteral("\n• "))));
        } else {
            pillTag->setToolTip(tr("%1\nClick to open Info dashboard.").arg(grp.tagHealthDetail));
        }
        connect(pillTag, &QPushButton::clicked, this, [this, grpPaths]() {
            openAudioTagEditor(grpPaths, false, 0);
        });
        hdr->addWidget(pillTag);

        auto *pillFiles = new QPushButton(QStringLiteral("%1 %2").arg(audioHealthDot(grp.fileHealth), tr("Files")), card);
        pillFiles->setStyleSheet(audioHealthPillStyle(grp.fileHealth, true));
        pillFiles->setCursor(Qt::PointingHandCursor);
        if (!grp.fileHealthNotes.isEmpty()) {
            pillFiles->setToolTip(tr("File / folder diagnostics:\n• %1\n\nClick to open Info dashboard.").arg(grp.fileHealthNotes.join(QStringLiteral("\n• "))));
        } else {
            pillFiles->setToolTip(tr("%1\nClick to open Info dashboard.").arg(grp.fileHealthDetail));
        }
        connect(pillFiles, &QPushButton::clicked, this, [this, grpPaths]() {
            openAudioTagEditor(grpPaths, false, 0);
        });
        hdr->addWidget(pillFiles);

        auto *pillCover = new QPushButton(QStringLiteral("%1 %2").arg(audioHealthDot(grp.coverHealth), tr("Cover")), card);
        pillCover->setStyleSheet(audioHealthPillStyle(grp.coverHealth, true));
        pillCover->setCursor(Qt::PointingHandCursor);
        pillCover->setToolTip(tr("%1\nClick to open Cover Art.").arg(grp.coverHealthDetail));
        connect(pillCover, &QPushButton::clicked, this, [this, grpPaths]() {
            openAudioTagEditor(grpPaths, false, 3);
        });
        hdr->addWidget(pillCover);

        // Extra non-audio files pill: green when only useful extras (booklets/CUE/log/m3u),
        // yellow & clickable to trash junk files (.nfo, .sfv, .url, .htm, .tmp, .bak, .txt) when present.
        if (!grp.extraFolderPaths.isEmpty()) {
            static const QSet<QString> kJunkExts = {
                QStringLiteral("nfo"), QStringLiteral("sfv"), QStringLiteral("md5"),
                QStringLiteral("sha1"), QStringLiteral("url"), QStringLiteral("lnk"),
                QStringLiteral("htm"), QStringLiteral("html"), QStringLiteral("tmp"),
                QStringLiteral("bak"), QStringLiteral("txt"), QStringLiteral("ini"),
                QStringLiteral("db")
            };
            QStringList junkExtras;
            QStringList previewNames;
            const QDir srcDir(grp.sourceFolder);
            for (const QString &ep : grp.extraFolderPaths) {
                const QFileInfo efi(ep);
                const QString extLow = efi.suffix().toLower();
                const QString nameLow = efi.fileName().toLower();
                if (kJunkExts.contains(extLow) || nameLow == QLatin1String("thumbs.db")
                    || nameLow == QLatin1String("desktop.ini") || nameLow == QLatin1String(".ds_store")) {
                    junkExtras.append(ep);
                }
                if (previewNames.size() < 8) {
                    previewNames << srcDir.relativeFilePath(ep);
                }
            }
            if (grp.extraFolderPaths.size() > 8) {
                previewNames << tr("… and %1 more").arg(grp.extraFolderPaths.size() - 8);
            }

            if (!junkExtras.isEmpty()) {
                auto *pillExtras = new QPushButton(
                    QStringLiteral("📎 +%1").arg(grp.extraFolderPaths.size()), card);
                pillExtras->setStyleSheet(audioHealthPillStyle(AudioHealthLevel::Warning, true));
                pillExtras->setCursor(Qt::PointingHandCursor);
                QStringList junkNames;
                for (const QString &jp : junkExtras) junkNames << QFileInfo(jp).fileName();
                pillExtras->setToolTip(
                    tr("Contains %1 junk file(s) to clean (%2).\nAll extras:\n%3\n\nClick to move junk files to Trash.")
                        .arg(junkExtras.size())
                        .arg(junkNames.join(QStringLiteral(", ")), previewNames.join(QLatin1Char('\n'))));
                connect(pillExtras, &QPushButton::clicked, this, [this, junkExtras, junkNames]() {
                    const QString msg = tr("Move %1 junk file(s) to Trash?\n\n• %2\n\nUseful extras (booklets, CUE, log, playlists) will be kept.")
                                            .arg(junkExtras.size())
                                            .arg(junkNames.join(QStringLiteral("\n• ")));
                    if (FramelessDialog::askConfirmation(this, tr("Clean Junk Extra Files"), msg)) {
                        QStringList trashedPaths;
                        QStringList failedNames;
                        for (const QString &jp : junkExtras) {
                            if (!QFileInfo::exists(jp) || QFile::moveToTrash(jp)) {
                                trashedPaths.append(jp);
                            } else {
                                failedNames.append(QFileInfo(jp).fileName());
                            }
                        }
                        if (!trashedPaths.isEmpty()) {
                            const QSet<QString> trashedSet(trashedPaths.begin(), trashedPaths.end());
                            for (AudioGroupCluster &g : m_audioGroups) {
                                g.extraFolderPaths.erase(
                                    std::remove_if(g.extraFolderPaths.begin(), g.extraFolderPaths.end(),
                                                   [&trashedSet](const QString &p) { return trashedSet.contains(p); }),
                                    g.extraFolderPaths.end());
                            }
                            // Defer rebuild to next tick so pillExtras is not destroyed inside its own clicked handler
                            QTimer::singleShot(0, this, [this]() {
                                rebuildAudioGroups();
                                refreshGroupSavePreview();
                            });
                        }
                        if (!failedNames.isEmpty()) {
                            FramelessDialog::showMessage(
                                this,
                                tr("Could Not Move Some Files to Trash"),
                                tr("The following junk file(s) could not be moved to Trash (check folder permissions or filesystem Trash support):\n\n• %1")
                                    .arg(failedNames.join(QStringLiteral("\n• "))),
                                FramelessDialog::MessageSeverity::Warning);
                        }
                    }
                });
                hdr->addWidget(pillExtras);
            } else {
                auto *pillExtras = new QLabel(
                    QStringLiteral("📎 +%1").arg(grp.extraFolderPaths.size()), card);
                pillExtras->setStyleSheet(audioHealthPillStyle(AudioHealthLevel::Good));
                pillExtras->setToolTip(
                    tr("Useful non-audio files in this folder (preserved):\n%1")
                        .arg(previewNames.join(QLatin1Char('\n'))));
                hdr->addWidget(pillExtras);
            }
        }

        // Per-card intra-album Duplicates pill (opens StudioDuplicatesGallery with lower-quality copies pre-checked)
        if (!m_cachedDupGroups.isEmpty()) {
            const QSet<QString> gPathSet(grp.paths.begin(), grp.paths.end());
            QList<DuplicateGroup> cardDups;
            for (const DuplicateGroup &dg : m_cachedDupGroups) {
                for (const DuplicateItem &di : dg.items) {
                    if (gPathSet.contains(di.path)) {
                        cardDups.append(dg);
                        break;
                    }
                }
            }
            if (!cardDups.isEmpty()) {
                auto *pillDup = new QPushButton(
                    QStringLiteral("🔴 ") + tr("Dup (%1)").arg(cardDups.size()), card);
                pillDup->setStyleSheet(audioHealthPillStyle(AudioHealthLevel::Missing, true));
                pillDup->setCursor(Qt::PointingHandCursor);
                pillDup->setToolTip(tr("Found %1 duplicate track group(s) inside this album.\nClick to review and trash duplicates.").arg(cardDups.size()));
                connect(pillDup, &QPushButton::clicked, this, [this, cardDups]() {
                    if (!m_pages) return;
                    m_dupReturnPage = 1;
                    if (m_btnDupScan) m_btnDupScan->setVisible(false);
                    m_pages->setCurrentIndex(3);
                    updateHeaderBreadcrumb();
                    populateWizardDuplicatesTable(cardDups, false);
                });
                hdr->addWidget(pillDup);
            }
        }

        const QColor blueAccent = isDark ? QColor("#38bdf8") : QColor("#0284c7");
        hdr->addWidget(createCardSubgroupButton(card, grpId, neutralCol, blueAccent));

        // Icon-only Select / Deselect All button; Trash and Next live in the top action bar once selected.
        auto *btnSelect = new QPushButton(card);
        btnSelect->setObjectName(QStringLiteral("StudioIconBtn"));
        btnSelect->setCursor(Qt::PointingHandCursor);
        btnSelect->setFixedSize(26, 24);
        btnSelect->setIconSize(QSize(15, 15));
        btnSelect->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::CheckList, neutralCol, 15));
        btnSelect->setToolTip(tr("Select / deselect all files in this group"));
        connect(btnSelect, &QPushButton::clicked, this, [this, grpId]() {
            toggleGroupSelection(grpId);
        });
        hdr->addWidget(btnSelect);

        cLay->addLayout(hdr);

        const bool showExtraFilesInline = (m_audioGroupView == AudioGroupView::Folder && !grp.extraFolderPaths.isEmpty());
        QStringList sectionPreviewPaths = grpPaths;
        if (showExtraFilesInline) {
            sectionPreviewPaths.append(grp.extraFolderPaths);
        }

        const int subMode = effectiveSubgroupModeForCard(grpId);
        QVector<SubgroupSlice> slices = splitPathsBySubgroup(grp.paths, subMode, recByPath);
        const bool isSubdivided = !slices.isEmpty();
        if (!isSubdivided) {
            slices.append({QString(), QString(), grp.paths});
        }

        for (int sliceIdx = 0; sliceIdx < slices.size(); ++sliceIdx) {
            const SubgroupSlice &slice = slices.at(sliceIdx);
            const QString secId = isSubdivided ? (grpId + QLatin1Char('|') + slice.key) : grpId;

            if (isSubdivided) {
                auto *subHdr = new QHBoxLayout();
                subHdr->setContentsMargins(4, sliceIdx > 0 ? 4 : 0, 2, 0);
                subHdr->setSpacing(6);
                auto *lblSub = new QLabel(QStringLiteral("%1 (%2)").arg(slice.label).arg(slice.paths.size()), card);
                lblSub->setObjectName(QStringLiteral("StudioHintLabel"));
                subHdr->addWidget(lblSub, 1);

                auto *btnSubSel = new QPushButton(card);
                btnSubSel->setObjectName(QStringLiteral("StudioIconBtn"));
                btnSubSel->setCursor(Qt::PointingHandCursor);
                btnSubSel->setFixedSize(22, 20);
                btnSubSel->setIconSize(QSize(13, 13));
                btnSubSel->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::CheckList, neutralCol, 13));
                btnSubSel->setToolTip(tr("Select / deselect all files in this subgroup"));
                connect(btnSubSel, &QPushButton::clicked, this, [this, secId]() {
                    toggleGroupSelection(secId);
                });
                subHdr->addWidget(btnSubSel);
                cLay->addLayout(subHdr);
            }

            // Inner icon grid matching Photo Organize card styling
            auto *lw = new QListWidget(card);
            lw->setObjectName(QStringLiteral("StudioWizardGallery"));
            lw->setViewMode(QListView::IconMode);
            lw->setResizeMode(QListView::Adjust);
            lw->setMovement(QListView::Static);
            lw->setWrapping(true);
            lw->setUniformItemSizes(true);
            lw->setSpacing(8);
            lw->setSelectionMode(QAbstractItemView::NoSelection);
            lw->setFocusPolicy(Qt::NoFocus);
            lw->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            lw->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            lw->viewport()->setMouseTracking(true);
            lw->setAcceptDrops(dropAllowedView);
            lw->viewport()->setAcceptDrops(dropAllowedView);
            lw->viewport()->installEventFilter(this);
            lw->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(lw, &QListWidget::customContextMenuRequested, this, [this, lw, sectionPreviewPaths](const QPoint &pt) {
                if (m_isBusy) return;
                QListWidgetItem *hit = lw->itemAt(pt);
                if (!hit) return;
                const QString hitPath = hit->data(WizardGalleryDelegate::kRolePath).toString();
                if (hitPath.isEmpty()) return;

                QStringList targets = (hit->checkState() == Qt::Checked) ? checkedGalleryPaths() : QStringList{};
                if (targets.isEmpty()) targets.append(hitPath);

                QStringList audioTargets;
                for (const QString &t : targets) {
                    if (FolderStudioEngine::isAudioExtension(QFileInfo(t).suffix().toLower())) {
                        audioTargets.append(t);
                    }
                }

                QMenu menu(this);
                QAction *actPreview = menu.addAction(tr("▶ Preview"));
                connect(actPreview, &QAction::triggered, this, [this, hitPath, sectionPreviewPaths]() {
                    openPreviewForPath(hitPath, sectionPreviewPaths);
                });
                if (!audioTargets.isEmpty()) {
                    QAction *actTags = menu.addAction(
                        audioTargets.size() > 1
                            ? tr("🏷 Edit Tags & Cover (%1 tracks)...").arg(audioTargets.size())
                            : tr("🏷 Edit Tags & Cover..."));
                    connect(actTags, &QAction::triggered, this, [this, audioTargets]() {
                        openAudioTagEditor(audioTargets);
                    });
                }
                menu.addSeparator();
                QAction *actTrash = menu.addAction(
                    targets.size() > 1
                        ? tr("🗑 Move %1 files to Trash").arg(targets.size())
                        : tr("🗑 Move to Trash"));
                connect(actTrash, &QAction::triggered, this, [this, targets]() {
                    trashWorkingFiles(targets);
                });
                menu.exec(lw->viewport()->mapToGlobal(pt));
            });

            auto *del = new WizardGalleryDelegate(lw);
            del->hideThumbnails = m_chkHideThumbs && m_chkHideThumbs->isChecked();
            del->onCheckChanged = [this]() { updatePlanGallerySelectionControls(); };
            del->onTrashSingle = [this](const QString &path) {
                if (!path.isEmpty()) {
                    QTimer::singleShot(0, this, [this, path]() { trashWorkingFiles({path}); });
                }
            };
            del->onPreview = [this, sectionPreviewPaths](const QString &path) {
                openPreviewForPath(path, sectionPreviewPaths);
            };
            lw->setItemDelegate(del);

            lw->setUpdatesEnabled(false);
            for (const QString &p : slice.paths) {
                const QFileInfo srcFi(p);
                const WizardFileRecord *rec = recByPath.value(p, nullptr);

                QString primaryTitle = srcFi.completeBaseName();
                QString subtitle = QStringLiteral("%1 • %2")
                    .arg(srcFi.suffix().toUpper(), FolderStudioEngine::formatBytes(rec ? rec->sizeBytes : srcFi.size()));
                QString tooltipExtra;

                if (rec) {
                    if (!rec->title.isEmpty()) {
                        primaryTitle = rec->trackNumber > 0
                            ? QStringLiteral("%1 · %2").arg(rec->trackNumber, 2, 10, QLatin1Char('0')).arg(rec->title)
                            : rec->title;
                    }
                    const QString dispArtist = !rec->artist.isEmpty() ? rec->artist : rec->albumArtist;
                    if (!dispArtist.isEmpty()) {
                        subtitle = QStringLiteral("%1 • %2").arg(dispArtist, rec->ext.toUpper());
                    } else {
                        subtitle = QStringLiteral("%1 • %2 • %3")
                            .arg(tr("No tags"), rec->ext.toUpper(), FolderStudioEngine::formatBytes(rec->sizeBytes));
                    }
                    QStringList metaParts;
                    if (!dispArtist.isEmpty()) metaParts << dispArtist;
                    if (!rec->album.isEmpty()) metaParts << rec->album;
                    if (!rec->year.isEmpty()) metaParts << rec->year;
                    metaParts << FolderStudioEngine::formatBytes(rec->sizeBytes);
                    tooltipExtra = QStringLiteral("\n") + metaParts.join(QStringLiteral(" • "));
                }

                auto *it = new QListWidgetItem(primaryTitle);
                it->setData(WizardGalleryDelegate::kRolePath, p);
                it->setData(WizardGalleryDelegate::kRoleSubtitle, subtitle);
                it->setData(WizardGalleryDelegate::kRoleExt, srcFi.suffix().toUpper());
                it->setData(WizardGalleryDelegate::kRoleCanRotate, false);
                it->setCheckState(prevChecked.contains(p) ? Qt::Checked : Qt::Unchecked);
                it->setToolTip(tr("%1%2\nDouble-click to play preview").arg(srcFi.fileName(), tooltipExtra));

                auto cacheIt = m_thumbCache.constFind(p);
                if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
                    it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
                }
                lw->addItem(it);
            }

            // In "By folder" view, also display EVERY non-audio file inside the folder (covers, booklet PDFs,
            // cue/log/txt/nfo, scans) with real thumbnails so the user sees 100% of what lives in that folder.
            if (showExtraFilesInline && sliceIdx == slices.size() - 1) {
                const QDir srcDir(grp.sourceFolder);
                for (const QString &ep : grp.extraFolderPaths) {
                    const QFileInfo eFi(ep);
                    const QString relName = !grp.sourceFolder.isEmpty()
                        ? srcDir.relativeFilePath(ep)
                        : eFi.fileName();
                    const QString extUp = eFi.suffix().toUpper();
                    const QString sub = QStringLiteral("📎 %1 • %2 • %3")
                        .arg(tr("Folder file"),
                             extUp.isEmpty() ? tr("FILE") : extUp,
                             FolderStudioEngine::formatBytes(eFi.size()));

                    auto *it = new QListWidgetItem(relName);
                    it->setData(WizardGalleryDelegate::kRolePath, ep);
                    it->setData(WizardGalleryDelegate::kRoleSubtitle, sub);
                    it->setData(WizardGalleryDelegate::kRoleExt, extUp);
                    it->setData(WizardGalleryDelegate::kRoleCanRotate, false);
                    it->setCheckState(prevChecked.contains(ep) ? Qt::Checked : Qt::Unchecked);
                    it->setToolTip(tr("%1\nNon-audio file inside this folder (%2)\nDouble-click to preview")
                        .arg(relName, FolderStudioEngine::formatBytes(eFi.size())));

                    auto cacheIt = m_thumbCache.constFind(ep);
                    if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
                        it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
                    }
                    lw->addItem(it);
                }
            }
            lw->setUpdatesEnabled(true);

            cLay->addWidget(lw);
            m_groupSections.append({secId, card, lw});
        }
        m_groupedLayout->insertWidget(insertPos++, card);
    }

    reflowGroupedSectionHeights();
    QTimer::singleShot(0, this, &FolderOrganizeWizard::reflowGroupedSectionHeights);
}

void FolderOrganizeWizard::populateGroupedGenericSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                                          const QSet<QString> &prevChecked)
{
    if (!m_groupedLayout || !m_groupedContainer) return;

    clearGroupedPhotoSections();

    const bool dropAllowedView = isDropSupportedInCurrentView();
    int insertPos = 0;
    for (const GenericGroupCluster &grp : m_genericGroups) {
        if (!m_selectedGenericGroupIds.isEmpty() && !m_selectedGenericGroupIds.contains(grp.id)) {
            continue;
        }
        if (grp.paths.isEmpty()) continue;

        auto *card = new QFrame(m_groupedContainer);
        card->setObjectName(QStringLiteral("StudioCard"));
        card->setAcceptDrops(dropAllowedView);
        card->installEventFilter(this);
        auto *cLay = new QVBoxLayout(card);
        cLay->setContentsMargins(10, 8, 10, 10);
        cLay->setSpacing(6);

        // Single compact header row: group title (left) + optional category pills + icon-only Select All (right).
        // Trash and Next live in the top action bar once files are selected.
        auto *hdr = new QHBoxLayout();
        hdr->setContentsMargins(2, 0, 2, 0);
        hdr->setSpacing(6);

        const QString fullTitle = QStringLiteral("%1 %2 (%3)").arg(grp.icon, grp.label).arg(grp.paths.size());
        auto *lblTitle = new QLabel(fullTitle, card);
        lblTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
        lblTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lblTitle->setMinimumWidth(80);
        lblTitle->setToolTip(fullTitle);
        hdr->addWidget(lblTitle, 1);

        const QString grpId = grp.id;
        const QStringList grpPaths = grp.paths;

        const bool isDark = ThemeManager::isDark(ThemeManager::effectivePreset(ThemeManager::currentPreset()));
        const QColor neutralCol = isDark ? QColor("#cbd5e1") : QColor("#334155");
        const QColor blueAccent = isDark ? QColor("#38bdf8") : QColor("#0284c7");

        if (m_activeCategory == RenameCategoryFilter::Video) {
            int taggedCount = 0;
            for (const QString &vp : grpPaths) {
                const WizardFileRecord *vrec = recByPath.value(vp, nullptr);
                if (vrec && (!vrec->title.trimmed().isEmpty() || !vrec->artist.trimmed().isEmpty() ||
                             !vrec->genre.trimmed().isEmpty() || !vrec->year.trimmed().isEmpty())) {
                    ++taggedCount;
                }
            }
            const QString tagSummary = (taggedCount > 0)
                ? tr("%1/%2 tagged").arg(taggedCount).arg(grpPaths.size())
                : tr("Untagged");
            auto *lblTagSummary = new QLabel(tagSummary, card);
            lblTagSummary->setObjectName(QStringLiteral("StudioHintLabel"));
            hdr->addWidget(lblTagSummary);

            auto *btnVidTags = new QPushButton(tr("Tags"), card);
            btnVidTags->setObjectName(QStringLiteral("StudioMicroPill"));
            btnVidTags->setProperty("tone", QStringLiteral("accent"));
            btnVidTags->setCursor(Qt::PointingHandCursor);
            btnVidTags->setFixedHeight(24);
            btnVidTags->setIconSize(QSize(14, 14));
            btnVidTags->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Tag, blueAccent, 14));
            btnVidTags->setToolTip(tr("Edit metadata tags for checked videos (or pick a single video from this group)"));
            connect(btnVidTags, &QPushButton::clicked, this, [this, grpId, grpPaths]() {
                QStringList checkedInGroup;
                const QString prefix = grpId + QLatin1Char('|');
                for (const auto &sec : m_groupSections) {
                    if (!sec.list) continue;
                    if (sec.groupId != grpId && !sec.groupId.startsWith(prefix)) continue;
                    for (int i = 0; i < sec.list->count(); ++i) {
                        if (QListWidgetItem *it = sec.list->item(i); it && it->checkState() == Qt::Checked) {
                            checkedInGroup.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                        }
                    }
                }
                openVideoTagDialog(checkedInGroup.isEmpty() ? grpPaths : checkedInGroup);
            });
            hdr->addWidget(btnVidTags);
        }

        hdr->addWidget(createCardSubgroupButton(card, grpId, neutralCol, blueAccent));

        auto *btnSelect = new QPushButton(card);
        btnSelect->setObjectName(QStringLiteral("StudioIconBtn"));
        btnSelect->setCursor(Qt::PointingHandCursor);
        btnSelect->setFixedSize(26, 24);
        btnSelect->setIconSize(QSize(15, 15));
        btnSelect->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::CheckList, neutralCol, 15));
        btnSelect->setToolTip(tr("Select / deselect all files in this group"));
        connect(btnSelect, &QPushButton::clicked, this, [this, grpId]() {
            toggleGroupSelection(grpId);
        });
        hdr->addWidget(btnSelect);
        cLay->addLayout(hdr);

        const int subMode = effectiveSubgroupModeForCard(grpId);
        QVector<SubgroupSlice> slices = splitPathsBySubgroup(grp.paths, subMode, recByPath);
        const bool isSubdivided = !slices.isEmpty();
        if (!isSubdivided) {
            slices.append({QString(), QString(), grp.paths});
        }

        for (int sliceIdx = 0; sliceIdx < slices.size(); ++sliceIdx) {
            const SubgroupSlice &slice = slices.at(sliceIdx);
            const QString secId = isSubdivided ? (grpId + QLatin1Char('|') + slice.key) : grpId;

            if (isSubdivided) {
                auto *subHdr = new QHBoxLayout();
                subHdr->setContentsMargins(4, sliceIdx > 0 ? 4 : 0, 2, 0);
                subHdr->setSpacing(6);
                auto *lblSub = new QLabel(QStringLiteral("%1 (%2)").arg(slice.label).arg(slice.paths.size()), card);
                lblSub->setObjectName(QStringLiteral("StudioHintLabel"));
                subHdr->addWidget(lblSub, 1);

                auto *btnSubSel = new QPushButton(card);
                btnSubSel->setObjectName(QStringLiteral("StudioIconBtn"));
                btnSubSel->setCursor(Qt::PointingHandCursor);
                btnSubSel->setFixedSize(22, 20);
                btnSubSel->setIconSize(QSize(13, 13));
                btnSubSel->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::CheckList, neutralCol, 13));
                btnSubSel->setToolTip(tr("Select / deselect all files in this subgroup"));
                connect(btnSubSel, &QPushButton::clicked, this, [this, secId]() {
                    toggleGroupSelection(secId);
                });
                subHdr->addWidget(btnSubSel);
                cLay->addLayout(subHdr);
            }

            auto *lw = new QListWidget(card);
            lw->setObjectName(QStringLiteral("StudioWizardGallery"));
            lw->setViewMode(QListView::IconMode);
            lw->setResizeMode(QListView::Adjust);
            lw->setMovement(QListView::Static);
            lw->setWrapping(true);
            lw->setUniformItemSizes(true);
            lw->setSpacing(8);
            lw->setSelectionMode(QAbstractItemView::NoSelection);
            lw->setFocusPolicy(Qt::NoFocus);
            lw->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            lw->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            lw->viewport()->setMouseTracking(true);
            lw->setAcceptDrops(dropAllowedView);
            lw->viewport()->setAcceptDrops(dropAllowedView);
            lw->viewport()->installEventFilter(this);

            lw->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(lw, &QListWidget::customContextMenuRequested, this, [this, lw, grpPaths](const QPoint &pt) {
                if (m_isBusy) return;
                QListWidgetItem *hit = lw->itemAt(pt);
                if (!hit) return;
                const QString hitPath = hit->data(WizardGalleryDelegate::kRolePath).toString();
                if (hitPath.isEmpty()) return;

                QStringList targets = (hit->checkState() == Qt::Checked) ? checkedGalleryPaths() : QStringList{};
                if (targets.isEmpty()) targets.append(hitPath);

                QMenu menu(this);
                QAction *actPreview = menu.addAction(tr("👁 Preview"));
                connect(actPreview, &QAction::triggered, this, [this, hitPath, grpPaths]() {
                    openPreviewForPath(hitPath, grpPaths);
                });
                if (m_activeCategory == RenameCategoryFilter::Video) {
                    QAction *actVTags = menu.addAction(
                        targets.size() > 1
                            ? tr("🏷 Edit Video Tags (%1 videos)...").arg(targets.size())
                            : tr("🏷 Edit Video Tags..."));
                    connect(actVTags, &QAction::triggered, this, [this, targets]() {
                        openVideoTagDialog(targets);
                    });
                }
                menu.addSeparator();
                QAction *actTrash = menu.addAction(
                    targets.size() > 1
                        ? tr("🗑 Move %1 files to Trash").arg(targets.size())
                        : tr("🗑 Move to Trash"));
                connect(actTrash, &QAction::triggered, this, [this, targets]() {
                    trashWorkingFiles(targets);
                });
                menu.exec(lw->viewport()->mapToGlobal(pt));
            });

            auto *del = new WizardGalleryDelegate(lw);
            del->hideThumbnails = m_chkHideThumbs && m_chkHideThumbs->isChecked();
            del->onCheckChanged = [this]() { updatePlanGallerySelectionControls(); };
            del->onTrashSingle = [this](const QString &path) {
                if (!path.isEmpty()) {
                    QTimer::singleShot(0, this, [this, path]() { trashWorkingFiles({path}); });
                }
            };
            del->onPreview = [this, grpPaths](const QString &path) {
                openPreviewForPath(path, grpPaths);
            };
            lw->setItemDelegate(del);

            lw->setUpdatesEnabled(false);
            for (const QString &p : slice.paths) {
                const QFileInfo srcFi(p);
                const WizardFileRecord *rec = recByPath.value(p, nullptr);
                const qint64 sz = rec ? rec->sizeBytes : srcFi.size();
                const QString dateStr = (rec && rec->date.isValid())
                    ? QLocale().toString(rec->date, QStringLiteral("dd MMM yyyy"))
                    : QString();
                const bool isVid = (m_activeCategory == RenameCategoryFilter::Video);
                const bool vidHasTags = isVid && rec &&
                    (!rec->title.trimmed().isEmpty() || !rec->artist.trimmed().isEmpty() ||
                     !rec->genre.trimmed().isEmpty() || !rec->year.trimmed().isEmpty());
                const QString primaryTitle = (isVid && rec && !rec->title.isEmpty())
                    ? rec->title
                    : srcFi.fileName();
                QString subtitle;
                if (isVid) {
                    const QString tagBadge = vidHasTags ? tr("🏷 Tagged") : tr("Untagged");
                    subtitle = QStringLiteral("%1 • %2").arg(tagBadge, FolderStudioEngine::formatBytes(sz));
                } else {
                    subtitle = dateStr.isEmpty()
                        ? QStringLiteral("%1 • %2").arg(srcFi.suffix().toUpper(), FolderStudioEngine::formatBytes(sz))
                        : QStringLiteral("%1 • %2").arg(FolderStudioEngine::formatBytes(sz), dateStr);
                }

                auto *it = new QListWidgetItem(primaryTitle);
                it->setData(WizardGalleryDelegate::kRolePath, p);
                it->setData(WizardGalleryDelegate::kRoleSubtitle, subtitle);
                it->setData(WizardGalleryDelegate::kRoleExt, srcFi.suffix().toUpper());
                it->setData(WizardGalleryDelegate::kRoleCanRotate, false);
                it->setCheckState(prevChecked.contains(p) ? Qt::Checked : Qt::Unchecked);
                if (isVid && vidHasTags && rec) {
                    QStringList tagLines;
                    if (!rec->title.trimmed().isEmpty())  tagLines << tr("Title: %1").arg(rec->title.trimmed());
                    if (!rec->artist.trimmed().isEmpty()) tagLines << tr("Subject / Author: %1").arg(rec->artist.trimmed());
                    if (!rec->year.trimmed().isEmpty())   tagLines << tr("Year: %1").arg(rec->year.trimmed());
                    if (!rec->genre.trimmed().isEmpty())  tagLines << tr("Category / Genre: %1").arg(rec->genre.trimmed());
                    it->setToolTip(tr("%1\n%2\n%3\nDouble-click to preview")
                        .arg(srcFi.fileName(), tagLines.join(QLatin1Char('\n')), FolderStudioEngine::formatBytes(sz)));
                } else {
                    it->setToolTip(tr("%1\n%2\nDouble-click to preview").arg(srcFi.fileName(), subtitle));
                }

                auto cacheIt = m_thumbCache.constFind(p);
                if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
                    it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
                }
                lw->addItem(it);
            }
            lw->setUpdatesEnabled(true);

            cLay->addWidget(lw);
            m_groupSections.append({secId, card, lw});
        }
        m_groupedLayout->insertWidget(insertPos++, card);
    }

    reflowGroupedSectionHeights();
}

void FolderOrganizeWizard::updatePlanGallerySelectionControls()
{
    int total = 0;
    int checked = 0;
    for (QListWidget *lw : activeGalleryLists()) {
        if (!lw) continue;
        total += lw->count();
        for (int i = 0; i < lw->count(); ++i) {
            if (lw->item(i)->checkState() == Qt::Checked) ++checked;
        }
    }
    if (m_btnPlanSelectAll) {
        m_btnPlanSelectAll->setVisible(checked > 0);
        m_btnPlanSelectAll->setEnabled(checked > 0);
        m_btnPlanSelectAll->setText(tr("Deselect"));
    }
    if (m_btnPlanTrashSelected) {
        m_btnPlanTrashSelected->setVisible(checked > 0);
        m_btnPlanTrashSelected->setEnabled(checked > 0 && !m_isBusy);
        m_btnPlanTrashSelected->setText(checked > 0
            ? tr("Trash (%1)").arg(checked)
            : tr("Trash"));
    }
    if (m_btnSetLocation) {
        m_btnSetLocation->setEnabled(total > 0 && !m_isBusy);
    }
    if (m_btnChangeDate) {
        m_btnChangeDate->setEnabled(checked > 0 && !m_isBusy);
    }
    if (m_btnEditAudioTags) {
        m_btnEditAudioTags->setEnabled(total > 0 && !m_isBusy);
    }
    if (m_btnAutoOrganizeAudio) {
        m_btnAutoOrganizeAudio->setEnabled(total > 0 && !m_isBusy);
    }
    if (m_btnEditVideoTags) {
        m_btnEditVideoTags->setEnabled(total > 0 && !m_isBusy);
    }
    if (m_btnPlanTrashSelected) {
        m_btnPlanTrashSelected->setEnabled(checked > 0 && !m_isBusy);
        m_btnPlanTrashSelected->setText(checked > 0
            ? tr("Trash (%1)").arg(checked)
            : tr("Trash"));
        m_btnPlanTrashSelected->setToolTip(checked > 0
            ? tr("Move %1 selected item(s) to Trash").arg(checked)
            : tr("Move selected items to Trash"));
    }
    updatePlanSummary();
}

void FolderOrganizeWizard::updatePlanSummary()
{
    const QStringList checkedFiles = checkedGalleryPaths();
    if (!checkedFiles.isEmpty()) {
        qint64 bytes = 0;
        int matchedCount = 0;
        const QSet<QString> checkedSet(checkedFiles.begin(), checkedFiles.end());
        for (const MovePlanItem &m : m_activePlan) {
            if (checkedSet.contains(m.sourcePath)) {
                bytes += m.sizeBytes;
                ++matchedCount;
            }
        }
        m_btnPlanApply->setText(matchedCount > 0 ? tr("Next (%1 selected)").arg(matchedCount) : tr("Next"));
        m_btnPlanApply->setToolTip(matchedCount > 0
            ? tr("Plan Save for %1 checked file(s)").arg(matchedCount)
            : tr("Select at least one track/file from the category to organize (companion folder files move automatically with their album)"));
        m_btnPlanApply->setEnabled(matchedCount > 0 && !m_isBusy);
        if (m_btnPlanDone) m_btnPlanDone->setEnabled(!m_isBusy);
        if (!m_isBusy && m_pages && m_pages->currentIndex() == 1) {
            setWizardStatus(false, matchedCount > 0
                ? tr("%1 • %2 selected file(s) ready (%3)")
                    .arg(categoryDisplayName(m_activeCategory))
                    .arg(matchedCount)
                    .arg(FolderStudioEngine::formatBytes(bytes))
                : tr("%1 • Companion files move automatically with their album tracks")
                    .arg(categoryDisplayName(m_activeCategory)));
        }
        return;
    }

    const QList<MovePlanItem> items = visibleActivePlanItems();
    qint64 bytes = 0;
    for (const MovePlanItem &m : items) bytes += m.sizeBytes;
    const int count = items.size();

    m_btnPlanApply->setText(count > 0 ? tr("Next (%1)").arg(count) : tr("Next"));
    m_btnPlanApply->setToolTip(tr("Plan Save (%1)").arg(count));
    if (m_btnPlanApply) m_btnPlanApply->setEnabled(count > 0 && !m_isBusy);
    if (m_btnPlanDone) m_btnPlanDone->setEnabled(!m_isBusy);
    if (!m_isBusy && m_pages && m_pages->currentIndex() == 1) {
        setWizardStatus(false, tr("%1 • %2 file(s) ready (%3)")
            .arg(categoryDisplayName(m_activeCategory))
            .arg(count)
            .arg(FolderStudioEngine::formatBytes(bytes)));
    }
}

QString FolderOrganizeWizard::suggestedFolderNameForSelection(const QStringList &explicitPaths,
                                                              const QString &explicitGroupId) const
{
    if (m_activeCategory == RenameCategoryFilter::Audio) {
        if (!explicitGroupId.isEmpty()) {
            for (const auto &g : m_audioGroups) {
                if (g.id == explicitGroupId) {
                    if (g.kind == AudioClusterKind::Singles) return tr("Singles");
                    if (g.kind == AudioClusterKind::Recordings) return tr("Recordings");
                    if (!g.album.isEmpty()) {
                        return g.year.isEmpty() ? g.album : QStringLiteral("%1 - %2").arg(g.year, g.album);
                    }
                    return g.label;
                }
            }
            return {};
        }
        const QStringList checked = explicitPaths.isEmpty() ? checkedGalleryPaths() : explicitPaths;
        if (!checked.isEmpty()) {
            // If all checked tracks belong to a single group, suggest that group's name; otherwise leave editable
            const QSet<QString> checkedSet(checked.begin(), checked.end());
            const AudioGroupCluster *matchedGroup = nullptr;
            int matchedGroups = 0;
            for (const auto &g : m_audioGroups) {
                bool anyIn = false;
                for (const QString &p : g.paths) {
                    if (checkedSet.contains(p)) { anyIn = true; break; }
                }
                if (anyIn) {
                    matchedGroup = &g;
                    ++matchedGroups;
                }
            }
            if (matchedGroups == 1 && matchedGroup) {
                if (matchedGroup->kind == AudioClusterKind::Singles) return tr("Singles");
                if (matchedGroup->kind == AudioClusterKind::Recordings) return tr("Recordings");
                if (!matchedGroup->album.isEmpty()) {
                    return matchedGroup->year.isEmpty()
                        ? matchedGroup->album
                        : QStringLiteral("%1 - %2").arg(matchedGroup->year, matchedGroup->album);
                }
                return matchedGroup->label;
            }
            return {};
        }

        QVector<const AudioGroupCluster *> chosen;
        for (const auto &g : m_audioGroups) {
            if (m_selectedAudioGroupIds.isEmpty() || m_selectedAudioGroupIds.contains(g.id)) {
                chosen.append(&g);
            }
        }
        if (chosen.size() == 1) {
            const AudioGroupCluster *g = chosen.first();
            if (g->kind == AudioClusterKind::Singles) return tr("Singles");
            if (g->kind == AudioClusterKind::Recordings) return tr("Recordings");
            if (!g->album.isEmpty()) {
                return g->year.isEmpty() ? g->album : QStringLiteral("%1 - %2").arg(g->year, g->album);
            }
            return g->label;
        }
        return {};
    }

    if (usesGenericSidebarCategory()) {
        if (!explicitGroupId.isEmpty()) {
            for (const auto &g : m_genericGroups) {
                if (g.id == explicitGroupId) {
                    if (g.id.endsWith(QLatin1String("__none__")) || g.id.endsWith(QLatin1String("__root__"))) {
                        return {};
                    }
                    return g.label;
                }
            }
            return {};
        }
        if (!explicitPaths.isEmpty() || !checkedGalleryPaths().isEmpty()) return {};
        QVector<const GenericGroupCluster *> chosen;
        for (const auto &g : m_genericGroups) {
            if (m_selectedGenericGroupIds.isEmpty() || m_selectedGenericGroupIds.contains(g.id)) {
                chosen.append(&g);
            }
        }
        if (chosen.size() == 1) {
            const GenericGroupCluster *g = chosen.first();
            if (g->id.endsWith(QLatin1String("__none__")) || g->id.endsWith(QLatin1String("__root__"))) {
                return {};
            }
            return g->label;
        }
        return {};
    }

    if (m_activeCategory != RenameCategoryFilter::Images) {
        return {};
    }
    QVector<const PhotoEventCluster *> chosen;
    const QStringList checked = explicitPaths.isEmpty() ? checkedGalleryPaths() : explicitPaths;
    if (!explicitGroupId.isEmpty()) {
        for (const auto &ev : m_photoEvents) {
            if (ev.id == explicitGroupId) {
                chosen.append(&ev);
                break;
            }
        }
        if (chosen.isEmpty()) return {};
    } else if (!checked.isEmpty()) {
        const QSet<QString> checkedSet(checked.begin(), checked.end());
        for (const auto &ev : m_photoEvents) {
            bool anyIn = false;
            for (const QString &p : ev.paths) {
                if (checkedSet.contains(p)) { anyIn = true; break; }
            }
            if (anyIn) chosen.append(&ev);
        }
        // Only auto-suggest an event folder name if all checked photos belong to a single event
        if (chosen.size() != 1) return {};
    } else {
        if (m_selectedEventIds.isEmpty()) return {};
        // Collect selected events in display order
        for (const auto &ev : m_photoEvents) {
            if (m_selectedEventIds.contains(ev.id)) chosen.append(&ev);
        }
        if (chosen.isEmpty()) return {};
    }

    const PhotoEventCluster *primary = chosen.first();
    if (m_photoGroupView == PhotoGroupView::Location) {
        if (primary->id == QLatin1String("loc:__none__")) return {};
        QString cleanLoc = primary->topLocation;
        const int paren = cleanLoc.indexOf(QLatin1String(" ("));
        if (paren > 0) cleanLoc = cleanLoc.left(paren).trimmed();
        return cleanLoc;
    }
    if (m_photoGroupView == PhotoGroupView::Camera) {
        if (primary->id == QLatin1String("cam:__none__")) return {};
        return primary->label;
    }
    if (m_photoGroupView == PhotoGroupView::Size) {
        return {};
    }
    if (m_photoGroupView == PhotoGroupView::Folder) {
        if (primary->id == QLatin1String("dir:__root__")) return {};
        return QFileInfo(primary->label).fileName();
    }

    QString cleanLoc = primary->topLocation;
    const int paren = cleanLoc.indexOf(QLatin1String(" ("));
    if (paren > 0) cleanLoc = cleanLoc.left(paren).trimmed();

    if (!cleanLoc.isEmpty() && primary->startDate.isValid()) {
        return QStringLiteral("%1 %2").arg(cleanLoc).arg(primary->startDate.year());
    }
    if (!cleanLoc.isEmpty()) {
        return cleanLoc;
    }
    if (primary->startDate.isValid()) {
        if (primary->startDate == primary->endDate) {
            return primary->startDate.toString(QStringLiteral("yyyy-MM-dd"));
        }
        return primary->startDate.toString(QStringLiteral("yyyy-MM"));
    }
    return {};
}

void FolderOrganizeWizard::rotateWorkingPhoto(const QString &filePath)
{
    if (filePath.isEmpty() || m_isBusy || ExifParser::isReadOnlyImageFormat(filePath)) return;

    bool ok = false;
    // 1. Primary path: 100% lossless EXIF Orientation rotation for JPEG/WebP (preserves pixels & mtime)
    if (ExifParser::isPhotoExifFormat(filePath)) {
        ok = ExifParser::rotateLosslessExif(filePath, 1);
    }

    // 2. Fallback for lossless pixel formats (PNG/BMP) while strictly preserving original modification timestamp
    if (!ok) {
        const QDateTime origMtime = QFileInfo(filePath).lastModified();
        QImageReader reader(filePath);
        reader.setAutoTransform(true);
        QImage img = reader.read();
        if (!img.isNull()) {
            QImage rotated = img.transformed(QTransform().rotate(90), Qt::SmoothTransformation);
            if (rotated.save(filePath)) {
                ok = true;
                if (origMtime.isValid()) {
                    QFile f(filePath);
                    if (f.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
                        f.setFileTime(origMtime, QFileDevice::FileModificationTime);
                        f.close();
                    }
                }
            }
        }
    }

    if (!ok) return;

    // Invalidate any in-flight thumbnail workers so they cannot overwrite this freshly rotated thumbnail
    if (m_thumbGeneration) m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    // Immediately regenerate and display the updated thumbnail for this card
    m_thumbCache.remove(filePath);
    const QImage thumbImg = renderWizardThumb(filePath, QSize(132, 86));
    const QPixmap pix = thumbImg.isNull() ? QPixmap() : QPixmap::fromImage(thumbImg);
    if (!pix.isNull()) {
        m_thumbCache.insert(filePath, pix);
    }
    for (QListWidget *lw : activeGalleryLists()) {
        if (!lw) continue;
        for (int i = 0; i < lw->count(); ++i) {
            if (QListWidgetItem *it = lw->item(i)) {
                if (it->data(WizardGalleryDelegate::kRolePath).toString() == filePath) {
                    it->setData(WizardGalleryDelegate::kRoleThumb, pix);
                    lw->viewport()->update();
                    break;
                }
            }
        }
    }
    setWizardStatus(false, tr("Image rotated losslessly"));
}

void FolderOrganizeWizard::openSetLocationDialog(const QStringList &explicitPaths)
{
    if (m_isBusy || m_activeCategory != RenameCategoryFilter::Images) return;

    // Target explicit paths (from right-click), or checked photos, or all currently visible photos
    QStringList targetPaths = explicitPaths;
    bool usingChecked = !targetPaths.isEmpty();
    if (targetPaths.isEmpty()) {
        const QVector<QListWidget *> lists = activeGalleryLists();
        for (QListWidget *lw : lists) {
            if (!lw) continue;
            for (int i = 0; i < lw->count(); ++i) {
                if (QListWidgetItem *it = lw->item(i)) {
                    if (it->checkState() == Qt::Checked) {
                        targetPaths.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
            }
        }
        usingChecked = !targetPaths.isEmpty();
        if (!usingChecked) {
            for (QListWidget *lw : lists) {
                if (!lw) continue;
                for (int i = 0; i < lw->count(); ++i) {
                    if (QListWidgetItem *it = lw->item(i)) {
                        targetPaths.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
            }
        }
    }
    if (targetPaths.isEmpty()) return;

    // Pick a representative photo for Google Lens lookup (prefer JPEG/WebP)
    QString repPath = targetPaths.first();
    for (const QString &p : targetPaths) {
        if (ExifParser::isPhotoExifFormat(p)) {
            repPath = p;
            break;
        }
    }

    FramelessDialog dlg(this);
    dlg.setWindowTitle(tr("Set Photo Location"));
    dlg.setMinimumWidth(540);
    QVBoxLayout *lay = dlg.contentLayout();
    lay->setContentsMargins(6, 4, 6, 6);
    lay->setSpacing(10);

    auto *lblScope = new QLabel(
        usingChecked
            ? tr("Applying location to %1 selected photo(s). Original capture dates and other metadata are preserved.").arg(targetPaths.size())
            : tr("Applying location to %1 visible photo(s) in this view. Original capture dates and other metadata are preserved.").arg(targetPaths.size()),
        &dlg);
    lblScope->setWordWrap(true);
    lblScope->setContentsMargins(0, 2, 0, 2);
    lay->addWidget(lblScope);

    // 1. Automatic Gemini AI recognition (photo-by-photo for groups, direct for single photo) + Google Lens
    const bool isMultiPhoto = (targetPaths.size() > 1);
    bool startBatchPhotoScan = false;

    auto *lensRow = new QHBoxLayout();
    lensRow->setSpacing(8);

    auto *btnGemini = new QPushButton(
        isMultiPhoto ? tr("Identify Photo by Photo with Gemini AI") : tr("Identify with Gemini AI"),
        &dlg);
    btnGemini->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Sparkles, QColor("#ffffff"), 15));
    btnGemini->setIconSize(QSize(15, 15));
    btnGemini->setMinimumHeight(32);
    btnGemini->setCursor(Qt::PointingHandCursor);
    btnGemini->setToolTip(
        isMultiPhoto
            ? tr("Analyzes each of the %1 photos individually via Google Gemini AI, saves recognized places, and opens unrecognized photos at the end suggesting the cities found. Right-click to change saved API key.")
                  .arg(targetPaths.size())
            : tr("Automatically recognizes city and landmark in \"%1\" via Google Gemini AI (requires your free personal API key). Right-click to change saved API key.")
                  .arg(QFileInfo(repPath).fileName()));
    btnGemini->setStyleSheet(QStringLiteral(
        "QPushButton { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #0ea5e9, stop:1 #2563eb); "
        "color: #ffffff; border: 1px solid rgba(125, 211, 252, 0.45); border-radius: 8px; "
        "padding: 5px 12px; font-weight: 700; font-size: 12px; }"
        "QPushButton:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #38bdf8, stop:1 #3b82f6); }"
        "QPushButton:disabled { background: rgba(148, 163, 184, 0.20); color: rgba(148, 163, 184, 0.75); border-color: rgba(148, 163, 184, 0.25); }"));
    btnGemini->setContextMenuPolicy(Qt::CustomContextMenu);

    auto *btnLens = new QPushButton(tr("Search Place with Google Lens"), &dlg);
    btnLens->setMinimumHeight(32);
    btnLens->setCursor(Qt::PointingHandCursor);
    btnLens->setToolTip(tr("Copies a fast preview of \"%1\" to clipboard and opens Google Lens (press Ctrl+V there).").arg(QFileInfo(repPath).fileName()));

    lensRow->addWidget(btnGemini);
    lensRow->addWidget(btnLens);
    lensRow->addStretch(1);
    lay->addLayout(lensRow);

    auto *lblLensHint = new QLabel(
        isMultiPhoto
            ? tr("Photos taken in different places? Click \"Identify Photo by Photo with Gemini AI\" to tag each photo individually — unrecognized ones will open at the end with suggested cities.")
            : tr("Don't remember the place? Identify \"%1\" automatically with Gemini AI or via Google Lens, or type the city below.")
                  .arg(QFileInfo(repPath).fileName()),
        &dlg);
    lblLensHint->setObjectName(QStringLiteral("StudioHintLabel"));
    lblLensHint->setWordWrap(true);
    lblLensHint->setContentsMargins(0, 1, 0, 1);
    lay->addWidget(lblLensHint);

    connect(btnGemini, &QWidget::customContextMenuRequested, &dlg, [&dlg, btnGemini, lblLensHint](const QPoint &pos) {
        QMenu menu(&dlg);
        QAction *actKey = menu.addAction(tr("Configure Gemini API Key..."));
        connect(actKey, &QAction::triggered, &dlg, [&dlg, lblLensHint]() {
            if (GeminiApiKeyDialog::promptApiKey(&dlg)) {
                lblLensHint->setText(tr("✓ Gemini API key saved."));
            }
        });
        menu.exec(btnGemini->mapToGlobal(pos));
    });

    connect(btnLens, &QPushButton::clicked, &dlg, [repPath, lblLensHint]() {
        QImageReader reader(repPath);
        reader.setAutoTransform(true);
        QImage preview = reader.read();
        if (!preview.isNull()) {
            if (preview.width() > 1600 || preview.height() > 1600) {
                preview = preview.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            if (QClipboard *cb = QGuiApplication::clipboard()) {
                cb->setImage(preview);
            }
        }
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.google.com/?olud")));
        lblLensHint->setText(tr("Image copied! Press Ctrl+V in Google Lens to identify the place, then enter the city below."));
    });

    // 2. Offline city search via GeoLocator
    auto *cityHdrRow = new QHBoxLayout();
    cityHdrRow->addWidget(new QLabel(tr("City / Place:"), &dlg), 1);
    auto *btnDlGeo = new QPushButton(tr("Download Cities DB (~3 MB)"), &dlg);
    btnDlGeo->setMinimumHeight(30);
    btnDlGeo->setCursor(Qt::PointingHandCursor);
    btnDlGeo->setVisible(!GeoLocator::instance().isDatabaseAvailable());
    cityHdrRow->addWidget(btnDlGeo);
    lay->addLayout(cityHdrRow);

    auto *editCity = new QLineEdit(&dlg);
    editCity->setMinimumHeight(32);
    editCity->setPlaceholderText(tr("Type a city name (e.g. Ampezzo, Trieste)..."));
    editCity->setClearButtonEnabled(true);
    lay->addWidget(editCity);

    auto *resultsList = new QListWidget(&dlg);
    resultsList->setMinimumHeight(120);
    resultsList->setMaximumHeight(170);
    resultsList->setVisible(false);
    lay->addWidget(resultsList);

    auto *lblGpsState = new QLabel(tr("Pick a city from the list to also write exact GPS coordinates."), &dlg);
    lblGpsState->setObjectName(QStringLiteral("StudioHintLabel"));
    lblGpsState->setWordWrap(true);
    lblGpsState->setContentsMargins(0, 1, 0, 1);
    lay->addWidget(lblGpsState);

    lay->addWidget(new QLabel(tr("Specific place / landmark (optional):"), &dlg));
    auto *editLandmark = new QLineEdit(&dlg);
    editLandmark->setMinimumHeight(32);
    editLandmark->setPlaceholderText(tr("e.g. Lago di Sauris, Piazza Unità"));
    editLandmark->setClearButtonEnabled(true);
    lay->addWidget(editLandmark);

    bool hasSelectedGps = false;
    double selectedLat = 0.0;
    double selectedLon = 0.0;
    QString selectedCity;
    QString selectedCountry;
    QVector<GeoLocator::CityMatch> currentMatches;
    const QString preferredCountry = QLocale::system().name().section(QLatin1Char('_'), 1, 1).toUpper();

    auto runCitySearch = [editCity, resultsList, &currentMatches, preferredCountry]() {
        const QString q = editCity->text().trimmed();
        resultsList->clear();
        currentMatches.clear();
        if (q.size() < 2 || !GeoLocator::instance().isDatabaseAvailable()) {
            resultsList->setVisible(false);
            return;
        }
        currentMatches = GeoLocator::instance().searchCities(q, 10, preferredCountry);
        for (const auto &m : currentMatches) {
            resultsList->addItem(m.displayName());
        }
        resultsList->setVisible(!currentMatches.isEmpty());
    };

    connect(btnDlGeo, &QPushButton::clicked, &dlg, [&dlg, btnDlGeo, lblGpsState, runCitySearch]() {
        btnDlGeo->setEnabled(false);
        GeoLocator::instance().downloadOrUpdateDatabaseAsync(
            &dlg,
            [lblGpsState](int, const QString &status) {
                lblGpsState->setText(status);
            },
            [btnDlGeo, lblGpsState, runCitySearch](bool ok, const QString &msg) {
                btnDlGeo->setEnabled(true);
                btnDlGeo->setVisible(!ok);
                lblGpsState->setText(msg);
                if (ok) runCitySearch();
            });
    });

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *btnCancel = new QPushButton(tr("Cancel"), &dlg);
    btnCancel->setMinimumHeight(32);
    auto *btnApply = new QPushButton(tr("Apply to %1 Photo(s)").arg(targetPaths.size()), &dlg);
    btnApply->setMinimumHeight(32);
    btnApply->setObjectName(QStringLiteral("StudioSuccessBtn"));
    btnApply->setEnabled(false);
    btnRow->addWidget(btnCancel);
    btnRow->addWidget(btnApply);
    lay->addLayout(btnRow);

    connect(btnGemini, &QPushButton::clicked, &dlg,
            [&dlg, isMultiPhoto, &startBatchPhotoScan, repPath, btnGemini, lblLensHint, lblGpsState, editCity, editLandmark, resultsList, btnApply,
             &hasSelectedGps, &selectedLat, &selectedLon, &selectedCity, &selectedCountry]() {
        if (!GeminiLocationService::instance().hasApiKey()) {
            if (!GeminiApiKeyDialog::promptApiKey(&dlg)) {
                return;
            }
        }

        if (isMultiPhoto) {
            startBatchPhotoScan = true;
            dlg.reject();
            return;
        }

        btnGemini->setEnabled(false);
        lblLensHint->setText(tr("⏳ Analyzing \"%1\" with Gemini AI...").arg(QFileInfo(repPath).fileName()));

        GeminiLocationService::instance().identifyLocationFromFileAsync(
            &dlg, repPath,
            [&dlg, btnGemini, lblLensHint, lblGpsState, editCity, editLandmark, resultsList, btnApply,
             &hasSelectedGps, &selectedLat, &selectedLon, &selectedCity, &selectedCountry]
            (const GeminiLocationService::LocationResult &res) {
                btnGemini->setEnabled(true);
                if (!res.ok) {
                    if (res.authError) {
                        GeminiLocationService::instance().setApiKey(QString());
                        FramelessDialog::showMessage(
                            &dlg,
                            tr("Invalid Gemini API Key"),
                            tr("Google Gemini rejected the API key:\n\n%1\n\nPlease enter a valid personal key.")
                                .arg(res.errorMessage),
                            FramelessDialog::MessageSeverity::Warning);
                    }
                    lblLensHint->setText(QStringLiteral("⚠ ") + res.errorMessage);
                    dlg.adjustSize();
                    return;
                }

                selectedCity = res.city;
                selectedCountry = res.countryCode;

                editCity->blockSignals(true);
                editCity->setText(res.displayCity());
                editCity->blockSignals(false);
                resultsList->setVisible(false);

                if (!res.landmark.isEmpty()) {
                    editLandmark->setText(res.landmark);
                }

                if (res.hasGps) {
                    hasSelectedGps = true;
                    selectedLat = res.latitude;
                    selectedLon = res.longitude;
                    const QString placeLabel = !res.displayCity().isEmpty() ? res.displayCity() : res.landmark;
                    lblGpsState->setText(tr("GPS ready: %1 (%2, %3)")
                        .arg(placeLabel)
                        .arg(selectedLat, 0, 'f', 4)
                        .arg(selectedLon, 0, 'f', 4));
                } else {
                    hasSelectedGps = false;
                    lblGpsState->setText(
                        GeoLocator::instance().isDatabaseAvailable()
                            ? tr("Pick a city from the list to also write exact GPS coordinates.")
                            : tr("City identified. Download Cities DB (~3 MB) to also write GPS coordinates."));
                }

                const QString summary = (!res.displayCity().isEmpty() && !res.landmark.isEmpty())
                    ? QStringLiteral("%1 — %2").arg(res.displayCity(), res.landmark)
                    : (!res.displayCity().isEmpty() ? res.displayCity() : res.landmark);
                lblLensHint->setText(tr("✓ Gemini AI identified: %1").arg(summary));

                btnApply->setEnabled(!selectedCity.isEmpty() || !editLandmark->text().trimmed().isEmpty());
                dlg.adjustSize();
            });
    });

    connect(editCity, &QLineEdit::textChanged, &dlg,
            [&hasSelectedGps, &selectedCity, &selectedCountry, lblGpsState, btnApply, editCity, editLandmark, runCitySearch]() {
        hasSelectedGps = false;
        selectedCity = editCity->text().trimmed();
        selectedCountry.clear();
        lblGpsState->setText(tr("Pick a city from the list to also write exact GPS coordinates."));
        btnApply->setEnabled(!selectedCity.isEmpty() || !editLandmark->text().trimmed().isEmpty());
        runCitySearch();
    });

    connect(editLandmark, &QLineEdit::textChanged, &dlg, [btnApply, editCity, editLandmark]() {
        btnApply->setEnabled(!editCity->text().trimmed().isEmpty() || !editLandmark->text().trimmed().isEmpty());
    });

    connect(resultsList, &QListWidget::itemClicked, &dlg,
            [resultsList, editCity, lblGpsState, btnApply, &currentMatches, &hasSelectedGps, &selectedLat, &selectedLon, &selectedCity, &selectedCountry](QListWidgetItem *item) {
        const int rowIdx = resultsList->row(item);
        if (rowIdx < 0 || rowIdx >= currentMatches.size()) return;
        const GeoLocator::CityMatch &m = currentMatches.at(rowIdx);
        hasSelectedGps = true;
        selectedLat = m.latitude;
        selectedLon = m.longitude;
        selectedCity = m.name;
        selectedCountry = m.countryCode;

        editCity->blockSignals(true);
        editCity->setText(m.displayName());
        editCity->blockSignals(false);
        resultsList->setVisible(false);
        lblGpsState->setText(tr("GPS ready: %1 (%2, %3)")
            .arg(m.displayName())
            .arg(selectedLat, 0, 'f', 4)
            .arg(selectedLon, 0, 'f', 4));
        btnApply->setEnabled(true);
    });

    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnApply, &QPushButton::clicked, &dlg, &QDialog::accept);

    dlg.adjustSize();
    editCity->setFocus();
    const int dlgCode = dlg.exec();
    if (startBatchPhotoScan) {
        runPhotoByPhotoGeminiScan(targetPaths);
        return;
    }
    if (dlgCode != QDialog::Accepted) return;

    const QString finalCity = selectedCity.isEmpty() ? editCity->text().trimmed() : selectedCity;
    const QString finalCountry = selectedCountry;
    const QString finalLandmark = editLandmark->text().trimmed();
    if (finalCity.isEmpty() && finalLandmark.isEmpty()) return;

    applyLocationToPhotos(targetPaths, finalCity, finalCountry, finalLandmark, hasSelectedGps, selectedLat, selectedLon);
}

void FolderOrganizeWizard::runPhotoByPhotoGeminiScan(const QStringList &targetPaths)
{
    if (targetPaths.isEmpty()) return;

    QStringList exifPaths;
    exifPaths.reserve(targetPaths.size());
    for (const QString &p : targetPaths) {
        if (ExifParser::isPhotoExifFormat(p)) {
            exifPaths.append(p);
        }
    }

    if (exifPaths.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Unsupported Photo Format"),
            tr("Lossless EXIF/XMP location tagging is supported for JPEG and WebP photos."),
            FramelessDialog::MessageSeverity::Warning);
        return;
    }

    if (!GeminiLocationService::instance().hasApiKey()) {
        if (!GeminiApiKeyDialog::promptApiKey(this)) {
            return;
        }
    }

    // Modal progress dialog for chunked photo-by-photo Gemini AI scan
    FramelessDialog progDlg(this);
    progDlg.setWindowTitle(tr("Gemini AI — Photo-by-Photo Recognition"));
    progDlg.setResizable(false);
    progDlg.setMinimumWidth(480);

    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString subCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString barBg = isDark ? QStringLiteral("#1e2430") : QStringLiteral("#e2e8f0");
    const QString borderCol = isDark ? QStringLiteral("rgba(255, 255, 255, 0.14)")
                                     : QStringLiteral("rgba(15, 23, 42, 0.14)");
    const QString btnBg = isDark ? QStringLiteral("#253041") : QStringLiteral("#ffffff");

    QVBoxLayout *pLay = progDlg.contentLayout();
    pLay->setContentsMargins(10, 6, 10, 8);
    pLay->setSpacing(10);

    auto *lblProgressTitle = new QLabel(
        tr("Analyzing photo %1 of %2 individually with Gemini AI...").arg(0).arg(exifPaths.size()),
        &progDlg);
    lblProgressTitle->setWordWrap(true);
    lblProgressTitle->setStyleSheet(QStringLiteral("background: transparent; color: %1; font-size: 13px; font-weight: 600;").arg(textCol));
    pLay->addWidget(lblProgressTitle);

    auto *bar = new QProgressBar(&progDlg);
    bar->setRange(0, exifPaths.size());
    bar->setValue(0);
    bar->setTextVisible(false);
    bar->setFixedHeight(12);
    bar->setStyleSheet(QStringLiteral(
        "QProgressBar { background-color: %1; border: 1px solid %2; border-radius: 6px; }"
        "QProgressBar::chunk { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #0ea5e9, stop:1 #2563eb); border-radius: 5px; }")
        .arg(barBg, borderCol));
    pLay->addWidget(bar);

    auto *lblStats = new QLabel(
        tr("Recognized: %1  •  Unrecognized: %2").arg(0).arg(0),
        &progDlg);
    lblStats->setWordWrap(true);
    lblStats->setStyleSheet(QStringLiteral("background: transparent; color: %1; font-size: 12px;").arg(subCol));
    pLay->addWidget(lblStats);

    auto *pBtnRow = new QHBoxLayout();
    pBtnRow->addStretch(1);
    auto *btnStop = new QPushButton(tr("Stop"), &progDlg);
    btnStop->setMinimumHeight(32);
    btnStop->setMinimumWidth(96);
    btnStop->setCursor(Qt::PointingHandCursor);
    btnStop->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 5px 14px; font-size: 12px; font-weight: 600; }")
        .arg(btnBg, textCol, borderCol));
    pBtnRow->addWidget(btnStop);
    pLay->addLayout(pBtnRow);

    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    bool scanCompletedCallbackFired = false;
    bool scanWasCancelled = false;
    bool scanAuthError = false;
    QString scanFatalError;
    QVector<GeminiLocationService::BatchPhotoResult> batchResults;

    connect(btnStop, &QPushButton::clicked, &progDlg, [cancelFlag, btnStop, lblProgressTitle]() {
        cancelFlag->store(true);
        btnStop->setEnabled(false);
        lblProgressTitle->setText(tr("Stopping after current request..."));
    });
    connect(&progDlg, &QDialog::rejected, &progDlg, [cancelFlag]() {
        cancelFlag->store(true);
    });

    GeminiLocationService::instance().identifyLocationsBatchAsync(
        &progDlg,
        exifPaths,
        cancelFlag,
        [bar, lblProgressTitle, lblStats](int processed, int total, int recognizedSoFar) {
            bar->setValue(processed);
            lblProgressTitle->setText(
                tr("Analyzing photo %1 of %2 individually with Gemini AI...").arg(processed).arg(total));
            lblStats->setText(
                tr("Recognized: %1  •  Unrecognized: %2").arg(recognizedSoFar).arg(qMax(0, processed - recognizedSoFar)));
        },
        [&progDlg, &scanCompletedCallbackFired, &scanWasCancelled, &scanAuthError, &scanFatalError, &batchResults]
        (const QVector<GeminiLocationService::BatchPhotoResult> &results,
         bool cancelled,
         bool authError,
         const QString &fatalError) {
            scanCompletedCallbackFired = true;
            scanWasCancelled = cancelled;
            scanAuthError = authError;
            scanFatalError = fatalError;
            batchResults = results;
            progDlg.accept();
        });

    progDlg.adjustSize();
    progDlg.exec();
    cancelFlag->store(true);

    if (!scanCompletedCallbackFired) {
        setWizardStatus(false, tr("Gemini AI recognition stopped."));
        return;
    }

    if (scanAuthError) {
        GeminiLocationService::instance().setApiKey(QString());
        FramelessDialog::showMessage(
            this,
            tr("Invalid Gemini API Key"),
            tr("Google Gemini rejected the API key:\n\n%1\n\nPlease enter a valid personal key.")
                .arg(scanFatalError),
            FramelessDialog::MessageSeverity::Warning);
        return;
    }

    if (!scanFatalError.isEmpty() && batchResults.isEmpty()) {
        FramelessDialog::showMessage(
            this,
            tr("Gemini AI Error"),
            scanFatalError,
            FramelessDialog::MessageSeverity::Warning);
        return;
    }

    if (scanWasCancelled && batchResults.isEmpty()) {
        setWizardStatus(false, tr("Gemini AI recognition stopped."));
        return;
    }

    // Write each recognized photo's individual location + exact landmark + GPS losslessly,
    // while collecting city-only suggestions (without exact landmarks) for unrecognized photos.
    int recognizedSaved = 0;
    QStringList unrecognizedPaths;
    QHash<QString, SuggestedCityInfo> cityBucketMap;

    struct SavedRecordPatch {
        QString displayLocation;
        bool hasGps = false;
        double lat = 0.0;
        double lon = 0.0;
    };
    QHash<QString, SavedRecordPatch> savedPatches;
    QSet<QString> analyzedSet;

    for (const auto &item : batchResults) {
        analyzedSet.insert(item.filePath);
        const GeminiLocationService::LocationResult &r = item.result;
        if (!r.ok) {
            unrecognizedPaths.append(item.filePath);
            continue;
        }

        const ExifData cur = ExifParser::parseFile(item.filePath);
        PhotoMetadataUpdate meta;
        QDateTime origDt;
        if (!cur.dateTimeOriginal.isEmpty()) {
            origDt = QDateTime::fromString(cur.dateTimeOriginal.left(19), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
            if (!origDt.isValid()) {
                origDt = QDateTime::fromString(cur.dateTimeOriginal.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            }
        }
        if (!origDt.isValid()) {
            origDt = ExifParser::oldestFileTimestamp(item.filePath);
        }
        meta.dateTimeOriginal = origDt;
        meta.description = cur.description;
        meta.author = cur.author;
        meta.city = r.city.isEmpty() ? cur.city : r.city;
        meta.country = r.countryCode.isEmpty() ? cur.country : r.countryCode;
        meta.location = r.landmark.isEmpty() ? cur.location : r.landmark;

        if (r.hasGps) {
            meta.hasGps = true;
            meta.latitude = r.latitude;
            meta.longitude = r.longitude;
        } else if (cur.gps.hasGps) {
            meta.hasGps = true;
            meta.latitude = cur.gps.latitude;
            meta.longitude = cur.gps.longitude;
        }

        if (ExifParser::writeMetadataLossless(item.filePath, meta)) {
            ++recognizedSaved;
            QString effectiveLoc;
            const QString c = meta.city.trimmed();
            const QString cc = meta.country.trimmed();
            if (!c.isEmpty()) {
                effectiveLoc = (!cc.isEmpty() && cc.size() <= 3)
                    ? QStringLiteral("%1 (%2)").arg(c, cc.toUpper())
                    : c;
            } else if (!meta.location.trimmed().isEmpty()) {
                effectiveLoc = meta.location.trimmed();
            }
            if (meta.hasGps && !effectiveLoc.isEmpty()) {
                GeoLocator::instance().setCachedLocation(meta.latitude, meta.longitude, effectiveLoc);
            }
            savedPatches.insert(item.filePath, {effectiveLoc, r.hasGps, r.latitude, r.longitude});
        } else {
            unrecognizedPaths.append(item.filePath);
        }

        // Collect city-only suggestion (municipality + country + municipality-center GPS, NEVER landmark)
        if (!r.city.trimmed().isEmpty()) {
            const QString bucketKey = r.city.trimmed().toLower() + QLatin1Char('|') + r.countryCode.trimmed().toUpper();
            SuggestedCityInfo &info = cityBucketMap[bucketKey];
            if (info.city.isEmpty()) {
                info.city = r.city.trimmed();
                info.countryCode = r.countryCode.trimmed().toUpper();
            }
            if (!info.hasGps && r.hasCityGps) {
                info.hasGps = true;
                info.latitude = r.cityLatitude;
                info.longitude = r.cityLongitude;
            }
            ++info.photoCount;
        }
    }

    // If the user clicked Stop mid-scan after some chunks succeeded, include remaining unanalyzed files
    if (scanWasCancelled) {
        for (const QString &p : exifPaths) {
            if (!analyzedSet.contains(p)) {
                unrecognizedPaths.append(p);
            }
        }
    }

    if (!savedPatches.isEmpty()) {
        for (WizardFileRecord &rec : m_categoryRecords) {
            auto it = savedPatches.constFind(rec.path);
            if (it == savedPatches.constEnd()) continue;
            if (!it->displayLocation.isEmpty()) {
                rec.location = it->displayLocation;
            }
            if (it->hasGps) {
                rec.hasGps = true;
                rec.gpsLat = it->lat;
                rec.gpsLon = it->lon;
            }
        }
        rebuildPhotoEvents();
        populatePlanGallery(m_activePlan);
    }

    if (unrecognizedPaths.isEmpty()) {
        setWizardStatus(false, tr("Gemini AI recognized and updated location on all %1 photo(s).").arg(recognizedSaved));
        FramelessDialog::showMessage(
            this,
            tr("Recognition Complete"),
            tr("Gemini AI identified and saved the location for all %1 photo(s).").arg(recognizedSaved),
            FramelessDialog::MessageSeverity::Info);
        return;
    }

    QVector<SuggestedCityInfo> suggestedCities;
    suggestedCities.reserve(cityBucketMap.size());
    for (auto it = cityBucketMap.cbegin(); it != cityBucketMap.cend(); ++it) {
        suggestedCities.append(it.value());
    }
    std::sort(suggestedCities.begin(), suggestedCities.end(),
              [](const SuggestedCityInfo &a, const SuggestedCityInfo &b) {
                  if (a.photoCount != b.photoCount) return a.photoCount > b.photoCount;
                  return a.city.localeAwareCompare(b.city) < 0;
              });

    setWizardStatus(
        false,
        tr("Gemini AI tagged %1 photo(s); %2 photo(s) remaining for review.")
            .arg(recognizedSaved)
            .arg(unrecognizedPaths.size()));

    openUnrecognizedPhotosLocationDialog(unrecognizedPaths, recognizedSaved, suggestedCities);
}

void FolderOrganizeWizard::openUnrecognizedPhotosLocationDialog(
    const QStringList &unrecognizedPaths,
    int recognizedCount,
    const QVector<SuggestedCityInfo> &suggestedCities)
{
    if (unrecognizedPaths.isEmpty()) return;

    constexpr int kRoleFilePath = Qt::UserRole;
    constexpr int kRoleChecked  = Qt::UserRole + 1;
    constexpr int kRoleBasePix  = Qt::UserRole + 2;

    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString hintCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString cardBg = isDark ? QStringLiteral("#141820") : QStringLiteral("#ffffff");
    const QString borderCol = isDark ? QStringLiteral("rgba(255, 255, 255, 0.14)")
                                     : QStringLiteral("rgba(15, 23, 42, 0.15)");
    const QString secBtnBg = isDark ? QStringLiteral("#253041") : QStringLiteral("#ffffff");
    const QString secBtnHover = isDark ? QStringLiteral("#303e54") : QStringLiteral("#f1f5f9");

    // Pre-cache any thumbnails already loaded in the gallery so the dialog opens instantaneously
    QHash<QString, QPixmap> cachedThumbs;
    for (const auto &sec : m_groupSections) {
        if (!sec.list) continue;
        for (int i = 0; i < sec.list->count(); ++i) {
            if (QListWidgetItem *it = sec.list->item(i)) {
                const QString p = it->data(WizardGalleryDelegate::kRolePath).toString();
                if (!p.isEmpty() && !cachedThumbs.contains(p)) {
                    const QPixmap pm = it->data(WizardGalleryDelegate::kRoleThumb).value<QPixmap>();
                    if (!pm.isNull()) cachedThumbs.insert(p, pm);
                }
            }
        }
    }

    auto renderSelectableThumbIcon = [isDark](const QPixmap &baseThumb, bool checked) -> QIcon {
        constexpr int kW = 112;
        constexpr int kH = 84;
        QPixmap canvas(kW, kH);
        canvas.fill(Qt::transparent);

        QPainter p(&canvas);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRectF box(2.0, 2.0, kW - 4.0, kH - 4.0);
        QPainterPath clip;
        clip.addRoundedRect(box, 8.0, 8.0);
        p.fillPath(clip, isDark ? QColor("#1b2029") : QColor("#e2e8f0"));

        if (!baseThumb.isNull()) {
            const QPixmap scaled = baseThumb.scaled(kW - 4, kH - 4, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
            const int sx = qMax(0, (scaled.width() - (kW - 4)) / 2);
            const int sy = qMax(0, (scaled.height() - (kH - 4)) / 2);
            p.save();
            p.setClipPath(clip);
            p.drawPixmap(2, 2, scaled, sx, sy, kW - 4, kH - 4);
            p.restore();
        }

        // Border highlight when checked
        p.setPen(QPen(checked ? QColor("#0ea5e9")
                              : (isDark ? QColor(255, 255, 255, 42) : QColor(15, 23, 42, 38)),
                      checked ? 2.2 : 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(box, 8.0, 8.0);

        // Top-left selection badge
        const QRectF badge(7.0, 7.0, 20.0, 20.0);
        p.setPen(QPen(checked ? QColor("#38bdf8") : QColor(255, 255, 255, 190), 1.4));
        p.setBrush(checked ? QColor("#0284c7") : QColor(15, 23, 42, 130));
        p.drawRoundedRect(badge, 6.0, 6.0);

        if (checked) {
            QPainterPath chk;
            chk.moveTo(badge.left() + 5.0, badge.center().y() + 0.5);
            chk.lineTo(badge.left() + 8.6, badge.bottom() - 5.2);
            chk.lineTo(badge.right() - 4.6, badge.top() + 5.6);
            p.setPen(QPen(Qt::white, 2.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(chk);
        }

        // Top-right enlarge/zoom badge (single-click or double-click card to open enlarged preview)
        const QRectF zoomBadge(kW - 27.0, 7.0, 20.0, 20.0);
        p.setPen(QPen(QColor(255, 255, 255, 175), 1.2));
        p.setBrush(QColor(15, 23, 42, 145));
        p.drawRoundedRect(zoomBadge, 6.0, 6.0);
        p.setPen(QPen(Qt::white, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QRectF(zoomBadge.left() + 4.5, zoomBadge.top() + 4.5, 7.5, 7.5));
        p.drawLine(QPointF(zoomBadge.left() + 11.0, zoomBadge.top() + 11.0),
                   QPointF(zoomBadge.right() - 4.5, zoomBadge.bottom() - 4.5));

        p.end();
        return QIcon(canvas);
    };

    FramelessDialog dlg(this);
    dlg.setWindowTitle(tr("Unrecognized Photos (%1)").arg(unrecognizedPaths.size()));
    dlg.setMinimumSize(620, 590);
    dlg.resize(660, 640);

    QVBoxLayout *lay = dlg.contentLayout();
    lay->setContentsMargins(8, 4, 8, 6);
    lay->setSpacing(8);

    auto *lblSummary = new QLabel(
        recognizedCount > 0
            ? tr("✓ Gemini AI automatically tagged %1 photo(s). The %2 photo(s) below could not be recognized visually — choose which ones to assign a city to:")
                  .arg(recognizedCount)
                  .arg(unrecognizedPaths.size())
            : tr("Gemini AI could not visually recognize a place in these %1 photo(s). Select the photos below and choose a city:")
                  .arg(unrecognizedPaths.size()),
        &dlg);
    lblSummary->setWordWrap(true);
    lblSummary->setContentsMargins(0, 2, 0, 2);
    lay->addWidget(lblSummary);

    // Selection toolbar above thumbnail gallery
    auto *selRow = new QHBoxLayout();
    selRow->setSpacing(8);
    auto *lblSelCount = new QLabel(&dlg);
    lblSelCount->setObjectName(QStringLiteral("StudioHintLabel"));
    selRow->addWidget(lblSelCount, 1);

    auto *btnSelAll = new QPushButton(tr("Select All"), &dlg);
    btnSelAll->setMinimumHeight(28);
    btnSelAll->setCursor(Qt::PointingHandCursor);
    auto *btnSelNone = new QPushButton(tr("Deselect All"), &dlg);
    btnSelNone->setMinimumHeight(28);
    btnSelNone->setCursor(Qt::PointingHandCursor);
    selRow->addWidget(btnSelAll);
    selRow->addWidget(btnSelNone);
    lay->addLayout(selRow);

    // Visual thumbnail grid of unrecognized photos
    auto *thumbGrid = new QListWidget(&dlg);
    thumbGrid->setViewMode(QListView::IconMode);
    thumbGrid->setResizeMode(QListView::Adjust);
    thumbGrid->setMovement(QListView::Static);
    thumbGrid->setWrapping(true);
    thumbGrid->setWordWrap(false);
    thumbGrid->setUniformItemSizes(true);
    thumbGrid->setSelectionMode(QAbstractItemView::NoSelection);
    thumbGrid->setIconSize(QSize(112, 84));
    thumbGrid->setGridSize(QSize(132, 114));
    thumbGrid->setSpacing(6);
    thumbGrid->setMinimumHeight(135);
    thumbGrid->setContextMenuPolicy(Qt::CustomContextMenu);
    thumbGrid->setStyleSheet(QStringLiteral(
        "QListWidget { background-color: %1; color: %2; border: 1px solid %3; border-radius: 10px; padding: 6px; font-size: 11px; outline: none; }"
        "QListWidget::item { padding: 2px; border-radius: 8px; }"
        "QListWidget::item:hover { background-color: %4; }")
        .arg(cardBg, textCol, borderCol,
             isDark ? QStringLiteral("rgba(255, 255, 255, 0.06)") : QStringLiteral("rgba(15, 23, 42, 0.06)")));

    // When 0 or 1 city was found, pre-select all thumbnails for 1-click completion;
    // when 2+ different cities were found in the same section, start unchecked so the user picks per city.
    const bool checkInitially = (suggestedCities.size() <= 1);
    const QFontMetrics itemFm(thumbGrid->font());

    for (const QString &p : unrecognizedPaths) {
        QPixmap basePix = cachedThumbs.value(p);
        if (basePix.isNull()) {
            QImageReader reader(p);
            reader.setAutoTransform(true);
            const QSize sz = reader.size();
            if (sz.isValid() && (sz.width() > 224 || sz.height() > 168)) {
                reader.setScaledSize(sz.scaled(224, 168, Qt::KeepAspectRatio));
            }
            const QImage img = reader.read();
            if (!img.isNull()) basePix = QPixmap::fromImage(img);
        }

        const QString fname = QFileInfo(p).fileName();
        auto *it = new QListWidgetItem(
            renderSelectableThumbIcon(basePix, checkInitially),
            itemFm.elidedText(fname, Qt::ElideMiddle, 118),
            thumbGrid);
        it->setData(kRoleFilePath, p);
        it->setData(kRoleChecked, checkInitially);
        it->setData(kRoleBasePix, basePix);
        it->setToolTip(tr("%1\nClick to select/deselect • Double-click (or top-right 🔍) to enlarge • Right-click for Google Lens").arg(fname));
    }
    lay->addWidget(thumbGrid, 1);

    // Suggested cities found during the scan (and any cities manually applied in this session; city-only, NEVER landmarks)
    QVector<SuggestedCityInfo> dynamicCities = suggestedCities;
    QVector<QPushButton *> cityChipButtons;

    auto *chipsSection = new QWidget(&dlg);
    chipsSection->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *chipsSectionLay = new QVBoxLayout(chipsSection);
    chipsSectionLay->setContentsMargins(0, 0, 0, 0);
    chipsSectionLay->setSpacing(6);

    auto *lblSug = new QLabel(
        tr("Suggested cities (city only, without exact place — assign different cities to different photos):"),
        chipsSection);
    lblSug->setWordWrap(true);
    lblSug->setContentsMargins(0, 2, 0, 0);
    chipsSectionLay->addWidget(lblSug);

    auto *chipsGrid = new QGridLayout();
    chipsGrid->setContentsMargins(0, 0, 0, 0);
    chipsGrid->setHorizontalSpacing(8);
    chipsGrid->setVerticalSpacing(6);
    chipsSectionLay->addLayout(chipsGrid);
    chipsSection->setVisible(!dynamicCities.isEmpty());
    lay->addWidget(chipsSection);

    // Manual / offline city search box via GeoLocator (city-only, no exact landmark field)
    auto *cityHdrRow = new QHBoxLayout();
    cityHdrRow->addWidget(new QLabel(tr("City / Municipality:"), &dlg), 1);
    auto *btnDlGeo = new QPushButton(tr("Download Cities DB (~3 MB)"), &dlg);
    btnDlGeo->setMinimumHeight(28);
    btnDlGeo->setCursor(Qt::PointingHandCursor);
    btnDlGeo->setVisible(!GeoLocator::instance().isDatabaseAvailable());
    cityHdrRow->addWidget(btnDlGeo);
    lay->addLayout(cityHdrRow);

    auto *editCity = new QLineEdit(&dlg);
    editCity->setMinimumHeight(32);
    editCity->setPlaceholderText(tr("Type or pick a city (e.g. Ampezzo, Trieste)..."));
    editCity->setClearButtonEnabled(true);
    lay->addWidget(editCity);

    auto *resultsList = new QListWidget(&dlg);
    resultsList->setMinimumHeight(105);
    resultsList->setMaximumHeight(145);
    resultsList->setVisible(false);
    lay->addWidget(resultsList);

    auto *lblGpsState = new QLabel(tr("Pick a suggested city or choose one from the offline list to write city GPS coordinates."), &dlg);
    lblGpsState->setObjectName(QStringLiteral("StudioHintLabel"));
    lblGpsState->setWordWrap(true);
    lblGpsState->setContentsMargins(0, 1, 0, 1);
    lay->addWidget(lblGpsState);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *btnSkip = new QPushButton(tr("Skip / Close"), &dlg);
    btnSkip->setMinimumHeight(32);
    btnSkip->setCursor(Qt::PointingHandCursor);
    auto *btnApply = new QPushButton(tr("Apply City"), &dlg);
    btnApply->setMinimumHeight(32);
    btnApply->setObjectName(QStringLiteral("StudioSuccessBtn"));
    btnApply->setCursor(Qt::PointingHandCursor);
    btnApply->setEnabled(false);
    btnRow->addWidget(btnSkip);
    btnRow->addWidget(btnApply);
    lay->addLayout(btnRow);

    bool hasSelectedGps = false;
    double selectedLat = 0.0;
    double selectedLon = 0.0;
    QString selectedCity;
    QString selectedCountry;
    int activeChipIndex = -1;
    QVector<GeoLocator::CityMatch> currentMatches;
    const QString preferredCountry = QLocale::system().name().section(QLatin1Char('_'), 1, 1).toUpper();

    auto updateChipStyles = [&cityChipButtons, &activeChipIndex, isDark, secBtnBg, secBtnHover, textCol, borderCol]() {
        for (int i = 0; i < cityChipButtons.size(); ++i) {
            QPushButton *b = cityChipButtons[i];
            if (!b) continue;
            if (i == activeChipIndex) {
                b->setStyleSheet(QStringLiteral(
                    "QPushButton { background-color: %1; color: %2; border: 1.5px solid #0ea5e9; border-radius: 8px; padding: 4px 10px; font-weight: 700; font-size: 12px; }")
                    .arg(isDark ? QStringLiteral("rgba(14, 165, 233, 0.22)") : QStringLiteral("rgba(14, 165, 233, 0.14)"),
                         isDark ? QStringLiteral("#7dd3fc") : QStringLiteral("#0369a1")));
            } else {
                b->setStyleSheet(QStringLiteral(
                    "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 4px 10px; font-weight: 600; font-size: 12px; }"
                    "QPushButton:hover { background-color: %4; border-color: #38bdf8; }")
                    .arg(secBtnBg, textCol, borderCol, secBtnHover));
            }
        }
    };

    auto refreshSelectionAndApplyState = [thumbGrid, lblSelCount, btnApply, &selectedCity, editCity]() {
        int checkedCount = 0;
        const int totalCount = thumbGrid->count();
        for (int i = 0; i < totalCount; ++i) {
            if (QListWidgetItem *it = thumbGrid->item(i)) {
                if (it->data(kRoleChecked).toBool()) ++checkedCount;
            }
        }
        lblSelCount->setText(
            totalCount == 0
                ? QString()
                : (checkedCount == 0
                       ? tr("0 of %1 selected — click thumbnails to select").arg(totalCount)
                       : tr("%1 of %2 selected").arg(checkedCount).arg(totalCount)));

        const QString effCity = selectedCity.isEmpty() ? editCity->text().trimmed() : selectedCity;
        btnApply->setText(checkedCount > 0
                              ? tr("Apply City to %1 Photo(s)").arg(checkedCount)
                              : tr("Apply City"));
        btnApply->setEnabled(checkedCount > 0 && !effCity.isEmpty());
    };

    auto selectSuggestedCityIndex = [&](int idx) {
        if (idx < 0 || idx >= dynamicCities.size()) return;
        const SuggestedCityInfo &sc = dynamicCities.at(idx);
        activeChipIndex = idx;
        selectedCity = sc.city;
        selectedCountry = sc.countryCode;
        hasSelectedGps = sc.hasGps;
        selectedLat = sc.latitude;
        selectedLon = sc.longitude;

        editCity->blockSignals(true);
        editCity->setText(sc.displayCity());
        editCity->blockSignals(false);
        resultsList->setVisible(false);

        if (hasSelectedGps) {
            lblGpsState->setText(tr("City GPS ready: %1 (%2, %3)")
                                     .arg(sc.displayCity())
                                     .arg(selectedLat, 0, 'f', 4)
                                     .arg(selectedLon, 0, 'f', 4));
        } else {
            lblGpsState->setText(tr("City selected: %1 (without exact landmark)").arg(sc.displayCity()));
        }
        updateChipStyles();
        refreshSelectionAndApplyState();
    };

    auto rebuildSuggestedCityChips = [&]() {
        while (QLayoutItem *li = chipsGrid->takeAt(0)) {
            if (QWidget *w = li->widget()) delete w;
            delete li;
        }
        cityChipButtons.clear();

        chipsSection->setVisible(!dynamicCities.isEmpty());
        if (dynamicCities.isEmpty()) return;

        constexpr int kMaxChipsPerRow = 3;
        const int maxChips = qMin<int>(dynamicCities.size(), 9);
        for (int i = 0; i < maxChips; ++i) {
            const SuggestedCityInfo &sc = dynamicCities.at(i);
            auto *chip = new QPushButton(
                QStringLiteral("%1 (%2)").arg(sc.displayCity()).arg(sc.photoCount),
                chipsSection);
            chip->setIcon(VectorIcons::createDuotoneUiIcon(
                VectorIcons::UiIcon::MapPin, isDark ? QColor("#38bdf8") : QColor("#0284c7"), 14));
            chip->setIconSize(QSize(14, 14));
            chip->setMinimumHeight(30);
            chip->setCursor(Qt::PointingHandCursor);
            chip->setToolTip(tr("Assign city \"%1\" (%2 photo(s), without exact landmark)")
                                 .arg(sc.displayCity())
                                 .arg(sc.photoCount));
            chipsGrid->addWidget(chip, i / kMaxChipsPerRow, i % kMaxChipsPerRow);
            cityChipButtons.append(chip);
            connect(chip, &QPushButton::clicked, &dlg, [selectSuggestedCityIndex, i]() {
                selectSuggestedCityIndex(i);
            });
        }
        chipsGrid->setColumnStretch(kMaxChipsPerRow, 1);
        updateChipStyles();
    };

    rebuildSuggestedCityChips();

    // Helper: open Google Lens for a specific photo path
    auto openGoogleLensForPhoto = [lblSummary](const QString &photoPath) {
        QImageReader reader(photoPath);
        reader.setAutoTransform(true);
        QImage preview = reader.read();
        if (!preview.isNull()) {
            if (preview.width() > 1600 || preview.height() > 1600) {
                preview = preview.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            if (QClipboard *cb = QGuiApplication::clipboard()) {
                cb->setImage(preview);
            }
        }
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.google.com/?olud")));
        lblSummary->setText(tr("Copied \"%1\" to clipboard! Press Ctrl+V in Google Lens, then choose or type the city below.")
                                .arg(QFileInfo(photoPath).fileName()));
    };

    // Enlarged photo preview lightbox (supports Prev/Next arrows, Space to select/deselect, Google Lens, Esc to close)
    auto openPhotoLightbox = [&](int startRow) {
        if (startRow < 0 || startRow >= thumbGrid->count()) return;

        FramelessDialog previewDlg(&dlg);
        previewDlg.setMinimumSize(620, 500);
        previewDlg.resize(840, 650);

        QVBoxLayout *pLay = previewDlg.contentLayout();
        pLay->setContentsMargins(10, 6, 10, 8);
        pLay->setSpacing(8);

        auto *imgFrame = new QFrame(&previewDlg);
        imgFrame->setStyleSheet(QStringLiteral(
            "QFrame { background-color: %1; border: 1px solid %2; border-radius: 10px; }")
            .arg(isDark ? QStringLiteral("#0d1016") : QStringLiteral("#e8edf5"), borderCol));
        auto *imgLay = new QVBoxLayout(imgFrame);
        imgLay->setContentsMargins(8, 8, 8, 8);

        auto *lblBigImg = new QLabel(imgFrame);
        lblBigImg->setAlignment(Qt::AlignCenter);
        lblBigImg->setMinimumSize(560, 380);
        lblBigImg->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
        imgLay->addWidget(lblBigImg, 1);
        pLay->addWidget(imgFrame, 1);

        auto *lblMeta = new QLabel(&previewDlg);
        lblMeta->setObjectName(QStringLiteral("StudioHintLabel"));
        lblMeta->setAlignment(Qt::AlignCenter);
        lblMeta->setStyleSheet(QStringLiteral("background: transparent; color: %1; font-size: 12px;").arg(hintCol));
        pLay->addWidget(lblMeta);

        auto *navRow = new QHBoxLayout();
        navRow->setSpacing(8);

        auto *btnPrev = new QPushButton(tr("◀ Previous"), &previewDlg);
        btnPrev->setMinimumHeight(32);
        btnPrev->setCursor(Qt::PointingHandCursor);

        auto *btnNext = new QPushButton(tr("Next ▶"), &previewDlg);
        btnNext->setMinimumHeight(32);
        btnNext->setCursor(Qt::PointingHandCursor);

        auto *btnToggleSel = new QPushButton(&previewDlg);
        btnToggleSel->setMinimumHeight(32);
        btnToggleSel->setCursor(Qt::PointingHandCursor);

        auto *btnPreviewLens = new QPushButton(tr("Google Lens"), &previewDlg);
        btnPreviewLens->setMinimumHeight(32);
        btnPreviewLens->setCursor(Qt::PointingHandCursor);

        auto *btnClosePrev = new QPushButton(tr("Close"), &previewDlg);
        btnClosePrev->setMinimumHeight(32);
        btnClosePrev->setCursor(Qt::PointingHandCursor);

        navRow->addWidget(btnPrev);
        navRow->addWidget(btnNext);
        navRow->addStretch(1);
        navRow->addWidget(btnToggleSel);
        navRow->addWidget(btnPreviewLens);
        navRow->addWidget(btnClosePrev);
        pLay->addLayout(navRow);

        int currentRow = startRow;

        auto refreshPreview = [&]() {
            if (currentRow < 0 || currentRow >= thumbGrid->count()) return;
            QListWidgetItem *it = thumbGrid->item(currentRow);
            if (!it) return;

            const QString filePath = it->data(kRoleFilePath).toString();
            const QString fname = QFileInfo(filePath).fileName();
            const bool isChecked = it->data(kRoleChecked).toBool();

            previewDlg.setWindowTitle(
                tr("%1  (%2 / %3)").arg(fname).arg(currentRow + 1).arg(thumbGrid->count()));

            QImageReader reader(filePath);
            reader.setAutoTransform(true);
            const QSize origSz = reader.size();
            const QSize targetBox(780, 490);
            if (origSz.isValid() && (origSz.width() > targetBox.width() || origSz.height() > targetBox.height())) {
                reader.setScaledSize(origSz.scaled(targetBox, Qt::KeepAspectRatio));
            }
            const QImage img = reader.read();
            if (!img.isNull()) {
                QPixmap pm = QPixmap::fromImage(img);
                if (pm.width() > targetBox.width() || pm.height() > targetBox.height()) {
                    pm = pm.scaled(targetBox, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                lblBigImg->setPixmap(pm);
            } else {
                lblBigImg->setText(tr("Unable to load preview"));
            }

            const ExifData exif = ExifParser::parseFile(filePath);
            QString dateStr = exif.dateTimeOriginal.left(19);
            if (dateStr.isEmpty()) {
                const QDateTime dt = ExifParser::oldestFileTimestamp(filePath);
                if (dt.isValid()) dateStr = dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            }
            lblMeta->setText(dateStr.isEmpty()
                                 ? fname
                                 : QStringLiteral("%1  •  %2").arg(fname, dateStr));

            btnPrev->setEnabled(currentRow > 0);
            btnNext->setEnabled(currentRow + 1 < thumbGrid->count());

            if (isChecked) {
                btnToggleSel->setText(tr("✓ Selected"));
                btnToggleSel->setStyleSheet(QStringLiteral(
                    "QPushButton { background-color: #0284c7; color: #ffffff; border: 1px solid #38bdf8; "
                    "border-radius: 8px; padding: 5px 12px; font-weight: 700; font-size: 12px; }"));
            } else {
                btnToggleSel->setText(tr("Select Photo"));
                btnToggleSel->setStyleSheet(QStringLiteral(
                    "QPushButton { background-color: %1; color: %2; border: 1px solid %3; "
                    "border-radius: 8px; padding: 5px 12px; font-weight: 600; font-size: 12px; }")
                    .arg(secBtnBg, textCol, borderCol));
            }
        };

        auto toggleCurrentPhoto = [&]() {
            QListWidgetItem *it = thumbGrid->item(currentRow);
            if (!it) return;
            const bool nextChecked = !it->data(kRoleChecked).toBool();
            it->setData(kRoleChecked, nextChecked);
            it->setIcon(renderSelectableThumbIcon(it->data(kRoleBasePix).value<QPixmap>(), nextChecked));
            refreshSelectionAndApplyState();
            refreshPreview();
        };

        connect(btnPrev, &QPushButton::clicked, &previewDlg, [&]() {
            if (currentRow > 0) { --currentRow; refreshPreview(); }
        });
        connect(btnNext, &QPushButton::clicked, &previewDlg, [&]() {
            if (currentRow + 1 < thumbGrid->count()) { ++currentRow; refreshPreview(); }
        });
        connect(btnToggleSel, &QPushButton::clicked, &previewDlg, toggleCurrentPhoto);
        connect(btnPreviewLens, &QPushButton::clicked, &previewDlg, [&]() {
            if (QListWidgetItem *it = thumbGrid->item(currentRow)) {
                openGoogleLensForPhoto(it->data(kRoleFilePath).toString());
            }
        });
        connect(btnClosePrev, &QPushButton::clicked, &previewDlg, &QDialog::accept);

        auto *scLeft = new QShortcut(QKeySequence(Qt::Key_Left), &previewDlg);
        connect(scLeft, &QShortcut::activated, &previewDlg, [btnPrev]() { if (btnPrev->isEnabled()) btnPrev->click(); });
        auto *scRight = new QShortcut(QKeySequence(Qt::Key_Right), &previewDlg);
        connect(scRight, &QShortcut::activated, &previewDlg, [btnNext]() { if (btnNext->isEnabled()) btnNext->click(); });
        auto *scSpace = new QShortcut(QKeySequence(Qt::Key_Space), &previewDlg);
        connect(scSpace, &QShortcut::activated, &previewDlg, toggleCurrentPhoto);

        refreshPreview();
        previewDlg.exec();
    };

    // Right-click on any unrecognized photo thumbnail -> enlarge preview or search with Google Lens
    connect(thumbGrid, &QWidget::customContextMenuRequested, &dlg,
            [&dlg, thumbGrid, openPhotoLightbox, openGoogleLensForPhoto](const QPoint &pos) {
        QListWidgetItem *it = thumbGrid->itemAt(pos);
        if (!it) return;
        const int row = thumbGrid->row(it);
        const QString p = it->data(kRoleFilePath).toString();
        if (p.isEmpty()) return;

        QMenu menu(&dlg);
        QAction *actZoom = menu.addAction(tr("Enlarge Preview..."));
        connect(actZoom, &QAction::triggered, &dlg, [openPhotoLightbox, row]() {
            openPhotoLightbox(row);
        });
        QAction *actLens = menu.addAction(tr("Search \"%1\" with Google Lens").arg(QFileInfo(p).fileName()));
        connect(actLens, &QAction::triggered, &dlg, [openGoogleLensForPhoto, p]() {
            openGoogleLensForPhoto(p);
        });
        menu.exec(thumbGrid->viewport()->mapToGlobal(pos));
    });

    bool lastClickOpenedZoom = false;

    connect(thumbGrid, &QListWidget::itemClicked, &dlg,
            [thumbGrid, renderSelectableThumbIcon, refreshSelectionAndApplyState, openPhotoLightbox, &lastClickOpenedZoom](QListWidgetItem *item) {
        if (!item) return;
        // Check if user clicked on the top-right enlarge/zoom badge of the thumbnail icon
        const QPoint vpPos = thumbGrid->viewport()->mapFromGlobal(QCursor::pos());
        const QRect itemRect = thumbGrid->visualItemRect(item);
        const int iconLeft = itemRect.left() + (itemRect.width() - 112) / 2;
        const QRect zoomHitRect(iconLeft + 112 - 30, itemRect.top() + 4, 28, 28);
        if (zoomHitRect.contains(vpPos)) {
            lastClickOpenedZoom = true;
            openPhotoLightbox(thumbGrid->row(item));
            return;
        }
        lastClickOpenedZoom = false;
        const bool nextChecked = !item->data(kRoleChecked).toBool();
        item->setData(kRoleChecked, nextChecked);
        item->setIcon(renderSelectableThumbIcon(item->data(kRoleBasePix).value<QPixmap>(), nextChecked));
        refreshSelectionAndApplyState();
    });

    connect(thumbGrid, &QListWidget::itemDoubleClicked, &dlg,
            [thumbGrid, renderSelectableThumbIcon, refreshSelectionAndApplyState, openPhotoLightbox, &lastClickOpenedZoom](QListWidgetItem *item) {
        if (!item) return;
        if (!lastClickOpenedZoom) {
            // Revert the toggle caused by the first click of the double-click sequence
            const bool restored = !item->data(kRoleChecked).toBool();
            item->setData(kRoleChecked, restored);
            item->setIcon(renderSelectableThumbIcon(item->data(kRoleBasePix).value<QPixmap>(), restored));
            refreshSelectionAndApplyState();
        }
        openPhotoLightbox(thumbGrid->row(item));
    });

    connect(btnSelAll, &QPushButton::clicked, &dlg,
            [thumbGrid, renderSelectableThumbIcon, refreshSelectionAndApplyState]() {
        for (int i = 0; i < thumbGrid->count(); ++i) {
            if (QListWidgetItem *it = thumbGrid->item(i)) {
                if (!it->data(kRoleChecked).toBool()) {
                    it->setData(kRoleChecked, true);
                    it->setIcon(renderSelectableThumbIcon(it->data(kRoleBasePix).value<QPixmap>(), true));
                }
            }
        }
        refreshSelectionAndApplyState();
    });

    connect(btnSelNone, &QPushButton::clicked, &dlg,
            [thumbGrid, renderSelectableThumbIcon, refreshSelectionAndApplyState]() {
        for (int i = 0; i < thumbGrid->count(); ++i) {
            if (QListWidgetItem *it = thumbGrid->item(i)) {
                if (it->data(kRoleChecked).toBool()) {
                    it->setData(kRoleChecked, false);
                    it->setIcon(renderSelectableThumbIcon(it->data(kRoleBasePix).value<QPixmap>(), false));
                }
            }
        }
        refreshSelectionAndApplyState();
    });

    auto runCitySearch = [editCity, resultsList, &currentMatches, preferredCountry]() {
        const QString q = editCity->text().trimmed();
        resultsList->clear();
        currentMatches.clear();
        if (q.size() < 2 || !GeoLocator::instance().isDatabaseAvailable()) {
            resultsList->setVisible(false);
            return;
        }
        currentMatches = GeoLocator::instance().searchCities(q, 10, preferredCountry);
        for (const auto &m : currentMatches) {
            resultsList->addItem(m.displayName());
        }
        resultsList->setVisible(!currentMatches.isEmpty());
    };

    connect(btnDlGeo, &QPushButton::clicked, &dlg, [&dlg, btnDlGeo, lblGpsState, runCitySearch]() {
        btnDlGeo->setEnabled(false);
        GeoLocator::instance().downloadOrUpdateDatabaseAsync(
            &dlg,
            [lblGpsState](int, const QString &status) {
                lblGpsState->setText(status);
            },
            [btnDlGeo, lblGpsState, runCitySearch](bool ok, const QString &msg) {
                btnDlGeo->setEnabled(true);
                btnDlGeo->setVisible(!ok);
                lblGpsState->setText(msg);
                if (ok) runCitySearch();
            });
    });

    connect(editCity, &QLineEdit::textChanged, &dlg,
            [&activeChipIndex, &hasSelectedGps, &selectedCity, &selectedCountry,
             editCity, lblGpsState, updateChipStyles, refreshSelectionAndApplyState, runCitySearch]() {
        activeChipIndex = -1;
        hasSelectedGps = false;
        selectedCity = editCity->text().trimmed();
        selectedCountry.clear();
        lblGpsState->setText(tr("Pick a city from the list to also write city GPS coordinates."));
        updateChipStyles();
        refreshSelectionAndApplyState();
        runCitySearch();
    });

    connect(resultsList, &QListWidget::itemClicked, &dlg,
            [resultsList, editCity, lblGpsState, &currentMatches, &activeChipIndex,
             &hasSelectedGps, &selectedLat, &selectedLon, &selectedCity, &selectedCountry,
             updateChipStyles, refreshSelectionAndApplyState](QListWidgetItem *item) {
        const int rowIdx = resultsList->row(item);
        if (rowIdx < 0 || rowIdx >= currentMatches.size()) return;
        const GeoLocator::CityMatch &m = currentMatches.at(rowIdx);
        activeChipIndex = -1;
        hasSelectedGps = true;
        selectedLat = m.latitude;
        selectedLon = m.longitude;
        selectedCity = m.name;
        selectedCountry = m.countryCode;

        editCity->blockSignals(true);
        editCity->setText(m.displayName());
        editCity->blockSignals(false);
        resultsList->setVisible(false);
        lblGpsState->setText(tr("City GPS ready: %1 (%2, %3)")
                                 .arg(m.displayName())
                                 .arg(selectedLat, 0, 'f', 4)
                                 .arg(selectedLon, 0, 'f', 4));
        updateChipStyles();
        refreshSelectionAndApplyState();
    });

    connect(btnSkip, &QPushButton::clicked, &dlg, &QDialog::reject);

    connect(btnApply, &QPushButton::clicked, &dlg,
            [this, &dlg, thumbGrid, lblSummary, editCity,
             &dynamicCities, &activeChipIndex, &selectedCity, &selectedCountry, &hasSelectedGps, &selectedLat, &selectedLon,
             rebuildSuggestedCityChips, refreshSelectionAndApplyState]() {
        const QString finalCity = selectedCity.isEmpty() ? editCity->text().trimmed() : selectedCity;
        const QString finalCountry = selectedCountry;
        if (finalCity.isEmpty()) return;

        QStringList chosenPaths;
        QList<int> rowsToRemove;
        for (int i = 0; i < thumbGrid->count(); ++i) {
            if (QListWidgetItem *it = thumbGrid->item(i)) {
                if (it->data(kRoleChecked).toBool()) {
                    chosenPaths.append(it->data(kRoleFilePath).toString());
                    rowsToRemove.append(i);
                }
            }
        }
        if (chosenPaths.isEmpty()) return;

        // Apply ONLY the city and city-level GPS — never an exact landmark
        applyLocationToPhotos(chosenPaths, finalCity, finalCountry, /*finalLandmark=*/QString(),
                              hasSelectedGps, selectedLat, selectedLon);

        // Remember this applied city in the quick-pick chips so it can be reused with 1 click on other photos
        int foundCityIdx = -1;
        for (int i = 0; i < dynamicCities.size(); ++i) {
            if (dynamicCities[i].city.compare(finalCity, Qt::CaseInsensitive) == 0 &&
                dynamicCities[i].countryCode.compare(finalCountry, Qt::CaseInsensitive) == 0) {
                foundCityIdx = i;
                break;
            }
        }
        if (foundCityIdx >= 0) {
            dynamicCities[foundCityIdx].photoCount += chosenPaths.size();
            activeChipIndex = foundCityIdx;
        } else {
            SuggestedCityInfo added;
            added.city = finalCity;
            added.countryCode = finalCountry;
            added.hasGps = hasSelectedGps;
            added.latitude = selectedLat;
            added.longitude = selectedLon;
            added.photoCount = chosenPaths.size();
            dynamicCities.append(added);
            activeChipIndex = dynamicCities.size() - 1;
        }
        rebuildSuggestedCityChips();

        for (int k = rowsToRemove.size() - 1; k >= 0; --k) {
            delete thumbGrid->takeItem(rowsToRemove[k]);
        }

        if (thumbGrid->count() == 0) {
            dlg.accept();
            return;
        }

        const QString appliedLabel = finalCountry.isEmpty()
            ? finalCity
            : QStringLiteral("%1 (%2)").arg(finalCity, finalCountry);
        dlg.setWindowTitle(tr("Unrecognized Photos (%1)").arg(thumbGrid->count()));
        lblSummary->setText(
            tr("✓ Applied \"%1\" to %2 photo(s). %3 unrecognized photo(s) remaining:")
                .arg(appliedLabel)
                .arg(chosenPaths.size())
                .arg(thumbGrid->count()));
        refreshSelectionAndApplyState();
    });

    // Pre-select the top suggested city if any cities were found in this scan
    if (!cityChipButtons.isEmpty()) {
        selectSuggestedCityIndex(0);
    } else {
        updateChipStyles();
        refreshSelectionAndApplyState();
    }

    dlg.exec();
}

void FolderOrganizeWizard::applyLocationToPhotos(const QStringList &paths, const QString &finalCity,
                                                 const QString &finalCountry, const QString &finalLandmark,
                                                 bool hasSelectedGps, double selectedLat, double selectedLon)
{
    if (paths.isEmpty() || (finalCity.isEmpty() && finalLandmark.isEmpty())) return;

    // Write EXIF GPS + XMP City/Country/Location losslessly while preserving each photo's capture date and other fields
    int updated = 0;
    int skipped = 0;
    QHash<QString, QString> updatedDisplayLoc;

    for (const QString &p : paths) {
        if (!ExifParser::isPhotoExifFormat(p)) {
            ++skipped;
            continue;
        }
        const ExifData cur = ExifParser::parseFile(p);
        PhotoMetadataUpdate meta;

        QDateTime origDt;
        if (!cur.dateTimeOriginal.isEmpty()) {
            origDt = QDateTime::fromString(cur.dateTimeOriginal.left(19), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
            if (!origDt.isValid()) {
                origDt = QDateTime::fromString(cur.dateTimeOriginal.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            }
        }
        if (!origDt.isValid()) {
            origDt = ExifParser::oldestFileTimestamp(p);
        }
        meta.dateTimeOriginal = origDt;
        meta.description = cur.description;
        meta.author = cur.author;
        meta.city = finalCity.isEmpty() ? cur.city : finalCity;
        meta.country = finalCountry.isEmpty() ? cur.country : finalCountry;
        meta.location = finalLandmark.isEmpty() ? cur.location : finalLandmark;

        if (hasSelectedGps) {
            meta.hasGps = true;
            meta.latitude = selectedLat;
            meta.longitude = selectedLon;
        } else if (cur.gps.hasGps) {
            meta.hasGps = true;
            meta.latitude = cur.gps.latitude;
            meta.longitude = cur.gps.longitude;
        }

        if (ExifParser::writeMetadataLossless(p, meta)) {
            ++updated;
            // Match FolderStudioEngine::scanCategoryFileRecords priority: keep City (CC) if present,
            // falling back to specific landmark only when no City exists.
            QString effectiveLoc;
            const QString c = meta.city.trimmed();
            const QString cc = meta.country.trimmed();
            if (!c.isEmpty()) {
                effectiveLoc = (!cc.isEmpty() && cc.size() <= 3)
                    ? QStringLiteral("%1 (%2)").arg(c, cc.toUpper())
                    : c;
            } else if (!meta.location.trimmed().isEmpty()) {
                effectiveLoc = meta.location.trimmed();
            }
            updatedDisplayLoc.insert(p, effectiveLoc);
        } else {
            ++skipped;
        }
    }

    if (updated > 0) {
        // Update in-memory records immediately so groups, cards, and Folder name suggestion refresh without rescanning
        for (WizardFileRecord &rec : m_categoryRecords) {
            auto it = updatedDisplayLoc.constFind(rec.path);
            if (it == updatedDisplayLoc.constEnd()) continue;
            if (!it.value().isEmpty()) {
                rec.location = it.value();
            }
            if (hasSelectedGps) {
                rec.hasGps = true;
                rec.gpsLat = selectedLat;
                rec.gpsLon = selectedLon;
            }
        }
        rebuildPhotoEvents();
        populatePlanGallery(m_activePlan);
    }

    if (skipped > 0) {
        setWizardStatus(false, tr("Updated location on %1 photo(s) (%2 non-JPEG/WebP skipped).").arg(updated).arg(skipped));
    } else {
        setWizardStatus(false, tr("Updated location on %1 photo(s).").arg(updated));
    }
}

void FolderOrganizeWizard::openChangeDateEventDialog(const QStringList &explicitPaths)
{
    if (m_isBusy || m_activeCategory != RenameCategoryFilter::Images) return;

    QStringList targetPaths = explicitPaths;
    if (targetPaths.isEmpty()) {
        for (QListWidget *lw : activeGalleryLists()) {
            if (!lw) continue;
            for (int i = 0; i < lw->count(); ++i) {
                if (QListWidgetItem *it = lw->item(i)) {
                    if (it->checkState() == Qt::Checked) {
                        targetPaths.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
            }
        }
    }
    if (targetPaths.isEmpty()) return;

    FramelessDialog dlg(this);
    dlg.setWindowTitle(tr("Move to Event / Change Date"));
    dlg.setMinimumWidth(440);
    QVBoxLayout *lay = dlg.contentLayout();
    lay->setContentsMargins(16, 12, 16, 14);
    lay->setSpacing(10);

    auto *lblInfo = new QLabel(
        tr("Fix the capture date for %1 photo(s). Internal EXIF date and file timestamp will be updated automatically.").arg(targetPaths.size()),
        &dlg);
    lblInfo->setWordWrap(true);
    lay->addWidget(lblInfo);

    // Collect valid dated events (even when sidebar is currently showing Location/Camera/Size)
    QVector<PhotoEventCluster> datedEvents;
    if (m_photoGroupView == PhotoGroupView::Events) {
        for (const auto &ev : m_photoEvents) {
            if (ev.startDate.isValid()) datedEvents.append(ev);
        }
    } else {
        const QSet<QString> workingSet = filteredWorkingFileSet();
        QVector<const WizardFileRecord *> dated;
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (workingSet.contains(r.path) && r.date.isValid()) dated.append(&r);
        }
        std::sort(dated.begin(), dated.end(), [](const WizardFileRecord *a, const WizardFileRecord *b) {
            return a->date != b->date ? a->date < b->date : a->path < b->path;
        });
        const QLocale loc;
        int i = 0;
        while (i < dated.size()) {
            int j = i;
            QDate startD = dated.at(i)->date;
            QDate endD = startD;
            QHash<QString, int> locFreq;
            QStringList paths;
            while (j < dated.size()) {
                const WizardFileRecord *rec = dated.at(j);
                if (endD.daysTo(rec->date) > 2) break;
                endD = rec->date;
                paths.append(rec->path);
                if (!rec->location.isEmpty()) locFreq[rec->location]++;
                ++j;
            }
            QString topLoc;
            int topCnt = 0;
            for (auto it = locFreq.constBegin(); it != locFreq.constEnd(); ++it) {
                if (it.value() > topCnt) { topCnt = it.value(); topLoc = it.key(); }
            }
            const QString dateStr = (startD == endD)
                ? loc.toString(startD, QStringLiteral("dd MMM yyyy"))
                : (startD.year() == endD.year() && startD.month() == endD.month()
                    ? QStringLiteral("%1–%2").arg(loc.toString(startD, QStringLiteral("dd")), loc.toString(endD, QStringLiteral("dd MMM yyyy")))
                    : QStringLiteral("%1 – %2").arg(loc.toString(startD, QStringLiteral("dd MMM")), loc.toString(endD, QStringLiteral("dd MMM yyyy"))));
            PhotoEventCluster ev;
            ev.id = QStringLiteral("%1_%2").arg(startD.toString(Qt::ISODate), endD.toString(Qt::ISODate));
            ev.label = topLoc.isEmpty() ? dateStr : QStringLiteral("%1\n%2").arg(dateStr, topLoc);
            ev.startDate = startD;
            ev.endDate = endD;
            ev.topLocation = topLoc;
            ev.paths = std::move(paths);
            datedEvents.append(std::move(ev));
            i = j;
        }
        std::reverse(datedEvents.begin(), datedEvents.end());
    }

    auto *rbEvent = new QRadioButton(tr("Move into an existing event:"), &dlg);
    auto *comboEvent = new QComboBox(&dlg);
    comboEvent->setView(new QListView(comboEvent));
    for (const PhotoEventCluster &ev : datedEvents) {
        QString label = ev.label;
        label.replace(QLatin1Char('\n'), QStringLiteral(" • "));
        comboEvent->addItem(QStringLiteral("📅 %1 (%2)").arg(label).arg(ev.paths.size()), ev.id);
    }

    auto *chkCopyLoc = new QCheckBox(tr("Also copy the event's location/GPS if missing on these photos"), &dlg);
    chkCopyLoc->setChecked(true);

    auto *rbCustom = new QRadioButton(tr("Set a specific date:"), &dlg);
    auto *dateEdit = new QDateEdit(QDate::currentDate(), &dlg);
    dateEdit->setCalendarPopup(true);
    dateEdit->setDisplayFormat(QStringLiteral("dd/MM/yyyy"));

    if (!datedEvents.isEmpty()) {
        rbEvent->setChecked(true);
        dateEdit->setEnabled(false);
        lay->addWidget(rbEvent);
        lay->addWidget(comboEvent);
        lay->addWidget(chkCopyLoc);
    } else {
        rbEvent->setVisible(false);
        comboEvent->setVisible(false);
        chkCopyLoc->setVisible(false);
        rbCustom->setChecked(true);
    }
    lay->addWidget(rbCustom);
    lay->addWidget(dateEdit);

    connect(rbEvent, &QRadioButton::toggled, &dlg, [comboEvent, chkCopyLoc, dateEdit](bool checked) {
        comboEvent->setEnabled(checked);
        chkCopyLoc->setEnabled(checked);
        dateEdit->setEnabled(!checked);
    });

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *btnCancel = new QPushButton(tr("Cancel"), &dlg);
    auto *btnApply = new QPushButton(tr("Update Date (%1)").arg(targetPaths.size()), &dlg);
    btnApply->setObjectName(QStringLiteral("StudioSuccessBtn"));
    btnRow->addWidget(btnCancel);
    btnRow->addWidget(btnApply);
    lay->addLayout(btnRow);

    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnApply, &QPushButton::clicked, &dlg, &QDialog::accept);

    if (dlg.exec() != QDialog::Accepted) return;

    if (rbEvent->isChecked() && comboEvent->currentIndex() >= 0 && comboEvent->currentIndex() < datedEvents.size()) {
        const PhotoEventCluster &ev = datedEvents.at(comboEvent->currentIndex());
        // Find representative GPS from the target event if requested
        bool hasEvGps = false;
        double evLat = 0.0, evLon = 0.0;
        if (chkCopyLoc->isChecked()) {
            const QSet<QString> evPaths(ev.paths.begin(), ev.paths.end());
            for (const WizardFileRecord &r : m_categoryRecords) {
                if (evPaths.contains(r.path) && r.hasGps) {
                    hasEvGps = true;
                    evLat = r.gpsLat;
                    evLon = r.gpsLon;
                    break;
                }
            }
        }
        applyDateAndEventToPhotos(targetPaths, ev.startDate,
                                  chkCopyLoc->isChecked() ? ev.topLocation : QString(),
                                  hasEvGps, evLat, evLon);
    } else {
        applyDateAndEventToPhotos(targetPaths, dateEdit->date());
    }
}

void FolderOrganizeWizard::applyDateAndEventToPhotos(const QStringList &paths, const QDate &newDate,
                                                     const QString &eventLocation,
                                                     bool copyEventGps, double gpsLat, double gpsLon)
{
    if (paths.isEmpty() || !newDate.isValid()) return;

    // Split optional eventLocation ("Ampezzo (IT)") into city + countryCode
    QString evCity = eventLocation.trimmed();
    QString evCountry;
    const int paren = evCity.lastIndexOf(QLatin1String(" ("));
    if (paren > 0 && evCity.endsWith(QLatin1Char(')'))) {
        evCountry = evCity.mid(paren + 2, evCity.size() - paren - 3).trimmed();
        evCity = evCity.left(paren).trimmed();
    }

    int updated = 0;
    QSet<QString> updatedSet;
    QSet<QString> locCopiedSet;

    for (const QString &p : paths) {
        const ExifData cur = ExifParser::parseFile(p);

        // Preserve existing time-of-day if available; default to 12:00:00
        QTime timeOfDay(12, 0, 0);
        if (!cur.dateTimeOriginal.isEmpty()) {
            QDateTime origDt = QDateTime::fromString(cur.dateTimeOriginal.left(19), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
            if (!origDt.isValid()) origDt = QDateTime::fromString(cur.dateTimeOriginal.left(19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            if (origDt.isValid()) timeOfDay = origDt.time();
        }
        const QDateTime targetDt(newDate, timeOfDay);

        bool wrote = false;
        const bool photoMissingLoc = cur.city.trimmed().isEmpty() && cur.location.trimmed().isEmpty() && !cur.gps.hasGps;

        if (ExifParser::isPhotoExifFormat(p)) {
            PhotoMetadataUpdate meta;
            meta.dateTimeOriginal = targetDt;
            meta.description = cur.description;
            meta.author = cur.author;
            meta.city = cur.city;
            meta.country = cur.country;
            meta.location = cur.location;
            if (cur.gps.hasGps) {
                meta.hasGps = true;
                meta.latitude = cur.gps.latitude;
                meta.longitude = cur.gps.longitude;
            }
            const bool wantCopyLoc = photoMissingLoc && (!evCity.isEmpty() || copyEventGps);
            if (wantCopyLoc) {
                if (!evCity.isEmpty()) {
                    meta.city = evCity;
                    meta.country = evCountry;
                }
                if (copyEventGps) {
                    meta.hasGps = true;
                    meta.latitude = gpsLat;
                    meta.longitude = gpsLon;
                }
            }
            wrote = ExifParser::writeMetadataLossless(p, meta);
            if (wrote && wantCopyLoc) {
                locCopiedSet.insert(p);
            }
        }

        // Also update filesystem mtime so PNGs and file managers reflect the corrected date
        QFile f(p);
        if (f.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
            if (f.setFileTime(targetDt, QFileDevice::FileModificationTime)) {
                wrote = true;
            }
            f.close();
        }

        if (wrote) {
            ++updated;
            updatedSet.insert(p);
        }
    }

    if (updated > 0) {
        for (WizardFileRecord &rec : m_categoryRecords) {
            if (!updatedSet.contains(rec.path)) continue;
            rec.date = newDate;
            if (locCopiedSet.contains(rec.path)) {
                if (!eventLocation.isEmpty()) rec.location = eventLocation;
                if (copyEventGps) {
                    rec.hasGps = true;
                    rec.gpsLat = gpsLat;
                    rec.gpsLon = gpsLon;
                }
            }
        }
        rebuildPhotoEvents();
        populatePlanGallery(m_activePlan);
    }

    setWizardStatus(false, tr("Updated date on %1 photo(s) to %2.")
        .arg(updated).arg(QLocale().toString(newDate, QStringLiteral("dd MMM yyyy"))));
}

void FolderOrganizeWizard::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    // Defer reflow + thumbnail scheduling by one event loop tick so Qt's layout geometry
    // is settled when returning from the main viewer (e.g. after deleting a photo).
    QTimer::singleShot(0, this, [this]() {
        if (!isVisible()) return;
        if (!m_isBusy) {
            updateHeaderBreadcrumb();
        }
        if (m_pages && m_pages->currentIndex() == 1) {
            reflowGroupedSectionHeights();
            scheduleVisiblePlanThumbnails();
        }
    });
}

bool FolderOrganizeWizard::eventFilter(QObject *watched, QEvent *event)
{
    static constexpr const char *kMimePhotoPaths = "application/x-bubezview-photo-paths";
    static constexpr const char *kMimeSourceGroup = "application/x-bubezview-source-group";

    // 0. Responsive height reflow & lazy thumbnail refresh when grouped scroll viewport resizes or becomes visible
    if (m_groupedScroll && watched == m_groupedScroll->viewport()) {
        if (event->type() == QEvent::Resize) {
            reflowGroupedSectionHeights();
            scheduleVisiblePlanThumbnails();
            return false;
        }
        if (event->type() == QEvent::Show) {
            QTimer::singleShot(0, this, [this]() {
                if (!isVisible()) return;
                reflowGroupedSectionHeights();
                scheduleVisiblePlanThumbnails();
            });
            return false;
        }
    }

    if (m_isBusy || !isDropSupportedInCurrentView()) {
        return QWidget::eventFilter(watched, event);
    }

    // 1. Accept direct drop onto left sidebar group items (m_groupsList) with live visual hover highlight
    if (m_groupsList && watched == m_groupsList->viewport()) {
        if (event->type() == QEvent::DragEnter) {
            auto *de = static_cast<QDragEnterEvent *>(event);
            if (de->mimeData() && de->mimeData()->hasFormat(QString::fromLatin1(kMimePhotoPaths))) {
                // Always accept DragEnter for valid MIME so Qt keeps delivering DragMove as the cursor
                // moves past "All ...", gaps, or the source group toward valid target items.
                const QString fromGroup = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimeSourceGroup)));
                QListWidgetItem *hoverIt = m_groupsList->itemAt(de->position().toPoint());
                const QString targetId = hoverIt ? hoverIt->data(Qt::UserRole).toString() : QString();
                setSidebarDropHighlight((hoverIt && canDropOnGroup(targetId, fromGroup)) ? hoverIt : nullptr);
                de->acceptProposedAction();
                return true;
            }
            setSidebarDropHighlight(nullptr);
            de->ignore();
            return true;
        }
        if (event->type() == QEvent::DragMove) {
            auto *de = static_cast<QDragMoveEvent *>(event);
            if (de->mimeData() && de->mimeData()->hasFormat(QString::fromLatin1(kMimePhotoPaths))) {
                const QString fromGroup = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimeSourceGroup)));
                QListWidgetItem *hoverIt = m_groupsList->itemAt(de->position().toPoint());
                const QString targetId = hoverIt ? hoverIt->data(Qt::UserRole).toString() : QString();
                if (hoverIt && canDropOnGroup(targetId, fromGroup)) {
                    setSidebarDropHighlight(hoverIt);
                    de->acceptProposedAction();
                    return true;
                }
            }
            setSidebarDropHighlight(nullptr);
            de->ignore();
            return true;
        }
        if (event->type() == QEvent::DragLeave) {
            setSidebarDropHighlight(nullptr);
            return true;
        }
        if (event->type() == QEvent::Drop) {
            auto *de = static_cast<QDropEvent *>(event);
            setSidebarDropHighlight(nullptr);
            if (de->mimeData() && de->mimeData()->hasFormat(QString::fromLatin1(kMimePhotoPaths))) {
                const QString fromGroup = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimeSourceGroup)));
                QListWidgetItem *dropIt = m_groupsList->itemAt(de->position().toPoint());
                const QString targetId = dropIt ? dropIt->data(Qt::UserRole).toString() : QString();
                if (dropIt && canDropOnGroup(targetId, fromGroup)) {
                    const QString raw = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimePhotoPaths)));
                    const QStringList paths = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                    de->acceptProposedAction();
                    if (!paths.isEmpty()) {
                        // Defer modal confirmation until QDrag::exec() unwinds so the pointer grab is released cleanly
                        QTimer::singleShot(0, this, [this, paths, targetId]() {
                            handleGroupDrop(paths, targetId);
                        });
                    }
                    return true;
                }
            }
            de->ignore();
            return true;
        }
        return QWidget::eventFilter(watched, event);
    }

    // Resolve whether `watched` is one of the grouped section lists (viewport) or cards
    QListWidget *srcList = nullptr;
    QString watchedGroupId;
    for (const auto &sec : m_groupSections) {
        if (sec.list && watched == sec.list->viewport()) {
            srcList = sec.list;
            watchedGroupId = sec.groupId;
            break;
        }
        if (sec.card && watched == sec.card) {
            watchedGroupId = sec.groupId;
            break;
        }
    }

    // 2. Start drag directly from a file thumbnail inside any group section
    if (srcList) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton) {
                if (QListWidgetItem *hit = srcList->itemAt(me->pos())) {
                    const QRect card = srcList->visualItemRect(hit).adjusted(2, 2, -2, -2);
                    const QPoint p = me->pos();
                    const bool onAction = WizardGalleryDelegate::checkRectFor(card).adjusted(-4, -4, 4, 4).contains(p)
                        || WizardGalleryDelegate::trashRectFor(card).adjusted(-2, -2, 2, 2).contains(p)
                        || (hit->data(WizardGalleryDelegate::kRoleCanRotate).toBool()
                            && WizardGalleryDelegate::rotateRectFor(card).adjusted(-2, -2, 2, 2).contains(p));
                    if (!onAction) {
                        m_dragStartPos = p;
                        m_dragSourcePath = hit->data(WizardGalleryDelegate::kRolePath).toString();
                        m_dragSourceGroupId = watchedGroupId;
                        m_dragSourceList = srcList;
                    } else {
                        m_dragSourcePath.clear();
                        m_dragSourceGroupId.clear();
                        m_dragSourceList = nullptr;
                    }
                } else {
                    m_dragSourcePath.clear();
                    m_dragSourceGroupId.clear();
                    m_dragSourceList = nullptr;
                }
            }
        } else if (event->type() == QEvent::MouseMove) {
            auto *me = static_cast<QMouseEvent *>(event);
            if ((me->buttons() & Qt::LeftButton) && !m_dragSourcePath.isEmpty() && m_dragSourceList == srcList
                && (me->pos() - m_dragStartPos).manhattanLength() >= QApplication::startDragDistance()) {
                QStringList dragPaths;
                bool sourceChecked = false;
                for (int i = 0; i < srcList->count(); ++i) {
                    if (QListWidgetItem *it = srcList->item(i)) {
                        if (it->data(WizardGalleryDelegate::kRolePath).toString() == m_dragSourcePath) {
                            sourceChecked = (it->checkState() == Qt::Checked);
                            break;
                        }
                    }
                }
                if (sourceChecked) {
                    for (QListWidget *anyLw : activeGalleryLists()) {
                        if (!anyLw) continue;
                        for (int i = 0; i < anyLw->count(); ++i) {
                            if (QListWidgetItem *it = anyLw->item(i)) {
                                if (it->checkState() == Qt::Checked) {
                                    dragPaths.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                                }
                            }
                        }
                    }
                }
                if (dragPaths.isEmpty()) dragPaths.append(m_dragSourcePath);
                const QString fromGroup = m_dragSourceGroupId;
                m_dragSourcePath.clear();
                m_dragSourceGroupId.clear();
                m_dragSourceList = nullptr;

                auto *mime = new QMimeData();
                mime->setData(QString::fromLatin1(kMimePhotoPaths), dragPaths.join(QLatin1Char('\n')).toUtf8());
                mime->setData(QString::fromLatin1(kMimeSourceGroup), fromGroup.toUtf8());
                auto *drag = new QDrag(srcList);
                drag->setMimeData(mime);

                // Build drag preview pixmap with optional multi-file count badge
                QPixmap dragPix;
                if (m_thumbCache.contains(dragPaths.first()) && !m_thumbCache.value(dragPaths.first()).isNull()) {
                    dragPix = m_thumbCache.value(dragPaths.first()).scaled(64, 64, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                } else {
                    dragPix = QPixmap(64, 48);
                    dragPix.fill(Qt::transparent);
                    QPainter dp(&dragPix);
                    dp.setRenderHint(QPainter::Antialiasing, true);
                    dp.setPen(QPen(QColor(56, 189, 248, 200), 1.5));
                    dp.setBrush(QColor(15, 23, 42, 220));
                    dp.drawRoundedRect(dragPix.rect().adjusted(1, 1, -1, -1), 8, 8);
                    QFont df = font();
                    df.setBold(true);
                    df.setPixelSize(11);
                    dp.setFont(df);
                    dp.setPen(Qt::white);
                    const QString ext = QFileInfo(dragPaths.first()).suffix().toUpper();
                    dp.drawText(dragPix.rect(), Qt::AlignCenter, ext.isEmpty() ? QStringLiteral("FILE") : ext);
                }
                if (dragPaths.size() > 1) {
                    const int pad = 10;
                    QPixmap badged(dragPix.width() + pad, dragPix.height() + pad);
                    badged.fill(Qt::transparent);
                    QPainter bp(&badged);
                    bp.setRenderHint(QPainter::Antialiasing, true);
                    bp.drawPixmap(0, pad / 2, dragPix);
                    const QString cntStr = QString::number(dragPaths.size());
                    QFont bf = font();
                    bf.setBold(true);
                    bf.setPixelSize(11);
                    bp.setFont(bf);
                    const int bw = qMax(20, bp.fontMetrics().horizontalAdvance(cntStr) + 10);
                    const QRect badgeR(badged.width() - bw - 1, 1, bw, 20);
                    bp.setPen(QPen(Qt::white, 1.5));
                    bp.setBrush(QColor(2, 132, 199));
                    bp.drawRoundedRect(badgeR, 10, 10);
                    bp.setPen(Qt::white);
                    bp.drawText(badgeR, Qt::AlignCenter, cntStr);
                    dragPix = badged;
                }
                drag->setPixmap(dragPix);
                drag->exec(Qt::MoveAction);
                setSidebarDropHighlight(nullptr);
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            m_dragSourcePath.clear();
            m_dragSourceGroupId.clear();
            m_dragSourceList = nullptr;
        }
    }

    // 3. Accept direct drop onto ANY OTHER valid group card or its thumbnail area
    if (!watchedGroupId.isEmpty()) {
        if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
            auto *de = static_cast<QDragMoveEvent *>(event);
            if (de->mimeData() && de->mimeData()->hasFormat(QString::fromLatin1(kMimePhotoPaths))) {
                const QString fromGroup = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimeSourceGroup)));
                if (canDropOnGroup(watchedGroupId, fromGroup)) {
                    de->acceptProposedAction();
                    return true;
                }
            }
            de->ignore();
            return true;
        }
        if (event->type() == QEvent::Drop) {
            auto *de = static_cast<QDropEvent *>(event);
            if (de->mimeData() && de->mimeData()->hasFormat(QString::fromLatin1(kMimePhotoPaths))) {
                const QString fromGroup = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimeSourceGroup)));
                if (canDropOnGroup(watchedGroupId, fromGroup)) {
                    const QString raw = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimePhotoPaths)));
                    const QStringList paths = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                    de->acceptProposedAction();
                    if (!paths.isEmpty()) {
                        QTimer::singleShot(0, this, [this, paths, watchedGroupId]() {
                            handleGroupDrop(paths, watchedGroupId);
                        });
                    }
                    return true;
                }
            }
            de->ignore();
            return true;
        }
    }

    return QWidget::eventFilter(watched, event);
}

namespace {
QString normalizeTopLevelGroupId(const QString &groupId)
{
    const int pipe = groupId.indexOf(QLatin1Char('|'));
    return (pipe >= 0) ? groupId.left(pipe) : groupId;
}
} // namespace

bool FolderOrganizeWizard::isDropSupportedInCurrentView() const
{
    if (m_activeCategory == RenameCategoryFilter::Images) {
        return m_photoGroupView == PhotoGroupView::Events
            || m_photoGroupView == PhotoGroupView::Location
            || m_photoGroupView == PhotoGroupView::Folder;
    }
    if (m_activeCategory == RenameCategoryFilter::Audio) {
        return m_audioGroupView == AudioGroupView::Folder
            || m_audioGroupView == AudioGroupView::AlbumsAndOther
            || m_audioGroupView == AudioGroupView::Artist
            || m_audioGroupView == AudioGroupView::Year;
    }
    if (m_activeCategory == RenameCategoryFilter::Video) {
        return m_genericGroupView == GenericGroupView::Folder
            || m_genericGroupView == GenericGroupView::Year
            || m_genericGroupView == GenericGroupView::Primary;
    }
    if (usesGenericSidebarCategory()) {
        return m_genericGroupView == GenericGroupView::Folder;
    }
    return false;
}

bool FolderOrganizeWizard::canDropOnGroup(const QString &targetGroupId, const QString &sourceGroupId) const
{
    if (!isDropSupportedInCurrentView()) return false;
    const QString target = normalizeTopLevelGroupId(targetGroupId);
    const QString source = normalizeTopLevelGroupId(sourceGroupId);
    if (target.isEmpty() || target == source) return false;

    if (m_activeCategory == RenameCategoryFilter::Images) {
        if (target == QLatin1String("no_date") || target == QLatin1String("loc:__none__")) return false;
        for (const auto &ev : m_photoEvents) {
            if (ev.id != target) continue;
            if (m_photoGroupView == PhotoGroupView::Events) return ev.startDate.isValid();
            if (m_photoGroupView == PhotoGroupView::Location) return !ev.topLocation.isEmpty();
            if (m_photoGroupView == PhotoGroupView::Folder) {
                return ev.id == QLatin1String("dir:__root__") || ev.id.startsWith(QLatin1String("dir:"));
            }
        }
        return false;
    }

    if (m_activeCategory == RenameCategoryFilter::Audio) {
        if (target.endsWith(QLatin1String("__none__")) || target.startsWith(QLatin1String("noalb:"))) {
            return false;
        }
        for (const auto &grp : m_audioGroups) {
            if (grp.id != target) continue;
            if (m_audioGroupView == AudioGroupView::Folder) return !grp.sourceFolder.isEmpty();
            if (m_audioGroupView == AudioGroupView::AlbumsAndOther) return grp.id.startsWith(QLatin1String("alb:"));
            if (m_audioGroupView == AudioGroupView::Artist) return grp.id.startsWith(QLatin1String("art:"));
            if (m_audioGroupView == AudioGroupView::Year) return grp.id.startsWith(QLatin1String("yr:"));
        }
        return false;
    }

    if (usesGenericSidebarCategory()) {
        if (target.endsWith(QLatin1String("__none__"))) return false;
        for (const auto &grp : m_genericGroups) {
            if (grp.id != target) continue;
            if (m_genericGroupView == GenericGroupView::Folder) {
                return grp.id == QLatin1String("dir:__root__") || grp.id.startsWith(QLatin1String("dir:"));
            }
            if (m_activeCategory == RenameCategoryFilter::Video) {
                if (m_genericGroupView == GenericGroupView::Year) return grp.id.startsWith(QLatin1String("yr:"));
                if (m_genericGroupView == GenericGroupView::Primary) return grp.id.startsWith(QLatin1String("ym:"));
            }
        }
        return false;
    }

    return false;
}

void FolderOrganizeWizard::setSidebarDropHighlight(QListWidgetItem *item)
{
    m_dragHoverSidebarItem = item;
    if (!m_sidebarDropOverlay || !m_groupsList) return;
    if (!item) {
        m_sidebarDropOverlay->hide();
        return;
    }
    const QRect r = m_groupsList->visualItemRect(item).adjusted(0, 0, -2, -3);
    if (r.isValid() && !r.isEmpty()) {
        m_sidebarDropOverlay->setGeometry(r);
        m_sidebarDropOverlay->raise();
        m_sidebarDropOverlay->show();
    } else {
        m_sidebarDropOverlay->hide();
    }
}

void FolderOrganizeWizard::handleGroupDrop(const QStringList &paths, const QString &targetGroupId)
{
    if (m_isBusy || paths.isEmpty() || !isDropSupportedInCurrentView()) return;
    const QString target = normalizeTopLevelGroupId(targetGroupId);
    if (target.isEmpty()) return;

    // 1. Photos (Events / Location)
    if (m_activeCategory == RenameCategoryFilter::Images) {
        for (const auto &ev : m_photoEvents) {
            if (ev.id != target) continue;
            bool hasEvGps = false;
            double evLat = 0.0, evLon = 0.0;
            const QSet<QString> evPaths(ev.paths.begin(), ev.paths.end());
            for (const WizardFileRecord &r : m_categoryRecords) {
                if (evPaths.contains(r.path) && r.hasGps) {
                    hasEvGps = true;
                    evLat = r.gpsLat;
                    evLon = r.gpsLon;
                    break;
                }
            }
            if (m_photoGroupView == PhotoGroupView::Events && ev.startDate.isValid()) {
                QString cleanLabel = ev.label;
                cleanLabel.replace(QLatin1Char('\n'), QStringLiteral(" • "));
                const QString msg = tr("Change date / event for %n photo(s) to \"%1\"?", "", paths.size()).arg(cleanLabel);
                if (!FramelessDialog::askConfirmation(this, tr("Change Photo Event"), msg)) return;
                applyDateAndEventToPhotos(paths, ev.startDate, ev.topLocation, hasEvGps, evLat, evLon);
                return;
            }
            if (m_photoGroupView == PhotoGroupView::Location && !ev.topLocation.isEmpty()) {
                const QString msg = tr("Change location for %n photo(s) to \"%1\"?", "", paths.size()).arg(ev.topLocation);
                if (!FramelessDialog::askConfirmation(this, tr("Change Photo Location"), msg)) return;
                QString city = ev.topLocation.trimmed();
                QString country;
                const int paren = city.lastIndexOf(QLatin1String(" ("));
                if (paren > 0 && city.endsWith(QLatin1Char(')'))) {
                    country = city.mid(paren + 2, city.size() - paren - 3).trimmed();
                    city = city.left(paren).trimmed();
                }
                applyLocationToPhotos(paths, city, country, QString(), hasEvGps, evLat, evLon);
                return;
            }
            if (m_photoGroupView == PhotoGroupView::Folder) {
                const QString destFolder = (ev.id == QLatin1String("dir:__root__"))
                    ? m_currentFolder
                    : QDir(m_currentFolder).filePath(ev.id.mid(4));
                const QString msg = tr("Move %n file(s) into folder \"%1\"?", "", paths.size()).arg(ev.label);
                if (!FramelessDialog::askConfirmation(this, tr("Move Files to Folder"), msg)) return;
                moveFilesToFolderOnDrop(paths, destFolder, ev.label);
                return;
            }
        }
        return;
    }

    // 2. Audio (Folder / Album / Artist / Year)
    if (m_activeCategory == RenameCategoryFilter::Audio) {
        for (const auto &grp : m_audioGroups) {
            if (grp.id != target) continue;
            if (m_audioGroupView == AudioGroupView::Folder && !grp.sourceFolder.isEmpty()) {
                const QString msg = tr("Move %n file(s) into folder \"%1\"?", "", paths.size()).arg(grp.label);
                if (!FramelessDialog::askConfirmation(this, tr("Move Files to Folder"), msg)) return;
                moveFilesToFolderOnDrop(paths, grp.sourceFolder, grp.label);
                return;
            }
            if (m_audioGroupView == AudioGroupView::AlbumsAndOther && grp.id.startsWith(QLatin1String("alb:"))) {
                const QString targetAlbum = !grp.album.trimmed().isEmpty() ? grp.album.trimmed() : grp.label.trimmed();
                // Inherit albumArtist and year only if homogeneous across the target album's existing tracks
                QSet<QString> artists, years;
                const QSet<QString> grpSet(grp.paths.begin(), grp.paths.end());
                for (const WizardFileRecord &r : m_categoryRecords) {
                    if (!grpSet.contains(r.path)) continue;
                    const QString aa = !r.albumArtist.trimmed().isEmpty() ? r.albumArtist.trimmed() : r.artist.trimmed();
                    if (!aa.isEmpty()) artists.insert(aa);
                    if (!r.year.trimmed().isEmpty()) years.insert(r.year.trimmed());
                }
                const QString homoArtist = (artists.size() == 1) ? *artists.constBegin() : QString();
                const QString homoYear = (years.size() == 1) ? *years.constBegin() : QString();
                const QString msg = tr("Set Album tag to \"%1\" for %n track(s)?", "", paths.size()).arg(targetAlbum);
                if (!FramelessDialog::askConfirmation(this, tr("Change Album Tag"), msg)) return;
                applyAudioTagOnDrop(paths, QStringLiteral("album"), targetAlbum, homoArtist, homoYear);
                return;
            }
            if (m_audioGroupView == AudioGroupView::Artist && grp.id.startsWith(QLatin1String("art:"))) {
                const QString targetArtist = grp.label.trimmed();
                const QString msg = tr("Set Artist tag to \"%1\" for %n track(s)?", "", paths.size()).arg(targetArtist);
                if (!FramelessDialog::askConfirmation(this, tr("Change Artist Tag"), msg)) return;
                applyAudioTagOnDrop(paths, QStringLiteral("artist"), targetArtist);
                return;
            }
            if (m_audioGroupView == AudioGroupView::Year && grp.id.startsWith(QLatin1String("yr:"))) {
                const QString targetYear = grp.label.trimmed();
                const QString msg = tr("Set Year tag to \"%1\" for %n track(s)?", "", paths.size()).arg(targetYear);
                if (!FramelessDialog::askConfirmation(this, tr("Change Year Tag"), msg)) return;
                applyAudioTagOnDrop(paths, QStringLiteral("year"), targetYear);
                return;
            }
        }
        return;
    }

    // 3. Generic categories (Documents / Video / Archives / Other)
    if (usesGenericSidebarCategory()) {
        for (const auto &grp : m_genericGroups) {
            if (grp.id != target) continue;
            if (m_genericGroupView == GenericGroupView::Folder) {
                const QString destFolder = (grp.id == QLatin1String("dir:__root__"))
                    ? m_currentFolder
                    : QDir(m_currentFolder).filePath(grp.id.mid(4));
                const QString msg = tr("Move %n file(s) into folder \"%1\"?", "", paths.size()).arg(grp.label);
                if (!FramelessDialog::askConfirmation(this, tr("Move Files to Folder"), msg)) return;
                moveFilesToFolderOnDrop(paths, destFolder, grp.label);
                return;
            }
            if (m_activeCategory == RenameCategoryFilter::Video) {
                if (m_genericGroupView == GenericGroupView::Year && grp.id.startsWith(QLatin1String("yr:"))) {
                    const QString yrStr = grp.id.mid(3).trimmed();
                    const int yr = yrStr.toInt();
                    if (yr <= 0) return;
                    const QString msg = tr("Set release year to \"%1\" for %n video(s)?\n\nThis will remux the video metadata using FFmpeg.", "", paths.size()).arg(yrStr);
                    if (!FramelessDialog::askConfirmation(this, tr("Change Video Year"), msg)) return;
                    applyVideoYearOnDrop(paths, yrStr, QDate(yr, 1, 1));
                    return;
                }
                if (m_genericGroupView == GenericGroupView::Primary && grp.id.startsWith(QLatin1String("ym:"))) {
                    const QString ymStr = grp.id.mid(3).trimmed();
                    const QDate dt = QDate::fromString(ymStr + QStringLiteral("-01"), QStringLiteral("yyyy-MM-dd"));
                    if (!dt.isValid()) return;
                    const QString msg = tr("Set date to \"%1\" for %n video(s)?\n\nThis will remux the video metadata using FFmpeg.", "", paths.size()).arg(grp.label);
                    if (!FramelessDialog::askConfirmation(this, tr("Change Video Date"), msg)) return;
                    applyVideoYearOnDrop(paths, QString::number(dt.year()), dt);
                    return;
                }
            }
        }
    }
}

void FolderOrganizeWizard::moveFilesToFolderOnDrop(const QStringList &paths, const QString &destFolder, const QString &destLabel)
{
    if (paths.isEmpty() || destFolder.isEmpty()) return;

    QDir destDir(destFolder);
    if (!destDir.exists() && !QDir().mkpath(destFolder)) {
        showThemedMessage(this, tr("Move Files Failed"),
            tr("Could not create destination folder:\n%1").arg(destFolder), true);
        return;
    }

    QString destCanon = QFileInfo(destFolder).canonicalFilePath();
    if (destCanon.isEmpty()) destCanon = QDir::cleanPath(destFolder);

    QHash<QString, QString> movedMap;
    QStringList errors;

    for (const QString &srcPath : paths) {
        const QFileInfo srcFi(srcPath);
        if (!srcFi.exists()) continue;

        QString srcDirCanon = QFileInfo(srcFi.absolutePath()).canonicalFilePath();
        if (srcDirCanon.isEmpty()) srcDirCanon = QDir::cleanPath(srcFi.absolutePath());
        if (srcDirCanon == destCanon) continue;

        // Pick a collision-safe filename inside destFolder
        QString candidate = destDir.filePath(srcFi.fileName());
        if (QFileInfo::exists(candidate)) {
            const QString base = srcFi.completeBaseName();
            const QString ext = srcFi.suffix();
            for (int n = 1; n < 10000; ++n) {
                const QString altName = ext.isEmpty()
                    ? QStringLiteral("%1 (%2)").arg(base).arg(n)
                    : QStringLiteral("%1 (%2).%3").arg(base).arg(n).arg(ext);
                const QString altPath = destDir.filePath(altName);
                if (!QFileInfo::exists(altPath)) {
                    candidate = altPath;
                    break;
                }
            }
        }

        bool ok = QFile::rename(srcPath, candidate);
        if (!ok) {
            if (QFile::copy(srcPath, candidate)) {
                if (QFile::remove(srcPath)) {
                    ok = true;
                } else {
                    QFile::remove(candidate);
                }
            }
        }

        if (ok) {
            movedMap.insert(srcPath, candidate);
        } else {
            errors << srcFi.fileName();
        }
    }

    if (movedMap.isEmpty()) {
        if (!errors.isEmpty()) {
            showThemedMessage(this, tr("Move Files Failed"),
                tr("Could not move %1 file(s) to \"%2\":\n• %3")
                    .arg(errors.size()).arg(destLabel, errors.mid(0, 8).join(QStringLiteral("\n• "))),
                true);
        }
        return;
    }

    // Re-key all in-memory records, active working lists, inventory, and thumbnail cache
    auto remapList = [&movedMap](QStringList &list) {
        for (QString &p : list) {
            auto it = movedMap.constFind(p);
            if (it != movedMap.constEnd()) p = it.value();
        }
    };
    remapList(m_activeWorkingFiles);
    remapList(m_activeCategoryAllFiles);
    remapList(m_activeSubcatFiles);
    for (auto it = m_inventoryByCategory.begin(); it != m_inventoryByCategory.end(); ++it) {
        remapList(it.value());
    }
    for (WizardFileRecord &rec : m_categoryRecords) {
        auto it = movedMap.constFind(rec.path);
        if (it != movedMap.constEnd()) {
            rec.path = it.value();
            const QFileInfo nfi(rec.path);
            rec.parentDirPath = QDir::cleanPath(nfi.absolutePath());
            rec.parentDirName = QFileInfo(rec.parentDirPath).fileName();
        }
    }
    for (auto it = movedMap.constBegin(); it != movedMap.constEnd(); ++it) {
        auto cacheIt = m_thumbCache.find(it.key());
        if (cacheIt != m_thumbCache.end()) {
            const QPixmap pix = cacheIt.value();
            m_thumbCache.erase(cacheIt);
            m_thumbCache.insert(it.value(), pix);
        }
    }

    if (m_activeCategory == RenameCategoryFilter::Images) {
        rebuildPhotoEvents();
    } else if (m_activeCategory == RenameCategoryFilter::Audio) {
        rebuildAudioGroups();
    } else if (usesGenericSidebarCategory()) {
        rebuildGenericGroups();
    }
    refreshGroupSavePreview();
    if (m_onFolderModified) m_onFolderModified();

    if (!errors.isEmpty()) {
        showThemedMessage(this, tr("Move Completed with Warnings"),
            tr("Moved %1 file(s) to \"%2\", but %3 failed:\n• %4")
                .arg(movedMap.size()).arg(destLabel).arg(errors.size())
                .arg(errors.mid(0, 8).join(QStringLiteral("\n• "))),
            true);
    }
}

void FolderOrganizeWizard::applyAudioTagOnDrop(const QStringList &paths, const QString &fieldKind,
                                               const QString &primaryValue,
                                               const QString &extraAlbumArtist,
                                               const QString &extraYear)
{
    if (paths.isEmpty() || primaryValue.isEmpty()) return;

    // Filter to actual audio files (skip non-audio extras if any)
    QStringList audioPaths;
    audioPaths.reserve(paths.size());
    for (const QString &p : paths) {
        if (FolderStudioEngine::isAudioExtension(QFileInfo(p).suffix().toLower())) {
            audioPaths.append(p);
        }
    }
    if (audioPaths.isEmpty()) return;

    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    m_isBusy = true;
    updatePlanSummary();
    setWizardStatus(true, tr("Updating audio tags (0/%1)...").arg(audioPaths.size()));

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, audioPaths, fieldKind, primaryValue, extraAlbumArtist, extraYear]() {
        QStringList updatedPaths;
        QStringList errors;
        const int total = audioPaths.size();

        for (int idx = 0; idx < total; ++idx) {
            if (!alive->load(std::memory_order_acquire) || cancel->load(std::memory_order_relaxed)) break;
            const QString &p = audioPaths.at(idx);

            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, idx, total]() {
                    if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                    rawSelf->setWizardStatus(true, tr("Updating audio tags (%1/%2)...").arg(idx + 1).arg(total));
                }, Qt::QueuedConnection);
            }

            AudioMetadata meta = AudioProcessor::readMetadata(p);
            if (fieldKind == QLatin1String("album")) {
                meta.album = primaryValue;
                if (!extraAlbumArtist.isEmpty()) meta.albumArtist = extraAlbumArtist;
                if (!extraYear.isEmpty()) meta.year = extraYear;
            } else if (fieldKind == QLatin1String("artist")) {
                meta.artist = primaryValue;
                meta.albumArtist = primaryValue;
            } else if (fieldKind == QLatin1String("year")) {
                meta.year = primaryValue;
            }

            if (AudioProcessor::writeMetadata(p, meta)) {
                updatedPaths.append(p);
            } else {
                errors << QFileInfo(p).fileName();
            }
        }

        QVector<WizardFileRecord> rescanned;
        if (!updatedPaths.isEmpty() && alive->load(std::memory_order_acquire) && !cancel->load(std::memory_order_relaxed)) {
            rescanned = FolderStudioEngine::scanCategoryFileRecords(updatedPaths, RenameCategoryFilter::Audio, *cancel);
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, updatedPaths, errors, rescanned]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                rawSelf->setWizardStatus(false, QString());
                if (!rawSelf->m_pages || rawSelf->m_pages->currentIndex() != 1) return;

                if (!updatedPaths.isEmpty()) {
                    QHash<QString, WizardFileRecord> byPath;
                    for (const WizardFileRecord &r : rescanned) byPath.insert(r.path, r);
                    for (WizardFileRecord &r : rawSelf->m_categoryRecords) {
                        auto it = byPath.constFind(r.path);
                        if (it != byPath.constEnd()) r = it.value();
                    }
                    rawSelf->rebuildAudioGroups();
                    rawSelf->refreshGroupSavePreview();
                    if (rawSelf->m_onFolderModified) rawSelf->m_onFolderModified();
                } else {
                    rawSelf->updatePlanSummary();
                }

                if (!errors.isEmpty()) {
                    showThemedMessage(rawSelf, tr("Audio Tagging Warnings"),
                        tr("Updated %1 track(s), but %2 failed:\n• %3")
                            .arg(updatedPaths.size()).arg(errors.size())
                            .arg(errors.mid(0, 6).join(QStringLiteral("\n• "))),
                        true);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::applyVideoYearOnDrop(const QStringList &paths, const QString &targetYear, const QDate &targetDate)
{
    if (paths.isEmpty() || targetYear.isEmpty() || !targetDate.isValid()) return;

    if (!AudioProcessor::isFfmpegAvailable()) {
        showThemedMessage(this, tr("FFmpeg Required"),
            tr("Writing video metadata requires FFmpeg.\n\nInstall it with your package manager:\n"
               "• Debian/Ubuntu: sudo apt install ffmpeg\n"
               "• Arch Linux: sudo pacman -S ffmpeg\n"
               "• Fedora: sudo dnf install ffmpeg\n"
               "• openSUSE: sudo zypper install ffmpeg"), true);
        return;
    }

    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    m_isBusy = true;
    if (m_btnEditVideoTags) m_btnEditVideoTags->setEnabled(false);
    updatePlanSummary();
    setWizardStatus(true, tr("Updating video date (0/%1)...").arg(paths.size()));

    const QString metaDateStr = (m_genericGroupView == GenericGroupView::Primary)
        ? targetDate.toString(QStringLiteral("yyyy-MM-dd"))
        : targetYear;
    const QString creationTimeStr = targetDate.toString(QStringLiteral("yyyy-MM-dd")) + QStringLiteral("T12:00:00Z");

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, paths, metaDateStr, creationTimeStr]() {
        int updated = 0;
        QStringList errors;
        const int total = paths.size();

        for (int idx = 0; idx < total; ++idx) {
            if (!alive->load(std::memory_order_acquire) || cancel->load(std::memory_order_relaxed)) break;
            const QString &srcPath = paths.at(idx);
            const QFileInfo fi(srcPath);
            if (!fi.exists()) continue;

            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, idx, total]() {
                    if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                    rawSelf->setWizardStatus(true, tr("Updating video date (%1/%2)...").arg(idx + 1).arg(total));
                }, Qt::QueuedConnection);
            }

            const QDateTime origMtime = fi.lastModified();
            const QString tmpPath = fi.absolutePath() + QStringLiteral("/.bubez_vdate_%1_%2.%3")
                .arg(QCoreApplication::applicationPid()).arg(idx).arg(fi.suffix());

            const QStringList args = {
                QStringLiteral("-y"), QStringLiteral("-v"), QStringLiteral("error"),
                QStringLiteral("-i"), srcPath,
                QStringLiteral("-map"), QStringLiteral("0"),
                QStringLiteral("-c"), QStringLiteral("copy"),
                QStringLiteral("-metadata"), QStringLiteral("date=%1").arg(metaDateStr),
                QStringLiteral("-metadata"), QStringLiteral("creation_time=%1").arg(creationTimeStr),
                tmpPath
            };

            QProcess proc;
            proc.start(QStringLiteral("ffmpeg"), args);
            bool finished = false;
            bool aborted = false;
            for (int waitMs = 0; waitMs < 30000; waitMs += 250) {
                if (proc.waitForFinished(250)) { finished = true; break; }
                if (!alive->load(std::memory_order_acquire) || cancel->load(std::memory_order_relaxed)) {
                    aborted = true;
                    break;
                }
            }
            if (!finished) {
                proc.kill();
                proc.waitForFinished(1000);
                QFile::remove(tmpPath);
                if (aborted) break;
                errors << tr("%1: %2").arg(fi.fileName(), tr("ffmpeg timed out"));
                continue;
            }
            if (!alive->load(std::memory_order_acquire) || cancel->load(std::memory_order_relaxed)) {
                QFile::remove(tmpPath);
                break;
            }

            if (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0 &&
                QFileInfo::exists(tmpPath) && QFileInfo(tmpPath).size() > 0) {
                if (origMtime.isValid()) {
                    QFile tf(tmpPath);
                    if (tf.open(QIODevice::ReadWrite)) {
                        tf.setFileTime(origMtime, QFileDevice::FileModificationTime);
                        tf.close();
                    }
                }
                const QByteArray tmpEnc = QFile::encodeName(tmpPath);
                const QByteArray srcEnc = QFile::encodeName(srcPath);
                if (::rename(tmpEnc.constData(), srcEnc.constData()) == 0) {
                    ++updated;
                } else {
                    QFile::remove(tmpPath);
                    errors << tr("Could not replace %1").arg(fi.fileName());
                }
            } else {
                QFile::remove(tmpPath);
                const QString stderrStr = QString::fromUtf8(proc.readAllStandardError()).trimmed();
                errors << tr("%1: %2").arg(fi.fileName(), stderrStr.isEmpty() ? tr("ffmpeg failed") : stderrStr.left(120));
            }
        }

        QVector<WizardFileRecord> rescanned;
        if (updated > 0 && alive->load(std::memory_order_acquire) && !cancel->load(std::memory_order_relaxed)) {
            rescanned = FolderStudioEngine::scanCategoryFileRecords(paths, RenameCategoryFilter::Video, *cancel);
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, updated, errors, rescanned]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                rawSelf->setWizardStatus(false, QString());
                if (rawSelf->m_btnEditVideoTags) rawSelf->m_btnEditVideoTags->setEnabled(true);
                if (!rawSelf->m_pages || rawSelf->m_pages->currentIndex() != 1) return;

                if (updated > 0) {
                    QHash<QString, WizardFileRecord> byPath;
                    for (const WizardFileRecord &r : rescanned) byPath.insert(r.path, r);
                    for (WizardFileRecord &r : rawSelf->m_categoryRecords) {
                        auto it = byPath.constFind(r.path);
                        if (it != byPath.constEnd()) r = it.value();
                    }
                    rawSelf->rebuildGenericGroups();
                    rawSelf->refreshGroupSavePreview();
                    if (rawSelf->m_onFolderModified) rawSelf->m_onFolderModified();
                } else {
                    rawSelf->updatePlanSummary();
                }

                if (!errors.isEmpty()) {
                    showThemedMessage(rawSelf, tr("Video Tagging Warnings"),
                        tr("Updated %1 video(s).\n\nErrors:\n%2").arg(updated).arg(errors.mid(0, 6).join(QLatin1Char('\n'))), true);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::trashWorkingFiles(const QStringList &paths)
{
    if (paths.isEmpty() || m_isBusy) return;

    if (!m_skipTrashConfirmInSession) {
        const QString prompt = paths.size() == 1
            ? tr("Move \"%1\" to the system Trash?").arg(QFileInfo(paths.first()).fileName())
            : tr("Move %1 selected file(s) to the system Trash?").arg(paths.size());

        bool skipFuture = false;
        if (!askThemedConfirm(this, tr("Move to Trash"), prompt, tr("Move to Trash"), true, false, &skipFuture)) {
            return;
        }
        if (skipFuture) m_skipTrashConfirmInSession = true;
    }

    int trashed = 0;
    QStringList errors;
    FolderStudioEngine::trashItems(paths, &trashed, &errors);
    if (!errors.isEmpty()) {
        showThemedMessage(this, tr("Trash Completed with Warnings"),
            tr("Moved %1 file(s) to Trash.\n\nErrors:\n%2").arg(trashed).arg(errors.mid(0, 8).join(QLatin1Char('\n'))), true);
    }

    QSet<QString> removedSet;
    for (const QString &p : paths) {
        if (!QFileInfo::exists(p)) {
            removedSet.insert(p);
            m_thumbCache.remove(p);
        }
    }

    QVector<WizardFileRecord> remainingRecords;
    remainingRecords.reserve(m_categoryRecords.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (!removedSet.contains(r.path) && QFileInfo::exists(r.path)) remainingRecords.append(r);
    }
    m_categoryRecords = std::move(remainingRecords);

    auto prune = [&removedSet](QStringList &list) {
        QStringList kept;
        for (const QString &p : list) {
            if (!removedSet.contains(p) && QFileInfo::exists(p)) kept.append(p);
        }
        list = std::move(kept);
    };
    prune(m_activeCategoryAllFiles);
    prune(m_activeSubcatFiles);
    prune(m_activeWorkingFiles);
    // Prune the macro-category inventory in-place so unselected subcategories are preserved
    prune(m_inventoryByCategory[static_cast<int>(m_activeCategory)]);

    if (m_onFolderModified) m_onFolderModified();

    if (m_categoryRecords.isEmpty()) {
        enterFinalSummaryStep();
        return;
    }

    rebuildPhotoEvents();
    rebuildAudioGroups();
    rebuildGenericGroups();
    refreshGroupModeOptions();
    updateHeaderBreadcrumb();
    refreshGroupSavePreview();
    runBackgroundDuplicatesCheck();
}

void FolderOrganizeWizard::runAutoOrganizeAudio()
{
    if (m_isBusy || m_activeCategory != RenameCategoryFilter::Audio || m_audioGroups.isEmpty()) return;

    // Helper: move a file safely (atomic rename first, verified copy+remove fallback across filesystems)
    auto moveFileSafely = [](const QString &src, const QString &dst) -> bool {
        if (QFile::rename(src, dst)) return true;
        if (!QFile::copy(src, dst)) return false;
        if (QFileInfo(dst).size() != QFileInfo(src).size()) {
            QFile::remove(dst);
            return false;
        }
        return QFile::remove(src);
    };

    enum class ReviewCategory {
        None,
        CoverOnly,
        Tags,
        NetworkOrCue
    };

    struct AutoFixWorkItem {
        AudioGroupCluster group;
        QString cuePath;
        QStringList currentPaths;
        CueValidationResult cueValidation;
        AudioTagDialog::AutoFixProposal proposal;
        bool analyzed = false;
        bool applied = false;
        bool approveTags = false;
        bool approveCover = false;
        bool approveCueSplit = false;
        int suggestedSection = 2; ///< 2 = Tags, 3 = Cover
        bool needsReview = false;
        bool isNetworkError = false;
        ReviewCategory reviewCat = ReviewCategory::None;
    };

    QList<AutoFixWorkItem> workQueue;
    QStringList allAudioPaths;
    int cueCandidateCount = 0;
    int incompleteTagCoverCount = 0;

    for (const AudioGroupCluster &g : m_audioGroups) {
        allAudioPaths.append(g.paths);
        // Obey the Director's 3-dot verdict (zero duplicate heuristics)
        const bool tagNeedsWork = (g.tagHealth != AudioHealthLevel::Good) || g.hasMixedAlbumTags;
        const bool coverNeedsWork = (g.coverHealth != AudioHealthLevel::Good);
        const bool fileNeedsWork = (g.fileHealth != AudioHealthLevel::Good);
        const QString cuePath = g.cuePresent ? g.cuePath : QString();
        if (!cuePath.isEmpty()) ++cueCandidateCount;
        if (tagNeedsWork || coverNeedsWork || fileNeedsWork) ++incompleteTagCoverCount;
        if (tagNeedsWork || coverNeedsWork || fileNeedsWork || !cuePath.isEmpty()) {
            AutoFixWorkItem wi;
            wi.group = g;
            wi.cuePath = cuePath;
            wi.currentPaths = g.paths;
            wi.cueValidation.valid = g.cueValid;
            wi.cueValidation.trackCount = g.cueTrackCount;
            wi.cueValidation.isCompilation = g.cueIsCompilation;
            wi.cueValidation.needsArtistSupervision = g.cueNeedsSupervision;
            wi.cueValidation.warnings = g.cueWarnings;
            workQueue.append(std::move(wi));
        }
    }

    if (workQueue.isEmpty()) {
        // Every music folder already has aligned tags and cover art -> jump directly to Save Planner!
        openSavePlannerStep(allAudioPaths);
        return;
    }

    // Two-phase safe Auto-Fix dialog:
    // Phase 1: Dry-run analysis (CUE pre-validation, existing-tag sanity, 100%-confidence lookup, cover discovery) — zero writes.
    // Review: Proposals table (Before -> After + checkboxes) + Visual Cover Carousel (check every cover before embedding).
    // Phase 2: Apply ONLY user-approved changes + optional file/folder renaming -> Proceed to Save Planner.
    FramelessDialog dlg(this);
    dlg.setWindowTitle(tr("Auto-Fix Audio Library - BubezView"));
    dlg.setMinimumSize(780, 560);
    dlg.resize(860, 620);

    const bool isDark = ThemeManager::isDarkTheme();
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
    const QString subCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString panelBg = isDark
        ? (preset == ThemePreset::ZincGray ? QStringLiteral("#26272a") : QStringLiteral("#1e2226"))
        : QStringLiteral("#ffffff");
    const QString borderCol = isDark ? QStringLiteral("#353b44") : QStringLiteral("#cbd5e1");
    const QString btnBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#f1f5f9");
    const QString btnHover = isDark ? QStringLiteral("#353b44") : QStringLiteral("#e2e8f0");
    const QString accentSolid = (preset == ThemePreset::ZincGray) ? QStringLiteral("#2563eb") : QStringLiteral("#0284c7");
    const QString accentHover = (preset == ThemePreset::ZincGray) ? QStringLiteral("#1d4ed8") : QStringLiteral("#0369a1");
    const QColor colOk = isDark ? QColor(QStringLiteral("#4ade80")) : QColor(QStringLiteral("#15803d"));
    const QColor colWarn = isDark ? QColor(QStringLiteral("#fbbf24")) : QColor(QStringLiteral("#b45309"));
    const QColor colTagWarn = isDark ? QColor(QStringLiteral("#fb923c")) : QColor(QStringLiteral("#c2410c"));
    const QColor colErr = isDark ? QColor(QStringLiteral("#f87171")) : QColor(QStringLiteral("#b91c1c"));
    const QColor colMuted = isDark ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#64748b"));

    dlg.setStyleSheet(QStringLiteral(
        "QLabel { color: %1; }"
        "QCheckBox { color: %1; spacing: 6px; font-size: 12px; }"
        "QTreeWidget { background-color: %2; color: %1; border: 1px solid %3; border-radius: 6px; font-size: 12px; }"
        "QTreeWidget::item { padding: 4px 6px; }"
        "QHeaderView::section { background-color: %4; color: %5; border: none; border-bottom: 1px solid %3; padding: 6px 8px; font-weight: bold; font-size: 11px; }"
        "QProgressBar { background-color: %2; border: 1px solid %3; border-radius: 6px; text-align: center; color: %1; height: 18px; font-size: 11px; }"
        "QProgressBar::chunk { background-color: %6; border-radius: 5px; }"
        "QPushButton { background-color: %4; color: %1; border: 1px solid %3; border-radius: 6px; padding: 6px 14px; font-size: 12px; }"
        "QPushButton:hover { background-color: %7; border-color: %6; }"
        "QPushButton:disabled { opacity: 0.5; }")
        .arg(textCol, panelBg, borderCol, btnBg, subCol, accentSolid, btnHover));

    QVBoxLayout *rootLay = dlg.contentLayout();
    rootLay->setContentsMargins(8, 6, 8, 8);
    rootLay->setSpacing(8);

    // 1. Summary Header
    QStringList summaryParts;
    if (cueCandidateCount > 0) {
        summaryParts << tr("%1 CUE album(s)").arg(cueCandidateCount);
    }
    if (incompleteTagCoverCount > 0) {
        summaryParts << tr("%1 folder(s) to check").arg(incompleteTagCoverCount);
    }
    auto *lblSummary = new QLabel(
        tr("Safe 2-Phase Auto-Fix (%1 folder(s): %2) — nothing is written until you approve.")
            .arg(workQueue.size())
            .arg(summaryParts.join(QStringLiteral(" • "))),
        &dlg);
    lblSummary->setWordWrap(true);
    QFont fSum = lblSummary->font();
    fSum.setBold(true);
    fSum.setPointSize(10);
    lblSummary->setFont(fSum);
    rootLay->addWidget(lblSummary);

    // 2. Options row (optional file/folder rename + CUE split)
    auto *optsLay = new QHBoxLayout();
    optsLay->setSpacing(14);
    QCheckBox *chkSplitCue = nullptr;
    if (cueCandidateCount > 0) {
        chkSplitCue = new QCheckBox(tr("Split validated CUE albums (backup in _CUE_Backup)"), &dlg);
        chkSplitCue->setChecked(true);
        optsLay->addWidget(chkSplitCue);
    }
    auto *chkRenameGeneric = new QCheckBox(tr("Rename generic filenames (01 - Title)"), &dlg);
    chkRenameGeneric->setChecked(false);
    optsLay->addWidget(chkRenameGeneric);

    auto *chkRenameFolder = new QCheckBox(tr("Also rename album folders"), &dlg);
    chkRenameFolder->setChecked(false);
    optsLay->addWidget(chkRenameFolder);
    optsLay->addStretch();
    rootLay->addLayout(optsLay);

    // 3. Progress bar & live status line
    auto *progressBar = new QProgressBar(&dlg);
    progressBar->setRange(0, workQueue.size());
    progressBar->setValue(0);
    rootLay->addWidget(progressBar);

    auto *lblLiveStatus = new QLabel(
        tr("Step 1: Click 'Analyze Library' to validate CUEs, inspect existing tags, and preview 100%-confidence matches & covers without modifying any files."),
        &dlg);
    lblLiveStatus->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(subCol));
    lblLiveStatus->setWordWrap(true);
    rootLay->addWidget(lblLiveStatus);

    // 3b. View switcher & filter pills (revealed once analysis completes)
    auto *reviewToolsWidget = new QWidget(&dlg);
    reviewToolsWidget->setAutoFillBackground(false);
    reviewToolsWidget->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *reviewToolsLay = new QHBoxLayout(reviewToolsWidget);
    reviewToolsLay->setContentsMargins(0, 0, 0, 0);
    reviewToolsLay->setSpacing(6);

    auto makePill = [&](const QString &text) -> QPushButton * {
        auto *b = new QPushButton(text, reviewToolsWidget);
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(26);
        b->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 13px; padding: 2px 11px; font-size: 11px; font-weight: bold; }"
            "QPushButton:hover { background-color: %4; border-color: %5; }"
            "QPushButton:checked { background-color: %5; color: #ffffff; border-color: %5; }")
            .arg(btnBg, textCol, borderCol, btnHover, accentSolid));
        return b;
    };

    auto *btnTabProposals = makePill(tr("Proposals"));
    btnTabProposals->setChecked(true);
    auto *btnTabCovers = makePill(tr("Cover Carousel (0)"));
    reviewToolsLay->addWidget(btnTabProposals);
    reviewToolsLay->addWidget(btnTabCovers);

    auto *sep = new QFrame(reviewToolsWidget);
    sep->setFrameShape(QFrame::VLine);
    sep->setStyleSheet(QStringLiteral("color: %1;").arg(borderCol));
    reviewToolsLay->addWidget(sep);

    auto *btnFilterAll = makePill(tr("All"));
    btnFilterAll->setChecked(true);
    auto *btnFilterReview = makePill(tr("Needs Review"));
    auto *btnFilterReady = makePill(tr("100% Ready"));
    reviewToolsLay->addWidget(btnFilterAll);
    reviewToolsLay->addWidget(btnFilterReview);
    reviewToolsLay->addWidget(btnFilterReady);
    reviewToolsLay->addStretch();
    reviewToolsWidget->setVisible(false);
    rootLay->addWidget(reviewToolsWidget);

    // 4. Stacked main area: Page 0 = Proposals Tree, Page 1 = Visual Cover Carousel Grid
    auto *viewStack = new QStackedWidget(&dlg);

    auto *tree = new QTreeWidget(&dlg);
    tree->setColumnCount(4);
    tree->setHeaderLabels({tr("Approve / Album"), tr("Proposal / Before → After"), tr("Status"), tr("Manual")});
    tree->setRootIsDecorated(false);
    tree->setUniformRowHeights(false);
    tree->setSelectionMode(QAbstractItemView::NoSelection);
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    tree->header()->resizeSection(0, 235);
    tree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(2, QHeaderView::Interactive);
    tree->header()->resizeSection(2, 185);
    tree->header()->setSectionResizeMode(3, QHeaderView::Fixed);
    tree->header()->resizeSection(3, 96);
    viewStack->addWidget(tree);

    auto *coverScroll = new QScrollArea(&dlg);
    coverScroll->setWidgetResizable(true);
    coverScroll->setFrameShape(QFrame::NoFrame);
    auto *coverHost = new QWidget(coverScroll);
    auto *coverGrid = new QGridLayout(coverHost);
    coverGrid->setContentsMargins(6, 6, 6, 6);
    coverGrid->setSpacing(10);
    coverScroll->setWidget(coverHost);
    viewStack->addWidget(coverScroll);

    rootLay->addWidget(viewStack, 1);

    QVector<QTreeWidgetItem *> rowItems;
    rowItems.reserve(workQueue.size());
    for (int i = 0; i < workQueue.size(); ++i) {
        const auto &item = workQueue.at(i);
        auto *row = new QTreeWidgetItem(tree);
        QString label = item.group.label;
        if (!item.group.extraFolderPaths.isEmpty()) {
            label += QStringLiteral("  (+%1 extra)").arg(item.group.extraFolderPaths.size());
        }
        row->setText(0, label);
        row->setToolTip(0, item.group.sourceFolder);
        row->setText(1, !item.cuePath.isEmpty() ? tr("CUE album — will validate before splitting") : tr("Waiting for dry-run analysis"));
        row->setForeground(1, colMuted);
        row->setText(2, tr("Queued"));
        row->setForeground(2, colMuted);
        rowItems.append(row);
    }

    // 5. Bottom action bar
    auto *btnLay = new QHBoxLayout();
    btnLay->setSpacing(10);

    auto *btnStop = new QPushButton(tr("Stop"), &dlg);
    btnStop->setCursor(Qt::PointingHandCursor);
    btnStop->setVisible(false);

    auto *btnClose = new QPushButton(tr("Cancel"), &dlg);
    btnClose->setCursor(Qt::PointingHandCursor);

    auto *btnAnalyze = new QPushButton(tr("Analyze Library"), &dlg);
    btnAnalyze->setCursor(Qt::PointingHandCursor);
    btnAnalyze->setIconSize(QSize(15, 15));
    btnAnalyze->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Search, Qt::white, 15));
    btnAnalyze->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; font-weight: bold; border-radius: 6px; padding: 7px 16px; }"
        "QPushButton:hover { background-color: %2; }").arg(accentSolid, accentHover));

    auto *btnReviewManual = new QPushButton(tr("Review Manual (0)"), &dlg);
    btnReviewManual->setCursor(Qt::PointingHandCursor);
    btnReviewManual->setVisible(false);
    btnReviewManual->setIconSize(QSize(15, 15));
    btnReviewManual->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Edit, Qt::white, 15));
    btnReviewManual->setToolTip(tr("Step through all folders needing manual review or supervision one by one"));
    btnReviewManual->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; font-weight: bold; border-radius: 6px; padding: 7px 16px; }"
        "QPushButton:hover { background-color: %2; }").arg(accentSolid, accentHover));

    auto *btnApplyApproved = new QPushButton(tr("Apply Approved (0)"), &dlg);
    btnApplyApproved->setCursor(Qt::PointingHandCursor);
    btnApplyApproved->setVisible(false);
    btnApplyApproved->setIconSize(QSize(15, 15));
    btnApplyApproved->setIcon(VectorIcons::createDuotoneUiIcon(VectorIcons::UiIcon::Check, Qt::white, 15));
    btnApplyApproved->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: #16a34a; color: #ffffff; border: 1px solid #16a34a; font-weight: bold; border-radius: 6px; padding: 7px 16px; }"
        "QPushButton:hover { background-color: #22c55e; }"));

    btnLay->addWidget(btnStop);
    btnLay->addStretch();
    btnLay->addWidget(btnClose);
    btnLay->addWidget(btnAnalyze);
    btnLay->addWidget(btnReviewManual);
    btnLay->addWidget(btnApplyApproved);
    rootLay->addLayout(btnLay);

    bool isRunning = false;
    bool stopRequested = false;
    int activeFilterMode = 0; // 0 = All, 1 = Needs Review, 2 = 100% Ready
    QStringList touchedPaths;

    QPointer<FolderOrganizeWizard> selfGuard(this);
    QPointer<FramelessDialog> dlgGuard(&dlg);

    auto updateApplyButtonCount = [&]() {
        int approvedCount = 0;
        int manualReviewCount = 0;
        for (const auto &wi : workQueue) {
            if (!wi.applied && (wi.approveTags || wi.approveCover || wi.approveCueSplit)) {
                ++approvedCount;
            }
            if (!wi.applied && wi.needsReview) {
                ++manualReviewCount;
            }
        }
        btnApplyApproved->setText(tr("Apply Approved (%1)").arg(approvedCount));
        btnApplyApproved->setEnabled(approvedCount > 0 && !isRunning);
        btnReviewManual->setText(tr("Review Manual (%1)").arg(manualReviewCount));
        btnReviewManual->setVisible(reviewToolsWidget->isVisible() && manualReviewCount > 0);
        btnReviewManual->setEnabled(manualReviewCount > 0 && !isRunning);
    };

    auto applyRowFilter = [&]() {
        for (int i = 0; i < workQueue.size(); ++i) {
            const auto &wi = workQueue[i];
            bool visible = true;
            if (activeFilterMode == 1) {
                visible = wi.needsReview;
            } else if (activeFilterMode == 2) {
                visible = !wi.needsReview && !wi.applied && (wi.approveTags || wi.approveCover || wi.approveCueSplit);
            }
            rowItems[i]->setHidden(!visible);
        }
    };

    std::function<void()> rebuildCoverCarousel;

    auto attachManualButton = [&](int idx, const QString &label, int targetSection) {
        auto *cell = new QWidget(tree);
        auto *cLay = new QHBoxLayout(cell);
        cLay->setContentsMargins(2, 2, 2, 2);
        cLay->setSpacing(0);
        auto *btn = new QPushButton(label, cell);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setFixedHeight(24);
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 1px 8px; font-size: 11px; }"
            "QPushButton:hover { background-color: %4; border-color: %5; }")
            .arg(btnBg, textCol, borderCol, btnHover, accentSolid));
        connect(btn, &QPushButton::clicked, &dlg, [&, idx]() {
            if (!selfGuard || !dlgGuard || isRunning) return;
            const auto &grp = workQueue[idx].group;
            const bool coverOnlyIssue = (workQueue[idx].suggestedSection == 3)
                && (grp.tagHealth == AudioHealthLevel::Good)
                && !grp.hasMixedAlbumTags
                && (grp.fileHealth == AudioHealthLevel::Good);
            const QString stagedCov = (workQueue[idx].proposal.coverFound && !workQueue[idx].applied)
                ? workQueue[idx].proposal.proposedCoverPath : QString();
            const bool saved = openAudioTagEditor(workQueue[idx].currentPaths, true, coverOnlyIssue ? 3 : 0, &dlg, stagedCov);
            if (!selfGuard || !dlgGuard) return;
            if (saved) {
                workQueue[idx].applied = true;
                workQueue[idx].needsReview = false;
                workQueue[idx].approveTags = false;
                workQueue[idx].approveCover = false;
                rowItems[idx]->setCheckState(0, Qt::Unchecked);
                rowItems[idx]->setFlags(rowItems[idx]->flags() & ~Qt::ItemIsUserCheckable);
                rowItems[idx]->setText(2, tr("Manually fixed"));
                rowItems[idx]->setForeground(2, colOk);
                tree->setItemWidget(rowItems[idx], 3, nullptr);
                updateApplyButtonCount();
                if (rebuildCoverCarousel) rebuildCoverCarousel();
                applyRowFilter();
            }
        });
        cLay->addWidget(btn);
        tree->setItemWidget(rowItems[idx], 3, cell);
    };

    rebuildCoverCarousel = [&]() {
        while (QLayoutItem *li = coverGrid->takeAt(0)) {
            if (QWidget *w = li->widget()) w->deleteLater();
            delete li;
        }
        int coverCards = 0;
        const int cols = 4;
        for (int i = 0; i < workQueue.size(); ++i) {
            const auto &wi = workQueue[i];
            if (wi.applied || !wi.proposal.coverFound || wi.proposal.proposedCoverPath.isEmpty()) continue;

            auto *card = new QFrame(coverHost);
            card->setStyleSheet(QStringLiteral(
                "QFrame { background-color: %1; border: 1.5px solid %2; border-radius: 10px; }")
                .arg(panelBg, wi.proposal.coverIsOnline ? QStringLiteral("#f59e0b") : borderCol));
            auto *vLay = new QVBoxLayout(card);
            vLay->setContentsMargins(8, 8, 8, 8);
            vLay->setSpacing(5);

            auto *lblThumb = new QLabel(card);
            lblThumb->setFixedSize(124, 124);
            lblThumb->setAlignment(Qt::AlignCenter);
            lblThumb->setStyleSheet(QStringLiteral("background: %1; border-radius: 6px;").arg(btnBg));
            QPixmap pm(wi.proposal.proposedCoverPath);
            if (!pm.isNull()) {
                lblThumb->setPixmap(pm.scaled(124, 124, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            } else {
                lblThumb->setText(tr("No preview"));
            }
            vLay->addWidget(lblThumb, 0, Qt::AlignCenter);

            const QString albumTitle = !wi.proposal.proposedAlbum.isEmpty() ? wi.proposal.proposedAlbum : wi.group.label;
            auto *lblAlbum = new QLabel(albumTitle, card);
            lblAlbum->setToolTip(wi.group.label);
            lblAlbum->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 11px; border: none;"));
            lblAlbum->setWordWrap(false);
            lblAlbum->setMaximumWidth(150);
            vLay->addWidget(lblAlbum);

            const QString srcTag = wi.proposal.coverIsOnline ? tr("Online") : tr("Local");
            const QString szStr = wi.proposal.proposedCoverSize.isValid()
                ? QStringLiteral("%1×%2 • %3").arg(wi.proposal.proposedCoverSize.width()).arg(wi.proposal.proposedCoverSize.height()).arg(srcTag)
                : srcTag;
            auto *lblMeta = new QLabel(szStr, card);
            lblMeta->setStyleSheet(QStringLiteral("color: %1; font-size: 10.5px; font-weight: bold; border: none;")
                .arg(wi.proposal.coverIsOnline ? QStringLiteral("#f59e0b") : subCol));
            vLay->addWidget(lblMeta);

            auto *foot = new QHBoxLayout();
            foot->setSpacing(4);
            auto *chkCov = new QCheckBox(tr("Approve"), card);
            chkCov->setChecked(wi.approveCover);
            connect(chkCov, &QCheckBox::toggled, &dlg, [&, i](bool checked) {
                workQueue[i].approveCover = checked;
                const bool anyApp = workQueue[i].approveTags || workQueue[i].approveCover || workQueue[i].approveCueSplit;
                if (rowItems[i]->flags() & Qt::ItemIsUserCheckable) {
                    tree->blockSignals(true);
                    rowItems[i]->setCheckState(0, anyApp ? Qt::Checked : Qt::Unchecked);
                    tree->blockSignals(false);
                }
                updateApplyButtonCount();
            });
            foot->addWidget(chkCov, 1);

            auto *btnChange = new QPushButton(tr("Change"), card);
            btnChange->setCursor(Qt::PointingHandCursor);
            btnChange->setFixedHeight(22);
            btnChange->setStyleSheet(QStringLiteral("padding: 1px 6px; font-size: 10.5px;"));
            connect(btnChange, &QPushButton::clicked, &dlg, [&, i]() {
                if (!selfGuard || !dlgGuard || isRunning) return;
                if (openAudioTagEditor(workQueue[i].currentPaths, true, 3, &dlg)) {
                    workQueue[i].approveCover = false;
                    workQueue[i].proposal.coverFound = false;
                    rebuildCoverCarousel();
                    updateApplyButtonCount();
                }
            });
            foot->addWidget(btnChange);
            vLay->addLayout(foot);

            coverGrid->addWidget(card, coverCards / cols, coverCards % cols);
            ++coverCards;
        }
        if (coverCards == 0) {
            auto *lblEmpty = new QLabel(tr("No pending covers to review."), coverHost);
            lblEmpty->setAlignment(Qt::AlignCenter);
            lblEmpty->setStyleSheet(QStringLiteral("color: %1; padding: 32px;").arg(subCol));
            coverGrid->addWidget(lblEmpty, 0, 0);
        } else {
            coverGrid->setRowStretch((coverCards + cols - 1) / cols, 1);
        }
        btnTabCovers->setText(tr("Cover Carousel (%1)").arg(coverCards));
    };

    connect(btnTabProposals, &QPushButton::clicked, &dlg, [&]() {
        btnTabProposals->setChecked(true);
        btnTabCovers->setChecked(false);
        viewStack->setCurrentIndex(0);
    });
    connect(btnTabCovers, &QPushButton::clicked, &dlg, [&]() {
        btnTabProposals->setChecked(false);
        btnTabCovers->setChecked(true);
        viewStack->setCurrentIndex(1);
    });
    connect(btnFilterAll, &QPushButton::clicked, &dlg, [&]() {
        activeFilterMode = 0;
        btnFilterAll->setChecked(true); btnFilterReview->setChecked(false); btnFilterReady->setChecked(false);
        applyRowFilter();
    });
    connect(btnFilterReview, &QPushButton::clicked, &dlg, [&]() {
        activeFilterMode = 1;
        btnFilterAll->setChecked(false); btnFilterReview->setChecked(true); btnFilterReady->setChecked(false);
        applyRowFilter();
    });
    connect(btnFilterReady, &QPushButton::clicked, &dlg, [&]() {
        activeFilterMode = 2;
        btnFilterAll->setChecked(false); btnFilterReview->setChecked(false); btnFilterReady->setChecked(true);
        applyRowFilter();
    });

    connect(tree, &QTreeWidget::itemChanged, &dlg, [&](QTreeWidgetItem *it, int col) {
        if (col != 0 || isRunning) return;
        const int idx = rowItems.indexOf(it);
        if (idx < 0 || idx >= workQueue.size()) return;
        const bool checked = (it->checkState(0) == Qt::Checked);
        auto &wi = workQueue[idx];
        if (!wi.cuePath.isEmpty() && wi.cueValidation.valid) {
            wi.approveCueSplit = checked;
        } else {
            wi.approveTags = checked && (wi.proposal.tagsChanged || wi.proposal.artistClass == AudioTagDialog::AutoFixProposal::ArtistClass::Compilation);
            wi.approveCover = checked && wi.proposal.coverFound;
        }
        updateApplyButtonCount();
    });

    connect(btnStop, &QPushButton::clicked, &dlg, [&]() {
        stopRequested = true;
        btnStop->setEnabled(false);
        lblLiveStatus->setText(tr("Stopping after current folder..."));
    });
    connect(btnClose, &QPushButton::clicked, &dlg, [&]() {
        if (isRunning) {
            stopRequested = true;
            btnStop->setEnabled(false);
            return;
        }
        dlg.reject();
    });
    connect(btnReviewManual, &QPushButton::clicked, &dlg, [&]() {
        if (!selfGuard || !dlgGuard || isRunning || m_isBusy) return;
        QList<int> reviewIndices;
        for (int i = 0; i < workQueue.size(); ++i) {
            if (!workQueue[i].applied && workQueue[i].needsReview) {
                reviewIndices.append(i);
            }
        }
        if (reviewIndices.isEmpty()) return;

        // Group manual review by error category (preserving relative order inside each group):
        // 0 = Cover only, 1 = Collection/Compilation supervision (2-3 artists), 2 = Tags, 3 = Files/Folder/CUE
        auto errorCategory = [&](int idx) -> int {
            const auto &wi = workQueue[idx];
            if (wi.suggestedSection == 3) return 0;
            if (wi.proposal.artistClass == AudioTagDialog::AutoFixProposal::ArtistClass::NeedsSupervision) return 1;
            if (wi.suggestedSection == 2) return 2;
            return 3;
        };
        auto errorCategoryLabel = [&](int cat) -> QString {
            switch (cat) {
            case 0: return tr("Cover");
            case 1: return tr("Collection / Compilation");
            case 2: return tr("Tags");
            default: return tr("Files / Folder");
            }
        };
        std::stable_sort(reviewIndices.begin(), reviewIndices.end(), [&](int a, int b) {
            return errorCategory(a) < errorCategory(b);
        });

        isRunning = true;
        updateApplyButtonCount();
        int fixedHere = 0;
        for (int k = 0; k < reviewIndices.size(); ++k) {
            if (!selfGuard || !dlgGuard) break;
            const int idx = reviewIndices.at(k);
            const QString catLabel = errorCategoryLabel(errorCategory(idx));
            tree->scrollToItem(rowItems[idx]);
            lblLiveStatus->setText(tr("Manual review (%1/%2 — %3): %4")
                .arg(k + 1).arg(reviewIndices.size()).arg(catLabel, workQueue[idx].group.label));

            const auto &grp = workQueue[idx].group;
            const bool coverOnlyIssue = (workQueue[idx].suggestedSection == 3)
                && (grp.tagHealth == AudioHealthLevel::Good)
                && !grp.hasMixedAlbumTags
                && (grp.fileHealth == AudioHealthLevel::Good);
            const QString stagedCov = (workQueue[idx].proposal.coverFound && !workQueue[idx].applied)
                ? workQueue[idx].proposal.proposedCoverPath : QString();
            const QString progressPrefix = QStringLiteral("[%1/%2 • %3] ")
                .arg(k + 1).arg(reviewIndices.size()).arg(catLabel);
            const bool saved = openAudioTagEditor(workQueue[idx].currentPaths, true, coverOnlyIssue ? 3 : 0, &dlg, stagedCov, progressPrefix);
            if (!selfGuard || !dlgGuard) break;

            if (saved) {
                workQueue[idx].applied = true;
                workQueue[idx].needsReview = false;
                workQueue[idx].approveTags = false;
                workQueue[idx].approveCover = false;
                workQueue[idx].approveCueSplit = false;
                rowItems[idx]->setCheckState(0, Qt::Unchecked);
                rowItems[idx]->setFlags(rowItems[idx]->flags() & ~Qt::ItemIsUserCheckable);
                rowItems[idx]->setText(2, tr("Manually fixed"));
                rowItems[idx]->setForeground(2, colOk);
                tree->setItemWidget(rowItems[idx], 3, nullptr);
                ++fixedHere;
                rebuildCoverCarousel();
                applyRowFilter();
            } else if (k + 1 < reviewIndices.size()) {
                const bool keepGoing = askThemedConfirm(
                    &dlg,
                    tr("Continue Manual Review?"),
                    tr("Skipped \"%1\".\nContinue to the next folder (%2 remaining)?")
                        .arg(workQueue[idx].group.label)
                        .arg(reviewIndices.size() - k - 1),
                    tr("Next Folder"),
                    false,
                    true);
                if (!keepGoing) break;
            }
        }
        isRunning = false;
        if (dlgGuard) {
            updateApplyButtonCount();
            applyRowFilter();
            lblLiveStatus->setText(tr("Manual review paused/finished (%1 fixed). You can apply approved changes or return to Organize.").arg(fixedHere));
        }
    });

    connect(&dlg, &QDialog::finished, &dlg, [&]() {
        stopRequested = true;
    });

    // PHASE 1: Dry-Run Analysis (zero disk modifications!)
    connect(btnAnalyze, &QPushButton::clicked, &dlg, [&]() {
        if (isRunning) return;
        isRunning = true;
        stopRequested = false;
        m_isBusy = true;

        const bool doSplitCue = (chkSplitCue && chkSplitCue->isChecked());
        btnAnalyze->setVisible(false);
        btnStop->setVisible(true);
        btnStop->setEnabled(true);
        btnClose->setEnabled(false);
        if (chkSplitCue) chkSplitCue->setEnabled(false);

        int readyCount = 0;
        int reviewCnt = 0;
        int coverPendingCount = 0;

        for (int i = 0; i < workQueue.size(); ++i) {
            if (!selfGuard || !dlgGuard || stopRequested) break;

            auto &wi = workQueue[i];
            const AudioGroupCluster &g = wi.group;
            tree->scrollToItem(rowItems[i]);
            rowItems[i]->setText(2, tr("Analyzing..."));
            rowItems[i]->setForeground(2, colWarn);
            lblLiveStatus->setText(tr("Analyzing folder %1/%2 (dry-run): %3...")
                .arg(i + 1).arg(workQueue.size()).arg(g.label));
            qApp->processEvents();
            if (!selfGuard || !dlgGuard || stopRequested) break;

            // Case A: Single-image CUE sheet -> obey the Director's pre-validation verdict (no split yet!)
            if (doSplitCue && !wi.cuePath.isEmpty() && g.paths.size() == 1) {
                wi.analyzed = true;
                if (!wi.cueValidation.valid) {
                    wi.needsReview = true;
                    wi.approveCueSplit = false;
                    wi.reviewCat = ReviewCategory::NetworkOrCue;
                    const QString warnText = wi.cueValidation.warnings.join(QStringLiteral("; "));
                    rowItems[i]->setText(1, warnText);
                    rowItems[i]->setForeground(1, colErr);
                    rowItems[i]->setText(2, tr("Invalid CUE — blocked"));
                    rowItems[i]->setForeground(2, colErr);
                    attachManualButton(i, tr("Inspect"), 1);
                    ++reviewCnt;
                } else {
                    QString desc = tr("Valid CUE (%1 tracks)").arg(wi.cueValidation.trackCount);
                    if (wi.cueValidation.isCompilation) {
                        desc += QStringLiteral(" • ") + tr("Compilation");
                    } else if (wi.cueValidation.needsArtistSupervision) {
                        desc += QStringLiteral(" • ") + tr("2–3 artists (supervision)");
                    }
                    rowItems[i]->setText(1, desc);
                    rowItems[i]->setForeground(1, wi.cueValidation.needsArtistSupervision ? colWarn : colOk);
                    rowItems[i]->setFlags(rowItems[i]->flags() | Qt::ItemIsUserCheckable);
                    tree->blockSignals(true);
                    if (wi.cueValidation.needsArtistSupervision) {
                        wi.approveCueSplit = false;
                        wi.needsReview = true;
                        rowItems[i]->setCheckState(0, Qt::Unchecked);
                        rowItems[i]->setText(2, tr("Supervision needed"));
                        rowItems[i]->setForeground(2, colWarn);
                        ++reviewCnt;
                    } else {
                        wi.approveCueSplit = true;
                        wi.needsReview = false;
                        rowItems[i]->setCheckState(0, Qt::Checked);
                        rowItems[i]->setText(2, tr("CUE verified — ready"));
                        rowItems[i]->setForeground(2, colOk);
                        ++readyCount;
                    }
                    tree->blockSignals(false);
                }
                progressBar->setValue(i + 1);
                qApp->processEvents();
                continue;
            }

            // Case B: Regular audio folder -> pass the Director's exact orders to the Caporeparto (AudioTagDialog)
            AudioTagDialog::DirectorOrder dirOrder;
            dirOrder.tagNeedsWork = (g.tagHealth != AudioHealthLevel::Good) || g.hasMixedAlbumTags;
            dirOrder.coverNeedsWork = (g.coverHealth != AudioHealthLevel::Good);
            dirOrder.fileNeedsWork = (g.fileHealth != AudioHealthLevel::Good);
            dirOrder.needsArtistSupervision = g.needsArtistSupervision;
            dirOrder.needsCompilationTag = g.needsCompilationTag;
            dirOrder.hasOutlierArtist = g.hasOutlierArtist;
            dirOrder.hasYearIssue = g.hasYearIssue;
            dirOrder.hasTrackNumIssue = g.hasTrackNumIssue;
            dirOrder.directorTagReason = g.tagHealthDetail;
            dirOrder.directorCoverReason = g.coverHealthDetail;
            dirOrder.directorFileReason = g.fileHealthDetail;

            AudioTagDialog tagDlg(wi.currentPaths.first(), wi.currentPaths, &dlg, false, false, true);
            wi.proposal = tagDlg.analyzeAutoFixProposal(false, &dirOrder);
            if (!selfGuard || !dlgGuard) break;
            wi.analyzed = true;

            const auto &p = wi.proposal;
            wi.suggestedSection = p.suggestedSection;
            wi.isNetworkError = p.isNetworkError;

            QString summaryLine;
            const QString beforeStr = QStringLiteral("%1 — %2 (%3)")
                .arg(p.beforeArtist.isEmpty() ? QStringLiteral("?") : p.beforeArtist,
                     p.beforeAlbum.isEmpty() ? QStringLiteral("?") : p.beforeAlbum,
                     p.beforeYear.isEmpty() ? QStringLiteral("?") : p.beforeYear);
            const QString afterStr = QStringLiteral("%1 — %2 (%3)")
                .arg(p.proposedArtist.isEmpty() ? QStringLiteral("?") : p.proposedArtist,
                     p.proposedAlbum.isEmpty() ? QStringLiteral("?") : p.proposedAlbum,
                     p.proposedYear.isEmpty() ? QStringLiteral("?") : p.proposedYear);
            if (p.tagsChanged && beforeStr != afterStr) {
                summaryLine = QStringLiteral("%1  →  %2").arg(beforeStr, afterStr);
            } else {
                summaryLine = afterStr;
            }
            if (p.artistClass == AudioTagDialog::AutoFixProposal::ArtistClass::Compilation) {
                summaryLine += QStringLiteral("  [Compilation]");
            } else if (p.artistClass == AudioTagDialog::AutoFixProposal::ArtistClass::GuestSession) {
                summaryLine += QStringLiteral("  [Session / Guests]");
            } else if (p.artistClass == AudioTagDialog::AutoFixProposal::ArtistClass::NeedsSupervision) {
                summaryLine += QStringLiteral("  [2–3 Artists]");
            }
            if (p.coverFound) {
                summaryLine += p.coverIsOnline
                    ? (p.coverVisuallyVerified ? tr("  • Verified HD cover") : tr("  • Online cover"))
                    : tr("  • Local cover");
                ++coverPendingCount;
            }

            rowItems[i]->setText(1, summaryLine);
            rowItems[i]->setToolTip(1, summaryLine);
            rowItems[i]->setForeground(1, QColor(textCol));

            const bool is100 = (p.confidence == AudioTagDialog::AutoFixProposal::Confidence::Verified100);
            const bool coverSafeToAutoApprove = p.coverFound && (!p.coverIsOnline || p.coverVisuallyVerified);
            const bool coverNeedsManualConfirm = p.coverFound && p.coverIsOnline && !p.coverVisuallyVerified;
            if (p.alreadyComplete) {
                wi.needsReview = false;
                wi.approveTags = false;
                wi.approveCover = false;
                rowItems[i]->setText(2, tr("Already OK"));
                rowItems[i]->setForeground(2, colOk);
            } else if (is100) {
                // Pre-approve 100%-verified tags, local covers, and multi-source visually verified HD covers;
                // keep single-source unverified online covers unchecked until user reviews Cover Carousel.
                wi.approveTags = p.tagsChanged || (p.artistClass == AudioTagDialog::AutoFixProposal::ArtistClass::Compilation);
                wi.approveCover = coverSafeToAutoApprove;
                wi.needsReview = coverNeedsManualConfirm;
                if (coverNeedsManualConfirm) {
                    // Tags are 100% verified; the only item needing manual confirmation is the online cover preview
                    wi.suggestedSection = 3;
                }
                rowItems[i]->setFlags(rowItems[i]->flags() | Qt::ItemIsUserCheckable);
                tree->blockSignals(true);
                rowItems[i]->setCheckState(0, (wi.approveTags || wi.approveCover) ? Qt::Checked : Qt::Unchecked);
                tree->blockSignals(false);
                rowItems[i]->setText(2, p.reason);
                rowItems[i]->setForeground(2, coverNeedsManualConfirm ? colWarn : colOk);
                attachManualButton(i, coverNeedsManualConfirm ? tr("Cover") : tr("Edit"), coverNeedsManualConfirm ? 3 : 2);
                if (wi.approveTags || wi.approveCover) ++readyCount;
                if (coverNeedsManualConfirm) ++reviewCnt;
            } else {
                // Below 100%, 2-3 artist supervision, dirty tags, or missing cover -> tags NEVER auto-checked,
                // EXCEPT safe local/partial-embedded or visually verified HD covers which can be embedded cleanly.
                wi.needsReview = true;
                wi.approveTags = false;
                wi.approveCover = coverSafeToAutoApprove;
                if (wi.approveCover) {
                    rowItems[i]->setFlags(rowItems[i]->flags() | Qt::ItemIsUserCheckable);
                    tree->blockSignals(true);
                    rowItems[i]->setCheckState(0, Qt::Checked);
                    tree->blockSignals(false);
                    ++readyCount;
                }
                rowItems[i]->setText(2, p.reason);
                rowItems[i]->setToolTip(2, p.reason);
                rowItems[i]->setForeground(2, p.isNetworkError ? colErr : colTagWarn);
                attachManualButton(i, p.suggestedSection == 3 ? tr("Cover") : tr("Tags"), p.suggestedSection);
                ++reviewCnt;
            }

            progressBar->setValue(i + 1);
            qApp->processEvents();
        }

        if (!selfGuard) return;
        m_isBusy = false;
        isRunning = false;
        if (!dlgGuard) return;

        btnStop->setVisible(false);
        btnClose->setEnabled(true);
        btnClose->setText(tr("Back to Organize"));
        reviewToolsWidget->setVisible(true);
        btnApplyApproved->setVisible(true);

        rebuildCoverCarousel();
        updateApplyButtonCount();
        applyRowFilter();

        lblLiveStatus->setText(
            tr("Analysis complete (0 files modified): %1 ready to apply, %2 needing review, %3 cover(s) in Cover Carousel.")
                .arg(readyCount).arg(reviewCnt).arg(coverPendingCount));
    });

    // PHASE 2: Apply ONLY Approved Items
    connect(btnApplyApproved, &QPushButton::clicked, &dlg, [&]() {
        if (isRunning) return;
        isRunning = true;
        stopRequested = false;
        m_isBusy = true;

        const bool doRenameGeneric = chkRenameGeneric->isChecked();
        const bool doRenameFolder = chkRenameFolder->isChecked();

        btnApplyApproved->setEnabled(false);
        btnStop->setVisible(true);
        btnStop->setEnabled(true);
        btnClose->setEnabled(false);
        chkRenameGeneric->setEnabled(false);
        chkRenameFolder->setEnabled(false);

        int toApplyTotal = 0;
        for (const auto &wi : workQueue) {
            if (!wi.applied && (wi.approveTags || wi.approveCover || wi.approveCueSplit)) ++toApplyTotal;
        }
        progressBar->setRange(0, qMax(1, toApplyTotal));
        progressBar->setValue(0);

        int doneCount = 0;
        int appliedOk = 0;

        for (int i = 0; i < workQueue.size(); ++i) {
            if (!selfGuard || !dlgGuard || stopRequested) break;
            auto &wi = workQueue[i];
            if (wi.applied || (!wi.approveTags && !wi.approveCover && !wi.approveCueSplit)) continue;

            tree->scrollToItem(rowItems[i]);
            rowItems[i]->setText(2, tr("Applying..."));
            rowItems[i]->setForeground(2, colWarn);
            lblLiveStatus->setText(tr("Applying approved changes (%1/%2): %3...")
                .arg(doneCount + 1).arg(toApplyTotal).arg(wi.group.label));
            qApp->processEvents();

            bool cueWasSplit = false;
            if (wi.approveCueSplit && !wi.cuePath.isEmpty() && wi.currentPaths.size() == 1) {
                const QString origAudioPath = wi.currentPaths.first();
                const QFileInfo origFi(origAudioPath);
                const QDir albumDir = origFi.dir();
                const QString stagingDirPath = albumDir.filePath(
                    QStringLiteral(".bubezview_cue_split_%1").arg(QDateTime::currentMSecsSinceEpoch()));

                QStringList stagedFiles;
                const bool splitOk = AudioProcessor::splitCueSheet(
                    origAudioPath, wi.cuePath, stagingDirPath, nullptr, false, &stagedFiles);
                bool stagedValid = splitOk && stagedFiles.size() >= 2;
                if (stagedValid) {
                    for (const QString &sf : stagedFiles) {
                        if (QFileInfo(sf).size() <= 0) { stagedValid = false; break; }
                    }
                }
                if (stagedValid) {
                    const QString backupRoot = QDir(m_currentFolder).filePath(QStringLiteral("_CUE_Backup"));
                    QString baseBackupName = (QDir::cleanPath(albumDir.absolutePath()) == QDir::cleanPath(m_currentFolder))
                                                 ? origFi.completeBaseName() : albumDir.dirName();
                    if (baseBackupName.isEmpty()) baseBackupName = QStringLiteral("Album");
                    QString backupAlbumDir = QDir(backupRoot).filePath(baseBackupName);
                    int bakIdx = 2;
                    while (QDir(backupAlbumDir).exists()) {
                        backupAlbumDir = QDir(backupRoot).filePath(QStringLiteral("%1_%2").arg(baseBackupName).arg(bakIdx++));
                    }
                    if (QDir().mkpath(backupAlbumDir) &&
                        moveFileSafely(origAudioPath, QDir(backupAlbumDir).filePath(origFi.fileName()))) {
                        const QFileInfoList allAlbumCues = albumDir.entryInfoList(
                            {QStringLiteral("*.cue")}, QDir::Files | QDir::NoSymLinks, QDir::Name);
                        for (const QFileInfo &cfi : allAlbumCues) {
                            moveFileSafely(cfi.absoluteFilePath(), QDir(backupAlbumDir).filePath(cfi.fileName()));
                        }
                        QStringList splitFinalPaths;
                        for (const QString &sf : stagedFiles) {
                            const QFileInfo sfi(sf);
                            QString dst = albumDir.filePath(sfi.fileName());
                            if (moveFileSafely(sf, dst)) splitFinalPaths.append(dst);
                        }
                        QDir(stagingDirPath).removeRecursively();
                        if (!splitFinalPaths.isEmpty()) {
                            wi.currentPaths = splitFinalPaths;
                            cueWasSplit = true;
                            refreshAudioAfterTagEdit(wi.group.paths, wi.group.paths.first(), splitFinalPaths.first(), splitFinalPaths, true);
                        }
                    } else {
                        QDir(stagingDirPath).removeRecursively();
                    }
                } else {
                    QDir(stagingDirPath).removeRecursively();
                }
            }

            if (wi.approveTags || wi.approveCover || (cueWasSplit && wi.cueValidation.isCompilation)) {
                AudioTagDialog tagDlg(wi.currentPaths.first(), wi.currentPaths, &dlg, false, false, true);
                QStringList renamedBatchPaths;
                connect(&tagDlg, &AudioTagDialog::pathsRenamed, this, [&renamedBatchPaths](const QString &, const QStringList &newSiblings) {
                    renamedBatchPaths = newSiblings;
                });

                const bool markComp = (wi.proposal.artistClass == AudioTagDialog::AutoFixProposal::ArtistClass::Compilation)
                                      || (cueWasSplit && wi.cueValidation.isCompilation);
                const bool saved = tagDlg.applyAutoFixProposal(
                    wi.approveTags || markComp,
                    wi.approveCover,
                    wi.proposal.proposedCoverPath,
                    doRenameGeneric,
                    doRenameFolder,
                    markComp,
                    cueWasSplit ? nullptr : &wi.proposal);

                if (!renamedBatchPaths.isEmpty()) {
                    const QString oldFirst = wi.currentPaths.first();
                    wi.currentPaths = renamedBatchPaths;
                    refreshAudioAfterTagEdit(wi.group.paths, oldFirst, renamedBatchPaths.first(), renamedBatchPaths, true);
                } else if (saved) {
                    touchedPaths.append(wi.currentPaths);
                }
            }

            wi.applied = true;
            wi.approveTags = false;
            wi.approveCover = false;
            wi.approveCueSplit = false;
            wi.needsReview = false;
            rowItems[i]->setFlags(rowItems[i]->flags() & ~Qt::ItemIsUserCheckable);
            rowItems[i]->setText(2, cueWasSplit ? tr("Split & Applied") : tr("Applied"));
            rowItems[i]->setForeground(2, colOk);
            tree->setItemWidget(rowItems[i], 3, nullptr);
            ++appliedOk;
            ++doneCount;
            progressBar->setValue(doneCount);
            qApp->processEvents();
        }

        if (!selfGuard) return;
        m_isBusy = false;
        isRunning = false;
        if (!touchedPaths.isEmpty()) {
            refreshAudioAfterTagEdit(touchedPaths, QString(), QString(), {}, true);
            touchedPaths.clear();
        }
        if (!dlgGuard) return;

        btnStop->setVisible(false);
        btnClose->setEnabled(true);
        btnClose->setText(tr("Done"));
        rebuildCoverCarousel();
        updateApplyButtonCount();
        applyRowFilter();
        lblLiveStatus->setText(tr("Applied %1 approved folder(s). Continue manual review if needed, or click 'Done' to return to Organize.").arg(appliedOk));
    });

    dlg.exec();

    // Clean up any temporary cover images staged in QDir::tempPath() during Phase 1 analysis
    const QString tempPrefix = QDir::cleanPath(QDir::tempPath()) + QLatin1Char('/');
    for (const auto &wi : workQueue) {
        const QString &p = wi.proposal.proposedCoverPath;
        if (!p.isEmpty() && QDir::cleanPath(p).startsWith(tempPrefix) && QFileInfo::exists(p)) {
            QFile::remove(p);
        }
    }

    if (!selfGuard) return;

    m_isBusy = false;
    setWizardStatus(false, QString());
    refreshGroupSavePreview();
}

bool FolderOrganizeWizard::openAudioTagEditor(const QStringList &explicitPaths,
                                              bool deferPreviewRefresh,
                                              int initialSection,
                                              QWidget *dialogParent,
                                              const QString &preStagedCoverPath,
                                              const QString &titlePrefix)
{
    if (m_isBusy || m_activeCategory != RenameCategoryFilter::Audio) return false;

    QStringList targets = explicitPaths;
    if (targets.isEmpty()) {
        // Prefer checked tracks across visible galleries
        for (QListWidget *lw : activeGalleryLists()) {
            if (!lw) continue;
            for (int i = 0; i < lw->count(); ++i) {
                if (QListWidgetItem *it = lw->item(i)) {
                    if (it->checkState() == Qt::Checked) {
                        targets.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
            }
        }
    }
    if (targets.isEmpty()) {
        // Fall back to visible tracks in the currently selected group
        if (!m_selectedAudioGroupIds.isEmpty()) {
            for (const MovePlanItem &m : visibleActivePlanItems()) {
                targets.append(m.sourcePath);
            }
        } else if (m_audioGroups.size() == 1) {
            targets = m_audioGroups.first().paths;
        } else if (m_audioGroups.size() >= 2) {
            QStringList groupLabels;
            groupLabels.reserve(m_audioGroups.size());
            for (const auto &g : m_audioGroups) {
                groupLabels << QStringLiteral("%1 (%2)").arg(g.label).arg(g.paths.size());
            }
            bool picked = false;
            const QString chosen = FramelessDialog::getItemSelection(
                this,
                tr("Select Album / Folder to Edit"),
                tr("You are currently viewing 'All Audio'.\nChoose which album or folder to open in the Tag & Cover editor:"),
                groupLabels, 0, &picked);
            if (!picked) return false;
            const int idx = groupLabels.indexOf(chosen);
            if (idx >= 0 && idx < m_audioGroups.size()) {
                targets = m_audioGroups[idx].paths;
            }
        }
    }
    // Filter strictly to audio tracks (in "By folder" view non-audio companion files are also shown in the grid)
    QStringList audioOnly;
    audioOnly.reserve(targets.size());
    for (const QString &p : targets) {
        if (FolderStudioEngine::isAudioExtension(QFileInfo(p).suffix().toLower())) {
            audioOnly.append(p);
        }
    }
    targets = std::move(audioOnly);
    if (targets.isEmpty()) return false;

    // Pass autoDiscoverSiblings = false so selecting 1 track never silently loads unrelated directory tracks
    AudioTagDialog dlg(targets.first(), targets, dialogParent ? dialogParent : this, false, false);
    if (!titlePrefix.isEmpty()) {
        dlg.setTitlePrefix(titlePrefix);
    }
    if (!preStagedCoverPath.isEmpty()) {
        dlg.stageProposedCover(preStagedCoverPath);
    }
    if (initialSection >= 0) {
        dlg.setActiveSection(initialSection);
    }
    bool didSaveTags = false;
    bool didChangeCover = false;
    bool didRenamePaths = false;
    bool didTrashDuplicates = false;
    QString renamedPrimary;
    QStringList renamedSiblings;

    auto collectAlbumDuplicates = [this](const QStringList &albumPaths) -> QList<DuplicateGroup> {
        QList<DuplicateGroup> cardDups;
        if (m_cachedDupGroups.isEmpty()) return cardDups;
        const QSet<QString> pathSet(albumPaths.begin(), albumPaths.end());
        for (const DuplicateGroup &dg : m_cachedDupGroups) {
            for (const DuplicateItem &di : dg.items) {
                if (pathSet.contains(di.path)) {
                    cardDups.append(dg);
                    break;
                }
            }
        }
        return cardDups;
    };

    const QList<DuplicateGroup> initialCardDups = collectAlbumDuplicates(targets);
    dlg.setDuplicateResolver(initialCardDups.size(),
        [this, &didTrashDuplicates, &targets, dialogParent, collectAlbumDuplicates](
            const QStringList &albumPaths, int *outRemainingDups) -> QStringList {
        const QList<DuplicateGroup> cardDups = collectAlbumDuplicates(albumPaths);
        if (cardDups.isEmpty()) {
            if (outRemainingDups) *outRemainingDups = 0;
            return albumPaths;
        }

        // Reuse the exact same StudioDuplicatesGallery widget as the thumbnail cards' Duplicates button
        FramelessDialog dupDlg(dialogParent ? dialogParent : this);
        dupDlg.setDialogTitle(tr("Duplicates (%1)").arg(cardDups.size()));
        dupDlg.setMinimumSize(760, 500);
        dupDlg.resize(840, 560);

        QVBoxLayout *lay = dupDlg.contentLayout();
        lay->setContentsMargins(14, 10, 14, 14);
        lay->setSpacing(10);

        auto *gallery = new StudioDuplicatesGallery(&dupDlg);
        gallery->setBaseFolder(m_currentFolder);
        gallery->setGroups(cardDups, tr("No duplicates found."), false);
        lay->addWidget(gallery, 1);

        auto *btnRow = new QHBoxLayout();
        btnRow->addStretch();
        auto *btnBack = new QPushButton(tr("Back"), &dupDlg);
        btnBack->setCursor(Qt::PointingHandCursor);
        auto *btnTrash = new QPushButton(tr("🗑️ Move Checked to Trash (%1)").arg(gallery->checkedCount()), &dupDlg);
        btnTrash->setCursor(Qt::PointingHandCursor);
        btnTrash->setEnabled(gallery->checkedCount() > 0);
        btnTrash->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: #dc2626; color: #ffffff; border: none; border-radius: 6px; padding: 6px 14px; font-weight: bold; }"
            "QPushButton:hover { background-color: #b91c1c; }"
            "QPushButton:disabled { opacity: 0.45; }"));
        btnRow->addWidget(btnBack);
        btnRow->addWidget(btnTrash);
        lay->addLayout(btnRow);

        connect(gallery, &StudioDuplicatesGallery::checkedCountChanged, &dupDlg, [btnTrash](int count) {
            btnTrash->setText(tr("🗑️ Move Checked to Trash (%1)").arg(count));
            btnTrash->setEnabled(count > 0);
        });

        QStringList trashedPaths;
        connect(btnBack, &QPushButton::clicked, &dupDlg, &QDialog::reject);
        connect(btnTrash, &QPushButton::clicked, &dupDlg, [&dupDlg, gallery, &trashedPaths]() {
            const QStringList toTrash = gallery->safeCheckedPathsToTrash();
            for (const QString &p : toTrash) {
                if (QFile::moveToTrash(p)) {
                    trashedPaths.append(p);
                }
            }
            dupDlg.accept();
        });

        dupDlg.exec();

        if (!trashedPaths.isEmpty()) {
            didTrashDuplicates = true;
            const QSet<QString> trashedSet(trashedPaths.begin(), trashedPaths.end());
            m_categoryRecords.erase(
                std::remove_if(m_categoryRecords.begin(), m_categoryRecords.end(),
                               [&trashedSet](const WizardFileRecord &r) { return trashedSet.contains(r.path); }),
                m_categoryRecords.end());
            targets.erase(
                std::remove_if(targets.begin(), targets.end(),
                               [&trashedSet](const QString &p) { return trashedSet.contains(p); }),
                targets.end());

            // Prune trashed files from m_cachedDupGroups so sidebar & card pills stay accurate
            QList<DuplicateGroup> nextCached;
            for (DuplicateGroup dg : m_cachedDupGroups) {
                QList<DuplicateItem> kept;
                for (const DuplicateItem &di : dg.items) {
                    if (!trashedSet.contains(di.path)) kept.append(di);
                }
                if (kept.size() >= 2) {
                    dg.items = std::move(kept);
                    nextCached.append(std::move(dg));
                }
            }
            m_cachedDupGroups = std::move(nextCached);
        }

        QStringList surviving;
        for (const QString &p : albumPaths) {
            if (QFileInfo::exists(p)) surviving.append(p);
        }
        if (outRemainingDups) {
            *outRemainingDups = collectAlbumDuplicates(surviving).size();
        }
        return surviving;
    });

    connect(&dlg, &AudioTagDialog::tagsSaved, this, [&didSaveTags]() {
        didSaveTags = true;
    });
    connect(&dlg, &AudioTagDialog::coverArtChanged, this, [&didChangeCover](const QString &) {
        didChangeCover = true;
    });
    connect(&dlg, &AudioTagDialog::pathsRenamed, this,
            [&didRenamePaths, &renamedPrimary, &renamedSiblings](const QString &newPrimary, const QStringList &newSiblings) {
        didRenamePaths = true;
        renamedPrimary = newPrimary;
        renamedSiblings = newSiblings;
    });

    dlg.exec();

    const bool savedAny = (didSaveTags || didChangeCover || didRenamePaths || didTrashDuplicates);
    if (savedAny && !targets.isEmpty()) {
        refreshAudioAfterTagEdit(targets, targets.first(), renamedPrimary, renamedSiblings, deferPreviewRefresh);
    }
    return savedAny;
}

void FolderOrganizeWizard::openVideoTagDialog(const QStringList &explicitPaths)
{
    if (m_isBusy || m_activeCategory != RenameCategoryFilter::Video) return;

    QStringList targets = explicitPaths;
    if (targets.isEmpty()) targets = checkedGalleryPaths();
    if (targets.isEmpty()) {
        for (const MovePlanItem &m : visibleActivePlanItems()) {
            targets.append(m.sourcePath);
        }
    }
    if (targets.isEmpty()) return;

    // Look up existing metadata for any target path
    auto findRecord = [this](const QString &path) -> const WizardFileRecord * {
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (r.path == path) return &r;
        }
        return nullptr;
    };

    QList<VideoTagDialog::VideoEntry> entries;
    entries.reserve(targets.size());
    for (const QString &tp : targets) {
        const WizardFileRecord *rec = findRecord(tp);
        VideoTagDialog::VideoEntry e;
        e.path   = tp;
        e.title  = rec ? rec->title  : QString();
        e.artist = rec ? rec->artist : QString();
        e.year   = rec ? rec->year   : QString();
        e.genre  = rec ? rec->genre  : QString();
        entries.append(e);
    }

    VideoTagDialog dlg(entries, this);
    if (dlg.exec() != QDialog::Accepted) return;

    // Respect single-video selection unless the user explicitly enabled "Apply to all"
    QStringList writeTargets = targets;
    const WizardFileRecord *activeRec = findRecord(targets.first());
    if (targets.size() > 1 && !dlg.applyToAll()) {
        const QString chosenPath = dlg.selectedVideoPath();
        if (!chosenPath.isEmpty()) {
            writeTargets = QStringList{chosenPath};
            activeRec = findRecord(chosenPath);
        }
    }
    targets = writeTargets;

    const QString origTitle  = activeRec ? activeRec->title.trimmed()  : QString();
    const QString origYear   = activeRec ? activeRec->year.trimmed()   : QString();
    const QString origArtist = activeRec ? activeRec->artist.trimmed() : QString();
    const QString origGenre  = activeRec ? activeRec->genre.trimmed()  : QString();

    const QString newTitle    = dlg.titleValue();
    const QString newYear     = dlg.yearValue();
    const QString newArtist   = dlg.artistValue();
    const QString newCast     = dlg.castValue();
    const QString newGenre    = dlg.genreValue();
    const QString newSynopsis = dlg.synopsisValue();
    const bool wantPoster     = dlg.embedPoster() && !dlg.posterPixmap().isNull();
    // Convert QPixmap to QImage on GUI thread before handing off to QThreadPool
    const QImage posterImage  = wantPoster ? dlg.posterPixmap().toImage() : QImage();

    const bool clearTitle = newTitle.isEmpty() && !origTitle.isEmpty();
    const bool clearYear = newYear.isEmpty() && !origYear.isEmpty();
    const bool clearArtist = newArtist.isEmpty() && !origArtist.isEmpty();
    const bool clearGenre = newGenre.isEmpty() && !origGenre.isEmpty();
    if (newTitle.isEmpty() && newYear.isEmpty() && newArtist.isEmpty() && newCast.isEmpty() &&
        newGenre.isEmpty() && newSynopsis.isEmpty() && !wantPoster &&
        !clearTitle && !clearYear && !clearArtist && !clearGenre) {
        return;
    }

    if (!AudioProcessor::isFfmpegAvailable()) {
        showThemedMessage(this, tr("FFmpeg Required"),
            tr("Writing video metadata requires FFmpeg.\n\nInstall it with your package manager:\n"
               "• Debian/Ubuntu: sudo apt install ffmpeg\n"
               "• Arch Linux: sudo pacman -S ffmpeg\n"
               "• Fedora: sudo dnf install ffmpeg\n"
               "• openSUSE: sudo zypper install ffmpeg"), true);
        return;
    }

    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    m_isBusy = true;
    if (m_btnEditVideoTags) m_btnEditVideoTags->setEnabled(false);
    updatePlanSummary();
    setWizardStatus(true, tr("Updating video tags (0/%1)...").arg(targets.size()));

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, targets, newTitle, newYear, newArtist, newCast,
                                          newGenre, newSynopsis, posterImage,
                                          clearTitle, clearYear, clearArtist, clearGenre]() {
        int updated = 0;
        QStringList errors;
        const int total = targets.size();

        QString tempPosterPath;
        if (!posterImage.isNull()) {
            tempPosterPath = QDir::tempPath() + QStringLiteral("/.bubez_vposter_%1.jpg")
                .arg(QCoreApplication::applicationPid());
            if (!posterImage.save(tempPosterPath, "JPG", 90)) {
                tempPosterPath.clear();
            }
        }

        for (int idx = 0; idx < total; ++idx) {
            if (!alive->load(std::memory_order_acquire) || cancel->load(std::memory_order_relaxed)) break;
            const QString &srcPath = targets.at(idx);
            const QFileInfo fi(srcPath);
            if (!fi.exists()) continue;

            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, idx, total]() {
                    if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                    rawSelf->setWizardStatus(true, tr("Updating video tags (%1/%2)...").arg(idx + 1).arg(total));
                }, Qt::QueuedConnection);
            }

            const QDateTime origMtime = fi.lastModified();
            const QString ext = fi.suffix().toLower();
            const QString tmpPath = fi.absolutePath() + QStringLiteral("/.bubez_vtag_%1_%2.%3")
                .arg(QCoreApplication::applicationPid()).arg(idx).arg(fi.suffix());

            QStringList args = {
                QStringLiteral("-y"), QStringLiteral("-v"), QStringLiteral("error"),
                QStringLiteral("-i"), srcPath
            };
            const bool attachPoster = !tempPosterPath.isEmpty() && VideoTagDialog::supportsEmbeddedPoster(srcPath);
            if (attachPoster && ext == QStringLiteral("mkv")) {
                args << QStringLiteral("-map") << QStringLiteral("0")
                     << QStringLiteral("-c") << QStringLiteral("copy")
                     << QStringLiteral("-attach") << tempPosterPath
                     << QStringLiteral("-metadata:s:t") << QStringLiteral("mimetype=image/jpeg")
                     << QStringLiteral("-metadata:s:t") << QStringLiteral("filename=cover.jpg");
            } else if (attachPoster) {
                // Map primary video + optional audio/subtitles + new poster so stale cover art is cleanly replaced
                args << QStringLiteral("-i") << tempPosterPath
                     << QStringLiteral("-map") << QStringLiteral("0:v:0")
                     << QStringLiteral("-map") << QStringLiteral("0:a?")
                     << QStringLiteral("-map") << QStringLiteral("0:s?")
                     << QStringLiteral("-map") << QStringLiteral("1:v:0")
                     << QStringLiteral("-c") << QStringLiteral("copy")
                     << QStringLiteral("-disposition:v:1") << QStringLiteral("attached_pic");
            } else {
                args << QStringLiteral("-map") << QStringLiteral("0")
                     << QStringLiteral("-c") << QStringLiteral("copy");
            }
            if (!newTitle.isEmpty() || clearTitle)   args << QStringLiteral("-metadata") << QStringLiteral("title=%1").arg(newTitle);
            if (!newYear.isEmpty() || clearYear)     args << QStringLiteral("-metadata") << QStringLiteral("date=%1").arg(newYear);
            if (!newArtist.isEmpty() || clearArtist) args << QStringLiteral("-metadata") << QStringLiteral("artist=%1").arg(newArtist);
            if (!newCast.isEmpty())                  args << QStringLiteral("-metadata") << QStringLiteral("performer=%1").arg(newCast);
            if (!newGenre.isEmpty() || clearGenre)   args << QStringLiteral("-metadata") << QStringLiteral("genre=%1").arg(newGenre);
            if (!newSynopsis.isEmpty()) {
                args << QStringLiteral("-metadata") << QStringLiteral("description=%1").arg(newSynopsis);
                args << QStringLiteral("-metadata") << QStringLiteral("comment=%1").arg(newSynopsis);
            }
            args << tmpPath;

            QProcess proc;
            proc.start(QStringLiteral("ffmpeg"), args);
            bool finished = false;
            bool aborted = false;
            for (int waitMs = 0; waitMs < 30000; waitMs += 250) {
                if (proc.waitForFinished(250)) {
                    finished = true;
                    break;
                }
                if (!alive->load(std::memory_order_acquire) || cancel->load(std::memory_order_relaxed)) {
                    aborted = true;
                    break;
                }
            }
            if (!finished) {
                proc.kill();
                proc.waitForFinished(1000);
                QFile::remove(tmpPath);
                if (aborted) break;
                errors << tr("%1: %2").arg(fi.fileName(), tr("ffmpeg timed out"));
                continue;
            }

            if (!alive->load(std::memory_order_acquire) || cancel->load(std::memory_order_relaxed)) {
                QFile::remove(tmpPath);
                break;
            }

            if (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0 &&
                QFileInfo::exists(tmpPath) && QFileInfo(tmpPath).size() > 0) {
                if (origMtime.isValid()) {
                    QFile tf(tmpPath);
                    if (tf.open(QIODevice::ReadWrite)) {
                        tf.setFileTime(origMtime, QFileDevice::FileModificationTime);
                        tf.close();
                    }
                }
                const QByteArray tmpEnc = QFile::encodeName(tmpPath);
                const QByteArray srcEnc = QFile::encodeName(srcPath);
                if (::rename(tmpEnc.constData(), srcEnc.constData()) == 0) {
                    ++updated;
                } else {
                    QFile::remove(tmpPath);
                    errors << tr("Could not replace %1").arg(fi.fileName());
                }
            } else {
                QFile::remove(tmpPath);
                const QString stderrStr = QString::fromUtf8(proc.readAllStandardError()).trimmed();
                errors << tr("%1: %2").arg(fi.fileName(), stderrStr.isEmpty() ? tr("ffmpeg failed") : stderrStr.left(120));
            }
        }

        if (!tempPosterPath.isEmpty()) {
            QFile::remove(tempPosterPath);
        }

        QVector<WizardFileRecord> rescanned;
        if (updated > 0 && alive->load(std::memory_order_acquire) && !cancel->load(std::memory_order_relaxed)) {
            rescanned = FolderStudioEngine::scanCategoryFileRecords(targets, RenameCategoryFilter::Video, *cancel);
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, updated, errors, rescanned]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                if (rawSelf->m_btnEditVideoTags) rawSelf->m_btnEditVideoTags->setEnabled(true);
                if (!rawSelf->m_pages || rawSelf->m_pages->currentIndex() != 1) return;

                if (!errors.isEmpty()) {
                    showThemedMessage(rawSelf, tr("Video Tagging Warnings"),
                        tr("Updated %1 video(s).\n\nErrors:\n%2").arg(updated).arg(errors.mid(0, 6).join(QLatin1Char('\n'))), true);
                }

                if (updated > 0) {
                    QHash<QString, WizardFileRecord> byPath;
                    for (const WizardFileRecord &r : rescanned) byPath.insert(r.path, r);
                    for (WizardFileRecord &r : rawSelf->m_categoryRecords) {
                        auto it = byPath.constFind(r.path);
                        if (it != byPath.constEnd()) r = it.value();
                    }
                    if (rawSelf->m_onFolderModified) rawSelf->m_onFolderModified();
                    rawSelf->rebuildGenericGroups();
                    rawSelf->refreshGroupModeOptions();
                    rawSelf->updateHeaderBreadcrumb();
                    rawSelf->refreshGroupSavePreview();
                    rawSelf->setWizardStatus(false, tr("Updated tags on %1 video(s).").arg(updated));
                } else {
                    rawSelf->setWizardStatus(false, cancel->load(std::memory_order_relaxed)
                        ? tr("Video tag update cancelled.")
                        : tr("No video tags updated."));
                    rawSelf->updatePlanSummary();
                }
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::refreshAudioAfterTagEdit(const QStringList &affectedPaths,
                                                    const QString &renamedFrom,
                                                    const QString &renamedTo,
                                                    const QStringList &updatedSiblings,
                                                    bool deferPreviewRefresh)
{
    Q_UNUSED(renamedFrom);
    Q_UNUSED(renamedTo);

    // Clear stale thumbnails for modified tracks
    for (const QString &p : affectedPaths) {
        m_thumbCache.remove(p);
    }

    // If AudioTagDialog renamed m_currentFolder itself on disk, update m_currentFolder cleanly
    if (!m_currentFolder.isEmpty() && !QDir(m_currentFolder).exists() && !updatedSiblings.isEmpty()) {
        const QString newParent = QDir::cleanPath(QFileInfo(updatedSiblings.first()).absolutePath());
        QDir oldGrand(m_currentFolder);
        QDir newGrand(newParent);
        if (oldGrand.cdUp() && newGrand.cdUp() &&
            QDir::cleanPath(oldGrand.absolutePath()) == QDir::cleanPath(newGrand.absolutePath()) &&
            QDir(newParent).exists()) {
            m_currentFolder = newParent;
        }
    }

    // If files or their parent album folder were renamed on disk, replace old paths with the new paths (deduplicated)
    QStringList pathsToRescan = affectedPaths;
    if (!updatedSiblings.isEmpty()) {
        // Detect if the parent album directory itself was renamed so unselected sibling tracks in that folder are remapped too
        QString renamedOldDirPrefix;
        QString renamedNewDirPrefix;
        if (!affectedPaths.isEmpty()) {
            const QString oldDir = QDir::cleanPath(QFileInfo(affectedPaths.first()).absolutePath());
            const QString newDir = QDir::cleanPath(QFileInfo(updatedSiblings.first()).absolutePath());
            if (!oldDir.isEmpty() && !newDir.isEmpty() && oldDir != newDir &&
                !QDir(oldDir).exists() && QDir(newDir).exists()) {
                renamedOldDirPrefix = oldDir + QLatin1Char('/');
                renamedNewDirPrefix = newDir + QLatin1Char('/');
            }
        }
        auto remapMovedPath = [&](const QString &p) -> QString {
            if (!renamedOldDirPrefix.isEmpty() && p.startsWith(renamedOldDirPrefix)) {
                return renamedNewDirPrefix + p.mid(renamedOldDirPrefix.size());
            }
            return p;
        };

        const QSet<QString> oldSet(affectedPaths.begin(), affectedPaths.end());
        QStringList remappedExtraTracks;
        auto replacePaths = [&](QStringList &list, bool collectRemapped) {
            QStringList next;
            QSet<QString> seen;
            next.reserve(list.size());
            bool insertedNew = false;
            for (const QString &p : list) {
                if (oldSet.contains(p)) {
                    if (!insertedNew) {
                        for (const QString &np : updatedSiblings) {
                            if (QFileInfo::exists(np) && !seen.contains(np)) {
                                seen.insert(np);
                                next.append(np);
                            }
                        }
                        insertedNew = true;
                    }
                } else {
                    const QString remapped = remapMovedPath(p);
                    if (QFileInfo::exists(remapped) && !seen.contains(remapped)) {
                        seen.insert(remapped);
                        next.append(remapped);
                        if (collectRemapped && remapped != p) {
                            remappedExtraTracks.append(remapped);
                        }
                    }
                }
            }
            list = std::move(next);
        };
        replacePaths(m_activeCategoryAllFiles, true);
        replacePaths(m_activeSubcatFiles, false);
        replacePaths(m_activeWorkingFiles, false);
        replacePaths(m_inventoryByCategory[static_cast<int>(m_activeCategory)], false);

        // Remove old records for replaced paths (remapping unselected siblings if their folder was renamed)
        QVector<WizardFileRecord> keptRecs;
        keptRecs.reserve(m_categoryRecords.size());
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (oldSet.contains(r.path)) continue;
            const QString remapped = remapMovedPath(r.path);
            if (remapped != r.path && QFileInfo::exists(remapped)) {
                WizardFileRecord nr = r;
                nr.path = remapped;
                nr.parentDirPath = QDir::cleanPath(QFileInfo(remapped).absolutePath());
                nr.parentDirName = QFileInfo(nr.parentDirPath).fileName();
                keptRecs.append(std::move(nr));
                m_thumbCache.remove(r.path);
            } else if (QFileInfo::exists(r.path)) {
                keptRecs.append(r);
            }
        }
        m_categoryRecords = std::move(keptRecs);
        pathsToRescan = updatedSiblings;
        for (const QString &extra : remappedExtraTracks) {
            if (!pathsToRescan.contains(extra)) pathsToRescan.append(extra);
        }
        for (const QString &np : pathsToRescan) m_thumbCache.remove(np);
    }

    // Fast pure-C++ re-scan of the modified audio tracks so health badges & covers update immediately
    std::atomic<bool> noCancel(false);
    const QVector<WizardFileRecord> rescanned = FolderStudioEngine::scanCategoryFileRecords(
        pathsToRescan, RenameCategoryFilter::Audio, noCancel);

    QHash<QString, WizardFileRecord> updatedByPath;
    for (const WizardFileRecord &r : rescanned) {
        updatedByPath.insert(r.path, r);
    }
    QSet<QString> matched;
    for (WizardFileRecord &r : m_categoryRecords) {
        auto it = updatedByPath.constFind(r.path);
        if (it != updatedByPath.constEnd()) {
            r = it.value();
            matched.insert(r.path);
        }
    }
    for (const WizardFileRecord &r : rescanned) {
        if (!matched.contains(r.path)) {
            m_categoryRecords.append(r);
        }
    }

    if (m_onFolderModified) m_onFolderModified();
    rebuildAudioGroups();
    refreshGroupModeOptions();
    updateHeaderBreadcrumb();
    if (!deferPreviewRefresh) {
        refreshGroupSavePreview();
    }
}

void FolderOrganizeWizard::markSelectionDoneInSession()
{
    if (m_isBusy) return;

    QSet<QString> donePaths;
    const QStringList checkedItems = checkedGalleryPaths();

    if (!checkedItems.isEmpty()) {
        for (const QString &p : checkedItems) donePaths.insert(p);
    } else if (m_activeCategory == RenameCategoryFilter::Audio && !m_selectedAudioGroupIds.isEmpty()) {
        for (const auto &g : m_audioGroups) {
            if (m_selectedAudioGroupIds.contains(g.id)) {
                for (const QString &p : g.paths) donePaths.insert(p);
            }
        }
    } else if (usesGenericSidebarCategory() && !m_selectedGenericGroupIds.isEmpty()) {
        for (const auto &g : m_genericGroups) {
            if (m_selectedGenericGroupIds.contains(g.id)) {
                for (const QString &p : g.paths) donePaths.insert(p);
            }
        }
    } else if (m_activeCategory == RenameCategoryFilter::Images && !m_selectedEventIds.isEmpty()) {
        for (const auto &ev : m_photoEvents) {
            if (m_selectedEventIds.contains(ev.id)) {
                for (const QString &p : ev.paths) donePaths.insert(p);
            }
        }
    } else {
        // Viewing "All" (or flat category): close the Organize session cleanly
        if (m_onOpenFolderRequested && !m_currentFolder.isEmpty()) {
            m_onOpenFolderRequested(m_currentFolder);
        } else {
            enterFinalSummaryStep();
        }
        return;
    }

    if (donePaths.isEmpty()) return;

    const int prevCount = m_categoryRecords.size();
    QVector<WizardFileRecord> remRecs;
    remRecs.reserve(prevCount);
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (!donePaths.contains(r.path)) remRecs.append(r);
    }
    const int removedCount = prevCount - remRecs.size();
    if (removedCount <= 0) {
        setWizardStatus(false, tr("Select audio/category tracks to mark as done (companion album files follow their tracks)."));
        return;
    }
    m_categoryRecords = std::move(remRecs);

    QStringList remWorking;
    remWorking.reserve(m_activeWorkingFiles.size());
    for (const QString &p : m_activeWorkingFiles) {
        if (!donePaths.contains(p)) remWorking.append(p);
    }
    m_activeWorkingFiles = std::move(remWorking);

    // If no groups/files remain in this category, close the Organize session cleanly
    if (m_categoryRecords.isEmpty()) {
        if (m_onOpenFolderRequested && !m_currentFolder.isEmpty()) {
            m_onOpenFolderRequested(m_currentFolder);
        } else {
            enterFinalSummaryStep();
        }
        return;
    }

    m_selectedEventIds.clear();
    m_selectedAudioGroupIds.clear();
    m_selectedGenericGroupIds.clear();
    rebuildPhotoEvents();
    rebuildAudioGroups();
    rebuildGenericGroups();
    refreshGroupModeOptions();
    updateHeaderBreadcrumb();
    refreshGroupSavePreview();
    runBackgroundDuplicatesCheck();
    setWizardStatus(false, tr("Marked %1 file(s) as done — %2 remaining.")
        .arg(removedCount).arg(m_categoryRecords.size()));
}

void FolderOrganizeWizard::openSavePlannerStep(const QStringList &explicitPaths,
                                                 const QString &explicitGroupId)
{
    if (m_isBusy) return;
    const bool hasExplicit = !explicitPaths.isEmpty();
    const QStringList checkedFiles = hasExplicit ? explicitPaths : checkedGalleryPaths();

    QList<MovePlanItem> visItems;
    if (!checkedFiles.isEmpty()) {
        const QSet<QString> checkedSet(checkedFiles.begin(), checkedFiles.end());
        QSet<QString> addedPaths;
        addedPaths.reserve(checkedFiles.size());
        for (const MovePlanItem &m : m_activePlan) {
            if (checkedSet.contains(m.sourcePath) && !addedPaths.contains(m.sourcePath)) {
                visItems.append(m);
                addedPaths.insert(m.sourcePath);
            }
        }
        // Include newly split (CUE) or renamed files in checkedFiles even if m_activePlan
        // has not been asynchronously rebuilt yet (e.g. right after Auto-Fix -> Proceed to Save Planner).
        for (const QString &p : checkedFiles) {
            if (addedPaths.contains(p) || !QFileInfo::exists(p)) continue;
            MovePlanItem item;
            item.sourcePath = p;
            item.sizeBytes = QFileInfo(p).size();
            visItems.append(std::move(item));
            addedPaths.insert(p);
        }
    } else {
        visItems = visibleActivePlanItems();
    }
    if (visItems.isEmpty() || !m_savePlannerPage || !m_pages) return;

    // Collect WizardFileRecords matching the visible items (preserving metadata for subfolders & renaming)
    QHash<QString, const WizardFileRecord *> recByPath;
    recByPath.reserve(m_categoryRecords.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        recByPath.insert(r.path, &r);
    }

    // For Audio: map each track to its resolved folder/album cluster so compilations & partially-tagged album folders stay united!
    QHash<QString, const AudioGroupCluster *> albumClusterByPath;
    if (m_activeCategory == RenameCategoryFilter::Audio &&
        (m_audioGroupView == AudioGroupView::Folder || m_audioGroupView == AudioGroupView::AlbumsAndOther)) {
        for (const AudioGroupCluster &g : m_audioGroups) {
            if (g.kind == AudioClusterKind::Album || g.kind == AudioClusterKind::FolderGroup) {
                for (const QString &p : g.paths) {
                    albumClusterByPath.insert(p, &g);
                }
            }
        }
    }

    QVector<WizardFileRecord> batchRecords;
    batchRecords.reserve(visItems.size());
    for (const MovePlanItem &m : visItems) {
        WizardFileRecord rec;
        if (const WizardFileRecord *existing = recByPath.value(m.sourcePath, nullptr)) {
            rec = *existing;
        } else {
            const QFileInfo fi(m.sourcePath);
            rec.path = m.sourcePath;
            rec.ext = fi.suffix().toLower();
            rec.sizeBytes = m.sizeBytes;
            rec.date = fi.lastModified().date();
            rec.parentDirPath = QDir::cleanPath(fi.absolutePath());
            rec.parentDirName = QFileInfo(rec.parentDirPath).fileName();
        }
        if (const AudioGroupCluster *grp = albumClusterByPath.value(rec.path, nullptr)) {
            if (grp->isCompilation) {
                rec.isCompilation = true;
                if (rec.albumArtist.isEmpty() && !grp->artist.isEmpty()) rec.albumArtist = grp->artist;
            } else if (rec.albumArtist.isEmpty() && rec.artist.isEmpty() && !grp->artist.isEmpty()) {
                rec.albumArtist = grp->artist;
            }
            if (rec.album.isEmpty() && !grp->album.isEmpty()) rec.album = grp->album;
            if (rec.year.isEmpty() && !grp->year.isEmpty()) rec.year = grp->year;
        }
        batchRecords.append(std::move(rec));
    }

    m_lastSavePlannerPaths.clear();
    m_lastSavePlannerPaths.reserve(batchRecords.size());
    for (const WizardFileRecord &r : batchRecords) {
        m_lastSavePlannerPaths.append(r.path);
    }
    m_lastSavePlannerGroupId = explicitGroupId;

    const QString suggestedName = suggestedFolderNameForSelection(explicitPaths, explicitGroupId);
    m_savePlannerPage->configure(m_currentFolder, m_activeCategory, batchRecords, m_destRootFolder, suggestedName,
                                 m_activeWorkingFiles.size());
    m_pages->setCurrentIndex(2);
    updateHeaderBreadcrumb();
}

void FolderOrganizeWizard::executePlannedMove(const QList<MovePlanItem> &itemsToMove,
                                              const QString &baseDestFolder,
                                              const QString &effectiveRootDir)
{
    if (m_isBusy || itemsToMove.isEmpty() || effectiveRootDir.isEmpty()) return;
    if (!baseDestFolder.isEmpty()) {
        m_destRootFolder = baseDestFolder;
    }

    // Smart collision check: identical file already in destination opens shared Duplicates view
    auto sha256Of = [](const QString &path) -> QByteArray {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return {};
        QCryptographicHash h(QCryptographicHash::Sha256);
        h.addData(&f);
        return h.result();
    };

    QList<DuplicateGroup> destConflicts;
    for (const MovePlanItem &m : itemsToMove) {
        const QFileInfo srcFi(m.sourcePath);
        const QString destDir = QFileInfo(m.destPath).absolutePath();
        const QString sameNameDest = m.destPath;
        if (QDir::cleanPath(sameNameDest) == QDir::cleanPath(m.sourcePath)) continue;
        const QFileInfo dstFi(sameNameDest);
        if (!dstFi.exists() || !dstFi.isFile() || dstFi.size() != srcFi.size()) continue;

        const QByteArray srcHash = sha256Of(m.sourcePath);
        if (srcHash.isEmpty() || srcHash != sha256Of(sameNameDest)) continue;

        DuplicateGroup grp;
        grp.kind = DuplicateKind::Exact;
        grp.title = tr("Already in destination");
        grp.detail = tr("Identical file already exists in %1").arg(destDir);

        DuplicateItem existingItem;
        existingItem.path = sameNameDest;
        existingItem.fileName = dstFi.fileName();
        existingItem.sizeBytes = dstFi.size();
        existingItem.recommendedKeep = true;
        existingItem.qualitySummary = tr("Existing copy in destination");
        grp.items.append(existingItem);

        DuplicateItem incomingItem;
        incomingItem.path = m.sourcePath;
        incomingItem.fileName = srcFi.fileName();
        incomingItem.sizeBytes = srcFi.size();
        incomingItem.recommendedKeep = false;
        incomingItem.qualitySummary = tr("Incoming duplicate");
        grp.items.append(incomingItem);

        destConflicts.append(grp);
    }

    if (!destConflicts.isEmpty()) {
        m_dupReturnPage = 2;
        if (m_btnDupScan) m_btnDupScan->setVisible(false);
        if (m_pages) m_pages->setCurrentIndex(3);
        updateHeaderBreadcrumb();
        populateWizardDuplicatesTable(destConflicts, false);
        setWizardStatus(false, tr("Found %1 identical file(s) already in the destination folder. Review or trash duplicates before moving.")
            .arg(destConflicts.size()));
        return;
    }

    const QString msg = tr("Move %1 %2 file(s) to:\n%3\n\n(Undo rollback will be saved.)")
        .arg(itemsToMove.size()).arg(categoryDisplayName(m_activeCategory), effectiveRootDir);

    if (!askThemedConfirm(this, tr("Confirm Organization"), msg, tr("Move Files"), false, true)) {
        return;
    }

    int applied = 0;
    QStringList errors;
    // Prune source subdirectories that become empty after moving files (strictly inside m_currentFolder)
    FolderStudioEngine::executeOrganizePlan(itemsToMove, m_currentFolder, false, true, true, &applied, &errors);
    m_totalOrganizedInSession += applied;

    if (applied > 0) {
        m_lastSavedDestDir = effectiveRootDir;
    }

    if (!errors.isEmpty()) {
        showThemedMessage(this, tr("Completed with Warnings"),
                          tr("Processed %1 file(s).\n\nErrors:\n%2").arg(applied).arg(errors.mid(0, 8).join(QLatin1Char('\n'))), true);
    }

    // Prune moved files from working sets (including case-only renames on case-insensitive filesystems)
    QSet<QString> movedSet;
    for (const MovePlanItem &m : itemsToMove) {
        const bool movedOrRenamed = !QFileInfo::exists(m.sourcePath) ||
            (QDir::cleanPath(m.sourcePath) != QDir::cleanPath(m.destPath) &&
             QFileInfo::exists(m.destPath) &&
             QFileInfo(m.sourcePath) == QFileInfo(m.destPath));
        if (movedOrRenamed) movedSet.insert(m.sourcePath);
    }
    QVector<WizardFileRecord> remRecs;
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (!movedSet.contains(r.path) && QFileInfo::exists(r.path)) remRecs.append(r);
    }
    m_categoryRecords = std::move(remRecs);

    auto prune = [&movedSet](QStringList &list) {
        QStringList kept;
        for (const QString &p : list) {
            if (!movedSet.contains(p) && QFileInfo::exists(p)) kept.append(p);
        }
        list = std::move(kept);
    };
    prune(m_activeCategoryAllFiles);
    prune(m_activeSubcatFiles);
    prune(m_activeWorkingFiles);
    prune(m_inventoryByCategory[static_cast<int>(m_activeCategory)]);

    if (m_onFolderModified) m_onFolderModified();

    // Continuous workflow: if files remain in this category, return to Page 1 for the next event/batch!
    if (!m_categoryRecords.isEmpty()) {
        m_selectedEventIds.clear();
        m_selectedAudioGroupIds.clear();
        m_selectedGenericGroupIds.clear();
        if (m_pages) m_pages->setCurrentIndex(1);
        rebuildPhotoEvents();
        rebuildAudioGroups();
        rebuildGenericGroups();
        refreshGroupModeOptions();
        updateHeaderBreadcrumb();
        refreshGroupSavePreview();
        runBackgroundDuplicatesCheck();
        if (applied > 0) {
            setWizardStatus(false, tr("Moved %1 file(s) to %2 — %3 remaining.")
                .arg(applied).arg(QFileInfo(effectiveRootDir).fileName()).arg(m_categoryRecords.size()));
        }
        return;
    }

    enterFinalSummaryStep();
}

void FolderOrganizeWizard::runBackgroundDuplicatesCheck()
{
    if (m_dupCancelFlag) m_dupCancelFlag->store(true, std::memory_order_relaxed);
    if (m_activeWorkingFiles.size() < 2) {
        m_cachedDupGroups.clear();
        if (m_btnReviewDuplicates) m_btnReviewDuplicates->setVisible(false);
        if (m_pages && m_pages->currentIndex() == 3) {
            populateWizardDuplicatesTable({}, true);
        }
        return;
    }

    m_dupCancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_dupCancelFlag;
    auto alive = m_aliveFlag;
    const QStringList files = m_activeWorkingFiles;
    const RenameCategoryFilter cat = m_activeCategory;
    const QVector<WizardFileRecord> catRecs = (cat == RenameCategoryFilter::Audio) ? m_categoryRecords : QVector<WizardFileRecord>{};

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, files, cat, catRecs]() {
        QList<DuplicateGroup> groups;
        if (cat == RenameCategoryFilter::Audio) {
            // Intra-folder / intra-album duplicate detection:
            // Scoped by parent folder (so separate album folders never collide), grouping tracks with
            // identical or near-identical titles (1-2 char typo tolerance such as "Teddy Pickers"/"Teddy Picker"
            // or "Fluorescent"/"Flourescent") within the same disc.
            auto normTitleKey = [](const QString &raw) -> QString {
                QString out;
                out.reserve(raw.size());
                for (const QChar &ch : raw.toLower()) {
                    if (ch.isLetterOrNumber()) out.append(ch);
                }
                return out;
            };
            auto titlesNearEqual = [](const QString &a, const QString &b) -> bool {
                if (a == b) return true;
                if (a.size() < 6 || b.size() < 6) return false;
                if (qAbs(a.size() - b.size()) > 2) return false;
                // Levenshtein distance <= 2 for typos/transpositions ("flourescent" vs "fluorescent", "pickers" vs "picker")
                const int m = a.size(), n = b.size();
                QVector<int> prev(n + 1), cur(n + 1);
                for (int j = 0; j <= n; ++j) prev[j] = j;
                for (int i = 1; i <= m; ++i) {
                    cur[0] = i;
                    int rowMin = cur[0];
                    for (int j = 1; j <= n; ++j) {
                        const int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
                        cur[j] = qMin(qMin(prev[j] + 1, cur[j - 1] + 1), prev[j - 1] + cost);
                        rowMin = qMin(rowMin, cur[j]);
                    }
                    if (rowMin > 2) return false;
                    prev.swap(cur);
                }
                return prev[n] <= 2;
            };

            const QSet<QString> activeSet(files.begin(), files.end());
            QHash<QString, QVector<WizardFileRecord>> byAlbumScope;
            for (const WizardFileRecord &r : catRecs) {
                if (!activeSet.contains(r.path)) continue;
                const int disc = r.discNumber > 0 ? r.discNumber : 1;
                const QString dirClean = QDir::cleanPath(r.parentDirPath);
                const QString scopeKey = !dirClean.isEmpty()
                    ? QStringLiteral("dir:%1|d:%2").arg(dirClean).arg(disc)
                    : QStringLiteral("alb:%1|d:%2").arg(r.album.trimmed().toLower()).arg(disc);
                byAlbumScope[scopeKey].append(r);
            }

            for (auto it = byAlbumScope.cbegin(); it != byAlbumScope.cend(); ++it) {
                if (cancel->load(std::memory_order_relaxed)) break;
                const QVector<WizardFileRecord> &scopeRecs = it.value();
                if (scopeRecs.size() < 2) continue;

                // Group by normalized track title (with <=2 edit distance tolerance) or exact file size when untagged
                QVector<QPair<QString, QVector<WizardFileRecord>>> byTrackList;
                for (const WizardFileRecord &r : scopeRecs) {
                    const QString tKey = normTitleKey(r.title);
                    const QString key = !tKey.isEmpty()
                        ? QStringLiteral("t:") + tKey
                        : QStringLiteral("sz:%1").arg(r.sizeBytes);
                    bool merged = false;
                    for (auto &bucket : byTrackList) {
                        if (bucket.first == key || (!tKey.isEmpty() && bucket.first.startsWith(QLatin1String("t:"))
                                                    && titlesNearEqual(bucket.first.mid(2), tKey))) {
                            bucket.second.append(r);
                            merged = true;
                            break;
                        }
                    }
                    if (!merged) {
                        byTrackList.append({ key, { r } });
                    }
                }

                for (const auto &bucket : byTrackList) {
                    const QVector<WizardFileRecord> &cands = bucket.second;
                    if (cands.size() < 2) continue;
                    if (cancel->load(std::memory_order_relaxed)) break;

                    // Fast-path: if a 2-file bucket has the same lossless format (e.g. both FLAC) and a >20%
                    // file size difference (>300 KB), skip ffprobe completely — they are distinct tracks.
                    if (cands.size() == 2) {
                        const QString ext0 = cands[0].ext.toLower();
                        const QString ext1 = cands[1].ext.toLower();
                        static const QSet<QString> kFastLosslessExts = {
                            QStringLiteral("flac"), QStringLiteral("wav"), QStringLiteral("aiff"),
                            QStringLiteral("aif"), QStringLiteral("alac"), QStringLiteral("ape"),
                            QStringLiteral("wv")
                        };
                        if (ext0 == ext1 && kFastLosslessExts.contains(ext0)) {
                            const qint64 diff = qAbs(cands[0].sizeBytes - cands[1].sizeBytes);
                            const qint64 maxSz = qMax(cands[0].sizeBytes, cands[1].sizeBytes);
                            if (maxSz > 0 && diff > 300 * 1024
                                && (static_cast<double>(diff) / static_cast<double>(maxSz)) > 0.20) {
                                continue;
                            }
                        }
                    }

                    // Probe technical audio properties (duration, bitrate, sample rate) only for
                    // candidate pairs sharing a similar title so we never flag distinct multi-part
                    // tracks (e.g. Pink Floyd "Pigs on the Wing 1" vs "2", "In the Flesh?" vs "In the Flesh",
                    // "Another Brick in the Wall Pt. 1/2/3") as duplicates.
                    QVector<AudioMetadata> metas;
                    metas.reserve(cands.size());
                    for (const WizardFileRecord &r : cands) {
                        metas.append(AudioProcessor::readMetadata(r.path));
                    }

                    auto extractPartDigits = [](const QString &title) -> QStringList {
                        // Strip trailing OS/split copy suffixes like "(1)", "(2)", "- Copy 2" so
                        // repeated splits are not mistaken for intentional multi-part tracks.
                        static const QRegularExpression reCopyTail(
                            QStringLiteral(R"((?:\(\d{1,3}\)|[-_\s]+(?:copy|copia)(?:\s*\d*)?)\s*$)"),
                            QRegularExpression::CaseInsensitiveOption);
                        QString cleaned = title.trimmed();
                        cleaned.remove(reCopyTail);
                        static const QRegularExpression reDigits(QStringLiteral(R"(\d+)"));
                        QStringList nums;
                        auto itNum = reDigits.globalMatch(cleaned);
                        while (itNum.hasNext()) {
                            nums.append(itNum.next().captured(0));
                        }
                        return nums;
                    };

                    auto middleAudioSampleHash = [](const QString &filePath, qint64 fileSize) -> QByteArray {
                        if (fileSize <= 0) return {};
                        QFile f(filePath);
                        if (!f.open(QIODevice::ReadOnly)) return {};
                        constexpr qint64 kSampleBytes = 16384;
                        const qint64 midOffset = qMax<qint64>(0, (fileSize / 2) - (kSampleBytes / 2));
                        if (!f.seek(midOffset)) return {};
                        const QByteArray chunk = f.read(kSampleBytes);
                        if (chunk.isEmpty()) return {};
                        return QCryptographicHash::hash(chunk, QCryptographicHash::Sha256);
                    };

                    auto areLikelySameTrack = [&](int i, int j) -> bool {
                        const WizardFileRecord &a = cands[i];
                        const WizardFileRecord &b = cands[j];
                        const AudioMetadata &ma = metas[i];
                        const AudioMetadata &mb = metas[j];

                        const QString extA = a.ext.toLower();
                        const QString extB = b.ext.toLower();
                        const bool sameFormat = (extA == extB);

                        static const QSet<QString> kLosslessExts = {
                            QStringLiteral("flac"), QStringLiteral("wav"), QStringLiteral("aiff"),
                            QStringLiteral("aif"), QStringLiteral("alac"), QStringLiteral("ape"),
                            QStringLiteral("wv")
                        };
                        const bool isLossless = kLosslessExts.contains(extA);

                        bool sameCompression = false;
                        if (sameFormat) {
                            if (isLossless) {
                                const bool sameRate = (ma.sampleRate <= 0 || mb.sampleRate <= 0
                                                       || ma.sampleRate == mb.sampleRate);
                                const bool sameDepth = (ma.bitsPerSample <= 0 || mb.bitsPerSample <= 0
                                                        || ma.bitsPerSample == mb.bitsPerSample);
                                sameCompression = sameRate && sameDepth;
                            } else {
                                // For lossy formats (MP3/AAC/OGG/Opus), treat bitrates within ±16 kbps as
                                // the same compression tier (tolerates minor VBR variance).
                                sameCompression = (ma.bitRate <= 0 || mb.bitRate <= 0
                                                   || qAbs(ma.bitRate - mb.bitRate) <= 16);
                            }
                        }

                        // 1. Same format + same compression/bitrate with significantly different file size
                        //    (> 5% and > 300 KB to allow tag/cover art padding) => NOT a duplicate.
                        const qint64 sizeDiff = qAbs(a.sizeBytes - b.sizeBytes);
                        const qint64 maxSize = qMax(a.sizeBytes, b.sizeBytes);
                        if (sameFormat && sameCompression && maxSize > 0) {
                            if (sizeDiff > 300 * 1024
                                && (static_cast<double>(sizeDiff) / static_cast<double>(maxSize)) > 0.05) {
                                return false;
                            }
                        }

                        // 2. Duration mismatch (> ±6 seconds) => NOT a duplicate (also guards mixed
                        //    FLAC+MP3 or different-bitrate pairs).
                        if (ma.durationMs > 0 && mb.durationMs > 0) {
                            if (qAbs(ma.durationMs - mb.durationMs) > 6000) {
                                return false;
                            }
                        }

                        // 3. Explicit different part numbers in BOTH titles (e.g. "Pigs on the Wing 1"
                        //    vs "Pigs on the Wing 2", even in CBR MP3 where size & duration match):
                        //    only treat as duplicate if middle audio bytes are byte-identical.
                        const QStringList digitsA = extractPartDigits(a.title);
                        const QStringList digitsB = extractPartDigits(b.title);
                        if (!digitsA.isEmpty() && !digitsB.isEmpty() && digitsA != digitsB) {
                            const QByteArray hA = middleAudioSampleHash(a.path, a.sizeBytes);
                            const QByteArray hB = middleAudioSampleHash(b.path, b.sizeBytes);
                            if (hA.isEmpty() || hA != hB) {
                                return false;
                            }
                        }

                        return true;
                    };

                    // Partition the bucket into verified duplicate clusters using connected components.
                    QVector<bool> visited(cands.size(), false);
                    for (int start = 0; start < cands.size(); ++start) {
                        if (visited[start]) continue;
                        QVector<int> cluster;
                        QVector<int> queue = { start };
                        visited[start] = true;
                        while (!queue.isEmpty()) {
                            const int cur = queue.takeFirst();
                            cluster.append(cur);
                            for (int nxt = 0; nxt < cands.size(); ++nxt) {
                                if (!visited[nxt] && areLikelySameTrack(cur, nxt)) {
                                    visited[nxt] = true;
                                    queue.append(nxt);
                                }
                            }
                        }
                        if (cluster.size() < 2) continue;

                        bool allSameSize = true;
                        for (int k = 1; k < cluster.size(); ++k) {
                            if (cands[cluster[k]].sizeBytes != cands[cluster[0]].sizeBytes) {
                                allSameSize = false;
                                break;
                            }
                        }

                        const WizardFileRecord &firstRec = cands[cluster.first()];
                        DuplicateGroup dg;
                        dg.kind = allSameSize ? DuplicateKind::Exact : DuplicateKind::AudioVideo;
                        dg.title = firstRec.title.isEmpty()
                            ? QFileInfo(firstRec.path).fileName()
                            : firstRec.title;
                        dg.detail = firstRec.album.isEmpty()
                            ? QFileInfo(firstRec.path).dir().dirName()
                            : firstRec.album;

                        for (int idx : cluster) {
                            const WizardFileRecord &r = cands[idx];
                            const AudioMetadata &m = metas[idx];
                            DuplicateItem dfi;
                            dfi.path = r.path;
                            dfi.fileName = QFileInfo(r.path).fileName();
                            dfi.sizeBytes = r.sizeBytes;

                            // StudioDuplicatesGallery already prepends file size; show format, bitrate & duration cleanly.
                            QStringList qualParts;
                            qualParts.append(r.ext.toUpper());
                            if (m.bitRate > 0) {
                                qualParts.append(QStringLiteral("%1 kbps").arg(m.bitRate));
                            }
                            if (m.durationMs > 0) {
                                const int totalSec = static_cast<int>((m.durationMs + 500) / 1000);
                                qualParts.append(QStringLiteral("%1:%2")
                                                     .arg(totalSec / 60)
                                                     .arg(totalSec % 60, 2, 10, QLatin1Char('0')));
                            }
                            dfi.qualitySummary = qualParts.join(QStringLiteral(" • "));
                            dfi.recommendedKeep = dg.items.isEmpty();
                            dg.items.append(std::move(dfi));
                        }
                        // Keep the largest (highest bitrate/lossless) file; on equal size, keep the clean original
                        // filename without copy suffixes (e.g. "_01", "_2", " (1)", " - Copy") and shorter stems.
                        auto isCopySuffixedStem = [](const QString &fileName) -> bool {
                            const QString stem = QFileInfo(fileName).completeBaseName();
                            static const QRegularExpression reCopySuffix(
                                QStringLiteral(R"((?:_\d{1,3}|\(\d{1,3}\)|[-_\s]+(?:copy|copia)(?:\s*\d*)?)\s*$)"),
                                QRegularExpression::CaseInsensitiveOption);
                            return reCopySuffix.match(stem).hasMatch();
                        };
                        auto isBetterKeep = [&](const DuplicateItem &cand, const DuplicateItem &curBest) -> bool {
                            if (cand.sizeBytes != curBest.sizeBytes) {
                                return cand.sizeBytes > curBest.sizeBytes;
                            }
                            const bool candCopy = isCopySuffixedStem(cand.fileName);
                            const bool bestCopy = isCopySuffixedStem(curBest.fileName);
                            if (candCopy != bestCopy) return !candCopy;
                            if (cand.fileName.length() != curBest.fileName.length()) {
                                return cand.fileName.length() < curBest.fileName.length();
                            }
                            return cand.fileName.localeAwareCompare(curBest.fileName) < 0;
                        };

                        int bestIdx = 0;
                        for (int k = 1; k < dg.items.size(); ++k) {
                            if (isBetterKeep(dg.items[k], dg.items[bestIdx])) {
                                dg.items[bestIdx].recommendedKeep = false;
                                bestIdx = k;
                                dg.items[bestIdx].recommendedKeep = true;
                            }
                        }
                        groups.append(std::move(dg));
                    }
                }
            }
        } else {
            groups = FolderStudioEngine::scanDuplicatesForFiles(files, cat, 90, *cancel);
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, groups]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_dupCancelFlag) return;
                if (cancel->load(std::memory_order_relaxed)) return;
                rawSelf->m_cachedDupGroups = groups;
                if (rawSelf->m_btnReviewDuplicates) {
                    rawSelf->m_btnReviewDuplicates->setVisible(rawSelf->m_activeCategory != RenameCategoryFilter::Audio && !groups.isEmpty());
                    if (!groups.isEmpty()) {
                        rawSelf->m_btnReviewDuplicates->setText(tr("Duplicates (%1)").arg(groups.size()));
                    }
                }
                if (rawSelf->m_pages && rawSelf->m_pages->currentIndex() == 3) {
                    rawSelf->populateWizardDuplicatesTable(groups);
                } else if (rawSelf->m_activeCategory == RenameCategoryFilter::Audio && !groups.isEmpty() &&
                           rawSelf->m_pages && rawSelf->m_pages->currentIndex() == 1) {
                    // Refresh Audio sidebar dots so newly detected intra-album "🔴 Dup (N)" badges appear immediately
                    rawSelf->populatePlanGallery(rawSelf->m_activePlan);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::openDuplicatesPage()
{
    if (!m_pages) return;
    m_dupReturnPage = 1;
    if (m_btnDupScan) m_btnDupScan->setVisible(m_activeCategory != RenameCategoryFilter::Audio);
    m_pages->setCurrentIndex(3);
    updateHeaderBreadcrumb();
    populateWizardDuplicatesTable(m_cachedDupGroups);
}

void FolderOrganizeWizard::populateWizardDuplicatesTable(const QList<DuplicateGroup> &groups, bool updateSourceCache)
{
    if (updateSourceCache) {
        m_cachedDupGroups = groups;
        if (m_btnReviewDuplicates) {
            m_btnReviewDuplicates->setVisible(m_activeCategory != RenameCategoryFilter::Audio && !groups.isEmpty());
            if (!groups.isEmpty()) {
                m_btnReviewDuplicates->setText(tr("Duplicates (%1)").arg(groups.size()));
            }
        }
    }
    if (groups.isEmpty()) {
        if (m_dupGallery) {
            m_dupGallery->setGroups({}, tr("✓ No duplicates found in these %1 file(s)!").arg(m_activeWorkingFiles.size()));
        }
        if (m_btnDupSelectRec) m_btnDupSelectRec->setVisible(false);
        m_btnDupTrash->setVisible(false);
        if (m_pages && m_pages->currentIndex() == 3) {
            setWizardStatus(false, tr("No duplicates found."));
        }
        return;
    }

    if (m_dupGallery) {
        m_dupGallery->setBaseFolder(m_currentFolder);
        m_dupGallery->setGroups(groups, QString(), m_activeCategory == RenameCategoryFilter::Audio);
    }
    if (m_btnDupSelectRec) {
        m_btnDupSelectRec->setVisible(true);
        m_btnDupSelectRec->setEnabled(!m_isBusy);
    }
    m_btnDupTrash->setVisible(true);
    const int dupCnt = m_dupGallery ? m_dupGallery->checkedCount() : 0;
    m_btnDupTrash->setEnabled(dupCnt > 0);
    m_btnDupTrash->setText(dupCnt > 0
        ? tr("Trash Checked (%1)").arg(dupCnt)
        : tr("Trash Checked Duplicates"));
    if (m_pages && m_pages->currentIndex() == 3) {
        setWizardStatus(false, tr("Found %1 duplicate group(s). Checked copies go to Trash (double-click to preview).").arg(groups.size()));
    }
}

void FolderOrganizeWizard::trashCheckedWizardDuplicates()
{
    const QStringList checkedPaths = m_dupGallery ? m_dupGallery->safeCheckedPathsToTrash() : QStringList();
    if (checkedPaths.isEmpty()) {
        showThemedMessage(this, tr("Nothing to Trash"),
                          tr("No safe duplicate copies are checked (at least one file per group must remain unchecked)."), false);
        return;
    }

    if (!askThemedConfirm(this, tr("Move Checked Duplicates to Trash"),
                          tr("Move %1 checked duplicate file(s) to the system Trash?").arg(checkedPaths.size()),
                          tr("Move to Trash"), true, false)) {
        return;
    }

    int trashed = 0;
    QStringList errors;
    FolderStudioEngine::trashItems(checkedPaths, &trashed, &errors);
    if (!errors.isEmpty()) {
        showThemedMessage(this, tr("Trash Completed with Warnings"),
            tr("Moved %1 duplicate file(s) to Trash.\n\nErrors:\n%2").arg(trashed).arg(errors.mid(0, 8).join(QLatin1Char('\n'))), true);
    }

    QSet<QString> removedSet;
    for (const QString &p : checkedPaths) {
        if (!QFileInfo::exists(p)) removedSet.insert(p);
    }
    QVector<WizardFileRecord> remRecs;
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (!removedSet.contains(r.path) && QFileInfo::exists(r.path)) remRecs.append(r);
    }
    m_categoryRecords = std::move(remRecs);

    auto prune = [&removedSet](QStringList &list) {
        QStringList kept;
        for (const QString &p : list) {
            if (!removedSet.contains(p) && QFileInfo::exists(p)) kept.append(p);
        }
        list = std::move(kept);
    };
    prune(m_activeCategoryAllFiles);
    prune(m_activeSubcatFiles);
    prune(m_activeWorkingFiles);
    prune(m_inventoryByCategory[static_cast<int>(m_activeCategory)]);

    QList<MovePlanItem> remPlan;
    remPlan.reserve(m_activePlan.size());
    for (const MovePlanItem &m : m_activePlan) {
        if (!removedSet.contains(m.sourcePath) && QFileInfo::exists(m.sourcePath)) remPlan.append(m);
    }
    m_activePlan = std::move(remPlan);

    if (m_onFolderModified) m_onFolderModified();
    updateHeaderBreadcrumb();

    if (m_categoryRecords.isEmpty()) {
        enterFinalSummaryStep();
        return;
    }

    // Immediately rebuild photo/audio/generic groups & gallery so returning to Page 1 is 100% up-to-date
    rebuildPhotoEvents();
    rebuildAudioGroups();
    rebuildGenericGroups();
    populatePlanGallery(m_activePlan);
    if (m_dupReturnPage == 2 || m_activeCategory == RenameCategoryFilter::Audio) {
        // Keep the current scoped view (destination conflicts or single-album Audio duplicates)
        // without pulling in duplicates from other albums.
        if (m_dupGallery) {
            for (const QString &p : removedSet) {
                m_dupGallery->removeFilePath(p);
            }
            const int remGroups = m_dupGallery->groups().size();
            if (m_btnDupTrash) {
                m_btnDupTrash->setVisible(remGroups > 0);
                m_btnDupTrash->setEnabled(!m_isBusy && m_dupGallery->checkedCount() > 0);
            }
            if (m_dupReturnPage == 2) {
                setWizardStatus(false, remGroups > 0
                    ? tr("%1 destination conflict(s) remaining. Review or click Back to proceed.").arg(remGroups)
                    : tr("All destination conflicts resolved! Click Back to proceed with moving."));
            } else {
                setWizardStatus(false, remGroups > 0
                    ? tr("%1 duplicate group(s) remaining in this album.").arg(remGroups)
                    : tr("All duplicates in this album moved to Trash! Click Back to return."));
            }
        }
        if (m_activeCategory == RenameCategoryFilter::Audio) {
            // Also prune trashed files from m_cachedDupGroups so sidebar "🔴 Dup (N)" dots stay accurate
            QList<DuplicateGroup> nextCached;
            for (DuplicateGroup dg : m_cachedDupGroups) {
                QList<DuplicateItem> kept;
                for (const DuplicateItem &di : dg.items) {
                    if (!removedSet.contains(di.path)) kept.append(di);
                }
                if (kept.size() >= 2) {
                    dg.items = std::move(kept);
                    nextCached.append(std::move(dg));
                }
            }
            m_cachedDupGroups = std::move(nextCached);
            populatePlanGallery(m_activePlan);
        }
    } else {
        runBackgroundDuplicatesCheck();
    }
}

void FolderOrganizeWizard::enterFinalSummaryStep()
{
    m_pages->setCurrentIndex(4);
    updateHeaderBreadcrumb();
    refreshUndoState();
    m_lblFinalSummary->setText(tr("Organization finished! (%1 file(s) organized in this session)")
        .arg(m_totalOrganizedInSession));
    runFinalSummaryScan();
}

void FolderOrganizeWizard::runFinalSummaryScan()
{
    if (m_currentFolder.isEmpty()) return;
    if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    const QString folder = m_currentFolder;
    const bool recursive = m_chkRecursive && m_chkRecursive->isChecked();

    m_isBusy = true;
    m_btnCleanFinal->setEnabled(false);
    if (m_btnFinalUndo) m_btnFinalUndo->setEnabled(false);
    m_btnTrashSourceFolder->setVisible(false);
    m_btnTrashSourceFolder->setEnabled(false);
    m_tableFinalCleanup->setRowCount(0);
    m_tableRemaining->setRowCount(0);
    m_remainingEntryPaths.clear();
    m_lblRemainingEmpty->setVisible(false);
    m_tableRemaining->setVisible(false);
    m_cleanupSection->setVisible(false);
    m_lblRemainingFiles->setText(tr("Checking remaining files, empty folders, and temp junk..."));

    struct RemainingEntry {
        QString path;
        QString name;
        QString ext;
        bool isDir = false;
        bool isEmptyDir = false;
        bool isSymlink = false;
        int childFileCount = 0;
        qint64 sizeBytes = 0;
    };

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, folder, recursive]() {
        // Always scan categorized user files recursively so non-empty subfolders are never
        // mistaken for "all files organized", even if the user disabled recursion on Step 1.
        const auto remGrouped = FolderStudioEngine::collectCategorizedUserFiles(folder, true, *cancel);
        const auto cleanup = FolderStudioEngine::scanCleanup(folder, recursive, *cancel);

        QSet<QString> cleanupPaths;
        cleanupPaths.reserve(cleanup.size());
        for (const CleanupItem &c : cleanup) {
            cleanupPaths.insert(c.path);
        }

        QVector<RemainingEntry> remainingEntries;
        const QFileInfoList entries = QDir(folder).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
            QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
        remainingEntries.reserve(entries.size());
        int nonCleanupFiles = 0;
        for (const QFileInfo &fi : entries) {
            if (cancel->load(std::memory_order_relaxed)) break;
            RemainingEntry e;
            e.path = fi.absoluteFilePath();
            e.name = fi.fileName();
            e.isSymlink = fi.isSymLink();
            e.isDir = fi.isDir() && !e.isSymlink;
            e.ext = e.isDir ? QString() : fi.suffix().toUpper();
            e.sizeBytes = e.isDir ? 0 : fi.size();
            if (e.isDir) {
                e.isEmptyDir = QDir(e.path).entryList(
                    QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty();
                if (!e.isEmptyDir) {
                    // Iteratively count non-symlink files inside this subfolder while pruning
                    // VCS/build/dependency directories so large repos never freeze Summary.
                    static const QSet<QString> s_prunedDirs = {
                        QStringLiteral(".git"), QStringLiteral(".svn"), QStringLiteral(".hg"),
                        QStringLiteral("node_modules"), QStringLiteral(".venv"), QStringLiteral("venv"),
                        QStringLiteral("__pycache__"), QStringLiteral(".cache"), QStringLiteral("build"),
                        QStringLiteral("dist"), QStringLiteral("target"), QStringLiteral(".idea"),
                        QStringLiteral(".vscode"), QStringLiteral("cmakefiles")
                    };
                    QStringList dirStack{e.path};
                    while (!dirStack.isEmpty()) {
                        if (cancel->load(std::memory_order_relaxed)) break;
                        const QString curDir = dirStack.takeLast();
                        const QFileInfoList subEntries = QDir(curDir).entryInfoList(
                            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                            QDir::NoSort);
                        for (const QFileInfo &sfi : subEntries) {
                            if (cancel->load(std::memory_order_relaxed)) break;
                            if (sfi.isSymLink()) {
                                ++e.childFileCount;
                                const QString sp = sfi.absoluteFilePath();
                                if (!cleanupPaths.contains(sp)) ++nonCleanupFiles;
                                continue;
                            }
                            if (sfi.isDir()) {
                                const QString dLower = sfi.fileName().toLower();
                                if (s_prunedDirs.contains(dLower) ||
                                    dLower.startsWith(QLatin1String("build_")) ||
                                    dLower.startsWith(QLatin1String("build-"))) {
                                    continue;
                                }
                                dirStack.append(sfi.absoluteFilePath());
                            } else {
                                ++e.childFileCount;
                                const QString sp = sfi.absoluteFilePath();
                                if (!cleanupPaths.contains(sp)) ++nonCleanupFiles;
                            }
                        }
                    }
                }
            } else if (!cleanupPaths.contains(e.path)) {
                ++nonCleanupFiles;
            }
            remainingEntries.append(std::move(e));
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, remGrouped, cleanup, remainingEntries, nonCleanupFiles]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                rawSelf->refreshUndoState();
                if (cancel->load(std::memory_order_relaxed)) return;

                const int nImg = remGrouped.value(static_cast<int>(RenameCategoryFilter::Images)).size();
                const int nDoc = remGrouped.value(static_cast<int>(RenameCategoryFilter::Documents)).size();
                const int nAud = remGrouped.value(static_cast<int>(RenameCategoryFilter::Audio)).size();
                const int nVid = remGrouped.value(static_cast<int>(RenameCategoryFilter::Video)).size();
                const int nArc = remGrouped.value(static_cast<int>(RenameCategoryFilter::Archives)).size();
                const int nOth = remGrouped.value(static_cast<int>(RenameCategoryFilter::Other)).size();
                const int remTotal = nImg + nDoc + nAud + nVid + nArc + nOth;

                if (remainingEntries.isEmpty()) {
                    rawSelf->m_lblRemainingFiles->setText(tr("All files have been moved — this folder is now empty."));
                } else if (remTotal > 0) {
                    QStringList parts;
                    if (nImg > 0) parts << tr("Images: %1").arg(nImg);
                    if (nDoc > 0) parts << tr("Documents: %1").arg(nDoc);
                    if (nAud > 0) parts << tr("Audio: %1").arg(nAud);
                    if (nVid > 0) parts << tr("Video: %1").arg(nVid);
                    if (nArc > 0) parts << tr("Archives: %1").arg(nArc);
                    if (nOth > 0) parts << tr("Other: %1").arg(nOth);
                    rawSelf->m_lblRemainingFiles->setText(
                        tr("Files remaining in this folder or its subfolders: %1 (%2)")
                            .arg(remTotal).arg(parts.join(QStringLiteral(" • "))));
                } else if (nonCleanupFiles == 0 && !cleanup.isEmpty()) {
                    rawSelf->m_lblRemainingFiles->setText(
                        tr("No user files remain. Clean up the %1 empty folder(s) / temporary item(s) below before trashing this folder.")
                            .arg(cleanup.size()));
                } else if (nonCleanupFiles > 0) {
                    rawSelf->m_lblRemainingFiles->setText(
                        tr("%1 item(s) still remain in this folder (%2 file(s) in total, including subfolders). This folder cannot be trashed while it still contains files.")
                            .arg(remainingEntries.size()).arg(nonCleanupFiles));
                } else {
                    rawSelf->m_lblRemainingFiles->setText(
                        tr("%1 item(s) still remain in this folder. This folder can only be trashed once it is completely empty.")
                            .arg(remainingEntries.size()));
                }

                rawSelf->m_remainingEntryPaths.clear();
                rawSelf->m_remainingEntryPaths.reserve(remainingEntries.size());
                if (remainingEntries.isEmpty()) {
                    rawSelf->m_lblRemainingEmpty->setVisible(true);
                    rawSelf->m_tableRemaining->setVisible(false);
                    // Only allow trashing the source folder once it is 100% empty.
                    rawSelf->m_btnTrashSourceFolder->setText(tr("Trash Empty Folder"));
                    rawSelf->m_btnTrashSourceFolder->setVisible(true);
                    rawSelf->m_btnTrashSourceFolder->setEnabled(true);
                } else {
                    rawSelf->m_lblRemainingEmpty->setVisible(false);
                    rawSelf->m_tableRemaining->setVisible(true);
                    rawSelf->m_tableRemaining->setUpdatesEnabled(false);
                    rawSelf->m_tableRemaining->blockSignals(true);
                    rawSelf->m_tableRemaining->setRowCount(remainingEntries.size());
                    for (int r = 0; r < remainingEntries.size(); ++r) {
                        const auto &e = remainingEntries.at(r);
                        rawSelf->m_remainingEntryPaths.append(e.path);
                        const QString prefix = e.isDir ? QStringLiteral("📁 ")
                                             : (e.isSymlink ? QStringLiteral("🔗 ") : QString());
                        auto *nameIt = new QTableWidgetItem(prefix + e.name);
                        nameIt->setToolTip(e.path);
                        rawSelf->m_tableRemaining->setItem(r, 0, nameIt);

                        const QString typeStr = e.isSymlink ? tr("Symlink")
                                              : (e.isDir ? (e.isEmptyDir ? tr("Empty Folder") : tr("Folder"))
                                                         : (e.ext.isEmpty() ? tr("File") : QStringLiteral(".%1").arg(e.ext)));
                        rawSelf->m_tableRemaining->setItem(r, 1, new QTableWidgetItem(typeStr));

                        QString sizeStr;
                        if (e.isDir) {
                            if (e.isEmptyDir) {
                                sizeStr = tr("Empty");
                            } else if (e.childFileCount > 0) {
                                sizeStr = tr("%1 file(s)").arg(e.childFileCount);
                            } else {
                                sizeStr = tr("Subfolders");
                            }
                        } else {
                            sizeStr = FolderStudioEngine::formatBytes(e.sizeBytes);
                        }
                        rawSelf->m_tableRemaining->setItem(r, 2, new QTableWidgetItem(sizeStr));
                    }
                    rawSelf->m_tableRemaining->blockSignals(false);
                    rawSelf->m_tableRemaining->setUpdatesEnabled(true);
                    // Never offer one-click trashing while any item or subfolder remains.
                    rawSelf->m_btnTrashSourceFolder->setVisible(false);
                    rawSelf->m_btnTrashSourceFolder->setEnabled(false);
                }

                rawSelf->m_btnOrganizeRemaining->setVisible(remTotal > 0);
                const QString openTarget = (!rawSelf->m_lastSavedDestDir.isEmpty() && QDir(rawSelf->m_lastSavedDestDir).exists())
                    ? rawSelf->m_lastSavedDestDir
                    : rawSelf->m_destRootFolder;
                const bool canOpenDest = rawSelf->m_onOpenFolderRequested
                    && !openTarget.isEmpty()
                    && QDir(openTarget).exists()
                    && QDir(openTarget).canonicalPath() != QDir(rawSelf->m_currentFolder).canonicalPath();
                rawSelf->m_btnOpenDest->setVisible(canOpenDest);

                rawSelf->m_finalCleanupItems = cleanup;
                rawSelf->m_cleanupSection->setVisible(!cleanup.isEmpty());
                rawSelf->m_tableFinalCleanup->setUpdatesEnabled(false);
                rawSelf->m_tableFinalCleanup->blockSignals(true);
                rawSelf->m_tableFinalCleanup->setRowCount(cleanup.size());
                for (int r = 0; r < cleanup.size(); ++r) {
                    const CleanupItem &c = cleanup.at(r);
                    QString kindStr;
                    switch (c.kind) {
                    case CleanupKind::EmptyDir:      kindStr = tr("Empty Folder"); break;
                    case CleanupKind::BrokenSymlink: kindStr = tr("Broken Symlink"); break;
                    case CleanupKind::ZeroByteFile:  kindStr = tr("0-Byte File"); break;
                    case CleanupKind::TempJunk:      kindStr = tr("Temp Junk"); break;
                    }
                    auto *catIt = new QTableWidgetItem(kindStr);
                    catIt->setFlags(catIt->flags() | Qt::ItemIsUserCheckable);
                    catIt->setCheckState(Qt::Checked);
                    rawSelf->m_tableFinalCleanup->setItem(r, 0, catIt);
                    rawSelf->m_tableFinalCleanup->setItem(r, 1, new QTableWidgetItem(rawSelf->relativeDisplayPath(c.path)));
                    rawSelf->m_tableFinalCleanup->setItem(r, 2, new QTableWidgetItem(
                        c.kind == CleanupKind::EmptyDir ? QStringLiteral("—") : FolderStudioEngine::formatBytes(c.sizeBytes)));
                }
                rawSelf->m_tableFinalCleanup->blockSignals(false);
                rawSelf->m_tableFinalCleanup->setUpdatesEnabled(true);
                rawSelf->m_btnCleanFinal->setEnabled(!cleanup.isEmpty());
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::trashSourceFolder()
{
    if (m_currentFolder.isEmpty() || m_isBusy) return;

    const QFileInfo folderFi(m_currentFolder);
    if (!folderFi.exists() || !folderFi.isDir()) return;

    const QString folderName = folderFi.fileName().isEmpty() ? m_currentFolder : folderFi.fileName();
    const int currentItemCount = QDir(m_currentFolder).entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).size();

    // Safety guard: refuse to trash the source folder if anything still exists inside it.
    if (currentItemCount > 0) {
        showThemedMessage(
            this,
            tr("Folder Is Not Empty"),
            tr("Folder \"%1\" still contains %2 item(s) and cannot be trashed from here.\n\n"
               "Clean up any empty folders or temporary junk first, or move the remaining files.")
                .arg(folderName).arg(currentItemCount),
            false);
        runFinalSummaryScan();
        return;
    }

    const QString prompt = tr("Move the empty folder \"%1\" to the system Trash?").arg(folderName);

    if (!askThemedConfirm(this, tr("Move Folder to Trash"), prompt, tr("Move to Trash"), true, false)) {
        return;
    }

    QString nextFolder = (!m_lastSavedDestDir.isEmpty() && QDir(m_lastSavedDestDir).exists()
                          && QDir(m_lastSavedDestDir).canonicalPath() != QDir(m_currentFolder).canonicalPath())
        ? m_lastSavedDestDir
        : defaultSiblingDestRoot();

    const QString targetToTrash = m_currentFolder;
    if (!QFile::moveToTrash(targetToTrash)) {
        showThemedMessage(this, tr("Could Not Trash Folder"),
                          tr("Unable to move \"%1\" to the system Trash. Check permissions or close files in use.")
                              .arg(folderName), true);
        return;
    }

    m_currentFolder.clear();
    if (m_onOpenFolderRequested && !nextFolder.isEmpty() && QDir(nextFolder).exists()) {
        m_onOpenFolderRequested(nextFolder);
    } else if (m_onFolderModified) {
        m_onFolderModified();
    }
}

void FolderOrganizeWizard::trashCheckedFinalCleanup()
{
    if (m_isBusy) return;
    QStringList toTrash;
    for (int r = 0; r < m_tableFinalCleanup->rowCount() && r < m_finalCleanupItems.size(); ++r) {
        if (auto *it = m_tableFinalCleanup->item(r, 0)) {
            if (it->checkState() == Qt::Checked) toTrash.append(m_finalCleanupItems.at(r).path);
        }
    }
    if (toTrash.isEmpty()) return;

    if (!askThemedConfirm(this, tr("Clean Junk & Empty Folders"),
                          tr("Move %1 checked item(s) to the system Trash?").arg(toTrash.size()),
                          tr("Move to Trash"), true, false)) {
        return;
    }

    int trashed = 0;
    QStringList errors;
    FolderStudioEngine::trashItems(toTrash, &trashed, &errors);

    // Prune ancestor subdirectories inside m_currentFolder that just became empty after trashing
    // leaf folders/junk, so nested empty trees (e.g. Artist/Album/covers) clean up in a single click.
    const QString rootClean = QDir::cleanPath(m_currentFolder);
    const QString rootPrefix = rootClean + QLatin1Char('/');
    QSet<QString> candidateParents;
    for (const QString &p : toTrash) {
        const QString parentPath = QDir::cleanPath(QFileInfo(p).absolutePath());
        if (parentPath.startsWith(rootPrefix)) {
            candidateParents.insert(parentPath);
        }
    }
    QStringList sortedParents = candidateParents.values();
    std::sort(sortedParents.begin(), sortedParents.end(), [](const QString &a, const QString &b) {
        return a.length() > b.length();
    });
    for (const QString &startDir : sortedParents) {
        QString cur = startDir;
        while (!cur.isEmpty() && cur != rootClean && cur.startsWith(rootPrefix)) {
            QDir d(cur);
            if (!d.exists()) break;
            if (!d.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty()) break;
            if (!d.rmdir(cur)) break;
            const int slash = cur.lastIndexOf(QLatin1Char('/'));
            if (slash <= 0) break;
            cur = cur.left(slash);
        }
    }

    if (!errors.isEmpty()) {
        showThemedMessage(this, tr("Cleanup Completed with Warnings"),
            tr("Moved %1 item(s) to Trash.\n\nErrors:\n%2").arg(trashed).arg(errors.mid(0, 8).join(QLatin1Char('\n'))), true);
    }
    if (m_onFolderModified) m_onFolderModified();
    runFinalSummaryScan();
}

void FolderOrganizeWizard::triggerUndo()
{
    if (m_isBusy) return;
    if (!FolderStudioEngine::canUndoLastOperation(m_currentFolder)) return;
    if (!askThemedConfirm(this, tr("Undo Last Move"),
                          tr("Revert the last file organization move back to original locations?"),
                          tr("Undo Move"), false, true)) {
        return;
    }
    int restored = 0;
    QStringList errors;
    FolderStudioEngine::undoLastOperation(&restored, &errors, m_currentFolder);
    m_totalOrganizedInSession = std::max(0, m_totalOrganizedInSession - restored);
    if (m_lblFinalSummary) {
        m_lblFinalSummary->setText(tr("Organization finished! (%1 file(s) organized in this session)")
            .arg(m_totalOrganizedInSession));
    }
    if (!errors.isEmpty()) {
        showThemedMessage(this, tr("Undo Completed with Warnings"),
                          tr("Restored %1 file(s).\n\nErrors:\n%2").arg(restored).arg(errors.mid(0, 8).join(QLatin1Char('\n'))), true);
    }
    refreshUndoState();
    if (m_onFolderModified) m_onFolderModified();
    runFinalSummaryScan();
}

void FolderOrganizeWizard::scheduleVisiblePlanThumbnails()
{
    if (!m_chkHideThumbs || m_chkHideThumbs->isChecked()) return;
    if (m_thumbScrollTimer) m_thumbScrollTimer->start();
}

void FolderOrganizeWizard::loadVisiblePlanThumbnails()
{
    if (!m_chkHideThumbs || m_chkHideThumbs->isChecked()) return;
    // Skip decoding while the wizard is hidden (e.g. behind the viewer); showEvent() will
    // re-trigger reflow and thumbnail loading once the viewport geometry is visible again.
    if (!isVisible()) return;

    struct PendingThumb {
        int secIdx = -1; // -1 = m_planGallery, >= 0 = m_groupSections[secIdx].list
        int row = 0;
        QString path;
        QString audioCoverHint;
        bool hasEmbeddedCover = false;
    };
    QHash<QString, const WizardFileRecord *> audioRecByPath;
    if (m_activeCategory == RenameCategoryFilter::Audio) {
        audioRecByPath.reserve(m_categoryRecords.size());
        for (const WizardFileRecord &r : m_categoryRecords) {
            audioRecByPath.insert(r.path, &r);
        }
    }

    QVector<PendingThumb> pending;
    constexpr int kMaxBatchThumbs = 36; // Instant decode for visible screen + small buffer, rest lazy on scroll

    if (m_groupedScroll && !m_groupedScroll->isHidden() && !m_groupSections.isEmpty()) {
        const QRect scrollVp = m_groupedScroll->viewport()->rect().adjusted(0, -240, 0, 240);
        for (int s = 0; s < m_groupSections.size() && pending.size() < kMaxBatchThumbs; ++s) {
            const auto &sec = m_groupSections.at(s);
            if (!sec.card || !sec.list) continue;
            const QPoint cardTopLeft = sec.card->mapTo(m_groupedScroll->viewport(), QPoint(0, 0));
            const QRect cardRect(cardTopLeft, sec.card->size());
            if (!cardRect.intersects(scrollVp)) continue;

            for (int i = 0; i < sec.list->count() && pending.size() < kMaxBatchThumbs; ++i) {
                QListWidgetItem *it = sec.list->item(i);
                if (!it || !it->data(WizardGalleryDelegate::kRoleThumb).value<QPixmap>().isNull()) continue;
                const QRect itemRect = sec.list->visualItemRect(it);
                const QPoint itemTopLeft = sec.list->viewport()->mapTo(m_groupedScroll->viewport(), itemRect.topLeft());
                if (!QRect(itemTopLeft, itemRect.size()).intersects(scrollVp)) continue;

                const QString path = it->data(WizardGalleryDelegate::kRolePath).toString();
                auto cacheIt = m_thumbCache.constFind(path);
                if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
                    it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
                } else {
                    const WizardFileRecord *ar = audioRecByPath.value(path, nullptr);
                    pending.append({s, i, path, ar ? ar->folderCoverPath : QString(), ar ? ar->hasEmbeddedCover : false});
                }
            }
        }
    } else if (m_planGallery && m_planGallery->count() > 0) {
        const QRect vp = m_planGallery->viewport()->rect().adjusted(0, -180, 0, 180);
        for (int i = 0; i < m_planGallery->count() && pending.size() < kMaxBatchThumbs; ++i) {
            QListWidgetItem *it = m_planGallery->item(i);
            if (!it || !it->data(WizardGalleryDelegate::kRoleThumb).value<QPixmap>().isNull()) continue;
            const QRect r = m_planGallery->visualItemRect(it);
            if (!r.intersects(vp)) continue;
            const QString path = it->data(WizardGalleryDelegate::kRolePath).toString();
            auto cacheIt = m_thumbCache.constFind(path);
            if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
                it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
            } else {
                const WizardFileRecord *ar = audioRecByPath.value(path, nullptr);
                pending.append({-1, i, path, ar ? ar->folderCoverPath : QString(), ar ? ar->hasEmbeddedCover : false});
            }
        }
    }

    if (pending.isEmpty()) return;

    const uint64_t gen = m_thumbGeneration->fetch_add(1, std::memory_order_relaxed) + 1;
    auto genPtr = m_thumbGeneration;
    auto alive = m_aliveFlag;
    FolderOrganizeWizard *rawSelf = this;

    QThreadPool::globalInstance()->start([rawSelf, alive, genPtr, gen, pending]() {
        const QSize thumbSize(130, 86);
        QHash<QString, QImage> folderCoverCache;
        for (const auto &e : pending) {
            if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) return;
            QImage img;
            if (!e.audioCoverHint.isEmpty() && folderCoverCache.contains(e.audioCoverHint)) {
                img = folderCoverCache.value(e.audioCoverHint);
            } else {
                img = renderWizardThumb(e.path, thumbSize, e.audioCoverHint, e.hasEmbeddedCover);
                if (!e.audioCoverHint.isEmpty() && !img.isNull()) {
                    folderCoverCache.insert(e.audioCoverHint, img);
                }
            }
            if (img.isNull()) continue;
            const int secIdx = e.secIdx;
            const int row = e.row;
            const QString path = e.path;
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, genPtr, gen, secIdx, row, path, img]() {
                    if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) return;
                    if (rawSelf->m_chkHideThumbs && rawSelf->m_chkHideThumbs->isChecked()) return;
                    QListWidget *targetLw = nullptr;
                    if (secIdx < 0) {
                        targetLw = rawSelf->m_planGallery;
                    } else if (secIdx < rawSelf->m_groupSections.size()) {
                        targetLw = rawSelf->m_groupSections.at(secIdx).list;
                    }
                    if (!targetLw || row >= targetLw->count()) return;
                    QListWidgetItem *it = targetLw->item(row);
                    if (!it || it->data(WizardGalleryDelegate::kRolePath).toString() != path) return;
                    const QPixmap pix = QPixmap::fromImage(img);
                    if (rawSelf->m_thumbCache.size() >= 500) rawSelf->m_thumbCache.clear();
                    rawSelf->m_thumbCache.insert(path, pix);
                    it->setData(WizardGalleryDelegate::kRoleThumb, pix);
                }, Qt::QueuedConnection);
            }
        }
    });
}

void FolderOrganizeWizard::updateHeaderBreadcrumb()
{
    if (!m_pages) return;
    const int page = m_pages->currentIndex();
    if (m_btnReviewDuplicates) {
        m_btnReviewDuplicates->setVisible(page == 1 && m_activeCategory != RenameCategoryFilter::Audio && !m_cachedDupGroups.isEmpty());
    }
    if (m_isBusy) return;

    if (page == 0) {
        setWizardStatus(false, tr("Choose what to organize"));
    } else if (page == 1) {
        updatePlanSummary();
    } else if (page == 2) {
        setWizardStatus(false, tr("%1 • Save Planner").arg(categoryDisplayName(m_activeCategory)));
    } else if (page == 3) {
        setWizardStatus(false, m_cachedDupGroups.isEmpty()
            ? tr("%1 • Duplicates").arg(categoryDisplayName(m_activeCategory))
            : tr("%1 • Duplicates (%2 group(s))").arg(categoryDisplayName(m_activeCategory)).arg(m_cachedDupGroups.size()));
    } else if (page == 4) {
        setWizardStatus(false, tr("Summary & Cleanup"));
    }
}

QString FolderOrganizeWizard::categoryDisplayName(RenameCategoryFilter cat) const
{
    switch (cat) {
    case RenameCategoryFilter::Images:    return tr("Images");
    case RenameCategoryFilter::Documents: return tr("Documents");
    case RenameCategoryFilter::Audio:     return tr("Audio / Music");
    case RenameCategoryFilter::Video:     return tr("Video");
    case RenameCategoryFilter::Media:     return tr("Audio & Video");
    case RenameCategoryFilter::Archives:  return tr("Archives");
    case RenameCategoryFilter::Other:     return tr("Other Files");
    default:                              return tr("Files");
    }
}

QString FolderOrganizeWizard::relativeDisplayPath(const QString &fullPath) const
{
    if (m_currentFolder.isEmpty()) return fullPath;
    const QString rel = QDir(m_currentFolder).relativeFilePath(fullPath);
    return rel.startsWith(QStringLiteral("..")) ? fullPath : rel;
}
