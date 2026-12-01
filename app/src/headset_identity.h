// SPDX-License-Identifier: MIT
#pragma once

#include "airpods_protocol.h"
#include "codec_policy.h"
#include <string_view>

namespace headset {
struct Identity {
    unsigned control;
    bool r190_compatibility;
};

inline Identity identify(std::string_view name, bool samsung_codec, bool legacy_r190) {
    if (legacy_r190 || (samsung_codec && codec_policy::buds_pro_44k_profile(name)))
        return {buds::open, true};
    if (name == "Galaxy Buds2" || name == "SM-R177" ||
        name == "Galaxy Buds2 Pro" || name == "SM-R510")
        return {buds::open_vendor, false};
    if (airpods::candidate(name)) return {airpods::open, false};
    return {};
}
} // namespace headset
