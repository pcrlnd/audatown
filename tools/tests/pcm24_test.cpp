// SPDX-License-Identifier: GPL-3.0-only
// C++17, with the src directory of the extended control build of Audatown on the include path.
#include <controlbridge/control_pcm24.h>
#include <cassert>
#include <iostream>
#include <vector>

#ifdef NDEBUG
#error Run the PCM regression test with assertions enabled.
#endif

using namespace au::control::services::pcm24;

template<bool Little>
static void encode(unsigned char* p, unsigned value)
{
    p[Little ? 2 : 0] = static_cast<unsigned char>(value >> 16);
    p[1] = static_cast<unsigned char>(value >> 8);
    p[Little ? 0 : 2] = static_cast<unsigned char>(value);
}

template<bool Little>
static void check()
{
    for (unsigned u = 0; u < (1u << 24); ++u) {
        unsigned char bytes[3];
        encode<Little>(bytes, u);
        const auto signedValue = u < (1u << 23) ? int(u) : int(u) - (1 << 24);
        assert(sample<Little>(bytes) == float(double(signedValue) / 8388608.0));
    }
    for (int channels : {1, 2, 4, 8, 10, 11, 16, 22, 23, 24, 25, 26, 128}) {
        for (int mode = 0; mode < 3; ++mode) {
            for (int frames : {1, 19, 8192}) {
                Outputs out{};
                std::vector<unsigned char> data(3 * channels * frames);
                std::vector<float> result(channels * frames, 2.0f);
                for (int c = 0; c < channels; ++c) {
                    const bool active = mode == 0 || (mode == 1 ? c == 3 || c >= 10 : (c % 3 != 0));
                    if (!active) {
                        continue;
                    }
                    out[c] = result.data() + c * frames;
                    for (int i = 0; i < frames; ++i) {
                        const int pos = i * channels + c;
                        encode<Little>(data.data() + 3 * pos, unsigned(pos) * 15739 + 0xff01a6u);
                    }
                }
                assert(unpack<Little>(data.data(), frames, channels, out) == -1);
                for (int c = 0; c < channels; ++c) {
                    if (out[c]) {
                        for (int i = 0; i < frames; ++i) {
                            assert(out[c][i] == sample<Little>(data.data() + 3 * (i * channels + c)));
                        }
                    } else {
                        auto* last = data.data() + 3 * ((frames - 1) * channels + c);
                        for (int byte = 0; byte < 3; ++byte) {
                            last[byte] = 1;
                            assert(unpack<Little>(data.data(), frames, channels, out) == c);
                            last[byte] = 0;
                        }
                    }
                }
            }
        }
    }
}

int main()
{
    check<false>();
    check<true>();
    std::cout << "PCM24: 16777216 codes per byte order, 234 layouts/lengths and last-bit rejection passed\n";
}
