/**
 * @file mini_qr_encoder.h
 * @brief Lightweight, zero-dependency ISO/IEC 18004 QR Code encoder (Byte mode, Versions 1-10, EC Level M).
 *
 * Provides a self-contained fallback QR generator for ShareDialog so local LAN QR sharing works
 * on every Linux distribution even when libqrencode is not installed at build time.
 */

#pragma once

#include <QByteArray>
#include <QVector>
#include <array>
#include <cstdint>
#include <limits>
#include <algorithm>

namespace MiniQr {

/**
 * @struct QrMatrix
 * @brief Square boolean QR code module matrix (true = dark module, false = light module).
 */
struct QrMatrix {
    int size = 0;            ///< Side length in modules (e.g. 21 for V1, 57 for V10). 0 on error.
    QVector<uint8_t> data;   ///< Row-major module grid of length size * size.

    bool isValid() const { return size > 0 && data.size() == size * size; }
    bool module(int x, int y) const { return data[y * size + x] != 0; }
};

namespace detail {

struct VersionSpec {
    int version;
    int totalDataCodewords;
    int eccPerBlock;
    int numBlocksG1;
    int dataPerBlockG1;
    int numBlocksG2;
    int dataPerBlockG2;
};

// Exact ISO/IEC 18004 Error Correction Level M specifications for Versions 1..10
constexpr VersionSpec kVersionSpecsM[10] = {
    {  1,  16, 10, 1, 16, 0,  0 },
    {  2,  28, 16, 1, 28, 0,  0 },
    {  3,  44, 26, 1, 44, 0,  0 },
    {  4,  64, 18, 2, 32, 0,  0 },
    {  5,  86, 24, 2, 43, 0,  0 },
    {  6, 108, 16, 4, 27, 0,  0 },
    {  7, 124, 18, 4, 31, 0,  0 },
    {  8, 154, 22, 2, 38, 2, 39 },
    {  9, 182, 22, 3, 36, 2, 37 },
    { 10, 216, 26, 4, 43, 1, 44 }
};

inline uint8_t gfMul(uint8_t a, uint8_t b)
{
    uint8_t res = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1) res ^= a;
        const bool hi = (a & 0x80) != 0;
        a <<= 1;
        if (hi) a ^= 0x1D; // Primitive polynomial x^8 + x^4 + x^3 + x^2 + 1
        b >>= 1;
    }
    return res;
}

inline QVector<uint8_t> rsGeneratorPoly(int degree)
{
    QVector<uint8_t> poly(degree, 0);
    poly[degree - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            poly[j] = gfMul(poly[j], root);
            if (j + 1 < degree) {
                poly[j] ^= poly[j + 1];
            }
        }
        root = gfMul(root, 2);
    }
    return poly;
}

inline QVector<uint8_t> rsRemainder(const QVector<uint8_t> &data, const QVector<uint8_t> &gen)
{
    QVector<uint8_t> rem(gen.size(), 0);
    for (uint8_t b : data) {
        const uint8_t factor = b ^ rem[0];
        for (int i = 0; i + 1 < rem.size(); ++i) {
            rem[i] = rem[i + 1];
        }
        rem[rem.size() - 1] = 0;
        for (int i = 0; i < gen.size(); ++i) {
            rem[i] ^= gfMul(gen[i], factor);
        }
    }
    return rem;
}

inline QVector<int> alignmentCenters(int version)
{
    if (version == 1) return {};
    const int numAlign = version / 7 + 2;
    const int step = (version == 32) ? 26 : ((version * 4 + numAlign * 2 + 1) / (numAlign * 2 - 2)) * 2;
    QVector<int> res;
    res.reserve(numAlign);
    res.append(6);
    for (int pos = version * 4 + 10; res.size() < numAlign; pos -= step) {
        res.insert(1, pos);
    }
    return res;
}

inline bool maskBit(int mask, int x, int y)
{
    switch (mask) {
    case 0: return ((x + y) % 2) == 0;
    case 1: return (y % 2) == 0;
    case 2: return (x % 3) == 0;
    case 3: return ((x + y) % 3) == 0;
    case 4: return (((y / 2) + (x / 3)) % 2) == 0;
    case 5: return ((x * y) % 2 + (x * y) % 3) == 0;
    case 6: return ((((x * y) % 2) + ((x * y) % 3)) % 2) == 0;
    case 7: return ((((x + y) % 2) + ((x * y) % 3)) % 2) == 0;
    default: return false;
    }
}

inline int formatBitsLevelM(int mask)
{
    // EC Level M format indicator is 00 (0), followed by 3-bit mask ID
    const int data = (0 << 3) | (mask & 7);
    int rem = data;
    for (int i = 0; i < 10; ++i) {
        rem = (rem << 1) ^ (((rem >> 9) & 1) * 0x537);
    }
    return ((data << 10) | rem) ^ 0x5412;
}

inline int versionBits(int version)
{
    int rem = version;
    for (int i = 0; i < 12; ++i) {
        rem = (rem << 1) ^ (((rem >> 11) & 1) * 0x1F25);
    }
    return (version << 12) | rem;
}

inline int computePenalty(const QVector<uint8_t> &m, int sz)
{
    int penalty = 0;

    // Rule 1: runs of 5+ same-colored modules in rows and columns
    for (int y = 0; y < sz; ++y) {
        int run = 1;
        for (int x = 1; x < sz; ++x) {
            if (m[y * sz + x] == m[y * sz + x - 1]) {
                ++run;
                if (run == 5) penalty += 3;
                else if (run > 5) penalty += 1;
            } else {
                run = 1;
            }
        }
    }
    for (int x = 0; x < sz; ++x) {
        int run = 1;
        for (int y = 1; y < sz; ++y) {
            if (m[y * sz + x] == m[(y - 1) * sz + x]) {
                ++run;
                if (run == 5) penalty += 3;
                else if (run > 5) penalty += 1;
            } else {
                run = 1;
            }
        }
    }

    // Rule 2: 2x2 blocks of same color
    for (int y = 0; y < sz - 1; ++y) {
        for (int x = 0; x < sz - 1; ++x) {
            const uint8_t c = m[y * sz + x];
            if (c == m[y * sz + x + 1] && c == m[(y + 1) * sz + x] && c == m[(y + 1) * sz + x + 1]) {
                penalty += 3;
            }
        }
    }

    // Rule 4: dark module ratio balance
    int dark = 0;
    for (uint8_t v : m) {
        if (v) ++dark;
    }
    const int total = sz * sz;
    const int k = (std::abs(dark * 20 - total * 10) + total - 1) / total - 1;
    if (k > 0) penalty += k * 10;

    return penalty;
}

} // namespace detail

/**
 * @brief Encodes an arbitrary UTF-8 byte sequence into an ISO/IEC 18004 QR matrix (Level M).
 * @param payload UTF-8 bytes to encode (up to 213 bytes for Version 10-M).
 * @return Valid QrMatrix on success, or empty QrMatrix (size == 0) if payload exceeds capacity.
 */
inline QrMatrix encodeBytes(const QByteArray &payload)
{
    const int len = payload.size();
    const detail::VersionSpec *spec = nullptr;
    for (const auto &s : detail::kVersionSpecsM) {
        const int headerBits = 4 + (s.version <= 9 ? 8 : 16);
        const int capBytes = (s.totalDataCodewords * 8 - headerBits) / 8;
        if (len <= capBytes) {
            spec = &s;
            break;
        }
    }
    if (!spec) {
        return QrMatrix{};
    }

    // 1. Build bit stream: Byte mode (0100) + length + payload + terminator + pad bytes
    QVector<uint8_t> bits;
    bits.reserve(spec->totalDataCodewords * 8);
    auto appendBits = [&bits](uint32_t val, int count) {
        for (int i = count - 1; i >= 0; --i) {
            bits.append(static_cast<uint8_t>((val >> i) & 1U));
        }
    };

    appendBits(0x4, 4); // Byte mode
    appendBits(static_cast<uint32_t>(len), spec->version <= 9 ? 8 : 16);
    for (int i = 0; i < len; ++i) {
        appendBits(static_cast<uint8_t>(payload[i]), 8);
    }

    const int totalDataBits = spec->totalDataCodewords * 8;
    const int termBits = std::min(4, static_cast<int>(totalDataBits - bits.size()));
    appendBits(0, termBits);
    while ((bits.size() % 8) != 0) {
        bits.append(0);
    }

    QVector<uint8_t> dataCw;
    dataCw.reserve(spec->totalDataCodewords);
    for (int i = 0; i < bits.size(); i += 8) {
        uint8_t b = 0;
        for (int j = 0; j < 8; ++j) {
            b = static_cast<uint8_t>((b << 1) | bits[i + j]);
        }
        dataCw.append(b);
    }
    for (int padIdx = 0; dataCw.size() < spec->totalDataCodewords; ++padIdx) {
        dataCw.append((padIdx % 2 == 0) ? 0xEC : 0x11);
    }

    // 2. Split into RS blocks, compute ECC, and interleave
    const QVector<uint8_t> gen = detail::rsGeneratorPoly(spec->eccPerBlock);
    QVector<QVector<uint8_t>> dataBlocks;
    QVector<QVector<uint8_t>> eccBlocks;
    int offset = 0;
    for (int i = 0; i < spec->numBlocksG1; ++i) {
        QVector<uint8_t> blk = dataCw.mid(offset, spec->dataPerBlockG1);
        offset += spec->dataPerBlockG1;
        eccBlocks.append(detail::rsRemainder(blk, gen));
        dataBlocks.append(std::move(blk));
    }
    for (int i = 0; i < spec->numBlocksG2; ++i) {
        QVector<uint8_t> blk = dataCw.mid(offset, spec->dataPerBlockG2);
        offset += spec->dataPerBlockG2;
        eccBlocks.append(detail::rsRemainder(blk, gen));
        dataBlocks.append(std::move(blk));
    }

    QVector<uint8_t> finalCw;
    const int maxDataLen = std::max(spec->dataPerBlockG1, spec->dataPerBlockG2);
    for (int i = 0; i < maxDataLen; ++i) {
        for (const auto &blk : dataBlocks) {
            if (i < blk.size()) finalCw.append(blk[i]);
        }
    }
    for (int i = 0; i < spec->eccPerBlock; ++i) {
        for (const auto &ecc : eccBlocks) {
            finalCw.append(ecc[i]);
        }
    }

    // 3. Place function patterns into base matrix
    const int sz = spec->version * 4 + 17;
    QVector<uint8_t> base(sz * sz, 0);
    QVector<uint8_t> isFunc(sz * sz, 0);

    auto setFunc = [&](int x, int y, bool dark) {
        if (x < 0 || y < 0 || x >= sz || y >= sz) return;
        base[y * sz + x] = dark ? 1 : 0;
        isFunc[y * sz + x] = 1;
    };

    // Timing patterns
    for (int i = 0; i < sz; ++i) {
        setFunc(6, i, (i % 2) == 0);
        setFunc(i, 6, (i % 2) == 0);
    }

    // 3 Finder patterns + 1-module separators
    auto drawFinder = [&](int cx, int cy) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int d = std::max(std::abs(dx), std::abs(dy));
                const bool dark = (d != 2 && d != 4);
                setFunc(cx + dx, cy + dy, dark);
            }
        }
    };
    drawFinder(3, 3);
    drawFinder(sz - 4, 3);
    drawFinder(3, sz - 4);

    // Alignment patterns
    const QVector<int> centers = detail::alignmentCenters(spec->version);
    for (int i = 0; i < centers.size(); ++i) {
        for (int j = 0; j < centers.size(); ++j) {
            if ((i == 0 && j == 0) || (i == 0 && j == centers.size() - 1) || (i == centers.size() - 1 && j == 0)) {
                continue;
            }
            const int cx = centers[i];
            const int cy = centers[j];
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int d = std::max(std::abs(dx), std::abs(dy));
                    setFunc(cx + dx, cy + dy, d != 1);
                }
            }
        }
    }

    // Reserve format information areas + fixed dark module
    for (int i = 0; i <= 8; ++i) {
        if (i != 6) {
            setFunc(8, i, false);
            setFunc(i, 8, false);
        }
    }
    for (int i = 0; i < 8; ++i) {
        setFunc(sz - 1 - i, 8, false);
    }
    for (int i = 0; i < 7; ++i) {
        setFunc(8, sz - 1 - i, false);
    }
    setFunc(8, sz - 8, true); // Dark module

    // Version information blocks for Version >= 7
    if (spec->version >= 7) {
        const int vBits = detail::versionBits(spec->version);
        for (int i = 0; i < 18; ++i) {
            const bool bit = ((vBits >> i) & 1) != 0;
            const int a = sz - 11 + (i % 3);
            const int b = i / 3;
            setFunc(a, b, bit);
            setFunc(b, a, bit);
        }
    }

    // 4. Zig-zag place codeword bits
    int bitIdx = 0;
    const int totalFinalBits = finalCw.size() * 8;
    for (int right = sz - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < sz; ++vert) {
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                const bool upward = (((right + 1) & 2) == 0);
                const int y = upward ? (sz - 1 - vert) : vert;
                if (!isFunc[y * sz + x]) {
                    bool bit = false;
                    if (bitIdx < totalFinalBits) {
                        bit = ((finalCw[bitIdx >> 3] >> (7 - (bitIdx & 7))) & 1) != 0;
                        ++bitIdx;
                    }
                    base[y * sz + x] = bit ? 1 : 0;
                }
            }
        }
    }

    // 5. Evaluate all 8 masks and pick the lowest-penalty pattern
    auto applyFormat = [sz](QVector<uint8_t> &m, int mask) {
        const int fBits = detail::formatBitsLevelM(mask);
        for (int i = 0; i <= 5; ++i) m[i * sz + 8] = (fBits >> i) & 1;
        m[7 * sz + 8] = (fBits >> 6) & 1;
        m[8 * sz + 8] = (fBits >> 7) & 1;
        m[8 * sz + 7] = (fBits >> 8) & 1;
        for (int i = 9; i < 15; ++i) m[8 * sz + (14 - i)] = (fBits >> i) & 1;

        for (int i = 0; i < 8; ++i) m[8 * sz + (sz - 1 - i)] = (fBits >> i) & 1;
        for (int i = 8; i < 15; ++i) m[(sz - 15 + i) * sz + 8] = (fBits >> i) & 1;
        m[(sz - 8) * sz + 8] = 1;
    };

    int bestPenalty = std::numeric_limits<int>::max();
    QVector<uint8_t> bestMatrix;

    for (int mask = 0; mask < 8; ++mask) {
        QVector<uint8_t> cand = base;
        for (int y = 0; y < sz; ++y) {
            for (int x = 0; x < sz; ++x) {
                if (!isFunc[y * sz + x] && detail::maskBit(mask, x, y)) {
                    cand[y * sz + x] ^= 1;
                }
            }
        }
        applyFormat(cand, mask);
        const int pen = detail::computePenalty(cand, sz);
        if (pen < bestPenalty) {
            bestPenalty = pen;
            bestMatrix = std::move(cand);
        }
    }

    QrMatrix out;
    out.size = sz;
    out.data = std::move(bestMatrix);
    return out;
}

} // namespace MiniQr
