/**
 * @file settings_about_tab.cpp
 * @brief Implementation of the About / Information settings tab.
 */

#include "settings_about_tab.h"
#include "ui/dialogs/update_dialog.h"
#include "core/services/theme_manager.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QIcon>
#include <QFileInfo>
#include <QGraphicsDropShadowEffect>

#ifndef BUBEZ_OPT_LEVEL
#define BUBEZ_OPT_LEVEL "O2"
#endif

SettingsAboutTab::SettingsAboutTab(QWidget *parent)
    : QWidget(parent)
{
    const QString appImg = qEnvironmentVariable("APPIMAGE");
    m_isAppImage = (!appImg.isEmpty() && QFileInfo::exists(appImg));

    // Seed immediately from any update already discovered in the background during this session
    UpdateManager &um = UpdateManager::instance();
    if (um.hasAvailableUpdate()) {
        m_hasUpdate = true;
        m_availableRelease = um.availableUpdate();
    }

    setupUi();
    updateThemeStyles();

    connect(&um, &UpdateManager::updateAvailable, this, &SettingsAboutTab::onUpdateAvailable);
    connect(&um, &UpdateManager::alreadyUpToDate, this, &SettingsAboutTab::onAlreadyUpToDate);
    connect(&um, &UpdateManager::checkFailed, this, &SettingsAboutTab::onCheckFailed);
}

void SettingsAboutTab::setupUi()
{
    QVBoxLayout *outerLay = new QVBoxLayout(this);
    outerLay->setContentsMargins(20, 18, 20, 18);
    outerLay->setSpacing(12);

    m_infoCard = new QFrame(this);
    m_infoCard->setObjectName(QStringLiteral("AboutInfoCard"));

    QVBoxLayout *cardLay = new QVBoxLayout(m_infoCard);
    cardLay->setContentsMargins(24, 22, 24, 22);
    cardLay->setSpacing(16);

    // 1. Header row: App icon + Title + Version pill
    QHBoxLayout *headerRow = new QHBoxLayout();
    headerRow->setSpacing(16);

    m_lblIcon = new QLabel(m_infoCard);
    m_lblIcon->setPixmap(QIcon(QStringLiteral(":/icons/bubezview.png")).pixmap(56, 56));
    m_lblIcon->setFixedSize(56, 56);
    m_lblIcon->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
    headerRow->addWidget(m_lblIcon, 0, Qt::AlignVCenter);

    QVBoxLayout *titleCol = new QVBoxLayout();
    titleCol->setSpacing(6);

    QHBoxLayout *nameVerRow = new QHBoxLayout();
    nameVerRow->setSpacing(10);

    m_lblAppName = new QLabel(QStringLiteral("BubezView"), m_infoCard);
    nameVerRow->addWidget(m_lblAppName, 0, Qt::AlignVCenter);

    const QString verStr = UpdateManager::instance().currentVersion();
    m_lblVersionBadge = new QLabel(QStringLiteral("v%1").arg(verStr), m_infoCard);
    nameVerRow->addWidget(m_lblVersionBadge, 0, Qt::AlignVCenter);
    nameVerRow->addStretch(1);

    titleCol->addLayout(nameVerRow);

    // Distribution mode row (Portable AppImage vs Native Compiled Build)
    QHBoxLayout *modeRow = new QHBoxLayout();
    modeRow->setSpacing(8);

    m_lblBuildTypeTitle = new QLabel(tr("Distribution:"), m_infoCard);
    modeRow->addWidget(m_lblBuildTypeTitle, 0, Qt::AlignVCenter);

    m_lblBuildTypeBadge = new QLabel(
        m_isAppImage ? tr("📦 Portable AppImage") : tr("⚙️ Native Compiled Build"),
        m_infoCard);
    modeRow->addWidget(m_lblBuildTypeBadge, 0, Qt::AlignVCenter);
    modeRow->addStretch(1);

    titleCol->addLayout(modeRow);
    headerRow->addLayout(titleCol, 1);
    cardLay->addLayout(headerRow);

    // Optional concise detail line (AppImage path or compiler optimization flag)
    const QString detailText = m_isAppImage
        ? QFileInfo(qEnvironmentVariable("APPIMAGE")).absoluteFilePath()
        : tr("Compiled locally with -%1 optimization").arg(QStringLiteral(BUBEZ_OPT_LEVEL));
    m_lblBuildDetail = new QLabel(detailText, m_infoCard);
    m_lblBuildDetail->setWordWrap(true);
    m_lblBuildDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cardLay->addWidget(m_lblBuildDetail);

    // Divider
    m_divider = new QFrame(m_infoCard);
    m_divider->setFrameShape(QFrame::HLine);
    m_divider->setFrameShadow(QFrame::Plain);
    m_divider->setFixedHeight(1);
    cardLay->addWidget(m_divider);

    // 2. Software Update row: Status label + Illuminated/Standard Update button
    QHBoxLayout *updateRow = new QHBoxLayout();
    updateRow->setSpacing(14);

    m_lblUpdateStatus = new QLabel(m_infoCard);
    m_lblUpdateStatus->setWordWrap(true);
    updateRow->addWidget(m_lblUpdateStatus, 1, Qt::AlignVCenter);

    m_btnUpdate = new QPushButton(m_infoCard);
    m_btnUpdate->setCursor(Qt::PointingHandCursor);
    m_btnUpdate->setMinimumHeight(36);
    m_btnUpdate->setMinimumWidth(175);
    connect(m_btnUpdate, &QPushButton::clicked, this, &SettingsAboutTab::onUpdateButtonClicked);

    // Subtle luminous glow effect enabled only when an update is available
    m_btnGlow = new QGraphicsDropShadowEffect(m_btnUpdate);
    m_btnGlow->setOffset(0, 0);
    m_btnGlow->setBlurRadius(18.0);
    m_btnGlow->setColor(QColor(16, 185, 129, 175));
    m_btnGlow->setEnabled(false);
    m_btnUpdate->setGraphicsEffect(m_btnGlow);

    updateRow->addWidget(m_btnUpdate, 0, Qt::AlignVCenter);
    cardLay->addLayout(updateRow);

    outerLay->addWidget(m_infoCard);
    outerLay->addStretch(1);

    applyUpdateButtonState();
}

void SettingsAboutTab::onUpdateButtonClicked()
{
    if (m_isChecking) {
        return;
    }

    if (m_hasUpdate && !m_availableRelease.version.isEmpty()) {
        UpdateDialog dlg(m_availableRelease, this);
        dlg.exec();
        return;
    }

    m_isChecking = true;
    applyUpdateButtonState();
    UpdateManager::instance().checkForUpdates(false);
}

void SettingsAboutTab::onUpdateAvailable(const ReleaseInfo &info)
{
    m_isChecking = false;
    m_hasUpdate = true;
    m_availableRelease = info;
    applyUpdateButtonState();
}

void SettingsAboutTab::onAlreadyUpToDate()
{
    m_isChecking = false;
    m_hasUpdate = false;
    m_availableRelease = ReleaseInfo{};
    applyUpdateButtonState();
    if (m_lblUpdateStatus) {
        m_lblUpdateStatus->setText(
            tr("✅ BubezView is up to date (v%1).").arg(UpdateManager::instance().currentVersion()));
    }
}

void SettingsAboutTab::onCheckFailed(const QString &errorMsg)
{
    m_isChecking = false;
    applyUpdateButtonState();
    if (m_lblUpdateStatus) {
        m_lblUpdateStatus->setText(tr("⚠️ Update check failed: %1").arg(errorMsg));
    }
}

void SettingsAboutTab::applyUpdateButtonState()
{
    if (!m_btnUpdate || !m_lblUpdateStatus) return;

    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDark(active);

    if (m_isChecking) {
        m_btnUpdate->setEnabled(false);
        m_btnUpdate->setText(tr("Checking..."));
        m_lblUpdateStatus->setText(tr("Checking update server for newer releases..."));
        if (m_btnGlow) m_btnGlow->setEnabled(false);
    } else if (m_hasUpdate && !m_availableRelease.version.isEmpty()) {
        m_btnUpdate->setEnabled(true);
        m_btnUpdate->setText(tr("🚀 Update to v%1").arg(m_availableRelease.version));
        m_lblUpdateStatus->setText(
            tr("✨ A new version (<b>v%1</b>) is ready to install!").arg(m_availableRelease.version));
        if (m_btnGlow) m_btnGlow->setEnabled(true);
    } else {
        m_btnUpdate->setEnabled(true);
        m_btnUpdate->setText(tr("Check for Updates"));
        if (m_lblUpdateStatus->text().isEmpty()) {
            m_lblUpdateStatus->setText(tr("Check if a newer version of BubezView is available."));
        }
        if (m_btnGlow) m_btnGlow->setEnabled(false);
    }

    if (m_hasUpdate && !m_isChecking) {
        // Illuminated emerald highlight style when an update is available
        m_btnUpdate->setStyleSheet(QStringLiteral(
            "QPushButton {"
            "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #10b981, stop:1 #059669);"
            "  color: #ffffff;"
            "  border: 1px solid #34d399;"
            "  border-radius: 10px;"
            "  padding: 6px 18px;"
            "  font-size: 12.5px;"
            "  font-weight: 700;"
            "}"
            "QPushButton:hover {"
            "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #34d399, stop:1 #10b981);"
            "  border: 1px solid #6ee7b7;"
            "}"
            "QPushButton:pressed {"
            "  background-color: #047857;"
            "}"));
    } else if (active == ThemePreset::ZincGray) {
        m_btnUpdate->setStyleSheet(QStringLiteral(
            "QPushButton {"
            "  background-color: #585960;"
            "  color: #ffffff;"
            "  border: 1px solid rgba(255, 255, 255, 0.22);"
            "  border-radius: 10px;"
            "  padding: 6px 18px;"
            "  font-size: 12px;"
            "  font-weight: 600;"
            "}"
            "QPushButton:hover {"
            "  background-color: #63646c;"
            "  border-color: rgba(56, 189, 248, 0.55);"
            "}"
            "QPushButton:disabled {"
            "  background-color: rgba(255, 255, 255, 0.08);"
            "  color: rgba(255, 255, 255, 0.45);"
            "}"));
    } else if (isDark) {
        m_btnUpdate->setStyleSheet(QStringLiteral(
            "QPushButton {"
            "  background-color: rgba(255, 255, 255, 0.08);"
            "  color: #e2e8f0;"
            "  border: 1px solid rgba(255, 255, 255, 0.16);"
            "  border-radius: 10px;"
            "  padding: 6px 18px;"
            "  font-size: 12px;"
            "  font-weight: 600;"
            "}"
            "QPushButton:hover {"
            "  background-color: rgba(56, 189, 248, 0.18);"
            "  color: #38bdf8;"
            "  border-color: rgba(56, 189, 248, 0.45);"
            "}"
            "QPushButton:disabled {"
            "  background-color: rgba(255, 255, 255, 0.04);"
            "  color: rgba(255, 255, 255, 0.35);"
            "}"));
    } else {
        m_btnUpdate->setStyleSheet(QStringLiteral(
            "QPushButton {"
            "  background-color: #f1f5f9;"
            "  color: #1e293b;"
            "  border: 1px solid rgba(15, 23, 42, 0.16);"
            "  border-radius: 10px;"
            "  padding: 6px 18px;"
            "  font-size: 12px;"
            "  font-weight: 600;"
            "}"
            "QPushButton:hover {"
            "  background-color: rgba(2, 132, 199, 0.12);"
            "  color: #0284c7;"
            "  border-color: rgba(2, 132, 199, 0.40);"
            "}"
            "QPushButton:disabled {"
            "  background-color: #f8fafc;"
            "  color: #94a3b8;"
            "}"));
    }
}

void SettingsAboutTab::updateThemeStyles()
{
    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isDark = ThemeManager::isDark(active);

    QString cardBg;
    QString cardBorder;
    QString titleCol;
    QString subCol;
    QString dividerCol;

    if (active == ThemePreset::ZincGray) {
        cardBg = QStringLiteral("#424348");
        cardBorder = QStringLiteral("rgba(255, 255, 255, 0.16)");
        titleCol = QStringLiteral("#ffffff");
        subCol = QStringLiteral("#cbd5e1");
        dividerCol = QStringLiteral("rgba(255, 255, 255, 0.14)");
    } else if (isDark) {
        cardBg = QStringLiteral("rgba(255, 255, 255, 0.04)");
        cardBorder = QStringLiteral("rgba(255, 255, 255, 0.10)");
        titleCol = QStringLiteral("#f1f5f9");
        subCol = QStringLiteral("#94a3b8");
        dividerCol = QStringLiteral("rgba(255, 255, 255, 0.09)");
    } else {
        cardBg = QStringLiteral("#ffffff");
        cardBorder = QStringLiteral("rgba(15, 23, 42, 0.12)");
        titleCol = QStringLiteral("#0f172a");
        subCol = QStringLiteral("#475569");
        dividerCol = QStringLiteral("rgba(15, 23, 42, 0.10)");
    }

    if (m_infoCard) {
        m_infoCard->setStyleSheet(QStringLiteral(
            "#AboutInfoCard { background-color: %1; border: 1px solid %2; border-radius: 14px; }")
            .arg(cardBg, cardBorder));
    }
    if (m_lblAppName) {
        m_lblAppName->setStyleSheet(QStringLiteral(
            "background: transparent; border: none; color: %1; font-size: 20px; font-weight: 700;")
            .arg(titleCol));
    }
    if (m_lblVersionBadge) {
        m_lblVersionBadge->setStyleSheet(QStringLiteral(
            "background-color: rgba(2, 132, 199, 0.16); color: %1; border: 1px solid rgba(56, 189, 248, 0.38);"
            "border-radius: 8px; padding: 2px 10px; font-size: 12px; font-weight: 700;")
            .arg(isDark ? QStringLiteral("#38bdf8") : QStringLiteral("#0284c7")));
    }
    if (m_lblBuildTypeTitle) {
        m_lblBuildTypeTitle->setStyleSheet(QStringLiteral(
            "background: transparent; border: none; color: %1; font-size: 12px; font-weight: 600;")
            .arg(subCol));
    }
    if (m_lblBuildTypeBadge) {
        if (m_isAppImage) {
            m_lblBuildTypeBadge->setStyleSheet(QStringLiteral(
                "background-color: rgba(168, 85, 247, 0.16); color: %1; border: 1px solid rgba(168, 85, 247, 0.38);"
                "border-radius: 7px; padding: 2px 10px; font-size: 11.5px; font-weight: 600;")
                .arg(isDark ? QStringLiteral("#c084fc") : QStringLiteral("#7e22ce")));
        } else {
            m_lblBuildTypeBadge->setStyleSheet(QStringLiteral(
                "background-color: rgba(16, 185, 129, 0.15); color: %1; border: 1px solid rgba(16, 185, 129, 0.36);"
                "border-radius: 7px; padding: 2px 10px; font-size: 11.5px; font-weight: 600;")
                .arg(isDark ? QStringLiteral("#34d399") : QStringLiteral("#047857")));
        }
    }
    if (m_lblBuildDetail) {
        m_lblBuildDetail->setStyleSheet(QStringLiteral(
            "background: transparent; border: none; color: %1; font-size: 11.5px;")
            .arg(subCol));
    }
    if (m_divider) {
        m_divider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(dividerCol));
    }
    if (m_lblUpdateStatus) {
        m_lblUpdateStatus->setStyleSheet(QStringLiteral(
            "background: transparent; border: none; color: %1; font-size: 12.5px;")
            .arg(titleCol));
    }

    applyUpdateButtonState();
}
