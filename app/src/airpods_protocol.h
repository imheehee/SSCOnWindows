// SPDX-License-Identifier: MIT
#pragma once
#include "buds_protocol.h"
#include <algorithm>
#include <chrono>
#include <string_view>

// AAP message fields from the public NTPods protocol notes and airpods-pro-linux.
namespace airpods {
inline constexpr uint16_t psm = 0x1001;
inline constexpr uint8_t handshake[] = {0, 0, 4, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0};
inline constexpr uint8_t features[] = {4, 0, 4, 0, 0x4d, 0, 0xd7, 0, 0, 0, 0, 0, 0, 0};
inline constexpr uint8_t notifications[] = {4, 0, 4, 0, 0x0f, 0, 0xff, 0xff, 0xff, 0xff};
inline constexpr uint32_t open = 0x10002;
inline constexpr uint8_t ear_detection = 0x0a, personalized_volume = 0x26;
inline constexpr uint8_t listening_mode = 0x0d, conversation = 0x28, allow_noise_off = 0x34;
inline bool can_control_noise(const buds::Status &state) {
    return state.apple && state.valid && state.control_initialized &&
           (state.noise_mode >= 0 || state.model != buds::Model::Unknown ||
            (state.pro_family && (state.battery_received || state.wear_received)));
}

inline bool can_set_optional(const buds::Status &state) {
    return state.apple && state.valid && state.model != buds::Model::Unknown;
}

inline bool can_set_noise(const buds::Status &state, unsigned mode) {
    if (!can_control_noise(state)) return false;
    switch (mode) {
    case 0:
        return state.allow_noise_off == 1 || (state.allow_noise_off != 0 && state.noise_mode == 0);
    case 1:
    case 2:
        return true;
    case 3:
        return state.adaptive || can_set_optional(state);
    default:
        return false;
    }
}

constexpr std::array<uint8_t, 11> setting(uint8_t id, uint8_t value) {
    return {4, 0, 4, 0, 9, 0, id, value, 0, 0, 0};
}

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
            status.charging[index] = value >= 0 && (part[3] == 1 || part[3] == 5);
            if (value >= 0) {
                status.last_battery[index] = value;
                status.battery_time[index] = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                                                       std::chrono::system_clock::now().time_since_epoch())
                                                                       .count());
            }
        }
        if (!known) return false;
        status.battery_received = true;
    } else if (data[4] == 9 && size >= 8) {
        if (data[6] == 0x0d && data[7] >= 1 && data[7] <= 4) {
            status.noise_mode = data[7] - 1;
            if (data[7] == 4) status.adaptive = true;
        } else if (data[6] == 0x28 && (data[7] == 1 || data[7] == 2)) {
            status.detect = data[7] == 1;
        } else if (data[6] == allow_noise_off && (data[7] == 1 || data[7] == 2)) {
            status.allow_noise_off = data[7] == 1;
        } else if (data[6] == ear_detection && (data[7] == 1 || data[7] == 2)) {
            status.ear_detection = data[7] == 1;
        } else if (data[6] == personalized_volume && (data[7] == 1 || data[7] == 2)) {
            status.personalized_volume = data[7] == 1;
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
    } else if (data[4] == 6 && size >= 8 && data[6] <= 4 && data[7] <= 4) {
        status.wear = {data[6], data[7]};
        status.wear_received = true;
    } else
        return false;
    status.apple = status.valid = true;
    status.connecting = false;
    return true;
}
} // namespace airpods
