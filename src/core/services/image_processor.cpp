/**
 * @file image_processor.cpp
 * @brief High-performance image processing engine implementation for BubezView.
 */

#include "image_processor.h"
#include <QCoreApplication>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <queue>
#include <thread>
#include <vector>

namespace {

/**
 * @brief Fast integer conversion from RGB to HSV.
 */
inline void rgbToHsv(int r, int g, int b, int &h, int &s, int &v)
{
    int cmax = std::max({r, g, b});
    int cmin = std::min({r, g, b});
    int delta = cmax - cmin;
    v = cmax;
    if (cmax == 0 || delta == 0) {
        s = 0;
        h = 0;
        return;
    }
    s = (255 * delta) / cmax;
    if (r == cmax) {
        h = (60 * (g - b)) / delta;
    } else if (g == cmax) {
        h = 120 + (60 * (b - r)) / delta;
    } else {
        h = 240 + (60 * (r - g)) / delta;
    }
    if (h < 0) {
        h += 360;
    }
}

/**
 * @brief Fast integer conversion from HSV to RGB.
 */
inline void hsvToRgb(int h, int s, int v, int &r, int &g, int &b)
{
    if (s == 0) {
        r = g = b = v;
        return;
    }
    h = (h % 360 + 360) % 360;
    int hi = h / 60;
    int f = h % 60;
    int p = (v * (255 - s)) / 255;
    int q = (v * (255 * 60 - s * f)) / (255 * 60);
    int t = (v * (255 * 60 - s * (60 - f))) / (255 * 60);
    switch (hi) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
}

} // anonymous namespace

QImage ImageProcessor::adjust(const QImage &src,
                             int brightness, int contrast, int saturation,
                             int hue, int temperature,
                             int red, int green, int blue,
                             int highlights, int shadows)
{
    if (src.isNull()) return QImage();
    if (brightness == 0 && contrast == 0 && saturation == 0 &&
        hue == 0 && temperature == 0 && red == 0 && green == 0 && blue == 0 &&
        highlights == 0 && shadows == 0) {
        return src;
    }

    const QImage::Format targetFormat = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage result = (src.format() == targetFormat) ? src.copy() : src.convertToFormat(targetFormat);
    const int width = result.width();
    const int height = result.height();

    // 1. Precalculate 256-byte Look-Up Tables (LUT)
    unsigned char lutR[256];
    unsigned char lutG[256];
    unsigned char lutB[256];

    double contrastFactor = (259.0 * (contrast + 255.0)) / (255.0 * (259.0 - contrast));
    double brightnessDelta = (brightness * 255.0) / 100.0;

    double tempR = (temperature >= 0) ? (temperature * 0.65) : (temperature * 0.50);
    double tempG = (temperature >= 0) ? (temperature * 0.15) : (temperature * 0.05);
    double tempB = -temperature * 0.65;

    double effRed = red + tempR;
    double effGreen = green + tempG;
    double effBlue = blue + tempB;

    double redDelta = (effRed * 255.0) / 100.0;
    double greenDelta = (effGreen * 255.0) / 100.0;
    double blueDelta = (effBlue * 255.0) / 100.0;

    for (int i = 0; i < 256; ++i) {
        double val = contrastFactor * (i - 128) + 128 + brightnessDelta;

        // Shadow lift (boosts low values i < 128)
        if (shadows != 0 && i < 128) {
            double shadowWeight = (128.0 - i) / 128.0;
            val += (shadows * 0.5) * shadowWeight;
        }

        // Highlight recovery (attenuates high values i > 128)
        if (highlights != 0 && i > 128) {
            double highlightWeight = (i - 128.0) / 128.0;
            val -= (highlights * 0.5) * highlightWeight;
        }

        int vr = static_cast<int>(std::round(val + redDelta));
        int vg = static_cast<int>(std::round(val + greenDelta));
        int vb = static_cast<int>(std::round(val + blueDelta));

        lutR[i] = static_cast<unsigned char>(qBound(0, vr, 255));
        lutG[i] = static_cast<unsigned char>(qBound(0, vg, 255));
        lutB[i] = static_cast<unsigned char>(qBound(0, vb, 255));
    }

    const bool adjustSat = (saturation != 0);
    const int satFactorFP = ((100 + saturation) * 1024) / 100;
    const bool adjustHue = (hue != 0);

    // 2. Scanline processing with fixed-point arithmetic
    for (int y = 0; y < height; ++y) {
        QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < width; ++x) {
            QRgb pixel = line[x];
            int a = qAlpha(pixel);
            int r = lutR[qRed(pixel)];
            int g = lutG[qGreen(pixel)];
            int b = lutB[qBlue(pixel)];

            if (adjustHue) {
                int hVal, sVal, vVal;
                rgbToHsv(r, g, b, hVal, sVal, vVal);
                hVal = (hVal + hue + 360) % 360;
                hsvToRgb(hVal, sVal, vVal, r, g, b);
            }

            if (adjustSat) {
                // ITU-R BT.601 luminance in 10-bit fixed-point (306 + 601 + 117 = 1024)
                int gray = (306 * r + 601 * g + 117 * b) >> 10;
                r = qBound(0, gray + (((r - gray) * satFactorFP + 512) >> 10), 255);
                g = qBound(0, gray + (((g - gray) * satFactorFP + 512) >> 10), 255);
                b = qBound(0, gray + (((b - gray) * satFactorFP + 512) >> 10), 255);
            }

            line[x] = qRgba(r, g, b, a);
        }
    }

    return result;
}

QImage ImageProcessor::blend(const QImage &imgA, const QImage &imgB, double factor)
{
    if (imgA.isNull()) return imgB;
    if (imgB.isNull()) return imgA;
    if (factor <= 0.001) return imgA;
    if (std::abs(factor - 1.0) < 0.001) return imgB;

    if (imgA.size() != imgB.size()) return imgA;

    const QImage::Format targetFormat = imgA.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage a = (imgA.format() == targetFormat) ? imgA : imgA.convertToFormat(targetFormat);
    QImage b = (imgB.format() == targetFormat) ? imgB : imgB.convertToFormat(targetFormat);

    QImage result(a.size(), targetFormat);
    const int width = a.width();
    const int height = a.height();

    // Fixed-point 10-bit blending factor (supports factor > 1.0 up to 1.50 for punchy extrapolation)
    const int factorFP = static_cast<int>(factor * 1024.0);
    const int invFactorFP = 1024 - factorFP;

    for (int y = 0; y < height; ++y) {
        const QRgb *lineA = reinterpret_cast<const QRgb*>(a.constScanLine(y));
        const QRgb *lineB = reinterpret_cast<const QRgb*>(b.constScanLine(y));
        QRgb *lineOut = reinterpret_cast<QRgb*>(result.scanLine(y));

        for (int x = 0; x < width; ++x) {
            QRgb pa = lineA[x];
            QRgb pb = lineB[x];

            int r = (qRed(pa) * invFactorFP + qRed(pb) * factorFP) >> 10;
            int g = (qGreen(pa) * invFactorFP + qGreen(pb) * factorFP) >> 10;
            int bl = (qBlue(pa) * invFactorFP + qBlue(pb) * factorFP) >> 10;
            int al = (qAlpha(pa) * invFactorFP + qAlpha(pb) * factorFP) >> 10;

            lineOut[x] = qRgba(qBound(0, r, 255), qBound(0, g, 255), qBound(0, bl, 255), qBound(0, al, 255));
        }
    }

    return result;
}

QImage ImageProcessor::applyPreset(const QImage &src, FilterPreset preset)
{
    if (src.isNull() || preset == FilterPreset::Original) {
        return src;
    }

    switch (preset) {
        case FilterPreset::TealAndOrange: {
            // Cool shadows (teal), warm highlights (orange), punchy contrast
            QImage adjusted = adjust(src, 5, 20, 25, 0, 15, 12, 0, -8);
            // Scanline tone curve: boost cyan in shadows, orange in highlights
            const int width = adjusted.width();
            const int height = adjusted.height();
            for (int y = 0; y < height; ++y) {
                QRgb *line = reinterpret_cast<QRgb*>(adjusted.scanLine(y));
                for (int x = 0; x < width; ++x) {
                    QRgb p = line[x];
                    int r = qRed(p);
                    int g = qGreen(p);
                    int b = qBlue(p);
                    int luma = (306 * r + 601 * g + 117 * b) >> 10;
                    if (luma < 128) {
                        // Shadows: push cyan/teal
                        int shadowWeight = (128 - luma);
                        b = qBound(0, b + (shadowWeight * 25) / 128, 255);
                        g = qBound(0, g + (shadowWeight * 12) / 128, 255);
                        r = qBound(0, r - (shadowWeight * 15) / 128, 255);
                    } else {
                        // Highlights: push warm amber/orange
                        int hlWeight = (luma - 128);
                        r = qBound(0, r + (hlWeight * 30) / 128, 255);
                        g = qBound(0, g + (hlWeight * 10) / 128, 255);
                        b = qBound(0, b - (hlWeight * 20) / 128, 255);
                    }
                    line[x] = qRgba(r, g, b, qAlpha(p));
                }
            }
            return adjusted;
        }

        case FilterPreset::VintageSepia: {
            const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
            QImage result = src.convertToFormat(fmt);
            const int width = result.width();
            const int height = result.height();

            for (int y = 0; y < height; ++y) {
                QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
                for (int x = 0; x < width; ++x) {
                    QRgb p = line[x];
                    int r = qRed(p);
                    int g = qGreen(p);
                    int b = qBlue(p);

                    int sr = static_cast<int>(0.393 * r + 0.769 * g + 0.189 * b);
                    int sg = static_cast<int>(0.349 * r + 0.686 * g + 0.168 * b);
                    int sb = static_cast<int>(0.272 * r + 0.534 * g + 0.131 * b);

                    line[x] = qRgba(qBound(0, sr, 255), qBound(0, sg, 255), qBound(0, sb, 255), qAlpha(p));
                }
            }
            return adjust(result, 5, 10, 0);
        }

        case FilterPreset::RetroFilm: {
            // Lifted blacks (faded matte shadows), warm tone, subtle desaturation
            QImage adjusted = adjust(src, 2, -5, -15, 0, 25, 8, 4, -10);
            const int width = adjusted.width();
            const int height = adjusted.height();
            for (int y = 0; y < height; ++y) {
                QRgb *line = reinterpret_cast<QRgb*>(adjusted.scanLine(y));
                for (int x = 0; x < width; ++x) {
                    QRgb p = line[x];
                    int r = qRed(p);
                    int g = qGreen(p);
                    int b = qBlue(p);
                    // Lift deepest blacks to 24 (matte film look)
                    r = 24 + ((r * (255 - 24)) >> 8);
                    g = 24 + ((g * (255 - 24)) >> 8);
                    b = 28 + ((b * (255 - 28)) >> 8);
                    line[x] = qRgba(r, g, b, qAlpha(p));
                }
            }
            return applyVignette(adjusted, 30, 80);
        }

        case FilterPreset::FilmNoir: {
            // High contrast, deep crushed blacks, pure monochrome
            return adjust(src, -5, 35, -100);
        }

        case FilterPreset::RedFilterBW: {
            // Optical red filter simulation: dramatically darkens blue sky, brightens reds
            const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
            QImage result = src.convertToFormat(fmt);
            const int width = result.width();
            const int height = result.height();

            for (int y = 0; y < height; ++y) {
                QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
                for (int x = 0; x < width; ++x) {
                    QRgb p = line[x];
                    // Red filter weighting: 70% red, 20% green, 10% blue
                    int gray = (716 * qRed(p) + 205 * qGreen(p) + 103 * qBlue(p)) >> 10;
                    line[x] = qRgba(gray, gray, gray, qAlpha(p));
                }
            }
            return adjust(result, 0, 25, 0);
        }

        case FilterPreset::OrangeFilterBW: {
            // Optical orange filter simulation: smooths human skin, moderate sky darkening
            const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
            QImage result = src.convertToFormat(fmt);
            const int width = result.width();
            const int height = result.height();

            for (int y = 0; y < height; ++y) {
                QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
                for (int x = 0; x < width; ++x) {
                    QRgb p = line[x];
                    // Orange filter weighting: 55% red, 40% green, 5% blue
                    int gray = (563 * qRed(p) + 410 * qGreen(p) + 51 * qBlue(p)) >> 10;
                    line[x] = qRgba(gray, gray, gray, qAlpha(p));
                }
            }
            return adjust(result, 5, 15, 0);
        }

        case FilterPreset::GoldenHour: {
            // Rich sunset amber, boosted warmth and vibrancy
            return adjust(src, 5, 12, 25, 0, 45, 18, 5, -20);
        }

        case FilterPreset::NordicCool: {
            // Crisp glacial cyan, reduced saturation, clean contrast
            return adjust(src, 0, 15, -15, 0, -45, -12, 2, 25);
        }

        case FilterPreset::CrossProcess: {
            // High saturation, cross-processed film look
            return adjust(src, 5, 30, 40, 0, -10, 15, -5, 20);
        }

        case FilterPreset::Cyberpunk: {
            // High contrast neon shift (magenta/cyan)
            return adjust(src, 0, 25, 35, 130, 0, 15, -10, 25);
        }

        case FilterPreset::DocumentEnhance: {
            // Document scanner enhancer: high contrast, sharp text, clean paper white
            const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
            QImage result = src.convertToFormat(fmt);
            const int width = result.width();
            const int height = result.height();

            for (int y = 0; y < height; ++y) {
                QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
                for (int x = 0; x < width; ++x) {
                    QRgb p = line[x];
                    int gray = (306 * qRed(p) + 601 * qGreen(p) + 117 * qBlue(p)) >> 10;
                    // Dynamic contrast expansion with high threshold
                    if (gray > 165) {
                        gray = qBound(0, gray + ((gray - 165) * 2), 255);
                    } else {
                        gray = qBound(0, (gray * 180) / 255, 255);
                    }
                    line[x] = qRgba(gray, gray, gray, qAlpha(p));
                }
            }
            return applySharpen(result, 60);
        }

        default:
            return src;
    }
}

QImage ImageProcessor::applySharpen(const QImage &src, int amount)
{
    if (src.isNull() || amount <= 0) return src;

    const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage in = (src.format() == fmt) ? src : src.convertToFormat(fmt);
    QImage out(in.size(), fmt);

    const int width = in.width();
    const int height = in.height();
    if (width < 3 || height < 3) return src;

    // Fixed point factor: k = amount / 100.0
    // Center pixel = 1.0 + 4*k, 4 neighbors = -k
    const int kFP = (amount * 256) / 100;
    const int centerFP = 256 + 4 * kFP;

    // Copy top and bottom borders
    memcpy(out.scanLine(0), in.constScanLine(0), width * sizeof(QRgb));
    memcpy(out.scanLine(height - 1), in.constScanLine(height - 1), width * sizeof(QRgb));

    for (int y = 1; y < height - 1; ++y) {
        const QRgb *prev = reinterpret_cast<const QRgb*>(in.constScanLine(y - 1));
        const QRgb *curr = reinterpret_cast<const QRgb*>(in.constScanLine(y));
        const QRgb *next = reinterpret_cast<const QRgb*>(in.constScanLine(y + 1));
        QRgb *outLine = reinterpret_cast<QRgb*>(out.scanLine(y));

        outLine[0] = curr[0];
        outLine[width - 1] = curr[width - 1];

        for (int x = 1; x < width - 1; ++x) {
            QRgb c = curr[x];
            QRgb u = prev[x];
            QRgb d = next[x];
            QRgb l = curr[x - 1];
            QRgb r = curr[x + 1];

            int redVal = (qRed(c) * centerFP - (qRed(u) + qRed(d) + qRed(l) + qRed(r)) * kFP) >> 8;
            int greenVal = (qGreen(c) * centerFP - (qGreen(u) + qGreen(d) + qGreen(l) + qGreen(r)) * kFP) >> 8;
            int blueVal = (qBlue(c) * centerFP - (qBlue(u) + qBlue(d) + qBlue(l) + qBlue(r)) * kFP) >> 8;

            outLine[x] = qRgba(qBound(0, redVal, 255),
                               qBound(0, greenVal, 255),
                               qBound(0, blueVal, 255),
                               qAlpha(c));
        }
    }

    return out;
}

QImage ImageProcessor::applyBlur(const QImage &src, int radius)
{
    if (src.isNull() || radius <= 0) return src;
    radius = qBound(1, radius, 30);

    const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage img = (src.format() == fmt) ? src : src.convertToFormat(fmt);
    const int width = img.width();
    const int height = img.height();

    // Fast horizontal blur pass
    QImage horiz(img.size(), fmt);
    const int window = 2 * radius + 1;

    for (int y = 0; y < height; ++y) {
        const QRgb *inLine = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        QRgb *outLine = reinterpret_cast<QRgb*>(horiz.scanLine(y));

        int sumR = 0, sumG = 0, sumB = 0, sumA = 0;
        for (int i = -radius; i <= radius; ++i) {
            int cx = qBound(0, i, width - 1);
            QRgb p = inLine[cx];
            sumR += qRed(p);
            sumG += qGreen(p);
            sumB += qBlue(p);
            sumA += qAlpha(p);
        }

        for (int x = 0; x < width; ++x) {
            outLine[x] = qRgba(sumR / window, sumG / window, sumB / window, sumA / window);

            int xRemove = qBound(0, x - radius, width - 1);
            int xAdd = qBound(0, x + radius + 1, width - 1);

            QRgb pRemove = inLine[xRemove];
            QRgb pAdd = inLine[xAdd];

            sumR += qRed(pAdd) - qRed(pRemove);
            sumG += qGreen(pAdd) - qGreen(pRemove);
            sumB += qBlue(pAdd) - qBlue(pRemove);
            sumA += qAlpha(pAdd) - qAlpha(pRemove);
        }
    }

    // Fast vertical blur pass
    QImage result(img.size(), fmt);
    for (int x = 0; x < width; ++x) {
        int sumR = 0, sumG = 0, sumB = 0, sumA = 0;
        for (int i = -radius; i <= radius; ++i) {
            int cy = qBound(0, i, height - 1);
            QRgb p = reinterpret_cast<const QRgb*>(horiz.constScanLine(cy))[x];
            sumR += qRed(p);
            sumG += qGreen(p);
            sumB += qBlue(p);
            sumA += qAlpha(p);
        }

        for (int y = 0; y < height; ++y) {
            reinterpret_cast<QRgb*>(result.scanLine(y))[x] = qRgba(sumR / window, sumG / window, sumB / window, sumA / window);

            int yRemove = qBound(0, y - radius, height - 1);
            int yAdd = qBound(0, y + radius + 1, height - 1);

            QRgb pRemove = reinterpret_cast<const QRgb*>(horiz.constScanLine(yRemove))[x];
            QRgb pAdd = reinterpret_cast<const QRgb*>(horiz.constScanLine(yAdd))[x];

            sumR += qRed(pAdd) - qRed(pRemove);
            sumG += qGreen(pAdd) - qGreen(pRemove);
            sumB += qBlue(pAdd) - qBlue(pRemove);
            sumA += qAlpha(pAdd) - qAlpha(pRemove);
        }
    }

    return result;
}

QImage ImageProcessor::applyVignette(const QImage &src, int intensity, int radius)
{
    if (src.isNull() || intensity == 0) return src;

    const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage result = (src.format() == fmt) ? src.copy() : src.convertToFormat(fmt);
    const int width = result.width();
    const int height = result.height();

    const double centerX = width / 2.0;
    const double centerY = height / 2.0;
    const double maxDist = std::sqrt(centerX * centerX + centerY * centerY);
    const double innerDist = maxDist * (qBound(10, radius, 100) / 100.0);
    const double featherDist = maxDist - innerDist;
    if (featherDist <= 0.0) return src;

    const double innerDistSq = innerDist * innerDist;
    const double strength = intensity / 100.0;

    for (int y = 0; y < height; ++y) {
        QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
        double dy = y - centerY;
        double dySq = dy * dy;

        for (int x = 0; x < width; ++x) {
            double dx = x - centerX;
            double distSq = dx * dx + dySq;

            // Fast bypass: pixels inside the inner radius circle remain unaffected
            if (distSq > innerDistSq) {
                double dist = std::sqrt(distSq);
                double factor = (dist - innerDist) / featherDist;
                factor = std::min(1.0, factor);
                // Smooth cosine curve
                double smoothFactor = 0.5 * (1.0 - std::cos(factor * M_PI));
                double darkFactor = 1.0 - (strength * smoothFactor);
                darkFactor = std::max(0.0, darkFactor);

                QRgb p = line[x];
                int r = static_cast<int>(qRed(p) * darkFactor);
                int g = static_cast<int>(qGreen(p) * darkFactor);
                int b = static_cast<int>(qBlue(p) * darkFactor);

                line[x] = qRgba(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255), qAlpha(p));
            }
        }
    }

    return result;
}

QImage ImageProcessor::applyInvert(const QImage &src)
{
    if (src.isNull()) return src;
    const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage result = (src.format() == fmt) ? src.copy() : src.convertToFormat(fmt);
    const int width = result.width();
    const int height = result.height();

    for (int y = 0; y < height; ++y) {
        QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < width; ++x) {
            QRgb p = line[x];
            line[x] = qRgba(255 - qRed(p), 255 - qGreen(p), 255 - qBlue(p), qAlpha(p));
        }
    }

    return result;
}

QImage ImageProcessor::autoEnhance(const QImage &src)
{
    return autoEnhance(src, AutoEnhanceOptions());
}

QImage ImageProcessor::autoEnhance(const QImage &src, const AutoEnhanceOptions &options)
{
    if (src.isNull()) return QImage();
    if (options.intensity <= 0) return src;

    const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage result = src.convertToFormat(fmt);
    const int width = result.width();
    const int height = result.height();
    const qint64 totalPixels = static_cast<qint64>(width) * height;
    if (totalPixels == 0) return src;

    // Region of interest bounding
    QRect roi = options.roiRect.isValid() ? options.roiRect.intersected(result.rect()) : result.rect();
    if (roi.isEmpty()) roi = result.rect();

    const double centerX = roi.center().x();
    const double centerY = roi.center().y();
    const double centerRadius = 0.45 * std::min(roi.width(), roi.height());
    const double centerRadiusSq = centerRadius * centerRadius;

    QVector<double> histLuma(256, 0.0);
    double totalWeight = 0.0;

    double sumR = 0.0, sumG = 0.0, sumB = 0.0;
    double wbWeightSum = 0.0;

    double wpSumR = 0.0, wpSumG = 0.0, wpSumB = 0.0;
    double wpWeightSum = 0.0;

    for (int y = roi.top(); y <= roi.bottom(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb*>(result.constScanLine(y));
        double dy = y - centerY;
        double dySq = dy * dy;

        for (int x = roi.left(); x <= roi.right(); ++x) {
            QRgb p = line[x];
            int r = qRed(p);
            int g = qGreen(p);
            int b = qBlue(p);
            int luma = (306 * r + 601 * g + 117 * b) >> 10;

            double weight = 1.0;
            if (options.centerWeighted && centerRadiusSq > 0.0) {
                double dx = x - centerX;
                double distSq = dx * dx + dySq;
                // Photographic center-weighted priority: ~6.0x at optical center, decaying to ~0.05x at periphery
                weight = 0.05 + 5.95 * std::exp(-2.5 * (distSq / centerRadiusSq));
            }

            histLuma[luma] += weight;
            totalWeight += weight;

            // Highlight Exclusion for White Balance:
            // Exclude pixels near pure black (< 15) and blown-out highlights (> 228)
            // so lamps, light fixtures, or sun reflections do NOT skew the scene color!
            if (options.protectHighlights) {
                if (luma >= 15 && luma <= 228) {
                    sumR += r * weight;
                    sumG += g * weight;
                    sumB += b * weight;
                    wbWeightSum += weight;
                }
            } else {
                if (luma >= 5 && luma <= 250) {
                    sumR += r * weight;
                    sumG += g * weight;
                    sumB += b * weight;
                    wbWeightSum += weight;
                }
            }

            // White Patch (Retinex illuminant candidate): bright near-neutral highlights
            if (luma >= 170 && luma <= 235) {
                int maxC = std::max({r, g, b});
                int minC = std::min({r, g, b});
                if ((maxC - minC) < 110) {
                    wpSumR += r * weight;
                    wpSumG += g * weight;
                    wpSumB += b * weight;
                    wpWeightSum += weight;
                }
            }
        }
    }

    if (totalWeight <= 0.0) totalWeight = 1.0;

    // 2. Color Balance Gains
    double gainR = 1.0, gainG = 1.0, gainB = 1.0;
    double sampleRefR = -1.0, sampleRefG = -1.0, sampleRefB = -1.0;

    if (options.neutralSamplePoint.x() >= 0 && options.neutralSamplePoint.y() >= 0 &&
        result.rect().contains(options.neutralSamplePoint)) {
        // Manual Eyedropper Calibration: sample 3x3 neighborhood around sample point
        int sx = options.neutralSamplePoint.x();
        int sy = options.neutralSamplePoint.y();
        int sampleCount = 0;
        double sr = 0, sg = 0, sb = 0;

        for (int ny = std::max(0, sy - 1); ny <= std::min(height - 1, sy + 1); ++ny) {
            const QRgb *nLine = reinterpret_cast<const QRgb*>(result.constScanLine(ny));
            for (int nx = std::max(0, sx - 1); nx <= std::min(width - 1, sx + 1); ++nx) {
                QRgb np = nLine[nx];
                sr += qRed(np);
                sg += qGreen(np);
                sb += qBlue(np);
                ++sampleCount;
            }
        }
        if (sampleCount > 0 && sr > 0 && sg > 0 && sb > 0) {
            sr /= sampleCount; sg /= sampleCount; sb /= sampleCount;
            sampleRefR = sr; sampleRefG = sg; sampleRefB = sb;
            double grayTarget = (sr + sg + sb) / 3.0;
            gainR = qBound(0.40, grayTarget / sr, 2.50);
            gainG = qBound(0.50, grayTarget / sg, 2.00);
            gainB = qBound(0.40, grayTarget / sb, 2.80);
        }
    } else if (options.correctWhiteBalance && wbWeightSum > 0.0) {
        // Hybrid Grayworld + White Patch (Retinex) Automatic White Balance
        double avgR = sumR / wbWeightSum;
        double avgG = sumG / wbWeightSum;
        double avgB = sumB / wbWeightSum;
        double grayTarget = (avgR + avgG + avgB) / 3.0;

        double gwR = grayTarget / std::max(1.0, avgR);
        double gwG = grayTarget / std::max(1.0, avgG);
        double gwB = grayTarget / std::max(1.0, avgB);

        if (wpWeightSum > 100.0) {
            double wpAvgR = wpSumR / wpWeightSum;
            double wpAvgG = wpSumG / wpWeightSum;
            double wpAvgB = wpSumB / wpWeightSum;
            double wpTarget = (wpAvgR + wpAvgG + wpAvgB) / 3.0;
            double wpR = wpTarget / std::max(1.0, wpAvgR);
            double wpG = wpTarget / std::max(1.0, wpAvgG);
            double wpB = wpTarget / std::max(1.0, wpAvgB);

            // 50% Grayworld + 50% White Patch
            gainR = 0.50 * gwR + 0.50 * wpR;
            gainG = 0.50 * gwG + 0.50 * wpG;
            gainB = 0.50 * gwB + 0.50 * wpB;
        } else {
            gainR = gwR;
            gainG = gwG;
            gainB = gwB;
        }

        // Expanded bounds for tungsten/indoor casts (indoor tungsten requires blue gain up to 2.2x)
        gainR = qBound(0.55, gainR, 1.45);
        gainG = qBound(0.65, gainG, 1.35);
        gainB = qBound(0.55, gainB, 2.40);
    }

    // 3. Percentile-based Dynamic Range Analysis
    double cumWeight = 0.0;
    int pLow = 0;
    int pMid = 128;
    int pHigh = 255;

    const double targetLow = totalWeight * 0.008;  // 0.8% percentile
    const double targetMid = totalWeight * 0.500;  // 50% median
    const double targetHigh = totalWeight * 0.992; // 99.2% percentile

    bool foundLow = false;
    bool foundMid = false;

    for (int i = 0; i < 256; ++i) {
        cumWeight += histLuma[i];
        if (!foundLow && cumWeight >= targetLow) {
            pLow = i;
            foundLow = true;
        }
        if (!foundMid && cumWeight >= targetMid) {
            pMid = i;
            foundMid = true;
        }
        if (cumWeight >= targetHigh) {
            pHigh = i;
            break;
        }
    }

    pLow = qBound(0, pLow, 40);
    pHigh = qBound(210, pHigh, 255);
    if (pHigh <= pLow + 10) {
        pHigh = 255;
        pLow = 0;
    }

    // 4. Adaptive Gamma for Shadow Recovery and Subject Key
    double gamma = 1.0;
    if (options.recoverShadows) {
        if (options.profile == AutoEnhanceOptions::Profile::BacklightShadows) {
            gamma = 0.70; // Strong shadow recovery
        } else if (pMid < 125) {
            // Adaptive gamma: darker scenes and backlit central subjects get stronger midtone lift
            gamma = 0.72 + (static_cast<double>(pMid) / 125.0) * 0.28;
        } else if (options.centerWeighted && pMid > 135) {
            // Central subject is brightly illuminated; protect from overexposure wash
            gamma = 1.0 + std::min(0.15, ((pMid - 135.0) / 120.0) * 0.15);
        }
    }

    if (options.profile == AutoEnhanceOptions::Profile::DehazeClear) {
        gamma = std::min(gamma, 0.92);
        pLow = std::max(pLow, 6);
    }

    // 5. Build 256-entry Look-Up Tables with Highlight Roll-off
    unsigned char lutR[256];
    unsigned char lutG[256];
    unsigned char lutB[256];

    const double invRange = 255.0 / (pHigh - pLow);

    for (int i = 0; i < 256; ++i) {
        // Contrast stretch
        double v = (i - pLow) * invRange;
        v = qBound(0.0, v, 255.0);

        // Adaptive gamma
        if (gamma < 0.999 && v > 0.0) {
            v = 255.0 * std::pow(v / 255.0, gamma);
        }

        // Highlight Soft Shoulder (Roll-off):
        // If protectHighlights is active, compress values above 200 smoothly
        // so blown lights never clamp brutally or produce harsh digital halos!
        if (options.protectHighlights && v > 200.0) {
            double excess = v - 200.0;
            // Smooth asymptotic compression towards 255
            v = 200.0 + 55.0 * (excess / (excess + 25.0));
        }

        // Apply channel gains with highlight roll-off (at v=255 gains blend to 1.0)
        double hlRoll = std::max(0.0, (v - 210.0) / 45.0);
        double effGainR = gainR * (1.0 - hlRoll) + 1.0 * hlRoll;
        double effGainG = gainG * (1.0 - hlRoll) + 1.0 * hlRoll;
        double effGainB = gainB * (1.0 - hlRoll) + 1.0 * hlRoll;

        lutR[i] = static_cast<unsigned char>(qBound(0, static_cast<int>(std::round(v * effGainR)), 255));
        lutG[i] = static_cast<unsigned char>(qBound(0, static_cast<int>(std::round(v * effGainG)), 255));
        lutB[i] = static_cast<unsigned char>(qBound(0, static_cast<int>(std::round(v * effGainB)), 255));
    }

    const bool boostVivid = (options.profile == AutoEnhanceOptions::Profile::Vivid);
    const int vividSatFP = boostVivid ? ((100 + 16) * 1024) / 100 : 1024;

    // 6. Fast scanline rendering with skin tone protection
    for (int y = 0; y < height; ++y) {
        QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < width; ++x) {
            QRgb p = line[x];
            int r = qRed(p);
            int g = qGreen(p);
            int b = qBlue(p);

            int outR = lutR[r];
            int outG = lutG[g];
            int outB = lutB[b];

            if (boostVivid) {
                int gray = (306 * outR + 601 * outG + 117 * outB) >> 10;
                outR = qBound(0, gray + (((outR - gray) * vividSatFP + 512) >> 10), 255);
                outG = qBound(0, gray + (((outG - gray) * vividSatFP + 512) >> 10), 255);
                outB = qBound(0, gray + (((outB - gray) * vividSatFP + 512) >> 10), 255);
            }

            bool isNeutralSample = (sampleRefR >= 0.0 &&
                                    std::abs(r - sampleRefR) <= 12 &&
                                    std::abs(g - sampleRefG) <= 12 &&
                                    std::abs(b - sampleRefB) <= 12);

            // Skin Tone Protection:
            // Detect real human skin melanin chromaticity (excludes neutral sample points, yellow walls, and yellow lights)
            if (options.protectSkinTones && !isNeutralSample && (r > g + 8) && (g > b + 4) && ((r - b) < 2.8 * (r - g))) {
                int hVal, sVal, vVal;
                rgbToHsv(r, g, b, hVal, sVal, vVal);
                // Human skin tone hue range is tightly bounded: 8° - 38° or 350° - 360°
                if ((hVal <= 38 || hVal >= 350) && sVal >= 25 && sVal <= 180 && vVal >= 55 && vVal <= 245) {
                    // Calculate skin confidence factor (peaked at classic skin hue ~22°)
                    int hueDiff = (hVal <= 38) ? std::abs(hVal - 22) : std::abs(hVal - 360 - 22);
                    double skinConfidence = qBound(0.0, 1.0 - (hueDiff / 20.0), 1.0);

                    // Compute healthy warm melanin skin target:
                    // Preserve natural peach/golden warmth: R has healthy vitality, B is controlled relative to G
                    int targetR = qBound(0, static_cast<int>(outR * 1.08 + 8), 255);
                    int targetG = outG;
                    int targetB = qBound(0, std::min(outB, static_cast<int>(outG * 0.82)), 255);

                    // If auto white balance stripped too much color difference (outR - outB), restore vitality
                    if (outR - outB < 35) {
                        targetR = std::min(255, targetR + 6);
                        targetB = std::max(0, targetB - 8);
                    }

                    double blendWeight = 0.70 * skinConfidence;
                    outR = static_cast<int>(outR * (1.0 - blendWeight) + targetR * blendWeight);
                    outG = static_cast<int>(outG * (1.0 - blendWeight) + targetG * blendWeight);
                    outB = static_cast<int>(outB * (1.0 - blendWeight) + targetB * blendWeight);
                }
            }

            line[x] = qRgba(outR, outG, outB, qAlpha(p));
        }
    }

    // 7. Edge-Preserving Bilateral Shadow Denoise (cleans sensor grain & chroma noise in lifted darks)
    if (options.autoDenoiseShadows) {
        // Targets shadow regions (luma < 90) where digital sensor grain & color speckles appear
        QImage denoised = result;
        for (int y = 1; y < height - 1; ++y) {
            const QRgb *prev = reinterpret_cast<const QRgb*>(result.constScanLine(y - 1));
            const QRgb *curr = reinterpret_cast<const QRgb*>(result.constScanLine(y));
            const QRgb *next = reinterpret_cast<const QRgb*>(result.constScanLine(y + 1));
            QRgb *outLine = reinterpret_cast<QRgb*>(denoised.scanLine(y));

            for (int x = 1; x < width - 1; ++x) {
                QRgb p = curr[x];
                int r = qRed(p);
                int g = qGreen(p);
                int b = qBlue(p);
                int luma = (306 * r + 601 * g + 117 * b) >> 10;

                if (luma < 90) {
                    // Shadow strength factor: 1.0 at deep blacks down to 0.0 at luma 90
                    double shadowStrength = (90.0 - luma) / 90.0;

                    // Bilateral filter: samples 3x3 neighborhood, weighting neighbors by luminance similarity
                    // Smooths sensor grain and chroma speckles while keeping sharp edges crisp
                    int sumR = r * 3;
                    int sumG = g * 3;
                    int sumB = b * 3;
                    int totalW = 3;

                    const QRgb neighbors[8] = {
                        prev[x - 1], prev[x], prev[x + 1],
                        curr[x - 1],          curr[x + 1],
                        next[x - 1], next[x], next[x + 1]
                    };

                    for (int n = 0; n < 8; ++n) {
                        QRgb np = neighbors[n];
                        int nr = qRed(np);
                        int ng = qGreen(np);
                        int nb = qBlue(np);
                        int nLuma = (306 * nr + 601 * ng + 117 * nb) >> 10;

                        int diff = std::abs(luma - nLuma);
                        if (diff < 36) {
                            int w = 36 - diff;
                            sumR += nr * w;
                            sumG += ng * w;
                            sumB += nb * w;
                            totalW += w;
                        }
                    }

                    int cleanR = sumR / totalW;
                    int cleanG = sumG / totalW;
                    int cleanB = sumB / totalW;

                    double blendWeight = shadowStrength * 0.90;
                    int finalR = static_cast<int>(r * (1.0 - blendWeight) + cleanR * blendWeight);
                    int finalG = static_cast<int>(g * (1.0 - blendWeight) + cleanG * blendWeight);
                    int finalB = static_cast<int>(b * (1.0 - blendWeight) + cleanB * blendWeight);

                    outLine[x] = qRgba(finalR, finalG, finalB, qAlpha(p));
                }
            }
        }
        result = denoised;
    }

    // 8. Intensity Blending (0% = untouched, 100% = full, up to 150%)
    if (options.intensity != 100) {
        double factor = options.intensity / 100.0;
        result = blend(src, result, factor);
    }

    return result;
}

QImage ImageProcessor::pixelateRegion(const QImage &src, const QRect &region, int blockSize)
{
    if (src.isNull() || region.isEmpty()) return src;
    blockSize = qBound(4, blockSize, 64);

    const QImage::Format fmt = src.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32;
    QImage result = src.convertToFormat(fmt);

    QRect bounds = region.intersected(result.rect());
    if (bounds.isEmpty()) return result;

    for (int y = bounds.top(); y <= bounds.bottom(); y += blockSize) {
        for (int x = bounds.left(); x <= bounds.right(); x += blockSize) {
            QRect block(x, y, blockSize, blockSize);
            block = block.intersected(bounds);

            // Calculate average color inside the block
            qint64 sumR = 0, sumG = 0, sumB = 0, sumA = 0;
            int pixelCount = 0;

            for (int by = block.top(); by <= block.bottom(); ++by) {
                const QRgb *line = reinterpret_cast<const QRgb*>(result.constScanLine(by));
                for (int bx = block.left(); bx <= block.right(); ++bx) {
                    QRgb p = line[bx];
                    sumR += qRed(p);
                    sumG += qGreen(p);
                    sumB += qBlue(p);
                    sumA += qAlpha(p);
                    ++pixelCount;
                }
            }

            if (pixelCount > 0) {
                QRgb avgColor = qRgba(sumR / pixelCount, sumG / pixelCount, sumB / pixelCount, sumA / pixelCount);
                for (int by = block.top(); by <= block.bottom(); ++by) {
                    QRgb *line = reinterpret_cast<QRgb*>(result.scanLine(by));
                    for (int bx = block.left(); bx <= block.right(); ++bx) {
                        line[bx] = avgColor;
                    }
                }
            }
        }
    }

    return result;
}

QImage ImageProcessor::blurRegion(const QImage &src, const QRect &region, int radius)
{
    if (src.isNull() || region.isEmpty()) return src;
    QRect bounds = region.intersected(src.rect());
    if (bounds.isEmpty()) return src;

    QImage sub = src.copy(bounds);
    QImage blurredSub = applyBlur(sub, radius);

    QImage result = src;
    QPainter p(&result);
    p.drawImage(bounds.topLeft(), blurredSub);
    p.end();

    return result;
}

void ImageProcessor::computeHistogram(const QImage &src,
                                     QVector<int> &outRed,
                                     QVector<int> &outGreen,
                                     QVector<int> &outBlue,
                                     QVector<int> &outLuma,
                                     bool &outClippedShadows,
                                     bool &outClippedHighlights)
{
    outRed.fill(0, 256);
    outGreen.fill(0, 256);
    outBlue.fill(0, 256);
    outLuma.fill(0, 256);
    outClippedShadows = false;
    outClippedHighlights = false;

    if (src.isNull()) return;

    const QImage img = (src.format() == QImage::Format_RGB32 ||
                        src.format() == QImage::Format_ARGB32 ||
                        src.format() == QImage::Format_ARGB32_Premultiplied)
                       ? src : src.convertToFormat(QImage::Format_RGB32);

    const int width = img.width();
    const int height = img.height();
    if (width == 0 || height == 0) return;

    // Sub-sample to ~320px width for instantaneous calculation (<0.05ms) during live slider drags
    const int step = std::max(1, width / 320);
    qint64 sampledPixels = 0;
    int shadowCount = 0;
    int highlightCount = 0;

    for (int y = 0; y < height; y += step) {
        const QRgb *line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < width; x += step) {
            QRgb p = line[x];
            int r = qRed(p);
            int g = qGreen(p);
            int b = qBlue(p);
            int luma = (306 * r + 601 * g + 117 * b) >> 10;

            outRed[r]++;
            outGreen[g]++;
            outBlue[b]++;
            outLuma[luma]++;

            if (luma <= 3) ++shadowCount;
            if (luma >= 252) ++highlightCount;
            ++sampledPixels;
        }
    }

    if (sampledPixels == 0) return;

    // Flag clipping if more than 0.8% of pixels are pinned at extremes
    const int clipThreshold = static_cast<int>(sampledPixels * 0.008);
    outClippedShadows = (shadowCount > clipThreshold);
    outClippedHighlights = (highlightCount > clipThreshold);
}

QString ImageProcessor::presetDisplayName(FilterPreset preset)
{
    switch (preset) {
        case FilterPreset::Original:        return QCoreApplication::translate("ImageProcessor", "Original");
        case FilterPreset::TealAndOrange:   return QCoreApplication::translate("ImageProcessor", "Teal & Orange");
        case FilterPreset::VintageSepia:    return QCoreApplication::translate("ImageProcessor", "Vintage Sepia");
        case FilterPreset::RetroFilm:       return QCoreApplication::translate("ImageProcessor", "Retro Film");
        case FilterPreset::FilmNoir:        return QCoreApplication::translate("ImageProcessor", "Film Noir (B&W)");
        case FilterPreset::RedFilterBW:     return QCoreApplication::translate("ImageProcessor", "Red Filter (Sky B&W)");
        case FilterPreset::OrangeFilterBW:  return QCoreApplication::translate("ImageProcessor", "Orange Filter (Skin B&W)");
        case FilterPreset::GoldenHour:      return QCoreApplication::translate("ImageProcessor", "Golden Hour");
        case FilterPreset::NordicCool:      return QCoreApplication::translate("ImageProcessor", "Nordic Cool");
        case FilterPreset::CrossProcess:    return QCoreApplication::translate("ImageProcessor", "Cross Process");
        case FilterPreset::Cyberpunk:       return QCoreApplication::translate("ImageProcessor", "Cyberpunk Shift");
        case FilterPreset::DocumentEnhance: return QCoreApplication::translate("ImageProcessor", "Document & Text");
    }
    return QString();
}

QString ImageProcessor::presetDescription(FilterPreset preset)
{
    switch (preset) {
        case FilterPreset::Original:        return QCoreApplication::translate("ImageProcessor", "No filter applied");
        case FilterPreset::TealAndOrange:   return QCoreApplication::translate("ImageProcessor", "Hollywood cinematic color grading");
        case FilterPreset::VintageSepia:    return QCoreApplication::translate("ImageProcessor", "Classic antique sepia toning");
        case FilterPreset::RetroFilm:       return QCoreApplication::translate("ImageProcessor", "Analog matte shadows and soft warmth");
        case FilterPreset::FilmNoir:        return QCoreApplication::translate("ImageProcessor", "High contrast dramatic monochrome");
        case FilterPreset::RedFilterBW:     return QCoreApplication::translate("ImageProcessor", "Deep sky contrast and bright foliage");
        case FilterPreset::OrangeFilterBW:  return QCoreApplication::translate("ImageProcessor", "Smooth flattering portrait skin tones");
        case FilterPreset::GoldenHour:      return QCoreApplication::translate("ImageProcessor", "Warm amber sunset glow");
        case FilterPreset::NordicCool:      return QCoreApplication::translate("ImageProcessor", "Glacial atmosphere with cyan undertones");
        case FilterPreset::CrossProcess:    return QCoreApplication::translate("ImageProcessor", "High saturation punchy lomo look");
        case FilterPreset::Cyberpunk:       return QCoreApplication::translate("ImageProcessor", "Vibrant neon magenta and blue night shift");
        case FilterPreset::DocumentEnhance: return QCoreApplication::translate("ImageProcessor", "Sharp black text on clean white paper");
    }
    return QString();
}

QImage ImageProcessor::instantAlpha(const QImage &src,
                                   const QColor &targetColor,
                                   int tolerance,
                                   bool contiguousOnly,
                                   const QPoint &seedPoint,
                                   int smoothFalloff)
{
    if (src.isNull()) return QImage();

    QImage result = src.convertToFormat(QImage::Format_ARGB32);
    const int w = result.width();
    const int h = result.height();

    int targetR = targetColor.red();
    int targetG = targetColor.green();
    int targetB = targetColor.blue();

    // 441.67 is max Euclidean RGB distance: sqrt(255^2 * 3)
    const double maxDist = 442.0;
    double threshDist = (std::clamp(tolerance, 0, 100) / 100.0) * maxDist;
    double falloffDist = (std::clamp(smoothFalloff, 0, 100) / 100.0) * maxDist;
    if (falloffDist < 1.0) falloffDist = 1.0;

    auto colorDistance = [targetR, targetG, targetB](QRgb px) -> double {
        int dr = qRed(px) - targetR;
        int dg = qGreen(px) - targetG;
        int db = qBlue(px) - targetB;
        return std::sqrt(static_cast<double>(dr * dr + dg * dg + db * db));
    };

    if (!contiguousOnly) {
        // Global color keying across the entire image
        for (int y = 0; y < h; ++y) {
            QRgb *row = reinterpret_cast<QRgb*>(result.scanLine(y));
            for (int x = 0; x < w; ++x) {
                QRgb pixel = row[x];
                double dist = colorDistance(pixel);
                if (dist <= threshDist) {
                    row[x] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel), 0);
                } else if (dist <= threshDist + falloffDist) {
                    double factor = (dist - threshDist) / falloffDist;
                    int alpha = std::clamp(static_cast<int>(qAlpha(pixel) * factor), 0, 255);
                    row[x] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel), alpha);
                }
            }
        }
    } else {
        // Contiguous Flood-Fill from seed points (BFS)
        std::vector<uint8_t> visited(w * h, 0);
        std::queue<QPoint> queue;

        if (seedPoint.x() >= 0 && seedPoint.x() < w && seedPoint.y() >= 0 && seedPoint.y() < h) {
            queue.push(seedPoint);
            visited[seedPoint.y() * w + seedPoint.x()] = 1;
        } else {
            // Seed from 4 outer corners by default
            const QPoint corners[4] = { {0, 0}, {w - 1, 0}, {0, h - 1}, {w - 1, h - 1} };
            for (const auto &c : corners) {
                if (c.x() >= 0 && c.x() < w && c.y() >= 0 && c.y() < h) {
                    int idx = c.y() * w + c.x();
                    if (!visited[idx]) {
                        visited[idx] = 1;
                        queue.push(c);
                    }
                }
            }
        }

        const int dx[4] = { 1, -1, 0, 0 };
        const int dy[4] = { 0, 0, 1, -1 };

        while (!queue.empty()) {
            QPoint pt = queue.front();
            queue.pop();

            int px = pt.x();
            int py = pt.y();
            QRgb *row = reinterpret_cast<QRgb*>(result.scanLine(py));
            QRgb pixel = row[px];
            double dist = colorDistance(pixel);

            if (dist <= threshDist) {
                row[px] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel), 0);
            } else if (dist <= threshDist + falloffDist) {
                double factor = (dist - threshDist) / falloffDist;
                int alpha = std::clamp(static_cast<int>(qAlpha(pixel) * factor), 0, 255);
                row[px] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel), alpha);
            } else {
                continue;
            }

            for (int i = 0; i < 4; ++i) {
                int nx = px + dx[i];
                int ny = py + dy[i];
                if (nx >= 0 && nx < w && ny >= 0 && ny < h) {
                    int idx = ny * w + nx;
                    if (!visited[idx]) {
                        visited[idx] = 1;
                        QRgb nPixel = reinterpret_cast<const QRgb*>(result.constScanLine(ny))[nx];
                        if (colorDistance(nPixel) <= threshDist + falloffDist) {
                            queue.push(QPoint(nx, ny));
                        }
                    }
                }
            }
        }
    }

    return result;
}

namespace {

inline float clamp01f(float v)
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

inline float smoothstepf(float edge0, float edge1, float x)
{
    const float t = clamp01f((x - edge0) / std::max(1e-5f, edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

inline float hash12f(float x, float y)
{
    float p3x = std::fmod(std::fabs(x) * 0.1031f, 1.0f);
    float p3y = std::fmod(std::fabs(y) * 0.1031f, 1.0f);
    float p3z = p3x;
    const float dotVal = p3x * (p3y + 33.33f) + p3y * (p3z + 33.33f) + p3z * (p3x + 33.33f);
    p3x += dotVal;
    p3y += dotVal;
    p3z += dotVal;
    const float prod = (p3x + p3y) * p3z;
    return prod - std::floor(prod);
}

inline void applyPresetLookCpu(float &r, float &g, float &b, int pid)
{
    const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    if (pid == 1) {
        const float lr = 0.035f + (1.0f - 0.035f) * r;
        const float lg = 0.028f + (0.985f - 0.028f) * g;
        const float lb = 0.024f + (0.955f - 0.024f) * b;
        r = clamp01f(luma + (lr - luma) * 1.08f);
        g = clamp01f(luma + (lg - luma) * 1.08f);
        b = clamp01f(luma + (lb - luma) * 1.08f);
    } else if (pid == 2) {
        const float sr = r * r * (3.0f - 2.0f * r);
        const float sg = g * g * (3.0f - 2.0f * g);
        const float sb = b * b * (3.0f - 2.0f * b);
        r = clamp01f(r + (sr - r) * 0.35f + 0.06f * luma);
        g = clamp01f(g + (sg - g) * 0.35f + 0.045f * (1.0f - luma) + 0.025f * luma);
        b = clamp01f(b + (sb - b) * 0.35f + 0.065f * (1.0f - luma) - 0.03f * luma);
    } else if (pid == 3) {
        const float cr = r * 0.96f;
        const float cg = g * 0.99f;
        const float cb = b * 1.04f;
        r = clamp01f(cr + (cr * cr * (3.0f - 2.0f * cr) - cr) * 0.28f);
        g = clamp01f(cg + (cg * cg * (3.0f - 2.0f * cg) - cg) * 0.28f);
        b = clamp01f(cb + (cb * cb * (3.0f - 2.0f * cb) - cb) * 0.28f);
    } else if (pid == 4) {
        const float bw = 0.299f * r + 0.587f * g + 0.114f * b;
        const float sc = bw * bw * (3.0f - 2.0f * bw);
        r = g = b = clamp01f(bw + (sc - bw) * 0.42f);
    } else if (pid == 5) {
        const float mr = 0.06f + r * 0.88f;
        const float mg = 0.06f + g * 0.88f;
        const float mb = 0.06f + b * 0.88f;
        r = clamp01f(luma + (mr - luma) * 0.86f);
        g = clamp01f(luma + (mg - luma) * 0.86f);
        b = clamp01f(luma + (mb - luma) * 0.86f);
    }
}

} // namespace

QImage ImageProcessor::applyStudioAdjustments(const QImage &src, const ImageAdjustments &adj)
{
    if (src.isNull() || adj.isIdentity()) {
        return src;
    }

    const bool hasAlpha = src.hasAlphaChannel();
    const QImage base = src.convertToFormat(hasAlpha ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    QImage out(base.size(), base.format());

    const int w = base.width();
    const int h = base.height();
    if (w <= 0 || h <= 0) {
        return src;
    }

    const bool needUnsharp = (std::fabs(adj.clarity) > 1e-4f || adj.sharpen > 1e-4f);
    const float expScale = std::exp2(adj.exposure);
    const float wbR = 1.0f + adj.temperature * 0.22f + adj.tint * 0.08f;
    const float wbG = 1.0f - adj.tint * 0.14f;
    const float wbB = 1.0f - adj.temperature * 0.22f + adj.tint * 0.08f;
    const float ctGain = (adj.contrast >= 0.0f) ? (1.0f + adj.contrast * 1.35f)
                                                : (1.0f + adj.contrast * 0.65f);

    const unsigned int hwThreads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    const int numThreads = (w * h >= 128 * 128) ? static_cast<int>(hwThreads) : 1;

    auto processRows = [&](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            const QRgb *srcLine = reinterpret_cast<const QRgb *>(base.constScanLine(y));
            const QRgb *topLine = needUnsharp ? reinterpret_cast<const QRgb *>(base.constScanLine(std::max(0, y - 2))) : nullptr;
            const QRgb *botLine = needUnsharp ? reinterpret_cast<const QRgb *>(base.constScanLine(std::min(h - 1, y + 2))) : nullptr;
            QRgb *dstLine = reinterpret_cast<QRgb *>(out.scanLine(y));

            const float uvY = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
            const float vigDy = (uvY - 0.5f) * 2.0f;

            for (int x = 0; x < w; ++x) {
                const QRgb px = srcLine[x];
                const int alpha = qAlpha(px);
                if (hasAlpha && alpha == 0) {
                    dstLine[x] = px;
                    continue;
                }

                float r = qRed(px) * (1.0f / 255.0f);
                float g = qGreen(px) * (1.0f / 255.0f);
                float b = qBlue(px) * (1.0f / 255.0f);

                // 1. White Balance
                if (std::fabs(adj.temperature) > 1e-4f || std::fabs(adj.tint) > 1e-4f) {
                    r = clamp01f(r * wbR);
                    g = clamp01f(g * wbG);
                    b = clamp01f(b * wbB);
                }

                // 2. Exposure & Brightness
                if (std::fabs(adj.exposure) > 1e-4f) {
                    auto expChan = [expScale](float c) {
                        float lin = std::pow(std::max(0.0f, c), 2.2f) * expScale;
                        if (lin > 0.85f) {
                            lin = lin / (1.0f + (lin - 0.85f) * 0.35f);
                        }
                        return clamp01f(std::pow(std::max(0.0f, lin), 1.0f / 2.2f));
                    };
                    r = expChan(r);
                    g = expChan(g);
                    b = expChan(b);
                }
                if (std::fabs(adj.brightness) > 1e-4f) {
                    r = clamp01f(r + adj.brightness * 0.35f * (1.0f - r * 0.45f));
                    g = clamp01f(g + adj.brightness * 0.35f * (1.0f - g * 0.45f));
                    b = clamp01f(b + adj.brightness * 0.35f * (1.0f - b * 0.45f));
                }

                // 3. Tonal Zones
                if (std::fabs(adj.highlights) > 1e-4f || std::fabs(adj.shadows) > 1e-4f ||
                    std::fabs(adj.whites) > 1e-4f || std::fabs(adj.blacks) > 1e-4f) {
                    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    const float shMask = 1.0f - smoothstepf(0.0f, 0.55f, lum);
                    const float hiMask = smoothstepf(0.45f, 1.0f, lum);
                    const float blMask = 1.0f - smoothstepf(0.0f, 0.25f, lum);
                    const float whMask = smoothstepf(0.75f, 1.0f, lum);
                    const float delta = adj.shadows * 0.32f * shMask
                                      + adj.highlights * 0.32f * hiMask
                                      + adj.whites * 0.24f * whMask
                                      + adj.blacks * 0.22f * blMask;
                    r = clamp01f(r + delta);
                    g = clamp01f(g + delta);
                    b = clamp01f(b + delta);
                }

                // 4. Contrast
                if (std::fabs(adj.contrast) > 1e-4f) {
                    r = clamp01f((r - 0.5f) * ctGain + 0.5f);
                    g = clamp01f((g - 0.5f) * ctGain + 0.5f);
                    b = clamp01f((b - 0.5f) * ctGain + 0.5f);
                }

                // 5. Clarity & Sharpen
                if (needUnsharp) {
                    const int xl = std::max(0, x - 2);
                    const int xr = std::min(w - 1, x + 2);
                    const QRgb p0 = topLine[xl];
                    const QRgb p1 = topLine[xr];
                    const QRgb p2 = botLine[xl];
                    const QRgb p3 = botLine[xr];
                    const float br = (qRed(p0) + qRed(p1) + qRed(p2) + qRed(p3)) * (0.25f / 255.0f);
                    const float bg = (qGreen(p0) + qGreen(p1) + qGreen(p2) + qGreen(p3)) * (0.25f / 255.0f);
                    const float bb = (qBlue(p0) + qBlue(p1) + qBlue(p2) + qBlue(p3)) * (0.25f / 255.0f);
                    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    const float midMask = 4.0f * lum * (1.0f - lum);
                    const float amt = adj.clarity * 0.85f * midMask + adj.sharpen * 1.10f;
                    r = clamp01f(r + (r - br) * amt);
                    g = clamp01f(g + (g - bg) * amt);
                    b = clamp01f(b + (b - bb) * amt);
                }

                // 6. Vibrance & Saturation
                if (std::fabs(adj.vibrance) > 1e-4f || std::fabs(adj.saturation) > 1e-4f) {
                    const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    const float curSat = std::max({r, g, b}) - std::min({r, g, b});
                    const float weight = std::max(0.0f, (1.0f + adj.vibrance * (1.0f - curSat)) * (1.0f + adj.saturation));
                    r = clamp01f(luma + (r - luma) * weight);
                    g = clamp01f(luma + (g - luma) * weight);
                    b = clamp01f(luma + (b - luma) * weight);
                }

                // 7. Preset Look
                if (adj.presetId > 0 && adj.presetAmount > 1e-4f) {
                    float pr = r, pg = g, pb = b;
                    applyPresetLookCpu(pr, pg, pb, adj.presetId);
                    const float mixAmt = clamp01f(adj.presetAmount);
                    r = r + (pr - r) * mixAmt;
                    g = g + (pg - g) * mixAmt;
                    b = b + (pb - b) * mixAmt;
                }

                // 8. Vignette
                const float uvX = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                if (std::fabs(adj.vignette) > 1e-4f) {
                    const float vigDx = (uvX - 0.5f) * 2.0f;
                    const float r2 = vigDx * vigDx + vigDy * vigDy;
                    const float mask = smoothstepf(0.35f, 1.85f, r2);
                    const float target = (adj.vignette < 0.0f) ? 0.0f : 1.0f;
                    const float amt = std::min(1.0f, std::fabs(adj.vignette) * 0.78f * mask);
                    r = r + (target - r) * amt;
                    g = g + (target - g) * amt;
                    b = b + (target - b) * amt;
                }

                // 9. Analog Grain
                if (adj.grain > 1e-4f) {
                    const float n = hash12f(static_cast<float>(x), static_cast<float>(y)) - 0.5f;
                    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    const float grainMask = 1.0f - 0.55f * std::fabs(2.0f * lum - 1.0f);
                    const float dg = n * adj.grain * 0.16f * grainMask;
                    r = clamp01f(r + dg);
                    g = clamp01f(g + dg);
                    b = clamp01f(b + dg);
                }

                dstLine[x] = hasAlpha ? qRgba(qRound(r * 255.0f), qRound(g * 255.0f), qRound(b * 255.0f), alpha)
                                      : qRgb(qRound(r * 255.0f), qRound(g * 255.0f), qRound(b * 255.0f));
            }
        }
    };

    if (numThreads <= 1) {
        processRows(0, h);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(numThreads));
        const int rowsPerThread = (h + numThreads - 1) / numThreads;
        for (int t = 0; t < numThreads; ++t) {
            const int y0 = t * rowsPerThread;
            const int y1 = std::min(h, y0 + rowsPerThread);
            if (y0 < y1) {
                workers.emplace_back(processRows, y0, y1);
            }
        }
        for (auto &th : workers) {
            th.join();
        }
    }

    return out;
}
