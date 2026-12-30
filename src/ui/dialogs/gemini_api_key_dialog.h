/**
 * @file gemini_api_key_dialog.h
 * @brief BubezView-themed prompt dialog for entering or updating the personal Google Gemini
 *        API key, matching the AcoustID API key workflow in AudioTagDialog.
 */

#pragma once

#include <QString>

class QWidget;

/**
 * @class GeminiApiKeyDialog
 * @brief Helper opening a themed FramelessDialog prompt for the user's personal Google Gemini
 *        API key (stored locally in QSettings), mirroring AudioTagDialog::promptAcoustIdApiKey.
 */
class GeminiApiKeyDialog {
public:
    /**
     * @brief Prompts the user for their personal Google AI Studio (Gemini) API key in a
     *        themed FramelessDialog and saves it to local QSettings when accepted.
     * @param parent Optional parent widget for centering and modality.
     * @param outKey Optional pointer receiving the trimmed saved API key.
     * @return True if a non-empty API key was entered and saved; false if cancelled.
     */
    static bool promptApiKey(QWidget *parent = nullptr, QString *outKey = nullptr);
};
