/**
 * @file settings_performance_tab.h
 * @brief Performance, build strategy, optimization level (-O2/-O3), hardware acceleration, and fast restart configuration page.
 */

#pragma once

#include <QWidget>

class QPushButton;
class QComboBox;
class QLabel;
class QGroupBox;
class QEvent;
class CapsuleToggleSwitch;

/**
 * @class SettingsPerformanceTab
 * @brief Settings notebook tab managing the build strategy (System Packages, Compile Missing,
 *        Maximum Performance, Custom), the compiler optimization mode (Responsive -O2 vs
 *        Maximum Power -O3), adjacent file pre-caching, GPU acceleration, and fast restart standby.
 */
class SettingsPerformanceTab : public QWidget {
    Q_OBJECT

public:
    /**
     * @enum Profile
     * @brief Compilation scope levels governing system packages vs source builds.
     */
    enum class Profile {
        SystemPackages = 0, ///< Level 1: System Packages (No Compilation / Zero build)
        MissingOnly = 1,    ///< Level 2: Missing Components Only
        AllStable = 2,      ///< Level 3: All Stable Components
        AllSource = 3       ///< Level 4: All From Source (Including Unrecommended)
    };

    /**
     * @brief Constructs the performance settings tab.
     * @param parent Optional parent widget.
     */
    explicit SettingsPerformanceTab(QWidget *parent = nullptr);

    /**
     * @brief Destructor.
     */
    ~SettingsPerformanceTab() override = default;

    /**
     * @brief Checks if compiler options have changed from active build configuration.
     * @return True if pending recompile changes exist.
     */
    bool hasPendingChanges() const;

    /**
     * @brief Reverts compiler options back to active build configuration.
     */
    void revertPendingChanges();

    /**
     * @brief Synchronizes initial state after a successful compilation.
     */
    void onBuildSucceeded();

    /**
     * @brief Updates Liquid Glass card styling and controls to match the active theme.
     */
    void updateThemeStyles();

    /**
     * @brief Returns chosen optimization level ("O2" or "O3").
     * @return Current optimization level string ("O2" or "O3").
     */
    QString optimizationLevel() const { return m_optLevel; }

    /**
     * @brief Returns the baseline compiled optimization level ("O2" or "O3") before pending edits.
     * @return Baseline optimization level string.
     */
    QString initialOptimizationLevel() const { return m_initialOptLevel; }

    /**
     * @brief Returns current active profile.
     * @return Active build strategy profile.
     */
    Profile activeProfile() const { return m_activeProfile; }

signals:
    /**
     * @brief Emitted when compiler options change, requiring recompilation.
     */
    void pendingStateChanged();

    /**
     * @brief Emitted when the Compiler Wizard triggers an immediate rebuild.
     * @param target Specific CMake target to build (empty for full build).
     */
    void recompileRequested(const QString &target = QString());

    /**
     * @brief Emitted when the user requests manual plugin management in Extensions tab.
     */
    void openExtensionsTabRequested();

protected:
    /**
     * @brief Intercepts resize and mouse events on the Build Strategy card in AppImage mode.
     * @param watched Observed widget (Build Strategy card or its AppImage click overlay).
     * @param event Incoming Qt event.
     * @return True if the event was handled and consumed.
     */
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void selectProfile(Profile profile);
    void selectOptimizationLevel(const QString &level);
    void onProfileComboChanged(int index);
    void onStandbyComboChanged(int index);

private:
    void setupUi();
    QWidget *createSettingRow(const QString &title, QWidget *control, QWidget *parent, const QString &subtitle = QString());
    Profile detectActiveProfile() const;
    void syncProfileUi();
    void syncOptimizationModeUi();
    void showAppImageUnavailableNotice();

    Profile m_activeProfile = Profile::MissingOnly;
    Profile m_initialProfile = Profile::MissingOnly;

    QString m_optLevel;
    QString m_initialOptLevel;
    QString m_initialCpuProfile;
    QString m_initialCustomFlags;

    // Card 1: Build Strategy & Optimization Mode
    QGroupBox *m_grpCompiler = nullptr;
    QComboBox *m_comboProfile = nullptr;
    QPushButton *m_btnResetNotices = nullptr;
    QLabel *m_lblOptHint = nullptr;
    QWidget *m_optSegmentBox = nullptr;
    QPushButton *m_btnOptO2 = nullptr;
    QPushButton *m_btnOptO3 = nullptr;
    QLabel *m_lblOptModeSub = nullptr;
    QWidget *m_appImageOverlay = nullptr;

    // Card 2: Responsiveness & Memory (Pre-caching, GPU, Fast Restart)
    QGroupBox *m_grpAcceleration = nullptr;
    CapsuleToggleSwitch *m_switchPreload = nullptr;
    CapsuleToggleSwitch *m_switchGpu = nullptr;
    QComboBox *m_comboStandby = nullptr;
};
