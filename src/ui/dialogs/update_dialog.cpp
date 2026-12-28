/**
 * @file update_dialog.cpp
 * @brief Implementation of interactive update dialog.
 */

#include "update_dialog.h"
#include "build_options_dialog.h"
#include "build_config.h"
#include "core/services/theme_manager.h"
#include "mainwindow.h"
#include "base_skin.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QDesktopServices>
#include <QApplication>
#include <QMessageBox>
#include <QUrl>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <cstdio>

#if defined(Q_OS_UNIX)
#include <signal.h>
#include <unistd.h>
#endif

UpdateDialog::UpdateDialog(const ReleaseInfo &info, QWidget *parent)
    : FramelessDialog(parent)
    , m_info(info)
    , m_process(nullptr)
    , m_netManager(nullptr)
    , m_lblTitle(nullptr)
    , m_lblChangelog(nullptr)
    , m_lblStatus(nullptr)
    , m_progressBar(nullptr)
    , m_btnUpdate(nullptr)
    , m_btnCancel(nullptr)
    , m_btnDetails(nullptr)
    , m_btnConfig(nullptr)
    , m_txtLog(nullptr)
    , m_showingDetails(false)
    , m_isAppImageMode(false)
{
    const QString appImg = qEnvironmentVariable("APPIMAGE");
    m_isAppImageMode = (!appImg.isEmpty() && QFileInfo::exists(appImg));
    if (m_isAppImageMode) {
        m_appImageTargetPath = QFileInfo(appImg).absoluteFilePath();
    }

    setWindowTitle(tr("BubezView Software Update"));
    setMinimumWidth(500);
    setupUi();
}

UpdateDialog::~UpdateDialog()
{
    if (m_appImageReply) {
        m_appImageReply->disconnect(this);
        m_appImageReply->abort();
        m_appImageReply->deleteLater();
        m_appImageReply = nullptr;
    }
    if (m_appImageOutFile) {
        m_appImageOutFile->close();
        m_appImageOutFile.reset();
    }
    if (!m_appImageTempPath.isEmpty() && QFile::exists(m_appImageTempPath)) {
        QFile::remove(m_appImageTempPath);
    }

    if (m_process && m_process->state() != QProcess::NotRunning) {
#if defined(Q_OS_UNIX)
        const qint64 pid = m_process->processId();
        if (pid > 0) {
            ::kill(-static_cast<pid_t>(pid), SIGTERM);
            if (!m_process->waitForFinished(500)) {
                ::kill(-static_cast<pid_t>(pid), SIGKILL);
                m_process->waitForFinished(500);
            }
            return;
        }
#endif
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

void UpdateDialog::setupUi()
{
    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setSpacing(14);
    mainLayout->setContentsMargins(4, 4, 4, 4);

    m_lblTitle = new QLabel(this);
    m_lblTitle->setText(QString("<h3>%1</h3><p>%2 <b>%3</b> &nbsp;➔&nbsp; %4 <b>v%5</b></p>")
        .arg(tr("🎉 New version of BubezView is available!"))
        .arg(tr("Currently installed:"))
        .arg(UpdateManager::instance().currentVersion())
        .arg(tr("Available update:"))
        .arg(m_info.version));
    mainLayout->addWidget(m_lblTitle);

    QLabel *lblSecurity = new QLabel(this);
    if (m_info.isAuthentic) {
        lblSecurity->setText(tr("🛡️ <b>Cryptographically Verified:</b> Signed by Developer (Ed25519)"));
        lblSecurity->setStyleSheet(QStringLiteral("background-color: rgba(34, 197, 94, 0.12); color: #22c55e; border: 1px solid rgba(34, 197, 94, 0.3); border-radius: 6px; padding: 6px 10px; font-size: 11px;"));
    } else if (!m_info.sha256.isEmpty()) {
        lblSecurity->setText(tr("ℹ️ <b>Integrity Checksum:</b> SHA-256 available"));
        lblSecurity->setStyleSheet(QStringLiteral("background-color: rgba(56, 189, 248, 0.1); color: #38bdf8; border: 1px solid rgba(56, 189, 248, 0.25); border-radius: 6px; padding: 6px 10px; font-size: 11px;"));
    } else {
        lblSecurity->setText(tr("⚠️ <b>Unsigned Release:</b> Legacy release channel"));
        lblSecurity->setStyleSheet(QStringLiteral("background-color: rgba(234, 179, 8, 0.1); color: #eab308; border: 1px solid rgba(234, 179, 8, 0.25); border-radius: 6px; padding: 6px 10px; font-size: 11px;"));
    }
    mainLayout->addWidget(lblSecurity);

    const bool isDark = ThemeManager::isDarkTheme();
    m_lblChangelog = new QLabel(this);
    m_lblChangelog->setWordWrap(true);
    m_lblChangelog->setText(QString("<b>%1</b><br>%2").arg(tr("Changelog:"), m_info.changelog));
    m_lblChangelog->setStyleSheet(isDark
        ? QStringLiteral("background-color: rgba(255, 255, 255, 0.05); border: 1px solid rgba(255, 255, 255, 0.12); border-radius: 6px; padding: 10px; color: #e2e8f0;")
        : QStringLiteral("background-color: rgba(15, 23, 42, 0.04); border: 1px solid rgba(15, 23, 42, 0.12); border-radius: 6px; padding: 10px; color: #1e293b;"));
    mainLayout->addWidget(m_lblChangelog);

    m_lblStatus = new QLabel(
        m_isAppImageMode
            ? tr("Ready to update portable AppImage in place (shortcuts and Spacebar integration will be preserved).")
            : tr("Ready to update. Existing compilation optimizations will be preserved."),
        this);
    m_lblStatus->setStyleSheet(isDark
        ? QStringLiteral("color: #38bdf8; font-size: 11px;")
        : QStringLiteral("color: #0284c7; font-size: 11px;"));
    mainLayout->addWidget(m_lblStatus);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setTextVisible(false);
    m_progressBar->setFixedHeight(6);
    m_progressBar->hide();
    mainLayout->addWidget(m_progressBar);

    m_txtLog = new QTextEdit(this);
    m_txtLog->setReadOnly(true);
    m_txtLog->setStyleSheet("font-family: monospace; font-size: 10px; background-color: #111; color: #a3e635; border-radius: 4px;");
    m_txtLog->setFixedHeight(140);
    m_txtLog->hide();
    mainLayout->addWidget(m_txtLog);

    QHBoxLayout *btnLayout = new QHBoxLayout();
    btnLayout->setSpacing(8);

    m_btnDetails = new QPushButton(tr("Show Details ▼"), this);
    m_btnDetails->setCursor(Qt::PointingHandCursor);
    connect(m_btnDetails, &QPushButton::clicked, this, &UpdateDialog::toggleDetails);
    btnLayout->addWidget(m_btnDetails);

    m_btnConfig = new QPushButton(tr("⚙️ Customize Modules..."), this);
    m_btnConfig->setCursor(Qt::PointingHandCursor);
    connect(m_btnConfig, &QPushButton::clicked, this, &UpdateDialog::openBuildOptions);
    if (m_isAppImageMode) {
        m_btnConfig->hide();
    }
    btnLayout->addWidget(m_btnConfig);

    btnLayout->addStretch();

    m_btnCancel = new QPushButton(tr("Later"), this);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);
    btnLayout->addWidget(m_btnCancel);

    m_btnUpdate = new QPushButton(tr("🚀 Update Now"), this);
    m_btnUpdate->setCursor(Qt::PointingHandCursor);
    m_btnUpdate->setDefault(true);
    m_btnUpdate->setStyleSheet("background-color: #0284c7; color: white; font-weight: bold; padding: 6px 16px; border-radius: 4px;");
    connect(m_btnUpdate, &QPushButton::clicked, this, &UpdateDialog::startUpdate);
    btnLayout->addWidget(m_btnUpdate);

    mainLayout->addLayout(btnLayout);
}

void UpdateDialog::openBuildOptions()
{
    BuildOptionsDialog dlg(this);
    dlg.exec();
}

void UpdateDialog::toggleDetails()
{
    m_showingDetails = !m_showingDetails;
    m_txtLog->setVisible(m_showingDetails);
    m_btnDetails->setText(m_showingDetails ? tr("Hide Details ▲") : tr("Show Details ▼"));
    adjustSize();
}

void UpdateDialog::startUpdate()
{
    if (m_isAppImageMode) {
        startAppImageUpdate(m_appImageTargetPath);
        return;
    }

    QString scriptPath;
    const QString localInstallDir = QDir::homePath() + "/.local/share/bubezview";
    const QString targetScript = localInstallDir + "/Install";
    QDir().mkpath(localInstallDir);

    // Prefer fetching the latest standalone installer matching this release directly from update server
    const QString installerUrl = m_info.installerUrl.isEmpty()
        ? QStringLiteral("https://dawlinshare.web.app/install-bubezview.sh")
        : m_info.installerUrl;

    QProcess curlProc;
    QStringList curlArgs = {
        "-s", "-L", "--connect-timeout", "5",
        installerUrl,
        "-o", targetScript
    };
    curlProc.start("curl", curlArgs);
    if (curlProc.waitForFinished(6000) && curlProc.exitCode() == 0 && QFile::exists(targetScript) && QFile(targetScript).size() > 500) {
        QFile::setPermissions(targetScript, QFile::permissions(targetScript) | QFileDevice::ExeOwner | QFileDevice::ExeUser);
        QFile::remove(localInstallDir + "/install.sh");
        QFile::link(targetScript, localInstallDir + "/install.sh");
        scriptPath = targetScript;
    }

    // Fall back to local verified installer candidates if network retrieval failed
    if (scriptPath.isEmpty()) {
        scriptPath = UpdateManager::instance().findInstallerScript();
    }

    if (scriptPath.isEmpty()) {
        QMessageBox::information(this, tr("Update"),
            tr("Standalone installer script not found locally.<br>Opening project release download page..."));
        QDesktopServices::openUrl(QUrl(m_info.downloadUrl.isEmpty() ? "https://dawlinshare.web.app/" : m_info.downloadUrl));
        accept();
        return;
    }

    m_btnUpdate->setEnabled(false);
    m_btnCancel->setEnabled(false);
    m_progressBar->show();
    m_progressBar->setRange(0, 0); // Busy animation
    m_lblStatus->setText(tr("Compiling and applying updates in parallel..."));

    if (m_info.isAuthentic) {
        m_txtLog->append(tr("[Security] Verified developer Ed25519 cryptographic signature."));
        m_txtLog->append(QStringLiteral("[Security] Expected SHA-256: ") + m_info.sha256);
    }

    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
#if defined(Q_OS_UNIX)
    // Run the update build in its own process group so closing the dialog cleanly stops child compilers
    m_process->setChildProcessModifier([]() {
        ::setpgid(0, 0);
    });
#endif

    connect(m_process, &QProcess::readyReadStandardOutput, this, &UpdateDialog::onProcessOutput);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &UpdateDialog::onProcessFinished);

    QStringList args;
    args << QStringLiteral("--update") << QStringLiteral("--cli");
    if (BuildConfig::instance().activeHardwareProfile() != BuildConfig::HardwareProfile::SystemPackages) {
        args << QStringLiteral("--no-sudo");
    }
    args.append(BuildConfig::instance().toCMakeArgs());
    m_process->start(scriptPath, args);
}

void UpdateDialog::onProcessOutput()
{
    if (!m_process) return;
    QString out = QString::fromUtf8(m_process->readAllStandardOutput());
    m_txtLog->append(out);

    if (out.contains("[100%] Built target") || out.contains("Built target bubezview")) {
        m_progressBar->setValue(100);
        m_lblStatus->setText(tr("✅ Compilation completed! Finalizing installation..."));
    } else if (out.contains("Compilazione")) {
        m_lblStatus->setText(tr("⚙️ Compiling incremental C++ binaries..."));
    } else if (out.contains("CMake")) {
        m_lblStatus->setText(tr("🔧 Configuring build environment..."));
    } else if (out.contains("Verifica") || out.contains("ldd")) {
        m_lblStatus->setText(tr("🔍 Performing smoke test and library verification..."));
    }
}

void UpdateDialog::startAppImageUpdate(const QString &appImagePath)
{
    const QString downloadUrl = !m_info.appImageUrl.isEmpty()
        ? m_info.appImageUrl
        : (m_info.downloadUrl.endsWith(QLatin1String(".AppImage"), Qt::CaseInsensitive)
               ? m_info.downloadUrl
               : QString());

    if (downloadUrl.isEmpty()) {
        QMessageBox::information(
            this,
            tr("AppImage Update"),
            tr("No direct AppImage download URL is published for v%1 yet.<br>"
               "Opening the release download page...").arg(m_info.version));
        QDesktopServices::openUrl(QUrl(m_info.downloadUrl.isEmpty()
                                           ? QStringLiteral("https://dawlinshare.web.app/")
                                           : m_info.downloadUrl));
        accept();
        return;
    }

    const QFileInfo targetInfo(appImagePath);
    const QFileInfo dirInfo(targetInfo.absolutePath());
    if (!dirInfo.isWritable()) {
        QMessageBox::warning(
            this,
            tr("AppImage Not Writable"),
            tr("Cannot update AppImage in place because its folder is not writable:\n%1")
                .arg(targetInfo.absolutePath()));
        return;
    }

    m_appImageTempPath = appImagePath + QStringLiteral(".new");
    QFile::remove(m_appImageTempPath);
    m_appImageOutFile = std::make_unique<QFile>(m_appImageTempPath);
    if (!m_appImageOutFile->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        m_appImageOutFile.reset();
        QMessageBox::warning(
            this,
            tr("AppImage Update Failed"),
            tr("Unable to create temporary update file:\n%1").arg(m_appImageTempPath));
        return;
    }

    m_appImageHasher = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);

    m_btnUpdate->setEnabled(false);
    m_btnCancel->setEnabled(false);
    m_progressBar->show();
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_lblStatus->setText(tr("⬇️ Downloading updated AppImage..."));
    m_txtLog->append(tr("[AppImage] Target: %1").arg(appImagePath));
    m_txtLog->append(tr("[AppImage] Downloading: %1").arg(downloadUrl));

    if (!m_netManager) {
        m_netManager = new QNetworkAccessManager(this);
    }

    QNetworkRequest req{QUrl(downloadUrl)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("BubezView/") + UpdateManager::instance().currentVersion());

    m_appImageReply = m_netManager->get(req);

    connect(m_appImageReply, &QNetworkReply::readyRead, this, [this]() {
        if (!m_appImageReply || !m_appImageOutFile) return;
        const QByteArray chunk = m_appImageReply->readAll();
        if (!chunk.isEmpty()) {
            m_appImageOutFile->write(chunk);
            if (m_appImageHasher) {
                m_appImageHasher->addData(chunk);
            }
        }
    });

    connect(m_appImageReply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
        if (total > 0) {
            const int pct = static_cast<int>((received * 100) / total);
            m_progressBar->setRange(0, 100);
            m_progressBar->setValue(qBound(0, pct, 100));
            m_lblStatus->setText(tr("⬇️ Downloading AppImage... %1 / %2 MB (%3%)")
                .arg(received / (1024.0 * 1024.0), 0, 'f', 1)
                .arg(total / (1024.0 * 1024.0), 0, 'f', 1)
                .arg(pct));
        } else {
            m_progressBar->setRange(0, 0);
            m_lblStatus->setText(tr("⬇️ Downloading AppImage... %1 MB")
                .arg(received / (1024.0 * 1024.0), 0, 'f', 1));
        }
    });

    connect(m_appImageReply, &QNetworkReply::finished, this, [this, appImagePath]() {
        QNetworkReply *reply = m_appImageReply;
        m_appImageReply = nullptr;
        if (!reply) return;

        // Flush any remaining buffered bytes
        if (m_appImageOutFile && reply->bytesAvailable() > 0) {
            const QByteArray rest = reply->readAll();
            m_appImageOutFile->write(rest);
            if (m_appImageHasher) {
                m_appImageHasher->addData(rest);
            }
        }
        if (m_appImageOutFile) {
            m_appImageOutFile->flush();
            m_appImageOutFile->close();
            m_appImageOutFile.reset();
        }

        const auto netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        auto failUpdate = [this](const QString &msg) {
            if (!m_appImageTempPath.isEmpty()) {
                QFile::remove(m_appImageTempPath);
                m_appImageTempPath.clear();
            }
            m_appImageHasher.reset();
            m_progressBar->setRange(0, 100);
            m_progressBar->setValue(0);
            m_lblStatus->setText(tr("❌ AppImage update failed."));
            m_txtLog->append(QStringLiteral("[Error] ") + msg);
            m_btnDetails->setText(tr("Hide Details ▲"));
            m_txtLog->show();
            m_showingDetails = true;
            m_btnUpdate->setEnabled(true);
            m_btnCancel->setEnabled(true);
            m_btnCancel->setText(tr("Close"));
            adjustSize();
        };

        if (netErr != QNetworkReply::NoError) {
            failUpdate(errStr);
            return;
        }

        // Verify downloaded payload starts with ELF header (prevents replacing AppImage with an HTML error page)
        QFile verifyFile(m_appImageTempPath);
        if (!verifyFile.open(QIODevice::ReadOnly) || verifyFile.size() < 65536) {
            failUpdate(tr("Downloaded AppImage file is empty or truncated."));
            return;
        }
        const QByteArray magic = verifyFile.read(4);
        verifyFile.close();
        if (magic != QByteArray("\x7f""ELF", 4)) {
            failUpdate(tr("Downloaded payload is not a valid Linux AppImage executable."));
            return;
        }

        // Verify SHA-256 checksum when provided by release metadata
        const QString expectedSha = !m_info.appImageSha256.isEmpty() ? m_info.appImageSha256 : QString();
        if (!expectedSha.isEmpty() && m_appImageHasher) {
            const QString actualSha = QString::fromLatin1(m_appImageHasher->result().toHex()).toLower();
            if (actualSha != expectedSha) {
                failUpdate(tr("SHA-256 checksum mismatch (expected %1, got %2).").arg(expectedSha, actualSha));
                return;
            }
            m_txtLog->append(tr("[Security] SHA-256 verified: %1").arg(actualSha));
        }
        m_appImageHasher.reset();

        QFile::setPermissions(m_appImageTempPath,
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                              QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                              QFileDevice::ReadOther | QFileDevice::ExeOther);

        // Atomically replace the running AppImage file on POSIX (the running process keeps its old inode open)
        if (std::rename(QFile::encodeName(m_appImageTempPath).constData(),
                        QFile::encodeName(appImagePath).constData()) != 0) {
            failUpdate(tr("Failed to atomically replace %1.").arg(appImagePath));
            return;
        }
        m_appImageTempPath.clear();

        m_progressBar->setRange(0, 100);
        m_progressBar->setValue(100);
        m_lblStatus->setText(tr("✅ AppImage updated successfully!"));
        m_txtLog->append(tr("[AppImage] Replaced successfully in place."));
        showUpdateCompletedPrompt();
    });
}

void UpdateDialog::showUpdateCompletedPrompt()
{
    // Close the progress dialog automatically
    accept();

    QWidget *topParent = this->parentWidget();
    if (!topParent) {
        topParent = window();
    }

    QMessageBox msgBox(topParent);
    msgBox.setWindowTitle(tr("Update Completed"));
    msgBox.setText(QString("<h3>%1</h3><p>%2 <b>v%3</b>.</p><p>%4</p>")
        .arg(tr("🎉 BubezView has been updated successfully!"))
        .arg(tr("Installed version:"))
        .arg(m_info.version)
        .arg(tr("Would you like to restart BubezView now to apply the updates, or continue using the current session?")));
    msgBox.setIcon(QMessageBox::Question);

    QPushButton *btnRestart = msgBox.addButton(tr("🔄 Restart Now"), QMessageBox::AcceptRole);
    msgBox.addButton(tr("Continue"), QMessageBox::RejectRole);
    msgBox.setDefaultButton(btnRestart);

    msgBox.exec();

    if (msgBox.clickedButton() == btnRestart) {
        restartApplication();
    }
}

void UpdateDialog::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    m_progressBar->setRange(0, 100);

    if (exitStatus == QProcess::NormalExit && exitCode == 0) {
        m_progressBar->setValue(100);
        m_lblStatus->setText(tr("✅ Update completed successfully!"));
        showUpdateCompletedPrompt();
    } else {
        m_progressBar->setValue(0);
        m_lblStatus->setText(tr("❌ Update failed. See compiler output details below."));
        m_btnDetails->setText(tr("Hide Details ▲"));
        m_txtLog->show();
        m_showingDetails = true;
        m_btnCancel->setEnabled(true);
        m_btnCancel->setText(tr("Close"));
        adjustSize();
    }
}

void UpdateDialog::restartApplication()
{
    QString appPath;
    const QString appImagePath = qEnvironmentVariable("APPIMAGE");
    if (!appImagePath.isEmpty() && QFileInfo::exists(appImagePath)) {
        appPath = QFileInfo(appImagePath).absoluteFilePath();
    } else {
        appPath = QApplication::applicationFilePath();
        const QString installedBin = QDir::homePath() + "/.local/bin/bubezview";
        if (QFile::exists(installedBin) && (QFile::permissions(installedBin) & QFileDevice::ExeUser)) {
            appPath = installedBin;
        }
    }

    QStringList args;

    // Detect if there is an active file open to restore it on relaunch
    QString curPath;
    QWidget *top = window();
    if (auto *skin = qobject_cast<BaseSkin*>(top)) {
        curPath = skin->currentFilePath();
    } else {
        for (QWidget *w : QApplication::topLevelWidgets()) {
            if (auto *bs = qobject_cast<BaseSkin*>(w)) {
                curPath = bs->currentFilePath();
                if (!curPath.isEmpty()) break;
            }
        }
    }

    if (!curPath.isEmpty()) {
        args << curPath;
    }

    QProcess::startDetached(appPath, args);
    QApplication::quit();
}
