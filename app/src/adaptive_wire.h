// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace adaptive {
inline constexpr unsigned rate = 48000, samples = 1200, payload = 656, header = 12;
inline constexpr std::array<uint8_t, 40> capabilities{
    0xd7, 0, 0, 0, 0xad, 0, 0x12, 0x0a, 0x50, 0x64, 0x64, 0x64, 0xff, 0xff, 0, 1,
    0x92, 0, 0, 0x0f, 2, 3, 3, 3, 0, 0xaa, 2};
inline uint8_t stereo_mode(const uint8_t *data, size_t length) {
    if (length != capabilities.size() || data[15] != 1 || !(data[6] & 0x10)) return 0;
    for (size_t i = 0; i < 6; ++i)
        if (data[i] != capabilities[i]) return 0;
    return data[7] & 2 ? 2 : data[7] & 8;
}
inline void rtp(uint8_t *out, uint16_t seq, uint32_t timestamp) {
    out[0] = 0x80;
    out[1] = 0x60;
    out[2] = static_cast<uint8_t>(seq >> 8);
    out[3] = static_cast<uint8_t>(seq);
    for (unsigned i = 0; i < 4; ++i) out[4 + i] = static_cast<uint8_t>(timestamp >> (24 - 8 * i));
    out[8] = out[9] = out[10] = 0;
    out[11] = 0xa3;
}
} // namespace adaptive
