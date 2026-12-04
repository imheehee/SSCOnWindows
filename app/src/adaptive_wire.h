// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace adaptive {
// Maximum Media Codec value preserved by the BTstack AVDTP overlay.
inline constexpr size_t max_capability_size = 196;
// Leave room in the 200-byte command buffer for two SEIDs and service headers.
inline constexpr size_t max_configuration_size = 190;
inline constexpr unsigned rate = 48000, samples = 1200, payload = 656, header = 12;
inline constexpr std::array<uint8_t, 40> capabilities{
    0xd7, 0, 0, 0, 0xad, 0, 0x12, 0x0a, 0x50, 0x64, 0x64, 0x64, 0xff, 0xff, 0, 1,
    0x92, 0, 0, 0x0f, 2, 3, 3, 3, 0, 0xaa, 2};
inline constexpr std::array<uint8_t, 40> source_capabilities{
    0xd7, 0, 0, 0, 0xad, 0, 0x12, 0x0a, 0x50, 0x64, 0x64, 0x64, 0xff, 0xff, 0, 0, 0xaa};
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
    if (length < 17 || length > max_capability_size) return "invalid capability length";
    if (length > max_configuration_size) return "capability exceeds SetConfiguration limit";
    if (data[15] > 1) return "unknown Adaptive extension version";
    if (data[15] == 0 && data[16] != 0xaa) return "missing R1 capability marker";
    if (data[15] == 1 && (length < 26 || data[24] != 0 || data[25] != 0xaa)) return "missing R2 capability marker";
    if (!(data[6] & 0x10)) return "48 kHz absent";
    if (!(data[7] & 0x0a)) return "stereo and joint stereo absent";
    return nullptr;
}

inline uint8_t stereo_mode(const uint8_t *data, size_t length) {
    if (profile_reason(data, length)) return 0;
    return data[7] & 2 ? 2 : 8;
}
struct Endpoint {
    uint8_t seid;
    uint8_t stereo;
    uint8_t length;
    bool r1 = false;
    std::array<uint8_t, 18> r1_data{};
};

inline Endpoint endpoint(uint8_t seid, const uint8_t *data, size_t length) {
    const auto stereo = stereo_mode(data, length);
    if (!stereo) return {};
    Endpoint result{seid, stereo, static_cast<uint8_t>(length)};
    if (data[15] == 0) {
        result.r1 = true;
        std::copy_n(data + 8, std::min<size_t>(length - 8, result.r1_data.size()), result.r1_data.begin());
    }
    return result;
}

inline uint8_t configuration(const Endpoint &endpoint, std::array<uint8_t, max_capability_size> &out) {
    if (!endpoint.seid || endpoint.seid > 62 || (endpoint.stereo != 2 && endpoint.stereo != 8) ||
        endpoint.length < (endpoint.r1 ? 17 : 26) || endpoint.length > max_configuration_size) return 0;
    if (endpoint.r1) {
        out.fill(0);
        std::copy_n(source_capabilities.begin(), 8, out.begin());
        out[7] = endpoint.stereo;
        std::copy_n(endpoint.r1_data.begin(), std::min<size_t>(endpoint.length - 8, endpoint.r1_data.size()), out.begin() + 8);
        for (size_t i = 8; i < 12; ++i)
            if (!out[i]) out[i] = source_capabilities[i];
        out[8] = std::max<uint8_t>(out[8], 0x50);
        return endpoint.length;
    }
    const auto length = std::max<uint8_t>(endpoint.length, 27);
    out.fill(0);
    std::copy_n(capabilities.begin(), std::min<size_t>(capabilities.size(), length), out.begin());
    out[7] = endpoint.stereo;
    return length;
}
} // namespace adaptive
