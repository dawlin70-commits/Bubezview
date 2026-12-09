/**
 * @file pdf_viewer.cpp
 * @brief Core PdfViewer setup, theming, document loading, navigation, zoom, HUD, TOC, and search.
 */

#include "pdf_viewer.h"
#include "pdf_document_ops.h"
#include "pdf_canvas_tools.h"
#include "theme_manager.h"
#include "pdf_signature_dialog.h"
#include "pdf_crypto_signature_dialog.h"
#include "pdf_watermark_dialog.h"
#include "pdf_page_organizer_dialog.h"
#include "pdf_merge_dialog.h"
#include "pdf_password_dialog.h"
#include "pdf_repair_dialog.h"
#include "pdf_image_extract_dialog.h"
#include <QStackedWidget>
#include <poppler/qt6/poppler-qt6.h>
#include <poppler/qt6/poppler-annotation.h>
#include <poppler/qt6/poppler-form.h>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QWheelEvent>
#include <QScrollBar>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QSpinBox>
#include <QProcess>
#include <QTimer>
#include <QDir>
#include <QFileInfo>
#include <QApplication>
#include <QClipboard>
#include <QToolTip>
#include <QStandardPaths>
#include <QTextStream>
#include <QFileDialog>
#include <QLineEdit>
#include <QTemporaryFile>
#include <QtGui/QPdfWriter>
#include <QFontDatabase>
#include <QPainter>
#include <QPageSize>
#include <QDateTime>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QDebug>
#include <cmath>


PdfViewer::PdfViewer(QWidget *parent)
    : QWidget(parent)
    , m_splitter(nullptr)
    , m_tocContainer(nullptr)
    , m_lblTocTitle(nullptr)
    , m_btnCloseToc(nullptr)
    , m_tocView(nullptr)
    , m_tocModel(nullptr)
    , m_scrollArea(nullptr)
    , m_pageWidget(nullptr)
    , m_pillContainer(nullptr)
    , m_btnPrevPage(nullptr)
    , m_lblPage(nullptr)
    , m_spinPage(nullptr)
    , m_lblPageCount(nullptr)
    , m_btnNextPage(nullptr)
    , m_hudOpacity(nullptr)
    , m_hudAnim(nullptr)
    , m_hudTimer(nullptr)
    , m_currentPage(0)
    , m_pageCount(0)
    , m_zoomFactor(1.0)
    , m_fitToWidthMode(true)
    , m_rotationDegrees(0)
    , m_zoomToolActive(false)
    , m_hasOutline(false)
    , m_isModified(false)
{
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    // 0. Top Cryptographic Signature Verification Banner (auto-shown when document is digitally signed)
    m_sigBanner = new QWidget(this);
    QHBoxLayout *sigBannerLayout = new QHBoxLayout(m_sigBanner);
    sigBannerLayout->setContentsMargins(12, 6, 12, 6);
    sigBannerLayout->setSpacing(10);

    m_lblSigBannerText = new QLabel(m_sigBanner);
    m_lblSigBannerText->setWordWrap(true);
    sigBannerLayout->addWidget(m_lblSigBannerText, 1);

    m_btnSigBannerDetails = new QPushButton(tr("🔍 Certificate Details"), m_sigBanner);
    m_btnSigBannerDetails->setCursor(Qt::PointingHandCursor);
    connect(m_btnSigBannerDetails, &QPushButton::clicked, this, [this]() {
        openCryptoSignatureDialog(0);
    });
    sigBannerLayout->addWidget(m_btnSigBannerDetails);

    m_btnSigBannerSign = new QPushButton(tr("✍️ Add Signature"), m_sigBanner);
    m_btnSigBannerSign->setCursor(Qt::PointingHandCursor);
    connect(m_btnSigBannerSign, &QPushButton::clicked, this, [this]() {
        openCryptoSignatureDialog(1);
    });
    sigBannerLayout->addWidget(m_btnSigBannerSign);

    m_btnSigBannerClose = new QPushButton(QStringLiteral("✕"), m_sigBanner);
    m_btnSigBannerClose->setFixedSize(22, 22);
    m_btnSigBannerClose->setCursor(Qt::PointingHandCursor);
    connect(m_btnSigBannerClose, &QPushButton::clicked, m_sigBanner, &QWidget::hide);
    sigBannerLayout->addWidget(m_btnSigBannerClose);

    m_sigBanner->hide();
    mainLayout->addWidget(m_sigBanner);

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setHandleWidth(0);

    // 1. Table of Contents (TOC) Sidebar
    m_tocContainer = new QWidget(m_splitter);
    QVBoxLayout *tocLayout = new QVBoxLayout(m_tocContainer);
    tocLayout->setContentsMargins(4, 6, 4, 6);
    tocLayout->setSpacing(4);

    QHBoxLayout *tocHeaderLayout = new QHBoxLayout();
    m_lblTocTitle = new QLabel(tr("📑 Document Outline"), m_tocContainer);
    tocHeaderLayout->addWidget(m_lblTocTitle);
    tocHeaderLayout->addStretch();

    m_btnCloseToc = new QPushButton("✕", m_tocContainer);
    m_btnCloseToc->setFixedSize(20, 20);
    m_btnCloseToc->setFlat(true);
    m_btnCloseToc->setCursor(Qt::PointingHandCursor);
    connect(m_btnCloseToc, &QPushButton::clicked, this, &PdfViewer::toggleTocSidebar);
    tocHeaderLayout->addWidget(m_btnCloseToc);
    tocLayout->addLayout(tocHeaderLayout);

    m_tocView = new QTreeView(m_tocContainer);
    m_tocModel = new QStandardItemModel(this);
    m_tocView->setModel(m_tocModel);
    m_tocView->setHeaderHidden(true);
    m_tocView->setAnimated(true);
    m_tocView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    connect(m_tocView, &QTreeView::clicked, this, &PdfViewer::onTocItemActivated);
    tocLayout->addWidget(m_tocView);

    m_splitter->addWidget(m_tocContainer);
    m_tocContainer->hide(); // Initially hidden until an outline is confirmed

    // 2. Central Stacked Area (Page Scroll Canvas vs. In-Window Page Grid Organizer)
    m_centralStack = new QStackedWidget(m_splitter);

    m_scrollArea = new QScrollArea(m_centralStack);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setLineWidth(0);
    m_scrollArea->setAlignment(Qt::AlignCenter);
    m_scrollArea->setMouseTracking(true);
    if (m_scrollArea->verticalScrollBar()) m_scrollArea->verticalScrollBar()->setSingleStep(48);
    if (m_scrollArea->horizontalScrollBar()) m_scrollArea->horizontalScrollBar()->setSingleStep(48);

    m_pageWidget = new PdfPageWidget(m_scrollArea);
    m_pageWidget->setMouseTracking(true);
    m_scrollArea->setWidget(m_pageWidget);

    connect(m_pageWidget, &PdfPageWidget::selectionChanged, this, [this](bool hasSel) {
        emit selectionChanged(hasSel);
        emit historyChanged();
    });
    if (m_pageWidget->transformBox()) {
        connect(m_pageWidget->transformBox(), &PdfTransformBox::applied, this, &PdfViewer::historyChanged);
        connect(m_pageWidget->transformBox(), &PdfTransformBox::cancelled, this, &PdfViewer::historyChanged);
    }
    connect(m_pageWidget, &PdfPageWidget::copyDocumentRequested, this, [this]() {
        QApplication::clipboard()->setText(extractAllText());
    });
    connect(m_pageWidget, &PdfPageWidget::addStampAnnotationRequested, this, &PdfViewer::onAddStampAnnotation);
    connect(m_pageWidget, &PdfPageWidget::addStampAnnotationsRequested, this, &PdfViewer::onAddStampAnnotations);
    connect(m_pageWidget, &PdfPageWidget::addStampAnnotationsForPageRequested, this, &PdfViewer::onAddStampAnnotationsForPage);
    connect(m_pageWidget, &PdfPageWidget::addTextAnnotationRequested, this, &PdfViewer::onAddTextAnnotation);
    connect(m_pageWidget, &PdfPageWidget::eraseOriginalTextRequested, this, &PdfViewer::onEraseOriginalText);
    connect(m_pageWidget, &PdfPageWidget::inPlaceTextEditStarted, this,
            [this](const QString &text, const QFont &font, const QColor &color, PdfTextBgMode bgMode, const QColor &bgColor) {
        if (m_inPlaceTextEditStartedCallback) {
            m_inPlaceTextEditStartedCallback(text, font, color, bgMode, bgColor);
        }
    });
    connect(m_pageWidget, &PdfPageWidget::inPlaceTextEditFinished, this, [this]() {
        if (m_inPlaceTextEditFinishedCallback) {
            m_inPlaceTextEditFinishedCallback();
        }
    });
    connect(m_pageWidget, &PdfPageWidget::imageEditStarted, this, [this](int scalePercent) {
        if (m_imageEditStartedCallback) {
            m_imageEditStartedCallback(scalePercent);
        }
    });
    connect(m_pageWidget, &PdfPageWidget::imageEditScaleChanged, this, [this](int scalePercent) {
        if (m_imageEditScaleChangedCallback) {
            m_imageEditScaleChangedCallback(scalePercent);
        }
    });
    connect(m_pageWidget, &PdfPageWidget::imageEditFinished, this, [this]() {
        if (m_imageEditFinishedCallback) {
            m_imageEditFinishedCallback();
        }
        if (m_isPlacingSignature) {
            m_isPlacingSignature = false;
            emit quickSignSessionEnded();
        }
    });
    connect(m_pageWidget, &PdfPageWidget::textSelectedForContextualEdit, this, [this](const QString &text, const QFont &font, const QColor &color, bool whiteout) {
        if (m_textSelectedForEditCallback) {
            m_textSelectedForEditCallback(text, font, color, whiteout);
        }
    });
    connect(m_pageWidget, &PdfPageWidget::stampSelectedForContextualEdit, this, [this](const QString &text, const QColor &color, qreal angle, int style, int fontSize) {
        emit stampSelectedForContextualEdit(text, color, angle, style, fontSize);
        if (m_stampSelectedForEditCallback) {
            m_stampSelectedForEditCallback(text, color, angle, style, fontSize);
        }
    });
    connect(m_pageWidget, &PdfPageWidget::insertImageRequested, this, &PdfViewer::openInsertImageDialog);
    connect(m_pageWidget, &PdfPageWidget::snapshotAreaSelected, this, &PdfViewer::onSnapshotAreaSelected);
    connect(m_pageWidget, &PdfPageWidget::cutAreaRequested, this, &PdfViewer::onCutAreaRequested);
    connect(m_pageWidget, &PdfPageWidget::copyAreaRequested, this, &PdfViewer::onCopyAreaRequested);
    connect(m_pageWidget, &PdfPageWidget::scanPageRequested, this, &PdfViewer::scanTextRequested);
    connect(m_pageWidget, &PdfPageWidget::scanAreaRequested, this, &PdfViewer::onScanAreaRequested);
    connect(m_pageWidget, &PdfPageWidget::ocrAreaRequested, this, &PdfViewer::onOcrAreaRequested);
    connect(m_pageWidget, &PdfPageWidget::scanSnippetRequested, this, &PdfViewer::scanSnippetRequested);
    connect(m_pageWidget, &PdfPageWidget::editModeRequested, this, [this]() {
        setEditMode(true);
    });
    connect(m_pageWidget, &PdfPageWidget::formFieldModified, this, &PdfViewer::onFormFieldModified);
    connect(m_pageWidget, &PdfPageWidget::signatureFieldClicked, this, &PdfViewer::openSignatureDialogAt);
    connect(m_pageWidget, &PdfPageWidget::signDocumentRequested, this, [this]() {
        if (!m_isEditMode) {
            emit quickSignRequested();
        } else {
            openSignatureDialog();
        }
    });
    connect(m_pageWidget, &PdfPageWidget::cryptoSignatureRequested, this, [this]() {
        openCryptoSignatureDialog(0);
    });
    connect(m_pageWidget, &PdfPageWidget::undoRequested, this, &PdfViewer::undo);
    connect(m_pageWidget, &PdfPageWidget::redoRequested, this, &PdfViewer::redo);
    connect(m_pageWidget, &PdfPageWidget::zoomWheelRequested, this, [this](const QPoint &pagePos, double factor) {
        QPoint viewportPos = m_scrollArea->viewport()->mapFromGlobal(m_pageWidget->mapToGlobal(pagePos));
        zoomAt(viewportPos, factor);
    });
    connect(m_pageWidget, &PdfPageWidget::activePageChanged, this, [this](int pageIdx) {
        if (pageIdx >= 0 && pageIdx < m_pageCount && pageIdx != m_currentPage) {
            m_currentPage = pageIdx;
            if (m_spinPage && m_spinPage->value() != m_currentPage + 1) {
                QSignalBlocker blocker(m_spinPage);
                m_spinPage->setValue(m_currentPage + 1);
            }
            updateNavButtons();
            emit pageChanged(m_currentPage + 1, m_pageCount);
        }
    });

    m_centralStack->addWidget(m_scrollArea); // index 0: Normal page canvas

    m_pageGridOrganizer = new PdfPageOrganizerWidget(m_centralStack);
    connect(m_pageGridOrganizer, &PdfPageOrganizerWidget::backRequested, this, [this]() {
        hidePageGridOrganizer();
    });
    connect(m_pageGridOrganizer, &PdfPageOrganizerWidget::pageDoubleClicked, this, [this](int pageIdx) {
        hidePageGridOrganizer(pageIdx);
    });
    m_centralStack->addWidget(m_pageGridOrganizer); // index 1: Integrated in-window thumbnail organizer

    m_splitter->addWidget(m_centralStack);

    connect(m_scrollArea->verticalScrollBar(), &QScrollBar::valueChanged, this, &PdfViewer::onVerticalScrollChanged);

    m_scrollArea->viewport()->installEventFilter(this);
    m_pageWidget->installEventFilter(this);
    if (m_pageWidget->transformBox()) {
        m_pageWidget->transformBox()->installEventFilter(this);
    }

    // Give majority width to the document page
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setCollapsible(0, true);
    m_splitter->setCollapsible(1, false);

    mainLayout->addWidget(m_splitter);

    // 3. Floating HUD Overlay Page Navigation Pill (Option 1: auto-hiding capsule pill)
    m_pillContainer = new QWidget(this);
    m_pillContainer->setObjectName(QStringLiteral("PdfPageHud"));
    m_pillContainer->setFixedHeight(34);
    m_pillContainer->setAttribute(Qt::WA_Hover, true);

    QHBoxLayout *pillLayout = new QHBoxLayout(m_pillContainer);
    pillLayout->setContentsMargins(8, 3, 10, 3);
    pillLayout->setSpacing(6);

    m_btnPrevPage = new QToolButton(m_pillContainer);
    m_btnPrevPage->setText("◀");
    m_btnPrevPage->setToolTip(tr("Previous Page (Page Up / Left Arrow)"));
    m_btnPrevPage->setAutoRaise(true);
    m_btnPrevPage->setFixedSize(26, 26);
    m_btnPrevPage->setCursor(Qt::PointingHandCursor);
    connect(m_btnPrevPage, &QToolButton::clicked, this, &PdfViewer::prevPage);

    m_lblPage = new QLabel(tr("Page"), m_pillContainer);

    m_spinPage = new QSpinBox(m_pillContainer);
    m_spinPage->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_spinPage->setRange(1, 1);
    m_spinPage->setValue(1);
    m_spinPage->setAlignment(Qt::AlignCenter);
    m_spinPage->setFixedWidth(46);
    m_spinPage->setFixedHeight(24);
    connect(m_spinPage, &QSpinBox::valueChanged, this, [this](int val) {
        if (val - 1 != m_currentPage) {
            scrollToPage(val - 1);
        }
    });

    m_lblPageCount = new QLabel(tr("of 0"), m_pillContainer);

    m_btnNextPage = new QToolButton(m_pillContainer);
    m_btnNextPage->setText("▶");
    m_btnNextPage->setToolTip(tr("Next Page (Page Down / Right Arrow)"));
    m_btnNextPage->setAutoRaise(true);
    m_btnNextPage->setFixedSize(26, 26);
    m_btnNextPage->setCursor(Qt::PointingHandCursor);
    connect(m_btnNextPage, &QToolButton::clicked, this, &PdfViewer::nextPage);

    pillLayout->addWidget(m_btnPrevPage);
    pillLayout->addWidget(m_lblPage);
    pillLayout->addWidget(m_spinPage);
    pillLayout->addWidget(m_lblPageCount);
    pillLayout->addWidget(m_btnNextPage);

    m_hudOpacity = new QGraphicsOpacityEffect(m_pillContainer);
    m_hudOpacity->setOpacity(0.0);
    m_pillContainer->setGraphicsEffect(m_hudOpacity);
    m_pillContainer->hide();

    m_hudAnim = new QPropertyAnimation(m_hudOpacity, "opacity", this);
    connect(m_hudAnim, &QPropertyAnimation::finished, this, [this]() {
        if (m_hudOpacity && m_hudOpacity->opacity() <= 0.01 && m_pillContainer) {
            m_pillContainer->hide();
        }
    });

    m_hudTimer = new QTimer(this);
    m_hudTimer->setSingleShot(true);
    connect(m_hudTimer, &QTimer::timeout, this, &PdfViewer::hidePageHud);

    m_resizeTimer = new QTimer(this);
    m_resizeTimer->setSingleShot(true);
    connect(m_resizeTimer, &QTimer::timeout, this, [this]() {
        if (m_fitToWidthMode && m_doc) {
            renderCurrentPage(0, true);
        }
    });

    // Connect signals to interface callbacks
    connect(this, &PdfViewer::documentModified, this, [this](bool m) { if (m_docModifiedCallback) m_docModifiedCallback(m); });
    connect(this, &PdfViewer::pageChanged, this, [this](int cur, int tot) { if (m_pageChangedCallback) m_pageChangedCallback(cur - 1, tot); });
    connect(this, &PdfViewer::selectionChanged, this, [this]() { if (m_selectionChangedCallback) m_selectionChangedCallback(); });
    connect(this, &PdfViewer::historyChanged, this, [this]() { if (m_historyChangedCallback) m_historyChangedCallback(); });
    if (m_pageWidget) {
        connect(m_pageWidget, &PdfPageWidget::continuousModeExited, this, [this]() { if (m_continuousModeExitedCallback) m_continuousModeExitedCallback(); });
    }

    // Apply active theme styling
    updateTheme();
}

PdfViewer::~PdfViewer()
{
    disconnect();
    if (m_pageWidget) {
        m_pageWidget->disconnect();
    }
    clearUndoRedoStacks();
    resetDocument();
}


void PdfViewer::loadEmbeddedFonts()
{
    unloadEmbeddedFonts();
    if (!m_doc) return;

    m_tempFontDir = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/bubez_fonts_XXXXXX");
    if (!m_tempFontDir->isValid()) {
        m_tempFontDir.reset();
    }

    const QList<Poppler::FontInfo> fontList = m_doc->fonts();
    int fontIndex = 0;
    for (const auto &fi : fontList) {
        if (fi.isEmbedded()) {
            QByteArray fData = m_doc->fontData(fi);
            if (!fData.isEmpty()) {
                int fontId = -1;
                if (m_tempFontDir) {
                    QString ext = QStringLiteral(".ttf");
                    if (fData.size() >= 4 && fData.startsWith("OTTO")) {
                        ext = QStringLiteral(".otf");
                    } else if (fData.size() >= 4 && fData.startsWith("ttcf")) {
                        ext = QStringLiteral(".ttc");
                    }
                    QString fontFileName = QStringLiteral("font_%1%2").arg(fontIndex++).arg(ext);
                    QString fontFilePath = m_tempFontDir->filePath(fontFileName);
                    QFile fontFile(fontFilePath);
                    if (fontFile.open(QIODevice::WriteOnly)) {
                        fontFile.write(fData);
                        fontFile.close();
                        fontId = QFontDatabase::addApplicationFont(fontFilePath);
                    }
                }
                if (fontId < 0) {
                    fontId = QFontDatabase::addApplicationFontFromData(fData);
                }
                if (fontId >= 0) {
                    m_loadedFontIds.append(fontId);
                }
            }
        }
    }
    m_embeddedFontsLoaded = true;
}

void PdfViewer::scheduleEmbeddedFontsLoad()
{
    m_embeddedFontsLoaded = false;
    const quint64 gen = ++m_fontLoadGen;
    QTimer::singleShot(45, this, [this, gen]() {
        if (gen == m_fontLoadGen && m_doc && !m_embeddedFontsLoaded) {
            loadEmbeddedFonts();
        }
    });
}

void PdfViewer::ensureEmbeddedFontsLoaded()
{
    if (!m_embeddedFontsLoaded && m_doc) {
        loadEmbeddedFonts();
    }
}

void PdfViewer::unloadEmbeddedFonts()
{
    ++m_fontLoadGen;
    m_embeddedFontsLoaded = false;
    for (int id : m_loadedFontIds) {
        QFontDatabase::removeApplicationFont(id);
    }
    m_loadedFontIds.clear();
    m_tempFontDir.reset();
}

void PdfViewer::resetDocument()
{
    unloadEmbeddedFonts();
    if (m_pageWidget) {
        m_pageWidget->clear();
        m_pageWidget->setFilePath(QString());
    }
    m_doc.reset();
    if (!m_extractedP7mTempPath.isEmpty() && QFile::exists(m_extractedP7mTempPath)) {
        QFile::remove(m_extractedP7mTempPath);
        m_extractedP7mTempPath.clear();
    }
    if (!m_activeSnapshotPath.isEmpty() && QFile::exists(m_activeSnapshotPath)) {
        if (!m_undoStack.contains(m_activeSnapshotPath) && !m_redoStack.contains(m_activeSnapshotPath)) {
            QFile::remove(m_activeSnapshotPath);
        }
        m_activeSnapshotPath.clear();
    }
    if (m_centralStack && m_centralStack->currentIndex() == 1) {
        m_centralStack->setCurrentIndex(0);
    }
}

void PdfViewer::updateTheme()
{
    ThemePreset preset = ThemeManager::currentPreset();
    bool isDark = ThemeManager::isDark(preset);

    QString canvasBg;
    if (preset == ThemePreset::ZincGray) {
        canvasBg = QStringLiteral("#343539");
    } else if (preset == ThemePreset::DarkSlate) {
        canvasBg = QStringLiteral("#22262b");
    } else if (preset == ThemePreset::BreezeDark) {
        canvasBg = QStringLiteral("#181b1d");
    } else if (preset == ThemePreset::ModernLight) {
        canvasBg = QStringLiteral("#f5f5f7");
    } else { // BreezeLight
        canvasBg = QStringLiteral("#eff0f1");
    }

    if (m_splitter) {
        m_splitter->setHandleWidth((m_tocContainer && m_tocContainer->isVisible()) ? 2 : 0);
        if (preset == ThemePreset::ZincGray) {
            m_splitter->setStyleSheet("QSplitter::handle { background-color: #505156; }");
        } else if (preset == ThemePreset::ModernLight) {
            m_splitter->setStyleSheet("QSplitter::handle { background-color: #d2d2d7; }");
        } else if (preset == ThemePreset::BreezeLight) {
            m_splitter->setStyleSheet("QSplitter::handle { background-color: #bdc3c7; }");
        } else {
            m_splitter->setStyleSheet("QSplitter::handle { background-color: #3b3b3b; }");
        }
    }

    if (m_tocContainer) {
        if (preset == ThemePreset::ZincGray) {
            m_tocContainer->setStyleSheet("background-color: #2b2c30; border-right: 1px solid #505156;");
        } else if (preset == ThemePreset::ModernLight) {
            m_tocContainer->setStyleSheet("background-color: #f5f5f7; border-right: 1px solid #d2d2d7;");
        } else if (preset == ThemePreset::BreezeLight) {
            m_tocContainer->setStyleSheet("background-color: #eff0f1; border-right: 1px solid #bdc3c7;");
        } else if (preset == ThemePreset::DarkSlate) {
            m_tocContainer->setStyleSheet("background-color: #1e2226; border-right: 1px solid #2d333b;");
        } else {
            m_tocContainer->setStyleSheet("background-color: #1e1e1e; border-right: 1px solid #333333;");
        }
    }

    if (m_lblTocTitle) {
        if (preset == ThemePreset::ZincGray) {
            m_lblTocTitle->setStyleSheet("font-weight: bold; color: #f1f5f9; font-size: 11px;");
        } else if (preset == ThemePreset::ModernLight) {
            m_lblTocTitle->setStyleSheet("font-weight: bold; color: #1d1d1f; font-size: 11px;");
        } else if (preset == ThemePreset::BreezeLight) {
            m_lblTocTitle->setStyleSheet("font-weight: bold; color: #232629; font-size: 11px;");
        } else {
            m_lblTocTitle->setStyleSheet("font-weight: bold; color: #d4d4d4; font-size: 11px;");
        }
    }

    if (m_btnCloseToc) {
        m_btnCloseToc->setStyleSheet(isDark ? "color: #888888; font-size: 10px; border: none; padding: 0;"
                                           : "color: #6e6e73; font-size: 10px; border: none; padding: 0;");
    }

    if (m_tocView) {
        if (preset == ThemePreset::ZincGray) {
            m_tocView->setStyleSheet(
                "QTreeView { background-color: #2b2c30; color: #e2e8f0; border: none; font-size: 12px; }"
                "QTreeView::item { padding: 4px 2px; border-radius: 4px; }"
                "QTreeView::item:hover { background-color: #3e3f44; color: white; }"
                "QTreeView::item:selected { background-color: #0284c7; color: white; }"
            );
        } else if (preset == ThemePreset::ModernLight) {
            m_tocView->setStyleSheet(
                "QTreeView { background-color: #ffffff; color: #1d1d1f; border: none; font-size: 12px; }"
                "QTreeView::item { padding: 4px 2px; border-radius: 4px; }"
                "QTreeView::item:hover { background-color: #f0f0f2; color: #1d1d1f; }"
                "QTreeView::item:selected { background-color: #007aff; color: #ffffff; }"
            );
        } else if (preset == ThemePreset::BreezeLight) {
            m_tocView->setStyleSheet(
                "QTreeView { background-color: #fcfcfc; color: #232629; border: none; font-size: 12px; }"
                "QTreeView::item { padding: 4px 2px; border-radius: 4px; }"
                "QTreeView::item:hover { background-color: #eff0f1; color: #232629; }"
                "QTreeView::item:selected { background-color: #3daee9; color: #ffffff; }"
            );
        } else if (preset == ThemePreset::DarkSlate) {
            m_tocView->setStyleSheet(
                "QTreeView { background-color: #1e2226; color: #cccccc; border: none; font-size: 12px; }"
                "QTreeView::item { padding: 4px 2px; border-radius: 4px; }"
                "QTreeView::item:hover { background-color: #2d333b; color: white; }"
                "QTreeView::item:selected { background-color: #383c42; color: white; }"
            );
        } else {
            m_tocView->setStyleSheet(
                "QTreeView { background-color: #1e1e1e; color: #cccccc; border: none; font-size: 12px; }"
                "QTreeView::item { padding: 4px 2px; border-radius: 4px; }"
                "QTreeView::item:hover { background-color: #2a2d2e; color: white; }"
                "QTreeView::item:selected { background-color: #04395e; color: white; }"
            );
        }
    }

    // Transparent overlay scrollbar so the PDF canvas is 100% seamless without opaque sidebars
    QString overlayScrollStyle = isDark ? QStringLiteral(
        "QScrollBar:vertical {"
        "   background: transparent;"
        "   width: 8px;"
        "   margin: 0px;"
        "   border: none;"
        "}"
        "QScrollBar::handle:vertical {"
        "   background: rgba(255, 255, 255, 0.28);"
        "   min-height: 28px;"
        "   border-radius: 4px;"
        "   margin: 1px;"
        "}"
        "QScrollBar::handle:vertical:hover {"
        "   background: rgba(255, 255, 255, 0.50);"
        "}"
        "QScrollBar::handle:vertical:pressed {"
        "   background: rgba(255, 255, 255, 0.70);"
        "}"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {"
        "   height: 0px;"
        "   background: none;"
        "}"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {"
        "   background: none;"
        "}"
        "QScrollBar:horizontal {"
        "   background: transparent;"
        "   height: 8px;"
        "   margin: 0px;"
        "   border: none;"
        "}"
        "QScrollBar::handle:horizontal {"
        "   background: rgba(255, 255, 255, 0.28);"
        "   min-width: 28px;"
        "   border-radius: 4px;"
        "   margin: 1px;"
        "}"
        "QScrollBar::handle:horizontal:hover {"
        "   background: rgba(255, 255, 255, 0.50);"
        "}"
        "QScrollBar::handle:horizontal:pressed {"
        "   background: rgba(255, 255, 255, 0.70);"
        "}"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal {"
        "   width: 0px;"
        "   background: none;"
        "}"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {"
        "   background: none;"
        "}"
    ) : QStringLiteral(
        "QScrollBar:vertical {"
        "   background: transparent;"
        "   width: 8px;"
        "   margin: 0px;"
        "   border: none;"
        "}"
        "QScrollBar::handle:vertical {"
        "   background: rgba(0, 0, 0, 0.25);"
        "   min-height: 28px;"
        "   border-radius: 4px;"
        "   margin: 1px;"
        "}"
        "QScrollBar::handle:vertical:hover {"
        "   background: rgba(0, 0, 0, 0.45);"
        "}"
        "QScrollBar::handle:vertical:pressed {"
        "   background: rgba(0, 0, 0, 0.65);"
        "}"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {"
        "   height: 0px;"
        "   background: none;"
        "}"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {"
        "   background: none;"
        "}"
        "QScrollBar:horizontal {"
        "   background: transparent;"
        "   height: 8px;"
        "   margin: 0px;"
        "   border: none;"
        "}"
        "QScrollBar::handle:horizontal {"
        "   background: rgba(0, 0, 0, 0.25);"
        "   min-width: 28px;"
        "   border-radius: 4px;"
        "   margin: 1px;"
        "}"
        "QScrollBar::handle:horizontal:hover {"
        "   background: rgba(0, 0, 0, 0.45);"
        "}"
        "QScrollBar::handle:horizontal:pressed {"
        "   background: rgba(0, 0, 0, 0.65);"
        "}"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal {"
        "   width: 0px;"
        "   background: none;"
        "}"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {"
        "   background: none;"
        "}"
    );

    if (m_scrollArea) {
        m_scrollArea->setFrameShape(QFrame::NoFrame);
        m_scrollArea->setLineWidth(0);
        m_scrollArea->setStyleSheet(
            "QScrollArea { background-color: " + canvasBg + "; border: none; }\n" +
            overlayScrollStyle
        );
        if (m_scrollArea->viewport()) {
            QPalette pal = m_scrollArea->viewport()->palette();
            pal.setColor(QPalette::Window, QColor(canvasBg));
            m_scrollArea->viewport()->setPalette(pal);
            m_scrollArea->viewport()->setStyleSheet("background-color: " + canvasBg + "; border: none;");
            m_scrollArea->viewport()->setAutoFillBackground(true);
        }
    }

    // Option 1: Floating semi-transparent HUD capsule pill
    if (m_pillContainer) {
        if (preset == ThemePreset::ModernLight) {
            m_pillContainer->setStyleSheet(
                "QWidget#PdfPageHud { background-color: rgba(255, 255, 255, 0.92); border: 1px solid rgba(0, 0, 0, 0.15); border-radius: 17px; }"
            );
            if (m_btnPrevPage) {
                m_btnPrevPage->setStyleSheet(
                    "QToolButton { color: #1d1d1f; background: transparent; border: none; border-radius: 13px; font-weight: bold; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background-color: rgba(0, 0, 0, 0.08); color: #007aff; }"
                    "QToolButton:pressed { background-color: rgba(0, 0, 0, 0.15); }"
                    "QToolButton:disabled { color: #aeaeb2; }"
                );
            }
            if (m_btnNextPage) {
                m_btnNextPage->setStyleSheet(
                    "QToolButton { color: #1d1d1f; background: transparent; border: none; border-radius: 13px; font-weight: bold; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background-color: rgba(0, 0, 0, 0.08); color: #007aff; }"
                    "QToolButton:pressed { background-color: rgba(0, 0, 0, 0.15); }"
                    "QToolButton:disabled { color: #aeaeb2; }"
                );
            }
            if (m_lblPage) m_lblPage->setStyleSheet("background: transparent; color: #6e6e73; font-size: 11px; font-weight: 500; border: none;");
            if (m_lblPageCount) m_lblPageCount->setStyleSheet("background: transparent; color: #6e6e73; font-size: 11px; font-weight: 500; border: none;");
            if (m_spinPage) {
                m_spinPage->setStyleSheet(
                    "QSpinBox { background-color: #ffffff; color: #1d1d1f; border: 1px solid #d2d2d7; border-radius: 6px; font-size: 12px; font-weight: bold; padding: 1px 2px; }"
                    "QSpinBox:focus { border: 1px solid #007aff; }"
                );
            }
        } else if (preset == ThemePreset::BreezeLight) {
            m_pillContainer->setStyleSheet(
                "QWidget#PdfPageHud { background-color: rgba(252, 252, 252, 0.92); border: 1px solid rgba(0, 0, 0, 0.15); border-radius: 17px; }"
            );
            if (m_btnPrevPage) {
                m_btnPrevPage->setStyleSheet(
                    "QToolButton { color: #232629; background: transparent; border: none; border-radius: 13px; font-weight: bold; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background-color: rgba(0, 0, 0, 0.08); color: #3daee9; }"
                    "QToolButton:pressed { background-color: rgba(0, 0, 0, 0.15); }"
                    "QToolButton:disabled { color: #a5adb5; }"
                );
            }
            if (m_btnNextPage) {
                m_btnNextPage->setStyleSheet(
                    "QToolButton { color: #232629; background: transparent; border: none; border-radius: 13px; font-weight: bold; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background-color: rgba(0, 0, 0, 0.08); color: #3daee9; }"
                    "QToolButton:pressed { background-color: rgba(0, 0, 0, 0.15); }"
                    "QToolButton:disabled { color: #a5adb5; }"
                );
            }
            if (m_lblPage) m_lblPage->setStyleSheet("background: transparent; color: #626569; font-size: 11px; font-weight: 500; border: none;");
            if (m_lblPageCount) m_lblPageCount->setStyleSheet("background: transparent; color: #626569; font-size: 11px; font-weight: 500; border: none;");
            if (m_spinPage) {
                m_spinPage->setStyleSheet(
                    "QSpinBox { background-color: #fcfcfc; color: #232629; border: 1px solid #bdc3c7; border-radius: 6px; font-size: 12px; font-weight: bold; padding: 1px 2px; }"
                    "QSpinBox:focus { border: 1px solid #3daee9; }"
                );
            }
        } else if (preset == ThemePreset::ZincGray) {
            m_pillContainer->setStyleSheet(
                "QWidget#PdfPageHud { background-color: rgba(54, 55, 59, 0.94); border: 1px solid rgba(255, 255, 255, 0.20); border-radius: 17px; }"
            );
            if (m_btnPrevPage) {
                m_btnPrevPage->setStyleSheet(
                    "QToolButton { color: #eff0f1; background: transparent; border: none; border-radius: 13px; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background: rgba(255, 255, 255, 0.15); color: #38bdf8; }"
                    "QToolButton:pressed { background: rgba(255, 255, 255, 0.25); }"
                    "QToolButton:disabled { color: #727379; }"
                );
            }
            if (m_btnNextPage) {
                m_btnNextPage->setStyleSheet(
                    "QToolButton { color: #eff0f1; background: transparent; border: none; border-radius: 13px; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background: rgba(255, 255, 255, 0.15); color: #38bdf8; }"
                    "QToolButton:pressed { background: rgba(255, 255, 255, 0.25); }"
                    "QToolButton:disabled { color: #727379; }"
                );
            }
            if (m_lblPage) m_lblPage->setStyleSheet("background: transparent; color: #a1a1aa; font-size: 11px; font-weight: 500; border: none;");
            if (m_lblPageCount) m_lblPageCount->setStyleSheet("background: transparent; color: #a1a1aa; font-size: 11px; font-weight: 500; border: none;");
            if (m_spinPage) {
                m_spinPage->setStyleSheet(
                    "QSpinBox { background: rgba(43, 44, 48, 0.90); color: #f8fafc; border: 1px solid rgba(255, 255, 255, 0.20); border-radius: 6px; font-size: 12px; font-weight: bold; padding: 1px 2px; }"
                    "QSpinBox:focus { border: 1px solid #38bdf8; }"
                );
            }
        } else if (preset == ThemePreset::DarkSlate) {
            m_pillContainer->setStyleSheet(
                "QWidget#PdfPageHud { background-color: rgba(22, 27, 34, 0.88); border: 1px solid rgba(255, 255, 255, 0.12); border-radius: 17px; }"
            );
            if (m_btnPrevPage) {
                m_btnPrevPage->setStyleSheet(
                    "QToolButton { color: #c9d1d9; background: transparent; border: none; border-radius: 13px; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background: rgba(255, 255, 255, 0.12); color: #58a6ff; }"
                    "QToolButton:pressed { background: rgba(255, 255, 255, 0.20); }"
                    "QToolButton:disabled { color: #484f58; }"
                );
            }
            if (m_btnNextPage) {
                m_btnNextPage->setStyleSheet(
                    "QToolButton { color: #c9d1d9; background: transparent; border: none; border-radius: 13px; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background: rgba(255, 255, 255, 0.12); color: #58a6ff; }"
                    "QToolButton:pressed { background: rgba(255, 255, 255, 0.20); }"
                    "QToolButton:disabled { color: #484f58; }"
                );
            }
            if (m_lblPage) m_lblPage->setStyleSheet("background: transparent; color: #8b949e; font-size: 11px; font-weight: 500; border: none;");
            if (m_lblPageCount) m_lblPageCount->setStyleSheet("background: transparent; color: #8b949e; font-size: 11px; font-weight: 500; border: none;");
            if (m_spinPage) {
                m_spinPage->setStyleSheet(
                    "QSpinBox { background: rgba(13, 17, 23, 0.80); color: #f0f6fc; border: 1px solid rgba(255, 255, 255, 0.15); border-radius: 6px; font-size: 12px; font-weight: bold; padding: 1px 2px; }"
                    "QSpinBox:focus { border: 1px solid #58a6ff; }"
                );
            }
        } else { // BreezeDark
            m_pillContainer->setStyleSheet(
                "QWidget#PdfPageHud { background-color: rgba(24, 27, 29, 0.88); border: 1px solid rgba(255, 255, 255, 0.12); border-radius: 17px; }"
            );
            if (m_btnPrevPage) {
                m_btnPrevPage->setStyleSheet(
                    "QToolButton { color: #eff0f1; background: transparent; border: none; border-radius: 13px; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background: rgba(255, 255, 255, 0.12); color: #3daee9; }"
                    "QToolButton:pressed { background: rgba(255, 255, 255, 0.20); }"
                    "QToolButton:disabled { color: #555a5f; }"
                );
            }
            if (m_btnNextPage) {
                m_btnNextPage->setStyleSheet(
                    "QToolButton { color: #eff0f1; background: transparent; border: none; border-radius: 13px; font-size: 11px; padding: 0px; }"
                    "QToolButton:hover { background: rgba(255, 255, 255, 0.12); color: #3daee9; }"
                    "QToolButton:pressed { background: rgba(255, 255, 255, 0.20); }"
                    "QToolButton:disabled { color: #555a5f; }"
                );
            }
            if (m_lblPage) m_lblPage->setStyleSheet("background: transparent; color: #bdc3c7; font-size: 11px; font-weight: 500; border: none;");
            if (m_lblPageCount) m_lblPageCount->setStyleSheet("background: transparent; color: #bdc3c7; font-size: 11px; font-weight: 500; border: none;");
            if (m_spinPage) {
                m_spinPage->setStyleSheet(
                    "QSpinBox { background: rgba(27, 30, 32, 0.80); color: #eff0f1; border: 1px solid rgba(255, 255, 255, 0.15); border-radius: 6px; font-size: 12px; font-weight: bold; padding: 1px 2px; }"
                    "QSpinBox:focus { border: 1px solid #3daee9; }"
                );
            }
        }
    }

    if (m_pageWidget) {
        m_pageWidget->updateTheme();
    }

    updateHudPosition();
}

bool PdfViewer::loadFile(const QString &filePath, bool preserveHistory)
{
    const QString targetPath = filePath;
    QList<QString> savedUndo;
    QList<QString> savedRedo;
    if (preserveHistory) {
        savedUndo = m_undoStack;
        savedRedo = m_redoStack;
        m_undoStack.clear();
        m_redoStack.clear();
    }

    const QString preloadedPwd = m_nextLoadPassword;
    m_nextLoadPassword.clear();

    clear();
    m_lastLoadCancelledByUser = false;
    if (preserveHistory) {
        m_undoStack = savedUndo;
        m_redoStack = savedRedo;
    }

    m_filePath = targetPath;
    QString popplerLoadPath = targetPath;

    // If this is a CAdES .pdf.p7m / .p7m envelope, extract the inner PDF to a temporary file
    if (targetPath.endsWith(QStringLiteral(".p7m"), Qt::CaseInsensitive)) {
        QTemporaryFile tmpPdf(QDir::tempPath() + QStringLiteral("/bubez_p7m_XXXXXX.pdf"));
        tmpPdf.setAutoRemove(false);
        if (!tmpPdf.open()) {
            resetDocument();
            return false;
        }
        m_extractedP7mTempPath = tmpPdf.fileName();
        tmpPdf.close();

        QString errMsg;
        if (!PdfDocumentOps::extractPdfFromP7m(targetPath, m_extractedP7mTempPath, &errMsg)) {
            resetDocument();
            return false;
        }
        popplerLoadPath = m_extractedP7mTempPath;
    }

    m_doc = Poppler::Document::load(popplerLoadPath);
    if (!m_doc) {
        resetDocument();
        return false;
    }

    auto tryUnlockWithPassword = [this](const QString &pwd) -> bool {
        // Note: Poppler::Document::unlock() returns false on success (true if still locked).
        const QByteArray pwdUtf8 = pwd.toUtf8();
        if (!m_doc->unlock(pwdUtf8, pwdUtf8) || !m_doc->isLocked()) {
            return true;
        }
        // Fallback to Latin-1 for legacy PDF 1.4/1.6 (RC4/AES-128) passwords with non-ASCII chars
        const QByteArray pwdLatin1 = pwd.toLatin1();
        if (pwdLatin1 != pwdUtf8 && (!m_doc->unlock(pwdLatin1, pwdLatin1) || !m_doc->isLocked())) {
            return true;
        }
        return false;
    };

    if (m_doc->isLocked() && !preloadedPwd.isEmpty()) {
        if (tryUnlockWithPassword(preloadedPwd)) {
            m_activePassword = preloadedPwd;
        }
    }

    if (m_doc->isLocked()) {
        PdfPasswordPromptDialog dlg(QFileInfo(targetPath).fileName(), this);
        while (m_doc->isLocked()) {
            if (dlg.exec() != QDialog::Accepted) {
                // User cancelled password entry
                resetDocument();
                m_lastLoadCancelledByUser = true;
                return false;
            }
            const QString password = dlg.password();
            if (tryUnlockWithPassword(password)) {
                m_activePassword = password;
                break;
            }
            dlg.setErrorMessage(tr("The password you entered is incorrect. Please try again."));
        }
    }

    // Set render hints for crisp text rendering
    m_doc->setRenderHint(Poppler::Document::Antialiasing, true);
    m_doc->setRenderHint(Poppler::Document::TextAntialiasing, true);
    m_doc->setRenderHint(Poppler::Document::ThinLineSolid, true);
    if (m_pageWidget) {
        m_pageWidget->setFilePath(currentDocumentSourcePath());
    }

    m_pageCount = m_doc->numPages();
    m_currentPage = 0;
    m_zoomFactor = 1.0;
    m_fitToWidthMode = true;
    m_rotationDegrees = 0;
    toggleZoomTool(false);

    populateOutline();
    fitToWidth();
    updateNavButtons();
    scheduleSignatureBannerVerification();
    emit pageChanged(m_currentPage + 1, m_pageCount);
    m_isModified = false;
    emit documentModified(false);
    return true;
}

bool PdfViewer::loadDocument(std::unique_ptr<Poppler::Document> doc, const QString &filePath, const QImage &initialPageImage)
{
    Q_UNUSED(initialPageImage);
    clear();

    m_filePath = filePath;
    m_doc = std::move(doc);
    if (!m_doc || m_doc->isLocked()) {
        resetDocument();
        return false;
    }

    m_doc->setRenderHint(Poppler::Document::Antialiasing, true);
    m_doc->setRenderHint(Poppler::Document::TextAntialiasing, true);
    m_doc->setRenderHint(Poppler::Document::ThinLineSolid, true);

    m_pageCount = m_doc->numPages();
    m_currentPage = 0;
    m_zoomFactor = 1.0;
    m_fitToWidthMode = true;
    m_rotationDegrees = 0;
    toggleZoomTool(false);
    m_zoomToolActive = false;

    populateOutline();
    fitToWidth();
    updateNavButtons();
    scheduleSignatureBannerVerification();

    m_isModified = false;
    emit documentModified(false);
    emit pageChanged(m_currentPage + 1, m_pageCount);
    return true;
}

void PdfViewer::clear()
{
    ++m_sigVerifyGen;
    m_activePassword.clear();
    m_cachedSignatures.clear();
    m_signaturesVerified = false;
    clearSearch();
    resetDocument();
    if (m_sigBanner) {
        m_sigBanner->hide();
    }
    m_filePath.clear();
    m_currentPage = 0;
    m_pageCount = 0;
    m_zoomFactor = 1.0;
    m_hasOutline = false;
    m_isModified = false;
    m_tocModel->clear();
    m_tocContainer->hide();
    clearUndoRedoStacks();
    if (m_spinPage) {
        QSignalBlocker blocker(m_spinPage);
        m_spinPage->setRange(1, 1);
        m_spinPage->setValue(1);
    }
    updateNavButtons();
    emit outlineAvailabilityChanged(false);
    emit selectionChanged(false);
    emit documentModified(false);
}

QSize PdfViewer::pageSize() const
{
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) {
        return QSize();
    }
    std::unique_ptr<Poppler::Page> page(m_doc->page(m_currentPage));
    if (!page) return QSize();
    return page->pageSize();
}

QImage PdfViewer::renderPageForOcr(int pageIndex, int dpi) const
{
    if (!m_doc || pageIndex < 0 || pageIndex >= m_pageCount) {
        return QImage();
    }
    std::unique_ptr<Poppler::Page> page(m_doc->page(pageIndex));
    if (!page) return QImage();

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    return page->renderToImage(dpi, dpi, -1, -1, -1, -1, r);
}

QImage PdfViewer::renderCurrentPageForOcr(int dpi) const
{
    return renderPageForOcr(m_currentPage, dpi);
}

void PdfViewer::renderCurrentPage(int /*transitionDirection*/, bool preserveScroll)
{
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) {
        m_pageWidget->clear();
        updateNavButtons();
        return;
    }

    int savedScrollX = (m_scrollArea && m_scrollArea->horizontalScrollBar()) ? m_scrollArea->horizontalScrollBar()->value() : 0;
    int savedScrollY = (m_scrollArea && m_scrollArea->verticalScrollBar()) ? m_scrollArea->verticalScrollBar()->value() : 0;
    int savedPage = (m_pageWidget && m_pageWidget->activePage() >= 0) ? m_pageWidget->activePage() : m_currentPage;
    m_currentPage = savedPage;

    // Block scrollbar signals while rebuilding layouts to avoid triggering spurious onVerticalScrollChanged(0)
    std::unique_ptr<QSignalBlocker> blockV;
    std::unique_ptr<QSignalBlocker> blockH;
    if (m_scrollArea) {
        if (m_scrollArea->verticalScrollBar()) {
            blockV = std::make_unique<QSignalBlocker>(m_scrollArea->verticalScrollBar());
        }
        if (m_scrollArea->horizontalScrollBar()) {
            blockH = std::make_unique<QSignalBlocker>(m_scrollArea->horizontalScrollBar());
        }
    }

    int availWidth = m_scrollArea ? std::max(120, m_scrollArea->viewport()->width() - 48) : 600;
    bool fitWidth = m_fitToWidthMode;
    m_pageWidget->setDocument(m_doc.get(), m_zoomFactor, fitWidth, m_rotationDegrees, availWidth);
    QString activePath = (!m_activeSnapshotPath.isEmpty() && QFile::exists(m_activeSnapshotPath)) ? m_activeSnapshotPath : m_filePath;
    m_pageWidget->setFilePath(activePath);
    m_pageWidget->setActivePage(savedPage);

    if (preserveScroll && m_scrollArea) {
        if (savedScrollY <= 0 && savedPage > 0) {
            int pageTop = m_pageWidget->pageTopY(savedPage);
            if (pageTop > 0) savedScrollY = pageTop - 8;
        }
        if (m_scrollArea->horizontalScrollBar()) {
            m_scrollArea->horizontalScrollBar()->setValue(savedScrollX);
        }
        if (m_scrollArea->verticalScrollBar()) {
            m_scrollArea->verticalScrollBar()->setValue(savedScrollY);
        }
    }

    updateNavButtons();
}

void PdfViewer::populateOutline()
{
    m_tocModel->clear();
    if (!m_doc) {
        m_hasOutline = false;
        m_tocContainer->hide();
        emit outlineAvailabilityChanged(false);
        return;
    }

    QVector<Poppler::OutlineItem> rootItems = m_doc->outline();
    if (rootItems.isEmpty()) {
        m_hasOutline = false;
        m_tocContainer->hide();
        emit outlineAvailabilityChanged(false);
        return;
    }

    m_hasOutline = true;
    buildOutlineBranch(m_tocModel->invisibleRootItem(), rootItems);
    emit outlineAvailabilityChanged(true);
}

void PdfViewer::buildOutlineBranch(QStandardItem *parentItem, const QVector<Poppler::OutlineItem> &items)
{
    for (const auto &item : items) {
        if (item.isNull()) continue;

        QStandardItem *treeItem = new QStandardItem(item.name());
        auto dest = item.destination();
        if (dest) {
            // Save target page number (1-based) in user role data
            treeItem->setData(dest->pageNumber(), Qt::UserRole);
        }

        parentItem->appendRow(treeItem);

        if (item.hasChildren()) {
            buildOutlineBranch(treeItem, item.children());
        }
    }
}

void PdfViewer::onTocItemActivated(const QModelIndex &index)
{
    if (!index.isValid()) return;
    QVariant pageVar = index.data(Qt::UserRole);
    if (pageVar.isValid()) {
        int pageNum = pageVar.toInt();
        if (pageNum >= 1 && pageNum <= m_pageCount) {
            setPage(pageNum - 1);
        }
    }
}

bool PdfViewer::isTocVisible() const
{
    return m_tocContainer && m_tocContainer->isVisible();
}

void PdfViewer::toggleTocSidebar()
{
    if (!m_tocContainer) return;
    setTocVisible(!m_tocContainer->isVisible());
}

void PdfViewer::setTocVisible(bool visible)
{
    if (!m_tocContainer) return;
    if (visible && !m_hasOutline) {
        // Document has no outline
        return;
    }

    m_tocContainer->setVisible(visible);
    if (m_splitter) {
        m_splitter->setHandleWidth(visible ? 2 : 0);
    }
    if (visible) {
        // Set reasonable sidebar width ratio
        QList<int> sizes = m_splitter->sizes();
        if (sizes.size() >= 2 && sizes[0] < 50) {
            sizes[0] = 220;
            sizes[1] = std::max(300, sizes[1] - 220);
            m_splitter->setSizes(sizes);
        }
        m_tocView->expandAll();
    }
    updateHudPosition();
}

void PdfViewer::copySelectedText()
{
    if (m_pageWidget) {
        m_pageWidget->copySelectionToClipboard();
    }
}

void PdfViewer::cutSelectedText()
{
    if (m_pageWidget) {
        if (m_pageWidget->hasAreaSelection()) {
            m_pageWidget->cutSelectedArea();
        } else {
            m_pageWidget->cutSelection();
        }
    }
}

void PdfViewer::pasteText()
{
    if (m_pageWidget) {
        m_pageWidget->pasteFromClipboard();
    }
}

bool PdfViewer::hasTextSelection() const
{
    return m_pageWidget && m_pageWidget->hasSelection();
}

QString PdfViewer::selectedText() const
{
    return m_pageWidget ? m_pageWidget->selectedText() : QString();
}

void PdfViewer::editSelectedTextWithWhiteout()
{
    if (m_pageWidget) {
        m_pageWidget->editSelectedTextWithWhiteout();
    }
}

bool PdfViewer::hasAreaSelection() const
{
    return m_pageWidget && m_pageWidget->hasAreaSelection();
}

void PdfViewer::startSelectArea()
{
    if (m_pageWidget) {
        m_pageWidget->startSelectArea();
    }
}

int PdfViewer::extractEmbeddedImages(const QString &targetDir)
{
    return PdfDocumentOps::extractEmbeddedImages(currentDocumentSourcePath(), targetDir, m_activePassword);
}


void PdfViewer::rotateClockwise()
{
    m_rotationDegrees = (m_rotationDegrees + 90) % 360;
    renderCurrentPage();
    setModified(true);
}

void PdfViewer::rotateCounterClockwise()
{
    m_rotationDegrees = (m_rotationDegrees + 270) % 360;
    renderCurrentPage();
    setModified(true);
}

void PdfViewer::prepareForManualZoom()
{
    if (m_fitToWidthMode && m_doc && m_currentPage >= 0 && m_currentPage < m_pageCount) {
        std::unique_ptr<Poppler::Page> page(m_doc->page(m_currentPage));
        if (page) {
            QSize originalSize = page->pageSize();
            int availWidth = m_scrollArea->viewport()->width() - 40;
            if (availWidth > 100 && originalSize.width() > 0) {
                double targetDpi = (static_cast<double>(availWidth) / originalSize.width()) * 72.0;
                m_zoomFactor = targetDpi / 96.0;
            }
        }
        m_fitToWidthMode = false;
    }
}

void PdfViewer::zoomAt(const QPoint &viewportPos, double factor)
{
    if (!m_doc || m_currentPage < 0 || m_currentPage >= m_pageCount) return;
    prepareForManualZoom();
    m_fitToWidthMode = false;

    QPoint widgetPos = m_pageWidget->mapFrom(m_scrollArea->viewport(), viewportPos);
    int pageIdx = m_pageWidget->pageIndexAtPos(widgetPos);
    QRect pageR = (pageIdx >= 0) ? m_pageWidget->pageRect(pageIdx) : QRect();

    double pageRelX = 0.5;
    double pageRelY = 0.5;
    if (pageR.isValid() && pageR.width() > 0 && pageR.height() > 0) {
        pageRelX = qBound(0.0, static_cast<double>(widgetPos.x() - pageR.x()) / pageR.width(), 1.0);
        pageRelY = qBound(0.0, static_cast<double>(widgetPos.y() - pageR.y()) / pageR.height(), 1.0);
    } else if (m_pageWidget->width() > 0 && m_pageWidget->height() > 0) {
        pageRelX = qBound(0.0, static_cast<double>(widgetPos.x()) / m_pageWidget->width(), 1.0);
        pageRelY = qBound(0.0, static_cast<double>(widgetPos.y()) / m_pageWidget->height(), 1.0);
    }

    m_zoomFactor = std::max(0.2, std::min(6.0, m_zoomFactor * factor));
    const int availWidth = m_scrollArea ? std::max(120, m_scrollArea->viewport()->width() - 48) : 600;
    if (!m_pageWidget || !m_pageWidget->fastRescaleForZoom(m_zoomFactor, m_fitToWidthMode, availWidth)) {
        renderCurrentPage();
    }

    QRect newPageR = (pageIdx >= 0) ? m_pageWidget->pageRect(pageIdx) : QRect();
    int targetX = (newPageR.isValid() && newPageR.width() > 0)
                      ? newPageR.x() + qRound(pageRelX * newPageR.width())
                      : qRound(pageRelX * m_pageWidget->width());
    int targetY = (newPageR.isValid() && newPageR.height() > 0)
                      ? newPageR.y() + qRound(pageRelY * newPageR.height())
                      : qRound(pageRelY * m_pageWidget->height());

    int newX = targetX - viewportPos.x();
    int newY = targetY - viewportPos.y();

    m_scrollArea->horizontalScrollBar()->setValue(newX);
    m_scrollArea->verticalScrollBar()->setValue(newY);

    emit zoomChanged(m_zoomFactor);
    if (m_zoomChangedCallback) {
        m_zoomChangedCallback(m_zoomFactor);
    }
}

void PdfViewer::toggleZoomTool(bool active)
{
    m_zoomToolActive = active;
    if (m_pageWidget) {
        m_pageWidget->setToolMode(m_zoomToolActive ? PdfToolMode::Hand : PdfToolMode::SelectText);
    }
    if (m_scrollArea && m_scrollArea->viewport()) {
        if (m_zoomToolActive) {
            m_scrollArea->viewport()->setCursor(Qt::OpenHandCursor);
        } else {
            m_scrollArea->viewport()->unsetCursor();
        }
    }
}

bool PdfViewer::isZoomToolActive() const
{
    return m_pageWidget ? (m_pageWidget->toolMode() == PdfToolMode::Hand) : m_zoomToolActive;
}


void PdfViewer::nextPage()
{
    if (!m_doc || m_currentPage >= m_pageCount - 1) return;
    scrollToPage(m_currentPage + 1);
}

void PdfViewer::prevPage()
{
    if (!m_doc || m_currentPage <= 0) return;
    scrollToPage(m_currentPage - 1);
}

void PdfViewer::setPage(int page)
{
    scrollToPage(page);
}

void PdfViewer::scrollToPage(int pageIndex)
{
    if (!m_doc || pageIndex < 0 || pageIndex >= m_pageCount || !m_pageWidget) return;

    m_currentPage = pageIndex;
    m_pageWidget->setActivePage(pageIndex);

    int topY = m_pageWidget->pageTopY(pageIndex);
    if (topY >= 0 && m_scrollArea && m_scrollArea->verticalScrollBar()) {
        m_scrollArea->verticalScrollBar()->setValue(topY - 8);
    }

    if (m_spinPage && m_spinPage->value() != m_currentPage + 1) {
        QSignalBlocker blocker(m_spinPage);
        m_spinPage->setValue(m_currentPage + 1);
    }
    updateNavButtons();
    showPageHud();
    emit pageChanged(m_currentPage + 1, m_pageCount);
}

void PdfViewer::onVerticalScrollChanged(int /*value*/)
{
    showPageHud();
    if (!m_doc || m_pageCount <= 0 || !m_pageWidget || !m_scrollArea) return;

    int vpCenterY = m_scrollArea->verticalScrollBar()->value() + m_scrollArea->viewport()->height() / 3;
    int pageIdx = m_pageWidget->pageIndexAtY(vpCenterY);
    if (pageIdx >= 0 && pageIdx < m_pageCount && pageIdx != m_currentPage) {
        m_currentPage = pageIdx;
        m_pageWidget->setActivePage(pageIdx);

        if (m_spinPage && m_spinPage->value() != m_currentPage + 1) {
            QSignalBlocker blocker(m_spinPage);
            m_spinPage->setValue(m_currentPage + 1);
        }
        updateNavButtons();
        emit pageChanged(m_currentPage + 1, m_pageCount);
    }
}

void PdfViewer::updateNavButtons()
{
    if (m_btnPrevPage) {
        m_btnPrevPage->setEnabled(m_pageCount > 1 && m_currentPage > 0);
    }
    if (m_btnNextPage) {
        m_btnNextPage->setEnabled(m_pageCount > 1 && m_currentPage < m_pageCount - 1);
    }
    if (m_spinPage) {
        m_spinPage->setEnabled(m_pageCount > 0);
        m_spinPage->setRange(1, std::max(1, m_pageCount));
        if (m_spinPage->value() != m_currentPage + 1) {
            QSignalBlocker blocker(m_spinPage);
            m_spinPage->setValue(m_currentPage + 1);
        }
    }
    if (m_lblPageCount) {
        m_lblPageCount->setText(tr("of %1").arg(m_pageCount));
    }
    if (m_pageCount <= 1) {
        if (m_pillContainer) m_pillContainer->hide();
    } else {
        updateHudPosition();
    }
}

void PdfViewer::zoomIn()
{
    if (m_scrollArea && m_scrollArea->viewport()) {
        const QPoint center(m_scrollArea->viewport()->width() / 2, m_scrollArea->viewport()->height() / 2);
        zoomAt(center, 1.25);
        return;
    }
    prepareForManualZoom();
    m_fitToWidthMode = false;
    m_zoomFactor = std::min(5.0, m_zoomFactor * 1.25);
    const int availWidth = m_scrollArea ? std::max(120, m_scrollArea->viewport()->width() - 48) : 600;
    if (!m_pageWidget || !m_pageWidget->fastRescaleForZoom(m_zoomFactor, m_fitToWidthMode, availWidth)) {
        renderCurrentPage();
    }
    emit zoomChanged(m_zoomFactor);
    if (m_zoomChangedCallback) m_zoomChangedCallback(m_zoomFactor);
}

void PdfViewer::zoomOut()
{
    if (m_scrollArea && m_scrollArea->viewport()) {
        const QPoint center(m_scrollArea->viewport()->width() / 2, m_scrollArea->viewport()->height() / 2);
        zoomAt(center, 1.0 / 1.25);
        return;
    }
    prepareForManualZoom();
    m_fitToWidthMode = false;
    m_zoomFactor = std::max(0.2, m_zoomFactor / 1.25);
    const int availWidth = m_scrollArea ? std::max(120, m_scrollArea->viewport()->width() - 48) : 600;
    if (!m_pageWidget || !m_pageWidget->fastRescaleForZoom(m_zoomFactor, m_fitToWidthMode, availWidth)) {
        renderCurrentPage();
    }
    emit zoomChanged(m_zoomFactor);
    if (m_zoomChangedCallback) m_zoomChangedCallback(m_zoomFactor);
}

void PdfViewer::resetZoom()
{
    setZoomFactor(1.0);
}

void PdfViewer::fitToWidth()
{
    m_fitToWidthMode = true;
    m_zoomFactor = 1.0;
    renderCurrentPage();
    emit zoomChanged(m_zoomFactor);
    if (m_zoomChangedCallback) m_zoomChangedCallback(m_zoomFactor);
}

void PdfViewer::fitToPage()
{
    m_fitToWidthMode = false;
    if (m_doc && m_currentPage >= 0 && m_currentPage < m_pageCount) {
        std::unique_ptr<Poppler::Page> page(m_doc->page(m_currentPage));
        if (page) {
            QSize pSize = page->pageSize();
            int availW = m_scrollArea ? std::max(120, m_scrollArea->viewport()->width() - 48) : 600;
            int availH = m_scrollArea ? std::max(120, m_scrollArea->viewport()->height() - 48) : 600;
            if (pSize.width() > 0 && pSize.height() > 0) {
                double targetDpiW = (static_cast<double>(availW) / pSize.width()) * 72.0;
                double targetDpiH = (static_cast<double>(availH) / pSize.height()) * 72.0;
                double minDpi = std::min(targetDpiW, targetDpiH);
                m_zoomFactor = std::clamp(minDpi / 96.0, 0.2, 5.0);
            }
        }
    }
    renderCurrentPage();
    emit zoomChanged(m_zoomFactor);
    if (m_zoomChangedCallback) m_zoomChangedCallback(m_zoomFactor);
}

void PdfViewer::setZoomFactor(double factor)
{
    prepareForManualZoom();
    const double clamped = std::clamp(factor, 0.2, 5.0);
    if (m_scrollArea && m_scrollArea->viewport() && m_zoomFactor > 0.01) {
        const QPoint center(m_scrollArea->viewport()->width() / 2, m_scrollArea->viewport()->height() / 2);
        zoomAt(center, clamped / m_zoomFactor);
        return;
    }
    m_fitToWidthMode = false;
    m_zoomFactor = clamped;
    const int availWidth = m_scrollArea ? std::max(120, m_scrollArea->viewport()->width() - 48) : 600;
    if (!m_pageWidget || !m_pageWidget->fastRescaleForZoom(m_zoomFactor, m_fitToWidthMode, availWidth)) {
        renderCurrentPage();
    }
    emit zoomChanged(m_zoomFactor);
    if (m_zoomChangedCallback) m_zoomChangedCallback(m_zoomFactor);
}

void PdfViewer::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateHudPosition();
    if (m_fitToWidthMode && m_doc && m_pageWidget && m_scrollArea) {
        // Stage 1 (0 ms, synchronous): immediately rescale page layout using cached pixmaps
        // so the PDF tracks window / fullscreen transitions in the exact same frame with zero lag.
        QScrollBar *vbar = m_scrollArea->verticalScrollBar();
        const double scrollRatio = (vbar && vbar->maximum() > 0)
            ? static_cast<double>(vbar->value()) / static_cast<double>(vbar->maximum())
            : 0.0;

        const int availWidth = std::max(120, m_scrollArea->viewport()->width() - 48);
        {
            std::unique_ptr<QSignalBlocker> blockV;
            if (vbar) blockV = std::make_unique<QSignalBlocker>(vbar);
            m_pageWidget->fastRescaleForWidth(availWidth);
            if (vbar && vbar->maximum() > 0) {
                vbar->setValue(qRound(scrollRatio * vbar->maximum()));
            }
        }

        // Stage 2 (debounced 65 ms): re-render crisp native DPI via Poppler once resize settles
        if (m_resizeTimer) {
            m_resizeTimer->start(65);
        }
    }
}

void PdfViewer::updateHudPosition()
{
    if (!m_pillContainer) return;
    if (isPageGridOrganizerActive()) {
        m_pillContainer->hide();
        return;
    }
    m_pillContainer->adjustSize();
    int w = m_pillContainer->width();
    int h = m_pillContainer->height();
    int centralX = m_centralStack ? m_centralStack->x() : (m_scrollArea ? m_scrollArea->x() : 0);
    int centralW = m_centralStack ? m_centralStack->width() : (m_scrollArea ? m_scrollArea->width() : width());
    int x = centralX + (centralW - w) / 2;
    int y = height() - h - 16;
    m_pillContainer->move(x, y);
    m_pillContainer->raise();
}

void PdfViewer::showPageHud()
{
    if (m_pageCount <= 1 || !m_pillContainer || isPageGridOrganizerActive()) {
        if (m_pillContainer && !m_pillContainer->isHidden()) {
            m_pillContainer->hide();
        }
        return;
    }

    updateHudPosition();
    if (m_pillContainer->isHidden()) {
        m_pillContainer->show();
    }
    m_pillContainer->raise();

    if (m_hudAnim) {
        m_hudAnim->stop();
        m_hudAnim->setDuration(160);
        m_hudAnim->setStartValue(m_hudOpacity ? m_hudOpacity->opacity() : 0.0);
        m_hudAnim->setEndValue(1.0);
        m_hudAnim->start();
    } else if (m_hudOpacity) {
        m_hudOpacity->setOpacity(1.0);
    }

    if (m_hudTimer) {
        m_hudTimer->start(2200);
    }
}

void PdfViewer::hidePageHud()
{
    if (!m_pillContainer || m_pillContainer->isHidden()) return;

    if (m_pillContainer->underMouse()) {
        if (m_hudTimer) m_hudTimer->start(1500);
        return;
    }

    if (m_hudAnim) {
        m_hudAnim->stop();
        m_hudAnim->setDuration(280);
        m_hudAnim->setStartValue(m_hudOpacity ? m_hudOpacity->opacity() : 1.0);
        m_hudAnim->setEndValue(0.0);
        m_hudAnim->start();
    } else {
        m_pillContainer->hide();
    }
}

bool PdfViewer::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_scrollArea->viewport() && event->type() == QEvent::Resize) {
        auto *re = static_cast<QResizeEvent*>(event);
        if (re->size().width() != re->oldSize().width()) {
            updateHudPosition();
            if (m_fitToWidthMode && m_doc && m_resizeTimer) {
                m_resizeTimer->start(35);
            }
        }
    }

    if (event->type() == QEvent::MouseMove) {
        if (!m_pillContainer || m_pillContainer->isHidden() || (m_hudOpacity && m_hudOpacity->opacity() < 0.95)) {
            showPageHud();
        } else if (m_hudTimer && m_hudTimer->isActive()) {
            m_hudTimer->start(2200);
        }
    }
    bool isWheelSource = (watched == m_scrollArea->viewport() ||
                          watched == m_pageWidget ||
                          (m_pageWidget && watched == m_pageWidget->transformBox()));
    if (isWheelSource && event->type() == QEvent::Wheel) {
        showPageHud();
        auto *we = static_cast<QWheelEvent*>(event);
        if (handleViewportWheel(we, watched)) {
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

bool PdfViewer::handleViewportWheel(QWheelEvent *event, QObject *source)
{
    if (!m_doc || m_pageCount <= 0) {
        return false;
    }

    // Never scroll the PDF document when the mouse is interacting with the TOC sidebar
    if (m_tocContainer && m_tocContainer->isVisible()) {
        QPoint ptInToc = m_tocContainer->mapFromGlobal(event->globalPosition().toPoint());
        if (m_tocContainer->rect().contains(ptInToc)) {
            event->accept();
            return true;
        }
    }

    // 1. Zoom with Mouse Wheel: Ctrl + Wheel or Zoom Tool active
    if (m_zoomToolActive || (event->modifiers() & Qt::ControlModifier)) {
        int deltaY = event->angleDelta().y();
        if (deltaY != 0) {
            double factor = (deltaY > 0) ? 1.25 : (1.0 / 1.25);
            QWidget *sourceWidget = qobject_cast<QWidget*>(source);
            QPoint viewportPos = (sourceWidget && m_scrollArea && sourceWidget != m_scrollArea->viewport())
                ? m_scrollArea->viewport()->mapFromGlobal(sourceWidget->mapToGlobal(event->position().toPoint()))
                : event->position().toPoint();
            zoomAt(viewportPos, factor);
            event->accept();
            return true;
        }
        return false;
    }

    // 2. Horizontal Scrolling: Shift + Wheel or horizontal trackpad/wheel tilt
    if ((event->modifiers() & Qt::ShiftModifier) || event->angleDelta().x() != 0) {
        int delta = (event->modifiers() & Qt::ShiftModifier) ? event->angleDelta().y() : event->angleDelta().x();
        QScrollBar *hbar = m_scrollArea ? m_scrollArea->horizontalScrollBar() : nullptr;
        if (hbar && hbar->maximum() > hbar->minimum()) {
            int step = (event->pixelDelta().x() != 0) ? event->pixelDelta().x() : qRound(delta * 0.75);
            if (step == 0 && delta != 0) step = (delta > 0 ? 1 : -1);
            hbar->setValue(hbar->value() - step);
            event->accept();
            return true;
        }
    }

    // 3. Normal Vertical Scrolling & Continuous/Edge Page Navigation
    int deltaY = event->angleDelta().y();
    if (deltaY == 0) {
        return false;
    }

    int currentDir = (deltaY > 0) ? 1 : -1;
    qint64 now = QDateTime::currentMSecsSinceEpoch();

    // If direction changed, reset accumulator and cooldown immediately
    if (m_lastWheelPageDir != 0 && m_lastWheelPageDir != currentDir) {
        m_wheelAccumulator = 0;
        m_lastWheelPageTime = 0;
    }

    QScrollBar *vbar = m_scrollArea ? m_scrollArea->verticalScrollBar() : nullptr;
    bool canScrollContent = (vbar && vbar->maximum() > vbar->minimum());

    if (!canScrollContent) {
        // Content fits entirely vertically in the viewport: flip pages on wheel
        if (m_lastWheelPageDir == currentDir && (now - m_lastWheelPageTime < 250)) {
            event->accept();
            return true;
        }
        m_wheelAccumulator += deltaY;
        if (m_wheelAccumulator <= -120) {
            m_wheelAccumulator = 0;
            m_lastWheelPageTime = now;
            m_lastWheelPageDir = -1;
            if (m_currentPage < m_pageCount - 1) {
                nextPage();
            }
        } else if (m_wheelAccumulator >= 120) {
            m_wheelAccumulator = 0;
            m_lastWheelPageTime = now;
            m_lastWheelPageDir = 1;
            if (m_currentPage > 0) {
                prevPage();
            }
        }
        event->accept();
        return true;
    }

    // Zoomed document with scrollable vertical content
    if (deltaY < 0 && vbar->value() >= vbar->maximum()) {
        // Reached bottom of document
        if (m_lastWheelPageDir == currentDir && (now - m_lastWheelPageTime < 250)) {
            event->accept();
            return true;
        }
        m_wheelAccumulator += deltaY;
        if (m_wheelAccumulator <= -180) {
            m_wheelAccumulator = 0;
            m_lastWheelPageTime = now;
            m_lastWheelPageDir = -1;
            if (m_currentPage < m_pageCount - 1) {
                nextPage();
            }
        }
        event->accept();
        return true;
    } else if (deltaY > 0 && vbar->value() <= vbar->minimum()) {
        // Reached top of document
        if (m_lastWheelPageDir == currentDir && (now - m_lastWheelPageTime < 250)) {
            event->accept();
            return true;
        }
        m_wheelAccumulator += deltaY;
        if (m_wheelAccumulator >= 180) {
            m_wheelAccumulator = 0;
            m_lastWheelPageTime = now;
            m_lastWheelPageDir = 1;
            if (m_currentPage > 0) {
                prevPage();
            }
        }
        event->accept();
        return true;
    } else {
        m_wheelAccumulator = 0;
        int step = (event->pixelDelta().y() != 0) ? event->pixelDelta().y() : qRound(deltaY * 0.75);
        if (step == 0 && deltaY != 0) step = (deltaY > 0 ? 1 : -1);
        vbar->setValue(vbar->value() - step);
        event->accept();
        return true;
    }
}

void PdfViewer::wheelEvent(QWheelEvent *event)
{
    if (handleViewportWheel(event, this)) {
        return;
    }
    QWidget::wheelEvent(event);
}

bool PdfViewer::findNext(const QString &text, bool matchCase, bool *wrapped)
{
    if (wrapped) *wrapped = false;
    if (!m_doc || text.isEmpty() || m_pageCount <= 0) return false;

    Poppler::Page::SearchFlags flags = Poppler::Page::NoSearchFlags;
    if (!matchCase) flags |= Poppler::Page::IgnoreCase;

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    const bool sameQuery = (m_lastSearchText == text && m_lastSearchCase == matchCase);
    m_lastSearchText = text;
    m_lastSearchCase = matchCase;

    // 1. Check further matches on the current highlighted page before advancing
    if (sameQuery && m_searchHighlightPage >= 0 && m_searchHighlightPage < m_pageCount) {
        std::unique_ptr<Poppler::Page> curPage(m_doc->page(m_searchHighlightPage));
        if (curPage) {
            const QList<QRectF> curMatches = curPage->search(text, flags, r);
            if (m_searchMatchIndex + 1 < curMatches.size()) {
                m_searchMatchIndex++;
                if (m_pageWidget) {
                    m_pageWidget->setSearchHighlight(m_searchHighlightPage, curMatches[m_searchMatchIndex]);
                }
                setPage(m_searchHighlightPage);
                return true;
            }
        }
    }

    // 2. Search subsequent pages (starting on current page for a fresh query)
    const int startPage = (sameQuery && m_searchHighlightPage >= 0)
        ? (m_searchHighlightPage + 1) % m_pageCount
        : m_currentPage;
    for (int step = 0; step < m_pageCount; ++step) {
        const int pageIdx = (startPage + step) % m_pageCount;
        std::unique_ptr<Poppler::Page> page(m_doc->page(pageIdx));
        if (!page) continue;

        const QList<QRectF> matches = page->search(text, flags, r);
        if (!matches.isEmpty()) {
            if (wrapped && pageIdx <= m_currentPage && step > 0) {
                *wrapped = true;
            }
            m_searchHighlightPage = pageIdx;
            m_searchMatchIndex = 0;
            if (m_pageWidget) {
                m_pageWidget->setSearchHighlight(pageIdx, matches.first());
            }
            setPage(pageIdx);
            return true;
        }
    }

    return false;
}

bool PdfViewer::findPrev(const QString &text, bool matchCase, bool *wrapped)
{
    if (wrapped) *wrapped = false;
    if (!m_doc || text.isEmpty() || m_pageCount <= 0) return false;

    Poppler::Page::SearchFlags flags = Poppler::Page::NoSearchFlags;
    if (!matchCase) flags |= Poppler::Page::IgnoreCase;

    Poppler::Page::Rotation r = Poppler::Page::Rotate0;
    if (m_rotationDegrees == 90) r = Poppler::Page::Rotate90;
    else if (m_rotationDegrees == 180) r = Poppler::Page::Rotate180;
    else if (m_rotationDegrees == 270) r = Poppler::Page::Rotate270;

    const bool sameQuery = (m_lastSearchText == text && m_lastSearchCase == matchCase);
    m_lastSearchText = text;
    m_lastSearchCase = matchCase;

    // 1. Check earlier matches on the current highlighted page before stepping backward
    if (sameQuery && m_searchHighlightPage >= 0 && m_searchHighlightPage < m_pageCount && m_searchMatchIndex > 0) {
        std::unique_ptr<Poppler::Page> curPage(m_doc->page(m_searchHighlightPage));
        if (curPage) {
            const QList<QRectF> curMatches = curPage->search(text, flags, r);
            if (m_searchMatchIndex - 1 < curMatches.size()) {
                m_searchMatchIndex--;
                if (m_pageWidget) {
                    m_pageWidget->setSearchHighlight(m_searchHighlightPage, curMatches[m_searchMatchIndex]);
                }
                setPage(m_searchHighlightPage);
                return true;
            }
        }
    }

    // 2. Search previous pages
    const int startPage = (sameQuery && m_searchHighlightPage >= 0)
        ? (m_searchHighlightPage - 1 + m_pageCount) % m_pageCount
        : m_currentPage;
    for (int step = 0; step < m_pageCount; ++step) {
        const int pageIdx = (startPage - step + m_pageCount) % m_pageCount;
        std::unique_ptr<Poppler::Page> page(m_doc->page(pageIdx));
        if (!page) continue;

        const QList<QRectF> matches = page->search(text, flags, r);
        if (!matches.isEmpty()) {
            if (wrapped && pageIdx >= m_currentPage && step > 0) {
                *wrapped = true;
            }
            m_searchHighlightPage = pageIdx;
            m_searchMatchIndex = matches.size() - 1;
            if (m_pageWidget) {
                m_pageWidget->setSearchHighlight(pageIdx, matches.last());
            }
            setPage(pageIdx);
            return true;
        }
    }

    return false;
}

void PdfViewer::clearSearch()
{
    m_searchHighlightPage = -1;
    m_searchMatchIndex = -1;
    m_lastSearchText.clear();
    if (m_pageWidget) {
        m_pageWidget->clearSearchHighlight();
    }
}

QString PdfViewer::extractAllText() const
{
    if (!m_doc || m_pageCount <= 0) return QString();
    QString allText;
    for (int i = 0; i < m_pageCount; ++i) {
        auto page = m_doc->page(i);
        if (page) {
            allText += QString("--- Page %1 ---\n").arg(i + 1);
            allText += page->text(QRectF());
            allText += "\n\n";
        }
    }
    return allText;
}

