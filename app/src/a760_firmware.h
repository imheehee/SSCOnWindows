// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class A760Firmware {
public:
    static A760Firmware prepare(const std::filesystem::path &directory, std::string &report);
    static A760Firmware prepare_startup(bool allow_patch, std::string &report, bool download_missing = false);
    const std::string &device_path() const {
        return device_path_;
    }
    const std::vector<uint8_t> &payload() const {
        return payload_;
    }

private:
    static A760Firmware prepare_impl(const std::filesystem::path &directory, bool startup,
                                     bool allow_patch, bool download_missing, std::string &report);
    std::string device_path_;
    std::vector<uint8_t> payload_;
};

namespace a760 {
inline constexpr size_t fragment_size = 252;
inline constexpr uint32_t patch_version = 0xdfc6d922;

enum class FirmwareState { Unknown,
                           Cold,
                           Patched };

inline FirmwareState firmware_state(uint8_t hci, uint16_t revision, uint8_t lmp,
                                    uint16_t manufacturer, uint16_t subversion) {
    if (hci != 0x0a || lmp != 0x0a || manufacturer != 0x005d) return FirmwareState::Unknown;
    if (revision == (patch_version >> 16) && subversion == (patch_version & 0xffff))
        return FirmwareState::Patched;
    if (revision == 0x000b && subversion == 0x8761) return FirmwareState::Cold;
    return FirmwareState::Unknown;
}

struct Fragment {
    size_t offset;
    size_t length;
    uint8_t index;
};

inline Fragment fragment(size_t payload_size, size_t number) {
    const size_t offset = number * fragment_size;
    const bool last = number == payload_size / fragment_size;
    const size_t index = number == 0 ? 0 : ((number - 1) % 127) + 1;
    return {offset, last ? payload_size % fragment_size : fragment_size,
            static_cast<uint8_t>(index | (last ? 0x80 : 0))};
}

std::vector<uint8_t> build_payload(const std::vector<uint8_t> &fw, const std::vector<uint8_t> &cfg);
} // namespace a760
