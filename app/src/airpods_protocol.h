// SPDX-License-Identifier: MIT
#pragma once
#include "buds_protocol.h"
#include <algorithm>
#include <string_view>

// AAP message fields from the public NTPods protocol notes and airpods-pro-linux.
namespace airpods {
inline constexpr uint16_t psm = 0x1001;
inline constexpr uint8_t handshake[] = {0, 0, 4, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0};
inline constexpr uint8_t features[] = {4, 0, 4, 0, 0x4d, 0, 0xd7, 0, 0, 0, 0, 0, 0, 0};
inline constexpr uint8_t notifications[] = {4, 0, 4, 0, 0x0f, 0, 0xff, 0xff, 0xff, 0xff};
inline constexpr uint32_t open = 0x10002;

inline bool candidate(std::string_view name) {
    return name.find("AirPods Pro") != std::string_view::npos;
}

constexpr buds::Model model_number(std::string_view model) {
    if (model == "A2931" || model == "A2698" || model == "A2699") return buds::Model::AirPodsPro2Lightning;
    if (model == "A3047" || model == "A3048" || model == "A3049") return buds::Model::AirPodsPro2UsbC;
    if (model == "A3063" || model == "A3064" || model == "A3065") return buds::Model::AirPodsPro3;
    return buds::Model::Unknown;
}

inline bool update(const uint8_t *data, size_t size, buds::Status &status) {
    constexpr uint8_t header[]{4, 0, 4, 0};
    if (size < 7 || !std::equal(header, header + 4, data) || data[5] != 0) return false;
    if (data[4] == 4) {
        if (!data[6] || data[6] > 3 || size < static_cast<size_t>(7 + 5 * data[6])) return false;
        bool known = false;
        for (unsigned i = 0; i < data[6]; ++i) {
            const auto *part = data + 7 + 5 * i;
            const unsigned index = part[0] == 4 ? 0 : part[0] == 2 ? 1
                                                  : part[0] == 8   ? 2
                                                                   : 3;
            if (index == 3) continue;
            known = true;
            const int value = part[3] != 4 && part[2] <= 100 ? part[2] : -1;
            if (index == 0) status.left = value;
            if (index == 1) status.right = value;
            if (index == 2) status.battery_case = value;
            status.charging[index] = value >= 0 && part[3] == 1;
        }
        if (!known) return false;
    } else if (data[4] == 9 && size >= 8) {
        if (data[6] == 0x0d && data[7] >= 1 && data[7] <= 4) {
            status.noise_mode = data[7] - 1;
            if (data[7] == 4) status.adaptive = true;
        } else if (data[6] == 0x28 && (data[7] == 1 || data[7] == 2)) {
            status.detect = data[7] == 1;
        } else
            return false;
    } else if (data[4] == 0x1d && size > 11) {
        const auto *end = data + size;
        const auto *name_end = std::find(data + 11, end, uint8_t{0});
        if (name_end == end) return false;
        const auto *model = name_end + 1;
        const auto *model_end = std::find(model, end, uint8_t{0});
        const auto detected = model_number({reinterpret_cast<const char *>(model), static_cast<size_t>(model_end - model)});
        if (detected == buds::Model::Unknown) return false;
        status.model = detected;
    } else if (data[4] == 6 && size >= 8 && data[6] <= 2 && data[7] <= 2) {
        status.wear = {data[6], data[7]};
    } else
        return false;
    status.apple = status.valid = true;
    status.connecting = false;
    return true;
}
} // namespace airpods
