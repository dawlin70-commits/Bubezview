/**
 * @file image_adjustments.h
 * @brief Non-destructive parametric photo grading state shared between ImageViewer (GPU shader)
 *        and the modular Image Studio plugin (bubez_image.so).
 */

#pragma once

#include <cmath>

/**
 * @struct ImageAdjustments
 * @brief Normalized non-destructive light, color, detail, and optical effect parameters.
 *
 * All continuous sliders use normalized float ranges (typically [-1.0, +1.0] or [0.0, +1.0])
 * so both the real-time OpenGL GLSL fragment shader and the full-resolution CPU export pipeline
 * evaluate the exact same mathematical transfer functions.
 */
struct ImageAdjustments
{
    // Light & Tone
    float exposure = 0.0f;      ///< Exposure shift in EV stops [-2.0, +2.0]
    float brightness = 0.0f;    ///< Midtone brightness lift [-1.0, +1.0]
    float contrast = 0.0f;      ///< S-curve contrast around mid-gray [-1.0, +1.0]
    float highlights = 0.0f;    ///< Highlights recovery / boost [-1.0, +1.0]
    float shadows = 0.0f;       ///< Shadows fill / deepen [-1.0, +1.0]
    float whites = 0.0f;        ///< White clipping / lift point [-1.0, +1.0]
    float blacks = 0.0f;        ///< Black crush / matte lift [-1.0, +1.0]

    // Color & White Balance
    float temperature = 0.0f;   ///< Color temperature: cool blue (-1.0) to warm amber (+1.0)
    float tint = 0.0f;          ///< Tint balance: green (-1.0) to magenta (+1.0)
    float vibrance = 0.0f;      ///< Skin-safe selective saturation boost [-1.0, +1.0]
    float saturation = 0.0f;    ///< Global color saturation [-1.0, +1.0] (-1.0 = monochrome)

    // Detail & Optical Effects
    float clarity = 0.0f;       ///< Local midtone micro-contrast / structure [-1.0, +1.0]
    float sharpen = 0.0f;       ///< Fine detail unsharp mask [0.0, +1.0]
    float vignette = 0.0f;      ///< Optical corner falloff [-1.0, +1.0] (neg = dark, pos = light)
    float grain = 0.0f;         ///< Organic film grain intensity [0.0, +1.0]

    // Film / Look Preset
    int presetId = 0;           ///< Look preset identifier (0 = None)
    float presetAmount = 1.0f;  ///< Preset blend strength [0.0, +1.0]

    // Live Comparison HUD (preview-only, not baked on commit)
    bool bypassAll = false;     ///< Hold-to-compare original unedited image
    bool splitCompare = false;  ///< Side-by-side Before/After curtain active
    float splitPosition = 0.5f; ///< Normalized horizontal curtain position [0.0, +1.0]

    /**
     * @brief Returns true when all grading parameters are at their neutral identity defaults.
     */
    bool isIdentity() const
    {
        constexpr float eps = 1e-4f;
        return std::fabs(exposure) < eps &&
               std::fabs(brightness) < eps &&
               std::fabs(contrast) < eps &&
               std::fabs(highlights) < eps &&
               std::fabs(shadows) < eps &&
               std::fabs(whites) < eps &&
               std::fabs(blacks) < eps &&
               std::fabs(temperature) < eps &&
               std::fabs(tint) < eps &&
               std::fabs(vibrance) < eps &&
               std::fabs(saturation) < eps &&
               std::fabs(clarity) < eps &&
               std::fabs(sharpen) < eps &&
               std::fabs(vignette) < eps &&
               std::fabs(grain) < eps &&
               (presetId == 0 || presetAmount < eps);
    }
};
