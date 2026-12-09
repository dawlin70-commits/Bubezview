#include "filmstrip_widget.h"
#include "theme_manager.h"
#include <QVBoxLayout>
#include <QFileInfo>
#include <QFileIconProvider>
#include <QImageReader>
#include "plugin_manager.h"
#include <QScrollBar>

// ============================================================================
// FilmstripWidget Implementation
// ============================================================================

FilmstripWidget::FilmstripWidget(QWidget *parent)
    : QWidget(parent)
    , m_listWidget(nullptr)
    , m_currentIndex(-1)
    , m_worker(nullptr)
{
    setFixedHeight(102);
    setupUi();
}

FilmstripWidget::~FilmstripWidget()
{
    stopWorker(true);
    for (const QPointer<FilmstripWorker> &retiring : std::as_const(m_retiringWorkers)) {
        if (retiring) {
            retiring->cancel();
            retiring->wait();
        }
    }
    m_retiringWorkers.clear();
}

void FilmstripWidget::setupUi()
{
    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_listWidget = new QListWidget(this);
    m_listWidget->setViewMode(QListView::IconMode);
    m_listWidget->setFlow(QListView::LeftToRight);
    m_listWidget->setMovement(QListView::Static);
    m_listWidget->setWrapping(false);
    m_listWidget->setSpacing(6);
    m_listWidget->setIconSize(QSize(60, 48));
    m_listWidget->setGridSize(QSize(82, 88));
    m_listWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_listWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    updateTheme();

    connect(m_listWidget, &QListWidget::itemClicked, this, &FilmstripWidget::onItemClicked);

    layout->addWidget(m_listWidget);
}

void FilmstripWidget::updateTheme()
{
    if (!m_listWidget) return;
    const ThemePreset preset = ThemeManager::effectivePreset(ThemeManager::currentPreset());

    if (ThemeManager::isLight(preset)) {
        m_listWidget->setStyleSheet(
            "QListWidget {"
            "   background-color: #e2e6eb;"
            "   border: none;"
            "   border-top: 1px solid rgba(15, 23, 42, 0.12);"
            "   padding: 4px 8px;"
            "   color: #334155;"
            "   font-size: 11px;"
            "}"
            "QListWidget::item {"
            "   background-color: #f8fafc;"
            "   border: 1px solid rgba(15, 23, 42, 0.12);"
            "   border-radius: 6px;"
            "   padding: 4px;"
            "   margin: 2px;"
            "}"
            "QListWidget::item:hover {"
            "   background-color: #ffffff;"
            "   border-color: #0284c7;"
            "   color: #0f172a;"
            "}"
            "QListWidget::item:selected {"
            "   background-color: rgba(2, 132, 199, 0.14);"
            "   border: 1.8px solid #0284c7;"
            "   color: #0f172a;"
            "   font-weight: bold;"
            "}"
            "QScrollBar:horizontal {"
            "   background: #e2e6eb;"
            "   height: 6px;"
            "   margin: 0px;"
            "}"
            "QScrollBar::handle:horizontal {"
            "   background: #94a3b8;"
            "   min-width: 24px;"
            "   border-radius: 3px;"
            "}"
            "QScrollBar::handle:horizontal:hover {"
            "   background: #64748b;"
            "}"
        );
    } else if (preset == ThemePreset::ZincGray) {
        m_listWidget->setStyleSheet(
            "QListWidget {"
            "   background-color: #2b2c30;"
            "   border: none;"
            "   border-top: 1px solid rgba(255, 255, 255, 0.12);"
            "   padding: 4px 8px;"
            "   color: #d1d5db;"
            "   font-size: 11px;"
            "}"
            "QListWidget::item {"
            "   background-color: #3a3b40;"
            "   border: 1px solid rgba(255, 255, 255, 0.14);"
            "   border-radius: 6px;"
            "   padding: 4px;"
            "   margin: 2px;"
            "}"
            "QListWidget::item:hover {"
            "   background-color: #4a4b52;"
            "   border-color: rgba(255, 255, 255, 0.30);"
            "   color: #ffffff;"
            "}"
            "QListWidget::item:selected {"
            "   background-color: #585960;"
            "   border: 1.8px solid rgba(255, 255, 255, 0.65);"
            "   color: #ffffff;"
            "   font-weight: bold;"
            "}"
            "QScrollBar:horizontal {"
            "   background: #2b2c30;"
            "   height: 6px;"
            "   margin: 0px;"
            "}"
            "QScrollBar::handle:horizontal {"
            "   background: #63646c;"
            "   min-width: 24px;"
            "   border-radius: 3px;"
            "}"
            "QScrollBar::handle:horizontal:hover {"
            "   background: #787982;"
            "}"
        );
    } else {
        m_listWidget->setStyleSheet(
            "QListWidget {"
            "   background-color: #16181b;"
            "   border: none;"
            "   border-top: 1px solid #2d333b;"
            "   padding: 4px 8px;"
            "   color: #94a3b8;"
            "   font-size: 11px;"
            "}"
            "QListWidget::item {"
            "   background-color: #21252b;"
            "   border: 1px solid #333942;"
            "   border-radius: 6px;"
            "   padding: 4px;"
            "   margin: 2px;"
            "}"
            "QListWidget::item:hover {"
            "   background-color: #2c323b;"
            "   border-color: #4b5563;"
            "   color: #f1f5f9;"
            "}"
            "QListWidget::item:selected {"
            "   background-color: rgba(56, 189, 248, 0.22);"
            "   border: 1.8px solid #38bdf8;"
            "   color: #ffffff;"
            "   font-weight: bold;"
            "}"
            "QScrollBar:horizontal {"
            "   background: #16181b;"
            "   height: 6px;"
            "   margin: 0px;"
            "}"
            "QScrollBar::handle:horizontal {"
            "   background: #3e4451;"
            "   min-width: 24px;"
            "   border-radius: 3px;"
            "}"
            "QScrollBar::handle:horizontal:hover {"
            "   background: #525c6b;"
            "}"
        );
    }
}

void FilmstripWidget::stopWorker(bool waitForFinish)
{
    ++m_generation;
    if (m_worker) {
        FilmstripWorker *old = m_worker;
        m_worker = nullptr;
        old->cancel();
        disconnect(old, nullptr, this, nullptr);
        if (waitForFinish) {
            old->wait();
            delete old;
        } else {
            // Detach and self-delete asynchronously once the current file finishes,
            // avoiding synchronous QThread::wait() UI freezes on slow PDF/image decodes.
            old->setParent(nullptr);
            connect(old, &QThread::finished, old, &QObject::deleteLater);
            if (!old->isRunning()) {
                old->deleteLater();
            } else {
                m_retiringWorkers.removeIf([](const QPointer<FilmstripWorker> &w) { return w.isNull(); });
                m_retiringWorkers.append(old);
            }
        }
    }
}

void FilmstripWidget::clear()
{
    setFiles({}, -1);
}

void FilmstripWidget::setFiles(const QStringList &files, int currentIndex)
{
    if (m_fileList == files) {
        setCurrentIndex(currentIndex);
        return;
    }

    stopWorker(false);
    m_fileList = files;
    m_currentIndex = currentIndex;
    m_pathToItem.clear();
    m_listWidget->clear();

    if (files.isEmpty()) return;

    QFileIconProvider iconProvider;
    QStringList candidatesForThumbs;
    m_pathToItem.reserve(files.size());

    for (int i = 0; i < files.size(); ++i) {
        const QString &path = files.at(i);
        QFileInfo fi(path);

        // Truncate overly long file names for clean card display
        QString dispName = fi.fileName();
        if (dispName.length() > 11) {
            dispName = dispName.left(8) + "…";
        }

        QIcon initialIcon = iconProvider.icon(fi);
        QListWidgetItem *item = new QListWidgetItem(initialIcon, dispName, m_listWidget);
        item->setData(Qt::UserRole, path);
        item->setToolTip(fi.fileName());
        item->setTextAlignment(Qt::AlignHCenter | Qt::AlignBottom);
        m_pathToItem.insert(path, item);

        QString ext = fi.suffix().toLower();
        if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" ||
            ext == "bmp" || ext == "svg" || ext == "gif" || ext == "pdf") {
            candidatesForThumbs.append(path);
        }
    }

    setCurrentIndex(currentIndex);

    // Launch background thumbnail generation guarded by generation token
    if (!candidatesForThumbs.isEmpty()) {
        m_worker = new FilmstripWorker(candidatesForThumbs, this);
        const quint64 gen = m_generation;
        connect(m_worker, &FilmstripWorker::thumbnailReady, this,
                [this, gen](const QString &path, const QImage &thumb) {
                    if (gen == m_generation) {
                        onThumbnailReady(path, thumb);
                    }
                });
        m_worker->start();
    }
}

void FilmstripWidget::setCurrentIndex(int index)
{
    m_currentIndex = index;
    if (index >= 0 && index < m_listWidget->count()) {
        m_listWidget->setCurrentRow(index);
        QListWidgetItem *item = m_listWidget->item(index);
        if (item) {
            m_listWidget->scrollToItem(item, QAbstractItemView::PositionAtCenter);
        }
    }
}

bool FilmstripWidget::hasFiles() const
{
    return !m_fileList.isEmpty();
}

void FilmstripWidget::onItemClicked(QListWidgetItem *item)
{
    if (!item) return;
    QString path = item->data(Qt::UserRole).toString();
    if (!path.isEmpty()) {
        emit fileSelected(path);
    }
}

void FilmstripWidget::onThumbnailReady(const QString &filePath, const QImage &thumbnail)
{
    if (thumbnail.isNull()) return;

    QListWidgetItem *item = m_pathToItem.value(filePath, nullptr);
    if (item) {
        item->setIcon(QIcon(QPixmap::fromImage(thumbnail)));
    }
}

void FilmstripWidget::updateThumbnail(const QString &filePath, const QImage &image)
{
    if (image.isNull()) return;
    onThumbnailReady(filePath, image.scaled(120, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

// ============================================================================
// FilmstripWorker Implementation
// ============================================================================

FilmstripWorker::FilmstripWorker(const QStringList &paths, QObject *parent)
    : QThread(parent)
    , m_paths(paths)
    , m_cancelled(false)
{
}

FilmstripWorker::~FilmstripWorker()
{
    cancel();
    wait();
}

void FilmstripWorker::cancel()
{
    m_cancelled.store(true, std::memory_order_relaxed);
}

void FilmstripWorker::run()
{
    static const QStringList rasterExts = {
        "png", "jpg", "jpeg", "webp", "bmp", "gif", "svg"
    };

    for (const QString &path : m_paths) {
        if (m_cancelled.load(std::memory_order_relaxed)) break;

        QFileInfo fi(path);
        QString ext = fi.suffix().toLower();

        if (rasterExts.contains(ext)) {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            QSize sz = reader.size();
            if (sz.isValid() && sz.width() > 0 && sz.height() > 0) {
                QSize scaled = sz.scaled(120, 96, Qt::KeepAspectRatio);
                reader.setScaledSize(scaled);
                QImage img = reader.read();
                if (!img.isNull()) {
                    emit thumbnailReady(path, img);
                }
            }
        } else if (ext == "pdf") {
            QImage img = PluginManager::renderPdfThumbnail(path, 120);
            if (!img.isNull()) {
                emit thumbnailReady(path, img.scaled(120, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            }
        }
    }
}
