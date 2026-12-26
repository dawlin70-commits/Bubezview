/**
 * @file video_tag_dialog.cpp
 * @brief Implementation of the split-view VideoTagDialog ("Media Card" layout).
 */

#include "video_tag_dialog.h"
#include "core/services/theme_manager.h"

#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRegularExpression>
#include <QStyledItemDelegate>
#include <QTextDocumentFragment>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

namespace {

constexpr int kRolePageTitle = Qt::UserRole;
constexpr int kRoleLang      = Qt::UserRole + 1;
constexpr int kRoleSubtitle  = Qt::UserRole + 2;

/**
 * @brief Renders a crisp monochrome magnifying glass QIcon for the search box.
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
 * @brief Custom delegate painting each Wikipedia search result as a modern
 *        rounded card with bold title, 1-line muted subtitle, blue focus ring,
 *        and a crisp right-aligned checkmark when selected.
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
        return QSize(option.rect.width(), 60);
    }

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        const bool selected = (option.state & QStyle::State_Selected);
        const bool hovered  = (option.state & QStyle::State_MouseOver);

        QRectF cardRect = QRectF(option.rect).adjusted(1.5, 3.0, -4.0, -3.0);

        QColor bg;
        QColor border;
        qreal borderWidth = 1.0;

        if (selected) {
            bg = m_dark ? QColor(59, 130, 246, 42) : QColor(59, 130, 246, 26);
            border = QColor(QStringLiteral("#4a86ff"));
            borderWidth = 1.5;
        } else if (hovered) {
            bg = m_dark ? QColor(255, 255, 255, 18) : QColor(15, 23, 42, 14);
            border = m_dark ? QColor(255, 255, 255, 38) : QColor(15, 23, 42, 36);
        } else {
            bg = m_dark ? QColor(255, 255, 255, 10) : QColor(15, 23, 42, 8);
            border = m_dark ? QColor(255, 255, 255, 24) : QColor(15, 23, 42, 22);
        }

        QPainterPath path;
        path.addRoundedRect(cardRect, 9.0, 9.0);
        painter->fillPath(path, bg);
        painter->setPen(QPen(border, borderWidth));
        painter->drawPath(path);

        // Text area (reserve right margin for the checkmark when selected)
        const qreal rightPad = selected ? 34.0 : 12.0;
        const QRectF textArea = cardRect.adjusted(12.0, 7.0, -rightPad, -7.0);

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
        const QRectF titleRect(textArea.left(), textArea.top(), textArea.width(), 20.0);
        painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, elidedTitle);

        if (!subtitle.isEmpty()) {
            QFontMetrics subFm(subFont);
            const QString elidedSub = subFm.elidedText(subtitle, Qt::ElideRight, int(textArea.width()));
            painter->setFont(subFont);
            painter->setPen(subColor);
            const QRectF subRect(textArea.left(), textArea.top() + 21.0, textArea.width(), 18.0);
            painter->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter, elidedSub);
        }

        // Draw blue checkmark on the right for the active/selected result
        if (selected) {
            const qreal cx = cardRect.right() - 18.0;
            const qreal cy = cardRect.center().y();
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
 * @class VideoToggleSwitch
 * @brief Self-contained capsule toggle switch (iOS/macOS style) for the batch-apply option.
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
        setFixedSize(40, 22);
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

        const QRectF trackRect(0.5, 0.5, width() - 1.0, height() - 1.0);
        const qreal radius = trackRect.height() / 2.0;

        QColor trackColor;
        if (isChecked()) {
            trackColor = QColor(QStringLiteral("#4a86ff"));
        } else {
            trackColor = m_dark ? QColor(QStringLiteral("#3f4654"))
                                : QColor(QStringLiteral("#cbd5e1"));
        }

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
{
    setDialogTitle(tr("Video Tags"));
    setResizable(true);
    setMinimumSize(780, 505);
    resize(850, 525);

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
    root->setSpacing(14);

    // Header file selector pill (attached to FramelessDialog's header bar in updateThemeStyles)
    if (m_entries.size() > 1) {
        m_comboTarget = new QComboBox(headerBar());
        m_comboTarget->setObjectName(QStringLiteral("VideoTagHeaderCombo"));
        m_comboTarget->setCursor(Qt::PointingHandCursor);
        m_comboTarget->setMinimumWidth(240);
        m_comboTarget->setMaximumWidth(360);
        m_comboTarget->setFixedHeight(32);
        for (const VideoEntry &e : m_entries) {
            const bool hasTags = !e.title.trimmed().isEmpty() || !e.artist.trimmed().isEmpty() ||
                                 !e.genre.trimmed().isEmpty() || !e.year.trimmed().isEmpty();
            const QString fname = QFileInfo(e.path).fileName();
            const QString label = hasTags ? QStringLiteral("🏷 %1").arg(fname) : fname;
            m_comboTarget->addItem(label, e.path);
        }
        connect(m_comboTarget, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, &VideoTagDialog::onTargetChanged);
    } else if (!m_entries.isEmpty()) {
        m_lblSingleFile = new QLabel(QFileInfo(m_entries.first().path).fileName(), headerBar());
        m_lblSingleFile->setObjectName(QStringLiteral("VideoTagHeaderPill"));
        m_lblSingleFile->setMaximumWidth(360);
        m_lblSingleFile->setFixedHeight(30);
        m_lblSingleFile->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    }

    // Hairline divider separating header from split body
    m_headerDivider = new QFrame(this);
    m_headerDivider->setFrameShape(QFrame::HLine);
    m_headerDivider->setFixedHeight(1);
    root->addWidget(m_headerDivider);

    // =========================================================================
    // Main Two-Column Split Body
    // =========================================================================
    auto *splitRow = new QHBoxLayout();
    splitRow->setContentsMargins(0, 2, 0, 2);
    splitRow->setSpacing(20);

    // --- Left Column: Video Details Form ---
    auto *leftCol = new QVBoxLayout();
    leftCol->setContentsMargins(2, 4, 2, 0);
    leftCol->setSpacing(12);

    m_lblDetailsHeading = new QLabel(tr("Video details"), this);
    leftCol->addWidget(m_lblDetailsHeading);

    auto makeFieldLabel = [this](const QString &text) {
        auto *lbl = new QLabel(text, this);
        m_fieldLabels.append(lbl);
        return lbl;
    };

    // Title
    auto *titleGroup = new QVBoxLayout();
    titleGroup->setSpacing(5);
    titleGroup->addWidget(makeFieldLabel(tr("Title")));
    m_editTitle = new QLineEdit(this);
    m_editTitle->setFixedHeight(36);
    m_editTitle->setPlaceholderText(tr("Video title (e.g. Vacation, Birthday, Movie Title)"));
    titleGroup->addWidget(m_editTitle);
    leftCol->addLayout(titleGroup);

    // Year + Genre side-by-side
    auto *yearGenreRow = new QHBoxLayout();
    yearGenreRow->setSpacing(12);

    auto *yearGroup = new QVBoxLayout();
    yearGroup->setSpacing(5);
    yearGroup->addWidget(makeFieldLabel(tr("Year")));
    m_editYear = new QLineEdit(this);
    m_editYear->setFixedHeight(36);
    m_editYear->setPlaceholderText(QStringLiteral("YYYY"));
    yearGroup->addWidget(m_editYear);

    auto *genreGroup = new QVBoxLayout();
    genreGroup->setSpacing(5);
    genreGroup->addWidget(makeFieldLabel(tr("Genre")));
    m_editGenre = new QLineEdit(this);
    m_editGenre->setFixedHeight(36);
    m_editGenre->setPlaceholderText(tr("e.g. Sci-Fi, Family, Travel"));
    connect(m_editGenre, &QLineEdit::textEdited, this, [this]() {
        m_genreAutoFilled = false;
    });
    genreGroup->addWidget(m_editGenre);

    yearGenreRow->addLayout(yearGroup, 4);
    yearGenreRow->addLayout(genreGroup, 6);
    leftCol->addLayout(yearGenreRow);

    // Director / Author
    auto *artistGroup = new QVBoxLayout();
    artistGroup->setSpacing(5);
    artistGroup->addWidget(makeFieldLabel(tr("Director / Author")));
    m_editArtist = new QLineEdit(this);
    m_editArtist->setFixedHeight(36);
    m_editArtist->setPlaceholderText(tr("Director, subject, people, or author (optional)"));
    artistGroup->addWidget(m_editArtist);
    leftCol->addLayout(artistGroup);

    // Optional batch-apply capsule toggle switch (multi-selection only)
    if (m_entries.size() > 1) {
        leftCol->addSpacing(6);
        auto *toggleRow = new QHBoxLayout();
        toggleRow->setSpacing(10);
        m_toggleApplyAll = new VideoToggleSwitch(this);
        m_toggleApplyAll->setChecked(false);
        m_lblApplyAll = new QLabel(tr("Apply to all %1 selected videos").arg(m_entries.size()), this);
        m_lblApplyAll->setCursor(Qt::PointingHandCursor);
        // Allow clicking the text label to toggle the switch
        m_lblApplyAll->installEventFilter(this);
        toggleRow->addWidget(m_toggleApplyAll);
        toggleRow->addWidget(m_lblApplyAll, 1);
        leftCol->addLayout(toggleRow);
    }

    leftCol->addStretch(1);
    splitRow->addLayout(leftCol, 11);

    // --- Right Column: Elevated Wikipedia Search Card ---
    m_wikiCard = new QFrame(this);
    m_wikiCard->setObjectName(QStringLiteral("WikiSearchCard"));
    auto *wikiLay = new QVBoxLayout(m_wikiCard);
    wikiLay->setContentsMargins(14, 14, 14, 12);
    wikiLay->setSpacing(10);

    m_lblWikiHeading = new QLabel(tr("Search Wikipedia"), m_wikiCard);
    wikiLay->addWidget(m_lblWikiHeading);

    auto *searchRow = new QHBoxLayout();
    searchRow->setSpacing(8);

    m_editQuery = new QLineEdit(m_wikiCard);
    m_editQuery->setFixedHeight(34);
    m_editQuery->setPlaceholderText(tr("Movie or series title..."));
    connect(m_editQuery, &QLineEdit::returnPressed, this, &VideoTagDialog::onRunSearch);
    searchRow->addWidget(m_editQuery, 1);

    m_comboLang = new QComboBox(m_wikiCard);
    m_comboLang->setFixedHeight(34);
    m_comboLang->setFixedWidth(64);
    m_comboLang->setCursor(Qt::PointingHandCursor);
    const QString sysLang = QLocale::system().name().left(2).toLower();
    const QStringList langs = {
        QStringLiteral("it"), QStringLiteral("en"),
        QStringLiteral("de"), QStringLiteral("es"), QStringLiteral("fr")
    };
    for (const QString &l : langs) m_comboLang->addItem(l.toUpper(), l);
    const int langIdx = m_comboLang->findData(sysLang);
    m_comboLang->setCurrentIndex(langIdx >= 0 ? langIdx : 1);
    searchRow->addWidget(m_comboLang);

    m_btnSearch = new QPushButton(tr("Search"), m_wikiCard);
    m_btnSearch->setObjectName(QStringLiteral("VideoTagPrimaryBtn"));
    m_btnSearch->setFixedHeight(34);
    m_btnSearch->setCursor(Qt::PointingHandCursor);
    m_btnSearch->setAutoDefault(false);
    m_btnSearch->setDefault(false);
    connect(m_btnSearch, &QPushButton::clicked, this, &VideoTagDialog::onRunSearch);
    searchRow->addWidget(m_btnSearch);
    wikiLay->addLayout(searchRow);

    m_listResults = new QListWidget(m_wikiCard);
    m_listResults->setObjectName(QStringLiteral("WikiResultList"));
    m_listResults->setFrameShape(QFrame::NoFrame);
    m_listResults->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_listResults->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_listResults->setSelectionMode(QAbstractItemView::SingleSelection);
    m_listResults->setMouseTracking(true);
    m_listResults->setItemDelegate(new WikiResultCardDelegate(m_listResults));
    connect(m_listResults, &QListWidget::itemClicked, this, &VideoTagDialog::onResultClicked);
    wikiLay->addWidget(m_listResults, 1);

    m_lblSearchStatus = new QLabel(tr("Search Wikipedia to auto-fill title, year, and genre."), m_wikiCard);
    m_lblSearchStatus->setWordWrap(true);
    wikiLay->addWidget(m_lblSearchStatus);

    splitRow->addWidget(m_wikiCard, 10);
    root->addLayout(splitRow, 1);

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
    footerRow->addStretch(1);

    m_btnCancel = new QPushButton(tr("Cancel"), this);
    m_btnCancel->setObjectName(QStringLiteral("VideoTagGhostBtn"));
    m_btnCancel->setFixedHeight(36);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    m_btnCancel->setAutoDefault(false);
    m_btnCancel->setDefault(false);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btnApply = new QPushButton(tr("Apply Tags"), this);
    m_btnApply->setObjectName(QStringLiteral("VideoTagPrimaryBtn"));
    m_btnApply->setFixedHeight(36);
    m_btnApply->setCursor(Qt::PointingHandCursor);
    m_btnApply->setAutoDefault(false);
    m_btnApply->setDefault(false);
    connect(m_btnApply, &QPushButton::clicked, this, &QDialog::accept);

    footerRow->addWidget(m_btnCancel);
    footerRow->addWidget(m_btnApply);
    root->addLayout(footerRow);
}

void VideoTagDialog::attachHeaderFileWidget()
{
    QWidget *fileWidget = m_comboTarget ? static_cast<QWidget *>(m_comboTarget)
                                        : static_cast<QWidget *>(m_lblSingleFile);
    if (!fileWidget || !headerBar() || !headerBar()->layout()) return;

    auto *hLay = qobject_cast<QHBoxLayout *>(headerBar()->layout());
    if (!hLay) return;

    hLay->removeWidget(fileWidget);

    if (ThemeManager::closeButtonPosition() == CloseButtonPosition::Left) {
        hLay->addWidget(fileWidget);
    } else {
        // Insert just before the right-aligned close button
        const int closeIdx = hLay->indexOf(closeButton());
        if (closeIdx >= 0) {
            hLay->insertWidget(closeIdx, fileWidget);
        } else {
            hLay->addWidget(fileWidget);
        }
    }
}

void VideoTagDialog::updateThemeStyles()
{
    FramelessDialog::updateThemeStyles();
    attachHeaderFileWidget();

    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDark(active) || active == ThemePreset::ZincGray;

    const QString textPrimary   = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString textMuted     = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString inputBg       = isDark ? QStringLiteral("#262b33") : QStringLiteral("#ffffff");
    const QString inputBorder   = isDark ? QStringLiteral("rgba(255, 255, 255, 0.12)")
                                         : QColor(15, 23, 42, 34).name(QColor::HexArgb);
    const QString cardBg        = isDark ? QStringLiteral("rgba(255, 255, 255, 0.04)")
                                         : QStringLiteral("rgba(255, 255, 255, 0.72)");
    const QString cardBorder    = isDark ? QStringLiteral("rgba(255, 255, 255, 0.09)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.10)");
    const QString dividerColor  = isDark ? QStringLiteral("rgba(255, 255, 255, 0.08)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.10)");
    const QString pillBg        = isDark ? QStringLiteral("rgba(255, 255, 255, 0.06)")
                                         : QStringLiteral("rgba(255, 255, 255, 0.85)");
    const QString ghostHoverBg  = isDark ? QStringLiteral("rgba(255, 255, 255, 0.08)")
                                         : QStringLiteral("rgba(15, 23, 42, 0.07)");

    if (m_headerDivider) {
        m_headerDivider->setStyleSheet(QStringLiteral("background: %1; border: none;").arg(dividerColor));
    }
    if (m_footerDivider) {
        m_footerDivider->setStyleSheet(QStringLiteral("background: %1; border: none;").arg(dividerColor));
    }

    const QString headingStyle = QStringLiteral(
        "color: %1; font-size: 14px; font-weight: 600; background: transparent;").arg(textPrimary);
    if (m_lblDetailsHeading) m_lblDetailsHeading->setStyleSheet(headingStyle);
    if (m_lblWikiHeading)    m_lblWikiHeading->setStyleSheet(headingStyle);

    const QString labelStyle = QStringLiteral(
        "color: %1; font-size: 12px; font-weight: 500; background: transparent;").arg(textMuted);
    for (QLabel *lbl : m_fieldLabels) {
        if (lbl) lbl->setStyleSheet(labelStyle);
    }
    if (m_lblApplyAll) {
        m_lblApplyAll->setStyleSheet(QStringLiteral(
            "color: %1; font-size: 13px; background: transparent;").arg(textPrimary));
    }
    if (m_lblSearchStatus) {
        m_lblSearchStatus->setStyleSheet(QStringLiteral(
            "color: %1; font-size: 11px; background: transparent;").arg(textMuted));
    }

    const QString inputStyle = QStringLiteral(
        "QLineEdit {"
        "  background-color: %1;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 8px;"
        "  padding: 0px 11px;"
        "  font-size: 13px;"
        "  selection-background-color: #4a86ff;"
        "  selection-color: #ffffff;"
        "}"
        "QLineEdit:focus {"
        "  border: 1.5px solid #4a86ff;"
        "}"
    ).arg(inputBg, textPrimary, inputBorder);

    for (QLineEdit *ed : {m_editTitle, m_editYear, m_editGenre, m_editArtist, m_editQuery}) {
        if (ed) ed->setStyleSheet(inputStyle);
    }

    // Refresh leading search icon inside Wikipedia query box
    if (m_editQuery) {
        for (QAction *act : m_editQuery->actions()) {
            m_editQuery->removeAction(act);
        }
        m_editQuery->addAction(createSearchIcon(QColor(textMuted)), QLineEdit::LeadingPosition);
    }

    const QString comboStyle = QStringLiteral(
        "QComboBox {"
        "  background-color: %1;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 8px;"
        "  padding: 0px 10px;"
        "  font-size: 12.5px;"
        "}"
        "QComboBox:hover {"
        "  border-color: #4a86ff;"
        "}"
        "QComboBox::drop-down {"
        "  border: none;"
        "  width: 22px;"
        "}"
        "QComboBox QAbstractItemView {"
        "  background-color: %4;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 8px;"
        "  selection-background-color: #4a86ff;"
        "  selection-color: #ffffff;"
        "  outline: 0;"
        "}"
    ).arg(pillBg, textPrimary, inputBorder, inputBg);

    if (m_comboTarget) m_comboTarget->setStyleSheet(comboStyle);
    if (m_comboLang)   m_comboLang->setStyleSheet(comboStyle);

    if (m_lblSingleFile) {
        m_lblSingleFile->setStyleSheet(QStringLiteral(
            "QLabel {"
            "  background-color: %1;"
            "  color: %2;"
            "  border: 1px solid %3;"
            "  border-radius: 8px;"
            "  padding: 0px 12px;"
            "  font-size: 12.5px;"
            "}"
        ).arg(pillBg, textPrimary, inputBorder));
    }

    if (m_wikiCard) {
        m_wikiCard->setStyleSheet(QStringLiteral(
            "QFrame#WikiSearchCard {"
            "  background-color: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 12px;"
            "}"
        ).arg(cardBg, cardBorder));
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

    if (m_toggleApplyAll) {
        m_toggleApplyAll->setDarkPalette(isDark);
    }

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
}

void VideoTagDialog::loadEntryIntoFields(int index)
{
    if (index < 0 || index >= m_entries.size()) return;
    const VideoEntry &e = m_entries.at(index);
    m_editTitle->setText(e.title);
    m_editArtist->setText(e.artist);
    m_editYear->setText(e.year);
    m_editGenre->setText(e.genre);
    m_genreAutoFilled = false;

    const QString initialQuery = !e.title.trimmed().isEmpty()
        ? e.title.trimmed()
        : cleanVideoQuery(QFileInfo(e.path).completeBaseName());
    m_editQuery->setText(initialQuery);
}

void VideoTagDialog::onTargetChanged(int index)
{
    loadEntryIntoFields(index);
}

bool VideoTagDialog::eventFilter(QObject *obj, QEvent *ev)
{
    if (obj == m_lblApplyAll && ev && ev->type() == QEvent::MouseButtonRelease) {
        if (m_toggleApplyAll) {
            m_toggleApplyAll->toggle();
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

QString VideoTagDialog::titleValue() const  { return m_editTitle  ? m_editTitle->text().trimmed()  : QString(); }
QString VideoTagDialog::artistValue() const { return m_editArtist ? m_editArtist->text().trimmed() : QString(); }
QString VideoTagDialog::yearValue() const   { return m_editYear   ? m_editYear->text().trimmed()   : QString(); }
QString VideoTagDialog::genreValue() const  { return m_editGenre  ? m_editGenre->text().trimmed()  : QString(); }

void VideoTagDialog::setFieldValues(const QString &title,
                                    const QString &year,
                                    const QString &genre,
                                    const QString &artist)
{
    if (m_editTitle)  m_editTitle->setText(title);
    if (m_editYear)   m_editYear->setText(year);
    if (m_editGenre)  m_editGenre->setText(genre);
    if (m_editArtist) m_editArtist->setText(artist);
}

void VideoTagDialog::setMockSearchResults(const QString &query,
                                          const QList<WikiResult> &results,
                                          int selectedIndex)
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
    if (m_lblSearchStatus && !results.isEmpty()) {
        m_lblSearchStatus->setText(tr("Metadata loaded from Wikipedia. Review and click Apply Tags."));
    }
}

QString VideoTagDialog::cleanVideoQuery(const QString &raw)
{
    QString s = raw;
    s.replace(QLatin1Char('.'), QLatin1Char(' '));
    s.replace(QLatin1Char('_'), QLatin1Char(' '));

    // Strip bracketed tags/years first so tokens inside [...] or (...) cannot affect the title
    static const QRegularExpression reBrackets(
        QStringLiteral(R"(\[[^\]]*\]|\([^\)]*\)|\{[^\}]*\})"));
    s.remove(reBrackets);

    // Remove standalone release/codec/language tokens without truncating the rest of the line
    static const QRegularExpression reJunk(
        QStringLiteral(R"(\b(2160p|1080p|720p|480p|4k|uhd|hdr|bluray|bdrip|brrip|webrip|web-dl|hdtv|dvdrip|divx|xvid|x264|x265|h264|h265|hevc|av1|aac|ac3|dts|ita|eng|sub|multi|proper|repack)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    s.remove(reJunk);

    // Trim leftover leading/trailing separator punctuation
    static const QRegularExpression reEdgeSep(
        QStringLiteral(R"(^[\s\-–—|,;:]+|[\s\-–—|,;:]+$)"));
    s = s.simplified();
    s.remove(reEdgeSep);
    const QString cleaned = s.simplified();
    if (!cleaned.isEmpty()) return cleaned;

    // Fallback to raw filename if stripping leaves nothing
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

    // Fallback: avoid dumping noisy boilerplate like "film del 2012 diretto da ..."
    static const QRegularExpression reFilmBoilerplate(
        QStringLiteral(R"(^(?:film|pellicola|serie\s+televisiva)\b.*(?:dirett[oa]\s+da|directed\s+by))"),
        QRegularExpression::CaseInsensitiveOption);
    if (!description.trimmed().isEmpty() && !reFilmBoilerplate.match(description.trimmed()).hasMatch()) {
        return description.trimmed().left(50);
    }
    return QString();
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
    uq.addQueryItem(QStringLiteral("srlimit"), QStringLiteral("8"));
    uq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
    url.setQuery(uq);

    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
    m_btnSearch->setEnabled(false);
    m_lblSearchStatus->setText(tr("Searching Wikipedia (%1)...").arg(lang.toUpper()));
    m_listResults->clear();

    const uint64_t mySearchGen = ++(*m_searchGen);
    QPointer<VideoTagDialog> guard(this);
    QNetworkReply *reply = m_netMgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, lang, mySearchGen]() {
        reply->deleteLater();
        if (!guard || *guard->m_searchGen != mySearchGen) return;
        guard->m_btnSearch->setEnabled(true);
        if (reply->error() != QNetworkReply::NoError) {
            guard->m_lblSearchStatus->setText(tr("Search error: %1").arg(reply->errorString()));
            return;
        }
        const QJsonArray arr = QJsonDocument::fromJson(reply->readAll())
            .object().value(QStringLiteral("query")).toObject()
            .value(QStringLiteral("search")).toArray();
        if (arr.isEmpty()) {
            guard->m_lblSearchStatus->setText(tr("No results found on Wikipedia (%1).").arg(lang.toUpper()));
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
        guard->m_lblSearchStatus->setText(tr("Click a result above to fill in the tags."));
    });
}

void VideoTagDialog::onResultClicked(QListWidgetItem *item)
{
    if (!item) return;
    const QString pageTitle = item->data(kRolePageTitle).toString();
    const QString lang = item->data(kRoleLang).toString();
    if (pageTitle.isEmpty()) return;

    // Clean disambiguation suffix like "John Carter (film)" -> "John Carter"
    QString cleanTitle = pageTitle;
    static const QRegularExpression reDisambig(QStringLiteral(R"(\s*\([^\)]*\)\s*$)"));
    cleanTitle.remove(reDisambig);
    m_editTitle->setText(cleanTitle.trimmed());

    const QString encoded = QString::fromUtf8(QUrl::toPercentEncoding(pageTitle));
    QUrl sumUrl(QStringLiteral("https://%1.wikipedia.org/api/rest_v1/page/summary/%2").arg(lang, encoded));
    QNetworkRequest req(sumUrl);
    req.setRawHeader("User-Agent", QByteArray("BubezView/0.5 (https://github.com/davide/bubezview)"));
    m_lblSearchStatus->setText(tr("Loading details for \"%1\"...").arg(pageTitle));

    const uint64_t mySummaryGen = ++(*m_summaryGen);
    QPointer<VideoTagDialog> guard(this);
    QNetworkReply *reply = m_netMgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply, lang, mySummaryGen]() {
        reply->deleteLater();
        if (!guard || *guard->m_summaryGen != mySummaryGen) return;
        if (reply->error() != QNetworkReply::NoError) {
            guard->m_lblSearchStatus->setText(tr("Title applied (could not fetch extra details)."));
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        const QString desc = obj.value(QStringLiteral("description")).toString();
        const QString extract = obj.value(QStringLiteral("extract")).toString();

        static const QRegularExpression reYear(QStringLiteral(R"(\b(19\d{2}|20\d{2})\b)"));
        QRegularExpressionMatch ym = reYear.match(desc);
        if (!ym.hasMatch()) ym = reYear.match(extract);
        if (ym.hasMatch()) guard->m_editYear->setText(ym.captured(1));

        // Extract director if mentioned in Italian or English summary
        static const QRegularExpression reDir(
            QStringLiteral(R"((?:diretto da|directed by)\s+([A-ZÀ-Ý][^\.,;\(\)]{2,45}))"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch dm = reDir.match(extract);
        if (dm.hasMatch()) guard->m_editArtist->setText(dm.captured(1).trimmed());

        const QString parsedGenre = extractWikipediaGenre(desc, extract, lang);
        if (!parsedGenre.isEmpty() && (guard->m_editGenre->text().trimmed().isEmpty() || guard->m_genreAutoFilled)) {
            guard->m_editGenre->setText(parsedGenre);
            guard->m_genreAutoFilled = true;
        }
        guard->m_lblSearchStatus->setText(tr("Metadata loaded from Wikipedia. Review and click Apply Tags."));
    });
}

#include "video_tag_dialog.moc"
