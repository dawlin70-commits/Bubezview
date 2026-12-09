/**
 * @file pdf_password_dialog.cpp
 * @brief Implementation of BubezView-themed PDF password unlock and AES-256 management dialogs.
 */

#include "pdf_password_dialog.h"
#include "build_config.h"
#include "package_manager_helper.h"
#include "core/services/theme_manager.h"
#include "vector_icons.h"

#include <poppler/qt6/poppler-qt6.h>

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QCheckBox>
#include <QRadioButton>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QTemporaryFile>
#include <QProcess>
#include <QStandardPaths>
#include <QApplication>

// ============================================================================
// PdfPasswordPromptDialog
// ============================================================================

PdfPasswordPromptDialog::PdfPasswordPromptDialog(const QString &fileName, QWidget *parent)
    : FramelessDialog(parent)
{
    setWindowTitle(tr("Password Protected PDF"));
    setResizable(false);
    setFixedWidth(440);
    setupUi(fileName);
    updateThemeStyles();
    adjustSize();
    if (m_editPassword) {
        m_editPassword->setFocus();
    }
}

void PdfPasswordPromptDialog::setupUi(const QString &fileName)
{
    auto *lay = contentLayout();
    lay->setSpacing(12);
    lay->setContentsMargins(6, 4, 6, 4);

    m_lblSubtitle = new QLabel(
        fileName.isEmpty()
            ? tr("This document is encrypted. Enter the password to unlock and view it.")
            : tr("<b>%1</b> is password protected.<br>Enter the password to unlock and view it.")
                  .arg(fileName.toHtmlEscaped()),
        this
    );
    m_lblSubtitle->setWordWrap(true);
    lay->addWidget(m_lblSubtitle);

    // Password input row with inline visibility toggle
    auto *rowLay = new QHBoxLayout();
    rowLay->setSpacing(6);

    m_editPassword = new QLineEdit(this);
    m_editPassword->setEchoMode(QLineEdit::Password);
    m_editPassword->setPlaceholderText(tr("Enter document password..."));
    m_editPassword->setMinimumHeight(34);
    connect(m_editPassword, &QLineEdit::returnPressed, this, &QDialog::accept);
    connect(m_editPassword, &QLineEdit::textChanged, this, [this]() {
        if (m_lblError && m_lblError->isVisible()) {
            m_lblError->hide();
        }
    });

    m_btnToggleVis = new QToolButton(this);
    m_btnToggleVis->setCheckable(true);
    m_btnToggleVis->setFixedSize(34, 34);
    m_btnToggleVis->setCursor(Qt::PointingHandCursor);
    m_btnToggleVis->setToolTip(tr("Show / hide password"));
    connect(m_btnToggleVis, &QToolButton::toggled, this, [this](bool checked) {
        if (m_editPassword) {
            m_editPassword->setEchoMode(checked ? QLineEdit::Normal : QLineEdit::Password);
        }
    });

    rowLay->addWidget(m_editPassword, 1);
    rowLay->addWidget(m_btnToggleVis);
    lay->addLayout(rowLay);

    // Inline error banner (hidden until an incorrect password is submitted)
    m_lblError = new QLabel(this);
    m_lblError->setWordWrap(true);
    m_lblError->hide();
    lay->addWidget(m_lblError);

    // Footer buttons
    auto *btnLay = new QHBoxLayout();
    btnLay->setSpacing(8);
    btnLay->addStretch(1);

    m_btnCancel = new QPushButton(tr("Cancel"), this);
    m_btnCancel->setMinimumHeight(34);
    m_btnCancel->setMinimumWidth(92);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btnUnlock = new QPushButton(tr("Unlock"), this);
    m_btnUnlock->setMinimumHeight(34);
    m_btnUnlock->setMinimumWidth(104);
    m_btnUnlock->setDefault(true);
    m_btnUnlock->setCursor(Qt::PointingHandCursor);
    connect(m_btnUnlock, &QPushButton::clicked, this, &QDialog::accept);

    btnLay->addWidget(m_btnCancel);
    btnLay->addWidget(m_btnUnlock);
    lay->addLayout(btnLay);
}

QString PdfPasswordPromptDialog::password() const
{
    return m_editPassword ? m_editPassword->text() : QString();
}

void PdfPasswordPromptDialog::setErrorMessage(const QString &message)
{
    if (!m_lblError) return;
    if (message.isEmpty()) {
        m_lblError->hide();
    } else {
        m_lblError->setText(message);
        m_lblError->show();
        adjustSize();
    }
    if (m_editPassword) {
        m_editPassword->selectAll();
        m_editPassword->setFocus();
    }
}

void PdfPasswordPromptDialog::updateThemeStyles()
{
    FramelessDialog::updateThemeStyles();
    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());

    const QColor iconColor = isLight ? QColor("#334155") : QColor("#cbd5e1");
    setDialogIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Lock, QColor("#3b82f6"), 18).pixmap(18, 18));

    const QString textColor = isLight ? "#1e293b" : "#e2e8f0";
    const QString inputBg = isLight ? "#ffffff" : "rgba(15, 23, 42, 0.72)";
    const QString inputBorder = isLight ? "rgba(148, 163, 184, 0.55)" : "rgba(148, 163, 184, 0.28)";
    const QString secBtnBg = isLight ? "rgba(15, 23, 42, 0.06)" : "rgba(255, 255, 255, 0.08)";
    const QString secBtnHover = isLight ? "rgba(15, 23, 42, 0.12)" : "rgba(255, 255, 255, 0.15)";

    if (m_lblSubtitle) {
        m_lblSubtitle->setStyleSheet(QString("color: %1; font-size: 12.5px;").arg(textColor));
    }
    if (m_editPassword) {
        m_editPassword->setStyleSheet(QString(
            "QLineEdit {"
            "   background: %1; color: %2; border: 1px solid %3;"
            "   border-radius: 8px; padding: 4px 10px; font-size: 13px;"
            "}"
            "QLineEdit:focus { border: 1.5px solid #3b82f6; }"
        ).arg(inputBg, textColor, inputBorder));
    }
    if (m_btnToggleVis) {
        m_btnToggleVis->setIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Eye, iconColor, 16));
        m_btnToggleVis->setStyleSheet(QString(
            "QToolButton { background: %1; border: 1px solid %2; border-radius: 8px; }"
            "QToolButton:hover { background: %3; }"
            "QToolButton:checked { background: rgba(59, 130, 246, 0.20); border-color: #3b82f6; }"
        ).arg(secBtnBg, inputBorder, secBtnHover));
    }
    if (m_lblError) {
        m_lblError->setStyleSheet(QString(
            "QLabel {"
            "   color: %1; background: %2; border: 1px solid %3;"
            "   border-radius: 7px; padding: 6px 10px; font-size: 12px;"
            "}"
        ).arg(isLight ? "#b91c1c" : "#fca5a5",
              isLight ? "rgba(239, 68, 68, 0.10)" : "rgba(239, 68, 68, 0.18)",
              isLight ? "rgba(220, 38, 38, 0.35)" : "rgba(248, 113, 113, 0.35)"));
    }
    if (m_btnCancel) {
        m_btnCancel->setStyleSheet(QString(
            "QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 5px 14px; font-weight: 500; }"
            "QPushButton:hover { background: %4; }"
        ).arg(secBtnBg, textColor, inputBorder, secBtnHover));
    }
    if (m_btnUnlock) {
        m_btnUnlock->setStyleSheet(
            "QPushButton { background: #3b82f6; color: #ffffff; border: none; border-radius: 8px; padding: 5px 16px; font-weight: 600; }"
            "QPushButton:hover { background: #2563eb; }"
            "QPushButton:pressed { background: #1d4ed8; }"
        );
    }
}

// ============================================================================
// PdfPasswordDialog
// ============================================================================

PdfPasswordDialog::PdfPasswordDialog(const QString &filePath,
                                     const QString &knownCurrentPassword,
                                     QWidget *parent)
    : FramelessDialog(parent)
    , m_filePath(filePath)
    , m_knownCurrentPassword(knownCurrentPassword)
{
    // Probe encryption state directly from the file on disk
    if (!m_filePath.isEmpty() && QFileInfo::exists(m_filePath)) {
        std::unique_ptr<Poppler::Document> probe = Poppler::Document::load(m_filePath);
        if (probe) {
            m_isCurrentlyEncrypted = probe->isLocked() || probe->isEncrypted();
        }
    }

    setWindowTitle(m_isCurrentlyEncrypted ? tr("Manage PDF Password") : tr("Protect PDF with Password"));
    setResizable(false);
    setFixedWidth(480);
    setupUi();
    updateThemeStyles();
    onModeToggled();
    adjustSize();
}

QWidget *PdfPasswordDialog::createPasswordRow(QLineEdit *&outEdit, QToolButton *&outToggle, const QString &placeholder)
{
    auto *row = new QWidget(this);
    auto *hLay = new QHBoxLayout(row);
    hLay->setContentsMargins(0, 0, 0, 0);
    hLay->setSpacing(6);

    outEdit = new QLineEdit(row);
    outEdit->setEchoMode(QLineEdit::Password);
    outEdit->setPlaceholderText(placeholder);
    outEdit->setMinimumHeight(33);

    outToggle = new QToolButton(row);
    outToggle->setCheckable(true);
    outToggle->setFixedSize(33, 33);
    outToggle->setCursor(Qt::PointingHandCursor);
    outToggle->setToolTip(tr("Show / hide password"));
    connect(outToggle, &QToolButton::toggled, row, [outEdit](bool checked) {
        if (outEdit) {
            outEdit->setEchoMode(checked ? QLineEdit::Normal : QLineEdit::Password);
        }
    });

    hLay->addWidget(outEdit, 1);
    hLay->addWidget(outToggle);
    return row;
}

void PdfPasswordDialog::setupUi()
{
    auto *lay = contentLayout();
    lay->setSpacing(11);
    lay->setContentsMargins(6, 4, 6, 4);

    const QString fileName = QFileInfo(m_filePath).fileName();
    m_lblHeader = new QLabel(
        m_isCurrentlyEncrypted
            ? tr("<b>%1</b> is currently protected with a password.<br>"
                 "Choose whether to change the password or remove encryption.")
                  .arg(fileName.toHtmlEscaped())
            : tr("Encrypt <b>%1</b> using <b>AES-256</b> password protection.")
                  .arg(fileName.toHtmlEscaped()),
        this
    );
    m_lblHeader->setWordWrap(true);
    lay->addWidget(m_lblHeader);

    // Mode selector (shown only when the PDF is already encrypted)
    m_modeContainer = new QWidget(this);
    auto *modeLay = new QHBoxLayout(m_modeContainer);
    modeLay->setContentsMargins(0, 2, 0, 2);
    modeLay->setSpacing(16);

    m_radioChange = new QRadioButton(tr("Change password"), m_modeContainer);
    m_radioRemove = new QRadioButton(tr("Remove password"), m_modeContainer);
    m_radioChange->setChecked(true);
    m_radioChange->setCursor(Qt::PointingHandCursor);
    m_radioRemove->setCursor(Qt::PointingHandCursor);
    connect(m_radioChange, &QRadioButton::toggled, this, &PdfPasswordDialog::onModeToggled);

    modeLay->addWidget(m_radioChange);
    modeLay->addWidget(m_radioRemove);
    modeLay->addStretch(1);
    m_modeContainer->setVisible(m_isCurrentlyEncrypted);
    lay->addWidget(m_modeContainer);

    // Current password section (required when input PDF is encrypted)
    m_currentPwdSection = new QWidget(this);
    auto *curLay = new QVBoxLayout(m_currentPwdSection);
    curLay->setContentsMargins(0, 0, 0, 0);
    curLay->setSpacing(4);
    curLay->addWidget(new QLabel(tr("Current password:"), m_currentPwdSection));
    curLay->addWidget(createPasswordRow(m_editCurrentPwd, m_btnToggleCurrent, tr("Enter current password...")));
    if (!m_knownCurrentPassword.isEmpty() && m_editCurrentPwd) {
        m_editCurrentPwd->setText(m_knownCurrentPassword);
    }
    m_currentPwdSection->setVisible(m_isCurrentlyEncrypted);
    lay->addWidget(m_currentPwdSection);

    // New password + confirmation section
    m_newPwdSection = new QWidget(this);
    auto *newLay = new QVBoxLayout(m_newPwdSection);
    newLay->setContentsMargins(0, 0, 0, 0);
    newLay->setSpacing(6);
    newLay->addWidget(new QLabel(tr("New password:"), m_newPwdSection));
    newLay->addWidget(createPasswordRow(m_editNewPwd, m_btnToggleNew, tr("Enter new password...")));
    newLay->addWidget(new QLabel(tr("Confirm password:"), m_newPwdSection));
    newLay->addWidget(createPasswordRow(m_editConfirmPwd, m_btnToggleConfirm, tr("Re-enter new password...")));
    lay->addWidget(m_newPwdSection);

    // Permissions section
    m_permissionsSection = new QWidget(this);
    auto *permLay = new QVBoxLayout(m_permissionsSection);
    permLay->setContentsMargins(0, 4, 0, 2);
    permLay->setSpacing(5);
    auto *lblPerm = new QLabel(tr("Document permissions:"), m_permissionsSection);
    permLay->addWidget(lblPerm);

    auto *chkRow = new QHBoxLayout();
    chkRow->setSpacing(14);
    m_chkAllowPrint = new QCheckBox(tr("Allow printing"), m_permissionsSection);
    m_chkAllowCopy = new QCheckBox(tr("Allow copying"), m_permissionsSection);
    m_chkAllowModify = new QCheckBox(tr("Allow editing"), m_permissionsSection);
    m_chkAllowPrint->setChecked(true);
    m_chkAllowCopy->setChecked(true);
    m_chkAllowModify->setChecked(true);
    chkRow->addWidget(m_chkAllowPrint);
    chkRow->addWidget(m_chkAllowCopy);
    chkRow->addWidget(m_chkAllowModify);
    chkRow->addStretch(1);
    permLay->addLayout(chkRow);
    lay->addWidget(m_permissionsSection);

    // Inline status / error message
    m_lblStatus = new QLabel(this);
    m_lblStatus->setWordWrap(true);
    m_lblStatus->hide();
    lay->addWidget(m_lblStatus);

    // Footer action bar
    auto *btnLay = new QHBoxLayout();
    btnLay->setSpacing(8);

    m_btnCancel = new QPushButton(tr("Cancel"), this);
    m_btnCancel->setMinimumHeight(34);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);

    m_btnSaveCopy = new QPushButton(tr("Save Copy As..."), this);
    m_btnSaveCopy->setMinimumHeight(34);
    m_btnSaveCopy->setCursor(Qt::PointingHandCursor);
    connect(m_btnSaveCopy, &QPushButton::clicked, this, &PdfPasswordDialog::onSaveCopyAs);

    m_btnApply = new QPushButton(tr("Apply & Save"), this);
    m_btnApply->setMinimumHeight(34);
    m_btnApply->setDefault(true);
    m_btnApply->setCursor(Qt::PointingHandCursor);
    connect(m_btnApply, &QPushButton::clicked, this, &PdfPasswordDialog::onApplyInPlace);

    btnLay->addWidget(m_btnCancel);
    btnLay->addStretch(1);
    btnLay->addWidget(m_btnSaveCopy);
    btnLay->addWidget(m_btnApply);
    lay->addLayout(btnLay);
}

void PdfPasswordDialog::onModeToggled()
{
    const bool removeMode = m_isCurrentlyEncrypted && m_radioRemove && m_radioRemove->isChecked();
    if (m_newPwdSection) m_newPwdSection->setVisible(!removeMode);
    if (m_permissionsSection) m_permissionsSection->setVisible(!removeMode);
    if (m_btnApply) {
        m_btnApply->setText(removeMode ? tr("Remove & Save") : tr("Apply & Save"));
    }
    if (m_lblStatus) m_lblStatus->hide();
    adjustSize();
}

void PdfPasswordDialog::setStatusMessage(const QString &msg, bool isError)
{
    if (!m_lblStatus) return;
    if (msg.isEmpty()) {
        m_lblStatus->hide();
        adjustSize();
        return;
    }

    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());
    if (isError) {
        m_lblStatus->setStyleSheet(QString(
            "QLabel { color: %1; background: %2; border: 1px solid %3; border-radius: 7px; padding: 6px 10px; font-size: 12px; }"
        ).arg(isLight ? "#b91c1c" : "#fca5a5",
              isLight ? "rgba(239, 68, 68, 0.10)" : "rgba(239, 68, 68, 0.18)",
              isLight ? "rgba(220, 38, 38, 0.35)" : "rgba(248, 113, 113, 0.35)"));
    } else {
        m_lblStatus->setStyleSheet(QString(
            "QLabel { color: %1; background: %2; border: 1px solid %3; border-radius: 7px; padding: 6px 10px; font-size: 12px; }"
        ).arg(isLight ? "#15803d" : "#86efac",
              isLight ? "rgba(34, 197, 94, 0.10)" : "rgba(34, 197, 94, 0.16)",
              isLight ? "rgba(22, 163, 74, 0.35)" : "rgba(74, 222, 128, 0.35)"));
    }
    m_lblStatus->setText(msg);
    m_lblStatus->show();
    adjustSize();
}

bool PdfPasswordDialog::runOperation(const QString &targetOutputPath, bool inPlace)
{
    if (m_filePath.isEmpty() || !QFileInfo::exists(m_filePath)) {
        setStatusMessage(tr("Source PDF file does not exist."), true);
        return false;
    }

    const bool removeMode = m_isCurrentlyEncrypted && m_radioRemove && m_radioRemove->isChecked();
    const QString currentPwd = m_editCurrentPwd ? m_editCurrentPwd->text() : QString();
    const QString newPwd = m_editNewPwd ? m_editNewPwd->text() : QString();
    const QString confirmPwd = m_editConfirmPwd ? m_editConfirmPwd->text() : QString();

    if (!removeMode) {
        if (newPwd.isEmpty()) {
            setStatusMessage(tr("Please enter a new password."), true);
            if (m_editNewPwd) m_editNewPwd->setFocus();
            return false;
        }
        if (newPwd != confirmPwd) {
            setStatusMessage(tr("The new password and confirmation do not match."), true);
            if (m_editConfirmPwd) {
                m_editConfirmPwd->selectAll();
                m_editConfirmPwd->setFocus();
            }
            return false;
        }
    }

    // Locate QPDF executable (graceful soft-dependency check)
    QString qpdfBin = BuildConfig::qpdfExecutable();
    if (qpdfBin.isEmpty()) {
        qpdfBin = QStandardPaths::findExecutable(QStringLiteral("qpdf"));
    }
    if (qpdfBin.isEmpty()) {
        const QString installCmd = PackageManagerHelper::getInstallCommand(QStringLiteral("qpdf"));
        setStatusMessage(
            tr("QPDF is required to encrypt or decrypt PDF files. Install it with: %1").arg(installCmd),
            true
        );
        return false;
    }

    // Write to a sibling temporary file first so the original is never corrupted on failure
    const QFileInfo outInfo(targetOutputPath);
    QTemporaryFile tmpFile(outInfo.dir().filePath(QStringLiteral(".bubez_pwd_XXXXXX.pdf")));
    tmpFile.setAutoRemove(false);
    if (!tmpFile.open()) {
        setStatusMessage(tr("Cannot create temporary file in target folder."), true);
        return false;
    }
    const QString tmpPath = tmpFile.fileName();
    tmpFile.close();

    QStringList args;
    const bool passInputPasswordViaStdin = m_isCurrentlyEncrypted && !currentPwd.isEmpty();
    if (passInputPasswordViaStdin) {
        // Pass current password via stdin rather than argv so it is not exposed in process listings
        args << QStringLiteral("--password-file=-");
    }

    if (removeMode) {
        args << QStringLiteral("--decrypt");
    } else {
        args << QStringLiteral("--encrypt")
             << newPwd
             << newPwd
             << QStringLiteral("256")
             << (m_chkAllowPrint && m_chkAllowPrint->isChecked()
                     ? QStringLiteral("--print=full")
                     : QStringLiteral("--print=none"))
             << (m_chkAllowCopy && m_chkAllowCopy->isChecked()
                     ? QStringLiteral("--extract=y")
                     : QStringLiteral("--extract=n"))
             << (m_chkAllowModify && m_chkAllowModify->isChecked()
                     ? QStringLiteral("--modify=all")
                     : QStringLiteral("--modify=none"))
             << QStringLiteral("--");
    }

    args << m_filePath << tmpPath;

    QProcess proc;
    proc.start(qpdfBin, args);
    if (!proc.waitForStarted(5000)) {
        QFile::remove(tmpPath);
        setStatusMessage(tr("Failed to start QPDF process."), true);
        return false;
    }

    if (passInputPasswordViaStdin) {
        proc.write(currentPwd.toUtf8());
        proc.write("\n");
        proc.closeWriteChannel();
    }

    if (!proc.waitForFinished(30000)) {
        proc.kill();
        QFile::remove(tmpPath);
        setStatusMessage(tr("QPDF operation timed out."), true);
        return false;
    }

    const int exitCode = proc.exitCode();
    const QString stdErr = QString::fromUtf8(proc.readAllStandardError()).trimmed();

    // QPDF exit code 0 = clean success, 3 = succeeded with non-fatal warnings
    if ((exitCode != 0 && exitCode != 3) || !QFileInfo::exists(tmpPath) || QFileInfo(tmpPath).size() == 0) {
        QFile::remove(tmpPath);
        if (stdErr.contains(QStringLiteral("invalid password"), Qt::CaseInsensitive)) {
            setStatusMessage(tr("The current password is incorrect."), true);
            if (m_editCurrentPwd) {
                m_editCurrentPwd->selectAll();
                m_editCurrentPwd->setFocus();
            }
        } else {
            setStatusMessage(
                stdErr.isEmpty()
                    ? tr("QPDF failed with exit code %1.").arg(exitCode)
                    : tr("QPDF error: %1").arg(stdErr.left(200)),
                true
            );
        }
        return false;
    }

    // Move temporary output into final destination safely
    if (inPlace) {
        const QString backupPath = targetOutputPath + QStringLiteral(".bubez_bak");
        QFile::remove(backupPath);
        if (!QFile::rename(targetOutputPath, backupPath)) {
            QFile::remove(tmpPath);
            setStatusMessage(tr("Cannot overwrite the target file (check write permissions)."), true);
            return false;
        }
        if (!QFile::rename(tmpPath, targetOutputPath)) {
            QFile::rename(backupPath, targetOutputPath);
            QFile::remove(tmpPath);
            setStatusMessage(tr("Failed to replace PDF file atomically."), true);
            return false;
        }
        QFile::remove(backupPath);
    } else {
        if (QFile::exists(targetOutputPath) && !QFile::remove(targetOutputPath)) {
            QFile::remove(tmpPath);
            setStatusMessage(tr("Cannot overwrite destination file."), true);
            return false;
        }
        if (!QFile::rename(tmpPath, targetOutputPath)) {
            QFile::remove(tmpPath);
            setStatusMessage(tr("Failed to save output file."), true);
            return false;
        }
    }

    m_modifiedInPlace = inPlace;
    m_outputPath = targetOutputPath;
    m_appliedPassword = removeMode ? QString() : newPwd;
    return true;
}

void PdfPasswordDialog::onApplyInPlace()
{
    if (runOperation(m_filePath, true)) {
        accept();
    }
}

void PdfPasswordDialog::onSaveCopyAs()
{
    const QFileInfo fi(m_filePath);
    const bool removeMode = m_isCurrentlyEncrypted && m_radioRemove && m_radioRemove->isChecked();
    const QString suffix = removeMode ? QStringLiteral("_Unlocked.pdf") : QStringLiteral("_Protected.pdf");
    const QString defaultPath = fi.dir().filePath(fi.completeBaseName() + suffix);

    const QString chosen = QFileDialog::getSaveFileName(
        this,
        removeMode ? tr("Save Unprotected PDF Copy") : tr("Save Protected PDF Copy"),
        defaultPath,
        tr("PDF Documents (*.pdf)")
    );
    if (chosen.isEmpty()) return;

    const bool sameFile = (QFileInfo(chosen).canonicalFilePath() == fi.canonicalFilePath() && !fi.canonicalFilePath().isEmpty());
    if (runOperation(chosen, sameFile)) {
        accept();
    }
}

void PdfPasswordDialog::updateThemeStyles()
{
    FramelessDialog::updateThemeStyles();
    const bool isLight = ThemeManager::isLight(ThemeManager::currentPreset());

    const QColor iconColor = isLight ? QColor("#334155") : QColor("#cbd5e1");
    setDialogIcon(VectorIcons::createUiIcon(VectorIcons::UiIcon::Lock, QColor("#3b82f6"), 18).pixmap(18, 18));

    const QString textColor = isLight ? "#1e293b" : "#e2e8f0";
    const QString inputBg = isLight ? "#ffffff" : "rgba(15, 23, 42, 0.72)";
    const QString inputBorder = isLight ? "rgba(148, 163, 184, 0.55)" : "rgba(148, 163, 184, 0.28)";
    const QString secBtnBg = isLight ? "rgba(15, 23, 42, 0.06)" : "rgba(255, 255, 255, 0.08)";
    const QString secBtnHover = isLight ? "rgba(15, 23, 42, 0.12)" : "rgba(255, 255, 255, 0.15)";

    const QString inputStyle = QString(
        "QLineEdit {"
        "   background: %1; color: %2; border: 1px solid %3;"
        "   border-radius: 8px; padding: 4px 10px; font-size: 13px;"
        "}"
        "QLineEdit:focus { border: 1.5px solid #3b82f6; }"
    ).arg(inputBg, textColor, inputBorder);

    const QString toggleStyle = QString(
        "QToolButton { background: %1; border: 1px solid %2; border-radius: 8px; }"
        "QToolButton:hover { background: %3; }"
        "QToolButton:checked { background: rgba(59, 130, 246, 0.20); border-color: #3b82f6; }"
    ).arg(secBtnBg, inputBorder, secBtnHover);

    const QString secBtnStyle = QString(
        "QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 5px 14px; font-weight: 500; }"
        "QPushButton:hover { background: %4; }"
    ).arg(secBtnBg, textColor, inputBorder, secBtnHover);

    if (m_lblHeader) m_lblHeader->setStyleSheet(QString("color: %1; font-size: 12.5px;").arg(textColor));

    for (QLineEdit *ed : {m_editCurrentPwd, m_editNewPwd, m_editConfirmPwd}) {
        if (ed) ed->setStyleSheet(inputStyle);
    }
    const QIcon eyeIcon = VectorIcons::createUiIcon(VectorIcons::UiIcon::Eye, iconColor, 16);
    for (QToolButton *tb : {m_btnToggleCurrent, m_btnToggleNew, m_btnToggleConfirm}) {
        if (tb) {
            tb->setIcon(eyeIcon);
            tb->setStyleSheet(toggleStyle);
        }
    }

    const QString checkRadioStyle = QString("color: %1; font-size: 12.5px;").arg(textColor);
    for (QRadioButton *rb : {m_radioChange, m_radioRemove}) {
        if (rb) rb->setStyleSheet(checkRadioStyle);
    }
    for (QCheckBox *cb : {m_chkAllowPrint, m_chkAllowCopy, m_chkAllowModify}) {
        if (cb) cb->setStyleSheet(checkRadioStyle);
    }

    if (m_btnCancel) m_btnCancel->setStyleSheet(secBtnStyle);
    if (m_btnSaveCopy) m_btnSaveCopy->setStyleSheet(secBtnStyle);
    if (m_btnApply) {
        m_btnApply->setStyleSheet(
            "QPushButton { background: #3b82f6; color: #ffffff; border: none; border-radius: 8px; padding: 5px 16px; font-weight: 600; }"
            "QPushButton:hover { background: #2563eb; }"
            "QPushButton:pressed { background: #1d4ed8; }"
        );
    }
}
