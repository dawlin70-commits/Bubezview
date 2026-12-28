/**
 * @file video_tag_dialog.cpp
 * @brief Implementation of the hybrid Spotlight + full-width Media Card
 *        VideoTagDialog with a floating auto-closing Wikipedia results popup.
 */

#include "video_tag_dialog.h"
#include "core/services/theme_manager.h"

#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QDesktopServices>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QStyledItemDelegate>
#include <QTextDocumentFragment>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <algorithm>

namespace {

constexpr int kRolePageTitle = Qt::UserRole;
constexpr int kRoleLang      = Qt::UserRole + 1;
constexpr int kRoleSubtitle  = Qt::UserRole + 2;

/**
 * @brief Renders a crisp monochrome magnifying glass QIcon for the Spotlight bar.
 */
QIcon createSearchIcon(const QColor &color)
{
    QPixmap pm(16, 16);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.drawEllipse(QRectF(2.2, 2.2, 8.2, 8.2));
    p.drawLine(QPointF(9.4, 9.4), QPointF(13.6, 13.6));
    return QIcon(pm);
}

/**
 * @class WikiResultCardDelegate
 * @brief Custom delegate painting each floating Wikipedia search result row
 *        with bold title, 1-line muted subtitle, blue selection highlight, and
 *        a right-aligned checkmark when selected.
 */
class WikiResultCardDelegate : public QStyledItemDelegate
{
public:
    explicit WikiResultCardDelegate(QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
    {}

    void setDarkPalette(bool dark) { m_dark = dark; }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        Q_UNUSED(index);
        return QSize(option.rect.width(), 54);
    }

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        const bool selected = (option.state & QStyle::State_Selected);
        const bool hovered  = (option.state & QStyle::State_MouseOver);

        QRectF rowRect = QRectF(option.rect).adjusted(2.0, 2.0, -2.0, -2.0);

        if (selected) {
            QPainterPath path;
            path.addRoundedRect(rowRect, 8.0, 8.0);
            painter->fillPath(path, m_dark ? QColor(59, 130, 246, 42) : QColor(59, 130, 246, 26));
            // Subtle blue left accent bar
            QRectF bar(rowRect.left() + 1.0, rowRect.top() + 7.0, 3.0, rowRect.height() - 14.0);
            QPainterPath barPath;
            barPath.addRoundedRect(bar, 1.5, 1.5);
            painter->fillPath(barPath, QColor(QStringLiteral("#4a86ff")));
        } else if (hovered) {
            QPainterPath path;
            path.addRoundedRect(rowRect, 8.0, 8.0);
            painter->fillPath(path, m_dark ? QColor(255, 255, 255, 16) : QColor(15, 23, 42, 12));
        }

        const qreal rightPad = selected ? 34.0 : 12.0;
        const QRectF textArea = rowRect.adjusted(14.0, 6.0, -rightPad, -6.0);

        const QString title    = index.data(kRolePageTitle).toString();
        const QString subtitle = index.data(kRoleSubtitle).toString();

        QFont titleFont = option.font;
        titleFont.setPixelSize(13);
        titleFont.setWeight(QFont::DemiBold);

        QFont subFont = option.font;
        subFont.setPixelSize(11);
        subFont.setWeight(QFont::Normal);

        const QColor titleColor = m_dark ? QColor(QStringLiteral("#f1f5f9"))
                                         : QColor(QStringLiteral("#0f172a"));
        const QColor subColor   = m_dark ? QColor(QStringLiteral("#94a3b8"))
                                         : QColor(QStringLiteral("#475569"));

        QFontMetrics titleFm(titleFont);
        const QString elidedTitle = titleFm.elidedText(title, Qt::ElideRight, int(textArea.width()));
        painter->setFont(titleFont);
        painter->setPen(titleColor);
        painter->drawText(QRectF(textArea.left(), textArea.top(), textArea.width(), 19.0),
                          Qt::AlignLeft | Qt::AlignVCenter, elidedTitle);

        if (!subtitle.isEmpty()) {
            QFontMetrics subFm(subFont);
            const QString elidedSub = subFm.elidedText(subtitle, Qt::ElideRight, int(textArea.width()));
            painter->setFont(subFont);
            painter->setPen(subColor);
            painter->drawText(QRectF(textArea.left(), textArea.top() + 20.0, textArea.width(), 17.0),
                              Qt::AlignLeft | Qt::AlignVCenter, elidedSub);
        }

        if (selected) {
            const qreal cx = rowRect.right() - 18.0;
            const qreal cy = rowRect.center().y();
            QPainterPath check;
            check.moveTo(cx - 5.0, cy + 0.5);
            check.lineTo(cx - 1.5, cy + 4.0);
            check.lineTo(cx + 5.5, cy - 3.5);
            QPen checkPen(QColor(QStringLiteral("#4a86ff")), 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter->setPen(checkPen);
            painter->drawPath(check);
        }

        painter->restore();
    }

private:
    bool m_dark = true;
};

} // namespace

/**
 * @class PosterPreviewWidget
 * @brief Tall 2:3 movie/series poster preview card aligned to the 3 metadata rows.
 */
class PosterPreviewWidget : public QWidget
{
    Q_OBJECT

public:
    explicit PosterPreviewWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setFixedSize(116, 174);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override { return QSize(116, 174); }
    QSize minimumSizeHint() const override { return QSize(116, 174); }

    void setPoster(const QPixmap &pm)
    {
        m_poster = pm;
        update();
    }

    QPixmap poster() const { return m_poster; }
    void setDarkPalette(bool dark) { m_dark = dark; update(); }
    void setPlaceholderText(const QString &text) { m_placeholder = text; update(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath clip;
        clip.addRoundedRect(r, 10.0, 10.0);

        const QColor bg = m_dark ? QColor(255, 255, 255, 10) : QColor(15, 23, 42, 8);
        const QColor border = m_dark ? QColor(255, 255, 255, 26) : QColor(15, 23, 42, 24);

        p.fillPath(clip, bg);

        if (!m_poster.isNull()) {
            p.save();
            p.setClipPath(clip);
            const QPixmap scaled = m_poster.scaled(size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
            const int sx = (scaled.width() - width()) / 2;
            const int sy = (scaled.height() - height()) / 2;
            p.drawPixmap(0, 0, scaled, sx, sy, width(), height());
            p.restore();
        } else {
            const QColor muted = m_dark ? QColor(QStringLiteral("#64748b"))
                                        : QColor(QStringLiteral("#94a3b8"));
            p.setPen(QPen(muted, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            const QRectF frameRect(37.0, 54.0, 38.0, 28.0);
            p.drawRoundedRect(frameRect, 5.0, 5.0);

            QPainterPath tri;
            tri.moveTo(52.5, 62.0);
            tri.lineTo(52.5, 74.0);
            tri.lineTo(63.0, 68.0);
            tri.closeSubpath();
            p.setBrush(muted);
            p.setPen(Qt::NoPen);
            p.drawPath(tri);

            QFont f = font();
            f.setPixelSize(11);
            f.setWeight(QFont::Normal);
            p.setFont(f);
            p.setPen(muted);
            p.drawText(QRectF(6.0, 92.0, width() - 12.0, 22.0),
                       Qt::AlignHCenter | Qt::AlignTop,
                       m_placeholder);
        }

        p.setPen(QPen(border, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawPath(clip);
    }

private:
    QPixmap m_poster;
    QString m_placeholder = QStringLiteral("Poster");
    bool m_dark = true;
};

/**
 * @class VideoToggleSwitch
 * @brief Self-contained capsule toggle switch (iOS/macOS style).
 */
class VideoToggleSwitch : public QAbstractButton
{
    Q_OBJECT
    Q_PROPERTY(qreal thumbPos READ thumbPos WRITE setThumbPos)

public:
    explicit VideoToggleSwitch(QWidget *parent = nullptr)
        : QAbstractButton(parent)
    {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFixedSize(38, 21);
        m_anim = new QPropertyAnimation(this, "thumbPos", this);
        m_anim->setDuration(140);
        m_anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(this, &QAbstractButton::toggled, this, [this](bool on) {
            m_anim->stop();
            m_anim->setStartValue(m_thumbPos);
            m_anim->setEndValue(on ? 1.0 : 0.0);
            m_anim->start();
        });
    }

    qreal thumbPos() const { return m_thumbPos; }
    void setThumbPos(qreal p) { m_thumbPos = p; update(); }
    void setDarkPalette(bool dark) { m_dark = dark; update(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setOpacity(isEnabled() ? 1.0 : 0.42);

        const QRectF trackRect(0.5, 0.5, width() - 1.0, height() - 1.0);
        const qreal radius = trackRect.height() / 2.0;

        const QColor trackColor = isChecked()
            ? QColor(QStringLiteral("#4a86ff"))
            : (m_dark ? QColor(QStringLiteral("#3f4654")) : QColor(QStringLiteral("#cbd5e1")));

        p.setPen(Qt::NoPen);
        p.setBrush(trackColor);
        p.drawRoundedRect(trackRect, radius, radius);

        const qreal margin = 3.0;
        const qreal knobD  = height() - 2.0 * margin;
        const qreal minX   = margin;
        const qreal maxX   = width() - margin - knobD;
        const qreal knobX  = minX + (maxX - minX) * m_thumbPos;

        p.setBrush(Qt::white);
        p.drawEllipse(QRectF(knobX, margin, knobD, knobD));
    }

private:
    qreal m_thumbPos = 0.0;
    bool m_dark = true;
    QPropertyAnimation *m_anim = nullptr;
};

// =============================================================================
// VideoTagDialog Implementation
// =============================================================================

VideoTagDialog::VideoTagDialog(const QList<VideoEntry> &entries, QWidget *parent)
    : FramelessDialog(parent)
    , m_entries(entries)
    , m_searchGen(std::make_shared<uint64_t>(0))
    , m_summaryGen(std::make_shared<uint64_t>(0))
    , m_posterGen(std::make_shared<uint64_t>(0))
{
    setDialogTitle(tr("Video Tags"));
    setIconVisible(false);
    setResizable(true);
    setMinimumSize(690, 585);
    resize(750, 600);

    m_netMgr = new QNetworkAccessManager(this);

    buildUi();
    updateThemeStyles();

    if (!m_entries.isEmpty()) {
        loadEntryIntoFields(0);
    }
}

void VideoTagDialog::buildUi()
{
    QVBoxLayout *root = contentLayout();
    root->setContentsMargins(6, 0, 6, 2);
    root->setSpacing(12);

    // =========================================================================
    // Header File Switcher (multi-file: 1/3 + ‹ › + dropdown; single: file pill)
    // =========================================================================
    if (m_entries.size() > 1) {
        m_headerSwitcher = new QWidget(headerBar());
        m_headerSwitcher->setObjectName(QStringLiteral("VideoTagHeaderSwitcher"));
        m_headerSwitcher->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
        auto *swLay = new QHBoxLayout(m_headerSwitcher);
        swLay->setContentsMargins(0, 0, 0, 0);
        swLay->setSpacing(6);

        m_lblCounter = new QLabel(QStringLiteral("1 / %1").arg(m_entries.size()), m_headerSwitcher);
        m_lblCounter->setFixedHeight(28);
        m_lblCounter->setAlignment(Qt::AlignCenter);
        m_lblCounter->setToolTip(tr("Selected video index"));

        m_btnPrev = new QPushButton(QStringLiteral("‹"), m_headerSwitcher);
        m_btnPrev->setFixedSize(28, 30);
        m_btnPrev->setCursor(Qt::PointingHandCursor);
        m_btnPrev->setAutoDefault(false);
        m_btnPrev->setDefault(false);
        m_btnPrev->setToolTip(tr("Previous video"));
        connect(m_btnPrev, &QPushButton::clicked, this, &VideoTagDialog::onPrevVideo);

        m_btnNext = new QPushButton(QStringLiteral("›"), m_headerSwitcher);
        m_btnNext->setFixedSize(28, 30);
        m_btnNext->setCursor(Qt::PointingHandCursor);
        m_btnNext->setAutoDefault(false);
        m_btnNext->setDefault(false);
        m_btnNext->setToolTip(tr("Next video"));
        connect(m_btnNext, &QPushButton::clicked, this, &VideoTagDialog::onNextVideo);

        m_comboTarget = new QComboBox(m_headerSwitcher);
        m_comboTarget->setCursor(Qt::PointingHandCursor);
        m_comboTarget->setMinimumWidth(220);
        m_comboTarget->setMaximumWidth(340);
        m_comboTarget->setFixedHeight(32);
        m_comboTarget->setToolTip(tr("Click to switch video file"));
        for (const VideoEntry &e : m_entries) {
            const bool hasTags = !e.title.trimmed().isEmpty() || !e.artist.trimmed().isEmpty() ||
                                 !e.genre.trimmed().isEmpty() || !e.year.trimmed().isEmpty();
            const QString fname = QFileInfo(e.path).fileName();
            const QString label = hasTags ? QStringLiteral("🏷 %1").arg(fname) : fname;
            m_comboTarget->addItem(label, e.path);
        }
        connect(m_comboTarget, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, &VideoTagDialog::onTargetChanged);

        swLay->addWidget(m_lblCounter);
        swLay->addWidget(m_btnPrev);
        swLay->addWidget(m_btnNext);
        swLay->addWidget(m_comboTarget);
    } else if (!m_entries.isEmpty()) {
        m_lblSingleFile = new QLabel(QFileInfo(m_entries.first().path).fileName(), headerBar());
        m_lblSingleFile->setMaximumWidth(360);
        m_lblSingleFile->setFixedHeight(30);
        m_lblSingleFile->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    }

    m_headerDivider = new QFrame(this);
    m_headerDivider->setFrameShape(QFrame::HLine);
    m_headerDivider->setFixedHeight(1);
    root->addWidget(m_headerDivider);

    // =========================================================================
    // Top Spotlight Wikipedia Search Bar (single compact row, zero permanent list space)
    // =========================================================================
    m_spotlightBar = new QFrame(this);
    m_spotlightBar->setObjectName(QStringLiteral("WikiSpotlightBar"));
    m_spotlightBar->setFixedHeight(44);
    auto *spotLay = new QHBoxLayout(m_spotlightBar);
    spotLay->setContentsMargins(6, 5, 6, 5);
    spotLay->setSpacing(8);

    m_editQuery = new QLineEdit(m_spotlightBar);
    m_editQuery->setObjectName(QStringLiteral("WikiSpotlightInput"));
    m_editQuery->setFixedHeight(32);
    m_editQuery->setPlaceholderText(tr("Search movie or series on Wikipedia..."));
    connect(m_editQuery, &QLineEdit::returnPressed, this, &VideoTagDialog::onRunSearch);
    spotLay->addWidget(m_editQuery, 1);

    m_comboLang = new QComboBox(m_spotlightBar);
    m_comboLang->setFixedHeight(32);
    m_comboLang->setFixedWidth(116);
    m_comboLang->setCursor(Qt::PointingHandCursor);
    const QString sysLang = QLocale::system().name().left(2).toLower();
    const QStringList langs = {
        QStringLiteral("it"), QStringLiteral("en"),
        QStringLiteral("de"), QStringLiteral("es"), QStringLiteral("fr")
    };
    for (const QString &l : langs) {
        m_comboLang->addItem(QStringLiteral("Wikipedia %1").arg(l.toUpper()), l);
    }
    const int langIdx = m_comboLang->findData(sysLang);
    m_comboLang->setCurrentIndex(langIdx >= 0 ? langIdx : 1);
    spotLay->addWidget(m_comboLang);

    m_btnSearch = new QPushButton(tr("Search"), m_spotlightBar);
    m_btnSearch->setFixedHeight(32);
    m_btnSearch->setCursor(Qt::PointingHandCursor);
    m_btnSearch->setAutoDefault(false);
    m_btnSearch->setDefault(false);
    connect(m_btnSearch, &QPushButton::clicked, this, &VideoTagDialog::onRunSearch);
    spotLay->addWidget(m_btnSearch);

    root->addWidget(m_spotlightBar);

    // =========================================================================
    // Spacious Full-Width Movie / Series Details Card
    // =========================================================================
    m_detailsCard = new QFrame(this);
    m_detailsCard->setObjectName(QStringLiteral("VideoDetailsCard"));
    auto *cardLay = new QVBoxLayout(m_detailsCard);
    cardLay->setContentsMargins(16, 14, 16, 14);
    cardLay->setSpacing(12);

    // Card header row: section label + optional "More info on Wikipedia ↗" link
    auto *cardHeader = new QHBoxLayout();
    cardHeader->setSpacing(8);
    m_lblDetailsHeading = new QLabel(tr("MOVIE / SERIES DETAILS"), m_detailsCard);
    cardHeader->addWidget(m_lblDetailsHeading);
    cardHeader->addStretch(1);

    m_btnWikiLink = new QPushButton(tr("More info on Wikipedia ↗"), m_detailsCard);
    m_btnWikiLink->setCursor(Qt::PointingHandCursor);
    m_btnWikiLink->setAutoDefault(false);
    m_btnWikiLink->setDefault(false);
    m_btnWikiLink->setVisible(false);
    connect(m_btnWikiLink, &QPushButton::clicked, this, &VideoTagDialog::onOpenWikipediaPage);
    cardHeader->addWidget(m_btnWikiLink);
    cardLay->addLayout(cardHeader);

    auto makeFieldLabel = [this](const QString &text) {
        auto *lbl = new QLabel(text, m_detailsCard);
        lbl->setFixedHeight(16);
        m_fieldLabels.append(lbl);
        return lbl;
    };

    // Poster (2:3) + 3 spacious rows of fields right beside it
    auto *mediaRow = new QHBoxLayout();
    mediaRow->setSpacing(16);

    m_posterPreview = new PosterPreviewWidget(m_detailsCard);
    m_posterPreview->setPlaceholderText(tr("Poster"));
    mediaRow->addWidget(m_posterPreview, 0, Qt::AlignTop);

    auto *fieldsCol = new QVBoxLayout();
    fieldsCol->setSpacing(10);

    // Row 1: Title
    auto *titleGroup = new QVBoxLayout();
    titleGroup->setSpacing(3);
    titleGroup->addWidget(makeFieldLabel(tr("Title")));
    m_editTitle = new QLineEdit(m_detailsCard);
    m_editTitle->setFixedHeight(33);
    m_editTitle->setPlaceholderText(tr("Movie or series title"));
    titleGroup->addWidget(m_editTitle);
    fieldsCol->addLayout(titleGroup);

    // Row 2: Year | Genre
    auto *yearGenreRow = new QHBoxLayout();
    yearGenreRow->setSpacing(12);

    auto *yearGroup = new QVBoxLayout();
    yearGroup->setSpacing(3);
    yearGroup->addWidget(makeFieldLabel(tr("Year")));
    m_editYear = new QLineEdit(m_detailsCard);
    m_editYear->setFixedHeight(33);
    m_editYear->setFixedWidth(104);
    m_editYear->setPlaceholderText(QStringLiteral("YYYY"));
    connect(m_editYear, &QLineEdit::textEdited, this, [this]() { m_yearAutoFilled = false; });
    yearGroup->addWidget(m_editYear);

    auto *genreGroup = new QVBoxLayout();
    genreGroup->setSpacing(3);
    genreGroup->addWidget(makeFieldLabel(tr("Genre")));
    m_editGenre = new QLineEdit(m_detailsCard);
    m_editGenre->setFixedHeight(33);
    m_editGenre->setPlaceholderText(tr("e.g. Sci-Fi, Adventure"));
    connect(m_editGenre, &QLineEdit::textEdited, this, [this]() { m_genreAutoFilled = false; });
    genreGroup->addWidget(m_editGenre);

    yearGenreRow->addLayout(yearGroup, 0);
    yearGenreRow->addLayout(genreGroup, 1);
    fieldsCol->addLayout(yearGenreRow);

    // Row 3: Director | Cast / Actors (separated & spacious!)
    auto *dirCastRow = new QHBoxLayout();
    dirCastRow->setSpacing(12);

    auto *dirGroup = new QVBoxLayout();
    dirGroup->setSpacing(3);
    dirGroup->addWidget(makeFieldLabel(tr("Director")));
    m_editArtist = new QLineEdit(m_detailsCard);
    m_editArtist->setFixedHeight(33);
    m_editArtist->setPlaceholderText(tr("e.g. Andrew Stanton"));
    connect(m_editArtist, &QLineEdit::textEdited, this, [this]() { m_directorAutoFilled = false; });
    dirGroup->addWidget(m_editArtist);

    auto *castGroup = new QVBoxLayout();
    castGroup->setSpacing(3);
    castGroup->addWidget(makeFieldLabel(tr("Cast / Actors")));
    m_editCast = new QLineEdit(m_detailsCard);
    m_editCast->setFixedHeight(33);
    m_editCast->setPlaceholderText(tr("Lead actors (optional)"));
    connect(m_editCast, &QLineEdit::textEdited, this, [this]() { m_castAutoFilled = false; });
    castGroup->addWidget(m_editCast);

    dirCastRow->addLayout(dirGroup, 4);
    dirCastRow->addLayout(castGroup, 6);
    fieldsCol->addLayout(dirCastRow);

    mediaRow->addLayout(fieldsCol, 1);
    cardLay->addLayout(mediaRow);

    // Full-width editable Synopsis / Description
    auto *synopsisGroup = new QVBoxLayout();
    synopsisGroup->setSpacing(4);
    synopsisGroup->addWidget(makeFieldLabel(tr("Synopsis / Description")));
    m_editSynopsis = new QPlainTextEdit(m_detailsCard);
    m_editSynopsis->setFixedHeight(68);
    m_editSynopsis->setPlaceholderText(tr("Short plot summary or description (optional)"));
    connect(m_editSynopsis, &QPlainTextEdit::textChanged, this, [this]() {
        if (m_editSynopsis->hasFocus()) m_synopsisAutoFilled = false;
    });
    synopsisGroup->addWidget(m_editSynopsis);
    cardLay->addLayout(synopsisGroup);

    // Bottom toggles on one clean horizontal row
    auto *togglesRow = new QHBoxLayout();
    togglesRow->setSpacing(20);

    if (m_entries.size() > 1) {
        auto *applyAllPair = new QHBoxLayout();
        applyAllPair->setSpacing(8);
        m_toggleApplyAll = new VideoToggleSwitch(m_detailsCard);
        m_toggleApplyAll->setChecked(false);
        m_lblApplyAll = new QLabel(tr("Apply to all %1 videos").arg(m_entries.size()), m_detailsCard);
        m_lblApplyAll->setCursor(Qt::PointingHandCursor);
        m_lblApplyAll->installEventFilter(this);
        connect(m_toggleApplyAll, &QAbstractButton::toggled, this, [this]() {
            updateEmbedPosterAvailability();
        });
        applyAllPair->addWidget(m_toggleApplyAll);
        applyAllPair->addWidget(m_lblApplyAll);
        togglesRow->addLayout(applyAllPair);
    }

    auto *embedPair = new QHBoxLayout();
    embedPair->setSpacing(8);
    m_toggleEmbedPoster = new VideoToggleSwitch(m_detailsCard);
    m_toggleEmbedPoster->setChecked(false);
    m_lblEmbedPoster = new QLabel(tr("Embed poster (MP4 / MKV)"), m_detailsCard);
    m_lblEmbedPoster->setCursor(Qt::PointingHandCursor);
    m_lblEmbedPoster->installEventFilter(this);
    embedPair->addWidget(m_toggleEmbedPoster);
    embedPair->addWidget(m_lblEmbedPoster);
    togglesRow->addLayout(embedPair);

    togglesRow->addStretch(1);
    cardLay->addLayout(togglesRow);

    root->addWidget(m_detailsCard, 1);

    // =========================================================================
    // Anchored Bottom Footer Bar
    // =========================================================================
    m_footerDivider = new QFrame(this);
    m_footerDivider->setFrameShape(QFrame::HLine);
    m_footerDivider->setFixedHeight(1);
    root->addWidget(m_footerDivider);

    auto *footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 2, 0, 0);
    footerRow->setSpacing(10);

    m_lblFooterStatus = new QLabel(QString(), this);
    footerRow->addWidget(m_lblFooterStatus, 1);

    m_btnCancel = new QPushButton(tr("Cancel"), this);
    m_btnCancel->setFixedHeight(36);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    m_btnCancel->setAutoDefault(false);
    m_btnCancel->setDefault(false);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btnApply = new QPushButton(tr("Apply Tags"), this);
    m_btnApply->setFixedHeight(36);
    m_btnApply->setCursor(Qt::PointingHandCursor);
    m_btnApply->setAutoDefault(false);
    m_btnApply->setDefault(false);
    connect(m_btnApply, &QPushButton::clicked, this, &QDialog::accept);

    footerRow->addWidget(m_btnCancel);
    footerRow->addWidget(m_btnApply);
    root->addLayout(footerRow);

    // =========================================================================
    // Floating Auto-Closing Spotlight Results Overlay (NOT in any layout!)
    // =========================================================================
    m_resultsPopup = new QFrame(container());
    m_resultsPopup->setObjectName(QStringLiteral("WikiSpotlightPopup"));
    m_resultsPopup->setVisible(false);

    auto *popupShadow = new QGraphicsDropShadowEffect(m_resultsPopup);
    popupShadow->setBlurRadius(24.0);
    popupShadow->setOffset(0, 8);
    popupShadow->setColor(QColor(0, 0, 0, 150));
    m_resultsPopup->setGraphicsEffect(popupShadow);

    auto *popupLay = new QVBoxLayout(m_resultsPopup);
    popupLay->setContentsMargins(6, 6, 6, 6);
    popupLay->setSpacing(0);

    m_listResults = new QListWidget(m_resultsPopup);
    m_listResults->setObjectName(QStringLiteral("WikiResultList"));
    m_listResults->setFrameShape(QFrame::NoFrame);
    m_listResults->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_listResults->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_listResults->setSelectionMode(QAbstractItemView::SingleSelection);
    m_listResults->setMouseTracking(true);
    m_listResults->setItemDelegate(new WikiResultCardDelegate(m_listResults));
    connect(m_listResults, &QListWidget::itemClicked, this, &VideoTagDialog::onResultClicked);
    popupLay->addWidget(m_listResults);
}

void VideoTagDialog::attachHeaderFileWidget()
{
    QWidget *fileWidget = m_headerSwitcher ? m_headerSwitcher
                                           : static_cast<QWidget *>(m_lblSingleFile);
    if (!fileWidget || !headerBar() || !headerBar()->layout()) return;

    auto *hLay = qobject_cast<QHBoxLayout *>(headerBar()->layout());
    if (!hLay) return;

    hLay->removeWidget(fileWidget);

    if (ThemeManager::closeButtonPosition() == CloseButtonPosition::Left) {
        hLay->addWidget(fileWidget);
    } else {
        const int closeIdx = hLay->indexOf(closeButton());
        if (closeIdx >= 0) {
            hLay->insertWidget(closeIdx, fileWidget);
        } else {
            hLay->addWidget(fileWidget);
        }
    }
}

void VideoTagDialog::positionResultsPopup()
{
    if (!m_resultsPopup || !m_spotlightBar || !container()) return;
    const QPoint topLeft = m_spotlightBar->mapTo(container(), QPoint(0, m_spotlightBar->height() + 6));
    const int popupW = m_spotlightBar->width();
    const int rows = std::clamp(m_listResults ? m_listResults->count() : 0, 1, 4);
    const int popupH = rows * 54 + 14;
    m_resultsPopup->setGeometry(topLeft.x(), topLeft.y(), popupW, popupH);
    m_resultsPopup->raise();
}

void VideoTagDialog::showResultsPopup()
{
    if (!m_resultsPopup || !m_listResults || m_listResults->count() == 0) return;
    positionResultsPopup();
    m_resultsPopup->setVisible(true);
    m_resultsPopup->raise();
}

void VideoTagDialog::hideResultsPopup()
{
    if (m_resultsPopup && m_resultsPopup->isVisible()) {
        m_resultsPopup->setVisible(false);
    }
}

void VideoTagDialog::resizeEvent(QResizeEvent *event)
{
    FramelessDialog::resizeEvent(event);
    if (m_resultsPopup && m_resultsPopup->isVisible()) {
        positionResultsPopup();
    }
}

void VideoTagDialog::keyPressEvent(QKeyEvent *event)
{
    if (event && event->key() == Qt::Key_Escape && m_resultsPopup && m_resultsPopup->isVisible()) {
        hideResultsPopup();
        event->accept();
        return;
    }
    FramelessDialog::keyPressEvent(event);
}

void VideoTagDialog::updateThemeStyles()
{
    FramelessDialog::updateThemeStyles();
    setIconVisible(false);
    attachHeaderFileWidget();

    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDark(active) || active == ThemePreset::ZincGray;

    const QString textPrimary   = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString textMuted     = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString inputBg       = isDark ? QStringLiteral("#22262e") : QStringLiteral("#ffffff");
    const QString inputBorder   = isDark ? QStringLiteral("rgba(255, 255, 255, 0.12)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.14)");
    const QString cardBg        = isDark ? QStringLiteral("rgba(255, 255, 255, 0.04)")
                                         : QStringLiteral("rgba(255, 255, 255, 0.72)");
    const QString cardBorder    = isDark ? QStringLiteral("rgba(255, 255, 255, 0.09)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.10)");
    const QString spotBg        = isDark ? QStringLiteral("#272b34") : QStringLiteral("#ffffff");
    const QString popupBg       = isDark ? QStringLiteral("#232730") : QStringLiteral("#ffffff");
    const QString popupBorder   = isDark ? QStringLiteral("rgba(255, 255, 255, 0.16)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.16)");
    const QString dividerColor  = isDark ? QStringLiteral("rgba(255, 255, 255, 0.08)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.10)");
    const QString pillBg        = isDark ? QStringLiteral("rgba(255, 255, 255, 0.07)")
                                         : QStringLiteral("rgba(255, 255, 255, 0.88)");
    const QString pillHoverBg   = isDark ? QStringLiteral("rgba(255, 255, 255, 0.13)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.08)");
    const QString ghostHoverBg  = isDark ? QStringLiteral("rgba(255, 255, 255, 0.08)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.07)");
    const QString chevronUrl    = isDark ? QStringLiteral(":/icons/chevron_down_light.svg")
                                         : QStringLiteral(":/icons/chevron_down_dark.svg");
    const QString accentLink    = isDark ? QStringLiteral("#60a5fa") : QStringLiteral("#2563eb");

    if (headerBar()) {
        headerBar()->setAutoFillBackground(false);
        headerBar()->setStyleSheet(QStringLiteral("QWidget#DialogHeaderBar { background: transparent; border: none; }"));
    }

    if (m_headerDivider) {
        m_headerDivider->setStyleSheet(QStringLiteral("background: %1; border: none;").arg(dividerColor));
    }
    if (m_footerDivider) {
        m_footerDivider->setStyleSheet(QStringLiteral("background: %1; border: none;").arg(dividerColor));
    }

    if (m_spotlightBar) {
        m_spotlightBar->setStyleSheet(QStringLiteral(
            "QFrame#WikiSpotlightBar {"
            "  background-color: %1;"
            "  border: 1.5px solid rgba(74, 134, 255, 0.55);"
            "  border-radius: 10px;"
            "}"
        ).arg(spotBg));
    }

    if (m_editQuery) {
        m_editQuery->setStyleSheet(QStringLiteral(
            "QLineEdit#WikiSpotlightInput {"
            "  background: transparent;"
            "  color: %1;"
            "  border: none;"
            "  padding: 0px 6px;"
            "  font-size: 13.5px;"
            "  font-weight: 400;"
            "  selection-background-color: #4a86ff;"
            "  selection-color: #ffffff;"
            "}"
        ).arg(textPrimary));
        for (QAction *act : m_editQuery->actions()) {
            m_editQuery->removeAction(act);
        }
        m_editQuery->addAction(createSearchIcon(QColor(textMuted)), QLineEdit::LeadingPosition);
    }

    if (m_detailsCard) {
        m_detailsCard->setStyleSheet(QStringLiteral(
            "QFrame#VideoDetailsCard {"
            "  background-color: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 12px;"
            "}"
        ).arg(cardBg, cardBorder));
    }

    if (m_lblDetailsHeading) {
        m_lblDetailsHeading->setStyleSheet(QStringLiteral(
            "color: %1; font-size: 11px; font-weight: 600; letter-spacing: 0.6px; background: transparent;")
            .arg(textMuted));
    }

    if (m_btnWikiLink) {
        m_btnWikiLink->setStyleSheet(QStringLiteral(
            "QPushButton {"
            "  background: transparent;"
            "  color: %1;"
            "  border: none;"
            "  border-radius: 6px;"
            "  padding: 2px 8px;"
            "  font-size: 11.5px;"
            "  font-weight: 500;"
            "}"
            "QPushButton:hover {"
            "  background-color: rgba(74, 134, 255, 0.14);"
            "}"
        ).arg(accentLink));
    }

    const QString labelStyle = QStringLiteral(
        "color: %1; font-size: 11.5px; font-weight: 500; background: transparent;").arg(textMuted);
    for (QLabel *lbl : m_fieldLabels) {
        if (lbl) lbl->setStyleSheet(labelStyle);
    }

    const QString toggleLabelStyle = QStringLiteral(
        "color: %1; font-size: 12.5px; font-weight: 400; background: transparent;").arg(textPrimary);
    if (m_lblApplyAll) m_lblApplyAll->setStyleSheet(toggleLabelStyle);

    if (m_lblFooterStatus) {
        m_lblFooterStatus->setStyleSheet(QStringLiteral(
            "color: %1; font-size: 11.5px; font-weight: 400; background: transparent;").arg(textMuted));
    }

    const QString inputStyle = QStringLiteral(
        "QLineEdit, QPlainTextEdit {"
        "  background-color: %1;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 8px;"
        "  padding: 5px 10px;"
        "  font-size: 13px;"
        "  font-weight: 400;"
        "  selection-background-color: #4a86ff;"
        "  selection-color: #ffffff;"
        "}"
        "QLineEdit:focus, QPlainTextEdit:focus {"
        "  border: 1.5px solid #4a86ff;"
        "}"
    ).arg(inputBg, textPrimary, inputBorder);

    for (QLineEdit *ed : {m_editTitle, m_editYear, m_editGenre, m_editArtist, m_editCast}) {
        if (ed) ed->setStyleSheet(inputStyle);
    }
    if (m_editSynopsis) m_editSynopsis->setStyleSheet(inputStyle);

    const QString comboStyle = QStringLiteral(
        "QComboBox {"
        "  background-color: %1;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 8px;"
        "  padding: 0px 4px 0px 10px;"
        "  font-size: 12px;"
        "  font-weight: 400;"
        "}"
        "QComboBox:hover {"
        "  border-color: #4a86ff;"
        "  background-color: %5;"
        "}"
        "QComboBox::drop-down {"
        "  border: none;"
        "  subcontrol-origin: border;"
        "  subcontrol-position: top right;"
        "  width: 24px;"
        "}"
        "QComboBox::down-arrow {"
        "  image: url(%6);"
        "  width: 11px;"
        "  height: 11px;"
        "  margin-right: 6px;"
        "}"
        "QComboBox QAbstractItemView {"
        "  background-color: %4;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 8px;"
        "  selection-background-color: #4a86ff;"
        "  selection-color: #ffffff;"
        "  padding: 4px;"
        "  outline: 0;"
        "}"
    ).arg(pillBg, textPrimary, inputBorder, inputBg, pillHoverBg, chevronUrl);

    if (m_comboTarget) m_comboTarget->setStyleSheet(comboStyle);
    if (m_comboLang)   m_comboLang->setStyleSheet(comboStyle);

    if (m_lblCounter) {
        m_lblCounter->setStyleSheet(QStringLiteral(
            "QLabel {"
            "  background-color: rgba(74, 134, 255, 0.16);"
            "  color: %1;"
            "  border: 1px solid rgba(74, 134, 255, 0.35);"
            "  border-radius: 7px;"
            "  padding: 0px 8px;"
            "  font-size: 11.5px;"
            "  font-weight: 600;"
            "}"
        ).arg(accentLink));
    }

    const QString navBtnStyle = QStringLiteral(
        "QPushButton {"
        "  background-color: %1;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 7px;"
        "  padding: 0px;"
        "  font-size: 16px;"
        "  font-weight: 500;"
        "}"
        "QPushButton:hover {"
        "  border-color: #4a86ff;"
        "  background-color: %4;"
        "}"
        "QPushButton:disabled {"
        "  color: %5;"
        "  background-color: transparent;"
        "}"
    ).arg(pillBg, textPrimary, inputBorder, pillHoverBg, textMuted);

    if (m_btnPrev) m_btnPrev->setStyleSheet(navBtnStyle);
    if (m_btnNext) m_btnNext->setStyleSheet(navBtnStyle);

    if (m_lblSingleFile) {
        m_lblSingleFile->setStyleSheet(QStringLiteral(
            "QLabel {"
            "  background-color: %1;"
            "  color: %2;"
            "  border: 1px solid %3;"
            "  border-radius: 8px;"
            "  padding: 0px 12px;"
            "  font-size: 12.5px;"
            "  font-weight: 400;"
            "}"
        ).arg(pillBg, textPrimary, inputBorder));
    }

    if (m_resultsPopup) {
        m_resultsPopup->setStyleSheet(QStringLiteral(
            "QFrame#WikiSpotlightPopup {"
            "  background-color: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 10px;"
            "}"
        ).arg(popupBg, popupBorder));
    }

    if (m_listResults) {
        m_listResults->setStyleSheet(QStringLiteral(
            "QListWidget#WikiResultList {"
            "  background: transparent;"
            "  border: none;"
            "  outline: 0;"
            "}"
            "QListWidget#WikiResultList::item {"
            "  background: transparent;"
            "  border: none;"
            "}"
        ));
        if (auto *del = dynamic_cast<WikiResultCardDelegate *>(m_listResults->itemDelegate())) {
            del->setDarkPalette(isDark);
        }
        m_listResults->viewport()->update();
    }

    if (m_posterPreview)     m_posterPreview->setDarkPalette(isDark);
    if (m_toggleApplyAll)    m_toggleApplyAll->setDarkPalette(isDark);
    if (m_toggleEmbedPoster) m_toggleEmbedPoster->setDarkPalette(isDark);

    const QString primaryBtnStyle = QStringLiteral(
        "QPushButton {"
        "  background-color: #3b82f6;"
        "  color: #ffffff;"
        "  border: none;"
        "  border-radius: 8px;"
        "  padding: 0px 16px;"
        "  font-size: 13px;"
        "  font-weight: 600;"
        "}"
        "QPushButton:hover {"
        "  background-color: #2563eb;"
        "}"
        "QPushButton:pressed {"
        "  background-color: #1d4ed8;"
        "}"
        "QPushButton:disabled {"
        "  background-color: rgba(59, 130, 246, 0.45);"
        "  color: rgba(255, 255, 255, 0.70);"
        "}"
    );
    if (m_btnSearch) m_btnSearch->setStyleSheet(primaryBtnStyle);
    if (m_btnApply)  m_btnApply->setStyleSheet(primaryBtnStyle);

    if (m_btnCancel) {
        m_btnCancel->setStyleSheet(QStringLiteral(
            "QPushButton {"
            "  background: transparent;"
            "  color: %1;"
            "  border: 1px solid transparent;"
            "  border-radius: 8px;"
            "  padding: 0px 16px;"
            "  font-size: 13px;"
            "  font-weight: 500;"
            "}"
            "QPushButton:hover {"
            "  background-color: %2;"
            "}"
        ).arg(textPrimary, ghostHoverBg));
    }

    updateEmbedPosterAvailability();
}

void VideoTagDialog::updateSwitcherButtons()
{
    if (!m_comboTarget) return;
    const int idx = m_comboTarget->currentIndex();
    const int count = m_comboTarget->count();
    if (m_lblCounter) {
        m_lblCounter->setText(QStringLiteral("%1 / %2").arg(idx + 1).arg(count));
    }
    if (m_btnPrev) m_btnPrev->setEnabled(idx > 0);
    if (m_btnNext) m_btnNext->setEnabled(idx >= 0 && idx < count - 1);
}

void VideoTagDialog::updateEmbedPosterAvailability()
{
    if (!m_toggleEmbedPoster || !m_lblEmbedPoster) return;

    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDark(active) || active == ThemePreset::ZincGray;
    const QString textPrimary = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString textMuted   = isDark ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8");

    const bool hasPoster = m_posterPreview && !m_posterPreview->poster().isNull();
    bool anySupported = false;
    if (applyToAll()) {
        for (const VideoEntry &e : m_entries) {
            if (supportsEmbeddedPoster(e.path)) {
                anySupported = true;
                break;
            }
        }
    } else {
        anySupported = supportsEmbeddedPoster(selectedVideoPath());
    }

    const bool canEmbed = hasPoster && anySupported;
    m_toggleEmbedPoster->setEnabled(canEmbed);
    if (!canEmbed && m_toggleEmbedPoster->isChecked()) {
        m_toggleEmbedPoster->setChecked(false);
    }

    m_lblEmbedPoster->setText(anySupported
        ? tr("Embed poster (MP4 / MKV)")
        : tr("Embed poster (MP4 / MKV only)"));
    m_lblEmbedPoster->setStyleSheet(QStringLiteral(
        "color: %1; font-size: 12.5px; font-weight: 400; background: transparent;")
        .arg(canEmbed ? textPrimary : textMuted));
}

void VideoTagDialog::loadEntryIntoFields(int index)
{
    if (index < 0 || index >= m_entries.size()) return;
    hideResultsPopup();

    const VideoEntry &e = m_entries.at(index);
    m_editTitle->setText(e.title);
    m_editArtist->setText(e.artist);
    m_editCast->setText(e.cast);
    m_editYear->setText(e.year);
    m_editGenre->setText(e.genre);
    m_editSynopsis->setPlainText(e.synopsis);
    m_yearAutoFilled = false;
    m_directorAutoFilled = false;
    m_genreAutoFilled = false;
    m_synopsisAutoFilled = false;
    m_castAutoFilled = false;
    m_currentWikiUrl = QUrl();
    if (m_btnWikiLink) m_btnWikiLink->setVisible(false);
    if (m_lblFooterStatus) m_lblFooterStatus->clear();

    // Invalidate any in-flight search/summary/infobox/wikidata/poster requests for the previous video
    ++(*m_searchGen);
    ++(*m_summaryGen);
    ++(*m_posterGen);
    if (m_btnSearch) m_btnSearch->setEnabled(true);
    if (m_posterPreview) m_posterPreview->setPoster(QPixmap());

    const QString initialQuery = !e.title.trimmed().isEmpty()
        ? e.title.trimmed()
        : cleanVideoQuery(QFileInfo(e.path).completeBaseName());
    m_editQuery->setText(initialQuery);

    updateSwitcherButtons();
    updateEmbedPosterAvailability();
}

void VideoTagDialog::onTargetChanged(int index)
{
    loadEntryIntoFields(index);
}

void VideoTagDialog::onPrevVideo()
{
    if (m_comboTarget && m_comboTarget->currentIndex() > 0) {
        m_comboTarget->setCurrentIndex(m_comboTarget->currentIndex() - 1);
    }
}

void VideoTagDialog::onNextVideo()
{
    if (m_comboTarget && m_comboTarget->currentIndex() < m_comboTarget->count() - 1) {
        m_comboTarget->setCurrentIndex(m_comboTarget->currentIndex() + 1);
    }
}

void VideoTagDialog::onOpenWikipediaPage()
{
    if (m_currentWikiUrl.isValid()) {
        QDesktopServices::openUrl(m_currentWikiUrl);
    }
}

bool VideoTagDialog::eventFilter(QObject *obj, QEvent *ev)
{
    // Auto-close the floating Spotlight results popup when clicking outside it and the search bar
    if (ev && ev->type() == QEvent::MouseButtonPress && m_resultsPopup && m_resultsPopup->isVisible()) {
        auto *me = static_cast<QMouseEvent *>(ev);
        const QPoint gp = me->globalPosition().toPoint();
        const bool inPopup = m_resultsPopup->rect().contains(m_resultsPopup->mapFromGlobal(gp));
        const bool inBar   = m_spotlightBar && m_spotlightBar->rect().contains(m_spotlightBar->mapFromGlobal(gp));
        if (!inPopup && !inBar) {
            hideResultsPopup();
        }
    }

    if (ev && ev->type() == QEvent::MouseButtonRelease) {
        if (obj == m_lblApplyAll && m_toggleApplyAll && m_toggleApplyAll->isEnabled()) {
            m_toggleApplyAll->toggle();
            return true;
        }
        if (obj == m_lblEmbedPoster && m_toggleEmbedPoster && m_toggleEmbedPoster->isEnabled()) {
            m_toggleEmbedPoster->toggle();
            return true;
        }
    }
    return FramelessDialog::eventFilter(obj, ev);
}

QString VideoTagDialog::selectedVideoPath() const
{
    if (m_comboTarget) {
        return m_comboTarget->currentData().toString();
    }
    return m_entries.isEmpty() ? QString() : m_entries.first().path;
}

bool VideoTagDialog::applyToAll() const
{
    return m_toggleApplyAll && m_toggleApplyAll->isChecked();
}

bool VideoTagDialog::embedPoster() const
{
    return m_toggleEmbedPoster && m_toggleEmbedPoster->isEnabled() && m_toggleEmbedPoster->isChecked();
}

QString VideoTagDialog::titleValue() const    { return m_editTitle    ? m_editTitle->text().trimmed()          : QString(); }
QString VideoTagDialog::artistValue() const   { return m_editArtist   ? m_editArtist->text().trimmed()         : QString(); }
QString VideoTagDialog::castValue() const     { return m_editCast     ? m_editCast->text().trimmed()           : QString(); }
QString VideoTagDialog::yearValue() const     { return m_editYear     ? m_editYear->text().trimmed()           : QString(); }
QString VideoTagDialog::genreValue() const    { return m_editGenre    ? m_editGenre->text().trimmed()          : QString(); }
QString VideoTagDialog::synopsisValue() const { return m_editSynopsis ? m_editSynopsis->toPlainText().trimmed(): QString(); }
QPixmap VideoTagDialog::posterPixmap() const  { return m_posterPreview ? m_posterPreview->poster()             : QPixmap(); }

bool VideoTagDialog::supportsEmbeddedPoster(const QString &path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext == QStringLiteral("mp4") ||
           ext == QStringLiteral("m4v") ||
           ext == QStringLiteral("mov") ||
           ext == QStringLiteral("mkv");
}

void VideoTagDialog::setFieldValues(const QString &title,
                                    const QString &year,
                                    const QString &genre,
                                    const QString &director,
                                    const QString &cast,
                                    const QString &synopsis,
                                    const QUrl &wikiUrl)
{
    if (m_editTitle)    m_editTitle->setText(title);
    if (m_editYear)     m_editYear->setText(year);
    if (m_editGenre)    m_editGenre->setText(genre);
    if (m_editArtist)   m_editArtist->setText(director);
    if (m_editCast)     m_editCast->setText(cast);
    if (m_editSynopsis) m_editSynopsis->setPlainText(synopsis);
    m_currentWikiUrl = wikiUrl;
    if (m_btnWikiLink) m_btnWikiLink->setVisible(wikiUrl.isValid());
}

void VideoTagDialog::setMockPoster(const QPixmap &pixmap)
{
    if (m_posterPreview) {
        m_posterPreview->setPoster(pixmap);
    }
    updateEmbedPosterAvailability();
}

void VideoTagDialog::setMockSearchResults(const QString &query,
                                          const QList<WikiResult> &results,
                                          int selectedIndex,
                                          bool showPopup)
{
    if (m_editQuery) m_editQuery->setText(query);
    if (!m_listResults) return;

    m_listResults->clear();
    for (const WikiResult &r : results) {
        auto *it = new QListWidgetItem();
        it->setData(kRolePageTitle, r.title);
        it->setData(kRoleLang, r.lang);
        it->setData(kRoleSubtitle, r.subtitle);
        it->setToolTip(r.subtitle.isEmpty() ? r.title : QStringLiteral("%1\n\n%2").arg(r.title, r.subtitle));
        m_listResults->addItem(it);
    }
    if (selectedIndex >= 0 && selectedIndex < m_listResults->count()) {
        m_listResults->setCurrentRow(selectedIndex);
    }
    if (showPopup && !results.isEmpty()) {
        showResultsPopup();
    } else {
        hideResultsPopup();
    }
}

QString VideoTagDialog::cleanVideoQuery(const QString &raw)
{
    QString s = raw;
    s.replace(QLatin1Char('.'), QLatin1Char(' '));
    s.replace(QLatin1Char('_'), QLatin1Char(' '));

    static const QRegularExpression reBrackets(
        QStringLiteral(R"(\[[^\]]*\]|\([^\)]*\)|\{[^\}]*\})"));
    s.remove(reBrackets);

    static const QRegularExpression reJunk(
        QStringLiteral(R"(\b(2160p|1080p|720p|480p|4k|uhd|hdr|bluray|bdrip|brrip|webrip|web-dl|hdtv|dvdrip|divx|xvid|x264|x265|h264|h265|hevc|av1|aac|ac3|dts|ita|eng|sub|multi|proper|repack)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    s.remove(reJunk);

    static const QRegularExpression reEdgeSep(
        QStringLiteral(R"(^[\s\-–—|,;:]+|[\s\-–—|,;:]+$)"));
    s = s.simplified();
    s.remove(reEdgeSep);
    const QString cleaned = s.simplified();
    if (!cleaned.isEmpty()) return cleaned;

    QString fallback = raw;
    fallback.replace(QLatin1Char('.'), QLatin1Char(' '));
    fallback.replace(QLatin1Char('_'), QLatin1Char(' '));
    return fallback.simplified();
}

QString VideoTagDialog::extractWikipediaGenre(const QString &description,
                                              const QString &extract,
                                              const QString &lang)
{
    const QString combined = QStringLiteral("%1 %2").arg(description, extract).toLower();
    const bool isIt = (lang.toLower() == QStringLiteral("it"));

    struct GenreRule {
        const char *pattern;
        const char *itLabel;
        const char *enLabel;
    };

    static const GenreRule kRules[] = {
        { R"(\b(fantascienz\w*|fantascientific\w*|science[\s-]fiction|sci[\s-]fi)\b)", "Fantascienza", "Sci-Fi" },
        { R"(\b(fantasy|fantastico|fantastica)\b)",                                     "Fantasy",      "Fantasy" },
        { R"(\b(avventur\w*|adventure)\b)",                                             "Avventura",    "Adventure" },
        { R"(\b(azione|action)\b)",                                                     "Azione",       "Action" },
        { R"(\b(animazione|animat\w*|animated|animation)\b)",                           "Animazione",   "Animation" },
        { R"(\b(commedia|comico|comedy)\b)",                                            "Commedia",     "Comedy" },
        { R"(\b(drammatic\w*|dramma|drama)\b)",                                         "Drammatico",   "Drama" },
        { R"(\b(thriller)\b)",                                                          "Thriller",     "Thriller" },
        { R"(\b(horror|orrore)\b)",                                                     "Horror",       "Horror" },
        { R"(\b(documentari\w*|documentary)\b)",                                        "Documentario", "Documentary" },
        { R"(\b(biografic\w*|biographical|biopic)\b)",                                  "Biografico",   "Biography" },
        { R"(\b(storic\w*|historical)\b)",                                              "Storico",      "History" },
        { R"(\b(romantic\w*|sentimentale|romance)\b)",                                  "Romantico",    "Romance" },
        { R"(\b(giallo|mystery)\b)",                                                    "Giallo",       "Mystery" },
        { R"(\b(poliziesc\w*|crime)\b)",                                                "Poliziesco",   "Crime" },
        { R"(\b(western)\b)",                                                           "Western",      "Western" },
        { R"(\b(musicale|musical)\b)",                                                  "Musicale",     "Musical" },
        { R"(\b(guerra|war film)\b)",                                                   "Guerra",       "War" },
        { R"(\b(famiglia|family)\b)",                                                   "Famiglia",     "Family" },
    };

    QStringList matched;
    for (const GenreRule &rule : kRules) {
        QRegularExpression re(QString::fromLatin1(rule.pattern), QRegularExpression::CaseInsensitiveOption);
        if (re.match(combined).hasMatch()) {
            const QString label = QString::fromUtf8(isIt ? rule.itLabel : rule.enLabel);
            if (!matched.contains(label)) {
                matched.append(label);
                if (matched.size() >= 3) break;
            }
        }
    }
    if (!matched.isEmpty()) {
        return matched.join(QStringLiteral(", "));
    }

    static const QRegularExpression reFilmBoilerplate(
        QStringLiteral(R"(^(?:film|pellicola|serie\s+televisiva)\b.*(?:dirett[oa]\s+da|directed\s+by))"),
        QRegularExpression::CaseInsensitiveOption);
    if (!description.trimmed().isEmpty() && !reFilmBoilerplate.match(description.trimmed()).hasMatch()) {
        return description.trimmed().left(50);
    }
    return QString();
}

VideoTagDialog::InfoboxMetadata VideoTagDialog::parseWikipediaInfobox(const QString &wikitext, const QString &lang)
{
    Q_UNUSED(lang);
    InfoboxMetadata meta;
    if (wikitext.isEmpty()) return meta;

    // Strip HTML comments and <ref> tags first so they never break brace/pipe balancing
    QString clean = wikitext;
    static const QRegularExpression reComments(QStringLiteral(R"(<!--[\s\S]*?-->)"));
    static const QRegularExpression reRefPair(QStringLiteral(R"(<ref\b[^>]*>[\s\S]*?</ref>)"),
                                              QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reRefSelf(QStringLiteral(R"(<ref\b[^>]*/\s*>)"),
                                              QRegularExpression::CaseInsensitiveOption);
    clean.remove(reComments);
    clean.remove(reRefPair);
    clean.remove(reRefSelf);

    // Extract a single infobox parameter value respecting nested {{...}} and [[...]] depth
    auto extractField = [&clean](const QStringList &keys) -> QString {
        const QString keyAlt = keys.join(QLatin1Char('|'));
        QRegularExpression reStart(
            QStringLiteral(R"((?:^|\n)\s*\|\s*(?:%1)\s*=\s*)").arg(keyAlt),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch m = reStart.match(clean);
        if (!m.hasMatch()) return QString();

        const int start = m.capturedEnd();
        int braceDepth = 0;
        int linkDepth  = 0;
        int end = clean.size();

        for (int i = start; i < clean.size(); ++i) {
            const QChar c = clean.at(i);
            const QChar next = (i + 1 < clean.size()) ? clean.at(i + 1) : QChar();

            if (c == QLatin1Char('{') && next == QLatin1Char('{')) {
                ++braceDepth;
                ++i;
                continue;
            }
            if (c == QLatin1Char('}') && next == QLatin1Char('}')) {
                if (braceDepth == 0) {
                    end = i;
                    break;
                }
                --braceDepth;
                ++i;
                continue;
            }
            if (c == QLatin1Char('[') && next == QLatin1Char('[')) {
                ++linkDepth;
                ++i;
                continue;
            }
            if (c == QLatin1Char(']') && next == QLatin1Char(']')) {
                if (linkDepth > 0) --linkDepth;
                ++i;
                continue;
            }
            if (c == QLatin1Char('|') && braceDepth == 0 && linkDepth == 0) {
                end = i;
                break;
            }
        }
        return clean.mid(start, end - start).trimmed();
    };

    // Convert raw wikitext field into a list of clean display tokens
    auto parseWikiList = [](QString raw, bool stripRoles, bool capitalizeFirst, int maxItems) -> QString {
        if (raw.isEmpty()) return QString();

        // Replace <br> variants with newlines, then strip any remaining inline HTML tags (<small>, <span>, etc.)
        static const QRegularExpression reBr(QStringLiteral(R"(<br\s*/?>)"), QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression reHtmlTags(QStringLiteral(R"(<[^>]+>)"));
        raw.replace(reBr, QStringLiteral("\n"));
        raw.remove(reHtmlTags);

        // Unwrap common Wikipedia list templates ({{Plainlist|...}}, {{ubl|...}}, {{hlist|...}}, {{flatlist|...}})
        static const QRegularExpression reListTpl(
            QStringLiteral(R"(\{\{\s*(?:plainlist|ubl|unbulleted\s+list|hlist|flatlist|lista)\s*\|)"),
            QRegularExpression::CaseInsensitiveOption);
        // For pipe-separated list templates like {{ubl|A|B|C}}, convert top-level pipes inside them into newlines
        int searchFrom = 0;
        while (true) {
            QRegularExpressionMatch lm = reListTpl.match(raw, searchFrom);
            if (!lm.hasMatch()) break;
            const int tplStart = lm.capturedStart();
            const int bodyStart = lm.capturedEnd();
            int depth = 1;
            int linkD = 0;
            int tplEnd = raw.size();
            QString body;
            for (int i = bodyStart; i < raw.size(); ++i) {
                const QChar c = raw.at(i);
                const QChar next = (i + 1 < raw.size()) ? raw.at(i + 1) : QChar();
                if (c == QLatin1Char('{') && next == QLatin1Char('{')) {
                    ++depth; body += QStringLiteral("{{"); ++i; continue;
                }
                if (c == QLatin1Char('}') && next == QLatin1Char('}')) {
                    --depth;
                    if (depth == 0) { tplEnd = i + 2; break; }
                    body += QStringLiteral("}}"); ++i; continue;
                }
                if (c == QLatin1Char('[') && next == QLatin1Char('[')) {
                    ++linkD; body += QStringLiteral("[["); ++i; continue;
                }
                if (c == QLatin1Char(']') && next == QLatin1Char(']')) {
                    if (linkD > 0) --linkD;
                    body += QStringLiteral("]]"); ++i; continue;
                }
                if (c == QLatin1Char('|') && depth == 1 && linkD == 0) {
                    body += QLatin1Char('\n');
                } else {
                    body += c;
                }
            }
            raw.replace(tplStart, tplEnd - tplStart, body);
            searchFrom = tplStart + body.size();
        }

        // Resolve [[Target|Display]] -> Display and [[Simple]] -> Simple
        static const QRegularExpression reLinkPipe(QStringLiteral(R"(\[\[[^\]\|]+\|([^\]]+)\]\])"));
        static const QRegularExpression reLinkSimple(QStringLiteral(R"(\[\[([^\]]+)\]\])"));
        raw.replace(reLinkPipe, QStringLiteral(R"(\1)"));
        raw.replace(reLinkSimple, QStringLiteral(R"(\1)"));

        // Strip remaining simple templates {{...}} and wiki formatting quotes
        static const QRegularExpression reOtherTpl(QStringLiteral(R"(\{\{[^{}]*\}\})"));
        for (int pass = 0; pass < 3; ++pass) raw.remove(reOtherTpl);
        raw.remove(QStringLiteral("'''"));
        raw.remove(QStringLiteral("''"));
        raw.replace(QStringLiteral("&nbsp;"), QStringLiteral(" "));

        // Split by newline (or comma/semicolon when written on a single line)
        QStringList rawEntries = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        if (rawEntries.size() == 1 && (rawEntries.first().contains(QLatin1Char(',')) || rawEntries.first().contains(QLatin1Char(';')))) {
            static const QRegularExpression reInlineSep(QStringLiteral(R"([,;]+)"));
            rawEntries = rawEntries.first().split(reInlineSep, Qt::SkipEmptyParts);
        }

        QStringList out;
        static const QRegularExpression reBullet(QStringLiteral(R"(^[\s\*#•\-–—]+)"));
        static const QRegularExpression reRoleSuffix(QStringLiteral(R"(\s*(?::|–|—|\s-\s|\().*$)"));

        for (QString item : rawEntries) {
            item.remove(reBullet);
            if (stripRoles) {
                item.remove(reRoleSuffix);
            }
            item = item.simplified();
            // Skip empty, purely numeric, or boilerplate items
            if (item.size() < 2 || item.size() > 48) continue;
            const QString low = item.toLower();
            if (low.startsWith(QStringLiteral("vedi ")) || low.startsWith(QStringLiteral("see ")) ||
                low.startsWith(QStringLiteral("class=")) || low.contains(QLatin1Char('='))) {
                continue;
            }
            if (capitalizeFirst && !item.isEmpty()) {
                item[0] = item[0].toUpper();
            }
            if (!out.contains(item, Qt::CaseInsensitive)) {
                out.append(item);
                if (out.size() >= maxItems) break;
            }
        }
        return out.join(QStringLiteral(", "));
    };

    const QString rawCast = extractField({
        QStringLiteral("interpreti"), QStringLiteral("attori"),
        QStringLiteral("starring"), QStringLiteral("voices"), QStringLiteral("cast"),
        QStringLiteral("protagonistas"), QStringLiteral("reparto"), QStringLiteral("int[eé]rpretes"),
        QStringLiteral("acteurs?\\s+principaux"), QStringLiteral("acteurs?"),
        QStringLiteral("besetzung"), QStringLiteral("darsteller")
    });
    meta.cast = parseWikiList(rawCast, true, false, 4);

    const QString rawDir = extractField({
        QStringLiteral("regista"), QStringLiteral("ideatore"), QStringLiteral("creatore"),
        QStringLiteral("director"), QStringLiteral("creator"),
        QStringLiteral("regie"), QStringLiteral("direcci[oó]n"),
        QStringLiteral("r[eé]alisation"), QStringLiteral("r[eé]alisateur")
    });
    meta.director = parseWikiList(rawDir, true, false, 2);

    const QString rawGenre = extractField({
        QStringLiteral("genere"), QStringLiteral("genre"), QStringLiteral("g[eé]nero")
    });
    meta.genre = parseWikiList(rawGenre, true, true, 3);

    const QString rawYear = extractField({
        QStringLiteral("anno"), QStringLiteral("anni"), QStringLiteral("released"),
        QStringLiteral("erscheinungsjahr"), QStringLiteral("estreno"), QStringLiteral("sortie")
    });
    static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
    const QRegularExpressionMatch ym = reYear.match(rawYear);
    if (ym.hasMatch()) meta.year = ym.captured(1);

    return meta;
}

void VideoTagDialog::onRunSearch()
{
    const QString q = m_editQuery->text().trimmed();
    if (q.isEmpty()) return;

    const QString lang = m_comboLang->currentData().toString();
    QUrl url(QStringLiteral("https://%1.wikipedia.org/w/api.php").arg(lang));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("action"), QStringLiteral("query"));
    uq.addQueryItem(QStringLiteral("list"), QStringLiteral("search"));
    uq.addQueryItem(QStringLiteral("srsearch"), q);
    uq.addQueryItem(QStringLiteral("srlimit"), QStringLiteral("6"));
    uq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
    url.setQuery(uq);

    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
    m_btnSearch->setEnabled(false);
    m_lblFooterStatus->setText(tr("Searching Wikipedia (%1)...").arg(lang.toUpper()));
    m_listResults->clear();
    hideResultsPopup();

    const uint64_t mySearchGen = ++(*m_searchGen);
    QPointer<VideoTagDialog> guard(this);
    QNetworkReply *reply = m_netMgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, lang, mySearchGen]() {
        reply->deleteLater();
        if (!guard || *guard->m_searchGen != mySearchGen) return;
        guard->m_btnSearch->setEnabled(true);
        if (reply->error() != QNetworkReply::NoError) {
            guard->m_lblFooterStatus->setText(tr("Search error: %1").arg(reply->errorString()));
            return;
        }
        const QJsonArray arr = QJsonDocument::fromJson(reply->readAll())
            .object().value(QStringLiteral("query")).toObject()
            .value(QStringLiteral("search")).toArray();
        if (arr.isEmpty()) {
            guard->m_lblFooterStatus->setText(tr("No results found on Wikipedia (%1).").arg(lang.toUpper()));
            return;
        }
        for (const QJsonValue &v : arr) {
            const QJsonObject obj = v.toObject();
            const QString pageTitle = obj.value(QStringLiteral("title")).toString().trimmed();
            const QString rawSnippet = obj.value(QStringLiteral("snippet")).toString();
            QString snippet = QTextDocumentFragment::fromHtml(rawSnippet).toPlainText().simplified();
            if (snippet.length() > 110) {
                snippet = snippet.left(107).trimmed() + QStringLiteral("...");
            }
            auto *it = new QListWidgetItem();
            it->setData(kRolePageTitle, pageTitle);
            it->setData(kRoleLang, lang);
            it->setData(kRoleSubtitle, snippet);
            it->setToolTip(snippet.isEmpty() ? pageTitle : QStringLiteral("%1\n\n%2").arg(pageTitle, snippet));
            guard->m_listResults->addItem(it);
        }
        guard->m_lblFooterStatus->setText(tr("Select a result from the list."));
        guard->showResultsPopup();
    });
}

void VideoTagDialog::fetchInfoboxMetadata(const QString &pageTitle, const QString &lang, uint64_t mySummaryGen)
{
    QUrl url(QStringLiteral("https://%1.wikipedia.org/w/api.php").arg(lang));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("action"), QStringLiteral("query"));
    uq.addQueryItem(QStringLiteral("prop"), QStringLiteral("revisions"));
    uq.addQueryItem(QStringLiteral("rvprop"), QStringLiteral("content"));
    uq.addQueryItem(QStringLiteral("rvslots"), QStringLiteral("main"));
    uq.addQueryItem(QStringLiteral("rvsection"), QStringLiteral("0"));
    uq.addQueryItem(QStringLiteral("redirects"), QStringLiteral("1"));
    uq.addQueryItem(QStringLiteral("titles"), pageTitle);
    uq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
    url.setQuery(uq);

    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
    QPointer<VideoTagDialog> guard(this);
    QNetworkReply *reply = m_netMgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, lang, mySummaryGen]() {
        reply->deleteLater();
        if (!guard || *guard->m_summaryGen != mySummaryGen) return;
        if (reply->error() != QNetworkReply::NoError) return;

        const QJsonObject pages = QJsonDocument::fromJson(reply->readAll())
            .object().value(QStringLiteral("query")).toObject()
            .value(QStringLiteral("pages")).toObject();
        QString wikitext;
        for (auto it = pages.constBegin(); it != pages.constEnd(); ++it) {
            const QJsonArray revs = it.value().toObject().value(QStringLiteral("revisions")).toArray();
            if (!revs.isEmpty()) {
                const QJsonObject rev0 = revs.first().toObject();
                wikitext = rev0.value(QStringLiteral("slots")).toObject()
                               .value(QStringLiteral("main")).toObject()
                               .value(QStringLiteral("*")).toString();
                if (wikitext.isEmpty()) {
                    wikitext = rev0.value(QStringLiteral("*")).toString();
                }
                break;
            }
        }
        if (wikitext.isEmpty()) return;

        const InfoboxMetadata meta = parseWikipediaInfobox(wikitext, lang);
        if (!meta.cast.isEmpty() && (guard->m_editCast->text().trimmed().isEmpty() || guard->m_castAutoFilled)) {
            guard->m_editCast->setText(meta.cast);
            guard->m_castAutoFilled = true;
        }
        if (!meta.director.isEmpty() && (guard->m_editArtist->text().trimmed().isEmpty() || guard->m_directorAutoFilled)) {
            guard->m_editArtist->setText(meta.director);
            guard->m_directorAutoFilled = true;
        }
        if (!meta.year.isEmpty() && (guard->m_editYear->text().trimmed().isEmpty() || guard->m_yearAutoFilled)) {
            guard->m_editYear->setText(meta.year);
            guard->m_yearAutoFilled = true;
        }
        if (!meta.genre.isEmpty() && (guard->m_editGenre->text().trimmed().isEmpty() || guard->m_genreAutoFilled)) {
            guard->m_editGenre->setText(meta.genre);
            guard->m_genreAutoFilled = true;
        }
    });
}

void VideoTagDialog::fetchWikidataFallback(const QString &wikibaseId, const QString &lang, uint64_t mySummaryGen)
{
    if (wikibaseId.isEmpty()) return;

    QUrl claimsUrl(QStringLiteral("https://www.wikidata.org/w/api.php"));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("action"), QStringLiteral("wbgetentities"));
    uq.addQueryItem(QStringLiteral("ids"), wikibaseId);
    uq.addQueryItem(QStringLiteral("props"), QStringLiteral("claims"));
    uq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
    claimsUrl.setQuery(uq);

    QNetworkRequest req(claimsUrl);
    req.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
    QPointer<VideoTagDialog> guard(this);
    QNetworkReply *reply = m_netMgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, wikibaseId, lang, mySummaryGen]() {
        reply->deleteLater();
        if (!guard || *guard->m_summaryGen != mySummaryGen) return;
        if (reply->error() != QNetworkReply::NoError) return;

        // Skip label resolution if both Cast and Director were already filled by the Infobox
        const bool needCast = guard->m_editCast->text().trimmed().isEmpty();
        const bool needDir  = guard->m_editArtist->text().trimmed().isEmpty();
        if (!needCast && !needDir) return;

        const QJsonObject claims = QJsonDocument::fromJson(reply->readAll())
            .object().value(QStringLiteral("entities")).toObject()
            .value(wikibaseId).toObject()
            .value(QStringLiteral("claims")).toObject();

        auto extractQids = [&claims](const QString &prop, int maxCount) -> QStringList {
            QStringList ids;
            const QJsonArray arr = claims.value(prop).toArray();
            for (const QJsonValue &v : arr) {
                const QString id = v.toObject()
                    .value(QStringLiteral("mainsnak")).toObject()
                    .value(QStringLiteral("datavalue")).toObject()
                    .value(QStringLiteral("value")).toObject()
                    .value(QStringLiteral("id")).toString();
                if (!id.isEmpty() && !ids.contains(id)) {
                    ids.append(id);
                    if (ids.size() >= maxCount) break;
                }
            }
            return ids;
        };

        // P161 = cast member, P57 = director
        const QStringList castIds = needCast ? extractQids(QStringLiteral("P161"), 4) : QStringList();
        const QStringList dirIds  = needDir  ? extractQids(QStringLiteral("P57"), 2)  : QStringList();
        QStringList allIds = castIds;
        for (const QString &id : dirIds) {
            if (!allIds.contains(id)) allIds.append(id);
        }
        if (allIds.isEmpty()) return;

        QUrl labelsUrl(QStringLiteral("https://www.wikidata.org/w/api.php"));
        QUrlQuery lq;
        lq.addQueryItem(QStringLiteral("action"), QStringLiteral("wbgetentities"));
        lq.addQueryItem(QStringLiteral("ids"), allIds.join(QLatin1Char('|')));
        lq.addQueryItem(QStringLiteral("props"), QStringLiteral("labels"));
        lq.addQueryItem(QStringLiteral("languages"), QStringLiteral("%1|en").arg(lang));
        lq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        labelsUrl.setQuery(lq);

        QNetworkRequest lreq(labelsUrl);
        lreq.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
        QNetworkReply *lreply = guard->m_netMgr->get(lreq);
        connect(lreply, &QNetworkReply::finished, guard.data(),
                [guard, lreply, castIds, dirIds, lang, mySummaryGen]() {
            lreply->deleteLater();
            if (!guard || *guard->m_summaryGen != mySummaryGen) return;
            if (lreply->error() != QNetworkReply::NoError) return;

            const QJsonObject entities = QJsonDocument::fromJson(lreply->readAll())
                .object().value(QStringLiteral("entities")).toObject();

            auto resolveNames = [&entities, &lang](const QStringList &qids) -> QString {
                QStringList names;
                for (const QString &id : qids) {
                    const QJsonObject labels = entities.value(id).toObject().value(QStringLiteral("labels")).toObject();
                    QString name = labels.value(lang).toObject().value(QStringLiteral("value")).toString();
                    if (name.isEmpty()) {
                        name = labels.value(QStringLiteral("en")).toObject().value(QStringLiteral("value")).toString();
                    }
                    if (!name.isEmpty() && !names.contains(name)) {
                        names.append(name);
                    }
                }
                return names.join(QStringLiteral(", "));
            };

            if (!castIds.isEmpty() && guard->m_editCast->text().trimmed().isEmpty()) {
                const QString castStr = resolveNames(castIds);
                if (!castStr.isEmpty()) {
                    guard->m_editCast->setText(castStr);
                    guard->m_castAutoFilled = true;
                }
            }
            if (!dirIds.isEmpty() && guard->m_editArtist->text().trimmed().isEmpty()) {
                const QString dirStr = resolveNames(dirIds);
                if (!dirStr.isEmpty()) {
                    guard->m_editArtist->setText(dirStr);
                    guard->m_directorAutoFilled = true;
                }
            }
        });
    });
}

void VideoTagDialog::fetchPosterFromUrl(const QUrl &url)
{
    if (!url.isValid()) return;
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
    const uint64_t myPosterGen = ++(*m_posterGen);
    QPointer<VideoTagDialog> guard(this);
    QNetworkReply *reply = m_netMgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, myPosterGen]() {
        reply->deleteLater();
        if (!guard || *guard->m_posterGen != myPosterGen) return;
        if (reply->error() != QNetworkReply::NoError) return;
        QPixmap pm;
        if (pm.loadFromData(reply->readAll()) && !pm.isNull()) {
            guard->m_posterPreview->setPoster(pm);
            guard->updateEmbedPosterAvailability();
        }
    });
}

void VideoTagDialog::onResultClicked(QListWidgetItem *item)
{
    if (!item) return;
    const QString pageTitle = item->data(kRolePageTitle).toString();
    const QString lang = item->data(kRoleLang).toString();
    if (pageTitle.isEmpty()) return;

    // Immediately dismiss the floating overlay popup so the full-width card is unobstructed
    hideResultsPopup();

    QString cleanTitle = pageTitle;
    static const QRegularExpression reDisambig(QStringLiteral(R"(\s*\([^\)]*\)\s*$)"));
    cleanTitle.remove(reDisambig);
    m_editTitle->setText(cleanTitle.trimmed());

    ++(*m_posterGen);
    if (m_posterPreview) m_posterPreview->setPoster(QPixmap());
    // Clear previously auto-filled fields so switching Wikipedia results never leaves stale metadata behind
    if (m_yearAutoFilled && m_editYear)         m_editYear->clear();
    if (m_directorAutoFilled && m_editArtist)   m_editArtist->clear();
    if (m_castAutoFilled && m_editCast)         m_editCast->clear();
    if (m_genreAutoFilled && m_editGenre)       m_editGenre->clear();
    if (m_synopsisAutoFilled && m_editSynopsis) m_editSynopsis->clear();
    updateEmbedPosterAvailability();

    const QString encoded = QString::fromUtf8(QUrl::toPercentEncoding(pageTitle));
    m_currentWikiUrl = QUrl(QStringLiteral("https://%1.wikipedia.org/wiki/%2").arg(lang, encoded));
    if (m_btnWikiLink) m_btnWikiLink->setVisible(true);

    QUrl sumUrl(QStringLiteral("https://%1.wikipedia.org/api/rest_v1/page/summary/%2").arg(lang, encoded));
    QNetworkRequest req(sumUrl);
    req.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
    m_lblFooterStatus->setText(tr("Loading details for \"%1\"...").arg(pageTitle));

    const uint64_t mySummaryGen = ++(*m_summaryGen);
    // Fetch structured section-0 Infobox in parallel to extract full Cast, Director, and Genre
    fetchInfoboxMetadata(pageTitle, lang, mySummaryGen);

    QPointer<VideoTagDialog> guard(this);
    QNetworkReply *reply = m_netMgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, lang, mySummaryGen]() {
        reply->deleteLater();
        if (!guard || *guard->m_summaryGen != mySummaryGen) return;
        if (reply->error() != QNetworkReply::NoError) {
            guard->m_lblFooterStatus->setText(tr("Title applied (could not fetch extra details)."));
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        const QString desc = obj.value(QStringLiteral("description")).toString();
        const QString extract = obj.value(QStringLiteral("extract")).toString().simplified();

        const QString pageUrlStr = obj.value(QStringLiteral("content_urls")).toObject()
                                      .value(QStringLiteral("desktop")).toObject()
                                      .value(QStringLiteral("page")).toString();
        if (!pageUrlStr.isEmpty()) {
            guard->m_currentWikiUrl = QUrl(pageUrlStr);
            if (guard->m_btnWikiLink) guard->m_btnWikiLink->setVisible(true);
        }

        static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
        QRegularExpressionMatch ym = reYear.match(desc);
        if (!ym.hasMatch()) ym = reYear.match(extract);
        if (ym.hasMatch() && (guard->m_editYear->text().trimmed().isEmpty() || guard->m_yearAutoFilled)) {
            guard->m_editYear->setText(ym.captured(1));
            guard->m_yearAutoFilled = true;
        }

        static const QRegularExpression reDir(
            QStringLiteral(R"((?:diretto da|directed by)\s+([A-ZÀ-Ý][^\.,;\(\)]{2,45}))"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch dm = reDir.match(extract);
        if (dm.hasMatch() && (guard->m_editArtist->text().trimmed().isEmpty() || guard->m_directorAutoFilled)) {
            guard->m_editArtist->setText(dm.captured(1).trimmed());
            guard->m_directorAutoFilled = true;
        }

        // Best-effort extraction of lead cast only when not already filled by the structured Infobox
        static const QRegularExpression reCast(
            QStringLiteral(R"((?:interpretato da|con protagonisti|starring)\s+([A-ZÀ-Ý][^\.\(\)]{3,85}))"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch cm = reCast.match(extract);
        if (cm.hasMatch() && guard->m_editCast->text().trimmed().isEmpty()) {
            guard->m_editCast->setText(cm.captured(1).trimmed());
            guard->m_castAutoFilled = true;
        }

        const QString parsedGenre = extractWikipediaGenre(desc, extract, lang);
        if (!parsedGenre.isEmpty() && (guard->m_editGenre->text().trimmed().isEmpty() || guard->m_genreAutoFilled)) {
            guard->m_editGenre->setText(parsedGenre);
            guard->m_genreAutoFilled = true;
        }

        if (!extract.isEmpty() && (guard->m_editSynopsis->toPlainText().trimmed().isEmpty() || guard->m_synopsisAutoFilled)) {
            QString shortPlot = extract;
            if (shortPlot.length() > 360) {
                const int dotPos = shortPlot.lastIndexOf(QLatin1Char('.'), 360);
                if (dotPos > 140) {
                    shortPlot = shortPlot.left(dotPos + 1);
                } else {
                    shortPlot = shortPlot.left(357).trimmed() + QStringLiteral("...");
                }
            }
            guard->m_editSynopsis->setPlainText(shortPlot);
            guard->m_synopsisAutoFilled = true;
        }

        const QString thumbUrl = obj.value(QStringLiteral("thumbnail")).toObject()
                                    .value(QStringLiteral("source")).toString();
        if (!thumbUrl.isEmpty()) {
            guard->fetchPosterFromUrl(QUrl(thumbUrl));
        }

        // Universal language-independent fallback via Wikidata (P161 cast / P57 director)
        const QString wikibaseId = obj.value(QStringLiteral("wikibase_item")).toString().trimmed();
        if (!wikibaseId.isEmpty() &&
            (guard->m_editCast->text().trimmed().isEmpty() || guard->m_editArtist->text().trimmed().isEmpty())) {
            guard->fetchWikidataFallback(wikibaseId, lang, mySummaryGen);
        }

        guard->m_lblFooterStatus->setText(tr("Metadata loaded from Wikipedia."));
    });
}

#include "video_tag_dialog.moc"
