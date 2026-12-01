// SPDX-License-Identifier: MIT
#pragma once

#include "airpods_protocol.h"
#include "codec_policy.h"
#include <string_view>

namespace headset {
struct Pnp {
    uint16_t vendor = 0, product = 0, source = 0;
    constexpr bool apple() const {
        return (source == 1 && vendor == 0x004c) || (source == 2 && vendor == 0x05ac);
    }
    constexpr bool samsung() const {
        return (source == 1 && vendor == 0x0075) || (source == 2 && vendor == 0x04e8);
    }
    constexpr buds::Model apple_model() const {
        if (!apple()) return buds::Model::Unknown;
        if (product == 0x2014) return buds::Model::AirPodsPro2Lightning;
        if (product == 0x2024) return buds::Model::AirPodsPro2UsbC;
        return product == 0x2027 ? buds::Model::AirPodsPro3 : buds::Model::Unknown;
    }
    constexpr bool airpods_pro() const {
        return apple_model() != buds::Model::Unknown;
    }
};

struct Identity {
    unsigned control;
    bool r190_compatibility;
};

inline Identity identify(std::string_view name, bool samsung_codec, bool legacy_r190, Pnp pnp = {}) {
    if (legacy_r190 || ((samsung_codec || pnp.samsung()) && codec_policy::buds_pro_44k_profile(name)))
        return {buds::open, true};
    if (name == "Galaxy Buds2" || name == "SM-R177" ||
        name == "Galaxy Buds2 Pro" || name == "SM-R510")
        return {buds::open_vendor, false};
    if (pnp.airpods_pro() || airpods::candidate(name)) return {airpods::open, false};
    return {};
}
} // namespace headset
