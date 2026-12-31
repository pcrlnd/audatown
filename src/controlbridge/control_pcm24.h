// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstdint>
#include <cstring>

namespace au::control::services::pcm24 {
// Format validates 1..128 interleaved channels. A null destination means
// "prove digital silence" and must never silently discard a nonzero sample.
using Outputs = std::array<float *, 128>;

template <bool Little> inline float sample(const unsigned char *p) {
    const int value = (p[Little ? 2 : 0] << 16) | (p[1] << 8) | p[Little ? 0 : 2];
    // Sign extension via a bias avoids signed left shifts. Every 24-bit
    // integer and the scale factor are exactly representable in binary32.
    return static_cast<float>((value ^ 0x800000) - 0x800000) * (1.0f / 8388608.0f);
}

inline bool lfeAndObjects(const Outputs &out, int count) {
    if (count < 10) {
        return false;
    }
    for (int c = 0; c < count; ++c) {
        if ((out[c] != nullptr) != (c == 3 || c >= 10)) {
            return false;
        }
    }
    return true;
}

template <bool Little> inline int unpack(const unsigned char *p, int frames, int count, const Outputs &out) {
    const int stride = 3 * count;
    if (lfeAndObjects(out, count)) {
        static constexpr unsigned char zeros[18] = {};
        for (int i = 0; i < frames; ++i, p += stride) {
            if (std::memcmp(p, zeros, 9) != 0 || std::memcmp(p + 12, zeros, 18) != 0) {
                for (int c = 0; c < 10; ++c) {
                    if (c != 3 && std::memcmp(p + 3 * c, zeros, 3) != 0) {
                        return c;
                    }
                }
            }
            out[3][i] = sample<Little>(p + 9);
            for (int c = 10; c < count; ++c) {
                out[c][i] = sample<Little>(p + 3 * c);
            }
        }
    } else {
        for (int i = 0; i < frames; ++i, p += stride) {
            for (int c = 0; c < count; ++c) {
                const auto *s = p + 3 * c;
                if (out[c]) {
                    out[c][i] = sample<Little>(s);
                } else if (s[0] | s[1] | s[2]) {
                    return c;
                }
            }
        }
    }
    return -1;
}
} // namespace au::control::services::pcm24
