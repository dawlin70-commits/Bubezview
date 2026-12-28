/**
 * @file update_dialog.h
 * @brief Interactive update dialog displaying changelog, build progress, and compilation log.
 */

#pragma once

#include "frameless_dialog.h"
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTextEdit>
#include <QProcess>
#include <QPointer>
#include <QFile>
#include <QCryptographicHash>
#include <memory>
#include "update_manager.h"

class QNetworkAccessManager;
class QNetworkReply;

/**
 * @brief Dialog that informs users about a new version and executes in-app updates.
 */
class UpdateDialog : public FramelessDialog {
    Q_OBJECT

public:
    /**
     * @brief Constructs the UpdateDialog.
     * @param info Release metadata.
     * @param parent Optional parent widget.
     */
    explicit UpdateDialog(const ReleaseInfo &info, QWidget *parent = nullptr);
    ~UpdateDialog() override;

private slots:
    void startUpdate();
    void toggleDetails();
    void openBuildOptions();
    void onProcessOutput();
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void restartApplication();

private:
    void setupUi();
    /**
     * @brief Downloads the new AppImage release directly and atomically replaces @p appImagePath.
     * @param appImagePath Absolute path to the currently running AppImage file ($APPIMAGE).
     */
    void startAppImageUpdate(const QString &appImagePath);
    /**
     * @brief Displays the post-update restart prompt after a successful native or AppImage update.
     */
    void showUpdateCompletedPrompt();

    ReleaseInfo m_info;
    QProcess *m_process;
    QNetworkAccessManager *m_netManager;
    QPointer<QNetworkReply> m_appImageReply;
    std::unique_ptr<QFile> m_appImageOutFile;
    std::unique_ptr<QCryptographicHash> m_appImageHasher;
    QString m_appImageTempPath;
    QString m_appImageTargetPath;

    QLabel *m_lblTitle;
    QLabel *m_lblChangelog;
    QLabel *m_lblStatus;
    QProgressBar *m_progressBar;
    QPushButton *m_btnUpdate;
    QPushButton *m_btnCancel;
    QPushButton *m_btnDetails;
    QPushButton *m_btnConfig;
    QTextEdit *m_txtLog;
    bool m_showingDetails;
    bool m_isAppImageMode;
};
