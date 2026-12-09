/**
 * @file folder_organize_wizard.cpp
 * @brief Implementation of FolderOrganizeWizard: Macro-categories → Continuous Event/Folder Preview & Save.
 */

#include "folder_organize_wizard.h"
#include "folder_save_planner_page.h"
#include "studio_duplicates_gallery.h"
#include "core/services/exif_parser.h"
#include "core/services/geo_locator.h"
#include "core/audio/audio_processor.h"
#include "audio_tag_dialog.h"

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
#include <QScrollBar>
#include <QFileDialog>
#include <QDialog>
#include <QMenu>
#include <QDateEdit>
#include <QRadioButton>
#include "theme_manager.h"
#include <QClipboard>
#include <QDesktopServices>
#include <QDrag>
#include <QMimeData>
#include <QDragEnterEvent>
#include <QDropEvent>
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
                if (proc.waitForFinished(1800) && proc.exitCode() == 0) {
                    const QByteArray bytes = proc.readAllStandardOutput();
                    if (!bytes.isEmpty()) {
                        QImage img;
                        if (img.loadFromData(bytes) && !img.isNull()) {
                            return img.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                        }
                    }
                }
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

QString audioHealthPillStyle(AudioHealthLevel level)
{
    switch (level) {
    case AudioHealthLevel::Good:
        return QStringLiteral("QLabel { background: rgba(34, 197, 94, 0.16); color: #22c55e; border: 1px solid rgba(34, 197, 94, 0.35); border-radius: 9px; padding: 1px 8px; font-size: 11px; font-weight: 600; }");
    case AudioHealthLevel::Warning:
        return QStringLiteral("QLabel { background: rgba(245, 158, 11, 0.16); color: #f59e0b; border: 1px solid rgba(245, 158, 11, 0.35); border-radius: 9px; padding: 1px 8px; font-size: 11px; font-weight: 600; }");
    case AudioHealthLevel::Missing:
        return QStringLiteral("QLabel { background: rgba(239, 68, 68, 0.16); color: #ef4444; border: 1px solid rgba(239, 68, 68, 0.35); border-radius: 9px; padding: 1px 8px; font-size: 11px; font-weight: 600; }");
    }
    return QString();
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
        p->drawText(nameR, Qt::AlignHCenter | Qt::AlignVCenter,
                    p->fontMetrics().elidedText(name, Qt::ElideMiddle, nameR.width()));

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
                    if (onRotateSingle) onRotateSingle(idx.data(kRolePath).toString());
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

} // namespace

FolderOrganizeWizard::FolderOrganizeWizard(QWidget *parent)
    : QWidget(parent)
    , m_aliveFlag(std::make_shared<std::atomic<bool>>(true))
    , m_cancelFlag(std::make_shared<std::atomic<bool>>(false))
    , m_dupCancelFlag(std::make_shared<std::atomic<bool>>(false))
    , m_thumbGeneration(std::make_shared<std::atomic<uint64_t>>(0))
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
    if (m_subcatPanel) m_subcatPanel->setVisible(false);
    if (m_subcatChipsHost) clearChipContainer(m_subcatChipsHost);
    if (m_btnStartWizard) {
        m_btnStartWizard->setEnabled(false);
        m_btnStartWizard->setText(tr("Continue →"));
    }

    if (m_groupsSidebar) m_groupsSidebar->setVisible(false);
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
    if (m_dupCancelFlag) m_dupCancelFlag->store(true, std::memory_order_relaxed);
    if (m_thumbGeneration) m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
    if (m_dupGallery) m_dupGallery->cancelThumbnailLoads();
    if (m_thumbScrollTimer) m_thumbScrollTimer->stop();
    if (m_planRefreshTimer) m_planRefreshTimer->stop();
    m_isBusy = false;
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
        m_cachedDupGroups = m_dupGallery->groups();
        changed = true;
    }

    if (!changed) return;

    updateHeaderBreadcrumb();
    const int page = m_pages ? m_pages->currentIndex() : 0;
    if (page == 1) {
        if (m_categoryRecords.isEmpty()) {
            enterFinalSummaryStep();
        } else {
            rebuildPhotoEvents();
            rebuildAudioGroups();
            rebuildGenericGroups();
            populatePlanGallery(m_activePlan);
            runBackgroundDuplicatesCheck();
        }
    } else if (page == 4) {
        runFinalSummaryScan();
    }
}

void FolderOrganizeWizard::setWizardStatus(bool busy, const QString &text)
{
    if (m_onStatusChanged) {
        m_onStatusChanged(busy, text);
    }
}

void FolderOrganizeWizard::setupUi()
{
    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(6);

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

    m_pages = new QStackedWidget(this);
    m_pages->addWidget(buildStep1CategoryPage());   // 0: Macro-categories → Subcategories
    m_pages->addWidget(buildStep2OrganizePage());   // 1: Prepare Files (events/groups, rotate, location, date, trash)
    m_pages->addWidget(m_savePlannerPage);          // 2: Save Planner (new/existing folder, subfolders, rename, live tree schema)
    m_pages->addWidget(buildStep3DuplicatesPage()); // 3: Shared StudioDuplicatesGallery (on demand)
    m_pages->addWidget(buildStep4SummaryPage());    // 4: Final Summary & Cleanup
    rootLay->addWidget(m_pages, 1);
}

QWidget *FolderOrganizeWizard::buildStep1CategoryPage()
{
    auto *page = new QWidget(this);
    auto *pageLay = new QVBoxLayout(page);
    pageLay->setContentsMargins(0, 0, 0, 0);

    // Wrap the category card in a frameless scroll area so compact windows scroll cleanly instead of overlapping tiles
    auto *scrollArea = new QScrollArea(page);
    scrollArea->setObjectName(QStringLiteral("StudioGalleryScroll"));
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *scrollContent = new QWidget(scrollArea);
    scrollContent->setObjectName(QStringLiteral("StudioGalleryCanvas"));
    auto *outerLay = new QVBoxLayout(scrollContent);
    outerLay->setContentsMargins(0, 14, 0, 14);

    auto *centerRow = new QHBoxLayout();
    centerRow->addStretch(1);

    auto *card = new QFrame(scrollContent);
    card->setObjectName(QStringLiteral("StudioCard"));
    card->setMaximumWidth(780);
    card->setMinimumWidth(520);
    auto *cLay = new QVBoxLayout(card);
    cLay->setContentsMargins(24, 20, 24, 20);
    cLay->setSpacing(14);

    auto *title = new QLabel(tr("What do you want to organize?"), card);
    title->setObjectName(QStringLiteral("StudioGroupTitle"));
    cLay->addWidget(title);

    m_lblInventoryHint = new QLabel(tr("Scanning folder..."), card);
    m_lblInventoryHint->setObjectName(QStringLiteral("StudioHintLabel"));
    m_lblInventoryHint->setWordWrap(true);
    cLay->addWidget(m_lblInventoryHint);

    m_chkRecursive = new QCheckBox(tr("Include subfolders"), card);
    m_chkRecursive->setChecked(false);
    connect(m_chkRecursive, &QCheckBox::toggled, this, [this](bool) {
        startInventoryScan();
    });
    cLay->addWidget(m_chkRecursive);

    m_catTileGrid = new QGridLayout();
    m_catTileGrid->setSpacing(12);

    auto makeTile = [card](const QString &label) {
        auto *btn = new QPushButton(label, card);
        btn->setObjectName(QStringLiteral("StudioCategoryTile"));
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(72);
        return btn;
    };

    m_tileCatImages = makeTile(tr("Images / Photos"));
    m_tileCatDocs = makeTile(tr("Documents & PDF"));
    m_tileCatAudio = makeTile(tr("Audio / Music"));
    m_tileCatVideo = makeTile(tr("Video"));
    m_tileCatArchives = makeTile(tr("Archives"));
    m_tileCatOther = makeTile(tr("Other Files"));

    connect(m_tileCatImages, &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Images); });
    connect(m_tileCatDocs, &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Documents); });
    connect(m_tileCatAudio, &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Audio); });
    connect(m_tileCatVideo, &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Video); });
    connect(m_tileCatArchives, &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Archives); });
    connect(m_tileCatOther, &QPushButton::clicked, this, [this]() { onMacroCategoryClicked(RenameCategoryFilter::Other); });

    m_catTileGrid->addWidget(m_tileCatImages, 0, 0);
    m_catTileGrid->addWidget(m_tileCatDocs, 0, 1);
    m_catTileGrid->addWidget(m_tileCatAudio, 1, 0);
    m_catTileGrid->addWidget(m_tileCatVideo, 1, 1);
    m_catTileGrid->addWidget(m_tileCatArchives, 2, 0);
    m_catTileGrid->addWidget(m_tileCatOther, 2, 1);
    cLay->addLayout(m_catTileGrid);

    m_subcatPanel = new QFrame(card);
    m_subcatPanel->setObjectName(QStringLiteral("StudioCard"));
    auto *subLay = new QVBoxLayout(m_subcatPanel);
    subLay->setContentsMargins(14, 12, 14, 12);
    subLay->setSpacing(10);

    m_lblSubcatTitle = new QLabel(tr("Choose subcategories:"), m_subcatPanel);
    m_lblSubcatTitle->setObjectName(QStringLiteral("StudioContextLabel"));
    subLay->addWidget(m_lblSubcatTitle);

    m_subcatChipsHost = new QWidget(m_subcatPanel);
    m_subcatChipsHost->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    new WizardChipFlowLayout(m_subcatChipsHost, 8, 8);
    subLay->addWidget(m_subcatChipsHost);

    m_subcatPanel->setVisible(false);
    cLay->addWidget(m_subcatPanel);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    m_btnStartWizard = new QPushButton(tr("Continue →"), card);
    m_btnStartWizard->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnStartWizard->setCursor(Qt::PointingHandCursor);
    m_btnStartWizard->setFixedHeight(34);
    m_btnStartWizard->setEnabled(false);
    connect(m_btnStartWizard, &QPushButton::clicked, this, &FolderOrganizeWizard::startCategoryQueue);
    btnRow->addWidget(m_btnStartWizard);

    cLay->addLayout(btnRow);
    centerRow->addWidget(card);
    centerRow->addStretch(1);

    outerLay->addLayout(centerRow);
    outerLay->addStretch(1);
    scrollArea->setWidget(scrollContent);
    pageLay->addWidget(scrollArea);
    return page;
}

QWidget *FolderOrganizeWizard::buildStep2OrganizePage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);

    // Single balanced slim control bar at the top (maximum vertical room for thumbnails)
    auto *ctrlCard = new QFrame(page);
    ctrlCard->setObjectName(QStringLiteral("StudioCard"));
    auto *row = new QHBoxLayout(ctrlCard);
    row->setContentsMargins(10, 6, 10, 6);
    row->setSpacing(8);

    m_btnPlanBack = new QPushButton(tr("← Back"), ctrlCard);
    m_btnPlanBack->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnPlanBack->setCursor(Qt::PointingHandCursor);
    m_btnPlanBack->setFixedHeight(26);
    m_btnPlanBack->setToolTip(tr("Back to category selection"));
    connect(m_btnPlanBack, &QPushButton::clicked, this, [this]() {
        if (m_pages) m_pages->setCurrentIndex(0);
        updateHeaderBreadcrumb();
    });
    row->addWidget(m_btnPlanBack);

    // Per-group actions (Edit Tags, Location, Date, Video Tags) live inside each group card
    // so the top bar stays uncluttered with global-only actions.
    m_btnSetLocation = nullptr;
    m_btnChangeDate = nullptr;
    m_btnEditAudioTags = nullptr;
    m_btnEditVideoTags = nullptr;

    m_btnAutoOrganizeAudio = new QPushButton(QStringLiteral("✨ ") + tr("Auto-Fix"), ctrlCard);
    m_btnAutoOrganizeAudio->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnAutoOrganizeAudio->setCursor(Qt::PointingHandCursor);
    m_btnAutoOrganizeAudio->setFixedHeight(26);
    m_btnAutoOrganizeAudio->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    m_btnAutoOrganizeAudio->setVisible(false);
    m_btnAutoOrganizeAudio->setToolTip(tr("Automatically fetch missing tags & cover art folder by folder, then open Save Planner"));
    connect(m_btnAutoOrganizeAudio, &QPushButton::clicked, this, &FolderOrganizeWizard::runAutoOrganizeAudio);
    row->addWidget(m_btnAutoOrganizeAudio);

    m_btnReviewDuplicates = new QPushButton(ctrlCard);
    m_btnReviewDuplicates->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnReviewDuplicates->setCursor(Qt::PointingHandCursor);
    m_btnReviewDuplicates->setFixedHeight(26);
    m_btnReviewDuplicates->setVisible(false);
    connect(m_btnReviewDuplicates, &QPushButton::clicked, this, &FolderOrganizeWizard::openDuplicatesPage);
    row->addWidget(m_btnReviewDuplicates);

    row->addStretch(1);

    m_chkHideThumbs = new QCheckBox(tr("No thumbs"), ctrlCard);
    m_chkHideThumbs->setToolTip(tr("Hide card thumbnails"));
    m_chkHideThumbs->setChecked(false);
    row->addWidget(m_chkHideThumbs);

    // Selection actions in top bar appear ONLY when the user has manually checked at least 1 file
    m_btnPlanSelectAll = new QPushButton(QStringLiteral("✕ ") + tr("Deselect"), ctrlCard);
    m_btnPlanSelectAll->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnPlanSelectAll->setCursor(Qt::PointingHandCursor);
    m_btnPlanSelectAll->setFixedHeight(26);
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
    row->addWidget(m_btnPlanSelectAll);

    m_btnPlanTrashSelected = new QPushButton(QStringLiteral("🗑 ") + tr("Trash"), ctrlCard);
    m_btnPlanTrashSelected->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnPlanTrashSelected->setCursor(Qt::PointingHandCursor);
    m_btnPlanTrashSelected->setFixedHeight(26);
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
    row->addWidget(m_btnPlanTrashSelected);

    // Keep-in-place completion is offered directly in the Save Planner step so the toolbar stays uncluttered
    m_btnPlanDone = nullptr;

    m_btnPlanApply = new QPushButton(tr("Next →"), ctrlCard);
    m_btnPlanApply->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnPlanApply->setCursor(Qt::PointingHandCursor);
    m_btnPlanApply->setFixedHeight(26);
    m_btnPlanApply->setToolTip(tr("Plan Save"));
    connect(m_btnPlanApply, &QPushButton::clicked, this, [this]() { openSavePlannerStep(); });
    row->addWidget(m_btnPlanApply);

    lay->addWidget(ctrlCard);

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
            rebuildPhotoEvents();
            populatePlanGallery(m_activePlan);
        } else if (m_activeCategory == RenameCategoryFilter::Audio) {
            m_audioGroupView = static_cast<AudioGroupView>(m_comboSidebarView->currentData().toInt());
            m_selectedAudioGroupIds.clear();
            rebuildAudioGroups();
            populatePlanGallery(m_activePlan);
        } else if (usesGenericSidebarCategory()) {
            m_genericGroupView = static_cast<GenericGroupView>(m_comboSidebarView->currentData().toInt());
            m_selectedGenericGroupIds.clear();
            rebuildGenericGroups();
            populatePlanGallery(m_activePlan);
        }
    });
    gsLay->addWidget(m_comboSidebarView);

    m_lblGroupsSidebarTitle = new QLabel(tr("Photo Events"), m_groupsSidebar);
    m_lblGroupsSidebarTitle->setObjectName(QStringLiteral("StudioContextLabel"));
    gsLay->addWidget(m_lblGroupsSidebarTitle);

    m_groupsList = new QListWidget(m_groupsSidebar);
    m_groupsList->setObjectName(QStringLiteral("StudioWizardGallery"));
    m_groupsList->setSelectionMode(QAbstractItemView::MultiSelection);
    m_groupsList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_groupsList->setWordWrap(true);
    m_groupsList->setSpacing(2);
    connect(m_groupsList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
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
    });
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
    m_groupedScroll->viewport()->installEventFilter(this);

    m_groupedContainer = new QWidget(m_groupedScroll);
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
    lay->setSpacing(8);

    auto *ctrlCard = new QFrame(page);
    ctrlCard->setObjectName(QStringLiteral("StudioCard"));
    auto *cLay = new QHBoxLayout(ctrlCard);
    cLay->setContentsMargins(12, 8, 12, 8);
    cLay->setSpacing(8);

    m_lblDupHeader = new QLabel(tr("Duplicate files found:"), ctrlCard);
    cLay->addWidget(m_lblDupHeader, 1);

    m_chkDupHideThumbs = new QCheckBox(tr("Hide thumbnails"), ctrlCard);
    m_chkDupHideThumbs->setChecked(false);
    connect(m_chkDupHideThumbs, &QCheckBox::toggled, this, [this](bool hidden) {
        if (m_dupGallery) m_dupGallery->setThumbnailsHidden(hidden);
    });
    cLay->addWidget(m_chkDupHideThumbs);

    m_btnDupScan = new QPushButton(tr("Rescan"), ctrlCard);
    m_btnDupScan->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnDupScan->setCursor(Qt::PointingHandCursor);
    m_btnDupScan->setFixedHeight(28);
    connect(m_btnDupScan, &QPushButton::clicked, this, &FolderOrganizeWizard::runBackgroundDuplicatesCheck);
    cLay->addWidget(m_btnDupScan);

    m_btnDupTrash = new QPushButton(QStringLiteral("🗑  ") + tr("Trash Checked Duplicates"), ctrlCard);
    m_btnDupTrash->setObjectName(QStringLiteral("StudioDangerBtn"));
    m_btnDupTrash->setCursor(Qt::PointingHandCursor);
    m_btnDupTrash->setFixedHeight(28);
    m_btnDupTrash->setVisible(false);
    connect(m_btnDupTrash, &QPushButton::clicked, this, &FolderOrganizeWizard::trashCheckedWizardDuplicates);
    cLay->addWidget(m_btnDupTrash);

    lay->addWidget(ctrlCard);

    m_dupGallery = new StudioDuplicatesGallery(page);
    connect(m_dupGallery, &StudioDuplicatesGallery::checkedCountChanged, this, [this](int count) {
        if (m_btnDupTrash) m_btnDupTrash->setEnabled(!m_isBusy && count > 0);
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::statusMessageRequested, this, [this](const QString &msg) {
        if (m_lblDupHeader) m_lblDupHeader->setText(msg);
    });
    connect(m_dupGallery, &StudioDuplicatesGallery::previewFileRequested, this, [this](const QString &p, const QStringList &grp) {
        openPreviewForPath(p, grp.isEmpty() ? m_activeWorkingFiles : grp);
    });
    lay->addWidget(m_dupGallery, 1);

    auto *navRow = new QHBoxLayout();
    navRow->setSpacing(8);
    m_btnDupBack = new QPushButton(tr("← Back"), page);
    m_btnDupBack->setObjectName(QStringLiteral("StudioPrimaryBtn"));
    m_btnDupBack->setCursor(Qt::PointingHandCursor);
    m_btnDupBack->setFixedHeight(32);
    connect(m_btnDupBack, &QPushButton::clicked, this, [this]() {
        if (m_pages) m_pages->setCurrentIndex(m_dupReturnPage);
        updateHeaderBreadcrumb();
        if (m_dupReturnPage == 1) refreshGroupSavePreview();
    });
    navRow->addWidget(m_btnDupBack);
    navRow->addStretch(1);
    lay->addLayout(navRow);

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

    m_btnRestart = new QPushButton(tr("Restart"), remCard);
    m_btnRestart->setObjectName(QStringLiteral("StudioSecondaryBtn"));
    m_btnRestart->setCursor(Qt::PointingHandCursor);
    m_btnRestart->setFixedHeight(26);
    connect(m_btnRestart, &QPushButton::clicked, this, [this]() {
        if (!m_currentFolder.isEmpty()) setTargetFolder(m_currentFolder);
    });
    summaryHdr->addWidget(m_btnRestart);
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
            const int showMax = qMin(4, exts.size());
            for (int i = 0; i < showMax; ++i) {
                parts << QStringLiteral(".%1 (%2)").arg(exts.at(i)).arg(extCounts.value(exts.at(i)));
            }
            if (exts.size() > showMax) {
                parts << QStringLiteral("+%1").arg(exts.size() - showMax);
            }
            s.extSummary = parts.join(QStringLiteral(", "));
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

    auto setupTile = [](QPushButton *tile, const QString &icon, const QString &label, const CategorySummary &s) {
        if (!tile) return;
        tile->blockSignals(true);
        tile->setVisible(s.count > 0);
        tile->setChecked(false);
        const QString line1 = QStringLiteral("%1  %2 (%3)  •  %4")
            .arg(icon, label).arg(s.count).arg(FolderStudioEngine::formatBytes(s.totalBytes));
        tile->setText(s.extSummary.isEmpty() ? line1 : (line1 + QLatin1Char('\n') + s.extSummary));
        tile->blockSignals(false);
    };
    setupTile(m_tileCatImages, QStringLiteral("🖼"), tr("Images / Photos"), sImg);
    setupTile(m_tileCatDocs, QStringLiteral("📄"), tr("Documents & PDF"), sDoc);
    setupTile(m_tileCatAudio, QStringLiteral("🎵"), tr("Audio / Music"), sAud);
    setupTile(m_tileCatVideo, QStringLiteral("🎬"), tr("Video"), sVid);
    setupTile(m_tileCatArchives, QStringLiteral("📦"), tr("Archives"), sArc);
    setupTile(m_tileCatOther, QStringLiteral("🧩"), tr("Other Files"), sOth);

    // Dynamically reflow only visible category tiles into a balanced 2-column grid (no empty gaps)
    if (m_catTileGrid) {
        const QVector<QPushButton *> allTiles = {
            m_tileCatImages, m_tileCatDocs, m_tileCatAudio, m_tileCatVideo, m_tileCatArchives, m_tileCatOther
        };
        for (QPushButton *t : allTiles) {
            if (t) m_catTileGrid->removeWidget(t);
        }
        int visIdx = 0;
        for (QPushButton *t : allTiles) {
            if (t && !t->isHidden()) {
                m_catTileGrid->addWidget(t, visIdx / 2, visIdx % 2);
                ++visIdx;
            }
        }
    }

    if (m_subcatPanel) m_subcatPanel->setVisible(false);
    if (m_subcatChipsHost) clearChipContainer(m_subcatChipsHost);

    const QString folderName = QFileInfo(m_currentFolder).fileName().isEmpty()
        ? m_currentFolder : QFileInfo(m_currentFolder).fileName();

    if (total == 0) {
        m_lblInventoryHint->setText(tr("No files found in %1. Try enabling 'Include subfolders' or open another folder.").arg(folderName));
    } else {
        m_lblInventoryHint->setText(tr("Found %1 file(s) in %2. Click a category to see its file types:").arg(total).arg(folderName));
    }
    updateCategorySelectionControls();
}

void FolderOrganizeWizard::onMacroCategoryClicked(RenameCategoryFilter cat)
{
    const int catInt = static_cast<int>(cat);
    const bool deselect = (m_selectedMacroCategory == catInt);

    m_selectedMacroCategory = deselect ? -1 : catInt;
    m_selectedSubcatKeys.clear();
    m_activeSubcatFiles.clear();

    auto syncTile = [this](QPushButton *tile, RenameCategoryFilter c) {
        if (!tile) return;
        tile->blockSignals(true);
        tile->setChecked(m_selectedMacroCategory == static_cast<int>(c));
        tile->blockSignals(false);
    };
    syncTile(m_tileCatImages, RenameCategoryFilter::Images);
    syncTile(m_tileCatDocs, RenameCategoryFilter::Documents);
    syncTile(m_tileCatAudio, RenameCategoryFilter::Audio);
    syncTile(m_tileCatVideo, RenameCategoryFilter::Video);
    syncTile(m_tileCatArchives, RenameCategoryFilter::Archives);
    syncTile(m_tileCatOther, RenameCategoryFilter::Other);

    if (m_selectedMacroCategory < 0) {
        if (m_subcatPanel) m_subcatPanel->setVisible(false);
        if (m_subcatChipsHost) clearChipContainer(m_subcatChipsHost);
        updateCategorySelectionControls();
        return;
    }

    rebuildSubcategoryChips(cat);
}

void FolderOrganizeWizard::rebuildSubcategoryChips(RenameCategoryFilter cat)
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

    if (orderedKeys.size() == 1 && m_selectedSubcatKeys.isEmpty()) {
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
        ? tr("Continue (%1 files) →").arg(count)
        : tr("Continue →"));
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

    if (m_groupsSidebar) m_groupsSidebar->setVisible(false);
    if (m_btnReviewDuplicates) m_btnReviewDuplicates->setVisible(false);
    if (m_groupedScroll && m_groupedScroll->verticalScrollBar()) m_groupedScroll->verticalScrollBar()->setValue(0);
    if (m_planGallery && m_planGallery->verticalScrollBar()) m_planGallery->verticalScrollBar()->setValue(0);
    if (m_groupsList && m_groupsList->verticalScrollBar()) m_groupsList->verticalScrollBar()->setValue(0);

    refreshGroupModeOptions();
    m_pages->setCurrentIndex(1);
    updateHeaderBreadcrumb();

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
    m_comboSidebarView->blockSignals(true);
    m_comboSidebarView->clear();
    if (m_activeCategory == RenameCategoryFilter::Audio) {
        m_comboSidebarView->addItem(tr("📁 By folder"), static_cast<int>(AudioGroupView::Folder));
        m_comboSidebarView->addItem(tr("💿 Albums & other"), static_cast<int>(AudioGroupView::AlbumsAndOther));
        m_comboSidebarView->addItem(tr("👤 By artist"), static_cast<int>(AudioGroupView::Artist));
        m_comboSidebarView->addItem(tr("📅 By year"), static_cast<int>(AudioGroupView::Year));
        m_comboSidebarView->addItem(tr("🎼 By format"), static_cast<int>(AudioGroupView::Format));
        m_comboSidebarView->addItem(tr("💾 By file size"), static_cast<int>(AudioGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_audioGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Documents) {
        m_comboSidebarView->addItem(tr("📄 By type (PDF, Office, Text)"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(tr("🔤 By format (PDF, DOCX, TXT...)"), static_cast<int>(GenericGroupView::Format));
        m_comboSidebarView->addItem(tr("📅 By year"), static_cast<int>(GenericGroupView::Year));
        m_comboSidebarView->addItem(tr("📁 By source folder"), static_cast<int>(GenericGroupView::Folder));
        m_comboSidebarView->addItem(tr("💾 By file size"), static_cast<int>(GenericGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Video) {
        m_comboSidebarView->addItem(tr("📅 By year & month"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(tr("🎬 By format"), static_cast<int>(GenericGroupView::Format));
        m_comboSidebarView->addItem(tr("📁 By source folder"), static_cast<int>(GenericGroupView::Folder));
        m_comboSidebarView->addItem(tr("💾 By file size"), static_cast<int>(GenericGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Archives) {
        m_comboSidebarView->addItem(tr("📦 By format (ZIP, TAR, 7Z)"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(tr("📅 By year"), static_cast<int>(GenericGroupView::Year));
        m_comboSidebarView->addItem(tr("📁 By source folder"), static_cast<int>(GenericGroupView::Folder));
        m_comboSidebarView->addItem(tr("💾 By file size"), static_cast<int>(GenericGroupView::Size));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else if (m_activeCategory == RenameCategoryFilter::Other) {
        m_comboSidebarView->addItem(tr("🧩 By type (ISO, Apps, Other)"), static_cast<int>(GenericGroupView::Primary));
        m_comboSidebarView->addItem(tr("🔤 By extension"), static_cast<int>(GenericGroupView::Format));
        m_comboSidebarView->addItem(tr("💾 By file size"), static_cast<int>(GenericGroupView::Size));
        m_comboSidebarView->addItem(tr("📅 By year"), static_cast<int>(GenericGroupView::Year));
        m_comboSidebarView->addItem(tr("📁 By source folder"), static_cast<int>(GenericGroupView::Folder));
        const int idx = m_comboSidebarView->findData(static_cast<int>(m_genericGroupView));
        m_comboSidebarView->setCurrentIndex(idx >= 0 ? idx : 0);
    } else {
        m_comboSidebarView->addItem(tr("📅 By date (events)"), static_cast<int>(PhotoGroupView::Events));
        m_comboSidebarView->addItem(tr("📍 By location"), static_cast<int>(PhotoGroupView::Location));
        m_comboSidebarView->addItem(tr("📷 By camera"), static_cast<int>(PhotoGroupView::Camera));
        m_comboSidebarView->addItem(tr("💾 By file size"), static_cast<int>(PhotoGroupView::Size));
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

    const QSet<QString> workingSet(m_activeWorkingFiles.begin(), m_activeWorkingFiles.end());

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
        QStringList large, med, small;
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (!workingSet.contains(r.path)) continue;
            if (r.sizeBytes > k10MB) large.append(r.path);
            else if (r.sizeBytes >= k2MB) med.append(r.path);
            else small.append(r.path);
        }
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

    const QSet<QString> activeSet(m_activeWorkingFiles.begin(), m_activeWorkingFiles.end());
    QVector<WizardFileRecord> activeRecs;
    activeRecs.reserve(m_activeWorkingFiles.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (activeSet.contains(r.path)) activeRecs.append(r);
    }
    if (activeRecs.isEmpty()) return;

    if (m_audioGroupView == AudioGroupView::Folder) {
        m_audioGroups = FolderStudioEngine::buildAudioFolderClusters(activeRecs, m_currentFolder);
    } else if (m_audioGroupView == AudioGroupView::AlbumsAndOther) {
        m_audioGroups = FolderStudioEngine::buildAudioClusters(activeRecs, m_currentFolder);
    } else {
        // Group by Artist, Year, Format, or Size tier while preserving Tag & Cover health indicators
        QHash<QString, QVector<const WizardFileRecord *>> buckets;
        QHash<QString, QString> displayLabels;
        constexpr qint64 k5MB = 5LL * 1024 * 1024;
        constexpr qint64 k25MB = 25LL * 1024 * 1024;

        for (const WizardFileRecord &r : activeRecs) {
            QString key;
            QString label;
            if (m_audioGroupView == AudioGroupView::Artist) {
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
                    key = QStringLiteral("asize:large");
                    label = tr("Large (> 25 MB)");
                } else if (r.sizeBytes >= k5MB) {
                    key = QStringLiteral("asize:medium");
                    label = tr("Medium (5–25 MB)");
                } else {
                    key = QStringLiteral("asize:small");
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
            int withTag = 0, withCov = 0;
            const auto &vec = it.value();
            c.paths.reserve(vec.size());
            for (const WizardFileRecord *r : vec) {
                c.paths.append(r->path);
                if (!r->artist.isEmpty() && !r->title.isEmpty()) ++withTag;
                if (r->hasEmbeddedCover || !r->folderCoverPath.isEmpty()) ++withCov;
                if (r->hasEmbeddedCover) c.hasEmbeddedCover = true;
                if (c.coverPath.isEmpty() && !r->folderCoverPath.isEmpty()) c.coverPath = r->folderCoverPath;
            }
            const int n = vec.size();
            if (withTag == n) { c.tagHealth = AudioHealthLevel::Good; c.tagHealthDetail = tr("Tags OK"); }
            else if (withTag > 0) { c.tagHealth = AudioHealthLevel::Warning; c.tagHealthDetail = tr("Partial tags"); }
            else { c.tagHealth = AudioHealthLevel::Missing; c.tagHealthDetail = tr("No tags"); }

            if (withCov == n) { c.coverHealth = AudioHealthLevel::Good; c.coverHealthDetail = tr("Cover OK"); }
            else if (withCov > 0) { c.coverHealth = AudioHealthLevel::Warning; c.coverHealthDetail = tr("Partial cover"); }
            else { c.coverHealth = AudioHealthLevel::Missing; c.coverHealthDetail = tr("No cover"); }

            m_audioGroups.append(std::move(c));
        }

        std::sort(m_audioGroups.begin(), m_audioGroups.end(), [](const AudioGroupCluster &a, const AudioGroupCluster &b) {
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

    const QSet<QString> activeSet(m_activeWorkingFiles.begin(), m_activeWorkingFiles.end());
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

    for (auto it = buckets.begin(); it != buckets.end(); ++it) {
        std::sort(it.value().paths.begin(), it.value().paths.end(), [](const QString &a, const QString &b) {
            return QFileInfo(a).fileName().localeAwareCompare(QFileInfo(b).fileName()) < 0;
        });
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

void FolderOrganizeWizard::updateLeftSidebarVisibility()
{
    if (m_comboSidebarView) {
        m_comboSidebarView->setVisible(m_activeCategory == RenameCategoryFilter::Images ||
                                       m_activeCategory == RenameCategoryFilter::Audio ||
                                       usesGenericSidebarCategory());
    }
    if (m_groupsSidebar) {
        const bool hasGroups = m_groupsList && m_groupsList->count() > 1;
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

    // Populate clean scrollable LEFT sidebar (Photo Events, Audio Groups, or Category Groups)
    if (m_groupsList) {
        m_groupsList->setUpdatesEnabled(false);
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
            }
            m_lblGroupsSidebarTitle->setText(titleText);
            auto *allIt = new QListWidgetItem(tr("All Photos (%1)").arg(plan.size()));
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
            QString titleText = tr("Audio (%1) • Ctrl+Click").arg(m_audioGroups.size());
            if (m_audioGroupView == AudioGroupView::Folder) {
                titleText = tr("Folders (%1) • Ctrl+Click").arg(m_audioGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Artist) {
                titleText = tr("Artists (%1) • Ctrl+Click").arg(m_audioGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Year) {
                titleText = tr("Years (%1) • Ctrl+Click").arg(m_audioGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Format) {
                titleText = tr("Formats (%1) • Ctrl+Click").arg(m_audioGroups.size());
            } else if (m_audioGroupView == AudioGroupView::Size) {
                titleText = tr("Sizes (%1) • Ctrl+Click").arg(m_audioGroups.size());
            }
            m_lblGroupsSidebarTitle->setText(titleText);
            auto *allIt = new QListWidgetItem(QStringLiteral("🎵 ") + tr("All Audio (%1)").arg(plan.size()));
            allIt->setData(Qt::UserRole, QString());
            allIt->setData(Qt::UserRole + 1, QStringLiteral("audio_group"));
            m_groupsList->addItem(allIt);
            if (m_selectedAudioGroupIds.isEmpty()) allIt->setSelected(true);

            for (const auto &g : m_audioGroups) {
                const bool sel = m_selectedAudioGroupIds.contains(g.id);
                const QString icon = sel ? QStringLiteral("✓ ") : (audioClusterIcon(g.kind) + QLatin1Char(' '));
                const QString tagShort = (g.tagHealth == AudioHealthLevel::Good) ? tr("Tags") : g.tagHealthDetail;
                const QString covShort = (g.coverHealth == AudioHealthLevel::Good) ? tr("Cover") : g.coverHealthDetail;
                const QString healthLine = QStringLiteral("%1 %2  %3 %4")
                    .arg(audioHealthDot(g.tagHealth), tagShort,
                         audioHealthDot(g.coverHealth), covShort);
                const QString itemText = QStringLiteral("%1%2 (%3)\n   %4")
                    .arg(icon, g.label).arg(g.paths.size()).arg(healthLine);
                auto *it = new QListWidgetItem(itemText);
                it->setData(Qt::UserRole, g.id);
                it->setData(Qt::UserRole + 1, QStringLiteral("audio_group"));
                it->setToolTip(QStringLiteral("%1\n• %2\n• %3").arg(g.label, g.tagHealthDetail, g.coverHealthDetail));
                m_groupsList->addItem(it);
                if (sel) it->setSelected(true);
            }
        } else if (useGenericGroups && !m_genericGroups.isEmpty()) {
            m_lblGroupsSidebarTitle->setText(tr("Groups (%1) • Ctrl+Click").arg(m_genericGroups.size()));
            const QString allIcon = (m_activeCategory == RenameCategoryFilter::Documents) ? QStringLiteral("📄 ")
                                  : (m_activeCategory == RenameCategoryFilter::Video ? QStringLiteral("🎬 ")
                                  : (m_activeCategory == RenameCategoryFilter::Other ? QStringLiteral("🧩 ") : QStringLiteral("📦 ")));
            auto *allIt = new QListWidgetItem(allIcon + tr("All %1 (%2)").arg(categoryDisplayName(m_activeCategory)).arg(plan.size()));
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

    // Build fast path -> WizardFileRecord lookup for photo/audio card labels
    QHash<QString, const WizardFileRecord *> recByPath;
    if (m_activeCategory == RenameCategoryFilter::Images || m_activeCategory == RenameCategoryFilter::Audio) {
        recByPath.reserve(m_categoryRecords.size());
        for (const WizardFileRecord &r : m_categoryRecords) {
            recByPath.insert(r.path, &r);
        }
    }

    // When viewing "All Photos" with 2+ groups, show visual group cards with direct group-to-group drag & drop!
    const bool showGroupedPhotoSections = (usePhotoEvents && m_selectedEventIds.isEmpty() && m_photoEvents.size() >= 2);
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
    for (const auto &sec : m_groupSections) {
        if (sec.card) {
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

void FolderOrganizeWizard::populateGroupedPhotoSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                                        const QSet<QString> &prevChecked)
{
    if (!m_groupedLayout || !m_groupedContainer) return;

    clearGroupedPhotoSections();

    QString groupIcon = QStringLiteral("📅 ");
    if (m_photoGroupView == PhotoGroupView::Location) groupIcon = QStringLiteral("📍 ");
    else if (m_photoGroupView == PhotoGroupView::Camera) groupIcon = QStringLiteral("📷 ");
    else if (m_photoGroupView == PhotoGroupView::Size) groupIcon = QStringLiteral("💾 ");

    const bool dropAllowedView = (m_photoGroupView == PhotoGroupView::Events || m_photoGroupView == PhotoGroupView::Location);

    // Insert each group card above the trailing stretch
    int insertPos = 0;
    for (const auto &ev : m_photoEvents) {
        if (ev.paths.isEmpty()) continue;

        auto *card = new QFrame(m_groupedContainer);
        card->setObjectName(QStringLiteral("StudioCard"));
        card->setProperty("groupId", ev.id);
        card->setAcceptDrops(dropAllowedView);
        card->installEventFilter(this);

        auto *cLay = new QVBoxLayout(card);
        cLay->setContentsMargins(10, 8, 10, 8);
        cLay->setSpacing(6);

        // Row 1: Full-width group title
        QString flatLabel = ev.label;
        flatLabel.replace(QLatin1Char('\n'), QStringLiteral(" • "));
        auto *lblTitle = new QLabel(QStringLiteral("%1%2 (%3)").arg(groupIcon, flatLabel).arg(ev.paths.size()), card);
        lblTitle->setObjectName(QStringLiteral("StudioGroupTitle"));
        lblTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lblTitle->setMinimumWidth(80);
        lblTitle->setToolTip(lblTitle->text());
        cLay->addWidget(lblTitle);

        // Row 2: Dedicated photo actions + Select All + Trash + Next
        auto *actRow = new QHBoxLayout();
        actRow->setContentsMargins(0, 0, 0, 0);
        actRow->setSpacing(6);
        const QString evId = ev.id;
        const QStringList evPaths = ev.paths;

        auto *btnLoc = new QPushButton(QStringLiteral("📍 ") + tr("Location"), card);
        btnLoc->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnLoc->setCursor(Qt::PointingHandCursor);
        btnLoc->setFixedHeight(23);
        btnLoc->setToolTip(tr("Set location / GPS metadata for photos in this group"));
        connect(btnLoc, &QPushButton::clicked, this, [this, evPaths]() {
            openSetLocationDialog(evPaths);
        });
        actRow->addWidget(btnLoc);

        auto *btnDate = new QPushButton(QStringLiteral("📅 ") + tr("Date"), card);
        btnDate->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnDate->setCursor(Qt::PointingHandCursor);
        btnDate->setFixedHeight(23);
        btnDate->setToolTip(tr("Change date / event for photos in this group"));
        connect(btnDate, &QPushButton::clicked, this, [this, evPaths]() {
            openChangeDateEventDialog(evPaths);
        });
        actRow->addWidget(btnDate);

        auto *btnSelect = new QPushButton(tr("Select All"), card);
        btnSelect->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnSelect->setCursor(Qt::PointingHandCursor);
        btnSelect->setFixedHeight(23);
        connect(btnSelect, &QPushButton::clicked, this, [this, evId]() {
            for (const auto &sec : m_groupSections) {
                if (sec.groupId != evId || !sec.list) continue;
                bool allChecked = (sec.list->count() > 0);
                for (int i = 0; i < sec.list->count(); ++i) {
                    if (sec.list->item(i)->checkState() != Qt::Checked) { allChecked = false; break; }
                }
                const Qt::CheckState target = allChecked ? Qt::Unchecked : Qt::Checked;
                sec.list->setUpdatesEnabled(false);
                for (int i = 0; i < sec.list->count(); ++i) sec.list->item(i)->setCheckState(target);
                sec.list->setUpdatesEnabled(true);
                break;
            }
            updatePlanGallerySelectionControls();
        });
        actRow->addWidget(btnSelect);

        auto *btnTrash = new QPushButton(QStringLiteral("🗑 ") + tr("Trash"), card);
        btnTrash->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnTrash->setCursor(Qt::PointingHandCursor);
        btnTrash->setFixedHeight(23);
        btnTrash->setToolTip(tr("Move checked files in this group to Trash"));
        connect(btnTrash, &QPushButton::clicked, this, [this, evId]() {
            QStringList checkedInGroup;
            for (const auto &sec : m_groupSections) {
                if (sec.groupId != evId || !sec.list) continue;
                for (int i = 0; i < sec.list->count(); ++i) {
                    if (QListWidgetItem *it = sec.list->item(i); it && it->checkState() == Qt::Checked) {
                        checkedInGroup.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
                break;
            }
            if (checkedInGroup.isEmpty()) {
                showThemedMessage(this, tr("Trash Files"),
                    tr("Check the files you want to trash in this group (or click 'Select All' first)."), false);
                return;
            }
            trashWorkingFiles(checkedInGroup);
        });
        actRow->addWidget(btnTrash);

        actRow->addStretch(1);

        auto *btnSaveGroup = new QPushButton(tr("Next (%1) →").arg(ev.paths.size()), card);
        btnSaveGroup->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnSaveGroup->setCursor(Qt::PointingHandCursor);
        btnSaveGroup->setFixedHeight(23);
        connect(btnSaveGroup, &QPushButton::clicked, this, [this, evPaths, evId]() {
            openSavePlannerStep(evPaths, evId);
        });
        actRow->addWidget(btnSaveGroup);
        cLay->addLayout(actRow);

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
        lw->setProperty("groupId", ev.id);
        lw->viewport()->setProperty("groupId", ev.id);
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
        const QStringList groupPaths = ev.paths;
        del->onPreview = [this, groupPaths](const QString &path) {
            openPreviewForPath(path, groupPaths);
        };
        lw->setItemDelegate(del);

        lw->setUpdatesEnabled(false);
        for (const QString &p : ev.paths) {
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
        m_groupedLayout->insertWidget(insertPos++, card);
        m_groupSections.append({ev.id, card, lw});
    }

    reflowGroupedSectionHeights();
}

void FolderOrganizeWizard::populateGroupedAudioSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                                        const QSet<QString> &prevChecked)
{
    if (!m_groupedLayout || !m_groupedContainer) return;

    clearGroupedPhotoSections();

    int insertPos = 0;
    for (const AudioGroupCluster &grp : m_audioGroups) {
        if (!m_selectedAudioGroupIds.isEmpty() && !m_selectedAudioGroupIds.contains(grp.id)) {
            continue;
        }
        if (grp.paths.isEmpty()) continue;

        auto *card = new QFrame(m_groupedContainer);
        card->setObjectName(QStringLiteral("StudioCard"));
        card->setProperty("audioGroupId", grp.id);
        auto *cLay = new QVBoxLayout(card);
        cLay->setContentsMargins(10, 8, 10, 10);
        cLay->setSpacing(6);

        // Row 1: Full-width folder / album title
        const QString icon = audioClusterIcon(grp.kind);
        const QString fullTitle = QStringLiteral("%1 %2 (%3)").arg(icon, grp.label).arg(grp.paths.size());
        auto *lblTitle = new QLabel(fullTitle, card);
        lblTitle->setObjectName(QStringLiteral("StudioContextLabel"));
        lblTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lblTitle->setMinimumWidth(80);
        lblTitle->setToolTip(fullTitle);
        cLay->addWidget(lblTitle);

        // Row 2: Dedicated audio group actions (Edit Tags, Select All, Trash, Next)
        auto *hdr = new QHBoxLayout();
        hdr->setContentsMargins(0, 0, 0, 0);
        hdr->setSpacing(6);

        const QStringList grpPaths = grp.paths;
        auto *btnTags = new QPushButton(QStringLiteral("🏷 ") + tr("Edit Tags"), card);
        btnTags->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnTags->setCursor(Qt::PointingHandCursor);
        btnTags->setFixedHeight(23);
        btnTags->setToolTip(tr("Edit tags, search online, and manage cover art for this group"));
        connect(btnTags, &QPushButton::clicked, this, [this, grpPaths]() {
            openAudioTagEditor(grpPaths);
        });
        hdr->addWidget(btnTags);

        auto *btnSelect = new QPushButton(tr("Select All"), card);
        btnSelect->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnSelect->setCursor(Qt::PointingHandCursor);
        btnSelect->setFixedHeight(23);
        const QString grpId = grp.id;
        connect(btnSelect, &QPushButton::clicked, this, [this, grpId]() {
            for (const auto &sec : m_groupSections) {
                if (sec.groupId != grpId || !sec.list) continue;
                bool allChecked = (sec.list->count() > 0);
                for (int i = 0; i < sec.list->count(); ++i) {
                    if (sec.list->item(i)->checkState() != Qt::Checked) { allChecked = false; break; }
                }
                const Qt::CheckState target = allChecked ? Qt::Unchecked : Qt::Checked;
                sec.list->setUpdatesEnabled(false);
                for (int i = 0; i < sec.list->count(); ++i) sec.list->item(i)->setCheckState(target);
                sec.list->setUpdatesEnabled(true);
                break;
            }
            updatePlanGallerySelectionControls();
        });
        hdr->addWidget(btnSelect);

        auto *btnTrash = new QPushButton(QStringLiteral("🗑 ") + tr("Trash"), card);
        btnTrash->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnTrash->setCursor(Qt::PointingHandCursor);
        btnTrash->setFixedHeight(23);
        btnTrash->setToolTip(tr("Move checked files in this group to Trash"));
        connect(btnTrash, &QPushButton::clicked, this, [this, grpId]() {
            QStringList checkedInGroup;
            for (const auto &sec : m_groupSections) {
                if (sec.groupId != grpId || !sec.list) continue;
                for (int i = 0; i < sec.list->count(); ++i) {
                    if (QListWidgetItem *it = sec.list->item(i); it && it->checkState() == Qt::Checked) {
                        checkedInGroup.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
                break;
            }
            if (checkedInGroup.isEmpty()) {
                showThemedMessage(this, tr("Trash Files"),
                    tr("Check the files you want to trash in this group (or click 'Select All' first)."), false);
                return;
            }
            trashWorkingFiles(checkedInGroup);
        });
        hdr->addWidget(btnTrash);

        hdr->addStretch(1);

        auto *btnSaveGroup = new QPushButton(tr("Next (%1) →").arg(grp.paths.size()), card);
        btnSaveGroup->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnSaveGroup->setCursor(Qt::PointingHandCursor);
        btnSaveGroup->setFixedHeight(23);
        connect(btnSaveGroup, &QPushButton::clicked, this, [this, grpPaths, grpId]() {
            openSavePlannerStep(grpPaths, grpId);
        });
        hdr->addWidget(btnSaveGroup);
        cLay->addLayout(hdr);

        // Row 3: Tag & Cover health pills + extra-files indicators
        auto *pillsRow = new QHBoxLayout();
        pillsRow->setContentsMargins(2, 0, 2, 0);
        pillsRow->setSpacing(6);

        auto *pillTag = new QLabel(QStringLiteral("%1 %2").arg(audioHealthDot(grp.tagHealth), grp.tagHealthDetail), card);
        pillTag->setStyleSheet(audioHealthPillStyle(grp.tagHealth));
        if (grp.hasMixedAlbumTags) {
            pillTag->setToolTip(tr("Tracks in this folder have different Album tags.\nOpen 'Edit Tags' to assign one shared Album name (and mark as Compilation if appropriate)."));
        } else if (grp.tagHealth != AudioHealthLevel::Good) {
            pillTag->setToolTip(tr("Tag status: %1.\nOpen 'Edit Tags' to complete missing metadata.").arg(grp.tagHealthDetail));
        }
        pillsRow->addWidget(pillTag);

        auto *pillCover = new QLabel(QStringLiteral("%1 %2").arg(audioHealthDot(grp.coverHealth), grp.coverHealthDetail), card);
        pillCover->setStyleSheet(audioHealthPillStyle(grp.coverHealth));
        if (grp.coverHealth != AudioHealthLevel::Good) {
            pillCover->setToolTip(tr("Cover status: %1.\nOpen 'Edit Tags' to embed cover art or download it online.").arg(grp.coverHealthDetail));
        }
        pillsRow->addWidget(pillCover);

        // Folder safety & extra-files indicator pill
        if (grp.ungroupedAudioInFolder > 0) {
            auto *pillWarn = new QLabel(
                QStringLiteral("⚠ ") + tr("%1 other track(s) in same folder").arg(grp.ungroupedAudioInFolder), card);
            pillWarn->setStyleSheet(audioHealthPillStyle(AudioHealthLevel::Warning));
            pillWarn->setToolTip(tr("This source folder contains %1 additional audio track(s) not included in this album group. Switch to 'By folder' view to inspect the entire folder.")
                .arg(grp.ungroupedAudioInFolder));
            pillsRow->addWidget(pillWarn);
        }
        if (!grp.extraFolderPaths.isEmpty()) {
            const bool isFolderView = (m_audioGroupView == AudioGroupView::Folder);
            auto *pillExtras = new QLabel(
                QStringLiteral("📎 ") + tr("+%1 extra file(s)").arg(grp.extraFolderPaths.size()), card);
            pillExtras->setStyleSheet(audioHealthPillStyle(isFolderView ? AudioHealthLevel::Good : AudioHealthLevel::Warning));
            QStringList previewNames;
            const QDir srcDir(grp.sourceFolder);
            for (int k = 0; k < qMin(8, grp.extraFolderPaths.size()); ++k) {
                previewNames << srcDir.relativeFilePath(grp.extraFolderPaths.at(k));
            }
            if (grp.extraFolderPaths.size() > 8) {
                previewNames << tr("… and %1 more").arg(grp.extraFolderPaths.size() - 8);
            }
            pillExtras->setToolTip(
                (isFolderView
                    ? tr("All extra files in this folder are shown below:\n%1")
                    : tr("This folder also contains non-audio files (can be moved together in Plan Save):\n%1"))
                .arg(previewNames.join(QLatin1Char('\n'))));
            pillsRow->addWidget(pillExtras);
        }
        pillsRow->addStretch(1);
        cLay->addLayout(pillsRow);

        const bool showExtraFilesInline = (m_audioGroupView == AudioGroupView::Folder && !grp.extraFolderPaths.isEmpty());
        QStringList sectionPreviewPaths = grpPaths;
        if (showExtraFilesInline) {
            sectionPreviewPaths.append(grp.extraFolderPaths);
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
        for (const QString &p : grp.paths) {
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
        if (showExtraFilesInline) {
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
        m_groupedLayout->insertWidget(insertPos++, card);
        m_groupSections.append({grp.id, card, lw});
    }

    reflowGroupedSectionHeights();
    QTimer::singleShot(0, this, &FolderOrganizeWizard::reflowGroupedSectionHeights);
}

void FolderOrganizeWizard::populateGroupedGenericSections(const QHash<QString, const WizardFileRecord *> &recByPath,
                                                          const QSet<QString> &prevChecked)
{
    if (!m_groupedLayout || !m_groupedContainer) return;

    clearGroupedPhotoSections();

    int insertPos = 0;
    for (const GenericGroupCluster &grp : m_genericGroups) {
        if (!m_selectedGenericGroupIds.isEmpty() && !m_selectedGenericGroupIds.contains(grp.id)) {
            continue;
        }
        if (grp.paths.isEmpty()) continue;

        auto *card = new QFrame(m_groupedContainer);
        card->setObjectName(QStringLiteral("StudioCard"));
        auto *cLay = new QVBoxLayout(card);
        cLay->setContentsMargins(10, 8, 10, 10);
        cLay->setSpacing(6);

        // Row 1: Full-width group title
        const QString fullTitle = QStringLiteral("%1 %2 (%3)").arg(grp.icon, grp.label).arg(grp.paths.size());
        auto *lblTitle = new QLabel(fullTitle, card);
        lblTitle->setObjectName(QStringLiteral("StudioContextLabel"));
        lblTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lblTitle->setMinimumWidth(80);
        lblTitle->setToolTip(fullTitle);
        cLay->addWidget(lblTitle);

        // Row 2: Dedicated group actions (Video Tags if Video, Select All, Trash, Next)
        auto *hdr = new QHBoxLayout();
        hdr->setContentsMargins(0, 0, 0, 0);
        hdr->setSpacing(6);
        const QString grpId = grp.id;
        const QStringList grpPaths = grp.paths;

        if (m_activeCategory == RenameCategoryFilter::Video) {
            auto *btnVidTags = new QPushButton(QStringLiteral("🏷 ") + tr("Video Tags"), card);
            btnVidTags->setObjectName(QStringLiteral("StudioSecondaryBtn"));
            btnVidTags->setCursor(Qt::PointingHandCursor);
            btnVidTags->setFixedHeight(23);
            btnVidTags->setToolTip(tr("Edit video metadata tags or look up a movie/series title on Wikipedia"));
            connect(btnVidTags, &QPushButton::clicked, this, [this, grpPaths]() {
                openVideoTagDialog(grpPaths);
            });
            hdr->addWidget(btnVidTags);
        }

        auto *btnSelect = new QPushButton(tr("Select All"), card);
        btnSelect->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnSelect->setCursor(Qt::PointingHandCursor);
        btnSelect->setFixedHeight(23);
        connect(btnSelect, &QPushButton::clicked, this, [this, grpId]() {
            for (const auto &sec : m_groupSections) {
                if (sec.groupId != grpId || !sec.list) continue;
                bool allChecked = (sec.list->count() > 0);
                for (int i = 0; i < sec.list->count(); ++i) {
                    if (sec.list->item(i)->checkState() != Qt::Checked) { allChecked = false; break; }
                }
                const Qt::CheckState target = allChecked ? Qt::Unchecked : Qt::Checked;
                sec.list->setUpdatesEnabled(false);
                for (int i = 0; i < sec.list->count(); ++i) sec.list->item(i)->setCheckState(target);
                sec.list->setUpdatesEnabled(true);
                break;
            }
            updatePlanGallerySelectionControls();
        });
        hdr->addWidget(btnSelect);

        auto *btnTrash = new QPushButton(QStringLiteral("🗑 ") + tr("Trash"), card);
        btnTrash->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnTrash->setCursor(Qt::PointingHandCursor);
        btnTrash->setFixedHeight(23);
        btnTrash->setToolTip(tr("Move checked files in this group to Trash"));
        connect(btnTrash, &QPushButton::clicked, this, [this, grpId]() {
            QStringList checkedInGroup;
            for (const auto &sec : m_groupSections) {
                if (sec.groupId != grpId || !sec.list) continue;
                for (int i = 0; i < sec.list->count(); ++i) {
                    if (QListWidgetItem *it = sec.list->item(i); it && it->checkState() == Qt::Checked) {
                        checkedInGroup.append(it->data(WizardGalleryDelegate::kRolePath).toString());
                    }
                }
                break;
            }
            if (checkedInGroup.isEmpty()) {
                showThemedMessage(this, tr("Trash Files"),
                    tr("Check the files you want to trash in this group (or click 'Select All' first)."), false);
                return;
            }
            trashWorkingFiles(checkedInGroup);
        });
        hdr->addWidget(btnTrash);

        hdr->addStretch(1);

        auto *btnSaveGroup = new QPushButton(tr("Next (%1) →").arg(grp.paths.size()), card);
        btnSaveGroup->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnSaveGroup->setCursor(Qt::PointingHandCursor);
        btnSaveGroup->setFixedHeight(23);
        connect(btnSaveGroup, &QPushButton::clicked, this, [this, grpPaths, grpId]() {
            openSavePlannerStep(grpPaths, grpId);
        });
        hdr->addWidget(btnSaveGroup);
        cLay->addLayout(hdr);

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
        for (const QString &p : grp.paths) {
            const QFileInfo srcFi(p);
            const WizardFileRecord *rec = recByPath.value(p, nullptr);
            const qint64 sz = rec ? rec->sizeBytes : srcFi.size();
            const QString dateStr = (rec && rec->date.isValid())
                ? QLocale().toString(rec->date, QStringLiteral("dd MMM yyyy"))
                : QString();
            const QString primaryTitle = (m_activeCategory == RenameCategoryFilter::Video && rec && !rec->title.isEmpty())
                ? rec->title
                : srcFi.fileName();
            const QString subtitle = dateStr.isEmpty()
                ? QStringLiteral("%1 • %2").arg(srcFi.suffix().toUpper(), FolderStudioEngine::formatBytes(sz))
                : QStringLiteral("%1 • %2").arg(FolderStudioEngine::formatBytes(sz), dateStr);

            auto *it = new QListWidgetItem(primaryTitle);
            it->setData(WizardGalleryDelegate::kRolePath, p);
            it->setData(WizardGalleryDelegate::kRoleSubtitle, subtitle);
            it->setData(WizardGalleryDelegate::kRoleExt, srcFi.suffix().toUpper());
            it->setData(WizardGalleryDelegate::kRoleCanRotate, false);
            it->setCheckState(prevChecked.contains(p) ? Qt::Checked : Qt::Unchecked);
            it->setToolTip(tr("%1\n%2\nDouble-click to preview").arg(srcFi.fileName(), subtitle));

            auto cacheIt = m_thumbCache.constFind(p);
            if (cacheIt != m_thumbCache.constEnd() && !cacheIt.value().isNull()) {
                it->setData(WizardGalleryDelegate::kRoleThumb, cacheIt.value());
            }
            lw->addItem(it);
        }
        lw->setUpdatesEnabled(true);

        cLay->addWidget(lw);
        m_groupedLayout->insertWidget(insertPos++, card);
        m_groupSections.append({grp.id, card, lw});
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
        m_btnPlanSelectAll->setText(QStringLiteral("✕ ") + tr("Deselect"));
    }
    if (m_btnPlanTrashSelected) {
        m_btnPlanTrashSelected->setVisible(checked > 0);
        m_btnPlanTrashSelected->setEnabled(checked > 0 && !m_isBusy);
        m_btnPlanTrashSelected->setText(checked > 0
            ? QStringLiteral("🗑 ") + tr("Trash (%1)").arg(checked)
            : QStringLiteral("🗑 ") + tr("Trash"));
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
            ? QStringLiteral("🗑 ") + tr("Trash (%1)").arg(checked)
            : QStringLiteral("🗑 ") + tr("Trash"));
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
        const QSet<QString> checkedSet(checkedFiles.begin(), checkedFiles.end());
        for (const MovePlanItem &m : m_activePlan) {
            if (checkedSet.contains(m.sourcePath)) bytes += m.sizeBytes;
        }
        const int count = checkedFiles.size();
        m_btnPlanApply->setText(tr("Next (%1 selected) →").arg(count));
        m_btnPlanApply->setToolTip(tr("Plan Save for %1 checked file(s)").arg(count));
        m_btnPlanApply->setEnabled(!m_isBusy);
        if (m_btnPlanDone) m_btnPlanDone->setEnabled(!m_isBusy);
        if (!m_isBusy && m_pages && m_pages->currentIndex() == 1) {
            setWizardStatus(false, tr("%1 • %2 selected file(s) ready (%3)")
                .arg(categoryDisplayName(m_activeCategory))
                .arg(count)
                .arg(FolderStudioEngine::formatBytes(bytes)));
        }
        return;
    }

    const QList<MovePlanItem> items = visibleActivePlanItems();
    qint64 bytes = 0;
    for (const MovePlanItem &m : items) bytes += m.sizeBytes;
    const int count = items.size();

    m_btnPlanApply->setText(count > 0 ? tr("Next (%1) →").arg(count) : tr("Next →"));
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
    dlg.setMinimumWidth(460);
    QVBoxLayout *lay = dlg.contentLayout();
    lay->setContentsMargins(16, 12, 16, 14);
    lay->setSpacing(10);

    auto *lblScope = new QLabel(
        usingChecked
            ? tr("Applying location to %1 selected photo(s). Original capture dates and other metadata are preserved.").arg(targetPaths.size())
            : tr("Applying location to %1 visible photo(s) in this view. Original capture dates and other metadata are preserved.").arg(targetPaths.size()),
        &dlg);
    lblScope->setWordWrap(true);
    lay->addWidget(lblScope);

    // 1. Optional Google Lens identification on a single representative photo
    auto *lensRow = new QHBoxLayout();
    lensRow->setSpacing(8);
    auto *btnLens = new QPushButton(tr("Search Place with Google Lens"), &dlg);
    btnLens->setCursor(Qt::PointingHandCursor);
    btnLens->setToolTip(tr("Copies a fast preview of \"%1\" to clipboard and opens Google Lens (press Ctrl+V there).").arg(QFileInfo(repPath).fileName()));
    lensRow->addWidget(btnLens);
    lensRow->addStretch(1);
    lay->addLayout(lensRow);

    auto *lblLensHint = new QLabel(
        tr("Don't remember the place? Identify \"%1\" with Google Lens, then type the city below.").arg(QFileInfo(repPath).fileName()),
        &dlg);
    lblLensHint->setObjectName(QStringLiteral("StudioHintLabel"));
    lblLensHint->setWordWrap(true);
    lay->addWidget(lblLensHint);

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
    btnDlGeo->setCursor(Qt::PointingHandCursor);
    btnDlGeo->setVisible(!GeoLocator::instance().isDatabaseAvailable());
    cityHdrRow->addWidget(btnDlGeo);
    lay->addLayout(cityHdrRow);

    auto *editCity = new QLineEdit(&dlg);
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
    lay->addWidget(lblGpsState);

    lay->addWidget(new QLabel(tr("Specific place / landmark (optional):"), &dlg));
    auto *editLandmark = new QLineEdit(&dlg);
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
    auto *btnApply = new QPushButton(tr("Apply to %1 Photo(s)").arg(targetPaths.size()), &dlg);
    btnApply->setObjectName(QStringLiteral("StudioSuccessBtn"));
    btnApply->setEnabled(false);
    btnRow->addWidget(btnCancel);
    btnRow->addWidget(btnApply);
    lay->addLayout(btnRow);

    connect(editCity, &QLineEdit::textEdited, &dlg,
            [&hasSelectedGps, &selectedCity, &selectedCountry, lblGpsState, btnApply, editCity, editLandmark, runCitySearch]() {
        hasSelectedGps = false;
        selectedCity = editCity->text().trimmed();
        selectedCountry.clear();
        lblGpsState->setText(tr("Pick a city from the list to also write exact GPS coordinates."));
        btnApply->setEnabled(!selectedCity.isEmpty() || !editLandmark->text().trimmed().isEmpty());
        runCitySearch();
    });

    connect(editLandmark, &QLineEdit::textEdited, &dlg, [btnApply, editCity, editLandmark]() {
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

    editCity->setFocus();
    if (dlg.exec() != QDialog::Accepted) return;

    const QString finalCity = selectedCity.isEmpty() ? editCity->text().trimmed() : selectedCity;
    const QString finalCountry = selectedCountry;
    const QString finalLandmark = editLandmark->text().trimmed();
    if (finalCity.isEmpty() && finalLandmark.isEmpty()) return;

    applyLocationToPhotos(targetPaths, finalCity, finalCountry, finalLandmark, hasSelectedGps, selectedLat, selectedLon);
}

void FolderOrganizeWizard::applyLocationToPhotos(const QStringList &paths, const QString &finalCity,
                                                 const QString &finalCountry, const QString &finalLandmark,
                                                 bool hasSelectedGps, double selectedLat, double selectedLon)
{
    if (paths.isEmpty() || (finalCity.isEmpty() && finalLandmark.isEmpty())) return;

    const QString displayLoc = !finalCity.isEmpty()
        ? ((!finalCountry.isEmpty() && finalCountry.size() <= 3)
            ? QStringLiteral("%1 (%2)").arg(finalCity, finalCountry.toUpper())
            : finalCity)
        : finalLandmark;

    // Write EXIF GPS + XMP City/Country/Location losslessly while preserving each photo's capture date and other fields
    int updated = 0;
    int skipped = 0;
    QSet<QString> updatedSet;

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
            updatedSet.insert(p);
        } else {
            ++skipped;
        }
    }

    if (updated > 0) {
        // Update in-memory records immediately so groups, cards, and Folder name suggestion refresh without rescanning
        for (WizardFileRecord &rec : m_categoryRecords) {
            if (!updatedSet.contains(rec.path)) continue;
            rec.location = displayLoc;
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
        const QSet<QString> workingSet(m_activeWorkingFiles.begin(), m_activeWorkingFiles.end());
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
            if (photoMissingLoc && (!evCity.isEmpty() || copyEventGps)) {
                if (!evCity.isEmpty()) {
                    meta.city = evCity;
                    meta.country = evCountry;
                }
                if (copyEventGps) {
                    meta.hasGps = true;
                    meta.latitude = gpsLat;
                    meta.longitude = gpsLon;
                }
                locCopiedSet.insert(p);
            }
            wrote = ExifParser::writeMetadataLossless(p, meta);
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

    const bool dropSupportedView = (m_photoGroupView == PhotoGroupView::Events || m_photoGroupView == PhotoGroupView::Location);
    if (m_activeCategory != RenameCategoryFilter::Images || m_isBusy || !dropSupportedView) {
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

    // 1. Start drag directly from a photo thumbnail inside a group section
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
                if (m_thumbCache.contains(dragPaths.first())) {
                    drag->setPixmap(m_thumbCache.value(dragPaths.first()).scaled(64, 64, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                }
                drag->exec(Qt::MoveAction);
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            m_dragSourcePath.clear();
            m_dragSourceGroupId.clear();
            m_dragSourceList = nullptr;
        }
    }

    // 2. Accept direct drop onto ANY OTHER valid group card or its thumbnail area
    if (!watchedGroupId.isEmpty() && watchedGroupId != QLatin1String("no_date") && watchedGroupId != QLatin1String("loc:__none__")) {
        if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
            auto *de = static_cast<QDragMoveEvent *>(event);
            if (de->mimeData() && de->mimeData()->hasFormat(QString::fromLatin1(kMimePhotoPaths))) {
                const QString fromGroup = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimeSourceGroup)));
                if (fromGroup != watchedGroupId) {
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
                if (fromGroup == watchedGroupId) return true;
                const QString raw = QString::fromUtf8(de->mimeData()->data(QString::fromLatin1(kMimePhotoPaths)));
                const QStringList paths = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                for (const auto &ev : m_photoEvents) {
                    if (ev.id != watchedGroupId) continue;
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
                        applyDateAndEventToPhotos(paths, ev.startDate, ev.topLocation, hasEvGps, evLat, evLon);
                        de->acceptProposedAction();
                        return true;
                    }
                    if (m_photoGroupView == PhotoGroupView::Location && !ev.topLocation.isEmpty()) {
                        QString city = ev.topLocation.trimmed();
                        QString country;
                        const int paren = city.lastIndexOf(QLatin1String(" ("));
                        if (paren > 0 && city.endsWith(QLatin1Char(')'))) {
                            country = city.mid(paren + 2, city.size() - paren - 3).trimmed();
                            city = city.left(paren).trimmed();
                        }
                        applyLocationToPhotos(paths, city, country, QString(), hasEvGps, evLat, evLon);
                        de->acceptProposedAction();
                        return true;
                    }
                }
            }
        }
    }

    return QWidget::eventFilter(watched, event);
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

    const QSet<QString> trashedSet(paths.begin(), paths.end());
    for (const QString &p : paths) {
        m_thumbCache.remove(p);
    }

    QVector<WizardFileRecord> remainingRecords;
    remainingRecords.reserve(m_categoryRecords.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (!trashedSet.contains(r.path) && QFileInfo::exists(r.path)) remainingRecords.append(r);
    }
    m_categoryRecords = std::move(remainingRecords);

    auto prune = [&trashedSet](QStringList &list) {
        QStringList kept;
        for (const QString &p : list) {
            if (!trashedSet.contains(p) && QFileInfo::exists(p)) kept.append(p);
        }
        list = std::move(kept);
    };
    prune(m_activeCategoryAllFiles);
    prune(m_activeSubcatFiles);
    prune(m_activeWorkingFiles);
    m_inventoryByCategory[static_cast<int>(m_activeCategory)] = m_activeCategoryAllFiles;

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

    QList<AudioGroupCluster> incompleteGroups;
    QStringList allAudioPaths;
    for (const AudioGroupCluster &g : m_audioGroups) {
        allAudioPaths.append(g.paths);
        const bool tagNeedsWork = (g.tagHealth != AudioHealthLevel::Good) || g.hasMixedAlbumTags;
        const bool coverNeedsWork = (g.coverHealth != AudioHealthLevel::Good);
        if (tagNeedsWork || coverNeedsWork) {
            incompleteGroups.append(g);
        }
    }

    if (incompleteGroups.isEmpty()) {
        // Every music folder already has aligned tags and cover art -> jump directly to Save Planner!
        openSavePlannerStep(allAudioPaths);
        return;
    }

    // Pass 1: Automatically fix each incomplete (yellow/red) folder one by one via MusicBrainz + Cover Art Archive
    int autoFixedCount = 0;
    QList<AudioGroupCluster> manualQueue;
    QStringList manualReasons;
    QStringList touchedPaths;

    setWizardStatus(true, tr("Auto-organizing %1 incomplete music folder(s)...").arg(incompleteGroups.size()));
    for (int i = 0; i < incompleteGroups.size(); ++i) {
        const AudioGroupCluster &g = incompleteGroups.at(i);
        setWizardStatus(true, tr("Auto-fixing folder %1/%2: %3...")
            .arg(i + 1).arg(incompleteGroups.size()).arg(g.label));
        qApp->processEvents();

        AudioTagDialog dlg(g.paths.first(), g.paths, this, false, false);
        QString errReason;
        if (dlg.tryAutoFixAndSave(errReason)) {
            ++autoFixedCount;
            touchedPaths.append(g.paths);
        } else {
            manualQueue.append(g);
            manualReasons << QStringLiteral("• %1 (%2)").arg(g.label, errReason);
        }
    }
    setWizardStatus(false, QString());

    if (!touchedPaths.isEmpty()) {
        refreshAudioAfterTagEdit(touchedPaths);
    }

    if (manualQueue.isEmpty()) {
        showThemedMessage(
            this,
            tr("Auto-Organize Ready"),
            tr("Successfully updated tags and cover art for %1 folder(s).\nProceeding to Save Planner...")
                .arg(autoFixedCount),
            false);
        openSavePlannerStep(allAudioPaths);
        return;
    }

    // Pass 2: For any folders where automated lookup needed manual input, let the user review them in sequence
    const QString shownList = manualReasons.mid(0, 8).join(QLatin1Char('\n'))
        + (manualReasons.size() > 8
               ? QStringLiteral("\n") + tr("… and %1 more folder(s)").arg(manualReasons.size() - 8)
               : QString());

    const QString msg = tr("Auto-fixed %1 folder(s).\n\n%2 folder(s) still need manual review:\n%3\n\n"
                           "Open 'Tags & Cover' sequentially for the remaining folder(s)?")
                            .arg(autoFixedCount)
                            .arg(manualQueue.size())
                            .arg(shownList);

    if (askThemedConfirm(this, tr("Manual Review Needed"), msg, tr("Review Folders"), false, true)) {
        for (const AudioGroupCluster &g : manualQueue) {
            openAudioTagEditor(g.paths);
        }
    }
}

void FolderOrganizeWizard::openAudioTagEditor(const QStringList &explicitPaths)
{
    if (m_isBusy || m_activeCategory != RenameCategoryFilter::Audio) return;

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
            if (!picked) return;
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
    if (targets.isEmpty()) return;

    // Pass autoDiscoverSiblings = false so selecting 1 track never silently loads unrelated directory tracks
    AudioTagDialog dlg(targets.first(), targets, this, false, false);
    bool didSaveTags = false;
    bool didChangeCover = false;
    bool didRenamePaths = false;
    QString renamedPrimary;
    QStringList renamedSiblings;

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

    if (didSaveTags || didChangeCover || didRenamePaths) {
        refreshAudioAfterTagEdit(targets, targets.first(), renamedPrimary, renamedSiblings);
    }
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

    // Look up existing metadata of the primary target to pre-populate the editor
    const WizardFileRecord *firstRec = nullptr;
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (r.path == targets.first()) {
            firstRec = &r;
            break;
        }
    }

    auto cleanVideoQuery = [](const QString &raw) -> QString {
        QString s = raw;
        s.replace(QLatin1Char('.'), QLatin1Char(' '));
        s.replace(QLatin1Char('_'), QLatin1Char(' '));
        static const QRegularExpression reJunk(
            QStringLiteral(R"(\b(2160p|1080p|720p|480p|4k|uhd|hdr|bluray|bdrip|brrip|webrip|web-dl|hdtv|dvdrip|x264|x265|h264|h265|hevc|av1|aac|ac3|dts|ita|eng|sub|multi|proper|repack)\b.*$)"),
            QRegularExpression::CaseInsensitiveOption);
        s.remove(reJunk);
        static const QRegularExpression reBrackets(QStringLiteral(R"(\[[^\]]*\]|\([^\)]*\))"));
        s.remove(reBrackets);
        return s.simplified();
    };

    FramelessDialog dlg(this);
    dlg.setWindowTitle(tr("Video Tags & Wikipedia Lookup"));
    dlg.setMinimumWidth(620);
    QVBoxLayout *vLay = dlg.contentLayout();
    vLay->setContentsMargins(16, 12, 16, 14);
    vLay->setSpacing(10);

    const QString targetDesc = (targets.size() == 1)
        ? QFileInfo(targets.first()).fileName()
        : tr("%1 selected video(s)").arg(targets.size());
    auto *lblHeader = new QLabel(tr("Target: <b>%1</b>").arg(targetDesc.toHtmlEscaped()), &dlg);
    lblHeader->setWordWrap(true);
    vLay->addWidget(lblHeader);

    // Manual Wikipedia search bar (100% free, zero API key)
    auto *searchRow = new QHBoxLayout();
    auto *editQuery = new QLineEdit(&dlg);
    editQuery->setPlaceholderText(tr("Enter movie, series, or video title to search on Wikipedia..."));
    const QString initialQuery = (firstRec && !firstRec->title.isEmpty())
        ? firstRec->title
        : cleanVideoQuery(QFileInfo(targets.first()).completeBaseName());
    editQuery->setText(initialQuery);
    searchRow->addWidget(editQuery, 1);

    auto *comboLang = new QComboBox(&dlg);
    const QString sysLang = QLocale::system().name().left(2).toLower();
    const QStringList langs = {QStringLiteral("it"), QStringLiteral("en"), QStringLiteral("de"), QStringLiteral("es"), QStringLiteral("fr")};
    for (const QString &l : langs) comboLang->addItem(l.toUpper(), l);
    const int langIdx = comboLang->findData(sysLang);
    comboLang->setCurrentIndex(langIdx >= 0 ? langIdx : 1);
    searchRow->addWidget(comboLang);

    auto *btnSearch = new QPushButton(tr("Search Wikipedia"), &dlg);
    btnSearch->setCursor(Qt::PointingHandCursor);
    searchRow->addWidget(btnSearch);
    vLay->addLayout(searchRow);

    auto *lblSearchStatus = new QLabel(tr("Type a title and click Search Wikipedia, or fill in the tags manually below."), &dlg);
    lblSearchStatus->setWordWrap(true);
    vLay->addWidget(lblSearchStatus);

    auto *listResults = new QListWidget(&dlg);
    listResults->setObjectName(QStringLiteral("StudioWizardGallery"));
    listResults->setMinimumHeight(190);
    listResults->setMaximumHeight(240);
    listResults->setWordWrap(true);
    listResults->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    listResults->setSpacing(4);
    listResults->setStyleSheet(QStringLiteral(
        "QListWidget::item { padding: 6px 8px; border-radius: 6px; }"
    ));
    listResults->setVisible(false);
    vLay->addWidget(listResults);

    // Editable metadata form
    auto *form = new QFormLayout();
    auto *editTitle = new QLineEdit(firstRec ? firstRec->title : QString(), &dlg);
    auto *editYear = new QLineEdit(firstRec ? firstRec->year : QString(), &dlg);
    editYear->setPlaceholderText(QStringLiteral("YYYY"));
    auto *editArtist = new QLineEdit(firstRec ? firstRec->artist : QString(), &dlg);
    editArtist->setPlaceholderText(tr("Director / Creator (optional)"));
    auto *editGenre = new QLineEdit(firstRec ? firstRec->genre : QString(), &dlg);
    editGenre->setPlaceholderText(tr("e.g. Sci-Fi, Documentary, Family"));
    form->addRow(tr("Title:"), editTitle);
    form->addRow(tr("Year:"), editYear);
    form->addRow(tr("Director / Author:"), editArtist);
    form->addRow(tr("Genre:"), editGenre);
    vLay->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *btnCancel = new QPushButton(tr("Cancel"), &dlg);
    auto *btnSave = new QPushButton(tr("Apply Tags"), &dlg);
    btnSave->setDefault(true);
    btnRow->addWidget(btnCancel);
    btnRow->addWidget(btnSave);
    vLay->addLayout(btnRow);

    connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(btnSave, &QPushButton::clicked, &dlg, &QDialog::accept);

    auto *netMgr = new QNetworkAccessManager(&dlg);
    const QByteArray userAgent("BubezView/0.5 (https://github.com/davide/bubezview)");

    auto runSearch = [&]() {
        const QString q = editQuery->text().trimmed();
        if (q.isEmpty()) return;
        const QString lang = comboLang->currentData().toString();
        QUrl url(QStringLiteral("https://%1.wikipedia.org/w/api.php").arg(lang));
        QUrlQuery uq;
        uq.addQueryItem(QStringLiteral("action"), QStringLiteral("query"));
        uq.addQueryItem(QStringLiteral("list"), QStringLiteral("search"));
        uq.addQueryItem(QStringLiteral("srsearch"), q);
        uq.addQueryItem(QStringLiteral("srlimit"), QStringLiteral("8"));
        uq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        url.setQuery(uq);

        QNetworkRequest req(url);
        req.setRawHeader("User-Agent", userAgent);
        btnSearch->setEnabled(false);
        lblSearchStatus->setText(tr("Searching Wikipedia (%1)...").arg(lang.toUpper()));
        listResults->clear();

        QPointer<QDialog> guard(&dlg);
        QNetworkReply *reply = netMgr->get(req);
        connect(reply, &QNetworkReply::finished, &dlg, [guard, reply, btnSearch, lblSearchStatus, listResults, lang]() {
            reply->deleteLater();
            if (!guard) return;
            btnSearch->setEnabled(true);
            if (reply->error() != QNetworkReply::NoError) {
                lblSearchStatus->setText(tr("Search error: %1").arg(reply->errorString()));
                return;
            }
            const QJsonArray arr = QJsonDocument::fromJson(reply->readAll())
                .object().value(QStringLiteral("query")).toObject()
                .value(QStringLiteral("search")).toArray();
            if (arr.isEmpty()) {
                lblSearchStatus->setText(tr("No results found on Wikipedia (%1).").arg(lang.toUpper()));
                listResults->setVisible(false);
                return;
            }
            for (const QJsonValue &v : arr) {
                const QJsonObject obj = v.toObject();
                const QString pageTitle = obj.value(QStringLiteral("title")).toString().trimmed();
                const QString rawSnippet = obj.value(QStringLiteral("snippet")).toString();
                QString snippet = QTextDocumentFragment::fromHtml(rawSnippet).toPlainText().simplified();
                if (snippet.length() > 120) {
                    snippet = snippet.left(117).trimmed() + QStringLiteral("...");
                }
                const QString display = snippet.isEmpty()
                    ? pageTitle
                    : QStringLiteral("%1\n%2").arg(pageTitle, snippet);
                auto *it = new QListWidgetItem(display);
                it->setData(Qt::UserRole, pageTitle);
                it->setData(Qt::UserRole + 1, lang);
                it->setToolTip(snippet.isEmpty() ? pageTitle : QStringLiteral("%1\n\n%2").arg(pageTitle, snippet));
                listResults->addItem(it);
            }
            listResults->setVisible(true);
            lblSearchStatus->setText(tr("Click a result below to fill in the tags:"));
        });
    };

    connect(btnSearch, &QPushButton::clicked, &dlg, runSearch);
    connect(editQuery, &QLineEdit::returnPressed, &dlg, runSearch);

    connect(listResults, &QListWidget::itemClicked, &dlg, [&](QListWidgetItem *item) {
        if (!item) return;
        const QString pageTitle = item->data(Qt::UserRole).toString();
        const QString lang = item->data(Qt::UserRole + 1).toString();
        if (pageTitle.isEmpty()) return;

        // Clean disambiguation suffix like "The Matrix (film)" -> "The Matrix"
        QString cleanTitle = pageTitle;
        static const QRegularExpression reDisambig(QStringLiteral(R"(\s*\([^\)]*\)\s*$)"));
        cleanTitle.remove(reDisambig);
        editTitle->setText(cleanTitle.trimmed());

        const QString encoded = QString::fromUtf8(QUrl::toPercentEncoding(pageTitle));
        QUrl sumUrl(QStringLiteral("https://%1.wikipedia.org/api/rest_v1/page/summary/%2").arg(lang, encoded));
        QNetworkRequest req(sumUrl);
        req.setRawHeader("User-Agent", userAgent);
        lblSearchStatus->setText(tr("Loading details for \"%1\"...").arg(pageTitle));

        QPointer<QDialog> guard(&dlg);
        QNetworkReply *reply = netMgr->get(req);
        connect(reply, &QNetworkReply::finished, &dlg, [guard, reply, lblSearchStatus, editYear, editGenre, editArtist]() {
            reply->deleteLater();
            if (!guard) return;
            if (reply->error() != QNetworkReply::NoError) {
                lblSearchStatus->setText(tr("Title applied (could not fetch extra details)."));
                return;
            }
            const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
            const QString desc = obj.value(QStringLiteral("description")).toString();
            const QString extract = obj.value(QStringLiteral("extract")).toString();

            static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
            QRegularExpressionMatch ym = reYear.match(desc);
            if (!ym.hasMatch()) ym = reYear.match(extract);
            if (ym.hasMatch()) editYear->setText(ym.captured(1));

            // Extract director if mentioned in Italian or English summary ("diretto da X" / "directed by X")
            static const QRegularExpression reDir(
                QStringLiteral(R"((?:diretto da|directed by)\s+([A-ZÀ-Ý][^\.,;\(\)]{2,45}))"),
                QRegularExpression::CaseInsensitiveOption);
            const QRegularExpressionMatch dm = reDir.match(extract);
            if (dm.hasMatch()) editArtist->setText(dm.captured(1).trimmed());

            // Use short description as genre hint if clean
            if (!desc.isEmpty() && editGenre->text().trimmed().isEmpty()) {
                editGenre->setText(desc.left(60));
            }
            lblSearchStatus->setText(tr("Metadata loaded from Wikipedia. Review and click Apply Tags."));
        });
    });

    if (dlg.exec() != QDialog::Accepted) return;

    const QString newTitle = editTitle->text().trimmed();
    const QString newYear = editYear->text().trimmed();
    const QString newArtist = editArtist->text().trimmed();
    const QString newGenre = editGenre->text().trimmed();
    if (newTitle.isEmpty() && newYear.isEmpty() && newArtist.isEmpty() && newGenre.isEmpty()) return;

    if (!AudioProcessor::isFfmpegAvailable()) {
        showThemedMessage(this, tr("FFmpeg Required"),
            tr("Writing video metadata requires FFmpeg.\n\nInstall it with your package manager:\n"
               "• Debian/Ubuntu: sudo apt install ffmpeg\n"
               "• Arch Linux: sudo pacman -S ffmpeg\n"
               "• Fedora: sudo dnf install ffmpeg\n"
               "• openSUSE: sudo zypper install ffmpeg"), true);
        return;
    }

    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    m_isBusy = true;
    if (m_btnEditVideoTags) m_btnEditVideoTags->setEnabled(false);
    updatePlanSummary();
    setWizardStatus(true, tr("Updating video tags (0/%1)...").arg(targets.size()));

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, targets, newTitle, newYear, newArtist, newGenre]() {
        int updated = 0;
        QStringList errors;
        const int total = targets.size();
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
            const QString tmpPath = fi.absolutePath() + QStringLiteral("/.bubez_vtag_%1_%2.%3")
                .arg(QCoreApplication::applicationPid()).arg(idx).arg(fi.suffix());

            QStringList args = {
                QStringLiteral("-y"), QStringLiteral("-v"), QStringLiteral("error"),
                QStringLiteral("-i"), srcPath,
                QStringLiteral("-map"), QStringLiteral("0"),
                QStringLiteral("-c"), QStringLiteral("copy")
            };
            if (!newTitle.isEmpty())  args << QStringLiteral("-metadata") << QStringLiteral("title=%1").arg(newTitle);
            if (!newYear.isEmpty())   args << QStringLiteral("-metadata") << QStringLiteral("date=%1").arg(newYear);
            if (!newArtist.isEmpty()) args << QStringLiteral("-metadata") << QStringLiteral("artist=%1").arg(newArtist);
            if (!newGenre.isEmpty())  args << QStringLiteral("-metadata") << QStringLiteral("genre=%1").arg(newGenre);
            args << tmpPath;

            QProcess proc;
            proc.start(QStringLiteral("ffmpeg"), args);
            if (!proc.waitForFinished(30000)) {
                proc.kill();
                proc.waitForFinished(1000);
                QFile::remove(tmpPath);
                errors << tr("%1: %2").arg(fi.fileName(), tr("ffmpeg timed out"));
                continue;
            }

            if (proc.exitCode() == 0 && QFileInfo::exists(tmpPath)) {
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
            rescanned = FolderStudioEngine::scanCategoryFileRecords(targets, RenameCategoryFilter::Video, *cancel);
        }

        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, updated, errors, rescanned]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_cancelFlag) return;
                rawSelf->m_isBusy = false;
                if (rawSelf->m_btnEditVideoTags) rawSelf->m_btnEditVideoTags->setEnabled(true);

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
                                                    const QStringList &updatedSiblings)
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
        const QSet<QString> oldSet(affectedPaths.begin(), affectedPaths.end());
        auto replacePaths = [&](QStringList &list) {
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
                } else if (QFileInfo::exists(p) && !seen.contains(p)) {
                    seen.insert(p);
                    next.append(p);
                }
            }
            list = std::move(next);
        };
        replacePaths(m_activeCategoryAllFiles);
        replacePaths(m_activeSubcatFiles);
        replacePaths(m_activeWorkingFiles);
        m_inventoryByCategory[static_cast<int>(m_activeCategory)] = m_activeCategoryAllFiles;

        // Remove old records for replaced paths
        QVector<WizardFileRecord> keptRecs;
        keptRecs.reserve(m_categoryRecords.size());
        for (const WizardFileRecord &r : m_categoryRecords) {
            if (!oldSet.contains(r.path) && QFileInfo::exists(r.path)) keptRecs.append(r);
        }
        m_categoryRecords = std::move(keptRecs);
        pathsToRescan = updatedSiblings;
        for (const QString &np : updatedSiblings) m_thumbCache.remove(np);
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
    refreshGroupSavePreview();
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

    QVector<WizardFileRecord> remRecs;
    remRecs.reserve(m_categoryRecords.size());
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (!donePaths.contains(r.path)) remRecs.append(r);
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
        .arg(donePaths.size()).arg(m_categoryRecords.size()));
}

void FolderOrganizeWizard::openSavePlannerStep(const QStringList &explicitPaths,
                                                 const QString &explicitGroupId)
{
    const bool hasExplicit = !explicitPaths.isEmpty();
    const QStringList checkedFiles = hasExplicit ? explicitPaths : checkedGalleryPaths();

    QList<MovePlanItem> visItems;
    if (!checkedFiles.isEmpty()) {
        const QSet<QString> checkedSet(checkedFiles.begin(), checkedFiles.end());
        for (const MovePlanItem &m : m_activePlan) {
            if (checkedSet.contains(m.sourcePath)) visItems.append(m);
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
    if (itemsToMove.isEmpty() || effectiveRootDir.isEmpty()) return;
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
        if (m_pages) m_pages->setCurrentIndex(3);
        updateHeaderBreadcrumb();
        populateWizardDuplicatesTable(destConflicts);
        if (m_lblDupHeader) {
            m_lblDupHeader->setText(tr("Found %1 identical file(s) already in the destination folder. Review or trash duplicates before moving.")
                .arg(destConflicts.size()));
        }
        return;
    }

    const QString msg = tr("Move %1 %2 file(s) to:\n%3\n\n(Undo rollback will be saved.)")
        .arg(itemsToMove.size()).arg(categoryDisplayName(m_activeCategory), effectiveRootDir);

    if (!askThemedConfirm(this, tr("Confirm Organization"), msg, tr("Move Files"), false, true)) {
        return;
    }

    int applied = 0;
    QStringList errors;
    FolderStudioEngine::executeOrganizePlan(itemsToMove, m_currentFolder, false, false, true, &applied, &errors);
    m_totalOrganizedInSession += applied;

    if (applied > 0) {
        m_lastSavedDestDir = effectiveRootDir;
    }

    if (!errors.isEmpty()) {
        showThemedMessage(this, tr("Completed with Warnings"),
                          tr("Processed %1 file(s).\n\nErrors:\n%2").arg(applied).arg(errors.mid(0, 8).join(QLatin1Char('\n'))), true);
    }

    // Prune moved files from working sets
    QSet<QString> movedSet;
    for (const MovePlanItem &m : itemsToMove) {
        if (!QFileInfo::exists(m.sourcePath)) movedSet.insert(m.sourcePath);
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
    m_inventoryByCategory[static_cast<int>(m_activeCategory)] = m_activeCategoryAllFiles;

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
    if (m_activeWorkingFiles.size() < 2) {
        m_cachedDupGroups.clear();
        if (m_btnReviewDuplicates) m_btnReviewDuplicates->setVisible(false);
        return;
    }

    m_dupCancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_dupCancelFlag;
    auto alive = m_aliveFlag;
    const QStringList files = m_activeWorkingFiles;
    const RenameCategoryFilter cat = m_activeCategory;

    FolderOrganizeWizard *rawSelf = this;
    QThreadPool::globalInstance()->start([rawSelf, alive, cancel, files, cat]() {
        const QList<DuplicateGroup> groups = FolderStudioEngine::scanDuplicatesForFiles(files, cat, 90, *cancel);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [rawSelf, alive, cancel, groups]() {
                if (!alive->load(std::memory_order_acquire) || cancel != rawSelf->m_dupCancelFlag) return;
                if (cancel->load(std::memory_order_relaxed)) return;
                rawSelf->m_cachedDupGroups = groups;
                if (rawSelf->m_btnReviewDuplicates) {
                    rawSelf->m_btnReviewDuplicates->setVisible(!groups.isEmpty());
                    if (!groups.isEmpty()) {
                        rawSelf->m_btnReviewDuplicates->setText(tr("⚠ Duplicates (%1)").arg(groups.size()));
                    }
                }
                if (rawSelf->m_pages && rawSelf->m_pages->currentIndex() == 3) {
                    rawSelf->populateWizardDuplicatesTable(groups);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void FolderOrganizeWizard::openDuplicatesPage()
{
    if (!m_pages) return;
    m_dupReturnPage = 1;
    m_pages->setCurrentIndex(3);
    updateHeaderBreadcrumb();
    populateWizardDuplicatesTable(m_cachedDupGroups);
}

void FolderOrganizeWizard::populateWizardDuplicatesTable(const QList<DuplicateGroup> &groups)
{
    m_cachedDupGroups = groups;
    if (m_btnReviewDuplicates) {
        m_btnReviewDuplicates->setVisible(!groups.isEmpty());
        if (!groups.isEmpty()) {
            m_btnReviewDuplicates->setText(tr("⚠ Duplicates (%1)").arg(groups.size()));
        }
    }
    if (groups.isEmpty()) {
        if (m_dupGallery) {
            m_dupGallery->setGroups({}, tr("✓ No duplicates found in these %1 file(s)!").arg(m_activeWorkingFiles.size()));
        }
        m_btnDupTrash->setVisible(false);
        m_lblDupHeader->setText(tr("No duplicates found."));
        return;
    }

    if (m_dupGallery) {
        m_dupGallery->setBaseFolder(m_currentFolder);
        m_dupGallery->setGroups(groups);
    }
    m_btnDupTrash->setVisible(true);
    m_btnDupTrash->setEnabled(m_dupGallery && m_dupGallery->checkedCount() > 0);
    m_lblDupHeader->setText(tr("Found %1 duplicate group(s). Checked copies go to Trash (double-click to preview).").arg(groups.size()));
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

    const QSet<QString> trashedSet(checkedPaths.begin(), checkedPaths.end());
    QVector<WizardFileRecord> remRecs;
    for (const WizardFileRecord &r : m_categoryRecords) {
        if (!trashedSet.contains(r.path) && QFileInfo::exists(r.path)) remRecs.append(r);
    }
    m_categoryRecords = std::move(remRecs);

    auto prune = [&trashedSet](QStringList &list) {
        QStringList kept;
        for (const QString &p : list) {
            if (!trashedSet.contains(p) && QFileInfo::exists(p)) kept.append(p);
        }
        list = std::move(kept);
    };
    prune(m_activeCategoryAllFiles);
    prune(m_activeSubcatFiles);
    prune(m_activeWorkingFiles);
    m_inventoryByCategory[static_cast<int>(m_activeCategory)] = m_activeCategoryAllFiles;

    QList<MovePlanItem> remPlan;
    remPlan.reserve(m_activePlan.size());
    for (const MovePlanItem &m : m_activePlan) {
        if (!trashedSet.contains(m.sourcePath) && QFileInfo::exists(m.sourcePath)) remPlan.append(m);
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
    runBackgroundDuplicatesCheck();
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
    m_cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancelFlag;
    auto alive = m_aliveFlag;
    const QString folder = m_currentFolder;
    const bool recursive = m_chkRecursive && m_chkRecursive->isChecked();

    m_isBusy = true;
    m_btnCleanFinal->setEnabled(false);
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
    if (m_onFolderModified) m_onFolderModified();
    runFinalSummaryScan();
}

void FolderOrganizeWizard::triggerUndo()
{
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
        m_btnReviewDuplicates->setVisible(page == 1 && !m_cachedDupGroups.isEmpty());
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
