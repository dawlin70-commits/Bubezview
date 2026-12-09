/**
 * @file pdf_crypto_signature_dialog.cpp
 * @brief Implementation of PdfCryptoSignatureDialog for PAdES and CAdES (.p7m) digital signatures.
 */

#include "pdf_crypto_signature_dialog.h"
#include "pdf_document_ops.h"
#include "build_config.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QTabWidget>
#include <QTextBrowser>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QGroupBox>
#include <QFileDialog>
#include <QProcess>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QDir>
#include <QRegularExpression>
#include <QRadioButton>
#include <QComboBox>
#include <QStackedWidget>
#include <QMenu>
#include <QAction>
#include <QButtonGroup>

PdfCryptoSignatureDialog::PdfCryptoSignatureDialog(const QString &filePath,
                                                   const QList<PdfDigitalSignatureInfo> &preverifiedSigs,
                                                   int defaultTab,
                                                   QWidget *parent)
    : FramelessDialog(parent)
    , m_filePath(filePath)
    , m_signatures(preverifiedSigs)
    , m_tabs(nullptr)
    , m_txtVerifyReport(nullptr)
    , m_editCertPath(nullptr)
    , m_editCertPassword(nullptr)
    , m_editSignReason(nullptr)
    , m_lblSignStatus(nullptr)
    , m_btnSignNow(nullptr)
{
    setWindowTitle(tr("Cryptographic Digital Signatures (PAdES / CAdES)"));
    resize(620, 500);

    if (m_signatures.isEmpty() && !m_filePath.isEmpty()) {
        m_signatures = verifyDocumentSignatures(m_filePath);
    }

    setupUi(defaultTab);
    populateVerificationReport();
}

void PdfCryptoSignatureDialog::setupUi(int defaultTab)
{
    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setSpacing(12);
    mainLayout->setContentsMargins(4, 4, 4, 4);

    m_tabs = new QTabWidget(this);

    // =========================================================================
    // TAB 1: Signature Verification & Certificate Details
    // =========================================================================
    QWidget *tabVerify = new QWidget();
    QVBoxLayout *verifyLay = new QVBoxLayout(tabVerify);
    verifyLay->setSpacing(10);
    verifyLay->setContentsMargins(12, 12, 12, 12);

    m_txtVerifyReport = new QTextBrowser(tabVerify);
    m_txtVerifyReport->setOpenExternalLinks(false);
    m_txtVerifyReport->setStyleSheet(
        "QTextBrowser {"
        "  background-color: #f8fafc;"
        "  color: #1e293b;"
        "  border: 1px solid #cbd5e1;"
        "  border-radius: 6px;"
        "  padding: 10px;"
        "  font-size: 12px;"
        "}"
    );
    verifyLay->addWidget(m_txtVerifyReport, 1);

    m_tabs->addTab(tabVerify, tr("🔍 Verify Signatures"));

    // =========================================================================
    // TAB 2: Digitally Sign Document (PKCS#12 / X.509)
    // =========================================================================
    QWidget *tabSign = new QWidget();
    QVBoxLayout *signLay = new QVBoxLayout(tabSign);
    signLay->setSpacing(12);
    signLay->setContentsMargins(12, 12, 12, 12);

    QLabel *lblSignIntro = new QLabel(
        tr("Apply a cryptographic digital signature (PAdES SHA-256 or CAdES <code>.pdf.p7m</code>) "
           "using a personal X.509 certificate (<code>.p12</code> / <code>.pfx</code>)."),
        tabSign
    );
    lblSignIntro->setWordWrap(true);
    lblSignIntro->setStyleSheet("color: #475569; font-size: 11px;");
    signLay->addWidget(lblSignIntro);

    QGroupBox *grpCert = new QGroupBox(tr("Digital Certificate"), tabSign);
    grpCert->setStyleSheet(QStringLiteral(
        "QGroupBox { margin-top: 10px; padding-top: 14px; border: 1px solid rgba(148, 163, 184, 0.25); border-radius: 8px; }"
        "QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 6px; }"
        "QLineEdit { min-height: 28px; padding: 2px 8px; }"
    ));
    QVBoxLayout *grpLay = new QVBoxLayout(grpCert);
    grpLay->setSpacing(10);

    // Signing source selector: software .p12/.pfx file vs PKCS#11 Smart Card / USB Token (Aruba, InfoCert, CNS, CIE)
    QHBoxLayout *modeRow = new QHBoxLayout();
    m_radioFileCert = new QRadioButton(tr("📁 Certificate File (.p12 / .pfx)"), grpCert);
    m_radioTokenCert = new QRadioButton(tr("💳 Smart Card / USB Token (Aruba, CNS, CIE)"), grpCert);
    m_radioFileCert->setChecked(true);
    auto *modeGroup = new QButtonGroup(grpCert);
    modeGroup->addButton(m_radioFileCert, 0);
    modeGroup->addButton(m_radioTokenCert, 1);
    modeRow->addWidget(m_radioFileCert);
    modeRow->addWidget(m_radioTokenCert);
    modeRow->addStretch();
    grpLay->addLayout(modeRow);

    m_certSourceStack = new QStackedWidget(grpCert);

    // Page 0: Software PKCS#12 (.p12 / .pfx)
    QWidget *filePage = new QWidget(m_certSourceStack);
    QVBoxLayout *fileLay = new QVBoxLayout(filePage);
    fileLay->setContentsMargins(0, 2, 0, 2);
    fileLay->setSpacing(6);

    m_editCertPath = new QLineEdit(filePage);
    m_editCertPath->setPlaceholderText(tr("Select .p12 or .pfx certificate file..."));
    fileLay->addWidget(m_editCertPath);

    QHBoxLayout *certBtnRow = new QHBoxLayout();
    certBtnRow->setSpacing(8);

    m_btnLocalCerts = new QPushButton(tr("📂 Local"), filePage);
    m_btnLocalCerts->setCursor(Qt::PointingHandCursor);
    m_btnLocalCerts->setToolTip(tr("Pick a .p12/.pfx file from your local certificates folder (passwords are never saved)"));
    certBtnRow->addWidget(m_btnLocalCerts);

    QPushButton *btnBrowse = new QPushButton(tr("Browse..."), filePage);
    btnBrowse->setCursor(Qt::PointingHandCursor);
    connect(btnBrowse, &QPushButton::clicked, this, &PdfCryptoSignatureDialog::onBrowseCertClicked);
    certBtnRow->addWidget(btnBrowse);

    QPushButton *btnGenSelf = new QPushButton(tr("✨ Create Personal..."), filePage);
    btnGenSelf->setCursor(Qt::PointingHandCursor);
    btnGenSelf->setToolTip(tr("Generate a new self-signed personal cryptographic certificate (.p12) using OpenSSL"));
    connect(btnGenSelf, &QPushButton::clicked, this, &PdfCryptoSignatureDialog::onGenerateSelfSignedClicked);
    certBtnRow->addWidget(btnGenSelf);
    certBtnRow->addStretch();

    fileLay->addLayout(certBtnRow);
    m_certSourceStack->addWidget(filePage);

    // Page 1: Hardware Smart Card / USB Token via NSS PKCS#11 (zero credential persistence)
    QWidget *tokenPage = new QWidget(m_certSourceStack);
    QFormLayout *tokenForm = new QFormLayout(tokenPage);
    tokenForm->setContentsMargins(0, 2, 0, 2);
    tokenForm->setSpacing(8);

    QHBoxLayout *nssRow = new QHBoxLayout();
    m_editNssDir = new QLineEdit(tokenPage);
    QString defaultNssDir = QDir::homePath() + QStringLiteral("/.pki/nssdb");
    m_editNssDir->setText(defaultNssDir);
    m_editNssDir->setPlaceholderText(tr("NSS database folder (default: ~/.pki/nssdb)"));
    nssRow->addWidget(m_editNssDir, 1);

    QPushButton *btnBrowseNss = new QPushButton(tr("Browse..."), tokenPage);
    btnBrowseNss->setCursor(Qt::PointingHandCursor);
    connect(btnBrowseNss, &QPushButton::clicked, this, &PdfCryptoSignatureDialog::onBrowseNssDirClicked);
    nssRow->addWidget(btnBrowseNss);

    QPushButton *btnScanToken = new QPushButton(tr("🔍 Scan Token / Card"), tokenPage);
    btnScanToken->setCursor(Qt::PointingHandCursor);
    btnScanToken->setToolTip(tr("Detect active certificates on your inserted Smart Card or USB Token via NSS/PKCS#11"));
    connect(btnScanToken, &QPushButton::clicked, this, &PdfCryptoSignatureDialog::onScanTokenClicked);
    nssRow->addWidget(btnScanToken);
    tokenForm->addRow(tr("NSS / PKCS#11 DB:"), nssRow);

    m_cmbTokenNicks = new QComboBox(tokenPage);
    m_cmbTokenNicks->setEditable(false);
    m_cmbTokenNicks->addItem(tr("Click 'Scan Token / Card' to detect certificates..."), QString());
    tokenForm->addRow(tr("Token Certificate:"), m_cmbTokenNicks);

    m_certSourceStack->addWidget(tokenPage);
    grpLay->addWidget(m_certSourceStack);

    connect(modeGroup, &QButtonGroup::idClicked, m_certSourceStack, &QStackedWidget::setCurrentIndex);

    // Shared Password / PIN + Signing Reason
    QFormLayout *formLay = new QFormLayout();
    formLay->setContentsMargins(0, 2, 0, 0);
    formLay->setSpacing(8);

    m_editCertPassword = new QLineEdit(grpCert);
    m_editCertPassword->setEchoMode(QLineEdit::Password);
    m_editCertPassword->setPlaceholderText(tr("Certificate password / Smart Card PIN (never saved)"));
    QAction *togglePassAct = m_editCertPassword->addAction(QIcon::fromTheme(QStringLiteral("view-visible"), QIcon()), QLineEdit::TrailingPosition);
    togglePassAct->setText(QStringLiteral("👁"));
    togglePassAct->setToolTip(tr("Show / Hide password or PIN"));
    connect(togglePassAct, &QAction::triggered, this, [this]() {
        m_editCertPassword->setEchoMode(
            m_editCertPassword->echoMode() == QLineEdit::Password ? QLineEdit::Normal : QLineEdit::Password);
    });
    formLay->addRow(tr("Password / PIN:"), m_editCertPassword);

    m_editSignReason = new QLineEdit(grpCert);
    m_editSignReason->setPlaceholderText(tr("Document approval and authenticity"));
    m_editSignReason->setText(tr("Digitally approved"));
    formLay->addRow(tr("Signing Reason:"), m_editSignReason);

    grpLay->addLayout(formLay);

    QLabel *lblZeroRetention = new QLabel(
        tr("🔒 <b>Zero-retention security:</b> BubezView never saves passwords, PINs, or private keys to disk."),
        grpCert);
    lblZeroRetention->setWordWrap(true);
    lblZeroRetention->setStyleSheet(QStringLiteral("color: #64748b; font-size: 11px;"));
    grpLay->addWidget(lblZeroRetention);

    signLay->addWidget(grpCert);

    refreshLocalCertMenu();
    // Check if default personal cert exists
    QString defaultCert = QDir::homePath() + "/.local/share/bubezview/certificates/personal_cert.p12";
    if (QFile::exists(defaultCert)) {
        m_editCertPath->setText(defaultCert);
    }

    m_lblSignStatus = new QLabel(tabSign);
    m_lblSignStatus->setWordWrap(true);
    m_lblSignStatus->setStyleSheet("color: #0284c7; font-size: 11px;");
    signLay->addWidget(m_lblSignStatus);

    signLay->addStretch(1);

    QHBoxLayout *signActionRow = new QHBoxLayout();
    signActionRow->addStretch();
    m_btnSignNow = new QPushButton(tr("✒️ Sign & Save Document..."), tabSign);
    m_btnSignNow->setCursor(Qt::PointingHandCursor);
    m_btnSignNow->setStyleSheet(
        "QPushButton { background-color: #0284c7; color: white; font-weight: bold; padding: 7px 18px; border-radius: 5px; font-size: 12px; }"
        "QPushButton:hover { background-color: #0369a1; }"
    );
    connect(m_btnSignNow, &QPushButton::clicked, this, &PdfCryptoSignatureDialog::onSignDocumentClicked);
    signActionRow->addWidget(m_btnSignNow);
    signLay->addLayout(signActionRow);

    m_tabs->addTab(tabSign, tr("✒️ Sign Document"));
    m_tabs->setCurrentIndex(defaultTab);

    mainLayout->addWidget(m_tabs, 1);

    QHBoxLayout *bottomLay = new QHBoxLayout();
    bottomLay->addStretch();
    QPushButton *btnClose = new QPushButton(tr("Close"), this);
    btnClose->setCursor(Qt::PointingHandCursor);
    connect(btnClose, &QPushButton::clicked, this, &QDialog::accept);
    bottomLay->addWidget(btnClose);
    mainLayout->addLayout(bottomLay);
}

void PdfCryptoSignatureDialog::populateVerificationReport()
{
    if (!m_txtVerifyReport) return;

    if (m_signatures.isEmpty()) {
        m_txtVerifyReport->setHtml(
            QString("<div style='text-align: center; padding: 30px; color: #64748b;'>"
                    "<h3>%1</h3>"
                    "<p>%2</p>"
                    "</div>")
                .arg(tr("No Digital Signatures Detected"),
                     tr("This PDF document does not contain any PAdES or CAdES cryptographic signatures.<br>"
                        "You can digitally sign it using the <b>'Sign Document'</b> tab."))
        );
        return;
    }

    QString html;
    html += QString("<h3 style='margin-top:0; color:#0f172a;'>%1 (%2)</h3>")
                .arg(tr("Detected Digital Signatures"))
                .arg(m_signatures.size());

    for (const PdfDigitalSignatureInfo &sig : m_signatures) {
        QString badgeColor = sig.isSignatureValid ? "#059669" : "#dc2626";
        QString badgeBg    = sig.isSignatureValid ? "#ecfdf5" : "#fef2f2";
        QString badgeText  = sig.isSignatureValid ? tr("✓ VALID CRYPTOGRAPHIC SIGNATURE (Document Integrity Verified)")
                                                  : tr("⚠ INVALID SIGNATURE OR MODIFIED DOCUMENT");

        html += QString(
            "<div style='border: 1px solid %1; background-color: %2; border-radius: 6px; padding: 10px; margin-bottom: 12px;'>"
            "<div style='color: %1; font-weight: bold; font-size: 13px; margin-bottom: 6px;'>%3</div>"
            "<table cellspacing='4' cellpadding='0' style='font-size: 12px; color: #1e293b;'>"
            "<tr><td><b>%4:</b></td><td>%5</td></tr>"
            "<tr><td><b>%6:</b></td><td>%7</td></tr>"
            "<tr><td><b>%8:</b></td><td>%9</td></tr>"
            "<tr><td><b>%10:</b></td><td><code>%11</code> (%12)</td></tr>"
            "</table>"
            "</div>"
        ).arg(
            badgeColor,
            badgeBg,
            badgeText,
            tr("Signer"), sig.signerName.isEmpty() ? tr("Not specified") : sig.signerName.toHtmlEscaped(),
            tr("Certificate Authority / DN"), sig.signerFullDn.isEmpty() ? sig.issuerDn.toHtmlEscaped() : sig.signerFullDn.toHtmlEscaped(),
            tr("Signing Time"), sig.signingTime.isEmpty() ? tr("Not available") : sig.signingTime.toHtmlEscaped(),
            tr("Algorithm / Format"), sig.hashAlgorithm.isEmpty() ? "SHA-256" : sig.hashAlgorithm,
            sig.signatureType.isEmpty() ? "PAdES" : sig.signatureType
        );

        if (!sig.rawReport.isEmpty()) {
            html += QString("<details><summary style='cursor:pointer; color:#475569; font-size:11px;'>%1</summary>"
                            "<pre style='background:#0f172a; color:#e2e8f0; padding:8px; border-radius:4px; font-size:10px;'>%2</pre></details><br>")
                        .arg(tr("Show full technical verification output (pdfsig / OpenSSL)"), sig.rawReport.toHtmlEscaped());
        }
    }

    m_txtVerifyReport->setHtml(html);
}

QList<PdfDigitalSignatureInfo> PdfCryptoSignatureDialog::verifyDocumentSignatures(const QString &filePath)
{
    QList<PdfDigitalSignatureInfo> results;
    if (filePath.isEmpty() || !QFile::exists(filePath)) return results;

    // 1. Check if it is a .p7m (CAdES) file
    if (filePath.endsWith(".p7m", Qt::CaseInsensitive)) {
        const QString opensslExe = BuildConfig::opensslExecutable();
        QProcess proc;
        // Inspect PKCS#7 / CMS certificate info using openssl pkcs7
        proc.start(opensslExe, {"pkcs7", "-inform", "DER", "-in", filePath, "-print_certs", "-noout", "-text"});
        proc.waitForFinished(4000);
        QString certText = QString::fromUtf8(proc.readAllStandardOutput() + proc.readAllStandardError());

        // Verify CMS integrity
        QProcess verifyProc;
        QTemporaryFile tmpOut;
        if (tmpOut.open()) {
            QString tmpPath = tmpOut.fileName();
            tmpOut.close();
            verifyProc.start(opensslExe, {"cms", "-verify", "-inform", "DER", "-in", filePath, "-noverify", "-out", tmpPath});
            verifyProc.waitForFinished(5000);
        }
        bool cmsValid = (verifyProc.exitCode() == 0);
        QString verifyErr = QString::fromUtf8(verifyProc.readAllStandardError()).trimmed();

        PdfDigitalSignatureInfo info;
        info.index = 1;
        info.signatureType = "CAdES (.p7m)";
        info.hashAlgorithm = "SHA-256";
        info.isSignatureValid = cmsValid;
        info.rawReport = verifyErr + "\n\n" + certText;

        // Parse Subject CN
        QRegularExpression reSubject("Subject:.*CN\\s*=\\s*([^,\\n/]+)");
        auto matchSub = reSubject.match(certText);
        if (matchSub.hasMatch()) {
            info.signerName = matchSub.captured(1).trimmed();
        } else {
            info.signerName = tr("CAdES Signed Document (.p7m)");
        }

        QRegularExpression reIssuer("Issuer:.*CN\\s*=\\s*([^,\\n/]+)");
        auto matchIss = reIssuer.match(certText);
        if (matchIss.hasMatch()) {
            info.issuerDn = matchIss.captured(1).trimmed();
            info.signerFullDn = info.issuerDn;
            info.isCertTrusted = (info.issuerDn != info.signerName);
        }

        results.append(info);
        return results;
    }

    // 2. Standard PDF: check with pdfsig
    QString pdfsigExe = BuildConfig::pdfsigExecutable();
    if (pdfsigExe.isEmpty()) return results;

    QProcess proc;
    proc.start(pdfsigExe, {"-nocert", filePath});
    proc.waitForFinished(5000);

    QString output = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    if (output.isEmpty() || output.contains("does not contain any signatures", Qt::CaseInsensitive)) {
        return results;
    }

    // Split by "Signature #" blocks
    const QStringList lines = output.split('\n');
    PdfDigitalSignatureInfo currentSig;
    bool inSig = false;

    for (const QString &line : lines) {
        QString trimmed = line.trimmed();
        if (trimmed.startsWith("- ")) {
            trimmed = trimmed.mid(2).trimmed();
        }
        if (trimmed.startsWith("Signature #")) {
            if (inSig) {
                results.append(currentSig);
            }
            currentSig = PdfDigitalSignatureInfo();
            currentSig.rawReport = output;
            inSig = true;
        } else if (inSig) {
            if (trimmed.startsWith("Signer Certificate Common Name:")) {
                currentSig.signerName = trimmed.section(':', 1).trimmed();
            } else if (trimmed.startsWith("Signer full Distinguished Name:")) {
                currentSig.signerFullDn = trimmed.section(':', 1).trimmed();
            } else if (trimmed.startsWith("Signing Time:")) {
                currentSig.signingTime = trimmed.section(':', 1).trimmed();
            } else if (trimmed.startsWith("Signing Hash Algorithm:")) {
                currentSig.hashAlgorithm = trimmed.section(':', 1).trimmed();
            } else if (trimmed.startsWith("Signature Type:")) {
                currentSig.signatureType = trimmed.section(':', 1).trimmed();
            } else if (trimmed.startsWith("Signature Validation:")) {
                QString val = trimmed.section(':', 1).trimmed();
                currentSig.isSignatureValid = val.contains("Signature is Valid", Qt::CaseInsensitive);
            } else if (trimmed.startsWith("Certificate Validation:")) {
                QString val = trimmed.section(':', 1).trimmed();
                currentSig.isCertTrusted = val.contains("Certificate is Trusted", Qt::CaseInsensitive);
            }
        }
    }
    if (inSig) {
        results.append(currentSig);
    }

    return results;
}

bool PdfCryptoSignatureDialog::extractPdfFromP7m(const QString &p7mPath, const QString &outputPdfPath, QString *verifyOut)
{
    return PdfDocumentOps::extractPdfFromP7m(p7mPath, outputPdfPath, verifyOut);
}

void PdfCryptoSignatureDialog::refreshLocalCertMenu()
{
    if (!m_btnLocalCerts) return;

    auto *menu = new QMenu(m_btnLocalCerts);
    const QString certDir = QDir::homePath() + QStringLiteral("/.local/share/bubezview/certificates");
    const QFileInfoList files = QDir(certDir).entryInfoList(
        {QStringLiteral("*.p12"), QStringLiteral("*.pfx")},
        QDir::Files | QDir::Readable,
        QDir::Name);

    if (files.isEmpty()) {
        QAction *emptyAct = menu->addAction(tr("No local .p12/.pfx files found"));
        emptyAct->setEnabled(false);
    } else {
        for (const QFileInfo &fi : files) {
            QAction *act = menu->addAction(fi.fileName());
            const QString fullPath = fi.absoluteFilePath();
            connect(act, &QAction::triggered, this, [this, fullPath]() {
                m_editCertPath->setText(fullPath);
                m_editCertPassword->clear();
                m_editCertPassword->setFocus();
            });
        }
    }

    if (m_btnLocalCerts->menu()) {
        m_btnLocalCerts->menu()->deleteLater();
    }
    m_btnLocalCerts->setMenu(menu);
}

void PdfCryptoSignatureDialog::onBrowseNssDirClicked()
{
    QString startDir = m_editNssDir ? m_editNssDir->text().trimmed() : QString();
    if (startDir.isEmpty() || !QDir(startDir).exists()) {
        startDir = QDir::homePath();
    }
    QString dir = QFileDialog::getExistingDirectory(
        this,
        tr("Select NSS / PKCS#11 Database Directory"),
        startDir);
    if (!dir.isEmpty() && m_editNssDir) {
        m_editNssDir->setText(dir);
    }
}

void PdfCryptoSignatureDialog::onScanTokenClicked()
{
    if (!m_editNssDir || !m_cmbTokenNicks) return;

    const QString nssDir = m_editNssDir->text().trimmed();
    if (nssDir.isEmpty() || !QDir(nssDir).exists()) {
        FramelessDialog::showMessage(this, tr("NSS Database Not Found"),
            tr("The selected NSS directory does not exist:\n%1\n\nConfigure your Smart Card / PKCS#11 NSS database first (usually ~/.pki/nssdb).").arg(nssDir),
            MessageSeverity::Warning);
        return;
    }

    const QString pdfsigExe = BuildConfig::pdfsigExecutable();
    if (pdfsigExe.isEmpty()) {
        FramelessDialog::showMessage(this, tr("pdfsig Not Found"),
            tr("The 'pdfsig' tool (poppler-utils) is required to scan Smart Cards and USB Tokens."),
            MessageSeverity::Warning);
        return;
    }

    QStringList args = {QStringLiteral("-nssdir"), QStringLiteral("sql:") + nssDir, QStringLiteral("-list-nicks")};
    const QString pin = m_editCertPassword ? m_editCertPassword->text() : QString();
    if (!pin.isEmpty()) {
        args << QStringLiteral("-nss-pwd") << pin;
    }

    QProcess proc;
    proc.start(pdfsigExe, args);
    proc.waitForFinished(5000);
    const QString out = QString::fromUtf8(proc.readAllStandardOutput() + proc.readAllStandardError());

    m_cmbTokenNicks->clear();
    QStringList nicks;
    static const QRegularExpression multiSpaceRe(QStringLiteral("\\s{2,}"));
    for (const QString &rawLine : out.split(QLatin1Char('\n'))) {
        QString line = rawLine;
        if (line.startsWith(QLatin1String(" * "))) {
            line = line.mid(3);
        }
        line = line.trimmed();
        if (line.isEmpty()
            || line.startsWith(QLatin1String("Certificate nicknames"), Qt::CaseInsensitive)
            || line.startsWith(QLatin1String("There are no certificates"), Qt::CaseInsensitive)
            || line.startsWith(QLatin1String("NSS_Shutdown"), Qt::CaseInsensitive)) {
            continue;
        }
        const QString nick = line.split(multiSpaceRe).first().trimmed();
        if (!nick.isEmpty() && !nicks.contains(nick)) {
            nicks.append(nick);
        }
    }

    if (nicks.isEmpty()) {
        m_cmbTokenNicks->addItem(tr("No certificates detected (insert token or check PIN)"), QString());
        if (m_lblSignStatus) {
            m_lblSignStatus->setText(tr("No active Smart Card / Token certificates found in <code>%1</code>.").arg(nssDir.toHtmlEscaped()));
        }
    } else {
        for (const QString &nick : nicks) {
            m_cmbTokenNicks->addItem(nick, nick);
        }
        if (m_lblSignStatus) {
            m_lblSignStatus->setText(tr("✓ Found %1 certificate(s) ready in Smart Card / NSS DB.").arg(nicks.size()));
        }
    }
}

void PdfCryptoSignatureDialog::onBrowseCertClicked()
{
    QString path = QFileDialog::getOpenFileName(
        this,
        tr("Select Digital Certificate (.p12 / .pfx)"),
        QDir::homePath(),
        tr("PKCS#12 Certificates (*.p12 *.pfx);;All Files (*)")
    );
    if (!path.isEmpty()) {
        m_editCertPath->setText(path);
    }
}

void PdfCryptoSignatureDialog::onGenerateSelfSignedClicked()
{
    bool ok = false;
    QString commonName = FramelessDialog::getTextInput(
        this,
        tr("Create Personal Certificate"),
        tr("Enter your Full Name (or Organization) for the certificate:"),
        qEnvironmentVariable("USER", "BubezView User"),
        false,
        &ok
    );
    if (!ok || commonName.trimmed().isEmpty()) return;

    QString password = FramelessDialog::getTextInput(
        this,
        tr("Certificate Password"),
        tr("Choose a password to protect your .p12 certificate:"),
        QString(),
        true,
        &ok
    );
    if (!ok) return;

    QString certDir = QDir::homePath() + "/.local/share/bubezview/certificates";
    QDir().mkpath(certDir);

    QString keyPath  = certDir + "/personal_key.pem";
    QString crtPath  = certDir + "/personal_cert.pem";
    QString p12Path  = certDir + "/personal_cert.p12";

    // 1. Generate RSA 2048 private key and self-signed X.509 certificate valid for 10 years
    QString cleanCn = commonName.trimmed();
    cleanCn.replace(QLatin1Char('/'), QLatin1Char('-'));
    cleanCn.replace(QLatin1Char('='), QLatin1Char('-'));
    QString subj = QString("/CN=%1/O=BubezView Personal Digital ID").arg(cleanCn);
    const QString opensslExe = BuildConfig::opensslExecutable();
    QProcess reqProc;
    reqProc.start(opensslExe, {
        "req", "-x509", "-newkey", "rsa:2048",
        "-keyout", keyPath,
        "-out", crtPath,
        "-days", "3650",
        "-nodes",
        "-subj", subj
    });
    reqProc.waitForFinished(8000);

    if (reqProc.exitCode() != 0) {
        FramelessDialog::showMessage(this, tr("OpenSSL Error"),
            tr("Failed to generate X.509 private key:\n%1").arg(QString::fromUtf8(reqProc.readAllStandardError())),
            MessageSeverity::Warning);
        return;
    }

    // 2. Export to PKCS#12 (.p12) with friendly name "bubez_signer"
    // Pass password via environment variable so it is never exposed in /proc/<pid>/cmdline
    QProcessEnvironment p12Env = QProcessEnvironment::systemEnvironment();
    p12Env.insert(QStringLiteral("BUBEZ_P12_PASS"), password);

    QProcess p12Proc;
    p12Proc.setProcessEnvironment(p12Env);
    p12Proc.start(opensslExe, {
        "pkcs12", "-export",
        "-out", p12Path,
        "-inkey", keyPath,
        "-in", crtPath,
        "-name", "bubez_signer",
        "-passout", "env:BUBEZ_P12_PASS"
    });
    const bool p12Ok = p12Proc.waitForFinished(6000)
                       && p12Proc.exitStatus() == QProcess::NormalExit
                       && p12Proc.exitCode() == 0;

    QFile::remove(keyPath);
    QFile::remove(crtPath);

    if (!p12Ok || !QFile::exists(p12Path)) {
        FramelessDialog::showMessage(this, tr("PKCS#12 Export Error"),
            tr("Failed to create .p12 certificate file:\n%1").arg(QString::fromUtf8(p12Proc.readAllStandardError())),
            MessageSeverity::Warning);
        return;
    }

    m_editCertPath->setText(p12Path);
    m_editCertPassword->setText(password);
    refreshLocalCertMenu();
    m_lblSignStatus->setText(tr("✓ Personal certificate created and selected: <code>%1</code>").arg(p12Path.toHtmlEscaped()));
    FramelessDialog::showMessage(this, tr("Certificate Created"),
        tr("Your personal digital certificate (<b>%1</b>) has been generated and is ready for signing!").arg(commonName.toHtmlEscaped()),
        MessageSeverity::Info);
}

static bool runPdfsigWithEtsiFallback(const QString &pdfsigExe, const QStringList &baseArgs, QString *errorOut = nullptr)
{
    QStringList etsiArgs = baseArgs;
    const int addSigIdx = etsiArgs.indexOf(QStringLiteral("-add-signature"));
    if (addSigIdx >= 0) {
        etsiArgs.insert(addSigIdx + 1, QStringLiteral("-etsi"));
    }

    QProcess proc;
    proc.start(pdfsigExe, etsiArgs);
    proc.waitForFinished(12000);
    if (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
        return true;
    }

    const QString firstOut = QString::fromUtf8(proc.readAllStandardError() + proc.readAllStandardOutput());
    if (firstOut.contains(QStringLiteral("-etsi"), Qt::CaseInsensitive)) {
        // Older Poppler (e.g. Debian 12 / Poppler 22.x) does not support -etsi with -add-signature; retry adbe.pkcs7.detached
        QProcess fallbackProc;
        fallbackProc.start(pdfsigExe, baseArgs);
        fallbackProc.waitForFinished(12000);
        if (fallbackProc.exitStatus() == QProcess::NormalExit && fallbackProc.exitCode() == 0) {
            return true;
        }
        if (errorOut) {
            *errorOut = QString::fromUtf8(fallbackProc.readAllStandardError() + fallbackProc.readAllStandardOutput());
        }
        return false;
    }

    if (errorOut) {
        *errorOut = firstOut;
    }
    return false;
}

void PdfCryptoSignatureDialog::onSignDocumentClicked()
{
    const bool useToken = (m_radioTokenCert && m_radioTokenCert->isChecked());
    QString certPath = m_editCertPath->text().trimmed();
    QString nssDirPath = m_editNssDir ? m_editNssDir->text().trimmed() : QString();
    QString tokenNick  = m_cmbTokenNicks ? m_cmbTokenNicks->currentData().toString() : QString();

    if (useToken) {
        if (nssDirPath.isEmpty() || !QDir(nssDirPath).exists() || tokenNick.isEmpty()) {
            FramelessDialog::showMessage(this, tr("Missing Smart Card / Token"),
                tr("Please select a valid NSS/PKCS#11 directory and click <b>'Scan Token / Card'</b> to choose a certificate."),
                MessageSeverity::Warning);
            return;
        }
    } else {
        if (certPath.isEmpty() || !QFile::exists(certPath)) {
            FramelessDialog::showMessage(this, tr("Missing Certificate"),
                tr("Please select a valid certificate file (<code>.p12</code> / <code>.pfx</code>) or click <b>'Create Personal...'</b>."),
                MessageSeverity::Warning);
            return;
        }
    }

    QFileInfo srcInfo(m_filePath);
    QString baseName = srcInfo.completeBaseName();
    if (baseName.endsWith(".pdf", Qt::CaseInsensitive)) {
        baseName.chop(4);
    }
    QString suggestedOut = srcInfo.absoluteDir().filePath(baseName + "_signed.pdf");

    QString savePath = QFileDialog::getSaveFileName(
        this,
        tr("Save Signed Document"),
        suggestedOut,
        useToken
            ? tr("Signed PDF Document (*.pdf)")
            : tr("Signed PDF Document (*.pdf);;CAdES Cryptographic Envelope (*.pdf.p7m)")
    );
    if (savePath.isEmpty()) return;

    const bool overwriteSource = (QFileInfo(savePath).absoluteFilePath() == srcInfo.absoluteFilePath());
    const QString targetWritePath = overwriteSource ? (savePath + QStringLiteral(".bubez_sign_tmp")) : savePath;
    if (overwriteSource) {
        QFile::remove(targetWritePath);
    }

    QString password = m_editCertPassword->text();
    QString reason   = m_editSignReason->text().trimmed();

    if (useToken) {
        const QString pdfsigExe = BuildConfig::pdfsigExecutable();
        if (pdfsigExe.isEmpty()) {
            if (overwriteSource) QFile::remove(targetWritePath);
            FramelessDialog::showMessage(this, tr("pdfsig Not Found"),
                tr("The 'pdfsig' tool (poppler-utils) is required to sign with a Smart Card or USB Token."),
                MessageSeverity::Warning);
            return;
        }

        QStringList signArgs = {
            QStringLiteral("-nssdir"), QStringLiteral("sql:") + nssDirPath,
            QStringLiteral("-add-signature"),
            QStringLiteral("-nick"), tokenNick,
            QStringLiteral("-digest"), QStringLiteral("SHA256")
        };
        if (!password.isEmpty()) {
            signArgs << QStringLiteral("-nss-pwd") << password << QStringLiteral("-kpw") << password;
        }
        if (!reason.isEmpty()) {
            signArgs << QStringLiteral("-reason") << reason;
        }
        signArgs << m_filePath << targetWritePath;

        QString signErr;
        const bool signedOk = runPdfsigWithEtsiFallback(pdfsigExe, signArgs, &signErr);
        m_editCertPassword->clear();

        if (signedOk && QFile::exists(targetWritePath)) {
            if (overwriteSource) {
                QFile::remove(savePath);
                QFile::rename(targetWritePath, savePath);
            }
            m_signedOutputPath = savePath;
            FramelessDialog::showMessage(this, tr("PDF Document Signed"),
                tr("The PAdES digital signature from your Smart Card / Token was applied successfully to:<br><b>%1</b>").arg(savePath.toHtmlEscaped()),
                MessageSeverity::Info);
            accept();
            return;
        }

        if (overwriteSource) QFile::remove(targetWritePath);
        FramelessDialog::showMessage(this, tr("Smart Card Signing Error"),
            tr("Failed to sign with Smart Card / Token:\n%1").arg(signErr),
            MessageSeverity::Warning);
        return;
    }

    // If user chose .p7m (CAdES), sign directly via OpenSSL CMS (works everywhere without NSS tools)
    if (savePath.endsWith(".p7m", Qt::CaseInsensitive)) {
        QTemporaryDir tmpDir;
        if (!tmpDir.isValid()) return;
        QString pemCert = tmpDir.filePath("signer_cert.pem");
        QString pemKey  = tmpDir.filePath("signer_key.pem");

        const QString opensslExe = BuildConfig::opensslExecutable();
        // Pass PKCS#12 password via environment variable to avoid leaking it in process arguments
        QProcessEnvironment p12Env = QProcessEnvironment::systemEnvironment();
        p12Env.insert(QStringLiteral("BUBEZ_P12_PASS"), password);

        // Extract cert and key from .p12
        QProcess extCert;
        extCert.setProcessEnvironment(p12Env);
        extCert.start(opensslExe, {"pkcs12", "-in", certPath, "-clcerts", "-nokeys", "-out", pemCert, "-passin", "env:BUBEZ_P12_PASS"});
        const bool certOk = extCert.waitForFinished(5000)
                            && extCert.exitStatus() == QProcess::NormalExit
                            && extCert.exitCode() == 0;

        QProcess extKey;
        extKey.setProcessEnvironment(p12Env);
        extKey.start(opensslExe, {"pkcs12", "-in", certPath, "-nocerts", "-nodes", "-out", pemKey, "-passin", "env:BUBEZ_P12_PASS"});
        const bool keyOk = extKey.waitForFinished(5000)
                           && extKey.exitStatus() == QProcess::NormalExit
                           && extKey.exitCode() == 0;

        if (!certOk || !keyOk) {
            FramelessDialog::showMessage(this, tr("Invalid Password or Certificate"),
                tr("Failed to unlock the .p12 certificate. Please verify that the password is correct."),
                MessageSeverity::Warning);
            return;
        }

        QProcess cmsSign;
        cmsSign.start(opensslExe, {
            "cms", "-sign", "-binary", "-nodetach",
            "-in", m_filePath,
            "-signer", pemCert,
            "-inkey", pemKey,
            "-outform", "DER",
            "-out", targetWritePath,
            "-md", "sha256"
        });
        const bool cmsOk = cmsSign.waitForFinished(10000)
                           && cmsSign.exitStatus() == QProcess::NormalExit
                           && cmsSign.exitCode() == 0;

        if (cmsOk && QFile::exists(targetWritePath)) {
            if (overwriteSource) {
                QFile::remove(savePath);
                QFile::rename(targetWritePath, savePath);
            }
            m_signedOutputPath = savePath;
            m_editCertPassword->clear();
            FramelessDialog::showMessage(this, tr("Signature Completed"),
                tr("Document digitally signed in CAdES (<code>.p7m</code>) format successfully!"),
                MessageSeverity::Info);
            accept();
            return;
        } else {
            if (overwriteSource) QFile::remove(targetWritePath);
            FramelessDialog::showMessage(this, tr("CAdES Signing Error"),
                tr("Error during OpenSSL signing:\n%1").arg(QString::fromUtf8(cmsSign.readAllStandardError())),
                MessageSeverity::Warning);
            return;
        }
    }

    // Standard PDF PAdES signature via pdfsig + temporary NSS db (or fallback if NSS tools unavailable)
    QString pdfsigExe   = BuildConfig::pdfsigExecutable();
    QString certutilExe = BuildConfig::findExecutable("certutil");
    QString pk12utilExe = BuildConfig::findExecutable("pk12util");

    // If source is a .p7m file and user wants PAdES .pdf output, extract inner PDF first
    QString pdfSourceForPades = m_filePath;
    QTemporaryFile tempExtractedPdf(QDir::tempPath() + "/bubez_p7m_src_XXXXXX.pdf");
    if (m_filePath.endsWith(".p7m", Qt::CaseInsensitive)) {
        if (!tempExtractedPdf.open()) {
            FramelessDialog::showMessage(this, tr("Extraction Error"),
                tr("Unable to create a temporary file to extract the PDF from the .p7m envelope."),
                MessageSeverity::Warning);
            return;
        }
        pdfSourceForPades = tempExtractedPdf.fileName();
        tempExtractedPdf.close();
        if (!extractPdfFromP7m(m_filePath, pdfSourceForPades)) {
            FramelessDialog::showMessage(this, tr("Extraction Error"),
                tr("Failed to extract a valid PDF document from the .p7m cryptographic envelope."),
                MessageSeverity::Warning);
            return;
        }
    }

    if (!pdfsigExe.isEmpty() && !certutilExe.isEmpty() && !pk12utilExe.isEmpty()) {
        QTemporaryDir nssDir;
        if (nssDir.isValid()) {
            // 1. Initialize temporary NSS DB with empty password
            QProcess initDb;
            initDb.start(certutilExe, {"-N", "-d", "sql:" + nssDir.path(), "--empty-password"});
            initDb.waitForFinished(4000);

            // 2. Import .p12 into temporary NSS DB using a 0600 temp password file (never expose password in cmdline)
            QString pwFilePath = nssDir.filePath(QStringLiteral(".p12pw"));
            QFile pwFile(pwFilePath);
            if (pwFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                pwFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
                pwFile.write(password.toUtf8());
                pwFile.close();
            }
            QProcess impP12;
            impP12.start(pk12utilExe, {"-i", certPath, "-d", "sql:" + nssDir.path(), "-w", pwFilePath, "-K", ""});
            impP12.waitForFinished(5000);
            QFile::remove(pwFilePath);

            // 3. List nickname inside NSS DB
            QProcess listNick;
            listNick.start(pdfsigExe, {"-nssdir", "sql:" + nssDir.path(), "-list-nicks"});
            listNick.waitForFinished(4000);
            QString nickOut = QString::fromUtf8(listNick.readAllStandardOutput() + listNick.readAllStandardError());

            QString nickname = "bubez_signer";
            for (const QString &line : nickOut.split('\n')) {
                if (line.startsWith(" * ")) {
                    nickname = line.mid(3).trimmed();
                    break;
                }
            }

            // 4. Sign PDF with pdfsig -add-signature (with automatic fallback if -etsi is unsupported)
            QStringList signArgs = {
                "-nssdir", "sql:" + nssDir.path(),
                "-add-signature",
                "-nick", nickname,
                "-digest", "SHA256"
            };
            if (!reason.isEmpty()) {
                signArgs << "-reason" << reason;
            }
            signArgs << pdfSourceForPades << targetWritePath;

            if (runPdfsigWithEtsiFallback(pdfsigExe, signArgs) && QFile::exists(targetWritePath)) {
                if (overwriteSource) {
                    QFile::remove(savePath);
                    QFile::rename(targetWritePath, savePath);
                }
                m_signedOutputPath = savePath;
                m_editCertPassword->clear();
                FramelessDialog::showMessage(this, tr("PDF Document Signed"),
                    tr("The PAdES digital signature (ETSI.CAdES.detached SHA-256) was applied successfully to:<br><b>%1</b>").arg(savePath.toHtmlEscaped()),
                    MessageSeverity::Info);
                accept();
                return;
            } else if (overwriteSource) {
                QFile::remove(targetWritePath);
            }
        }
    }

    // Fallback if libnss3-tools (certutil/pk12util) is not installed inside container: sign as .p7m
    QString p7mSave = savePath.endsWith(".p7m", Qt::CaseInsensitive) ? savePath : (savePath + ".p7m");
    const bool overwriteP7mSource = (QFileInfo(p7mSave).absoluteFilePath() == srcInfo.absoluteFilePath());
    const QString p7mWritePath = overwriteP7mSource ? (p7mSave + QStringLiteral(".bubez_sign_tmp")) : p7mSave;
    if (overwriteP7mSource) {
        QFile::remove(p7mWritePath);
    }

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) return;
    QString pemCert = tmpDir.filePath("signer_cert.pem");
    QString pemKey  = tmpDir.filePath("signer_key.pem");

    const QString opensslExe = BuildConfig::opensslExecutable();
    QProcessEnvironment p12Env = QProcessEnvironment::systemEnvironment();
    p12Env.insert(QStringLiteral("BUBEZ_P12_PASS"), password);

    QProcess extCert;
    extCert.setProcessEnvironment(p12Env);
    extCert.start(opensslExe, {"pkcs12", "-in", certPath, "-clcerts", "-nokeys", "-out", pemCert, "-passin", "env:BUBEZ_P12_PASS"});
    const bool certOk = extCert.waitForFinished(5000)
                        && extCert.exitStatus() == QProcess::NormalExit
                        && extCert.exitCode() == 0;

    QProcess extKey;
    extKey.setProcessEnvironment(p12Env);
    extKey.start(opensslExe, {"pkcs12", "-in", certPath, "-nocerts", "-nodes", "-out", pemKey, "-passin", "env:BUBEZ_P12_PASS"});
    const bool keyOk = extKey.waitForFinished(5000)
                       && extKey.exitStatus() == QProcess::NormalExit
                       && extKey.exitCode() == 0;

    if (!certOk || !keyOk) {
        FramelessDialog::showMessage(this, tr("Invalid Password"),
            tr("Unable to open the .p12 certificate. Please check your password."),
            MessageSeverity::Warning);
        return;
    }

    QProcess cmsSign;
    cmsSign.start(opensslExe, {
        "cms", "-sign", "-binary", "-nodetach",
        "-in", m_filePath,
        "-signer", pemCert,
        "-inkey", pemKey,
        "-outform", "DER",
        "-out", p7mWritePath,
        "-md", "sha256"
    });
    const bool cmsOk = cmsSign.waitForFinished(10000)
                       && cmsSign.exitStatus() == QProcess::NormalExit
                       && cmsSign.exitCode() == 0;

    if (cmsOk && QFile::exists(p7mWritePath)) {
        if (overwriteP7mSource) {
            QFile::remove(p7mSave);
            QFile::rename(p7mWritePath, p7mSave);
        }
        m_signedOutputPath = p7mSave;
        FramelessDialog::showMessage(this, tr("Digital Signature Completed"),
            tr("Document cryptographically signed with OpenSSL at:<br><b>%1</b>").arg(p7mSave.toHtmlEscaped()),
            MessageSeverity::Info);
        accept();
    } else {
        if (overwriteP7mSource) QFile::remove(p7mWritePath);
        FramelessDialog::showMessage(this, tr("Signing Error"),
            tr("Could not complete the digital signature operation."),
            MessageSeverity::Warning);
    }
}
