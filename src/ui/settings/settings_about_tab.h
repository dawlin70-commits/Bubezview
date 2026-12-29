/**
 * @file settings_about_tab.h
 * @brief About / Information settings tab displaying version, build mode, and interactive updater.
 */

#pragma once

#include <QWidget>
#include "core/services/update_manager.h"

class QFrame;
class QLabel;
class QPushButton;
class QGraphicsDropShadowEffect;

/**
 * @class SettingsAboutTab
 * @brief Displays application version, distribution mode (Portable AppImage vs Native Compiled),
 *        and an interactive Update button that highlights when a newer release is available.
 */
class SettingsAboutTab : public QWidget {
    Q_OBJECT

public:
    /**
     * @brief Constructs the About / Information settings tab.
     * @param parent Optional parent widget.
     */
    explicit SettingsAboutTab(QWidget *parent = nullptr);

    /**
     * @brief Refreshes all card, badge, and button styles to match the active ThemeManager preset.
     */
    void updateThemeStyles();

private slots:
    /**
     * @brief Handles clicks on the Update / Check for Updates button.
     */
    void onUpdateButtonClicked();

    /**
     * @brief Updates UI and illuminates the Update button when a newer release is found.
     * @param info Metadata of the available release.
     */
    void onUpdateAvailable(const ReleaseInfo &info);

    /**
     * @brief Updates UI when the check confirms the installation is already up to date.
     */
    void onAlreadyUpToDate();

    /**
     * @brief Updates UI when the update check fails due to network or validation error.
     * @param errorMsg Human-readable error message.
     */
    void onCheckFailed(const QString &errorMsg);

private:
    void setupUi();
    void applyUpdateButtonState();

    QFrame *m_infoCard = nullptr;
    QLabel *m_lblIcon = nullptr;
    QLabel *m_lblAppName = nullptr;
    QLabel *m_lblVersionBadge = nullptr;
    QLabel *m_lblBuildTypeTitle = nullptr;
    QLabel *m_lblBuildTypeBadge = nullptr;
    QLabel *m_lblBuildDetail = nullptr;
    QFrame *m_divider = nullptr;
    QLabel *m_lblUpdateStatus = nullptr;
    QPushButton *m_btnUpdate = nullptr;
    QGraphicsDropShadowEffect *m_btnGlow = nullptr;

    bool m_isAppImage = false;
    bool m_isChecking = false;
    bool m_hasUpdate = false;
    ReleaseInfo m_availableRelease;
};
