#include "share_dialog.h"
#include "share_manager.h"
#include "core/services/theme_manager.h"
#include "mini_qr_encoder.h"

#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QNetworkInterface>
#include <QPainter>
#include <QPointer>
#include <QStyle>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#ifdef HAVE_LIBQRENCODE
#include <qrencode.h>
#endif

namespace {

/**
 * @brief Formats a byte count into a concise human-readable string (e.g. "2.4 MB").
 * @param bytes File size in bytes.
 * @return Formatted file size label.
 */
QString formatFileSize(qint64 bytes)
{
    if (bytes < 0) return QString();
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    const double kb = static_cast<double>(bytes) / 1024.0;
    if (kb < 1024.0) return QStringLiteral("%1 KB").arg(kb, 0, 'f', 1);
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return QStringLiteral("%1 MB").arg(mb, 0, 'f', 1);
    const double gb = mb / 1024.0;
    return QStringLiteral("%1 GB").arg(gb, 0, 'f', 2);
}

} // namespace

ShareDialog::ShareDialog(const QString &filePath,
                         QWidget *parent,
                         std::function<QImage()> imageProvider,
                         bool isPagedDocument)
    : FramelessDialog(parent)
    , m_filePath(filePath)
    , m_imageProvider(std::move(imageProvider))
    , m_isPagedDocument(isPagedDocument)
{
    setWindowTitle(tr("Share"));
    setMinimumWidth(460);
    setModal(true);

    setupUi();
    adjustSize();
}

ShareDialog::~ShareDialog()
{
    if (m_tcpServer) {
        m_tcpServer->close();
        delete m_tcpServer;
        m_tcpServer = nullptr;
    }
}

void ShareDialog::ensureQrStarted()
{
    if (m_qrInitialized) {
        return;
    }
    m_qrInitialized = true;
    startHttpServer();
    generateQrCode();
}

void ShareDialog::startHttpServer()
{
    const QFileInfo fi(m_filePath);
    if (m_filePath.isEmpty() || !fi.exists() || fi.isDir()) {
        return;
    }

    // Detect LAN IPv4 address (skip virtual/container bridges like docker0, br-*, veth*, virbr*)
    QString localIp = QStringLiteral("127.0.0.1");
    const QList<QNetworkInterface> ifaces = QNetworkInterface::allInterfaces();
    for (const QNetworkInterface &iface : ifaces) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) ||
            !flags.testFlag(QNetworkInterface::IsRunning) ||
            flags.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        const QString ifName = iface.name().toLower();
        if (ifName.startsWith(QLatin1String("docker")) ||
            ifName.startsWith(QLatin1String("br-")) ||
            ifName.startsWith(QLatin1String("veth")) ||
            ifName.startsWith(QLatin1String("virbr")) ||
            ifName.startsWith(QLatin1String("tun")) ||
            ifName.startsWith(QLatin1String("tap"))) {
            continue;
        }

        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            const QHostAddress addr = entry.ip();
            if (addr.protocol() != QAbstractSocket::IPv4Protocol || addr.isLoopback()) {
                continue;
            }
            const quint32 ipv4 = addr.toIPv4Address();
            const quint8 octet1 = static_cast<quint8>((ipv4 >> 24) & 0xFF);
            const quint8 octet2 = static_cast<quint8>((ipv4 >> 16) & 0xFF);
            const bool isPrivateLan =
                (octet1 == 192 && octet2 == 168) ||
                (octet1 == 10) ||
                (octet1 == 172 && octet2 >= 16 && octet2 <= 31);

            if (isPrivateLan) {
                localIp = addr.toString();
                break;
            } else if (localIp == QLatin1String("127.0.0.1")) {
                localIp = addr.toString();
            }
        }
        if (localIp != QLatin1String("127.0.0.1")) {
            break;
        }
    }

    m_tcpServer = new QTcpServer(this);
    quint16 port = 8080;
    if (!m_tcpServer->listen(QHostAddress::AnyIPv4, port)) {
        // Fallback to any random open port
        if (!m_tcpServer->listen(QHostAddress::AnyIPv4, 0)) {
            m_serverUrl = QStringLiteral("file://") + fi.absoluteFilePath();
            return;
        }
    }
    port = m_tcpServer->serverPort();

    connect(m_tcpServer, &QTcpServer::newConnection, this, &ShareDialog::onNewConnection);

    m_serverUrl = QStringLiteral("http://%1:%2/%3")
        .arg(localIp)
        .arg(port)
        .arg(QString::fromUtf8(QUrl::toPercentEncoding(fi.fileName())));
}

void ShareDialog::onNewConnection()
{
    if (!m_tcpServer) return;

    while (m_tcpServer->hasPendingConnections()) {
        QTcpSocket *socket = m_tcpServer->nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
            const QByteArray req = socket->readAll();
            // Avoid handling duplicate readyRead events once a response is already streaming
            if (socket->property("bubez_handled").toBool()) {
                return;
            }
            socket->setProperty("bubez_handled", true);

            const bool isGet = req.startsWith("GET ");
            const bool isHead = req.startsWith("HEAD ");
            if (!isGet && !isHead) {
                socket->write("HTTP/1.1 405 Method Not Allowed\r\nConnection: close\r\n\r\n");
                socket->disconnectFromHost();
                return;
            }

            // Reject browser favicon requests without reading the shared file
            if (req.startsWith("GET /favicon.ico") || req.startsWith("HEAD /favicon.ico")) {
                socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
                socket->disconnectFromHost();
                return;
            }

            auto *file = new QFile(m_filePath, socket);
            if (!file->open(QIODevice::ReadOnly)) {
                delete file;
                socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\nFile not found");
                socket->disconnectFromHost();
                return;
            }

            const QFileInfo fi(m_filePath);
            QByteArray header;
            header.append("HTTP/1.1 200 OK\r\n");
            header.append("Content-Type: application/octet-stream\r\n");
            header.append("Content-Disposition: attachment; filename=\"" + fi.fileName().toUtf8() + "\"\r\n");
            header.append("Content-Length: " + QByteArray::number(file->size()) + "\r\n");
            header.append("Connection: close\r\n\r\n");
            socket->write(header);

            if (isHead || file->size() == 0) {
                file->close();
                socket->disconnectFromHost();
                return;
            }

            // Stream the file in 64 KB chunks so large videos/archives never spike RAM
            constexpr qint64 kChunkSize = 64 * 1024;
            auto pumpNextChunk = [socket, file]() {
                if (!socket || !file || !file->isOpen()) return;
                while (socket->bytesToWrite() < kChunkSize * 4 && !file->atEnd()) {
                    const QByteArray chunk = file->read(kChunkSize);
                    if (chunk.isEmpty()) break;
                    socket->write(chunk);
                }
                if (file->atEnd()) {
                    file->close();
                    socket->disconnectFromHost();
                }
            };

            connect(socket, &QTcpSocket::bytesWritten, socket, [pumpNextChunk](qint64) {
                pumpNextChunk();
            });
            pumpNextChunk();
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }
}

void ShareDialog::setupUi()
{
    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#f1f5f9") : QStringLiteral("#0f172a");
    const QString mutedCol = isDark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    const QString urlCol = isDark ? QStringLiteral("#38bdf8") : QStringLiteral("#0369a1");
    const QString cardBg = isDark ? QStringLiteral("rgba(255, 255, 255, 0.04)") : QStringLiteral("rgba(15, 23, 42, 0.035)");
    const QString cardBorder = isDark ? QStringLiteral("rgba(255, 255, 255, 0.09)") : QStringLiteral("rgba(15, 23, 42, 0.10)");
    const QString pillTrackBg = isDark ? QStringLiteral("rgba(15, 20, 32, 0.72)") : QStringLiteral("rgba(15, 23, 42, 0.06)");
    const QString tileBg = isDark
        ? QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(42, 52, 74, 0.85), stop:1 rgba(28, 35, 52, 0.92))")
        : QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #f1f5f9)");
    const QString tileHoverBg = isDark
        ? QStringLiteral("rgba(56, 189, 248, 0.18)")
        : QStringLiteral("rgba(2, 132, 199, 0.10)");
    const QString borderCol = isDark ? QStringLiteral("rgba(255, 255, 255, 0.14)") : QStringLiteral("rgba(15, 23, 42, 0.16)");

    QVBoxLayout *mainLayout = contentLayout();
    mainLayout->setContentsMargins(2, 0, 2, 2);
    mainLayout->setSpacing(12);

    // Scoped container so child button styles never cascade onto FramelessDialog's titlebar close button
    auto *body = new QWidget(this);
    body->setObjectName(QStringLiteral("ShareBody"));
    body->setStyleSheet(QString(
        "QWidget#ShareBody QLabel { color: %1; background: transparent; }"
        "QWidget#ShareBody QFrame#ShareCard { background: %2; border: 1px solid %3; border-radius: 12px; }"
        "QWidget#ShareBody QFrame#PillTrack { background: %8; border: 1px solid %3; border-radius: 10px; }"
        "QWidget#ShareBody QPushButton#SegPill {"
        "   background: transparent; color: %7; border: none; border-radius: 7px;"
        "   padding: 7px 12px; font-size: 12px; font-weight: 600;"
        "}"
        "QWidget#ShareBody QPushButton#SegPill:hover { background: rgba(56, 189, 248, 0.12); color: %1; }"
        "QWidget#ShareBody QPushButton#SegPill:checked { background: #0284c7; color: #ffffff; }"
        "QWidget#ShareBody QPushButton#ShareTileBtn {"
        "   background: %4; color: %1; border: 1px solid %5; border-radius: 10px;"
        "   padding: 12px 16px; font-size: 13px; font-weight: 600; text-align: left;"
        "}"
        "QWidget#ShareBody QPushButton#ShareTileBtn:hover { background: %6; border-color: #38bdf8; }"
        "QWidget#ShareBody QPushButton#EmailBtn {"
        "   background: %4; color: %1; border: 1px solid %5; border-radius: 10px;"
        "   padding: 11px 14px; font-size: 12.5px; font-weight: 600;"
        "}"
        "QWidget#ShareBody QPushButton#EmailBtn:hover { background: %6; border-color: #38bdf8; }"
        "QWidget#ShareBody QPushButton#EmailBtn[preferred=\"true\"] { border: 1.5px solid #38bdf8; }"
        "QWidget#ShareBody QPushButton#SecondaryBtn {"
        "   background: %4; color: %1; border: 1px solid %5; border-radius: 9px;"
        "   padding: 7px 14px; font-size: 12px; font-weight: 600;"
        "}"
        "QWidget#ShareBody QPushButton#SecondaryBtn:hover { border-color: #38bdf8; }"
        "QWidget#ShareBody QLineEdit#UrlEdit {"
        "   color: %9; background-color: rgba(56, 189, 248, 0.12);"
        "   border: 1px solid rgba(56, 189, 248, 0.34); border-radius: 8px;"
        "   padding: 6px 10px; font-size: 11.5px; font-weight: 600; font-family: monospace;"
        "}"
    ).arg(textCol, cardBg, cardBorder, tileBg, borderCol, tileHoverBg, mutedCol, pillTrackBg, urlCol));

    auto *bodyLay = new QVBoxLayout(body);
    bodyLay->setContentsMargins(0, 0, 0, 0);
    bodyLay->setSpacing(12);

    const QFileInfo fi(m_filePath);
    const bool isDir = fi.isDir();
    const bool isPdf = !isDir && (fi.suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0);

    // -------------------------------------------------------------------------
    // 1. Compact Persistent File Header + One-Click Copy Path
    // -------------------------------------------------------------------------
    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(2, 0, 2, 0);
    headerRow->setSpacing(12);

    auto *fileMetaLay = new QVBoxLayout();
    fileMetaLay->setContentsMargins(0, 0, 0, 0);
    fileMetaLay->setSpacing(2);

    const QString displayName = fi.fileName().isEmpty() ? m_filePath : fi.fileName();
    auto *lblFileName = new QLabel(displayName, body);
    lblFileName->setStyleSheet(QStringLiteral("font-size: 13.5px; font-weight: 700; color: %1;").arg(textCol));
    lblFileName->setToolTip(m_filePath);
    lblFileName->setWordWrap(false);
    lblFileName->setMaximumWidth(310);
    // Elide very long filenames cleanly while preserving full path in tooltip
    const QFontMetrics fm(lblFileName->font());
    lblFileName->setText(fm.elidedText(displayName, Qt::ElideMiddle, 295));
    fileMetaLay->addWidget(lblFileName);

    QString metaText;
    if (isDir) {
        metaText = tr("Folder");
    } else if (fi.exists()) {
        const QString ext = fi.suffix().toUpper();
        const QString sz = formatFileSize(fi.size());
        metaText = ext.isEmpty() ? sz : QStringLiteral("%1  •  %2").arg(ext, sz);
    } else {
        metaText = m_filePath;
    }
    auto *lblFileMeta = new QLabel(metaText, body);
    lblFileMeta->setStyleSheet(QStringLiteral("font-size: 11.5px; color: %1;").arg(mutedCol));
    fileMetaLay->addWidget(lblFileMeta);
    headerRow->addLayout(fileMetaLay, 1);

    m_btnCopyPath = new QPushButton(tr("📋 Copy Path"), body);
    m_btnCopyPath->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnCopyPath->setCursor(Qt::PointingHandCursor);
    m_btnCopyPath->setToolTip(m_filePath);
    connect(m_btnCopyPath, &QPushButton::clicked, this, [this]() {
        if (QClipboard *cb = QApplication::clipboard()) {
            cb->setText(m_filePath);
            m_btnCopyPath->setText(tr("✓ Copied!"));
            QTimer::singleShot(2000, this, [this]() {
                if (m_btnCopyPath) {
                    m_btnCopyPath->setText(tr("📋 Copy Path"));
                }
            });
        }
    });
    headerRow->addWidget(m_btnCopyPath, 0, Qt::AlignVCenter);
    bodyLay->addLayout(headerRow);

    // -------------------------------------------------------------------------
    // 2. Segmented Tab Bar (Devices | Email | Wi-Fi QR)
    // -------------------------------------------------------------------------
    auto *tabTrack = new QFrame(body);
    tabTrack->setObjectName(QStringLiteral("PillTrack"));
    auto *tabLay = new QHBoxLayout(tabTrack);
    tabLay->setContentsMargins(3, 3, 3, 3);
    tabLay->setSpacing(4);

    m_tabGroup = new QButtonGroup(this);
    m_tabGroup->setExclusive(true);

    auto makeTabBtn = [&](const QString &label, int id) -> QPushButton* {
        auto *btn = new QPushButton(label, tabTrack);
        btn->setObjectName(QStringLiteral("SegPill"));
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        m_tabGroup->addButton(btn, id);
        tabLay->addWidget(btn, 1);
        return btn;
    };

    QPushButton *btnTabDevices = makeTabBtn(tr("📱 Devices"), 0);
    QPushButton *btnTabEmail = makeTabBtn(tr("✉️ Email"), 1);
    QPushButton *btnTabQr = nullptr;
    if (!isDir) {
        btnTabQr = makeTabBtn(tr("📲 Wi-Fi QR"), 2);
    }
    bodyLay->addWidget(tabTrack);

    // -------------------------------------------------------------------------
    // 3. Stacked Tab Pages
    // -------------------------------------------------------------------------
    m_stack = new QStackedWidget(body);

    // === Page 0: Devices ===
    auto *pageDevices = new QFrame(m_stack);
    pageDevices->setObjectName(QStringLiteral("ShareCard"));
    auto *devicesOuterLay = new QVBoxLayout(pageDevices);
    devicesOuterLay->setContentsMargins(16, 16, 16, 16);
    devicesOuterLay->setSpacing(10);

    const bool hasKdeConnect =
        ShareManager::isAvailable({QStringLiteral("kdeconnect-handler"),
                                   QStringLiteral("kdeconnect-cli"),
                                   QStringLiteral("org.kde.kdeconnect")}) ||
        QFileInfo::exists(QStringLiteral("/usr/lib/kdeconnect-handler")) ||
        QFileInfo::exists(QStringLiteral("/usr/libexec/kdeconnect-handler"));
    const bool hasLocalSend = ShareManager::isAvailable({QStringLiteral("localsend_app"),
                                                         QStringLiteral("org.localsend.localsend_app"),
                                                         QStringLiteral("localsend")});
    const bool hasTelegram = ShareManager::isAvailable({QStringLiteral("telegram-desktop"),
                                                        QStringLiteral("org.telegram.desktop"),
                                                        QStringLiteral("Telegram")});
    const bool hasBluetooth = ShareManager::isAvailable({QStringLiteral("bluetooth-sendto"),
                                                         QStringLiteral("blueman-sendto")});

    QList<QPushButton*> deviceButtons;
    if (hasKdeConnect) {
        auto *btnKde = new QPushButton(tr("📱  KDE Connect"), pageDevices);
        connect(btnKde, &QPushButton::clicked, this, [this]() {
            ShareManager::shareKdeConnect(m_filePath, this);
        });
        deviceButtons.append(btnKde);
    }
    if (hasLocalSend) {
        m_btnLocalSend = new QPushButton(tr("🚀  LocalSend"), pageDevices);
        connect(m_btnLocalSend, &QPushButton::clicked, this, &ShareDialog::onSendViaLocalSend);
        deviceButtons.append(m_btnLocalSend);
    }
    if (hasTelegram) {
        auto *btnTg = new QPushButton(tr("✈️  Telegram"), pageDevices);
        connect(btnTg, &QPushButton::clicked, this, [this]() {
            ShareManager::shareTelegram(m_filePath, this);
        });
        deviceButtons.append(btnTg);
    }
    if (hasBluetooth) {
        auto *btnBt = new QPushButton(tr("🔵  Bluetooth"), pageDevices);
        connect(btnBt, &QPushButton::clicked, this, [this]() {
            ShareManager::shareBluetooth(m_filePath, this);
        });
        deviceButtons.append(btnBt);
    }

    if (deviceButtons.isEmpty()) {
        auto *lblEmpty = new QLabel(
            tr("No local transfer apps detected (KDE Connect, LocalSend, Telegram, Bluetooth)."),
            pageDevices);
        lblEmpty->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(mutedCol));
        lblEmpty->setWordWrap(true);
        lblEmpty->setAlignment(Qt::AlignCenter);
        devicesOuterLay->addStretch(1);
        devicesOuterLay->addWidget(lblEmpty);
        devicesOuterLay->addStretch(1);
    } else if (deviceButtons.size() <= 2) {
        devicesOuterLay->addStretch(1);
        for (QPushButton *btn : deviceButtons) {
            btn->setObjectName(QStringLiteral("ShareTileBtn"));
            btn->setCursor(Qt::PointingHandCursor);
            devicesOuterLay->addWidget(btn);
        }
        devicesOuterLay->addStretch(1);
    } else {
        auto *grid = new QGridLayout();
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(10);
        grid->setVerticalSpacing(10);
        for (int i = 0; i < deviceButtons.size(); ++i) {
            QPushButton *btn = deviceButtons.at(i);
            btn->setObjectName(QStringLiteral("ShareTileBtn"));
            btn->setCursor(Qt::PointingHandCursor);
            grid->addWidget(btn, i / 2, i % 2);
        }
        devicesOuterLay->addStretch(1);
        devicesOuterLay->addLayout(grid);
        devicesOuterLay->addStretch(1);
    }
    m_stack->addWidget(pageDevices);

    // === Page 1: Email ===
    auto *pageEmail = new QFrame(m_stack);
    pageEmail->setObjectName(QStringLiteral("ShareCard"));
    auto *emailOuterLay = new QVBoxLayout(pageEmail);
    emailOuterLay->setContentsMargins(16, 14, 16, 16);
    emailOuterLay->setSpacing(12);

    const bool hasPageAsImage = (!isDir && m_isPagedDocument && m_imageProvider);
    if (isPdf || hasPageAsImage) {
        auto *modeTrack = new QFrame(pageEmail);
        modeTrack->setObjectName(QStringLiteral("PillTrack"));
        auto *modeLay = new QHBoxLayout(modeTrack);
        modeLay->setContentsMargins(3, 3, 3, 3);
        modeLay->setSpacing(4);

        m_emailModeGroup = new QButtonGroup(this);
        m_emailModeGroup->setExclusive(true);

        auto addModePill = [&](const QString &label, int id, const QString &tip) -> QPushButton* {
            auto *btn = new QPushButton(label, modeTrack);
            btn->setObjectName(QStringLiteral("SegPill"));
            btn->setCheckable(true);
            btn->setCursor(Qt::PointingHandCursor);
            btn->setToolTip(tip);
            m_emailModeGroup->addButton(btn, id);
            modeLay->addWidget(btn, 1);
            return btn;
        };

        QPushButton *btnOrig = addModePill(tr("📄 Original"), 0, tr("Attach the original file as-is"));
        btnOrig->setChecked(true);
        if (isPdf) {
            addModePill(tr("🗜️ Compress PDF"), 1, tr("Reduce PDF size (~150 DPI) before attaching"));
        }
        if (hasPageAsImage) {
            addModePill(tr("🖼️ Current Page"), 2, tr("Export and attach only the currently visible page as PNG"));
        }

        emailOuterLay->addWidget(modeTrack);
    }

    auto *emailGrid = new QGridLayout();
    emailGrid->setContentsMargins(0, 0, 0, 0);
    emailGrid->setHorizontalSpacing(10);
    emailGrid->setVerticalSpacing(10);

    const ShareManager::EmailProvider lastProv = ShareManager::lastEmailProvider();
    struct EmailChoice {
        QString label;
        ShareManager::EmailProvider provider;
    };
    const QList<EmailChoice> providers = {
        { tr("💻 System"),  ShareManager::EmailProvider::SystemDefault },
        { tr("🔴 Gmail"),   ShareManager::EmailProvider::Gmail },
        { tr("🔵 Outlook"), ShareManager::EmailProvider::Outlook },
        { tr("🟣 Yahoo"),   ShareManager::EmailProvider::Yahoo }
    };

    auto *emailBtns = new QList<QPushButton*>();
    for (int i = 0; i < providers.size(); ++i) {
        const EmailChoice &choice = providers.at(i);
        auto *btn = new QPushButton(choice.label, pageEmail);
        btn->setObjectName(QStringLiteral("EmailBtn"));
        btn->setCursor(Qt::PointingHandCursor);
        if (choice.provider == lastProv) {
            btn->setProperty("preferred", true);
            btn->setToolTip(tr("Last used email provider"));
        }
        emailBtns->append(btn);
        emailGrid->addWidget(btn, i / 2, i % 2);
    }

    for (int i = 0; i < providers.size(); ++i) {
        QPushButton *btn = emailBtns->at(i);
        const ShareManager::EmailProvider prov = providers.at(i).provider;
        connect(btn, &QPushButton::clicked, this, [this, prov, btn, emailBtns]() {
            ShareManager::setLastEmailProvider(prov);
            for (QPushButton *other : *emailBtns) {
                other->setProperty("preferred", other == btn);
                other->style()->unpolish(other);
                other->style()->polish(other);
            }
            const int modeId = m_emailModeGroup ? m_emailModeGroup->checkedId() : 0;
            const bool compressPdf = (modeId == 1);
            const bool asImageOnly = (modeId == 2);
            QImage img;
            if (m_imageProvider && (asImageOnly || !m_isPagedDocument)) {
                img = m_imageProvider();
            }
            ShareManager::shareEmail(m_filePath, this, prov, img, asImageOnly, compressPdf);
        });
    }
    // Ensure temporary button list is cleaned up with the page
    connect(pageEmail, &QObject::destroyed, [emailBtns]() { delete emailBtns; });

    emailOuterLay->addStretch(1);
    emailOuterLay->addLayout(emailGrid);
    emailOuterLay->addStretch(1);
    m_stack->addWidget(pageEmail);

    // === Page 2: Wi-Fi QR (files only) ===
    if (!isDir) {
        auto *pageQr = new QFrame(m_stack);
        pageQr->setObjectName(QStringLiteral("ShareCard"));
        auto *qrOuterLay = new QVBoxLayout(pageQr);
        qrOuterLay->setContentsMargins(16, 14, 16, 14);
        qrOuterLay->setSpacing(10);

        m_qrLabel = new QLabel(pageQr);
        m_qrLabel->setFixedSize(176, 176);
        m_qrLabel->setAlignment(Qt::AlignCenter);
        m_qrLabel->setStyleSheet(QStringLiteral(
            "background-color: #ffffff; border-radius: 12px; "
            "border: 1.5px solid rgba(56, 189, 248, 0.35); padding: 0px;"));
        qrOuterLay->addWidget(m_qrLabel, 0, Qt::AlignCenter);

        m_infoLabel = new QLabel(tr("Scan with your phone camera on the same Wi-Fi network to download directly."), pageQr);
        m_infoLabel->setStyleSheet(QStringLiteral("font-size: 11.5px; color: %1;").arg(mutedCol));
        m_infoLabel->setWordWrap(true);
        m_infoLabel->setAlignment(Qt::AlignCenter);
        qrOuterLay->addWidget(m_infoLabel);

        auto *urlRowLay = new QHBoxLayout();
        urlRowLay->setContentsMargins(0, 0, 0, 0);
        urlRowLay->setSpacing(8);

        m_urlEdit = new QLineEdit(pageQr);
        m_urlEdit->setObjectName(QStringLiteral("UrlEdit"));
        m_urlEdit->setReadOnly(true);
        urlRowLay->addWidget(m_urlEdit, 1);

        auto *btnCopyUrl = new QPushButton(tr("📋 Copy Link"), pageQr);
        btnCopyUrl->setObjectName(QStringLiteral("SecondaryBtn"));
        btnCopyUrl->setCursor(Qt::PointingHandCursor);
        QPointer<QPushButton> btnCopyUrlPtr(btnCopyUrl);
        connect(btnCopyUrl, &QPushButton::clicked, this, [this, btnCopyUrlPtr]() {
            if (QClipboard *cb = QApplication::clipboard()) {
                cb->setText(m_serverUrl);
                if (btnCopyUrlPtr) {
                    btnCopyUrlPtr->setText(tr("✓ Link Copied!"));
                    QTimer::singleShot(2000, this, [btnCopyUrlPtr]() {
                        if (btnCopyUrlPtr) {
                            btnCopyUrlPtr->setText(tr("📋 Copy Link"));
                        }
                    });
                }
            }
        });
        urlRowLay->addWidget(btnCopyUrl);

        qrOuterLay->addLayout(urlRowLay);
        m_stack->addWidget(pageQr);
    }

    bodyLay->addWidget(m_stack, 1);

    // Wire segmented tab switching with lazy HTTP server startup for Wi-Fi QR
    connect(m_tabGroup, &QButtonGroup::idClicked, this, [this](int id) {
        if (id >= 0 && id < m_stack->count()) {
            m_stack->setCurrentIndex(id);
            if (id == 2) {
                ensureQrStarted();
            }
        }
    });

    // Default to Devices tab when at least one local app is installed; otherwise Email
    if (!deviceButtons.isEmpty()) {
        btnTabDevices->setChecked(true);
        m_stack->setCurrentIndex(0);
    } else {
        btnTabEmail->setChecked(true);
        m_stack->setCurrentIndex(1);
    }
    Q_UNUSED(btnTabQr);

    // -------------------------------------------------------------------------
    // 4. Footer: Close
    // -------------------------------------------------------------------------
    auto *footerLay = new QHBoxLayout();
    footerLay->setContentsMargins(0, 2, 0, 0);
    footerLay->addStretch(1);

    m_btnClose = new QPushButton(tr("Close"), body);
    m_btnClose->setObjectName(QStringLiteral("SecondaryBtn"));
    m_btnClose->setCursor(Qt::PointingHandCursor);
    connect(m_btnClose, &QPushButton::clicked, this, &QDialog::accept);
    footerLay->addWidget(m_btnClose);

    bodyLay->addLayout(footerLay);
    mainLayout->addWidget(body);
}

void ShareDialog::generateQrCode()
{
    if (!m_qrLabel) {
        return;
    }

    if (m_serverUrl.isEmpty()) {
        if (!m_filePath.isEmpty()) {
            m_serverUrl = QStringLiteral("file://") + QFileInfo(m_filePath).absoluteFilePath();
        } else {
            m_qrLabel->setText(tr("No path to share."));
            return;
        }
    }

    if (m_urlEdit) {
        m_urlEdit->setText(m_serverUrl);
        m_urlEdit->setToolTip(m_serverUrl);
        m_urlEdit->setCursorPosition(0);
    }

    constexpr int kTargetPx = 164;

#ifdef HAVE_LIBQRENCODE
    QRcode *qr = QRcode_encodeString(m_serverUrl.toUtf8().constData(), 0, QR_ECLEVEL_M, QR_MODE_8, 1);
    if (qr) {
        const int qrWidth = qr->width > 0 ? qr->width : 1;
        const int quiet = 4;
        const int totalModules = qrWidth + quiet * 2;
        const int scale = std::max(1, kTargetPx / totalModules);
        const int imgSize = totalModules * scale;

        QImage image(imgSize, imgSize, QImage::Format_RGB32);
        image.fill(Qt::white);

        QPainter painter(&image);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::black);

        for (int y = 0; y < qrWidth; ++y) {
            for (int x = 0; x < qrWidth; ++x) {
                if (qr->data[y * qrWidth + x] & 0x01) {
                    painter.drawRect((x + quiet) * scale, (y + quiet) * scale, scale, scale);
                }
            }
        }
        painter.end();
        QRcode_free(qr);

        m_qrLabel->setPixmap(QPixmap::fromImage(image).scaled(kTargetPx, kTargetPx, Qt::KeepAspectRatio, Qt::FastTransformation));
        return;
    }
#endif

    // Zero-dependency built-in ISO/IEC 18004 QR Code fallback (works even without libqrencode)
    const MiniQr::QrMatrix mat = MiniQr::encodeBytes(m_serverUrl.toUtf8());
    if (mat.isValid()) {
        const int quiet = 4;
        const int totalModules = mat.size + quiet * 2;
        const int scale = std::max(1, kTargetPx / totalModules);
        const int imgSize = totalModules * scale;

        QImage image(imgSize, imgSize, QImage::Format_RGB32);
        image.fill(Qt::white);

        QPainter painter(&image);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::black);

        for (int y = 0; y < mat.size; ++y) {
            for (int x = 0; x < mat.size; ++x) {
                if (mat.module(x, y)) {
                    painter.drawRect((x + quiet) * scale, (y + quiet) * scale, scale, scale);
                }
            }
        }
        painter.end();

        m_qrLabel->setPixmap(QPixmap::fromImage(image).scaled(kTargetPx, kTargetPx, Qt::KeepAspectRatio, Qt::FastTransformation));
        return;
    }

    m_qrLabel->setWordWrap(true);
    m_qrLabel->setText(tr("Unable to encode URL as QR Code."));
}

void ShareDialog::onSendViaLocalSend()
{
    ShareManager::shareLocalSend(m_filePath, this);
}
