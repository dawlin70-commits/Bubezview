/**
 * @file gemini_api_key_dialog.cpp
 * @brief Implementation of GeminiApiKeyDialog matching AudioTagDialog::promptAcoustIdApiKey.
 */

#include "gemini_api_key_dialog.h"
#include "core/services/gemini_location_service.h"
#include "core/services/theme_manager.h"
#include "ui/dialogs/frameless_dialog.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

bool GeminiApiKeyDialog::promptApiKey(QWidget *parent, QString *outKey)
{
    if (outKey) {
        outKey->clear();
    }

    FramelessDialog dlg(parent);
    dlg.setDialogTitle(QCoreApplication::translate("GeminiApiKeyDialog", "Identify Place — Gemini API Key"));
    dlg.setResizable(false);
    dlg.setMinimumWidth(460);

    const bool isDark = ThemeManager::isDarkTheme();
    const QString textCol = isDark ? QStringLiteral("#eff0f1") : QStringLiteral("#0f172a");
    const QString subTextCol = isDark ? QStringLiteral("#c5cbd3") : QStringLiteral("#475569");
    const QString inputBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#ffffff");
    const QString inputBorder = isDark ? QStringLiteral("#353b44") : QStringLiteral("#cbd5e1");
    const QString btnBg = isDark ? QStringLiteral("#282c32") : QStringLiteral("#f1f5f9");
    const QString btnHover = isDark ? QStringLiteral("#353b44") : QStringLiteral("#e2e8f0");
    const QString accentHex = isDark ? QStringLiteral("#61afef") : QStringLiteral("#0284c7");
    const QString accentSolid = QStringLiteral("#0284c7");
    const QString accentHover = QStringLiteral("#0369a1");

    QVBoxLayout *lay = dlg.contentLayout();
    lay->setSpacing(10);
    lay->setContentsMargins(18, 12, 18, 16);

    auto *lblDesc = new QLabel(
        QCoreApplication::translate(
            "GeminiApiKeyDialog",
            "Identify Place recognizes cities, monuments, and scenic spots in your photos using Google Gemini AI. "
            "Enter your personal API key below (stored locally in settings)."),
        &dlg);
    lblDesc->setWordWrap(true);
    lblDesc->setStyleSheet(QStringLiteral("background: transparent; color: %1; font-size: 13px;").arg(textCol));
    lay->addWidget(lblDesc);

    auto *lblLink = new QLabel(
        QCoreApplication::translate(
            "GeminiApiKeyDialog",
            "Don't have a key? <a href=\"https://aistudio.google.com/apikey\" style=\"color:%1;\">"
            "Get a free personal Gemini API key on Google AI Studio</a>")
            .arg(accentHex),
        &dlg);
    lblLink->setTextFormat(Qt::RichText);
    lblLink->setOpenExternalLinks(true);
    lblLink->setTextInteractionFlags(Qt::TextBrowserInteraction);
    lblLink->setWordWrap(true);
    lblLink->setStyleSheet(QStringLiteral("background: transparent; color: %1; font-size: 12px;").arg(subTextCol));
    lay->addWidget(lblLink);

    const QString existingKey = GeminiLocationService::instance().apiKey();

    auto *editKey = new QLineEdit(&dlg);
    editKey->setText(existingKey);
    editKey->setClearButtonEnabled(true);
    editKey->setPlaceholderText(
        QCoreApplication::translate("GeminiApiKeyDialog", "Paste your personal Gemini API key..."));
    editKey->setMinimumHeight(32);
    editKey->setStyleSheet(QStringLiteral(
        "QLineEdit { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 4px 10px; font-size: 13px; }"
        "QLineEdit:focus { border-color: %4; }")
        .arg(inputBg, textCol, inputBorder, accentSolid));
    lay->addWidget(editKey);

    auto *lblWarn = new QLabel(&dlg);
    lblWarn->setWordWrap(true);
    lblWarn->setVisible(false);
    lblWarn->setStyleSheet(QStringLiteral("background: transparent; color: #ef4444; font-size: 12px;"));
    lay->addWidget(lblWarn);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch();

    auto *btnCancel = new QPushButton(QCoreApplication::translate("GeminiApiKeyDialog", "Cancel"), &dlg);
    btnCancel->setMinimumHeight(32);
    btnCancel->setCursor(Qt::PointingHandCursor);
    btnCancel->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px 14px; font-size: 12px; }"
        "QPushButton:hover { background-color: %4; }")
        .arg(btnBg, textCol, inputBorder, btnHover));
    QObject::connect(btnCancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    btnRow->addWidget(btnCancel);

    auto *btnSave = new QPushButton(QCoreApplication::translate("GeminiApiKeyDialog", "Save && Continue"), &dlg);
    btnSave->setMinimumHeight(32);
    btnSave->setDefault(true);
    btnSave->setCursor(Qt::PointingHandCursor);
    btnSave->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: %1; color: #ffffff; border: 1px solid %1; border-radius: 6px; padding: 6px 16px; font-weight: bold; font-size: 12px; }"
        "QPushButton:hover { background-color: %2; }")
        .arg(accentSolid, accentHover));

    QString savedKey;
    auto acceptAndSave = [&]() {
        const QString trimmed = editKey->text().trimmed();
        if (trimmed.isEmpty()) {
            lblWarn->setText(QCoreApplication::translate("GeminiApiKeyDialog",
                                                         "Please enter a valid Gemini API key."));
            lblWarn->setVisible(true);
            dlg.adjustSize();
            editKey->setFocus();
            return;
        }
        GeminiLocationService::instance().setApiKey(trimmed);
        savedKey = trimmed;
        dlg.accept();
    };

    QObject::connect(btnSave, &QPushButton::clicked, &dlg, acceptAndSave);
    QObject::connect(editKey, &QLineEdit::returnPressed, &dlg, acceptAndSave);
    QObject::connect(editKey, &QLineEdit::textChanged, &dlg, [lblWarn]() {
        if (lblWarn->isVisible()) {
            lblWarn->hide();
        }
    });
    btnRow->addWidget(btnSave);

    lay->addLayout(btnRow);
    dlg.adjustSize();

    QTimer::singleShot(0, editKey, [editKey]() {
        editKey->setFocus();
        editKey->deselect();
        editKey->setCursorPosition(editKey->text().size());
    });

    const bool accepted = (dlg.exec() == QDialog::Accepted) && !savedKey.isEmpty();
    if (accepted && outKey) {
        *outKey = savedKey;
    }
    return accepted;
}
