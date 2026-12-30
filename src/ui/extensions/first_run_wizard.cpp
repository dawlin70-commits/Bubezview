/**
 * @file first_run_wizard.cpp
 * @brief Implementation of the guided FirstRunWizard dialog.
 */

#include "first_run_wizard.h"
#include "desktop_integrator.h"
#include "build_config.h"
#include "theme_manager.h"
#include "cpu_info.h"

#include <QSettings>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QGroupBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QPushButton>
#include <QLabel>
#include <QComboBox>
#include <QCheckBox>
#include <QStackedWidget>
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QTimer>
#include <QScreen>
#include <QGuiApplication>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QListView>
#include <QEvent>
#include <QMouseEvent>
#include <QSignalBlocker>

#ifndef BUBEZ_OPT_LEVEL
#define BUBEZ_OPT_LEVEL "O2"
#endif

namespace {

/**
 * @class UnsupportedSystemGuideDialog
 * @brief Guided setup dialog providing instructions for configuring global shortcuts on unsupported desktops.
 */
class UnsupportedSystemGuideDialog : public FramelessDialog {
public:
    explicit UnsupportedSystemGuideDialog(QWidget *parent = nullptr)
        : FramelessDialog(parent)
    {
        setDialogTitle(FirstRunWizard::tr("Desktop Shortcut Guide"));
        resize(520, 360);
        setModal(true);

        auto *layout = contentLayout();
        layout->setSpacing(12);
        layout->setContentsMargins(16, 14, 16, 14);

        auto *lblHeader = new QLabel(FirstRunWizard::tr("<h3>📋 System Shortcut Configuration</h3>"), this);
        layout->addWidget(lblHeader);

        auto *lblDesc = new QLabel(
            FirstRunWizard::tr("On desktop environments or window managers without native Spacebar file manager support (e.g. XFCE, i3, Sway), "
                               "you can assign a global shortcut (such as <b>Ctrl+Space</b>) to launch BubezView with the command below."),
            this
        );
        lblDesc->setWordWrap(true);
        layout->addWidget(lblDesc);

        auto *grpCmd = new QGroupBox(FirstRunWizard::tr("Command to bind"), this);
        auto *cmdLayout = new QHBoxLayout(grpCmd);
        cmdLayout->setContentsMargins(10, 8, 10, 8);
        cmdLayout->setSpacing(8);

        QString cmdText = QCoreApplication::applicationFilePath();
        if (cmdText.isEmpty()) {
            cmdText = QStringLiteral("bubezview");
        }

        auto *editCmd = new QLineEdit(cmdText, grpCmd);
        editCmd->setReadOnly(true);
        editCmd->setStyleSheet(QStringLiteral("font-family: monospace; font-size: 11px; padding: 4px;"));
        cmdLayout->addWidget(editCmd, 1);

        auto *btnCopy = new QPushButton(FirstRunWizard::tr("📋 Copy"), grpCmd);
        btnCopy->setCursor(Qt::PointingHandCursor);
        connect(btnCopy, &QPushButton::clicked, this, [btnCopy, cmdText]() {
            if (QClipboard *cb = QGuiApplication::clipboard()) {
                cb->setText(cmdText);
            }
            btnCopy->setText(FirstRunWizard::tr("✅ Copied!"));
            QTimer::singleShot(1500, btnCopy, [btnCopy]() {
                btnCopy->setText(FirstRunWizard::tr("📋 Copy"));
            });
        });
        cmdLayout->addWidget(btnCopy);
        layout->addWidget(grpCmd);

        auto *lblHint = new QLabel(
            FirstRunWizard::tr("1. Open your desktop environment's <b>Keyboard Settings</b>.<br>"
                               "2. Add a custom shortcut bound to the command copied above.<br>"
                               "3. Press your chosen shortcut (e.g. <b>Ctrl+Space</b>) to preview files."),
            this
        );
        lblHint->setTextFormat(Qt::RichText);
        layout->addWidget(lblHint);

        auto *btnRow = new QHBoxLayout();
        btnRow->addStretch();
        auto *btnClose = new QPushButton(FirstRunWizard::tr("Close"), this);
        btnClose->setCursor(Qt::PointingHandCursor);
        connect(btnClose, &QPushButton::clicked, this, &QDialog::accept);
        btnRow->addWidget(btnClose);
        layout->addLayout(btnRow);
    }
};

} // namespace

/**
 * @class TopBarPreviewWidget
 * @brief Compact interactive visual widget rendering the sleek BubezView top bar
 *        live for the 3 themes (Zinc Gray, Dark Slate, Modern Light).
 */
class TopBarPreviewWidget : public QWidget {
public:
    explicit TopBarPreviewWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(40);
        setTheme(QStringLiteral("zinc_gray"));
    }

    void setTheme(const QString &themeCode)
    {
        if (themeCode == QLatin1String("dark_slate")) {
            m_barBgTop = QColor("#1e2538");
            m_barBgBottom = QColor("#131825");
            m_barBorder = QColor(56, 189, 248, 80);
            m_textColor = QColor("#f1f5f9");
            m_btnBg = QColor(255, 255, 255, 20);
            m_btnBorder = QColor(255, 255, 255, 35);
        } else if (themeCode == QLatin1String("modern_light")) {
            m_barBgTop = QColor("#ffffff");
            m_barBgBottom = QColor("#e2e6ec");
            m_barBorder = QColor(0, 0, 0, 40);
            m_textColor = QColor("#1e293b");
            m_btnBg = QColor(0, 0, 0, 16);
            m_btnBorder = QColor(0, 0, 0, 32);
        } else { // ZincGray default
            m_barBgTop = QColor("#44454b");
            m_barBgBottom = QColor("#2e2f33");
            m_barBorder = QColor(255, 255, 255, 45);
            m_textColor = QColor("#f3f4f6");
            m_btnBg = QColor(255, 255, 255, 24);
            m_btnBorder = QColor(255, 255, 255, 45);
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRect r = rect();
        const int radius = 9;

        // Top Bar (Header)
        QRect barRect = r.adjusted(1, 1, -1, -1);
        QLinearGradient barGrad(barRect.topLeft(), barRect.bottomLeft());
        barGrad.setColorAt(0.0, m_barBgTop);
        barGrad.setColorAt(1.0, m_barBgBottom);

        QPainterPath barPath;
        barPath.addRoundedRect(barRect, radius, radius);
        p.fillPath(barPath, barGrad);
        p.setPen(QPen(m_barBorder, 1.0));
        p.drawPath(barPath);

        // Traffic lights (macOS dots on left)
        int dotY = barRect.center().y();
        int dotX = barRect.left() + 14;
        const int dotSize = 10;
        const int dotSpacing = 6;

        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#ef4444"));
        p.drawEllipse(dotX, dotY - dotSize / 2, dotSize, dotSize);
        dotX += dotSize + dotSpacing;

        p.setBrush(QColor("#f59e0b"));
        p.drawEllipse(dotX, dotY - dotSize / 2, dotSize, dotSize);
        dotX += dotSize + dotSpacing;

        p.setBrush(QColor("#10b981"));
        p.drawEllipse(dotX, dotY - dotSize / 2, dotSize, dotSize);

        // Center Title & Document Icon
        QFont titleFont = font();
        titleFont.setPixelSize(11);
        titleFont.setBold(true);
        p.setFont(titleFont);
        p.setPen(m_textColor);

        const QString titleText = FirstRunWizard::tr("📄 document_preview.pdf  [1/1]");
        QRect textRect(barRect.left() + 70, barRect.top(), barRect.width() - 230, barRect.height());
        p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, titleText);

        // Action Buttons Mockup on Right
        int btnW = 66;
        int btnH = 22;
        int btnY = barRect.center().y() - btnH / 2;
        int rightX = barRect.right() - 10;

        auto drawPillBtn = [&](const QString &label, bool primary) {
            rightX -= btnW;
            QRect btnR(rightX, btnY, btnW, btnH);
            QColor bg = primary ? QColor("#0284c7") : m_btnBg;
            QColor border = primary ? QColor("#0369a1") : m_btnBorder;
            QColor txt = primary ? Qt::white : m_textColor;

            p.setBrush(bg);
            p.setPen(QPen(border, 1.0));
            p.drawRoundedRect(btnR, 5, 5);

            QFont btnFont = font();
            btnFont.setPixelSize(10);
            btnFont.setBold(primary);
            p.setFont(btnFont);
            p.setPen(txt);
            p.drawText(btnR, Qt::AlignCenter, label);
            rightX -= 6;
        };

        drawPillBtn(FirstRunWizard::tr("Edit"), true);
        drawPillBtn(FirstRunWizard::tr("Share"), false);
    }

private:
    QColor m_barBgTop;
    QColor m_barBgBottom;
    QColor m_barBorder;
    QColor m_textColor;
    QColor m_btnBg;
    QColor m_btnBorder;
};

FirstRunWizard::FirstRunWizard(QWidget *parent)
    : FramelessDialog(parent)
{
    // Capture initial theme and desktop integration state so reject() can roll back cleanly
    m_initialPreset = ThemeManager::currentPreset();
    const DesktopIntegrator::DesktopEnv initDe = DesktopIntegrator::currentDesktop();
    if (initDe == DesktopIntegrator::DesktopEnv::KDE) {
        m_initialDesktopIntegration = DesktopIntegrator::isDolphinEnabled();
    } else if (initDe == DesktopIntegrator::DesktopEnv::GNOME ||
               initDe == DesktopIntegrator::DesktopEnv::Cinnamon) {
        m_initialDesktopIntegration = DesktopIntegrator::isGnomeNemoEnabled();
    }

    setDialogTitle(tr("BubezView Setup Wizard"));
    setResizable(false);

    int targetW = 750;
    int targetH = 540;
    if (QScreen *screen = QGuiApplication::primaryScreen()) {
        const QRect avail = screen->availableGeometry();
        targetW = qMin(targetW, qMax(720, avail.width() - 40));
        targetH = qMin(targetH, qMax(510, avail.height() - 60));
    }
    setFixedSize(targetW, targetH);
    unsetCursor();
    while (QGuiApplication::overrideCursor()) {
        QGuiApplication::restoreOverrideCursor();
    }

    auto *mainLayout = contentLayout();
    mainLayout->setContentsMargins(12, 10, 12, 10);
    mainLayout->setSpacing(8);

    // 4 Sequential Pages
    m_pageStack = new QStackedWidget(this);
    m_pageStack->addWidget(createWelcomePage());      // Page_Welcome = 0
    m_pageStack->addWidget(createSpacebarPage());     // Page_Spacebar = 1
    m_pageStack->addWidget(createPerformancePage());  // Page_Performance = 2
    m_pageStack->addWidget(createSummaryPage());      // Page_Summary = 3
    mainLayout->addWidget(m_pageStack, 1);

    // Bottom Navigation Bar
    auto *bottomLayout = new QHBoxLayout();
    bottomLayout->setContentsMargins(4, 4, 4, 2);
    bottomLayout->setSpacing(10);

    m_btnCancel = new QPushButton(tr("Cancel"), this);
    m_btnCancel->setCursor(Qt::PointingHandCursor);
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);
    bottomLayout->addWidget(m_btnCancel);

    bottomLayout->addStretch();

    m_btnBack = new QPushButton(tr("< Back"), this);
    m_btnBack->setCursor(Qt::PointingHandCursor);
    m_btnBack->setVisible(false);
    connect(m_btnBack, &QPushButton::clicked, this, &FirstRunWizard::back);
    bottomLayout->addWidget(m_btnBack);

    m_btnNext = new QPushButton(tr("Next >"), this);
    m_btnNext->setCursor(Qt::PointingHandCursor);
    connect(m_btnNext, &QPushButton::clicked, this, &FirstRunWizard::next);
    bottomLayout->addWidget(m_btnNext);

    mainLayout->addLayout(bottomLayout);

    goToPage(Page_Welcome);
    updateThemeStyles();
}

void FirstRunWizard::next()
{
    const int cur = currentId();
    if (cur < Page_Summary) {
        goToPage(cur + 1);
    } else {
        accept();
    }
}

void FirstRunWizard::back()
{
    const int cur = currentId();
    if (cur > Page_Welcome) {
        goToPage(cur - 1);
    }
}

void FirstRunWizard::goToPage(int id)
{
    if (id < 0 || id >= m_pageStack->count()) return;
    m_pageStack->setCurrentIndex(id);

    if (m_btnBack) {
        m_btnBack->setVisible(id != Page_Welcome);
    }

    if (id == Page_Spacebar) {
        runSpacebarAutoTest();
    } else if (id == Page_Summary) {
        refreshSummaryPage();
    }

    if (m_btnNext) {
        if (id != Page_Summary) {
            m_btnNext->setText(tr("Next >"));
        }
        updateNextButtonStyle();
    }
}

int FirstRunWizard::currentId() const
{
    return m_pageStack ? m_pageStack->currentIndex() : 0;
}

QWidget *FirstRunWizard::createWelcomePage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setSpacing(14);
    layout->setContentsMargins(14, 12, 14, 12);

    // Header
    auto *headerBox = new QWidget(page);
    auto *headerLay = new QVBoxLayout(headerBox);
    headerLay->setContentsMargins(0, 0, 0, 0);
    headerLay->setSpacing(2);
    auto *lblTitle = new QLabel(tr("Welcome to BubezView"), headerBox);
    lblTitle->setStyleSheet("font-size: 16px; font-weight: 700; color: #38bdf8; background: transparent;");
    auto *lblSub = new QLabel(tr("Native viewer and instant file preview for Linux."), headerBox);
    lblSub->setStyleSheet("font-size: 11px; opacity: 0.85; background: transparent;");
    headerLay->addWidget(lblTitle);
    headerLay->addWidget(lblSub);
    layout->addWidget(headerBox);

    // Language Selector Card (Pre-selected with system language)
    auto *grpLang = new QGroupBox(tr("Interface Language"), page);
    auto *layLang = new QHBoxLayout(grpLang);
    layLang->setContentsMargins(14, 10, 14, 10);
    layLang->setSpacing(12);

    auto *lblLangPrompt = new QLabel(grpLang);
    lblLangPrompt->setStyleSheet("font-size: 11px; font-weight: 600;");
    layLang->addWidget(lblLangPrompt);

    m_comboLanguage = new QComboBox(grpLang);
    m_comboLanguage->setView(new QListView(m_comboLanguage));
    m_comboLanguage->setCursor(Qt::PointingHandCursor);
    m_comboLanguage->addItem(QStringLiteral("Italiano"), QStringLiteral("it"));
    m_comboLanguage->addItem(QStringLiteral("English"), QStringLiteral("en"));
    m_comboLanguage->addItem(QStringLiteral("Français"), QStringLiteral("fr"));
    m_comboLanguage->addItem(QStringLiteral("Español"), QStringLiteral("es"));
    m_comboLanguage->addItem(QStringLiteral("Deutsch"), QStringLiteral("de"));

    // Detect system language; fallback to English ("en") if unsupported
    QString sysLocale = QLocale::system().name().toLower();
    QString defaultCode = QStringLiteral("en");
    bool matchedSystem = false;
    QString detectedLangName;
    if (sysLocale.startsWith(QLatin1String("it"))) { defaultCode = QStringLiteral("it"); matchedSystem = true; detectedLangName = QStringLiteral("Italiano"); }
    else if (sysLocale.startsWith(QLatin1String("fr"))) { defaultCode = QStringLiteral("fr"); matchedSystem = true; detectedLangName = QStringLiteral("Français"); }
    else if (sysLocale.startsWith(QLatin1String("es"))) { defaultCode = QStringLiteral("es"); matchedSystem = true; detectedLangName = QStringLiteral("Español"); }
    else if (sysLocale.startsWith(QLatin1String("de"))) { defaultCode = QStringLiteral("de"); matchedSystem = true; detectedLangName = QStringLiteral("Deutsch"); }
    else if (sysLocale.startsWith(QLatin1String("en"))) { defaultCode = QStringLiteral("en"); matchedSystem = true; detectedLangName = QStringLiteral("English"); }

    if (matchedSystem) {
        lblLangPrompt->setText(tr("Detected system language (%1):").arg(detectedLangName));
    } else {
        lblLangPrompt->setText(tr("Default language (English — unsupported system locale):"));
    }

    // Prefer previously saved language if re-running wizard from Settings; otherwise auto-detect
    QSettings savedSettings("Bubez", "BubezView");
    const QString savedLang = savedSettings.value("language").toString();
    const QString selectedLangCode = (!savedLang.isEmpty() && m_comboLanguage->findData(savedLang) >= 0)
        ? savedLang
        : defaultCode;

    int langIdx = m_comboLanguage->findData(selectedLangCode);
    if (langIdx >= 0) {
        m_comboLanguage->setCurrentIndex(langIdx);
    }
    layLang->addWidget(m_comboLanguage, 1);
    layout->addWidget(grpLang);

    // Live Theme Visual Preview Box & 3 Theme Cards
    auto *grpTheme = new QGroupBox(tr("Appearance && Theme"), page);
    auto *layTheme = new QVBoxLayout(grpTheme);
    layTheme->setContentsMargins(14, 12, 14, 12);
    layTheme->setSpacing(12);

    // Compact live preview mockup of the Bubez bar
    m_barPreview = new TopBarPreviewWidget(grpTheme);
    layTheme->addWidget(m_barPreview);

    // 3 Theme selection buttons
    auto *themeRow = new QHBoxLayout();
    themeRow->setSpacing(10);

    m_themeGroup = new QButtonGroup(this);
    m_themeGroup->setExclusive(true);

    auto makeThemeBtn = [grpTheme](const QString &title, const QString &sub) {
        auto *btn = new QPushButton(QString("%1\n%2").arg(title, sub), grpTheme);
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(46);
        return btn;
    };

    m_btnThemeZinc = makeThemeBtn(QStringLiteral("⬛ Zinc Gray"), tr("Dark studio (#1e1f22)"));
    m_btnThemeDarkSlate = makeThemeBtn(QStringLiteral("🟦 Dark Slate"), tr("Dark slate (#22262b)"));
    m_btnThemeModernLight = makeThemeBtn(QStringLiteral("⬜ Modern Light"), tr("Light titanium (#e2e5ea)"));

    m_themeGroup->addButton(m_btnThemeZinc, 0);
    m_themeGroup->addButton(m_btnThemeDarkSlate, 1);
    m_themeGroup->addButton(m_btnThemeModernLight, 2);

    themeRow->addWidget(m_btnThemeZinc, 1);
    themeRow->addWidget(m_btnThemeDarkSlate, 1);
    themeRow->addWidget(m_btnThemeModernLight, 1);
    layTheme->addLayout(themeRow);

    connect(m_btnThemeZinc, &QPushButton::clicked, this, [this]() { selectTheme("zinc_gray"); });
    connect(m_btnThemeDarkSlate, &QPushButton::clicked, this, [this]() { selectTheme("dark_slate"); });
    connect(m_btnThemeModernLight, &QPushButton::clicked, this, [this]() { selectTheme("modern_light"); });

    QString currentThemeCode = ThemeManager::presetToString(ThemeManager::currentPreset());
    if (currentThemeCode != QLatin1String("dark_slate") && currentThemeCode != QLatin1String("modern_light")) {
        currentThemeCode = QStringLiteral("zinc_gray");
    }
    selectTheme(currentThemeCode);

    layout->addWidget(grpTheme);
    layout->addStretch(1);

    return page;
}

void FirstRunWizard::styleThemeButton(QPushButton *btn, bool active)
{
    if (!btn) return;
    btn->setChecked(active);

    const ThemePreset activePreset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isLight = (activePreset == ThemePreset::ModernLight || activePreset == ThemePreset::BreezeLight);

    if (active) {
        if (btn == m_btnThemeModernLight) {
            btn->setStyleSheet(
                "QPushButton {"
                "  background-color: #ffffff;"
                "  border: 2px solid #0284c7;"
                "  border-radius: 8px;"
                "  padding: 6px 4px;"
                "  font-weight: 700;"
                "  font-size: 11px;"
                "  color: #0f172a;"
                "}"
            );
        } else if (btn == m_btnThemeDarkSlate) {
            btn->setStyleSheet(
                "QPushButton {"
                "  background-color: #1e2538;"
                "  border: 2px solid #38bdf8;"
                "  border-radius: 8px;"
                "  padding: 6px 4px;"
                "  font-weight: 700;"
                "  font-size: 11px;"
                "  color: #38bdf8;"
                "}"
            );
        } else {
            btn->setStyleSheet(
                "QPushButton {"
                "  background-color: #2e2f33;"
                "  border: 2px solid #0284c7;"
                "  border-radius: 8px;"
                "  padding: 6px 4px;"
                "  font-weight: 700;"
                "  font-size: 11px;"
                "  color: #38bdf8;"
                "}"
            );
        }
    } else {
        btn->setStyleSheet(
            QString(
                "QPushButton {"
                "  background-color: %1;"
                "  border: 1px solid %2;"
                "  border-radius: 8px;"
                "  padding: 6px 4px;"
                "  font-weight: 500;"
                "  font-size: 11px;"
                "  color: %3;"
                "}"
                "QPushButton:hover {"
                "  border: 1px solid %4;"
                "}"
            ).arg(
                isLight ? "#f8fafc" : "rgba(255, 255, 255, 0.07)",
                isLight ? "rgba(0, 0, 0, 0.16)" : "rgba(255, 255, 255, 0.18)",
                isLight ? "#1e293b" : "#f3f4f6",
                isLight ? "#0284c7" : "rgba(56, 189, 248, 0.65)"
            )
        );
    }
}

void FirstRunWizard::selectTheme(const QString &themeCode)
{
    ThemeManager::setPreset(ThemeManager::stringToPreset(themeCode));
    ThemeManager::applyTheme(qApp, qobject_cast<QMainWindow *>(parentWidget()));

    if (m_barPreview) {
        m_barPreview->setTheme(themeCode);
    }

    styleThemeButton(m_btnThemeZinc, themeCode == QLatin1String("zinc_gray"));
    styleThemeButton(m_btnThemeDarkSlate, themeCode == QLatin1String("dark_slate"));
    styleThemeButton(m_btnThemeModernLight, themeCode == QLatin1String("modern_light"));

    updateThemeStyles();
}

QWidget *FirstRunWizard::createSpacebarPage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setSpacing(12);
    layout->setContentsMargins(4, 2, 4, 4);

    // Header
    auto *headerBox = new QWidget(page);
    auto *headerLay = new QVBoxLayout(headerBox);
    headerLay->setContentsMargins(0, 0, 0, 0);
    headerLay->setSpacing(2);
    auto *lblTitle = new QLabel(tr("Desktop Integration & Spacebar"), headerBox);
    lblTitle->setStyleSheet("font-size: 16px; font-weight: 700; color: #38bdf8; background: transparent;");
    auto *lblSub = new QLabel(tr("Press the Spacebar on any file to open an instant preview."), headerBox);
    lblSub->setStyleSheet("font-size: 11px; opacity: 0.85; background: transparent;");
    headerLay->addWidget(lblTitle);
    headerLay->addWidget(lblSub);
    layout->addWidget(headerBox);

    // Automatic Test Card
    auto *grpTest = new QGroupBox(tr("Spacebar Integration Status"), page);
    auto *layTest = new QVBoxLayout(grpTest);
    layTest->setContentsMargins(14, 12, 14, 12);
    layTest->setSpacing(10);

    m_lblTestStatus = new QLabel(grpTest);
    m_lblTestStatus->setTextFormat(Qt::RichText);
    m_lblTestStatus->setWordWrap(true);
    layTest->addWidget(m_lblTestStatus);

    // Fallback explanation card (shown if test does not pass / unsupported desktop)
    m_cardFallback = new QWidget(grpTest);
    auto *layFallback = new QVBoxLayout(m_cardFallback);
    layFallback->setContentsMargins(12, 10, 12, 10);
    layFallback->setSpacing(8);
    m_cardFallback->setStyleSheet(
        "background-color: rgba(245, 158, 11, 0.08);"
        "border: 1px solid rgba(245, 158, 11, 0.35);"
        "border-radius: 8px;"
    );

    auto *lblFallTitle = new QLabel(
        tr("<b>System Shortcut Configuration:</b> Assign a global shortcut (e.g. <b>Ctrl + Space</b>) "
           "in your desktop keyboard settings to this command:"),
        m_cardFallback
    );
    lblFallTitle->setTextFormat(Qt::RichText);
    lblFallTitle->setWordWrap(true);
    lblFallTitle->setStyleSheet("border: none; background: transparent; font-size: 11px;");
    layFallback->addWidget(lblFallTitle);

    auto *cmdRow = new QHBoxLayout();
    cmdRow->setSpacing(8);
    QString cmdPath = QCoreApplication::applicationFilePath();
    if (cmdPath.isEmpty()) cmdPath = QStringLiteral("bubezview");

    auto *lblCmd = new QLabel(QString("<code style='color:#0284c7;'>%1</code>").arg(cmdPath), m_cardFallback);
    lblCmd->setTextFormat(Qt::RichText);
    lblCmd->setStyleSheet("border: none; background: transparent; font-size: 11px;");
    cmdRow->addWidget(lblCmd, 1);

    m_btnCopyCommand = new QPushButton(tr("📋 Copy command"), m_cardFallback);
    m_btnCopyCommand->setCursor(Qt::PointingHandCursor);
    m_btnCopyCommand->setStyleSheet("font-size: 11px; font-weight: 600; padding: 4px 10px;");
    connect(m_btnCopyCommand, &QPushButton::clicked, this, [this, cmdPath]() {
        if (QClipboard *cb = QGuiApplication::clipboard()) {
            cb->setText(cmdPath);
        }
        m_btnCopyCommand->setText(tr("✅ Copied!"));
        QTimer::singleShot(1500, this, [this]() {
            if (m_btnCopyCommand) m_btnCopyCommand->setText(tr("📋 Copy command"));
        });
    });
    cmdRow->addWidget(m_btnCopyCommand);

    m_btnGuide = new QPushButton(tr("Guide..."), m_cardFallback);
    m_btnGuide->setCursor(Qt::PointingHandCursor);
    m_btnGuide->setStyleSheet("font-size: 11px; font-weight: 600; padding: 4px 10px;");
    connect(m_btnGuide, &QPushButton::clicked, this, [this]() {
        UnsupportedSystemGuideDialog dlg(this);
        dlg.exec();
    });
    cmdRow->addWidget(m_btnGuide);

    layFallback->addLayout(cmdRow);
    layTest->addWidget(m_cardFallback);

    layout->addWidget(grpTest);

    // Desktop Integration Checkbox (Selected by default)
    auto *grpInteg = new QGroupBox(tr("Integration Options"), page);
    auto *layInteg = new QVBoxLayout(grpInteg);
    layInteg->setContentsMargins(14, 10, 14, 10);
    layInteg->setSpacing(6);

    m_chkDesktopIntegration = new QCheckBox(
        tr("Enable desktop integration (mouse context menu and file manager association)"),
        grpInteg
    );
    QSettings savedInteg("Bubez", "BubezView");
    m_chkDesktopIntegration->setChecked(savedInteg.value("integration/desktop", true).toBool());
    m_chkDesktopIntegration->setCursor(Qt::PointingHandCursor);
    m_chkDesktopIntegration->setStyleSheet("font-weight: 600; font-size: 11px;");
    layInteg->addWidget(m_chkDesktopIntegration);

    layout->addWidget(grpInteg);
    layout->addStretch(1);

    return page;
}

void FirstRunWizard::runSpacebarAutoTest()
{
    const DesktopIntegrator::DesktopEnv de = DesktopIntegrator::currentDesktop();
    const QString deName = DesktopIntegrator::desktopName();

    const bool isSupported = (de == DesktopIntegrator::DesktopEnv::KDE ||
                              de == DesktopIntegrator::DesktopEnv::GNOME ||
                              de == DesktopIntegrator::DesktopEnv::Cinnamon);

    if (isSupported) {
        // Automatically enable and test the file manager integration
        if (de == DesktopIntegrator::DesktopEnv::KDE) {
            if (!m_initialDesktopIntegration) m_spacebarTestModifiedSystem = true;
            DesktopIntegrator::enableDolphin("Space");
        } else {
            if (!m_initialDesktopIntegration) m_spacebarTestModifiedSystem = true;
            DesktopIntegrator::enableGnomeNemo();
        }

        bool verified = false;
        if (de == DesktopIntegrator::DesktopEnv::KDE) {
            verified = DesktopIntegrator::isDolphinEnabled();
        } else {
            verified = DesktopIntegrator::isGnomeNemoEnabled();
        }

        if (verified) {
            if (m_lblTestStatus) {
                m_lblTestStatus->setText(
                    tr("<div style='background-color: rgba(16, 185, 129, 0.12); border: 1px solid rgba(16, 185, 129, 0.40); border-radius: 8px; padding: 14px 16px;'>"
                       "<div style='color: #10b981; font-weight: 700; font-size: 13px; margin-bottom: 4px;'>"
                       "✅ Integration active and Spacebar bound successfully for %1"
                       "</div>"
                       "<div style='font-size: 11px; line-height: 1.5;'>"
                       "The binding was configured and verified automatically. Press the <b>Spacebar</b> on any file in your file manager to open an instant preview, and <b>Esc</b> to close it."
                       "</div>"
                       "</div>").arg(deName)
                );
            }
            if (m_cardFallback) {
                m_cardFallback->setVisible(false);
            }
        } else {
            if (m_lblTestStatus) {
                m_lblTestStatus->setText(
                    tr("<div style='background-color: rgba(245, 158, 11, 0.12); border: 1px solid rgba(245, 158, 11, 0.40); border-radius: 8px; padding: 14px 16px;'>"
                       "<div style='color: #f59e0b; font-weight: 700; font-size: 13px; margin-bottom: 4px;'>"
                       "⚠️ %1 environment: direct Spacebar binding unavailable"
                       "</div>"
                       "<div style='font-size: 11px; line-height: 1.5;'>"
                       "To enable quick preview, configure a global shortcut (e.g. <b>Ctrl+Space</b>) bound to the command below."
                       "</div>"
                       "</div>").arg(deName)
                );
            }
            if (m_cardFallback) {
                m_cardFallback->setVisible(true);
            }
        }
    } else {
        if (m_lblTestStatus) {
            m_lblTestStatus->setText(
                tr("<div style='background-color: rgba(245, 158, 11, 0.12); border: 1px solid rgba(245, 158, 11, 0.40); border-radius: 8px; padding: 14px 16px;'>"
                   "<div style='color: #f59e0b; font-weight: 700; font-size: 13px; margin-bottom: 4px;'>"
                   "⚠️ Detected environment: %1 (no native direct Spacebar support)"
                   "</div>"
                   "<div style='font-size: 11px; line-height: 1.5;'>"
                   "Your desktop environment requires a global system shortcut to launch the preview."
                   "</div>"
                   "</div>").arg(deName)
            );
        }
        if (m_cardFallback) {
            m_cardFallback->setVisible(true);
        }
    }
}

QWidget *FirstRunWizard::createPerformancePage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setSpacing(9);
    layout->setContentsMargins(4, 2, 4, 4);

    // Header
    auto *headerBox = new QWidget(page);
    auto *headerLay = new QVBoxLayout(headerBox);
    headerLay->setContentsMargins(0, 0, 0, 0);
    headerLay->setSpacing(2);
    auto *lblTitle = new QLabel(tr("Performance & Compilation"), headerBox);
    lblTitle->setStyleSheet("font-size: 16px; font-weight: 700; color: #38bdf8; background: transparent;");
    auto *lblSub = new QLabel(tr("Optimization level for your CPU and fast-restart standby time."), headerBox);
    lblSub->setStyleSheet("font-size: 11px; opacity: 0.85; background: transparent;");
    headerLay->addWidget(lblTitle);
    headerLay->addWidget(lblSub);
    layout->addWidget(headerBox);

    // CPU Info Badge
    QString cpuModel = CpuInfo::modelName();
    if (cpuModel.isEmpty()) cpuModel = tr("x86-64 Processor");
    QString tier = CpuInfo::microarchitectureTier().toUpper();

    auto *lblCpuPill = new QLabel(
        tr("⚡ <b>%1</b> (%2 threads)  •  ISA: <b>x86-64-%3</b>")
            .arg(cpuModel, QString::number(CpuInfo::logicalCores()), tier.isEmpty() ? QStringLiteral("v3") : tier),
        page
    );
    lblCpuPill->setTextFormat(Qt::RichText);
    lblCpuPill->setStyleSheet(
        "background-color: rgba(2, 132, 199, 0.08); border: 1px solid rgba(56, 189, 248, 0.35); "
        "border-radius: 8px; padding: 5px 12px; font-size: 11px;"
    );
    layout->addWidget(lblCpuPill);

    // Card 1: Build Strategy + Optimization Mode (Responsive -O2 / Maximum Power -O3)
    m_grpTier = new QGroupBox(tr("Build Strategy"), page);
    m_grpTier->installEventFilter(this);
    auto *layTier = new QVBoxLayout(m_grpTier);
    layTier->setContentsMargins(14, 10, 14, 10);
    layTier->setSpacing(7);

    auto *tierRow = new QHBoxLayout();
    tierRow->setSpacing(10);

    m_tierGroup = new QButtonGroup(this);
    m_tierGroup->setExclusive(true);

    // Determine hardware-recommended tier from CpuInfo (VM/Laptop/Desktop + core count + ISA)
    const QString recProfile = CpuInfo::recommendedProfile();
    if (recProfile == QLatin1String("standard")) {
        m_recommendedTier = 0;
    } else if (recProfile == QLatin1String("native")) {
        m_recommendedTier = 2;
    } else {
        m_recommendedTier = 1;
    }

    auto makeTierBtn = [this](const QString &title, const QString &sub, bool isRecommended) {
        const QString displayTitle = isRecommended ? (title + QStringLiteral(" ★")) : title;
        auto *btn = new QPushButton(QString("%1\n%2").arg(displayTitle, sub), m_grpTier);
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(42);
        return btn;
    };

    m_btnTierSystem = makeTierBtn(tr("System Packages"), tr("Requires sudo"), m_recommendedTier == 0);
    m_btnTierMissing = makeTierBtn(tr("Compile Missing"), tr("No password (Home)"), m_recommendedTier == 1);
    m_btnTierMax = makeTierBtn(tr("Maximum Performance"), tr("Fast PCs only"), m_recommendedTier == 2);

    m_tierGroup->addButton(m_btnTierSystem, 0);
    m_tierGroup->addButton(m_btnTierMissing, 1);
    m_tierGroup->addButton(m_btnTierMax, 2);

    tierRow->addWidget(m_btnTierSystem, 1);
    tierRow->addWidget(m_btnTierMissing, 1);
    tierRow->addWidget(m_btnTierMax, 1);
    layTier->addLayout(tierRow);

    m_lblTierDesc = new QLabel(m_grpTier);
    m_lblTierDesc->setObjectName(QStringLiteral("WizardSubLabel"));
    m_lblTierDesc->setTextFormat(Qt::RichText);
    m_lblTierDesc->setWordWrap(true);
    layTier->addWidget(m_lblTierDesc);

    // Subtle divider between Strategy buttons and Optimization Mode row
    auto *divTier = new QFrame(m_grpTier);
    divTier->setObjectName(QStringLiteral("WizardDivider"));
    divTier->setFrameShape(QFrame::HLine);
    divTier->setFrameShadow(QFrame::Plain);
    layTier->addWidget(divTier);

    // Optimization Mode Row: 2-state segmented selector (Responsive -O2 vs Maximum Power -O3)
    m_optSegmentBox = new QWidget(m_grpTier);
    m_optSegmentBox->setObjectName(QStringLiteral("OptSegmentBox"));
    auto *laySeg = new QHBoxLayout(m_optSegmentBox);
    laySeg->setContentsMargins(3, 3, 3, 3);
    laySeg->setSpacing(3);

    m_btnOptO2 = new QPushButton(tr("Responsive"), m_optSegmentBox);
    m_btnOptO2->setObjectName(QStringLiteral("OptSegmentBtn"));
    m_btnOptO2->setCheckable(true);
    m_btnOptO2->setCursor(Qt::PointingHandCursor);
    m_btnOptO2->setToolTip(tr("Balanced compilation (-O2): smaller binary, faster startup, ideal for quick everyday use."));

    m_btnOptO3 = new QPushButton(tr("Maximum Power"), m_optSegmentBox);
    m_btnOptO3->setObjectName(QStringLiteral("OptSegmentBtn"));
    m_btnOptO3->setCheckable(true);
    m_btnOptO3->setCursor(Qt::PointingHandCursor);
    m_btnOptO3->setToolTip(tr("Aggressive compilation (-O3): higher throughput for heavy files, large images, PDFs, and OCR."));

    auto *optGroup = new QButtonGroup(m_optSegmentBox);
    optGroup->setExclusive(true);
    optGroup->addButton(m_btnOptO2);
    optGroup->addButton(m_btnOptO3);

    connect(m_btnOptO2, &QPushButton::clicked, this, [this]() {
        selectOptimizationLevel(QStringLiteral("O2"));
    });
    connect(m_btnOptO3, &QPushButton::clicked, this, [this]() {
        selectOptimizationLevel(QStringLiteral("O3"));
    });

    laySeg->addWidget(m_btnOptO2);
    laySeg->addWidget(m_btnOptO3);

    auto *rowOptMode = new QWidget(m_grpTier);
    auto *layOptMode = new QHBoxLayout(rowOptMode);
    layOptMode->setContentsMargins(0, 0, 0, 0);
    layOptMode->setSpacing(12);

    auto *layOptText = new QVBoxLayout();
    layOptText->setContentsMargins(0, 0, 0, 0);
    layOptText->setSpacing(1);

    auto *lblOptTitle = new QLabel(tr("Optimization mode"), rowOptMode);
    lblOptTitle->setObjectName(QStringLiteral("WizardRowTitle"));
    m_lblOptModeSub = new QLabel(rowOptMode);
    m_lblOptModeSub->setObjectName(QStringLiteral("WizardSubLabel"));
    m_lblOptModeSub->setWordWrap(true);
    layOptText->addWidget(lblOptTitle);
    layOptText->addWidget(m_lblOptModeSub);

    layOptMode->addLayout(layOptText, 1);
    layOptMode->addWidget(m_optSegmentBox, 0, Qt::AlignVCenter);
    layTier->addWidget(rowOptMode);

    connect(m_btnTierSystem, &QPushButton::clicked, this, [this]() { selectCompilationTier(0); });
    connect(m_btnTierMissing, &QPushButton::clicked, this, [this]() { selectCompilationTier(1); });
    connect(m_btnTierMax, &QPushButton::clicked, this, [this]() { selectCompilationTier(2); });

    // Transparent click-catcher overlay shown only in AppImage mode
    m_appImageOverlay = new QWidget(m_grpTier);
    m_appImageOverlay->setObjectName(QStringLiteral("AppImageOverlay"));
    m_appImageOverlay->setCursor(Qt::PointingHandCursor);
    m_appImageOverlay->setToolTip(tr("Features not available in AppImage mode. Click for details."));
    m_appImageOverlay->installEventFilter(this);
    m_appImageOverlay->hide();

    // Load previously saved tier if re-running wizard from Settings; otherwise use hardware recommendation
    QSettings savedPerf("Bubez", "BubezView");
    int initialTier = m_recommendedTier;
    if (savedPerf.contains("build_tier")) {
        initialTier = qBound(0, savedPerf.value("build_tier", m_recommendedTier).toInt(), 2);
    }
    selectCompilationTier(initialTier);

    const bool isAppImage = !qEnvironmentVariable("APPIMAGE").isEmpty();
    m_grpTier->setProperty("appImageDisabled", isAppImage);
    if (isAppImage) {
        m_btnTierSystem->setEnabled(false);
        m_btnTierMissing->setEnabled(false);
        m_btnTierMax->setEnabled(false);
        m_btnOptO2->setEnabled(false);
        m_btnOptO3->setEnabled(false);
        m_lblTierDesc->setText(tr("📦 Features not available in AppImage mode (precompiled portable package)."));
        m_appImageOverlay->setGeometry(m_grpTier->rect());
        m_appImageOverlay->show();
        m_appImageOverlay->raise();
    }

    layout->addWidget(m_grpTier);

    // Card 2: Fast Restart Standby (compact with clear description, matching Settings)
    auto *grpStandby = new QGroupBox(tr("Fast Restart (RAM Standby)"), page);
    auto *layStandby = new QHBoxLayout(grpStandby);
    layStandby->setContentsMargins(14, 9, 14, 9);
    layStandby->setSpacing(14);

    auto *layStandbyText = new QVBoxLayout();
    layStandbyText->setContentsMargins(0, 0, 0, 0);
    layStandbyText->setSpacing(1);

    auto *lblStandbyPrompt = new QLabel(tr("Fast Restart"), grpStandby);
    lblStandbyPrompt->setObjectName(QStringLiteral("WizardRowTitle"));
    auto *lblStandbySub = new QLabel(tr("Keeps BubezView ready in RAM after closing for instant reopening."), grpStandby);
    lblStandbySub->setObjectName(QStringLiteral("WizardSubLabel"));
    lblStandbySub->setWordWrap(true);
    layStandbyText->addWidget(lblStandbyPrompt);
    layStandbyText->addWidget(lblStandbySub);
    layStandby->addLayout(layStandbyText, 1);

    m_comboStandby = new QComboBox(grpStandby);
    m_comboStandby->setView(new QListView(m_comboStandby));
    m_comboStandby->setCursor(Qt::PointingHandCursor);
    m_comboStandby->setFixedWidth(185);
    m_comboStandby->addItem(tr("Disabled"), 0);
    m_comboStandby->addItem(tr("10 minutes"), 10);
    m_comboStandby->addItem(tr("30 minutes"), 30);
    m_comboStandby->addItem(tr("1 hour"), 60);
    m_comboStandby->addItem(tr("Keep alive"), -1);

    // Pre-select saved standby duration if available, otherwise 30 minutes
    const int savedStandby = savedPerf.value("background_keep_alive_minutes", 30).toInt();
    int idxStandby = m_comboStandby->findData(savedStandby);
    if (idxStandby < 0) {
        idxStandby = m_comboStandby->findData(30);
    }
    if (idxStandby >= 0) {
        m_comboStandby->setCurrentIndex(idxStandby);
    }
    layStandby->addWidget(m_comboStandby, 0, Qt::AlignVCenter);
    layout->addWidget(grpStandby);

    layout->addStretch(1);
    return page;
}

void FirstRunWizard::styleTierButton(QPushButton *btn, bool active)
{
    if (!btn) return;
    btn->setChecked(active);

    const ThemePreset activePreset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isLight = (activePreset == ThemePreset::ModernLight || activePreset == ThemePreset::BreezeLight);
    const bool isAppImage = !qEnvironmentVariable("APPIMAGE").isEmpty();

    if (isAppImage) {
        btn->setStyleSheet(
            QString(
                "QPushButton {"
                "  background-color: %1;"
                "  border: 1px solid %2;"
                "  border-radius: 8px;"
                "  padding: 5px 4px;"
                "  font-weight: 500;"
                "  font-size: 11px;"
                "  color: %3;"
                "}"
            ).arg(
                isLight ? "rgba(226, 232, 240, 0.45)" : "rgba(30, 36, 48, 0.48)",
                isLight ? "rgba(15, 23, 42, 0.08)" : "rgba(148, 163, 184, 0.16)",
                isLight ? "#94a3b8" : "rgba(148, 163, 184, 0.50)"
            )
        );
        return;
    }

    if (active) {
        btn->setStyleSheet(
            "QPushButton {"
            "  background-color: rgba(2, 132, 199, 0.22);"
            "  border: 2px solid #0284c7;"
            "  border-radius: 8px;"
            "  padding: 5px 4px;"
            "  font-weight: 700;"
            "  font-size: 11px;"
            + QString("  color: %1;").arg(isLight ? "#0369a1" : "#38bdf8") +
            "}"
        );
    } else {
        btn->setStyleSheet(
            QString(
                "QPushButton {"
                "  background-color: %1;"
                "  border: 1px solid %2;"
                "  border-radius: 8px;"
                "  padding: 5px 4px;"
                "  font-weight: 500;"
                "  font-size: 11px;"
                "  color: %3;"
                "}"
                "QPushButton:hover {"
                "  border: 1px solid %4;"
                "}"
            ).arg(
                isLight ? "rgba(0, 0, 0, 0.05)" : "rgba(255, 255, 255, 0.07)",
                isLight ? "rgba(0, 0, 0, 0.15)" : "rgba(255, 255, 255, 0.18)",
                isLight ? "#1e293b" : "#f3f4f6",
                isLight ? "#0284c7" : "rgba(56, 189, 248, 0.65)"
            )
        );
    }
}

void FirstRunWizard::syncOptimizationModeUi()
{
    const bool isO3 = (m_optLevel == QLatin1String("O3"));
    if (m_btnOptO2 && m_btnOptO3) {
        const QSignalBlocker b2(m_btnOptO2);
        const QSignalBlocker b3(m_btnOptO3);
        m_btnOptO2->setChecked(!isO3);
        m_btnOptO3->setChecked(isO3);
    }
    if (m_lblOptModeSub) {
        if (isO3) {
            m_lblOptModeSub->setText(tr("Heavy computation for large images, PDFs, archives, and OCR (-O3)."));
        } else {
            m_lblOptModeSub->setText(tr("Snappier startup and lightweight everyday use (-O2)."));
        }
    }
}

void FirstRunWizard::selectOptimizationLevel(const QString &level)
{
    if (!qEnvironmentVariable("APPIMAGE").isEmpty()) {
        return;
    }
    if (level != QLatin1String("O2") && level != QLatin1String("O3")) {
        return;
    }
    m_optLevel = level;
    syncOptimizationModeUi();
}

void FirstRunWizard::selectCompilationTier(int tier)
{
    m_selectedTier = tier;
    // Auto-select matching optimization mode:
    // Tiers 0 & 1 (System Packages / Compile Missing) -> Responsive (-O2)
    // Tier 2 (Maximum Performance) -> Maximum Power (-O3)
    m_optLevel = (tier == 2) ? QStringLiteral("O3") : QStringLiteral("O2");

    styleTierButton(m_btnTierSystem, tier == 0);
    styleTierButton(m_btnTierMissing, tier == 1);
    styleTierButton(m_btnTierMax, tier == 2);
    syncOptimizationModeUi();

    if (m_lblTierDesc) {
        if (tier == 0) {
            m_lblTierDesc->setText(tr("🔒 Requires administrator privileges (sudo) to install system packages."));
        } else if (tier == 1) {
            m_lblTierDesc->setText(tr("✨ Leaves the system untouched and requires no password (everything stays in your Home folder)."));
        } else {
            m_lblTierDesc->setText(tr("⚡ Native compilation with advanced CPU instructions — recommended for fast PCs."));
        }
    }
}

void FirstRunWizard::showAppImageUnavailableNotice()
{
    FramelessDialog::showMessage(
        this,
        tr("AppImage Mode"),
        tr("These features are not available in AppImage mode.\n\n"
           "All engines and modules are already precompiled inside the portable AppImage package."),
        FramelessDialog::MessageSeverity::Info
    );
}

bool FirstRunWizard::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_grpTier && event->type() == QEvent::Resize) {
        if (m_appImageOverlay && m_appImageOverlay->isVisible()) {
            m_appImageOverlay->setGeometry(m_grpTier->rect());
            m_appImageOverlay->raise();
        }
    } else if (watched == m_appImageOverlay && event->type() == QEvent::MouseButtonPress) {
        auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton) {
            showAppImageUnavailableNotice();
            return true;
        }
    }
    return FramelessDialog::eventFilter(watched, event);
}

bool FirstRunWizard::requiresCoreRecompilation() const
{
    if (!qEnvironmentVariable("APPIMAGE").isEmpty()) {
        return false;
    }
    const QString compiledOpt = QStringLiteral(BUBEZ_OPT_LEVEL);
    if (compiledOpt != QLatin1String("O2") && compiledOpt != QLatin1String("O3")) {
        return false;
    }
    return m_optLevel != compiledOpt;
}

QStringList FirstRunWizard::pendingBuildComponents() const
{
    QStringList pendingBuild;
    if (!qEnvironmentVariable("APPIMAGE").isEmpty()) {
        return pendingBuild;
    }
    const QString home = QDir::homePath();

    if (m_selectedTier == 1) {
        // MissingOnly: build core viewing engines that are absent both system-wide and in user-space
        const QStringList candidates = {
            QStringLiteral("poppler-data"),
            QStringLiteral("zstd"),
            QStringLiteral("xz"),
            QStringLiteral("7zip"),
            QStringLiteral("mpv")
        };
        for (const QString &comp : candidates) {
            if (!BuildConfig::hasSystemBinary(comp) && !BuildConfig::hasSourceBinary(comp)) {
                pendingBuild.append(comp);
            }
        }
    } else if (m_selectedTier == 2) {
        // AllStable (Max Performance): ensure locally compiled user-space engines are present
        const QStringList candidates = {
            QStringLiteral("poppler-data"),
            QStringLiteral("zstd"),
            QStringLiteral("xz"),
            QStringLiteral("7zip"),
            QStringLiteral("poppler"),
            QStringLiteral("libarchive")
        };
        for (const QString &comp : candidates) {
            if (comp == QLatin1String("poppler")) {
                if (!QFile::exists(home + QStringLiteral("/.local/bin/pdfimages"))) {
                    pendingBuild.append(comp);
                }
            } else if (comp == QLatin1String("libarchive")) {
                // Check standard, lib64, and Debian/Ubuntu multiarch user-space library paths
                if (!QFile::exists(home + QStringLiteral("/.local/lib/libarchive.so")) &&
                    !QFile::exists(home + QStringLiteral("/.local/lib/x86_64-linux-gnu/libarchive.so")) &&
                    !QFile::exists(home + QStringLiteral("/.local/lib64/libarchive.so"))) {
                    pendingBuild.append(comp);
                }
            } else if (!BuildConfig::hasSourceBinary(comp)) {
                pendingBuild.append(comp);
            }
        }
    }

    if (requiresCoreRecompilation()) {
        // Switching optimization mode (-O2 <-> -O3) also rebuilds already-installed source engines in ~/.local
        const QStringList existingSrc = BuildConfig::installedSourceComponents();
        for (const QString &comp : existingSrc) {
            if (!pendingBuild.contains(comp)) {
                pendingBuild.append(comp);
            }
        }
    }

    return pendingBuild;
}

QWidget *FirstRunWizard::createSummaryPage()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setSpacing(10);
    layout->setContentsMargins(4, 2, 4, 4);

    // Header
    auto *headerBox = new QWidget(page);
    auto *headerLay = new QVBoxLayout(headerBox);
    headerLay->setContentsMargins(0, 0, 0, 0);
    headerLay->setSpacing(2);
    auto *lblTitle = new QLabel(tr("Ready to Launch"), headerBox);
    lblTitle->setStyleSheet("font-size: 16px; font-weight: 700; color: #38bdf8; background: transparent;");
    auto *lblSub = new QLabel(tr("Review your setup before launching BubezView. You can go back to adjust any option."), headerBox);
    lblSub->setStyleSheet("font-size: 11px; opacity: 0.85; background: transparent;");
    headerLay->addWidget(lblTitle);
    headerLay->addWidget(lblSub);
    layout->addWidget(headerBox);

    // Summary Card (5 spacious key-value rows with subtle dividers and unclipped text height)
    auto *grpSummary = new QGroupBox(tr("Selected Configuration"), page);
    auto *laySummary = new QVBoxLayout(grpSummary);
    laySummary->setContentsMargins(14, 12, 14, 10);
    laySummary->setSpacing(0);

    auto addRow = [&](const QString &iconAndLabel, QLabel *&valueLabel, bool addDivider) {
        auto *rowWidget = new QWidget(grpSummary);
        rowWidget->setMinimumHeight(30);
        rowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        rowWidget->setStyleSheet("background: transparent; border: none;");
        auto *rowLay = new QHBoxLayout(rowWidget);
        rowLay->setContentsMargins(4, 5, 4, 5);
        rowLay->setSpacing(14);

        auto *lblKey = new QLabel(iconAndLabel, rowWidget);
        lblKey->setFixedWidth(135);
        lblKey->setMinimumHeight(20);
        lblKey->setStyleSheet("font-size: 12px; font-weight: 700; background: transparent; border: none;");

        valueLabel = new QLabel(rowWidget);
        valueLabel->setWordWrap(true);
        valueLabel->setMinimumHeight(20);
        valueLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        valueLabel->setStyleSheet("font-size: 12px; font-weight: 500; background: transparent; border: none;");

        rowLay->addWidget(lblKey, 0, Qt::AlignVCenter);
        rowLay->addWidget(valueLabel, 1, Qt::AlignVCenter);
        laySummary->addWidget(rowWidget);

        if (addDivider) {
            auto *line = new QFrame(grpSummary);
            line->setFrameShape(QFrame::HLine);
            line->setFixedHeight(1);
            line->setStyleSheet("background-color: rgba(128, 128, 128, 0.22); border: none;");
            laySummary->addWidget(line);
        }
    };

    addRow(tr("🎨  Appearance"), m_lblSumAppearance, true);
    addRow(tr("⌨️  Desktop"), m_lblSumDesktop, true);
    addRow(tr("💻  Hardware"), m_lblSumHardware, true);
    addRow(tr("⚙️  Engines"), m_lblSumStrategy, true);
    addRow(tr("⚡  Standby"), m_lblSumStandby, false);

    layout->addWidget(grpSummary);

    // Dynamic Action Card (rounded container instead of inline RichText div)
    m_cardSumAction = new QWidget(page);
    m_cardSumAction->setObjectName("summaryActionCard");
    m_cardSumAction->setAttribute(Qt::WA_StyledBackground, true);
    auto *actionLay = new QVBoxLayout(m_cardSumAction);
    actionLay->setContentsMargins(14, 10, 14, 10);
    actionLay->setSpacing(4);

    m_lblSumActionTitle = new QLabel(m_cardSumAction);
    m_lblSumActionTitle->setWordWrap(true);
    m_lblSumActionTitle->setStyleSheet("font-size: 13px; font-weight: 700; border: none; background: transparent;");

    m_lblSumActionDesc = new QLabel(m_cardSumAction);
    m_lblSumActionDesc->setTextFormat(Qt::RichText);
    m_lblSumActionDesc->setWordWrap(true);
    m_lblSumActionDesc->setStyleSheet("font-size: 11px; border: none; background: transparent;");

    actionLay->addWidget(m_lblSumActionTitle);
    actionLay->addWidget(m_lblSumActionDesc);

    layout->addWidget(m_cardSumAction);
    layout->addStretch(1);
    return page;
}

void FirstRunWizard::refreshSummaryPage()
{
    // 1. Language & Theme
    const QString langText = m_comboLanguage ? m_comboLanguage->currentText() : tr("System Default");
    const ThemePreset activePreset = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    QString themeName;
    if (activePreset == ThemePreset::ModernLight || activePreset == ThemePreset::BreezeLight) {
        themeName = tr("Modern Light");
    } else if (activePreset == ThemePreset::DarkSlate) {
        themeName = tr("Dark Slate");
    } else {
        themeName = tr("Zinc Gray");
    }
    if (m_lblSumAppearance) {
        m_lblSumAppearance->setText(QStringLiteral("%1  •  %2").arg(langText, themeName));
    }

    // 2. Desktop Integration & Spacebar
    const bool integrate = !m_chkDesktopIntegration || m_chkDesktopIntegration->isChecked();
    const DesktopIntegrator::DesktopEnv de = DesktopIntegrator::currentDesktop();
    const QString deName = DesktopIntegrator::desktopName();
    const bool nativeSpace = (de == DesktopIntegrator::DesktopEnv::KDE ||
                              de == DesktopIntegrator::DesktopEnv::GNOME ||
                              de == DesktopIntegrator::DesktopEnv::Cinnamon);
    if (m_lblSumDesktop) {
        if (integrate) {
            m_lblSumDesktop->setText(nativeSpace
                ? tr("Spacebar active (%1)").arg(deName)
                : tr("Enabled (%1 — global shortcut)").arg(deName));
        } else {
            m_lblSumDesktop->setText(tr("Disabled (manual launch only)"));
        }
    }

    // 3. Detected Hardware & Form Factor
    if (m_lblSumHardware) {
        QString cpuModel = CpuInfo::modelName();
        if (cpuModel.isEmpty()) cpuModel = tr("x86-64 Processor");
        const QString isaTier = CpuInfo::microarchitectureTier().toUpper();
        QString ffLabel;
        if (CpuInfo::isVirtualMachine()) {
            ffLabel = tr("VM");
        } else if (CpuInfo::detectedFormFactor() == CpuInfo::FormFactor::Laptop) {
            ffLabel = tr("Laptop");
        } else {
            ffLabel = tr("Desktop");
        }
        m_lblSumHardware->setText(
            QStringLiteral("%1  (%2T • x86-64-%3 • %4)")
                .arg(cpuModel,
                     QString::number(CpuInfo::logicalCores()),
                     isaTier.isEmpty() ? QStringLiteral("v3") : isaTier,
                     ffLabel)
        );
    }

    // 4. Compilation Strategy & Optimization Mode
    const bool isAppImage = !qEnvironmentVariable("APPIMAGE").isEmpty();
    if (m_lblSumStrategy) {
        if (isAppImage) {
            m_lblSumStrategy->setText(tr("Portable AppImage (precompiled)"));
        } else {
            const QString modeLabel = (m_optLevel == QLatin1String("O3"))
                ? tr("Maximum Power (-O3)")
                : tr("Responsive (-O2)");
            if (m_selectedTier == 0) {
                m_lblSumStrategy->setText(tr("System Packages • %1").arg(modeLabel));
            } else if (m_selectedTier == 1) {
                m_lblSumStrategy->setText(tr("Compile Missing (Home) • %1").arg(modeLabel));
            } else {
                m_lblSumStrategy->setText(tr("Maximum Performance • %1").arg(modeLabel));
            }
        }
    }

    // 5. Fast Restart Standby
    if (m_lblSumStandby) {
        const QString standbyText = m_comboStandby ? m_comboStandby->currentText() : tr("30 minutes");
        m_lblSumStandby->setText(standbyText);
    }

    // 6. Dynamic Action Preview (single disk scan shared with m_btnNext label)
    QStringList pending = pendingBuildComponents();
    const bool coreRebuild = requiresCoreRecompilation();
    if (coreRebuild) {
        const QString modeTag = (m_optLevel == QLatin1String("O3"))
            ? tr("Maximum Power -O3")
            : tr("Responsive -O2");
        pending.prepend(tr("BubezView (%1)").arg(modeTag));
    }

    if (m_btnNext) {
        m_btnNext->setText(pending.isEmpty()
            ? tr("Launch BubezView")
            : tr("Compile & Launch BubezView"));
    }

    if (m_cardSumAction && m_lblSumActionTitle && m_lblSumActionDesc) {
        if (pending.isEmpty()) {
            m_cardSumAction->setStyleSheet(
                "#summaryActionCard {"
                "  background-color: rgba(16, 185, 129, 0.12);"
                "  border: 1px solid rgba(16, 185, 129, 0.40);"
                "  border-radius: 10px;"
                "}"
            );
            m_lblSumActionTitle->setStyleSheet("font-size: 13px; font-weight: 700; color: #10b981; border: none; background: transparent;");
            m_lblSumActionTitle->setText(tr("✅ All set — immediate launch"));
            m_lblSumActionDesc->setText(tr("All core viewing engines are ready. BubezView will open right away."));
        } else {
            m_cardSumAction->setStyleSheet(
                "#summaryActionCard {"
                "  background-color: rgba(2, 132, 199, 0.12);"
                "  border: 1px solid rgba(56, 189, 248, 0.40);"
                "  border-radius: 10px;"
                "}"
            );
            m_lblSumActionTitle->setStyleSheet("font-size: 13px; font-weight: 700; color: #38bdf8; border: none; background: transparent;");
            m_lblSumActionTitle->setText(tr("🛠️ Local user-space build queued"));
            m_lblSumActionDesc->setText(
                tr("Components to compile in your Home folder (no password required): <b>%1</b>")
                    .arg(pending.join(QStringLiteral(", ")))
            );
        }
    }
}

void FirstRunWizard::updateNextButtonStyle()
{
    if (!m_btnNext) return;

    if (currentId() == Page_Summary) {
        // Emerald green finish button to clearly distinguish final confirmation from "Next >"
        m_btnNext->setStyleSheet(
            "QPushButton {"
            "  background-color: #10b981;"
            "  color: #ffffff;"
            "  border: 1px solid #059669;"
            "  border-radius: 6px;"
            "  padding: 6px 16px;"
            "  font-weight: 700;"
            "  font-size: 11px;"
            "}"
            "QPushButton:hover {"
            "  background-color: #059669;"
            "}"
        );
    } else {
        m_btnNext->setStyleSheet(
            "QPushButton {"
            "  background-color: #0284c7;"
            "  color: #ffffff;"
            "  border: 1px solid #0369a1;"
            "  border-radius: 6px;"
            "  padding: 6px 16px;"
            "  font-weight: 700;"
            "  font-size: 11px;"
            "}"
            "QPushButton:hover {"
            "  background-color: #0369a1;"
            "}"
        );
    }
}

void FirstRunWizard::updateThemeStyles()
{
    FramelessDialog::updateThemeStyles();

    const ThemePreset active = ThemeManager::effectivePreset(ThemeManager::currentPreset());
    const bool isLight = (active == ThemePreset::ModernLight || active == ThemePreset::BreezeLight);

    QString cardBg;
    QString cardBorder;
    QString pillBg;
    QString pillBorder;
    QString pillColor;
    QString textCol;
    QString comboBg;
    QString comboBorder;

    QString subColor;
    QString dividerColor;
    QString segBg;
    QString segBorder;
    QString segInactive;
    QString btnBg;
    QString secHoverBg;
    QString disabledCardBg;
    QString disabledBorder;
    QString disabledText;

    if (active == ThemePreset::ZincGray) {
        cardBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(56, 57, 62, 0.78), stop:0.5 rgba(46, 47, 51, 0.82), stop:1 rgba(38, 39, 43, 0.88))");
        cardBorder = QStringLiteral("rgba(255, 255, 255, 0.12)");
        pillBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #585960, stop:1 #47484e)");
        pillBorder = QStringLiteral("rgba(255, 255, 255, 0.22)");
        pillColor = QStringLiteral("#ffffff");
        textCol = QStringLiteral("#f3f4f6");
        subColor = QStringLiteral("rgba(255, 255, 255, 0.70)");
        dividerColor = QStringLiteral("rgba(255, 255, 255, 0.09)");
        comboBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #585960, stop:1 #47484e)");
        comboBorder = QStringLiteral("rgba(255, 255, 255, 0.22)");
        segBg = QStringLiteral("rgba(24, 24, 27, 0.60)");
        segBorder = QStringLiteral("rgba(255, 255, 255, 0.16)");
        segInactive = QStringLiteral("rgba(255, 255, 255, 0.70)");
        btnBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #585960, stop:1 #47484e)");
        secHoverBg = QStringLiteral("rgba(255, 255, 255, 0.08)");
        disabledCardBg = QStringLiteral("rgba(42, 43, 47, 0.55)");
        disabledBorder = QStringLiteral("rgba(255, 255, 255, 0.07)");
        disabledText = QStringLiteral("rgba(255, 255, 255, 0.36)");
    } else if (isLight) {
        cardBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(255, 255, 255, 0.85), stop:1 rgba(240, 243, 248, 0.80))");
        cardBorder = QStringLiteral("rgba(15, 23, 42, 0.12)");
        pillBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #e2e6ec)");
        pillBorder = QStringLiteral("rgba(0, 0, 0, 0.14)");
        pillColor = QStringLiteral("#1e293b");
        textCol = QStringLiteral("#1e293b");
        subColor = QStringLiteral("#64748b");
        dividerColor = QStringLiteral("rgba(15, 23, 42, 0.08)");
        comboBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #ffffff, stop:1 #e8ebf0)");
        comboBorder = QStringLiteral("rgba(0, 0, 0, 0.14)");
        segBg = QStringLiteral("rgba(15, 23, 42, 0.06)");
        segBorder = QStringLiteral("rgba(15, 23, 42, 0.12)");
        segInactive = QStringLiteral("#475569");
        btnBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #0284c7, stop:1 #0369a1)");
        secHoverBg = QStringLiteral("rgba(15, 23, 42, 0.05)");
        disabledCardBg = QStringLiteral("rgba(226, 232, 240, 0.45)");
        disabledBorder = QStringLiteral("rgba(15, 23, 42, 0.07)");
        disabledText = QStringLiteral("#94a3b8");
    } else { // DarkSlate
        cardBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 rgba(30, 41, 59, 0.65), stop:0.5 rgba(22, 30, 46, 0.70), stop:1 rgba(15, 22, 34, 0.78))");
        cardBorder = QStringLiteral("rgba(56, 189, 248, 0.22)");
        pillBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #253347, stop:1 #1a2434)");
        pillBorder = QStringLiteral("rgba(56, 189, 248, 0.38)");
        pillColor = QStringLiteral("#7dd3fc");
        textCol = QStringLiteral("#f8fafc");
        subColor = QStringLiteral("rgba(226, 232, 240, 0.72)");
        dividerColor = QStringLiteral("rgba(255, 255, 255, 0.08)");
        comboBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #253347, stop:1 #1a2434)");
        comboBorder = QStringLiteral("rgba(56, 189, 248, 0.38)");
        segBg = QStringLiteral("rgba(15, 23, 42, 0.55)");
        segBorder = QStringLiteral("rgba(56, 189, 248, 0.28)");
        segInactive = QStringLiteral("rgba(226, 232, 240, 0.72)");
        btnBg = QStringLiteral("qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #0284c7, stop:1 #0369a1)");
        secHoverBg = QStringLiteral("rgba(148, 163, 184, 0.12)");
        disabledCardBg = QStringLiteral("rgba(30, 36, 48, 0.48)");
        disabledBorder = QStringLiteral("rgba(148, 163, 184, 0.16)");
        disabledText = QStringLiteral("rgba(148, 163, 184, 0.52)");
    }

    QString boxStyle = QStringLiteral(
        "QGroupBox {"
        "  font-weight: 600;"
        "  font-size: 12px;"
        "  color: @TEXT@;"
        "  border: 1px solid @CARD_BORDER@;"
        "  border-radius: 12px;"
        "  background: @CARD_BG@;"
        "  margin-top: 10px;"
        "  padding: 10px 14px 10px 14px;"
        "}"
        "QGroupBox::title {"
        "  subcontrol-origin: margin;"
        "  subcontrol-position: top left;"
        "  left: 14px;"
        "  top: 1px;"
        "  padding: 2px 10px;"
        "  background: @PILL_BG@;"
        "  color: @PILL_COLOR@;"
        "  border: 1px solid @PILL_BORDER@;"
        "  border-radius: 6px;"
        "  font-size: 11px;"
        "  font-weight: bold;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"] {"
        "  background: @DIS_BG@;"
        "  border: 1px solid @DIS_BORDER@;"
        "  color: @DIS_TEXT@;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"]::title {"
        "  background: @DIS_BG@;"
        "  color: @DIS_TEXT@;"
        "  border: 1px solid @DIS_BORDER@;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"] QLabel,"
        "QGroupBox[appImageDisabled=\"true\"] QLabel#WizardRowTitle,"
        "QGroupBox[appImageDisabled=\"true\"] QLabel#WizardSubLabel {"
        "  color: @DIS_TEXT@;"
        "}"
        "QGroupBox[appImageDisabled=\"true\"] QWidget#OptSegmentBox {"
        "  background: @DIS_BG@;"
        "  border: 1px solid @DIS_BORDER@;"
        "}"
        "QLabel { color: @TEXT@; background: transparent; }"
        "QLabel#WizardRowTitle { color: @TEXT@; font-size: 12px; font-weight: 600; background: transparent; }"
        "QLabel#WizardSubLabel { color: @SUB@; font-size: 11px; font-weight: 400; background: transparent; }"
        "QFrame#WizardDivider { background-color: @DIVIDER@; max-height: 1px; min-height: 1px; border: none; margin: 2px 0px; }"
        "QWidget#OptSegmentBox { background: @SEG_BG@; border: 1px solid @SEG_BORDER@; border-radius: 9px; }"
        "QPushButton#OptSegmentBtn { background: transparent; color: @SEG_INACT@; border: none; border-radius: 6px; padding: 4px 12px; font-size: 11px; font-weight: 600; min-height: 20px; }"
        "QPushButton#OptSegmentBtn:hover:!checked { background: @SEC_HOVER@; color: @TEXT@; }"
        "QPushButton#OptSegmentBtn:checked { background: @BTN_BG@; color: #ffffff; }"
        "QPushButton#OptSegmentBtn:disabled { background: transparent; color: @DIS_TEXT@; }"
        "QPushButton#OptSegmentBtn:checked:disabled { background: @DIS_BORDER@; color: @DIS_TEXT@; }"
        "QWidget#AppImageOverlay { background: transparent; }"
        "QRadioButton { color: @TEXT@; }"
        "QCheckBox { color: @TEXT@; }"
        "QComboBox {"
        "  background: @COMBO_BG@;"
        "  color: @TEXT@;"
        "  border: 1px solid @COMBO_BORDER@;"
        "  border-radius: 8px;"
        "  padding: 4px 10px;"
        "}"
    );
    boxStyle.replace(QStringLiteral("@TEXT@"), textCol)
            .replace(QStringLiteral("@CARD_BORDER@"), cardBorder)
            .replace(QStringLiteral("@CARD_BG@"), cardBg)
            .replace(QStringLiteral("@PILL_BG@"), pillBg)
            .replace(QStringLiteral("@PILL_COLOR@"), pillColor)
            .replace(QStringLiteral("@PILL_BORDER@"), pillBorder)
            .replace(QStringLiteral("@SUB@"), subColor)
            .replace(QStringLiteral("@DIVIDER@"), dividerColor)
            .replace(QStringLiteral("@SEG_BG@"), segBg)
            .replace(QStringLiteral("@SEG_BORDER@"), segBorder)
            .replace(QStringLiteral("@SEG_INACT@"), segInactive)
            .replace(QStringLiteral("@BTN_BG@"), btnBg)
            .replace(QStringLiteral("@SEC_HOVER@"), secHoverBg)
            .replace(QStringLiteral("@DIS_BG@"), disabledCardBg)
            .replace(QStringLiteral("@DIS_BORDER@"), disabledBorder)
            .replace(QStringLiteral("@DIS_TEXT@"), disabledText)
            .replace(QStringLiteral("@COMBO_BG@"), comboBg)
            .replace(QStringLiteral("@COMBO_BORDER@"), comboBorder);

    if (m_pageStack) {
        m_pageStack->setStyleSheet(boxStyle);
    }

    // Refresh theme card buttons
    QString curTheme = ThemeManager::presetToString(active);
    styleThemeButton(m_btnThemeZinc, curTheme == QLatin1String("zinc_gray"));
    styleThemeButton(m_btnThemeDarkSlate, curTheme == QLatin1String("dark_slate"));
    styleThemeButton(m_btnThemeModernLight, curTheme == QLatin1String("modern_light"));

    // Refresh compilation tier card buttons
    styleTierButton(m_btnTierSystem, m_selectedTier == 0);
    styleTierButton(m_btnTierMissing, m_selectedTier == 1);
    styleTierButton(m_btnTierMax, m_selectedTier == 2);

    // Style bottom navigation buttons
    QString navBtnStyle;
    if (isLight) {
        navBtnStyle =
            "QPushButton {"
            "  background-color: #e2e8f0;"
            "  color: #1e293b;"
            "  border: 1px solid #cbd5e1;"
            "  border-radius: 6px;"
            "  padding: 6px 14px;"
            "  font-weight: 600;"
            "  font-size: 11px;"
            "}"
            "QPushButton:hover { background-color: #cbd5e1; }";
    } else {
        navBtnStyle =
            "QPushButton {"
            "  background-color: rgba(255, 255, 255, 0.08);"
            "  color: #f3f4f6;"
            "  border: 1px solid rgba(255, 255, 255, 0.14);"
            "  border-radius: 6px;"
            "  padding: 6px 14px;"
            "  font-weight: 600;"
            "  font-size: 11px;"
            "}"
            "QPushButton:hover { background-color: rgba(255, 255, 255, 0.15); }";
    }

    if (m_btnBack) m_btnBack->setStyleSheet(navBtnStyle);
    if (m_btnCancel) m_btnCancel->setStyleSheet(navBtnStyle);

    updateNextButtonStyle();
}

void FirstRunWizard::accept()
{
    QSettings settings("Bubez", "BubezView");

    // 1. Mark first run completed
    settings.setValue("first_run_completed", true);

    // 2. Language
    if (m_comboLanguage) {
        QString lang = m_comboLanguage->currentData().toString();
        settings.setValue("language", lang);
    }

    // 3. Defaults applied silently without asking:
    ThemeManager::setUiScalePercent(100);
    settings.setValue("ui_scale", 100);

    ThemeManager::setTransition(TransitionEffect::CrossFade);
    settings.setValue("transition", static_cast<int>(TransitionEffect::CrossFade));

    ThemeManager::setIconStyle(IconStyle::Linear);
    settings.setValue("icon_style", static_cast<int>(IconStyle::Linear));

    settings.setValue("remember_geometry", false);
    settings.setValue("quick_close_on_esc", true);
    settings.setValue("quick_close_on_space", false);
    settings.setValue("cache/preload_adjacent", true);
    settings.setValue("ui/filmstrip", false);
    settings.setValue("show_filmstrip", false);

    // 4. Desktop Integration & Spacebar
    DesktopIntegrator::DesktopEnv de = DesktopIntegrator::currentDesktop();
    const bool isSupported = (de == DesktopIntegrator::DesktopEnv::KDE ||
                              de == DesktopIntegrator::DesktopEnv::GNOME ||
                              de == DesktopIntegrator::DesktopEnv::Cinnamon);
    QString chosenShortcut = isSupported ? QStringLiteral("Space") : QStringLiteral("Ctrl+Space");
    settings.setValue("shortcut", chosenShortcut);

    bool integrateDesktop = !m_chkDesktopIntegration || m_chkDesktopIntegration->isChecked();
    if (integrateDesktop) {
        DesktopIntegrator::installAppMenu();
        DesktopIntegrator::enableContextMenu();
        if (de == DesktopIntegrator::DesktopEnv::KDE) {
            DesktopIntegrator::enableDolphin(chosenShortcut);
        } else if (de == DesktopIntegrator::DesktopEnv::GNOME || de == DesktopIntegrator::DesktopEnv::Cinnamon) {
            DesktopIntegrator::enableGnomeNemo();
        }
        settings.setValue("integration/dolphin", true);
        settings.setValue("integration/desktop", true);
    } else {
        DesktopIntegrator::uninstallAppMenu();
        DesktopIntegrator::disableContextMenu();
        if (de == DesktopIntegrator::DesktopEnv::KDE) {
            DesktopIntegrator::disableDolphin();
        } else if (de == DesktopIntegrator::DesktopEnv::GNOME || de == DesktopIntegrator::DesktopEnv::Cinnamon) {
            DesktopIntegrator::disableGnomeNemo();
        }
        settings.setValue("integration/dolphin", false);
        settings.setValue("integration/desktop", false);
    }

    // 5. Office (LibreOffice): auto-detected quietly; if installed enable, else on-demand
    bool hasLo = !QStandardPaths::findExecutable("libreoffice").isEmpty() ||
                 !QStandardPaths::findExecutable("soffice").isEmpty();
    settings.setValue("modules/office_enabled", hasLo);
    settings.setValue("office_use_libreoffice", hasLo);
    ThemeManager::setUseLibreOffice(hasLo);

    // 6. Modules selection: all engines ready on-demand
    settings.setValue("modules/pdf_enabled", true);
    settings.setValue("modules/image_enabled", true);
    settings.setValue("modules/video_enabled", true);
    settings.setValue("modules/audio_enabled", true);
    settings.setValue("modules/archive_enabled", true);
    settings.setValue("modules/media_enabled", true);

    settings.setValue("modules/ocr_enabled", true);
    settings.setValue("modules/qpdf_enabled", true);
    settings.setValue("modules/openssl_enabled", true);
    settings.setValue("modules/mpv_enabled", true);
    settings.setValue("modules/equalizer_enabled", true);
    settings.setValue("modules/taglib_enabled", true);
    settings.setValue("modules/sevenzip_enabled", true);
    settings.setValue("modules/image_formats_enabled", true);
    settings.setValue("modules/preset", "minimal");

    // 7. Compilation Strategy (3 levels) + Optimization Mode (Responsive -O2 / Maximum Power -O3)
    if (qEnvironmentVariable("APPIMAGE").isEmpty()) {
        int tier = m_selectedTier;
        settings.setValue("build_tier", tier);
        BuildConfig &cfg = BuildConfig::instance();
        if (tier == 0) {
            cfg.applyHardwareProfile(BuildConfig::HardwareProfile::SystemPackages);
        } else if (tier == 1) {
            cfg.applyHardwareProfile(BuildConfig::HardwareProfile::MissingOnly);
        } else {
            cfg.applyHardwareProfile(BuildConfig::HardwareProfile::AllStable);
        }
        cfg.setOptimizationLevel(m_optLevel);
        cfg.save();
    }

    // 8. Fast Restart Standby (default 30 min)
    int standbyMin = m_comboStandby ? m_comboStandby->currentData().toInt() : 30;
    settings.setValue("background_keep_alive_minutes", standbyMin);

    settings.sync();
    FramelessDialog::accept();
}

void FirstRunWizard::reject()
{
    // Restore initial theme preset if the user previewed other themes before cancelling
    if (ThemeManager::currentPreset() != m_initialPreset) {
        ThemeManager::setPreset(m_initialPreset);
        ThemeManager::applyTheme(qApp, qobject_cast<QMainWindow *>(parentWidget()));
    }

    // Roll back temporary Spacebar auto-test integration if it was originally disabled
    if (m_spacebarTestModifiedSystem && !m_initialDesktopIntegration) {
        const DesktopIntegrator::DesktopEnv de = DesktopIntegrator::currentDesktop();
        if (de == DesktopIntegrator::DesktopEnv::KDE) {
            DesktopIntegrator::disableDolphin();
        } else if (de == DesktopIntegrator::DesktopEnv::GNOME ||
                   de == DesktopIntegrator::DesktopEnv::Cinnamon) {
            DesktopIntegrator::disableGnomeNemo();
        }
    }

    FramelessDialog::reject();
}
