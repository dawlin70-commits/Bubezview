/**
 * @file share_dialog.h
 * @brief Unified tabbed sharing dialog for local apps, email, and LAN Wi-Fi QR transfer.
 */

#pragma once

#include "frameless_dialog.h"
#include <QButtonGroup>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QString>
#include <QVBoxLayout>
#include <functional>

class QTcpServer;

/**
 * @class ShareDialog
 * @brief Compact 3-tab sharing sheet for local transfer apps, email delivery, and LAN QR downloads.
 *
 * Organizes sharing workflows into three focused tabs (Devices, Email, Wi-Fi QR) with a
 * persistent file header and one-click Copy Path button. The embedded HTTP server for QR
 * transfers starts lazily only when the user opens the Wi-Fi QR tab.
 */
class ShareDialog : public FramelessDialog {
    Q_OBJECT

public:
    /**
     * @brief Constructs the unified ShareDialog.
     * @param filePath Absolute path of the file or folder to be shared.
     * @param parent Optional parent widget.
     * @param imageProvider Optional callback returning a QImage for inline email paste or page-as-image sharing.
     * @param isPagedDocument True when the source is a multi-page document (PDF/Office).
     */
    explicit ShareDialog(const QString &filePath,
                         QWidget *parent = nullptr,
                         std::function<QImage()> imageProvider = nullptr,
                         bool isPagedDocument = false);

    /**
     * @brief Destructor. Stops the embedded TCP server and closes active sockets.
     */
    ~ShareDialog() override;

private slots:
    /**
     * @brief Slot triggered when the user clicks the LocalSend action button.
     */
    void onSendViaLocalSend();

    /**
     * @brief Handles incoming TCP connection on the temporary embedded HTTP server.
     */
    void onNewConnection();

private:
    /**
     * @brief Initializes UI widgets, segmented tabs, stacked pages, and active theme styling.
     */
    void setupUi();

    /**
     * @brief Lazily starts the embedded HTTP server and renders the QR code on first Wi-Fi QR tab open.
     */
    void ensureQrStarted();

    /**
     * @brief Starts the listening QTcpServer on an arbitrary available port.
     */
    void startHttpServer();

    /**
     * @brief Generates and renders the QR code image into m_qrLabel.
     */
    void generateQrCode();

    QString m_filePath;
    std::function<QImage()> m_imageProvider;
    bool m_isPagedDocument = false;
    bool m_qrInitialized = false;
    QTcpServer *m_tcpServer = nullptr;
    QString m_serverUrl;

    QStackedWidget *m_stack = nullptr;
    QButtonGroup *m_tabGroup = nullptr;
    QButtonGroup *m_emailModeGroup = nullptr;

    QLabel *m_qrLabel = nullptr;
    QLabel *m_infoLabel = nullptr;
    QLineEdit *m_urlEdit = nullptr;
    QPushButton *m_btnCopyPath = nullptr;
    QPushButton *m_btnLocalSend = nullptr;
    QPushButton *m_btnClose = nullptr;
};
