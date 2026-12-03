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
inline bool advertised(const uint8_t *data, size_t length) {
    if (length < 6) return false;
    for (size_t i = 0; i < 6; ++i)
        if (data[i] != capabilities[i]) return false;
    return true;
}
// R2 capability data ends at its 00 AA marker. Configuration adds the
// 24-bit flag at offset 26; trailing reserved bytes are not capability bits.
inline const char *profile_reason(const uint8_t *data, size_t length) {
    if (!advertised(data, length)) return "not aptX Adaptive";
    if (length < 17 || length > capabilities.size()) return "invalid capability length";
    if (data[15] != 1) return "unsupported extension version (R2 required)";
    if (length < 26 || data[24] != 0 || data[25] != 0xaa) return "missing R2 capability marker";
    if (!(data[6] & 0x10)) return "48 kHz absent";
    if (!(data[7] & 0x0a)) return "stereo and joint stereo absent";
    return nullptr;
}

inline uint8_t stereo_mode(const uint8_t *data, size_t length) {
    if (profile_reason(data, length)) return 0;
    return data[7] & 2 ? 2 : 8;
}
} // namespace adaptive
