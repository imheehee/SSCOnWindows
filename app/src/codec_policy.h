/*
 * codec_policy.h - pure codec/bitrate/sample-rate decision helpers.
 *
 * The A2DP codec selection rules used to be duplicated inline in the CLI
 * (main.cpp) and the service (a2dp_service.cpp), and the SSC bitrate tables
 * lived only inside ssc_encoder.cpp. This header centralizes the *policy* into
 * pure, dependency-free inline functions so the GUI/CLI/service share one rule
 * set and so the rules can be unit-tested in isolation (tests/unit/*).
 *
 * Plan: docs/dev/PLAN_PROFESSIONALIZATION.md Faz 4 (unit tests for codec
 * fallback, bitrate snapping, UHQ capability-bit fallback).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SSCONWINDOWS_CODEC_POLICY_H
#define SSCONWINDOWS_CODEC_POLICY_H

#include <cstddef>

#include "audio_encoder.h"

#include <cstdint>
#include <string_view>

namespace codec_policy {

/* Remote codec advertisement (BTstack parsec of the AVDTP capability info).
 * Also convertible from the transport's RemoteCodecCaps at call sites. */
struct Caps {
    bool sbc = false;
    bool aac = false;
    bool ssc = false;
    uint8_t ssc_cap = 0; /* raw SSC capability byte (0x02 = UHQ2/96k) */
    bool ldac = false;
    bool ssc_uhq = false; /* remote advertised the UHQ2/96k bit */
};

/* Return whether the remote advertises the given codec. */
inline bool codec_present(AudioCodec codec, const Caps &caps) {
    switch (codec) {
    case AudioCodec::LDAC:
        return caps.ldac;
    case AudioCodec::SSC:
        return caps.ssc;
    case AudioCodec::AAC:
        return caps.aac;
    case AudioCodec::SBC:
        return caps.sbc;
    }
    return false;
}

/* Select the codec to use. Honors `requested` when advertised, otherwise
 * falls back in priority order SSC > AAC > SBC. Returns true and sets *out
 * when a usable codec exists. */
inline bool resolve_codec(AudioCodec requested, const Caps &caps, AudioCodec *out) {
    if (codec_present(requested, caps)) {
        if (out) *out = requested;
        return true;
    }
    if (caps.ssc) {
        if (out) *out = AudioCodec::SSC;
        return true;
    }
    if (caps.aac) {
        if (out) *out = AudioCodec::AAC;
        return true;
    }
    if (caps.sbc) {
        if (out) *out = AudioCodec::SBC;
        return true;
    }
    return false;
}

/* SSC bitrates are mode-gated (openssc pipewire/a2dp-codec-ssc.c). The 48 kHz
 * basic mode (SSC_CAP_BASIC_48K = 0x0C) only permits the "basic" set; the UHQ
 * bitrates require the UHQ2 (0x02) capability bit. Feeding any other value to
 * the blob makes it emit a malformed frame -> garbled audio. Keep sorted
 * ascending. */
inline constexpr uint32_t kBasicBitratesBps[] = {
    88000,
    96000,
    128000,
    192000,
    229000,
    256000,
    328000,
};
inline constexpr uint32_t kUhqBitratesBps[] = {
    152000,
    250000,
    291000,
    308000,
    442000,
    584000,
    886000,
};

// A zero rate mask is used by existing HiFi/UHQ endpoints as an implicit 48 kHz base.
inline constexpr uint8_t SSC_RATE_44100 = 0x20;
inline constexpr uint8_t SSC_RATE_48000 = 0x10;
inline constexpr uint8_t SSC_RATE_MASK = 0xf0;
inline constexpr uint8_t SSC_LIMITED = 0x08;
inline constexpr uint8_t SSC_HIFI = 0x04;
inline constexpr uint8_t SSC_UHQ = 0x02;

inline uint32_t ssc_capture_rate(uint8_t capability, uint32_t requested) {
    const bool has_44100 = (capability & SSC_RATE_44100) != 0;
    const bool has_48000 = (capability & (SSC_RATE_48000 | SSC_HIFI)) != 0 ||
                           (capability & SSC_RATE_MASK) == 0;
    if (requested == 44100) return has_44100 ? 44100 : 0;
    if (requested == 48000) return has_48000 ? 48000 : 0;
    return has_48000 ? 48000 : has_44100 ? 44100
                                         : 0;
}

inline uint8_t ssc_configuration(uint8_t capability, uint32_t rate, Ssc48Mode mode = Ssc48Mode::Automatic) {
    if (rate == 96000)
        return (capability & (SSC_HIFI | SSC_UHQ)) == (SSC_HIFI | SSC_UHQ)
                   ? SSC_LIMITED | SSC_HIFI | SSC_UHQ
                   : 0;
    if (rate == 44100)
        return capability & SSC_RATE_44100 ? SSC_RATE_44100 | (capability & SSC_LIMITED) : 0;
    if (rate != 48000) return 0;
    if (!ssc_capture_rate(capability, 48000)) return 0;
    const uint8_t optional_bitrate = capability & SSC_LIMITED;
    if (mode != Ssc48Mode::Standard && (capability & SSC_HIFI))
        return SSC_HIFI | optional_bitrate;
    if (mode != Ssc48Mode::HiFi && (capability & SSC_RATE_48000))
        return SSC_RATE_48000 | optional_bitrate;
    return 0;
}

inline uint32_t ssc_wire_rate(uint8_t configuration) {
    switch (configuration) {
    case SSC_RATE_44100:
    case SSC_RATE_44100 | SSC_LIMITED:
        return 44100;
    case SSC_RATE_48000:
    case SSC_HIFI:
    case SSC_RATE_48000 | SSC_LIMITED:
    case SSC_LIMITED | SSC_HIFI:
        return 48000;
    case SSC_LIMITED | SSC_HIFI | SSC_UHQ:
        return 96000;
    default:
        return 0;
    }
}

struct SscEndpoint {
    uint8_t seid;
    uint8_t flags;
};

inline bool buds_pro_44k_profile(std::string_view name) {
    if (name == "Galaxy Buds Pro" || name == "Galaxy Buds Pro (SM-R190)" || name == "SM-R190") return true;
    constexpr std::string_view prefix = "Galaxy Buds Pro (";
    if (name.size() != prefix.size() + 5 || name.substr(0, prefix.size()) != prefix || name.back() != ')')
        return false;
    for (char c : name.substr(prefix.size(), 4)) {
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

struct AutomaticSscMode {
    uint32_t rate;
    Ssc48Mode mode;
};

inline constexpr AutomaticSscMode automatic_ssc_modes[]{
    {96000, Ssc48Mode::Automatic}, {48000, Ssc48Mode::HiFi}, {48000, Ssc48Mode::Standard}, {44100, Ssc48Mode::Automatic}};

struct SscSelection {
    uint8_t seid = 0;
    uint8_t configuration = 0;
};

inline SscSelection select_ssc_endpoint(const SscEndpoint *endpoints, size_t count,
                                        uint32_t rate, Ssc48Mode mode) {
    SscSelection selected;
    for (size_t i = 0; i < count; ++i) {
        const auto configuration = ssc_configuration(endpoints[i].flags, rate, mode);
        if (!configuration) continue;
        if (!selected.seid) selected = {endpoints[i].seid, configuration};
        if (rate == 48000 && mode == Ssc48Mode::Automatic && (configuration & SSC_HIFI))
            return {endpoints[i].seid, configuration};
    }
    return selected;
}

inline constexpr uint32_t rtp_header_bytes = 12;

inline uint32_t ssc_frame_bytes(uint32_t kbps, uint32_t rate) {
    uint32_t n = kbps * 1000 * 864 / ((rate == 96000 ? 96000 : 44100) * 8);
    if (kbps == 88 || kbps == 96 || kbps == 128 || kbps == 192 || kbps == 229)
        n += (n * 3) >> 7;
    return (n | 1) + 3;
}

struct SscBitrateChoice {
    uint32_t kbps = 0;
    uint32_t safe_kbps = 0;
};

inline SscBitrateChoice choose_ssc_bitrate(uint32_t rate, uint32_t payload_mtu, bool legacy, bool limited,
                                           SscBitrateMode mode, uint32_t requested, bool allow_experimental) {
    if (!payload_mtu || (rate != 44100 && rate != 48000 && rate != 96000)) return {};
    const bool uhq = rate == 96000;
    const uint32_t ceiling = uhq ? 291 : limited ? 128
                                                 : 192;
    const uint32_t stable = uhq ? 152 : 128;
    uint32_t goal = mode == SscBitrateMode::Stability ? stable : ceiling;
    if (mode == SscBitrateMode::Quality && allow_experimental && !legacy && !limited)
        goal = uhq ? 584 : 256;
    if (mode == SscBitrateMode::Manual) goal = requested ? requested : ceiling;
    if (!allow_experimental || legacy || limited) goal = goal < ceiling ? goal : ceiling;
    const auto *presets = uhq ? kUhqBitratesBps : kBasicBitratesBps;
    const size_t count = uhq ? sizeof(kUhqBitratesBps) / sizeof(*presets)
                             : sizeof(kBasicBitratesBps) / sizeof(*presets);
    SscBitrateChoice result{};
    for (size_t i = 0; i < count; ++i) {
        const auto preset = presets[i] / 1000;
        const bool compatibility_preset = uhq ? (preset == 152 || preset == 291)
                                              : (preset == 88 || preset == 128 || preset == 192);
        if (!compatibility_preset && (!allow_experimental || legacy || limited || preset <= ceiling)) continue;
        if (ssc_frame_bytes(preset, rate) > payload_mtu) continue;
        if (preset <= goal && preset > result.kbps) result.kbps = preset;
        if (preset <= ceiling && preset > result.safe_kbps) result.safe_kbps = preset;
    }
    return result;
}

struct SscFrameHeader {
    uint32_t bitrate_kbps = 0;
    uint32_t expected_bytes = 0;
    uint8_t sequence = 0;
};

// The baseband format is shared by 44.1 and 48 kHz. Its four-byte header
// identifies bitrate and sequence, while the sink gets the Hz from AVDTP.
// Reference: WillyBilly06/samsung-ssc-decoder docs/bitstream.md.
inline SscFrameHeader ssc_frame_header(const uint8_t *data, size_t size, uint32_t rate) {
    if (size < 4 || data[0] != 0xff || (rate != 44100 && rate != 48000 && rate != 96000)) return {};
    constexpr uint32_t basic[]{88, 96, 128, 192, 229, 328, 256};
    constexpr uint32_t high[]{291, 308, 442, 584, 886, 250, 152};
    const auto code = data[3] & 0x1f;
    const bool f_family = code >= 0x10 && code <= 0x16 && data[1] == 0xee;
    const bool e_family = code <= 6 && (data[1] & 0xf0) == 0xe0;
    if (!f_family && !e_family) return {};
    const uint32_t bitrate = f_family ? basic[code - 0x10] : high[code];

    const auto sequence = e_family ? ((data[1] & 0x0f) << 4) | (data[2] >> 4) : data[2] >> 4;
    return {bitrate, ssc_frame_bytes(bitrate, rate), static_cast<uint8_t>(sequence)};
}

inline bool ssc_legacy_mode(uint8_t configuration) {
    return (configuration & SSC_RATE_MASK) && !(configuration & SSC_HIFI);
}

/* SSC UHQ rates encode at 96 kHz (2x SRC from the 48 kHz capture). */
inline bool is_uhq_rate(uint32_t sample_rate) {
    return sample_rate == 88200 || sample_rate == 96000;
}

/* Snap a requested bitrate (bps) to the nearest value the blob accepts at the
 * given sample rate. */
inline uint32_t snap_bitrate_bps(uint32_t bps, uint32_t sample_rate) {
    const bool uhq = is_uhq_rate(sample_rate);
    const uint32_t *list = uhq ? kUhqBitratesBps : kBasicBitratesBps;
    const std::size_t n = uhq ? (sizeof(kUhqBitratesBps) / sizeof(kUhqBitratesBps[0]))
                              : (sizeof(kBasicBitratesBps) / sizeof(kBasicBitratesBps[0]));
    uint32_t best = list[0];
    uint32_t best_diff = (bps > best) ? (bps - best) : (best - bps);
    for (std::size_t i = 1; i < n; ++i) {
        const uint32_t cand = list[i];
        const uint32_t diff = (bps > cand) ? (bps - cand) : (cand - bps);
        if (diff < best_diff) {
            best_diff = diff;
            best = cand;
        }
    }
    return best;
}

/* Auto bitrate (bps) for a given quality and sample rate (SSC). */
inline uint32_t pick_bitrate_bps(EncoderQuality quality, uint32_t sample_rate) {
    const bool uhq = is_uhq_rate(sample_rate);
    switch (quality) {
    case EncoderQuality::High:
        return uhq ? 584000 : 229000; /* UHQ high / SSC 229k */
    case EncoderQuality::Standard:
        return uhq ? 442000 : 192000; /* UHQ std / SSC 192k */
    case EncoderQuality::Mobile:
    default:
        return uhq ? 250000 : 128000; /* UHQ low / SSC 128k */
    }
}

/* Effective encode sample rate after the SSC UHQ capability-bit gate.
 * A 96 kHz UHQ request on a device without the UHQ2 (0x02) bit would be
 * accepted by SET_CONFIGURATION but yield silence (Buds3 FE cap=0x3C), so it
 * is dropped to the capture rate. `requested_sr` is the UHQ rate the user
 * asked for (88200/96000). Non-SSC codecs and non-UHQ requests pass through
 * unchanged. `fell_back` (optional) is set true when UHQ was dropped. */
inline uint32_t resolve_encode_sr(AudioCodec codec, uint32_t capture_sr,
                                  uint32_t requested_sr, const Caps &caps,
                                  bool *fell_back = nullptr) {
    if (fell_back) *fell_back = false;
    if (codec == AudioCodec::SSC && capture_sr == 48000 && is_uhq_rate(requested_sr)) {
        if (caps.ssc_uhq) return requested_sr;
        if (fell_back) *fell_back = true;
    }
    return capture_sr;
}

/* Compose the full A2DP stream configuration decision (codec + encode sample
 * rate). Wire the transport's caps into this when opening a stream. */
inline bool resolve_stream(AudioCodec requested, uint32_t capture_sr,
                           uint32_t requested_sr, const Caps &caps,
                           AudioCodec *codec_out, uint32_t *sr_out,
                           bool *codec_fell_back = nullptr,
                           bool *uhq_fell_back = nullptr) {
    if (codec_fell_back) *codec_fell_back = false;
    if (uhq_fell_back) *uhq_fell_back = false;
    if (!resolve_codec(requested, caps, codec_out)) return false;
    if (codec_out && *codec_out != requested && codec_fell_back)
        *codec_fell_back = true;
    if (sr_out)
        *sr_out = resolve_encode_sr(*codec_out, capture_sr, requested_sr, caps,
                                    uhq_fell_back);
    return true;
}

} /* namespace codec_policy */

#endif /* SSCONWINDOWS_CODEC_POLICY_H */