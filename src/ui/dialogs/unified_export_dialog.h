#pragma once

#include "frameless_dialog.h"
#include <QString>
#include "plugin_manager.h"

class QComboBox;
class QLineEdit;
class QPushButton;
class QButtonGroup;
class QWidget;

/**
 * @class UnifiedExportDialog
 * @brief Modern unified export/convert dialog supporting format conversion (PDF, Image, Text, Media)
 * and segmented page scope selection (Current Page vs All Pages).
 */
class UnifiedExportDialog : public FramelessDialog {
    Q_OBJECT

public:
    enum DialogResult {
        Rejected = QDialog::Rejected,
        Accepted = QDialog::Accepted,
        ExtractImages = 2
    };

    /**
     * @brief Constructs the unified export/convert dialog.
     * @param category Active file category (Pdf, Image, Text, Media, etc.).
     * @param sourcePath Absolute path of the source file being exported.
     * @param currentPage Zero-based current page index (for multi-page documents).
     * @param totalPages Total number of pages (for multi-page documents).
     * @param parent Optional parent widget.
     */
    explicit UnifiedExportDialog(FileCategory category,
                                const QString &sourcePath,
                                int currentPage,
                                int totalPages,
                                QWidget *parent = nullptr);

    /**
     * @brief Returns the chosen output extension (e.g. "pdf", "png", "mp3").
     */
    QString selectedFormat() const;

    /**
     * @brief Returns true when exporting all pages of a multi-page document.
     */
    bool isAllPages() const;

    /**
     * @brief Returns the destination file path entered or selected by the user.
     */
    QString targetPath() const;

private slots:
    void onFormatChanged();
    void onScopeChanged();
    void onBrowseClicked();

private:
    void setupUi();
    void updateDefaultTargetPath();

    FileCategory m_category;
    QString m_sourcePath;
    int m_currentPage;
    int m_totalPages;

    QComboBox *m_comboFormat = nullptr;
    QWidget *m_scopeContainer = nullptr;
    QPushButton *m_btnCurrentPage = nullptr;
    QPushButton *m_btnAllPages = nullptr;
    QButtonGroup *m_scopeGroup = nullptr;
    QLineEdit *m_editPath = nullptr;
    QPushButton *m_btnBrowse = nullptr;
    QPushButton *m_btnExport = nullptr;
    QPushButton *m_btnCancel = nullptr;
};
