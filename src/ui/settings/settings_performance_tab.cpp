/**
 * @file settings_performance_tab.cpp
 * @brief Implementation of the performance, build strategy, optimization mode, and memory/GPU settings tab.
 */

#include "settings_performance_tab.h"
#include "settings_appearance_tab.h"
#include "build_config.h"
#include "preload_cache_manager.h"
#include "fallback_notice_dialog.h"
#include "frameless_dialog.h"
#include "gpu_acceleration_manager.h"
#include "theme_manager.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QButtonGroup>
#include <QComboBox>
#include <QListView>
#include <QFrame>
#include <QEvent>
#include <QMouseEvent>
#include <QSettings>
#include <QScrollArea>
#include <QSignalBlocker>

#ifndef BUBEZ_OPT_LEVEL
#define BUBEZ_OPT_LEVEL "O2"
#endif

static QFrame *createDivider(QWidget *parent)
{
    QFrame *line = new QFrame(parent);
    line->setObjectName(QStringLiteral("RowDivider"));
    line->setFrameShape(QFrame::HLine);
    line->setFrameShadow(QFrame::Plain);
    return line;
}

static QFrame *createVerticalDivider(QWidget *parent)
{
    QFrame *line = new QFrame(parent);
    line->setObjectName(QStringLiteral("ColDivider"));
    line->setFrameShape(QFrame::VLine);
    line->setFrameShadow(QFrame::Plain);
    return line;
}

SettingsPerformanceTab::SettingsPerformanceTab(QWidget *parent)
    : QWidget(parent)
    , m_optLevel(QStringLiteral("O2"))
{
    BuildConfig &bcfg = BuildConfig::instance();
    bcfg.load();

    // Use the actual optimization level compiled into the running binary (BUBEZ_OPT_LEVEL)
    // as the ground-truth baseline so Settings stays in sync with CLI/external builds.
    const QString compiledOpt = QStringLiteral(BUBEZ_OPT_LEVEL);
    if (compiledOpt == QLatin1String("O2") || compiledOpt == QLatin1String("O3")) {
        m_optLevel = compiledOpt;
        if (bcfg.optimizationLevel() != compiledOpt) {
            bcfg.setOptimizationLevel(compiledOpt);
        }
    } else {
        m_optLevel = bcfg.optimizationLevel();
        if (m_optLevel != QLatin1String("O2") && m_optLevel != QLatin1String("O3")) {
            m_optLevel = QStringLiteral("O2");
        }
    }
    m_initialOptLevel = m_optLevel;
    m_initialCpuProfile = bcfg.cpuProfile();
    m_initialCustomFlags = bcfg.customCompilerFlags();

    m_activeProfile = detectActiveProfile();
    m_initialProfile = m_activeProfile;

    setupUi();
    syncProfileUi();
    updateThemeStyles();
}

SettingsPerformanceTab::Profile SettingsPerformanceTab::detectActiveProfile() const
{
    BuildConfig &bcfg = BuildConfig::instance();
    BuildConfig::HardwareProfile hp = bcfg.activeHardwareProfile();
    switch (hp) {
    case BuildConfig::HardwareProfile::SystemPackages:
        return Profile::SystemPackages;
    case BuildConfig::HardwareProfile::MissingOnly:
        return Profile::MissingOnly;
    case BuildConfig::HardwareProfile::AllStable:
    case BuildConfig::HardwareProfile::AllSource:
    case BuildConfig::HardwareProfile::Custom:
        return Profile::AllStable;
    }
    return Profile::MissingOnly;
}

void SettingsPerformanceTab::syncOptimizationModeUi()
{
    const bool isO3 = (m_optLevel == QLatin1String("O3"));
    if (m_btnOptO2 && m_btnOptO3) {
        const QSignalBlocker b2(m_btnOptO2);
        const QSignalBlocker b3(m_btnOptO3);
        m_btnOptO2->setChecked(!isO3);
        m_btnOptO3->setChecked(isO3);
    }
    if (m_lblOptModeSub) {
        if (isO3) {
            m_lblOptModeSub->setText(tr("Heavy computation for large images, PDFs, archives, and OCR (-O3)."));
        } else {
            m_lblOptModeSub->setText(tr("Snappier startup and lightweight everyday use (-O2)."));
        }
    }
}

void SettingsPerformanceTab::syncProfileUi()
{
    if (!m_comboProfile) return;
    const QSignalBlocker blocker(m_comboProfile);

    int idx = m_comboProfile->findData(static_cast<int>(m_activeProfile));
    if (idx >= 0) {
        m_comboProfile->setCurrentIndex(idx);
    }

    const bool isAppImage = !qEnvironmentVariable("APPIMAGE").isEmpty();
    if (m_grpCompiler) {
        m_grpCompiler->setProperty("appImageDisabled", isAppImage);
    }

    if (isAppImage) {
        m_comboProfile->setEnabled(false);
        if (m_btnResetNotices) m_btnResetNotices->setEnabled(false);
        if (m_btnOptO2) m_btnOptO2->setEnabled(false);
        if (m_btnOptO3) m_btnOptO3->setEnabled(false);
        if (m_lblOptHint) {
            m_lblOptHint->setText(tr("📦 Features not available in AppImage mode (precompiled portable package)."));
        }
        if (m_appImageOverlay && m_grpCompiler) {
            m_appImageOverlay->setGeometry(m_grpCompiler->rect());
            m_appImageOverlay->show();
            m_appImageOverlay->raise();
        }
        syncOptimizationModeUi();
        return;
    }

    if (m_appImageOverlay) {
        m_appImageOverlay->hide();
    }

    m_comboProfile->setEnabled(true);
    if (m_btnResetNotices) {
        m_btnResetNotices->setEnabled(true);
    }

    if (m_btnOptO2 && m_btnOptO3) {
        m_btnOptO2->setEnabled(true);
        m_btnOptO3->setEnabled(true);
        m_btnOptO2->setToolTip(tr("Balanced compilation (-O2): smaller binary, faster startup, ideal for quick everyday use."));
        m_btnOptO3->setToolTip(tr("Aggressive compilation (-O3): higher throughput for heavy files, large images, PDFs, and OCR."));
    }

    if (m_lblOptHint) {
        switch (m_activeProfile) {
        case Profile::SystemPackages:
            m_lblOptHint->setText(tr("🔒 Requires administrator permissions (sudo) to install distribution packages."));
            break;
        case Profile::MissingOnly:
            m_lblOptHint->setText(tr("✨ Does not touch the system and does not ask for a password (all in your Home)."));
            break;
        case Profile::AllStable:
        case Profile::AllSource:
            m_lblOptHint->setText(tr("⚡ Native compilation with advanced CPU instructions — for powerful PCs only."));
            break;
        }
    }

    syncOptimizationModeUi();
}

void SettingsPerformanceTab::selectProfile(Profile profile)
{
    if (!qEnvironmentVariable("APPIMAGE").isEmpty()) {
        return;
    }

    BuildConfig &bcfg = BuildConfig::instance();

    switch (profile) {
    case Profile::SystemPackages:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::SystemPackages);
        break;
    case Profile::MissingOnly:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::MissingOnly);
        break;
    case Profile::AllStable:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::AllStable);
        break;
    case Profile::AllSource:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::AllSource);
        break;
    default:
        break;
    }

    m_optLevel = bcfg.optimizationLevel();
    if (m_optLevel != QLatin1String("O2") && m_optLevel != QLatin1String("O3")) {
        m_optLevel = QStringLiteral("O2");
    }
    m_activeProfile = profile;
    syncProfileUi();

    if (m_switchPreload) {
        QSettings settings("Bubez", "BubezView");
        int curDist = settings.value("prefetch_distance", 1).toInt();
        m_switchPreload->setCheckedAnimated(curDist > 0);
    }

    emit pendingStateChanged();
}

void SettingsPerformanceTab::selectOptimizationLevel(const QString &level)
{
    if (!qEnvironmentVariable("APPIMAGE").isEmpty()) {
        return;
    }
    if (level != QLatin1String("O2") && level != QLatin1String("O3")) {
        return;
    }
    if (m_optLevel == level) {
        syncOptimizationModeUi();
        return;
    }

    m_optLevel = level;
    BuildConfig &bcfg = BuildConfig::instance();
    bcfg.setOptimizationLevel(m_optLevel);
    bcfg.save();

    syncOptimizationModeUi();
    emit pendingStateChanged();
}

void SettingsPerformanceTab::onProfileComboChanged(int index)
{
    if (index < 0 || !m_comboProfile) return;
    int data = m_comboProfile->itemData(index).toInt();
    selectProfile(static_cast<Profile>(data));
}

void SettingsPerformanceTab::onStandbyComboChanged(int index)
{
    Q_UNUSED(index);
    if (!m_comboStandby) return;
    int minutes = m_comboStandby->currentData().toInt();
    QSettings settings("Bubez", "BubezView");
    settings.setValue("background_keep_alive_minutes", minutes);
}

void SettingsPerformanceTab::showAppImageUnavailableNotice()
{
    FramelessDialog::showMessage(
        this,
        tr("AppImage Mode"),
        tr("These features are not available in AppImage mode.\n\n"
           "All engines and modules are already precompiled inside the portable AppImage package."),
        FramelessDialog::MessageSeverity::Info
    );
}

bool SettingsPerformanceTab::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_grpCompiler && event->type() == QEvent::Resize) {
        if (m_appImageOverlay && m_appImageOverlay->isVisible()) {
            m_appImageOverlay->setGeometry(m_grpCompiler->rect());
            m_appImageOverlay->raise();
        }
    } else if (watched == m_appImageOverlay && event->type() == QEvent::MouseButtonPress) {
        auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton) {
            showAppImageUnavailableNotice();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QWidget *SettingsPerformanceTab::createSettingRow(const QString &title, QWidget *control, QWidget *parent, const QString &subtitle)
{
    QWidget *rowWidget = new QWidget(parent);
    QHBoxLayout *rowLayout = new QHBoxLayout(rowWidget);
    rowLayout->setContentsMargins(0, 2, 0, 2);
    rowLayout->setSpacing(14);

    QVBoxLayout *textLayout = new QVBoxLayout();
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(1);

    QLabel *lblTitle = new QLabel(title, rowWidget);
    lblTitle->setObjectName(QStringLiteral("RowTitle"));
    textLayout->addWidget(lblTitle);

    if (!subtitle.trimmed().isEmpty()) {
        QLabel *lblSub = new QLabel(subtitle, rowWidget);
        lblSub->setObjectName(QStringLiteral("RowSubtitle"));
        lblSub->setWordWrap(true);
        textLayout->addWidget(lblSub);
    }

    rowLayout->addLayout(textLayout, 1);
    if (control) {
        rowLayout->addWidget(control, 0, Qt::AlignVCenter);
    }

    return rowWidget;
}

void SettingsPerformanceTab::setupUi()
{
    QVBoxLayout *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);

    QScrollArea *scrollArea = new QScrollArea(this);
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    QWidget *content = new QWidget(scrollArea);
    QVBoxLayout *layout = new QVBoxLayout(content);
    layout->setSpacing(10);
    layout->setContentsMargins(14, 6, 14, 8);

    // =========================================================================
    // Card 1: Build Strategy & Optimization Mode (-O2 Responsive / -O3 Max Power)
    // =========================================================================
    m_grpCompiler = new QGroupBox(tr("Build Strategy"), content);
    m_grpCompiler->installEventFilter(this);
    QVBoxLayout *layComp = new QVBoxLayout(m_grpCompiler);
    layComp->setContentsMargins(12, 10, 12, 10);
    layComp->setSpacing(6);

    QWidget *rowCompControl = new QWidget(m_grpCompiler);
    QHBoxLayout *layCompControl = new QHBoxLayout(rowCompControl);
    layCompControl->setContentsMargins(0, 0, 0, 0);
    layCompControl->setSpacing(6);

    m_comboProfile = new QComboBox(rowCompControl);
    m_comboProfile->setView(new QListView(m_comboProfile));
    m_comboProfile->setCursor(Qt::PointingHandCursor);
    m_comboProfile->setMinimumWidth(240);
    m_comboProfile->addItem(tr("System Packages (Requires sudo)"), static_cast<int>(Profile::SystemPackages));
    m_comboProfile->addItem(tr("Compile Missing (Home, zero password)"), static_cast<int>(Profile::MissingOnly));
    m_comboProfile->addItem(tr("Maximum Performance (Powerful PCs only)"), static_cast<int>(Profile::AllStable));
    connect(m_comboProfile, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SettingsPerformanceTab::onProfileComboChanged);

    m_btnResetNotices = new QPushButton(tr("Reset Alerts"), rowCompControl);
    m_btnResetNotices->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnResetNotices->setCursor(Qt::PointingHandCursor);
    m_btnResetNotices->setToolTip(tr("Re-enables any performance fallback notices that were previously silenced."));
    connect(m_btnResetNotices, &QPushButton::clicked, this, [this]() {
        const QStringList components = {"tesseract", "qpdf", "pdfimages", "engine-poppler", "engine-libarchive"};
        for (const QString &c : components) {
            FallbackNoticeDialog::setNoticeSuppressed(c, false);
        }
        FramelessDialog::showMessage(
            this,
            tr("Alerts Reset"),
            tr("All performance optimization alerts have been re-enabled."),
            FramelessDialog::MessageSeverity::Info
        );
    });

    layCompControl->addWidget(m_comboProfile, 1);
    layCompControl->addWidget(m_btnResetNotices);

    QWidget *rowComp = createSettingRow(
        tr("Build profile"),
        rowCompControl,
        m_grpCompiler
    );

    m_lblOptHint = new QLabel(m_grpCompiler);
    m_lblOptHint->setObjectName(QStringLiteral("RowSubtitle"));
    m_lblOptHint->setWordWrap(true);

    // Optimization Mode Row: 2-state segmented selector (Responsive -O2 vs Maximum Power -O3)
    m_optSegmentBox = new QWidget(m_grpCompiler);
    m_optSegmentBox->setObjectName(QStringLiteral("OptSegmentBox"));
    QHBoxLayout *laySeg = new QHBoxLayout(m_optSegmentBox);
    laySeg->setContentsMargins(3, 3, 3, 3);
    laySeg->setSpacing(3);

    m_btnOptO2 = new QPushButton(tr("Responsive"), m_optSegmentBox);
    m_btnOptO2->setObjectName(QStringLiteral("OptSegmentBtn"));
    m_btnOptO2->setCheckable(true);
    m_btnOptO2->setCursor(Qt::PointingHandCursor);

    m_btnOptO3 = new QPushButton(tr("Maximum Power"), m_optSegmentBox);
    m_btnOptO3->setObjectName(QStringLiteral("OptSegmentBtn"));
    m_btnOptO3->setCheckable(true);
    m_btnOptO3->setCursor(Qt::PointingHandCursor);

    auto *optGroup = new QButtonGroup(m_optSegmentBox);
    optGroup->setExclusive(true);
    optGroup->addButton(m_btnOptO2);
    optGroup->addButton(m_btnOptO3);

    connect(m_btnOptO2, &QPushButton::clicked, this, [this]() {
        selectOptimizationLevel(QStringLiteral("O2"));
    });
    connect(m_btnOptO3, &QPushButton::clicked, this, [this]() {
        selectOptimizationLevel(QStringLiteral("O3"));
    });

    laySeg->addWidget(m_btnOptO2);
    laySeg->addWidget(m_btnOptO3);

    QWidget *rowOptMode = new QWidget(m_grpCompiler);
    QHBoxLayout *layOptMode = new QHBoxLayout(rowOptMode);
    layOptMode->setContentsMargins(0, 2, 0, 2);
    layOptMode->setSpacing(14);

    QVBoxLayout *layOptText = new QVBoxLayout();
    layOptText->setContentsMargins(0, 0, 0, 0);
    layOptText->setSpacing(1);

    QLabel *lblOptModeTitle = new QLabel(tr("Optimization mode"), rowOptMode);
    lblOptModeTitle->setObjectName(QStringLiteral("RowTitle"));
    m_lblOptModeSub = new QLabel(rowOptMode);
    m_lblOptModeSub->setObjectName(QStringLiteral("RowSubtitle"));
    m_lblOptModeSub->setWordWrap(true);
    layOptText->addWidget(lblOptModeTitle);
    layOptText->addWidget(m_lblOptModeSub);

    layOptMode->addLayout(layOptText, 1);
    layOptMode->addWidget(m_optSegmentBox, 0, Qt::AlignVCenter);

    layComp->addWidget(rowComp);
    layComp->addWidget(m_lblOptHint);
    layComp->addWidget(createDivider(m_grpCompiler));
    layComp->addWidget(rowOptMode);

    // Transparent click-catcher overlay shown only in AppImage mode so clicking the dimmed card explains why
    m_appImageOverlay = new QWidget(m_grpCompiler);
    m_appImageOverlay->setObjectName(QStringLiteral("AppImageOverlay"));
    m_appImageOverlay->setCursor(Qt::PointingHandCursor);
    m_appImageOverlay->setToolTip(tr("Features not available in AppImage mode. Click for details."));
    m_appImageOverlay->installEventFilter(this);
    m_appImageOverlay->hide();

    layout->addWidget(m_grpCompiler);

    // =========================================================================
    // Card 2: Responsiveness & Memory (Pre-caching | GPU | Fast Restart)
    // =========================================================================
    m_grpAcceleration = new QGroupBox(tr("Responsiveness && Memory"), content);
    QVBoxLayout *layAccel = new QVBoxLayout(m_grpAcceleration);
    layAccel->setContentsMargins(12, 10, 12, 10);
    layAccel->setSpacing(6);

    // Compact 2-column row: Pre-caching (256 MB) | GPU Acceleration
    QWidget *rowToggles = new QWidget(m_grpAcceleration);
    QHBoxLayout *layToggles = new QHBoxLayout(rowToggles);
    layToggles->setContentsMargins(0, 2, 0, 2);
    layToggles->setSpacing(14);

    // Left column: Adjacent file pre-caching
    QWidget *colPreload = new QWidget(rowToggles);
    colPreload->setToolTip(tr("Preloads neighboring files in RAM (256 MB cache) for instant prev/next navigation."));
    QHBoxLayout *layColPreload = new QHBoxLayout(colPreload);
    layColPreload->setContentsMargins(0, 0, 0, 0);
    layColPreload->setSpacing(10);

    QLabel *lblPreload = new QLabel(tr("Pre-caching (256 MB)"), colPreload);
    lblPreload->setObjectName(QStringLiteral("RowTitle"));
    m_switchPreload = new CapsuleToggleSwitch(colPreload);
    int curDist = PreloadCacheManager::instance().prefetchDistance();
    int curBudget = PreloadCacheManager::instance().budgetMb();
    m_switchPreload->setCheckedAnimated(curDist > 0 && curBudget > 0);
    connect(m_switchPreload, &QAbstractButton::toggled, this, [](bool checked) {
        int dist = checked ? 1 : 0;
        int budget = checked ? 256 : 0;
        PreloadCacheManager::instance().setPrefetchDistance(dist);
        PreloadCacheManager::instance().setBudgetMb(budget);
        QSettings settings("Bubez", "BubezView");
        settings.setValue("prefetch_distance", dist);
        settings.setValue("cache_budget_mb", budget);
    });
    layColPreload->addWidget(lblPreload, 1);
    layColPreload->addWidget(m_switchPreload, 0, Qt::AlignVCenter);

    // Right column: Hardware GPU acceleration (technical GPU details kept cleanly in tooltip)
    QWidget *colGpu = new QWidget(rowToggles);
    QString renderer = GpuAccelerationManager::instance().gpuRenderer();
    QString glVer = GpuAccelerationManager::instance().glVersion();
    QString gpuTip = tr("Uses OpenGL hardware acceleration for smoother zooming, panning, and transitions.");
    if (!renderer.isEmpty() && renderer != QLatin1String("Unknown")) {
        gpuTip += QStringLiteral("\n\n%1 (%2)").arg(renderer, glVer);
    }
    colGpu->setToolTip(gpuTip);

    QHBoxLayout *layColGpu = new QHBoxLayout(colGpu);
    layColGpu->setContentsMargins(0, 0, 0, 0);
    layColGpu->setSpacing(10);

    QLabel *lblGpu = new QLabel(tr("GPU acceleration"), colGpu);
    lblGpu->setObjectName(QStringLiteral("RowTitle"));
    m_switchGpu = new CapsuleToggleSwitch(colGpu);
    m_switchGpu->setToolTip(gpuTip);
    m_switchGpu->setCheckedAnimated(GpuAccelerationManager::instance().isGpuAccelerationEnabled());
    connect(m_switchGpu, &QAbstractButton::toggled, this, [](bool checked) {
        GpuAccelerationManager::instance().setGpuAccelerationEnabled(checked);
    });
    layColGpu->addWidget(lblGpu, 1);
    layColGpu->addWidget(m_switchGpu, 0, Qt::AlignVCenter);

    layToggles->addWidget(colPreload, 1);
    layToggles->addWidget(createVerticalDivider(rowToggles));
    layToggles->addWidget(colGpu, 1);

    // Row 2: Fast Restart (Background Standby in RAM)
    m_comboStandby = new QComboBox(m_grpAcceleration);
    m_comboStandby->setView(new QListView(m_comboStandby));
    m_comboStandby->setCursor(Qt::PointingHandCursor);
    m_comboStandby->setMinimumWidth(160);
    m_comboStandby->addItem(tr("Disabled"), 0);
    m_comboStandby->addItem(tr("10 minutes"), 10);
    m_comboStandby->addItem(tr("30 minutes"), 30);
    m_comboStandby->addItem(tr("1 hour"), 60);
    m_comboStandby->addItem(tr("Keep alive"), -1);

    QSettings settings("Bubez", "BubezView");
    int curMinutes = settings.value("background_keep_alive_minutes", 0).toInt();
    int sIdx = m_comboStandby->findData(curMinutes);
    if (sIdx >= 0) {
        m_comboStandby->setCurrentIndex(sIdx);
    } else {
        m_comboStandby->setCurrentIndex(0);
    }
    connect(m_comboStandby, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SettingsPerformanceTab::onStandbyComboChanged);

    QWidget *rowStandby = createSettingRow(
        tr("Fast Restart"),
        m_comboStandby,
        m_grpAcceleration,
        tr("Keeps BubezView ready in RAM after closing for instant reopening.")
    );

    layAccel->addWidget(rowToggles);
    layAccel->addWidget(createDivider(m_grpAcceleration));
    layAccel->addWidget(rowStandby);
    layout->addWidget(m_grpAcceleration);

    layout->addStretch();
    scrollArea->setWidget(content);
    rootLayout->addWidget(scrollArea);
}

bool SettingsPerformanceTab::hasPendingChanges() const
{
    bool profileChanged = (m_activeProfile != m_initialProfile);
    bool flagsChanged = (BuildConfig::instance().customCompilerFlags() != m_initialCustomFlags);
    bool cpuChanged = (BuildConfig::instance().cpuProfile() != m_initialCpuProfile);
    bool optChanged = (m_optLevel != m_initialOptLevel);
    return profileChanged || flagsChanged || cpuChanged || optChanged;
}

void SettingsPerformanceTab::revertPendingChanges()
{
    m_activeProfile = m_initialProfile;
    m_optLevel = m_initialOptLevel;
    syncProfileUi();

    BuildConfig &bcfg = BuildConfig::instance();
    switch (m_initialProfile) {
    case Profile::SystemPackages:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::SystemPackages);
        break;
    case Profile::MissingOnly:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::MissingOnly);
        break;
    case Profile::AllStable:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::AllStable);
        break;
    case Profile::AllSource:
        bcfg.applyHardwareProfile(BuildConfig::HardwareProfile::AllSource);
        break;
    }
    bcfg.setCpuProfile(m_initialCpuProfile);
    bcfg.setOptimizationLevel(m_initialOptLevel);
    bcfg.setCustomCompilerFlags(m_initialCustomFlags);
    bcfg.save();
}

void SettingsPerformanceTab::onBuildSucceeded()
{
    m_initialProfile = m_activeProfile;
    m_initialOptLevel = BuildConfig::instance().optimizationLevel();
    m_initialCpuProfile = BuildConfig::instance().cpuProfile();
    m_initialCustomFlags = BuildConfig::instance().customCompilerFlags();
}

void SettingsPerformanceTab::updateThemeStyles()
{
    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool dark = ThemeManager::isDarkTheme();

    QString cardBg;
    QString cardBorder;
    QString pillBg;
    QString pillBorder;
    QString pillColor;
    QString titleColor;
    QString subColor;
    QString dividerColor;
    QString comboBg;
    QString comboPopupBg;
    QString comboSelectionBg;
    QString comboSelectionText;
    QString hoverBorder;
    QString btnBg;
    QString btnHover;
    QString secBtnBg;
    QString secBtnText;
    QString secBtnHover;
    QString segBoxBg;
    QString segBoxBorder;
    QString segInactiveText;
    QString disabledCardBg;
    QString disabledBorder;
    QString disabledText;

    if (active == ThemePreset::ZincGray) {
        cardBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(56, 57, 62, 0.78), stop:0.5 rgba(46, 47, 51, 0.82), stop:1 rgba(38, 39, 43, 0.88))");
        cardBorder = QStringLiteral("rgba(255, 255, 255, 0.12)");
        pillBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #585960, stop:1 #47484e)");
        pillBorder = QStringLiteral("rgba(255, 255, 255, 0.22)");
        pillColor = QStringLiteral("#ffffff");
        titleColor = QStringLiteral("#ffffff");
        subColor = QStringLiteral("rgba(255, 255, 255, 0.70)");
        dividerColor = QStringLiteral("rgba(255, 255, 255, 0.09)");

        comboBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #585960, stop:1 #47484e)");
        comboPopupBg = QStringLiteral("#2a2b2e");
        comboSelectionBg = QStringLiteral("#585960");
        comboSelectionText = QStringLiteral("#ffffff");
        hoverBorder = QStringLiteral("rgba(255, 255, 255, 0.40)");

        btnBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #585960, stop:1 #47484e)");
        btnHover = QStringLiteral("#63646c");
        secBtnBg = QStringLiteral("rgba(255, 255, 255, 0.08)");
        secBtnText = QStringLiteral("#e2e8f0");
        secBtnHover = QStringLiteral("rgba(255, 255, 255, 0.15)");

        segBoxBg = QStringLiteral("rgba(24, 24, 27, 0.60)");
        segBoxBorder = QStringLiteral("rgba(255, 255, 255, 0.16)");
        segInactiveText = QStringLiteral("rgba(255, 255, 255, 0.70)");

        disabledCardBg = QStringLiteral("rgba(42, 43, 47, 0.55)");
        disabledBorder = QStringLiteral("rgba(255, 255, 255, 0.07)");
        disabledText = QStringLiteral("rgba(255, 255, 255, 0.36)");
    } else if (active == ThemePreset::ModernLight || active == ThemePreset::BreezeLight) {
        cardBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(255, 255, 255, 0.70), stop:0.5 rgba(246, 248, 251, 0.65), stop:1 rgba(238, 241, 246, 0.60))");
        cardBorder = QStringLiteral("rgba(15, 23, 42, 0.09)");
        pillBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #e2e6ec)");
        pillBorder = QStringLiteral("rgba(0, 0, 0, 0.14)");
        pillColor = QStringLiteral("#334155");
        titleColor = QStringLiteral("#1e293b");
        subColor = QStringLiteral("#64748b");
        dividerColor = QStringLiteral("rgba(15, 23, 42, 0.08)");

        comboBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #e8ebf0)");
        comboPopupBg = QStringLiteral("#f8fafc");
        comboSelectionBg = QStringLiteral("#0284c7");
        comboSelectionText = QStringLiteral("#ffffff");
        hoverBorder = QStringLiteral("#0284c7");

        btnBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #0284c7, stop:1 #0369a1)");
        btnHover = QStringLiteral("#0ea5e9");
        secBtnBg = QStringLiteral("rgba(15, 23, 42, 0.05)");
        secBtnText = QStringLiteral("#334155");
        secBtnHover = QStringLiteral("rgba(15, 23, 42, 0.10)");

        segBoxBg = QStringLiteral("rgba(15, 23, 42, 0.06)");
        segBoxBorder = QStringLiteral("rgba(15, 23, 42, 0.12)");
        segInactiveText = QStringLiteral("#475569");

        disabledCardBg = QStringLiteral("rgba(226, 232, 240, 0.45)");
        disabledBorder = QStringLiteral("rgba(15, 23, 42, 0.07)");
        disabledText = QStringLiteral("#94a3b8");
    } else {
        cardBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(30, 41, 59, 0.65), stop:0.5 rgba(22, 30, 46, 0.70), stop:1 rgba(15, 22, 34, 0.78))");
        cardBorder = QStringLiteral("rgba(56, 189, 248, 0.22)");
        pillBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #253347, stop:1 #1a2434)");
        pillBorder = QStringLiteral("rgba(56, 189, 248, 0.38)");
        pillColor = QStringLiteral("#7dd3fc");
        titleColor = QStringLiteral("#f8fafc");
        subColor = QStringLiteral("rgba(226, 232, 240, 0.72)");
        dividerColor = QStringLiteral("rgba(255, 255, 255, 0.08)");

        comboBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #253347, stop:1 #1a2434)");
        comboPopupBg = QStringLiteral("#151c28");
        comboSelectionBg = QStringLiteral("#0284c7");
        comboSelectionText = QStringLiteral("#ffffff");
        hoverBorder = QStringLiteral("#38bdf8");

        btnBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #0284c7, stop:1 #0369a1)");
        btnHover = QStringLiteral("#0ea5e9");
        secBtnBg = QStringLiteral("rgba(148, 163, 184, 0.12)");
        secBtnText = QStringLiteral("#cbd5e1");
        secBtnHover = QStringLiteral("rgba(148, 163, 184, 0.22)");

        segBoxBg = QStringLiteral("rgba(15, 23, 42, 0.55)");
        segBoxBorder = QStringLiteral("rgba(56, 189, 248, 0.28)");
        segInactiveText = QStringLiteral("rgba(226, 232, 240, 0.72)");

        disabledCardBg = QStringLiteral("rgba(30, 36, 48, 0.48)");
        disabledBorder = QStringLiteral("rgba(148, 163, 184, 0.16)");
        disabledText = QStringLiteral("rgba(148, 163, 184, 0.52)");
    }

    QString style = QStringLiteral(
        "QGroupBox {"
        "  font-weight: 600;"
        "  font-size: 12px;"
        "  color: @TITLE@;"
        "  border: 1px solid @CARD_BORDER@;"
        "  border-radius: 12px;"
        "  background: @CARD_BG@;"
        "  margin-top: 10px;"
        "  padding: 10px 12px 8px 12px;"
        "}"
        "QGroupBox::title {"
        "  subcontrol-origin: margin;"
        "  subcontrol-position: top left;"
        "  left: 12px;"
        "  top: 1px;"
        "  padding: 1px 10px;"
        "  background: @PILL_BG@;"
        "  color: @PILL_COLOR@;"
        "  border: 1px solid @PILL_BORDER@;"
        "  border-radius: 6px;"
        "  font-size: 11px;"
        "  font-weight: bold;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"] {"
        "  background: @DISABLED_CARD_BG@;"
        "  border: 1px solid @DISABLED_BORDER@;"
        "  color: @DISABLED_TEXT@;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"]::title {"
        "  background: @DISABLED_CARD_BG@;"
        "  color: @DISABLED_TEXT@;"
        "  border: 1px solid @DISABLED_BORDER@;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"] QLabel#RowTitle,"
        "QGroupBox[appImageDisabled=\"true\"] QLabel#RowSubtitle {"
        "  color: @DISABLED_TEXT@;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"] QWidget#OptSegmentBox {"
        "  background: @DISABLED_CARD_BG@;"
        "  border: 1px solid @DISABLED_BORDER@;"
        "}"
        "QLabel#RowTitle {"
        "  color: @TITLE@;"
        "  font-size: 12px;"
        "  font-weight: 600;"
        "  background: transparent;"
        "}"
        "QLabel#RowSubtitle {"
        "  color: @SUB@;"
        "  font-size: 11px;"
        "  font-weight: 400;"
        "  background: transparent;"
        "}"
        "QFrame#RowDivider {"
        "  background-color: @DIVIDER@;"
        "  max-height: 1px;"
        "  min-height: 1px;"
        "  border: none;"
        "  margin: 2px 0px;"
        "}"
        "QFrame#ColDivider {"
        "  background-color: @DIVIDER@;"
        "  max-width: 1px;"
        "  min-width: 1px;"
        "  min-height: 22px;"
        "  border: none;"
        "}"
        "QPushButton {"
        "  background: @BTN_BG@;"
        "  color: #ffffff;"
        "  border: 1px solid @PILL_BORDER@;"
        "  border-radius: 8px;"
        "  padding: 4px 12px;"
        "  font-weight: 600;"
        "  font-size: 11px;"
        "  min-height: 22px;"
        "}"
        "QPushButton:hover {"
        "  background: @BTN_HOVER@;"
        "  border-color: @HOVER_BORDER@;"
        "}"
        "QPushButton:disabled {"
        "  background: @DISABLED_CARD_BG@;"
        "  color: @DISABLED_TEXT@;"
        "  border-color: @DISABLED_BORDER@;"
        "}"
        "QPushButton#SecondaryBtn {"
        "  background: @SEC_BTN_BG@;"
        "  color: @SEC_BTN_TEXT@;"
        "  border: 1px solid @CARD_BORDER@;"
        "}"
        "QPushButton#SecondaryBtn:hover {"
        "  background: @SEC_BTN_HOVER@;"
        "  border-color: @HOVER_BORDER@;"
        "}"
        "QPushButton#SecondaryBtn:disabled {"
        "  background: @DISABLED_CARD_BG@;"
        "  color: @DISABLED_TEXT@;"
        "  border-color: @DISABLED_BORDER@;"
        "}"
        "QWidget#OptSegmentBox {"
        "  background: @SEG_BG@;"
        "  border: 1px solid @SEG_BORDER@;"
        "  border-radius: 9px;"
        "}"
        "QPushButton#OptSegmentBtn {"
        "  background: transparent;"
        "  color: @SEG_INACTIVE@;"
        "  border: none;"
        "  border-radius: 6px;"
        "  padding: 4px 12px;"
        "  font-size: 11px;"
        "  font-weight: 600;"
        "  min-height: 20px;"
        "}"
        "QPushButton#OptSegmentBtn:hover:!checked {"
        "  background: @SEC_BTN_BG@;"
        "  color: @TITLE@;"
        "}"
        "QPushButton#OptSegmentBtn:checked {"
        "  background: @BTN_BG@;"
        "  color: #ffffff;"
        "}"
        "QPushButton#OptSegmentBtn:disabled {"
        "  background: transparent;"
        "  color: @DISABLED_TEXT@;"
        "}"
        "QPushButton#OptSegmentBtn:checked:disabled {"
        "  background: @DISABLED_BORDER@;"
        "  color: @DISABLED_TEXT@;"
        "}"
        "QWidget#AppImageOverlay {"
        "  background: transparent;"
        "}"
        "QComboBox {"
        "  background: @COMBO_BG@;"
        "  color: @TITLE@;"
        "  border: 1px solid @PILL_BORDER@;"
        "  border-radius: 8px;"
        "  padding: 4px 28px 4px 10px;"
        "  font-size: 12px;"
        "  min-height: 24px;"
        "}"
        "QComboBox:hover {"
        "  border-color: @HOVER_BORDER@;"
        "}"
        "QComboBox:disabled {"
        "  background: @DISABLED_CARD_BG@;"
        "  color: @DISABLED_TEXT@;"
        "  border-color: @DISABLED_BORDER@;"
        "}"
        "QComboBox::drop-down {"
        "  border: none;"
        "  subcontrol-origin: padding;"
        "  subcontrol-position: top right;"
        "  width: 22px;"
        "}"
        "QComboBox::down-arrow {"
        "  image: url(@CHEVRON@);"
        "  width: 11px;"
        "  height: 11px;"
        "  margin-right: 5px;"
        "}"
        "QComboBox QAbstractItemView {"
        "  background: @COMBO_POPUP_BG@;"
        "  color: @TITLE@;"
        "  border: 1px solid @CARD_BORDER@;"
        "  border-radius: 8px;"
        "  selection-background-color: @COMBO_SEL_BG@;"
        "  selection-color: @COMBO_SEL_TEXT@;"
        "  padding: 4px;"
        "  outline: none;"
        "}"
        "QComboBox QAbstractItemView::item {"
        "  min-height: 24px;"
        "  padding: 4px 10px;"
        "  border-radius: 6px;"
        "  color: @TITLE@;"
        "  background: transparent;"
        "}"
        "QComboBox QAbstractItemView::item:selected, QComboBox QAbstractItemView::item:hover {"
        "  background-color: @COMBO_SEL_BG@;"
        "  color: @COMBO_SEL_TEXT@;"
        "}"
    );

    style.replace(QStringLiteral("@TITLE@"), titleColor)
         .replace(QStringLiteral("@CARD_BORDER@"), cardBorder)
         .replace(QStringLiteral("@CARD_BG@"), cardBg)
         .replace(QStringLiteral("@PILL_BG@"), pillBg)
         .replace(QStringLiteral("@PILL_COLOR@"), pillColor)
         .replace(QStringLiteral("@PILL_BORDER@"), pillBorder)
         .replace(QStringLiteral("@SUB@"), subColor)
         .replace(QStringLiteral("@DIVIDER@"), dividerColor)
         .replace(QStringLiteral("@BTN_BG@"), btnBg)
         .replace(QStringLiteral("@BTN_HOVER@"), btnHover)
         .replace(QStringLiteral("@HOVER_BORDER@"), hoverBorder)
         .replace(QStringLiteral("@SEC_BTN_BG@"), secBtnBg)
         .replace(QStringLiteral("@SEC_BTN_TEXT@"), secBtnText)
         .replace(QStringLiteral("@SEC_BTN_HOVER@"), secBtnHover)
         .replace(QStringLiteral("@SEG_BG@"), segBoxBg)
         .replace(QStringLiteral("@SEG_BORDER@"), segBoxBorder)
         .replace(QStringLiteral("@SEG_INACTIVE@"), segInactiveText)
         .replace(QStringLiteral("@DISABLED_CARD_BG@"), disabledCardBg)
         .replace(QStringLiteral("@DISABLED_BORDER@"), disabledBorder)
         .replace(QStringLiteral("@DISABLED_TEXT@"), disabledText)
         .replace(QStringLiteral("@COMBO_BG@"), comboBg)
         .replace(QStringLiteral("@COMBO_POPUP_BG@"), comboPopupBg)
         .replace(QStringLiteral("@COMBO_SEL_BG@"), comboSelectionBg)
         .replace(QStringLiteral("@COMBO_SEL_TEXT@"), comboSelectionText)
         .replace(QStringLiteral("@CHEVRON@"),
                  dark ? QStringLiteral(":/icons/chevron_down_light.svg")
                       : QStringLiteral(":/icons/chevron_down_dark.svg"));

    setStyleSheet(style);

    const QString popupViewStyle = QString(
        "QListView {"
        "  background-color: %1;"
        "  color: %2;"
        "  border: 1px solid %3;"
        "  border-radius: 8px;"
        "  padding: 4px;"
        "  outline: none;"
        "}"
        "QListView::item {"
        "  min-height: 24px;"
        "  padding: 4px 10px;"
        "  border-radius: 6px;"
        "  color: %2;"
        "  background: transparent;"
        "}"
        "QListView::item:hover, QListView::item:selected {"
        "  background-color: %4;"
        "  color: %5;"
        "}"
    ).arg(comboPopupBg, titleColor, cardBorder, comboSelectionBg, comboSelectionText);

    if (m_comboProfile && m_comboProfile->view()) {
        m_comboProfile->view()->setStyleSheet(popupViewStyle);
    }
    if (m_comboStandby && m_comboStandby->view()) {
        m_comboStandby->view()->setStyleSheet(popupViewStyle);
    }

    if (m_switchPreload) m_switchPreload->update();
    if (m_switchGpu) m_switchGpu->update();
}
