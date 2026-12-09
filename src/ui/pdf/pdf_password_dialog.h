/**
 * @file pdf_password_dialog.h
 * @brief BubezView-themed FramelessDialog classes for unlocking encrypted PDFs
 *        and managing PDF password protection (Set, Change, Remove via AES-256 QPDF).
 */

#pragma once

#include "dialogs/frameless_dialog.h"
#include <QString>

class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;
class QCheckBox;
class QRadioButton;
class QWidget;

/**
 * @class PdfPasswordPromptDialog
 * @brief Native BubezView-themed dialog prompting the user for a password to unlock an encrypted PDF.
 */
class PdfPasswordPromptDialog : public FramelessDialog
{
    Q_OBJECT

public:
    /**
     * @brief Constructs a password unlock prompt for the specified document.
     * @param fileName Display file name of the locked PDF document.
     * @param parent Optional parent widget.
     */
    explicit PdfPasswordPromptDialog(const QString &fileName, QWidget *parent = nullptr);
    ~PdfPasswordPromptDialog() override = default;

    /**
     * @brief Returns the password currently entered by the user.
     * @return Plaintext password string.
     */
    QString password() const;

    /**
     * @brief Displays an inline error message (e.g. incorrect password) and refocuses the input field.
     * @param message Localized error message to display.
     */
    void setErrorMessage(const QString &message);

    /**
     * @brief Refreshes widget colors and stylesheets for Dark/Light theme consistency.
     */
    void updateThemeStyles() override;

private:
    void setupUi(const QString &fileName);

    QLabel *m_lblSubtitle = nullptr;
    QLabel *m_lblError = nullptr;
    QLineEdit *m_editPassword = nullptr;
    QToolButton *m_btnToggleVis = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnUnlock = nullptr;
};

/**
 * @class PdfPasswordDialog
 * @brief Native BubezView-themed dialog to set, change, or remove AES-256 password protection on a PDF.
 *
 * Uses QPDF for lossless structural encryption/decryption and supports both atomic in-place
 * replacement and saving a protected/unprotected copy to a new path.
 */
class PdfPasswordDialog : public FramelessDialog
{
    Q_OBJECT

public:
    /**
     * @brief Constructs the PDF Password Manager dialog.
     * @param filePath Absolute path of the target PDF file on disk.
     * @param knownCurrentPassword Optional password already used to unlock this PDF in the current session.
     * @param parent Optional parent widget.
     */
    explicit PdfPasswordDialog(const QString &filePath,
                               const QString &knownCurrentPassword = QString(),
                               QWidget *parent = nullptr);
    ~PdfPasswordDialog() override = default;

    /**
     * @brief True if the active PDF file on disk was modified in place.
     */
    bool modifiedInPlace() const { return m_modifiedInPlace; }

    /**
     * @brief Returns the output file path written by the last successful operation.
     */
    QString outputFilePath() const { return m_outputPath; }

    /**
     * @brief Returns the new password applied to the file (empty string if password was removed).
     */
    QString appliedPassword() const { return m_appliedPassword; }

    /**
     * @brief Refreshes widget colors and stylesheets for Dark/Light theme consistency.
     */
    void updateThemeStyles() override;

private slots:
    void onModeToggled();
    void onApplyInPlace();
    void onSaveCopyAs();

private:
    void setupUi();
    void setStatusMessage(const QString &msg, bool isError);
    bool runOperation(const QString &targetOutputPath, bool inPlace);
    QWidget *createPasswordRow(QLineEdit *&outEdit, QToolButton *&outToggle, const QString &placeholder);

    QString m_filePath;
    QString m_knownCurrentPassword;
    bool m_isCurrentlyEncrypted = false;

    bool m_modifiedInPlace = false;
    QString m_outputPath;
    QString m_appliedPassword;

    QLabel *m_lblHeader = nullptr;
    QWidget *m_modeContainer = nullptr;
    QRadioButton *m_radioChange = nullptr;
    QRadioButton *m_radioRemove = nullptr;

    QWidget *m_currentPwdSection = nullptr;
    QLineEdit *m_editCurrentPwd = nullptr;
    QToolButton *m_btnToggleCurrent = nullptr;

    QWidget *m_newPwdSection = nullptr;
    QLineEdit *m_editNewPwd = nullptr;
    QToolButton *m_btnToggleNew = nullptr;
    QLineEdit *m_editConfirmPwd = nullptr;
    QToolButton *m_btnToggleConfirm = nullptr;

    QWidget *m_permissionsSection = nullptr;
    QCheckBox *m_chkAllowPrint = nullptr;
    QCheckBox *m_chkAllowCopy = nullptr;
    QCheckBox *m_chkAllowModify = nullptr;

    QLabel *m_lblStatus = nullptr;
    QPushButton *m_btnCancel = nullptr;
    QPushButton *m_btnSaveCopy = nullptr;
    QPushButton *m_btnApply = nullptr;
};
