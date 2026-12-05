// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace buds {
enum : uint8_t { extended_status = 97,
                 noise_update = 119,
                 noise = 120,
                 conversation = 122,
                 equalizer = 134,
                 touch_lock = 144 };
inline constexpr unsigned open = 0x10000;
inline constexpr unsigned open_vendor = 0x10001;
inline constexpr uint8_t vendor_spp_uuid[] = {
    0x2e,
    0x73,
    0xa4,
    0xad,
    0x33,
    0x2d,
    0x41,
    0xfc,
    0x90,
    0xe2,
    0x16,
    0xbe,
    0xf0,
    0x65,
    0x23,
    0xf2,
};
inline uint16_t checksum(const uint8_t *data, size_t size) {
    uint16_t crc = 0;
    while (size--) {
        crc ^= static_cast<uint16_t>(*data++) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = static_cast<uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc;
}
inline std::array<uint8_t, 8> command(uint8_t id, uint8_t value) {
    const uint8_t body[] = {id, value};
    const auto crc = checksum(body, sizeof(body));
    return {0xfd, 4, 0, id, value, static_cast<uint8_t>(crc), static_cast<uint8_t>(crc >> 8), 0xdd};
}
enum class Failure { None,
                     Sdp,
                     ServiceAbsent,
                     Open,
                     StatusTimeout,
                     ChannelClosed };
enum class Model { Unknown,
                   AirPodsPro2Lightning,
                   AirPodsPro2UsbC,
                   AirPodsPro3 };

struct Status {
    int left = -1, right = -1, battery_case = -1, eq = -1, noise_mode = -1, touch = -1, detect = -1;
    bool valid = false;
    bool unavailable = false;
    Failure failure = Failure::None;
    unsigned error = 0;
    bool connecting = false;
    bool apple = false;
    bool control_initialized = false;
    uint64_t channel_open_tick = 0, noise_ready_tick = 0, noise_report_tick = 0;
    bool pro_family = false, battery_received = false, wear_received = false;
    bool adaptive = false;
    Model model = Model::Unknown;
    std::array<bool, 3> charging{};
    std::array<int, 2> wear{-1, -1};
    std::array<uint64_t, 3> battery_time{};
    std::array<int, 3> last_battery{-1, -1, -1};
    int ear_detection = -1, personalized_volume = -1, allow_noise_off = -1;
    enum class CommandOutcome { None,
                                Timeout,
                                SendError,
                                DifferentValue };
    bool command_pending = false, command_failed = false;
    CommandOutcome command_outcome = CommandOutcome::None;
};
inline bool parse_status(const uint8_t *data, size_t size, Status &status, bool vendor_spp = false) {
    if (size < 18 || data[12] > 2 || (!vendor_spp && (data[9] > 6 || data[10] > 1))) return false;
    const auto battery = [](int value) { return value <= 100 ? value : -1; };
    status = {battery(data[2]), battery(data[3]), battery(data[7]), data[9], data[12], vendor_spp ? -1 : data[10],
              !vendor_spp && size > 26 && data[26] <= 1 ? data[26] : -1, true};
    return true;
}
class Decoder {
public:
    template <typename Receive>
    void append(const uint8_t *data, size_t size, Receive receive) {
        while (size--) {
            const auto byte = *data++;
            if (!used_ && byte != 0xfd) continue;
            bytes_[used_++] = byte;
            if (used_ < 3) continue;
            const size_t length = bytes_[1] | ((bytes_[2] & 3u) << 8);
            if (length < 3 || length + 4 > bytes_.size() || (bytes_[2] & 0x20)) {
                used_ = 0;
                continue;
            }
            if (used_ != length + 4) continue;
            const auto crc = checksum(bytes_.data() + 3, length - 2);
            if (bytes_[used_ - 1] == 0xdd && bytes_[used_ - 3] == (crc & 255) && bytes_[used_ - 2] == (crc >> 8))
                receive(bytes_[3], bytes_.data() + 4, length - 3);
            used_ = 0;
        }
    }

private:
    std::array<uint8_t, 512> bytes_{};
    size_t used_ = 0;
};
} // namespace buds
