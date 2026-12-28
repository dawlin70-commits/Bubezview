/**
 * @file studio_duplicates_gallery.cpp
 * @brief Implementation of StudioFlowLayout, StudioFileCard, renderStudioThumbnail, and StudioDuplicatesGallery.
 */

#include "studio_duplicates_gallery.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollBar>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QCoreApplication>
#include <QThreadPool>
#include <QMetaObject>
#include <QFont>
#include <QFontMetrics>
#include <QImageReader>
#include <QPainter>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QDesktopServices>
#include <QUrl>
#include <QGuiApplication>
#include <QClipboard>
#include <QStyle>
#include <QSet>
#include <QMutex>
#include <QMutexLocker>

#ifdef HAVE_POPPLER_QT6
#include <poppler/qt6/poppler-qt6.h>
#endif

// =============================================================================
// renderStudioThumbnail — Shared off-thread thumbnail renderer
// =============================================================================

QImage renderStudioThumbnail(const QString &filePath, const QSize &targetSize)
{
    const QFileInfo fi(filePath);
    if (!fi.exists()) return QImage();

    // Directory card icon
    if (fi.isDir()) {
        QImage img(targetSize, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF tab(36, 22, 42, 16);
        const QRectF body(30, 34, 112, 64);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(56, 189, 248, 220));
        p.drawRoundedRect(tab, 5, 5);
        p.setBrush(QColor(2, 132, 199, 235));
        p.drawRoundedRect(body, 9, 9);
        p.setPen(Qt::white);
        QFont f;
        f.setBold(true);
        f.setPointSize(9);
        p.setFont(f);
        p.drawText(body, Qt::AlignCenter, QStringLiteral("FOLDER"));
        return img;
    }

    const QString ext = fi.suffix().toLower();

    // 1. Raster images via QImageReader (fast scaled decode + EXIF rotation)
    static const QSet<QString> imageExts = {
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"), QStringLiteral("webp"),
        QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("tif"), QStringLiteral("tiff"),
        QStringLiteral("avif"), QStringLiteral("heic"), QStringLiteral("heif"), QStringLiteral("ico"),
        QStringLiteral("svg")
    };
    if (imageExts.contains(ext)) {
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

#ifdef HAVE_POPPLER_QT6
    // 2. PDF first-page render (serialized to avoid Poppler/Fontconfig races)
    if (ext == QLatin1String("pdf")) {
        static QMutex s_thumbPopplerMutex;
        QMutexLocker lock(&s_thumbPopplerMutex);
        std::unique_ptr<Poppler::Document> doc = Poppler::Document::load(filePath);
        if (doc && !doc->isLocked() && doc->numPages() > 0) {
            std::unique_ptr<Poppler::Page> page = doc->page(0);
            if (page) {
                const QSizeF pt = page->pageSizeF();
                if (pt.width() > 0 && pt.height() > 0) {
                    const double scaleX = (targetSize.width() * 72.0) / pt.width();
                    const double scaleY = (targetSize.height() * 72.0) / pt.height();
                    const double dpi = qBound(18.0, qMin(scaleX, scaleY), 72.0);
                    QImage pdfImg = page->renderToImage(dpi, dpi);
                    if (!pdfImg.isNull()) {
                        return pdfImg.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                    }
                }
            }
        }
    }
#endif

    // 3. Text / code micro-document sheet preview
    static const QSet<QString> textExts = {
        QStringLiteral("txt"), QStringLiteral("md"), QStringLiteral("json"), QStringLiteral("xml"),
        QStringLiteral("yaml"), QStringLiteral("yml"), QStringLiteral("ini"), QStringLiteral("cfg"),
        QStringLiteral("csv"), QStringLiteral("log"), QStringLiteral("cpp"), QStringLiteral("h"),
        QStringLiteral("hpp"), QStringLiteral("c"), QStringLiteral("py"), QStringLiteral("js"),
        QStringLiteral("ts"), QStringLiteral("html"), QStringLiteral("css"), QStringLiteral("sh"),
        QStringLiteral("rs"), QStringLiteral("go"), QStringLiteral("java"), QStringLiteral("cmake")
    };
    if (textExts.contains(ext)) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QStringList lines;
            QTextStream in(&f);
            while (!in.atEnd() && lines.size() < 20) {
                lines.append(in.readLine(100));
            }
            QImage sheet(targetSize, QImage::Format_ARGB32_Premultiplied);
            sheet.fill(Qt::transparent);
            QPainter p(&sheet);
            p.setRenderHint(QPainter::Antialiasing, true);
            const QRectF paper(34, 6, targetSize.width() - 68, targetSize.height() - 12);
            p.setBrush(QColor(250, 250, 252));
            p.setPen(QPen(QColor(203, 213, 225), 1.0));
            p.drawRoundedRect(paper, 6, 6);

            QFont mf(QStringLiteral("Monospace"));
            mf.setPixelSize(6);
            p.setFont(mf);
            p.setPen(QColor(51, 65, 85));
            int y = static_cast<int>(paper.top()) + 12;
            for (const QString &ln : lines) {
                if (y > paper.bottom() - 6) break;
                p.drawText(QRectF(paper.left() + 6, y - 6, paper.width() - 12, 8),
                           Qt::AlignLeft | Qt::AlignVCenter, ln.left(34));
                y += 6;
            }
            return sheet;
        }
    }

    // 4. Clean styled type badge for audio, video, archives, office, and other binaries
    QColor accent(100, 116, 139);
    const QString label = ext.isEmpty() ? QStringLiteral("FILE") : ext.toUpper().left(6);
    static const QSet<QString> audioExts = {
        QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("wav"), QStringLiteral("ogg"),
        QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("opus"), QStringLiteral("wma")
    };
    static const QSet<QString> videoExts = {
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("mov"),
        QStringLiteral("webm"), QStringLiteral("wmv"), QStringLiteral("flv"), QStringLiteral("m4v")
    };
    static const QSet<QString> archiveExts = {
        QStringLiteral("zip"), QStringLiteral("tar"), QStringLiteral("gz"), QStringLiteral("7z"),
        QStringLiteral("rar"), QStringLiteral("xz"), QStringLiteral("bz2"), QStringLiteral("zst")
    };
    if (audioExts.contains(ext)) accent = QColor(168, 85, 247);
    else if (videoExts.contains(ext)) accent = QColor(236, 72, 153);
    else if (archiveExts.contains(ext)) accent = QColor(245, 158, 11);
    else if (ext == QLatin1String("pdf")) accent = QColor(239, 68, 68);

    QImage badge(targetSize, QImage::Format_ARGB32_Premultiplied);
    badge.fill(Qt::transparent);
    QPainter p(&badge);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF pill(46, 30, targetSize.width() - 92, targetSize.height() - 60);
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawRoundedRect(pill, 10, 10);
    p.setPen(Qt::white);
    QFont bf;
    bf.setBold(true);
    bf.setPointSize(11);
    p.setFont(bf);
    p.drawText(pill, Qt::AlignCenter, label);
    return badge;
}

// =============================================================================
// StudioFlowLayout
// =============================================================================

StudioFlowLayout::StudioFlowLayout(QWidget *parent, int margin, int hSpacing, int vSpacing)
    : QLayout(parent), m_hSpace(hSpacing), m_vSpace(vSpacing)
{
    setContentsMargins(margin, margin, margin, margin);
}

StudioFlowLayout::~StudioFlowLayout()
{
    QLayoutItem *item = nullptr;
    while ((item = takeAt(0)) != nullptr) {
        delete item;
    }
}

void StudioFlowLayout::addItem(QLayoutItem *item) { m_items.append(item); }
int StudioFlowLayout::count() const { return m_items.size(); }
QLayoutItem *StudioFlowLayout::itemAt(int index) const { return m_items.value(index); }
QLayoutItem *StudioFlowLayout::takeAt(int index)
{
    return (index >= 0 && index < m_items.size()) ? m_items.takeAt(index) : nullptr;
}
Qt::Orientations StudioFlowLayout::expandingDirections() const { return {}; }
bool StudioFlowLayout::hasHeightForWidth() const { return true; }
int StudioFlowLayout::heightForWidth(int width) const { return doLayout(QRect(0, 0, width, 0), true); }

void StudioFlowLayout::setGeometry(const QRect &rect)
{
    QLayout::setGeometry(rect);
    doLayout(rect, false);
}

QSize StudioFlowLayout::sizeHint() const
{
    const QSize minSz = minimumSize();
    const int w = (parentWidget() && parentWidget()->width() > 0) ? parentWidget()->width() : 800;
    return QSize(minSz.width(), qMax(minSz.height(), heightForWidth(w)));
}

QSize StudioFlowLayout::minimumSize() const
{
    QSize size;
    for (const QLayoutItem *item : m_items) {
        size = size.expandedTo(item->minimumSize());
    }
    const QMargins m = contentsMargins();
    size += QSize(m.left() + m.right(), m.top() + m.bottom());
    return size;
}

int StudioFlowLayout::doLayout(const QRect &rect, bool testOnly) const
{
    const QMargins m = contentsMargins();
    if (m_items.isEmpty()) {
        return m.top() + m.bottom();
    }
    const QRect effective = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
    int x = effective.x();
    int y = effective.y();
    int lineHeight = 0;

    for (QLayoutItem *item : m_items) {
        const QSize hint = item->sizeHint();
        int nextX = x + hint.width() + m_hSpace;
        if (nextX - m_hSpace > effective.right() + 1 && lineHeight > 0) {
            x = effective.x();
            y += lineHeight + m_vSpace;
            nextX = x + hint.width() + m_hSpace;
            lineHeight = 0;
        }
        if (!testOnly) {
            item->setGeometry(QRect(QPoint(x, y), hint));
        }
        x = nextX;
        lineHeight = qMax(lineHeight, hint.height());
    }
    return y + lineHeight - rect.y() + m.bottom();
}

// =============================================================================
// StudioFileCard
// =============================================================================

StudioFileCard::StudioFileCard(const QString &filePath,
                               const QString &displayTitle,
                               const QString &badgeText,
                               const QString &badgeTone,
                               const QString &metaLine,
                               const QString &subLine,
                               bool initiallyChecked,
                               const QString &tooltipText,
                               std::function<void()> onDoubleClick,
                               QWidget *parent)
    : QFrame(parent)
    , m_filePath(filePath)
    , m_onDoubleClick(std::move(onDoubleClick))
{
    setObjectName(QStringLiteral("StudioFileCard"));
    setFixedSize(196, 240);
    setCursor(Qt::PointingHandCursor);
    setToolTip(tooltipText);
    setProperty("cardTone", badgeTone);
    setProperty("cardChecked", initiallyChecked);

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(10, 8, 10, 8);
    lay->setSpacing(6);

    auto *topBar = new QHBoxLayout();
    topBar->setContentsMargins(0, 0, 0, 0);
    topBar->setSpacing(6);

    m_checkBox = new QCheckBox(this);
    m_checkBox->setChecked(initiallyChecked);
    m_checkBox->setCursor(Qt::PointingHandCursor);
    connect(m_checkBox, &QCheckBox::toggled, this, [this](bool checked) {
        setProperty("cardChecked", checked);
        style()->unpolish(this);
        style()->polish(this);
        update();
    });
    topBar->addWidget(m_checkBox);
    topBar->addStretch(1);

    auto *badge = new QLabel(badgeText, this);
    badge->setObjectName(QStringLiteral("StudioBadgePill"));
    badge->setProperty("tone", badgeTone);
    badge->setAlignment(Qt::AlignCenter);
    topBar->addWidget(badge);
    lay->addLayout(topBar);

    m_thumbLabel = new QLabel(this);
    m_thumbLabel->setObjectName(QStringLiteral("StudioThumbBox"));
    m_thumbLabel->setFixedSize(176, 116);
    m_thumbLabel->setAlignment(Qt::AlignCenter);
    const QString ext = QFileInfo(filePath).suffix().toUpper();
    m_thumbLabel->setText(ext.isEmpty() ? QStringLiteral("FILE") : ext);
    lay->addWidget(m_thumbLabel, 0, Qt::AlignHCenter);

    auto *titleLbl = new QLabel(displayTitle, this);
    titleLbl->setObjectName(QStringLiteral("StudioCardTitle"));
    titleLbl->setWordWrap(true);
    titleLbl->setMaximumHeight(34);
    titleLbl->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    lay->addWidget(titleLbl);

    auto *metaLbl = new QLabel(metaLine, this);
    metaLbl->setObjectName(QStringLiteral("StudioCardMeta"));
    metaLbl->setWordWrap(false);
    const QFontMetrics fm(metaLbl->font());
    metaLbl->setText(fm.elidedText(metaLine, Qt::ElideRight, 176));
    lay->addWidget(metaLbl);

    if (!subLine.isEmpty()) {
        auto *subLbl = new QLabel(subLine, this);
        subLbl->setObjectName(QStringLiteral("StudioCardSub"));
        subLbl->setWordWrap(false);
        const QFontMetrics sfm(subLbl->font());
        subLbl->setText(sfm.elidedText(subLine, Qt::ElideMiddle, 176));
        lay->addWidget(subLbl);
    }

    lay->addStretch(1);
}

void StudioFileCard::setCheckedSilent(bool checked)
{
    if (!m_checkBox) return;
    QSignalBlocker blocker(m_checkBox);
    m_checkBox->setChecked(checked);
    setProperty("cardChecked", checked);
    style()->unpolish(this);
    style()->polish(this);
    update();
}

void StudioFileCard::setThumbnailPixmap(const QPixmap &pix)
{
    if (!m_thumbLabel || pix.isNull()) return;
    m_thumbLabel->setText(QString());
    m_thumbLabel->setPixmap(pix);
}

void StudioFileCard::clearThumbnailPixmap()
{
    if (!m_thumbLabel) return;
    m_thumbLabel->setPixmap(QPixmap());
    const QString ext = QFileInfo(m_filePath).suffix().toUpper();
    m_thumbLabel->setText(ext.isEmpty() ? QStringLiteral("FILE") : ext);
}

void StudioFileCard::setOnContextMenu(std::function<void(const QPoint &)> cb)
{
    m_onContextMenu = std::move(cb);
}

void StudioFileCard::contextMenuEvent(QContextMenuEvent *event)
{
    if (m_onContextMenu) {
        m_onContextMenu(event->globalPos());
        event->accept();
        return;
    }
    QFrame::contextMenuEvent(event);
}

void StudioFileCard::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_onDoubleClick) {
        if (m_checkBox && m_checkBox->geometry().contains(event->pos())) {
            QFrame::mouseDoubleClickEvent(event);
            return;
        }
        m_onDoubleClick();
        event->accept();
        return;
    }
    QFrame::mouseDoubleClickEvent(event);
}

// =============================================================================
// StudioDuplicatesGallery
// =============================================================================

StudioDuplicatesGallery::StudioDuplicatesGallery(QWidget *parent)
    : QWidget(parent)
    , m_aliveFlag(std::make_shared<std::atomic<bool>>(true))
    , m_thumbGeneration(std::make_shared<std::atomic<uint64_t>>(0))
{
    auto *rootLay = new QVBoxLayout(this);
    rootLay->setContentsMargins(0, 0, 0, 0);
    rootLay->setSpacing(0);

    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setObjectName(QStringLiteral("StudioGalleryScroll"));
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_container = new QWidget(m_scrollArea);
    m_container->setObjectName(QStringLiteral("StudioGalleryCanvas"));
    auto *contLay = new QVBoxLayout(m_container);
    contLay->setContentsMargins(2, 2, 6, 12);
    contLay->setSpacing(12);

    m_lblEmpty = new QLabel(m_container);
    m_lblEmpty->setObjectName(QStringLiteral("StudioEmptyHint"));
    m_lblEmpty->setAlignment(Qt::AlignCenter);
    m_lblEmpty->setWordWrap(true);
    m_lblEmpty->setMinimumHeight(180);
    contLay->addWidget(m_lblEmpty);

    m_scrollArea->setWidget(m_container);
    // Auto-load the next batch of duplicate groups smoothly when scrolling near the bottom
    if (QScrollBar *vbar = m_scrollArea->verticalScrollBar()) {
        connect(vbar, &QScrollBar::valueChanged, this, [this, vbar](int val) {
            if (m_renderedGroups < m_groups.size() && vbar->maximum() > 0 && val >= vbar->maximum() - 260) {
                appendNextBatch();
            }
        });
    }
    rootLay->addWidget(m_scrollArea, 1);
}

StudioDuplicatesGallery::~StudioDuplicatesGallery()
{
    if (m_aliveFlag) m_aliveFlag->store(false, std::memory_order_release);
    if (m_thumbGeneration) m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
}

void StudioDuplicatesGallery::setBaseFolder(const QString &folderPath)
{
    m_baseFolder = folderPath;
}

void StudioDuplicatesGallery::cancelThumbnailLoads()
{
    if (m_thumbGeneration) m_thumbGeneration->fetch_add(1, std::memory_order_relaxed);
}

void StudioDuplicatesGallery::setEmptyText(const QString &text)
{
    if (m_lblEmpty) m_lblEmpty->setText(text);
}

void StudioDuplicatesGallery::setThumbnailsHidden(bool hidden)
{
    if (m_hideThumbnails == hidden) return;
    m_hideThumbnails = hidden;
    if (hidden) {
        cancelThumbnailLoads();
        for (const QPointer<StudioFileCard> &card : m_cards) {
            if (card) card->clearThumbnailPixmap();
        }
    } else {
        QStringList paths;
        paths.reserve(m_cards.size());
        for (const QPointer<StudioFileCard> &card : m_cards) {
            if (card) paths.append(card->filePath());
        }
        requestThumbnailsForPaths(paths);
    }
}

void StudioDuplicatesGallery::clear(const QString &emptyText)
{
    cancelThumbnailLoads();
    m_groups.clear();
    m_activeCards.clear();
    m_cards.clear();
    m_checkedPaths.clear();
    m_renderedGroups = 0;
    m_btnLoadMore = nullptr;

    if (!m_container) return;
    m_container->setUpdatesEnabled(false);
    if (auto *lay = qobject_cast<QVBoxLayout *>(m_container->layout())) {
        for (int i = lay->count() - 1; i >= 0; --i) {
            QLayoutItem *it = lay->itemAt(i);
            if (it && it->widget() == m_lblEmpty) continue;
            if (QLayoutItem *taken = lay->takeAt(i)) {
                if (QWidget *w = taken->widget()) w->deleteLater();
                delete taken;
            }
        }
    }
    if (m_lblEmpty) {
        if (!emptyText.isEmpty()) m_lblEmpty->setText(emptyText);
        m_lblEmpty->show();
    }
    m_container->setUpdatesEnabled(true);
    emit checkedCountChanged(0);
}

void StudioDuplicatesGallery::setGroups(const QList<DuplicateGroup> &groups,
                                        const QString &emptyText,
                                        bool autoCheckFuzzy)
{
    const QList<DuplicateGroup> incoming = groups;
    clear(emptyText);
    m_groups = incoming;

    if (groups.isEmpty()) {
        if (m_lblEmpty) {
            m_lblEmpty->setText(emptyText.isEmpty()
                ? tr("No duplicates or equivalents found in this folder.")
                : emptyText);
            m_lblEmpty->show();
        }
        return;
    }

    if (m_lblEmpty) m_lblEmpty->hide();

    // Pre-populate checked duplicate paths for 100% Exact and certified SamePhoto copies
    // (plus fuzzy groups when explicitly requested, e.g. intra-album Audio duplicates).
    m_checkedPaths.clear();
    for (const DuplicateGroup &g : m_groups) {
        const bool isCertifiedCopy = (g.kind == DuplicateKind::Exact || g.kind == DuplicateKind::SamePhoto);
        if (!isCertifiedCopy && !autoCheckFuzzy) continue;
        bool anyKept = false;
        for (const DuplicateItem &d : g.items) {
            if (d.recommendedKeep) { anyKept = true; break; }
        }
        for (int i = 0; i < g.items.size(); ++i) {
            const DuplicateItem &d = g.items.at(i);
            const bool keep = d.recommendedKeep || (!anyKept && i == 0);
            if (!keep && !d.path.isEmpty()) {
                m_checkedPaths.insert(d.path);
            }
        }
    }

    appendNextBatch();
    emit groupCountChanged(m_groups.size());
}

void StudioDuplicatesGallery::selectRecommended(bool includeSimilar)
{
    m_checkedPaths.clear();
    for (const DuplicateGroup &g : m_groups) {
        const bool isCertifiedCopy = (g.kind == DuplicateKind::Exact || g.kind == DuplicateKind::SamePhoto);
        if (!isCertifiedCopy && !includeSimilar) continue;
        bool anyKept = false;
        for (const DuplicateItem &d : g.items) {
            if (d.recommendedKeep) { anyKept = true; break; }
        }
        for (int i = 0; i < g.items.size(); ++i) {
            const DuplicateItem &d = g.items.at(i);
            const bool keep = d.recommendedKeep || (!anyKept && i == 0);
            if (!keep && !d.path.isEmpty()) {
                m_checkedPaths.insert(d.path);
            }
        }
    }
    for (const QPointer<StudioFileCard> &card : m_cards) {
        if (card) {
            card->setCheckedSilent(m_checkedPaths.contains(card->filePath()));
        }
    }
    emit checkedCountChanged(checkedCount());
}

void StudioDuplicatesGallery::deselectAll()
{
    m_checkedPaths.clear();
    for (const QPointer<StudioFileCard> &card : m_cards) {
        if (card) {
            card->setCheckedSilent(false);
        }
    }
    emit checkedCountChanged(0);
}

void StudioDuplicatesGallery::appendNextBatch()
{
    auto *rootLay = m_container ? qobject_cast<QVBoxLayout *>(m_container->layout()) : nullptr;
    if (!rootLay || m_renderedGroups >= m_groups.size()) return;

    m_container->setUpdatesEnabled(false);

    if (m_btnLoadMore) {
        rootLay->removeWidget(m_btnLoadMore);
        m_btnLoadMore->deleteLater();
        m_btnLoadMore = nullptr;
    }
    for (int i = rootLay->count() - 1; i >= 0; --i) {
        QLayoutItem *it = rootLay->itemAt(i);
        if (it && it->spacerItem()) {
            delete rootLay->takeAt(i);
        }
    }

    auto kindLabel = [this](DuplicateKind k) -> QString {
        switch (k) {
        case DuplicateKind::Exact:         return tr("Exact");
        case DuplicateKind::SamePhoto:     return tr("Same Photo");
        case DuplicateKind::DocumentText:  return tr("Document");
        case DuplicateKind::AudioVideo:    return tr("Media");
        case DuplicateKind::SimilarImage:  return tr("Similar Shots");
        case DuplicateKind::ArchiveFolder: return tr("Archive");
        }
        return QString();
    };

    constexpr int kDupBatchSize = 25;
    const int endIdx = qMin(m_groups.size(), m_renderedGroups + kDupBatchSize);
    QStringList thumbPaths;

    for (int idx = m_renderedGroups; idx < endIdx; ++idx) {
        const DuplicateGroup &g = m_groups.at(idx);

        QStringList groupFilePaths;
        groupFilePaths.reserve(g.items.size());
        for (const DuplicateItem &d : g.items) {
            if (!QFileInfo(d.path).isDir()) groupFilePaths.append(d.path);
        }

        auto *groupCard = new QFrame(m_container);
        groupCard->setObjectName(QStringLiteral("StudioGroupCard"));
        auto *gLay = new QVBoxLayout(groupCard);
        gLay->setContentsMargins(14, 12, 14, 14);
        gLay->setSpacing(10);

        auto *hdrRow = new QHBoxLayout();
        hdrRow->setContentsMargins(0, 0, 0, 0);
        hdrRow->setSpacing(8);

        auto *kindPill = new QLabel(kindLabel(g.kind), groupCard);
        kindPill->setObjectName(QStringLiteral("StudioKindPill"));
        hdrRow->addWidget(kindPill);

        auto *titleLbl = new QLabel(g.title, groupCard);
        titleLbl->setObjectName(QStringLiteral("StudioGroupTitle"));
        hdrRow->addWidget(titleLbl);

        if (!g.detail.isEmpty()) {
            auto *detLbl = new QLabel(g.detail, groupCard);
            detLbl->setObjectName(QStringLiteral("StudioGroupMeta"));
            hdrRow->addWidget(detLbl, 1);
        } else {
            hdrRow->addStretch(1);
        }

        // Compact "Ignore" button to dismiss false-positive or intentionally kept groups from this session
        QStringList groupAllPaths;
        groupAllPaths.reserve(g.items.size());
        for (const DuplicateItem &d : g.items) {
            if (!d.path.isEmpty()) groupAllPaths.append(d.path);
        }
        auto *btnIgnore = new QPushButton(tr("Ignore"), groupCard);
        btnIgnore->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        btnIgnore->setCursor(Qt::PointingHandCursor);
        btnIgnore->setFixedHeight(24);
        btnIgnore->setToolTip(tr("Keep all files in this group and hide it from the current duplicate list"));
        connect(btnIgnore, &QPushButton::clicked, this, [this, groupCard, groupAllPaths]() {
            const QSet<QString> pathSet(groupAllPaths.cbegin(), groupAllPaths.cend());
            for (const QString &p : groupAllPaths) {
                m_checkedPaths.remove(p);
                // Synchronize any sibling cards referencing the same path in other visible groups
                const auto siblings = m_activeCards.values(p);
                for (const QPointer<StudioFileCard> &sib : siblings) {
                    if (sib && (!groupCard || !groupCard->isAncestorOf(sib))) {
                        sib->setCheckedSilent(false);
                    }
                }
            }
            for (int i = 0; i < m_groups.size(); ++i) {
                const DuplicateGroup &cand = m_groups.at(i);
                if (cand.items.size() == groupAllPaths.size()) {
                    bool match = true;
                    for (const DuplicateItem &ci : cand.items) {
                        if (!pathSet.contains(ci.path)) { match = false; break; }
                    }
                    if (match) {
                        m_groups.removeAt(i);
                        if (i < m_renderedGroups) --m_renderedGroups;
                        break;
                    }
                }
            }
            if (groupCard) {
                groupCard->hide();
                groupCard->deleteLater();
            }
            const int remaining = m_groups.size() - m_renderedGroups;
            if (m_btnLoadMore) {
                if (remaining > 0) {
                    m_btnLoadMore->setText(tr("Show More Groups (%1 remaining)").arg(remaining));
                } else {
                    m_btnLoadMore->hide();
                }
            }
            if (m_groups.isEmpty() && m_lblEmpty) {
                m_lblEmpty->setText(tr("No duplicates remaining."));
                m_lblEmpty->show();
            } else if (m_renderedGroups == 0 && !m_groups.isEmpty()) {
                appendNextBatch();
            }
            emit checkedCountChanged(checkedCount());
            emit groupCountChanged(m_groups.size());
        });
        hdrRow->addWidget(btnIgnore);

        gLay->addLayout(hdrRow);

        auto *cardsHost = new QWidget(groupCard);
        cardsHost->setObjectName(QStringLiteral("StudioGroupCardsHost"));
        QSizePolicy cardsSp(QSizePolicy::Expanding, QSizePolicy::Preferred);
        cardsSp.setHeightForWidth(true);
        cardsHost->setSizePolicy(cardsSp);
        auto *flow = new StudioFlowLayout(cardsHost, 0, 12, 12);

        // Safe Trash-Selection invariant: Checked = move to Trash, Unchecked = KEEP.
        // At least 1 file in every duplicate group MUST always remain unchecked.
        auto groupCards = std::make_shared<QVector<QPointer<StudioFileCard>>>();
        groupCards->reserve(g.items.size());

        for (const DuplicateItem &d : g.items) {
            const bool isKeep = d.recommendedKeep;
            const bool trashByDefault = m_checkedPaths.contains(d.path);
            const QString badgeText = isKeep ? tr("★ Keep") : tr("Duplicate");
            const QString badgeTone = isKeep ? QStringLiteral("keep") : QStringLiteral("danger");
            const QString sizeStr = FolderStudioEngine::formatBytes(d.sizeBytes);
            const QString metaLine = d.qualitySummary.isEmpty()
                ? sizeStr
                : QStringLiteral("%1 • %2").arg(sizeStr, d.qualitySummary);
            const QString relPath = relativeDisplayPath(d.path);
            const QString subLine = (relPath != d.fileName) ? relPath : QString();
            const QString tooltip = QStringLiteral("%1\n%2\n%3\n%4")
                .arg(d.path, metaLine,
                     tr("Checked = move to Trash (at least one file per group must stay unchecked/kept)."),
                     tr("Double-click to preview and compare this group"));

            const QString itemPath = d.path;
            auto *card = new StudioFileCard(
                itemPath,
                d.fileName,
                badgeText,
                badgeTone,
                metaLine,
                subLine,
                trashByDefault,
                tooltip,
                [this, itemPath, groupFilePaths]() {
                    if (!itemPath.isEmpty()) emit previewFileRequested(itemPath, groupFilePaths);
                },
                cardsHost);

            if (QCheckBox *chk = card->checkBox()) {
                chk->setToolTip(tr("Checked = move to Trash (at least one file per group must stay unchecked)"));
                connect(chk, &QCheckBox::toggled, this, [this, card, itemPath, groupCards](bool checked) {
                    if (checked) {
                        int keptInGroup = 0;
                        for (const QPointer<StudioFileCard> &gc : *groupCards) {
                            if (gc && !gc->isChecked()) ++keptInGroup;
                        }
                        // Also verify across all groups sharing this path that none would end up with 0 kept files
                        bool violatesAnyGroup = (keptInGroup == 0);
                        if (!violatesAnyGroup && !itemPath.isEmpty()) {
                            for (const DuplicateGroup &g : m_groups) {
                                bool containsPath = false;
                                int keptAfter = 0;
                                for (const DuplicateItem &d : g.items) {
                                    if (d.path == itemPath) {
                                        containsPath = true;
                                    } else if (!m_checkedPaths.contains(d.path)) {
                                        ++keptAfter;
                                    }
                                }
                                if (containsPath && keptAfter == 0) {
                                    violatesAnyGroup = true;
                                    break;
                                }
                            }
                        }
                        if (violatesAnyGroup) {
                            card->setCheckedSilent(false);
                            emit statusMessageRequested(
                                tr("At least one file per duplicate group must remain unchecked (kept)."));
                            return;
                        }
                        if (!itemPath.isEmpty()) m_checkedPaths.insert(itemPath);
                    } else {
                        m_checkedPaths.remove(itemPath);
                    }
                    // Keep sibling cards representing the same file path in other groups synchronized
                    if (!itemPath.isEmpty()) {
                        const auto siblings = m_activeCards.values(itemPath);
                        for (const QPointer<StudioFileCard> &sib : siblings) {
                            if (sib && sib != card) {
                                sib->setCheckedSilent(checked);
                            }
                        }
                    }
                    emit checkedCountChanged(checkedCount());
                });
            }

            QPointer<StudioFileCard> safeCard(card);
            card->setOnContextMenu([this, safeCard, itemPath, groupFilePaths](const QPoint &globalPos) {
                if (!safeCard) return;
                QMenu menu(this);
                const bool willTrash = safeCard->isChecked();
                QAction *actInfo = menu.addAction(willTrash
                    ? tr("Planned action: Move to Trash (Duplicate)")
                    : tr("Planned action: Keep this file"));
                actInfo->setEnabled(false);
                menu.addSeparator();
                menu.addAction(tr("Preview File"), this, [this, itemPath, groupFilePaths]() {
                    if (!itemPath.isEmpty()) emit previewFileRequested(itemPath, groupFilePaths);
                });
                menu.addAction(tr("Open Containing Folder"), this, [itemPath]() {
                    const QString dir = QFileInfo(itemPath).absolutePath();
                    if (!dir.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
                });
                menu.addAction(tr("Copy File Path"), this, [itemPath]() {
                    if (QClipboard *cb = QGuiApplication::clipboard()) cb->setText(itemPath);
                });
                menu.addSeparator();
                menu.addAction(willTrash ? tr("Keep This File (Uncheck)") : tr("Mark for Trash (Check)"), this, [safeCard]() {
                    if (safeCard && safeCard->checkBox()) safeCard->checkBox()->toggle();
                });
                menu.exec(globalPos);
            });

            flow->addWidget(card);
            groupCards->append(card);
            m_cards.append(card);
            m_activeCards.insert(itemPath, card);
            thumbPaths.append(itemPath);
        }

        gLay->addWidget(cardsHost);
        rootLay->addWidget(groupCard);
    }

    m_renderedGroups = endIdx;

    const int remaining = m_groups.size() - m_renderedGroups;
    if (remaining > 0) {
        m_btnLoadMore = new QPushButton(
            tr("Show More Groups (%1 remaining)").arg(remaining), m_container);
        m_btnLoadMore->setObjectName(QStringLiteral("StudioSecondaryBtn"));
        m_btnLoadMore->setCursor(Qt::PointingHandCursor);
        m_btnLoadMore->setFixedHeight(34);
        connect(m_btnLoadMore, &QPushButton::clicked, this, &StudioDuplicatesGallery::appendNextBatch);
        rootLay->addWidget(m_btnLoadMore, 0, Qt::AlignHCenter);
    }

    rootLay->addStretch(1);
    m_container->setUpdatesEnabled(true);
    m_container->updateGeometry();

    emit checkedCountChanged(checkedCount());
    if (!m_hideThumbnails) {
        requestThumbnailsForPaths(thumbPaths);
    }
}

int StudioDuplicatesGallery::checkedCount() const
{
    return m_checkedPaths.size();
}

QStringList StudioDuplicatesGallery::safeCheckedPathsToTrash() const
{
    QStringList toTrash;
    for (const DuplicateGroup &g : m_groups) {
        int keptInGroup = 0;
        for (const DuplicateItem &d : g.items) {
            if (!m_checkedPaths.contains(d.path)) ++keptInGroup;
        }
        if (keptInGroup == 0) continue; // Safety backstop: never trash all files in a group
        for (const DuplicateItem &d : g.items) {
            if (m_checkedPaths.contains(d.path) && !d.path.isEmpty() && !toTrash.contains(d.path)) {
                toTrash.append(d.path);
            }
        }
    }
    return toTrash;
}

bool StudioDuplicatesGallery::removeFilePath(const QString &canonicalPath)
{
    const QString cleanTarget = QDir::cleanPath(canonicalPath);
    const QSet<QString> prevChecked = m_checkedPaths;
    bool changed = false;
    for (int g = m_groups.size() - 1; g >= 0; --g) {
        auto &items = m_groups[g].items;
        for (int i = items.size() - 1; i >= 0; --i) {
            const QString cleanItem = QDir::cleanPath(items.at(i).path);
            if (items.at(i).path == canonicalPath || cleanItem == cleanTarget) {
                items.removeAt(i);
                changed = true;
            }
        }
        if (items.size() < 2) {
            m_groups.removeAt(g);
            changed = true;
        } else {
            // Ensure a valid recommendedKeep item still exists after external removal
            bool anyKeep = false;
            for (const DuplicateItem &d : items) {
                if (d.recommendedKeep) { anyKeep = true; break; }
            }
            if (!anyKeep) {
                items[0].recommendedKeep = true;
            }
        }
    }
    if (changed) {
        setGroups(m_groups);
        // Preserve user's prior manual check selections across unaffected groups (ensuring >= 1 kept per group
        // and never checking a newly-promoted recommendedKeep item)
        QSet<QString> restoredChecked;
        for (const DuplicateGroup &g : m_groups) {
            int checkedInGroup = 0;
            for (const DuplicateItem &d : g.items) {
                if (d.recommendedKeep) continue;
                if (prevChecked.contains(d.path) && checkedInGroup < g.items.size() - 1) {
                    restoredChecked.insert(d.path);
                    ++checkedInGroup;
                }
            }
        }
        m_checkedPaths = restoredChecked;
        for (const QPointer<StudioFileCard> &card : m_cards) {
            if (card) {
                card->setCheckedSilent(m_checkedPaths.contains(card->filePath()));
            }
        }
        emit checkedCountChanged(checkedCount());
    }
    return changed;
}

void StudioDuplicatesGallery::requestThumbnailsForPaths(const QStringList &paths)
{
    if (paths.isEmpty() || m_hideThumbnails) return;

    QStringList missing;
    QSet<QString> seen;
    for (const QString &p : paths) {
        if (p.isEmpty() || seen.contains(p)) continue;
        seen.insert(p);
        auto it = m_thumbCache.constFind(p);
        if (it != m_thumbCache.constEnd() && !it.value().isNull()) {
            applyThumbnailToCards(p, it.value());
        } else {
            missing.append(p);
        }
    }
    if (missing.isEmpty()) return;

    // Use the current generation without incrementing so loading batch 2 does not cancel batch 1 thumbnails;
    // cancelThumbnailLoads() increments m_thumbGeneration on clear/folder-change/hide.
    const uint64_t gen = m_thumbGeneration->load(std::memory_order_relaxed);
    auto genPtr = m_thumbGeneration;
    auto alive = m_aliveFlag;
    StudioDuplicatesGallery *rawSelf = this;

    QThreadPool::globalInstance()->start([rawSelf, alive, genPtr, gen, missing]() {
        constexpr int kMaxThumbCacheEntries = 400;
        const QSize thumbSize(170, 110);
        for (const QString &path : missing) {
            if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) return;
            QImage img = renderStudioThumbnail(path, thumbSize);
            if (img.isNull()) continue;
            if (QCoreApplication *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [rawSelf, alive, genPtr, gen, path, img]() {
                    if (!alive->load(std::memory_order_acquire) || genPtr->load(std::memory_order_relaxed) != gen) return;
                    if (rawSelf->m_hideThumbnails) return;
                    const QPixmap pix = QPixmap::fromImage(img);
                    if (rawSelf->m_thumbCache.size() >= kMaxThumbCacheEntries) {
                        rawSelf->m_thumbCache.clear();
                    }
                    rawSelf->m_thumbCache.insert(path, pix);
                    rawSelf->applyThumbnailToCards(path, pix);
                }, Qt::QueuedConnection);
            }
        }
    });
}

void StudioDuplicatesGallery::applyThumbnailToCards(const QString &filePath, const QPixmap &pixmap)
{
    const auto cards = m_activeCards.values(filePath);
    for (const QPointer<StudioFileCard> &card : cards) {
        if (card) card->setThumbnailPixmap(pixmap);
    }
}

QString StudioDuplicatesGallery::relativeDisplayPath(const QString &fullPath) const
{
    if (m_baseFolder.isEmpty()) return fullPath;
    const QString rel = QDir(m_baseFolder).relativeFilePath(fullPath);
    return rel.startsWith(QStringLiteral("..")) ? fullPath : rel;
}
