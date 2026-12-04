// SPDX-License-Identifier: MIT
#pragma once
#include "audio_encoder.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace lhdc {
inline constexpr uint8_t version_1_frame_5ms = 0x11;
inline constexpr std::array<uint8_t, 11> capabilities{0x3a, 5, 0, 0, 0x35, 0x4c, 0x30, 0x06, version_1_frame_5ms, 0, 0};
inline constexpr uint8_t rate_bit(unsigned rate) {
    return rate == 48000 ? 0x10 : rate == 44100 ? 0x20
                                                : 0;
}
inline constexpr unsigned version_bit(uint32_t vendor, uint16_t codec) {
    if (vendor == 0x53a) {
        if (codec == 0x4c32) return 1;
        if (codec == 0x4c33) return 2; // V3/V4/LLAC flag variants share this ID.
        if (codec == 0x4c35) return 4;
    }
    if (vendor == 0x53a && codec == 0x4c4c) return 8; // LHDC low-latency family.
    return 0;
}
struct Endpoint {
    uint8_t seid, rates, p7;
};
inline bool parse_v5(uint8_t seid, const uint8_t *data, size_t size, Endpoint &endpoint) {
    if (!seid || seid > 62 || size != capabilities.size() || (data[8] & version_1_frame_5ms) != version_1_frame_5ms ||
        !(data[6] & 0x30) || !(data[7] & 6)) return false;
    for (size_t i = 0; i < 6; ++i)
        if (data[i] != capabilities[i]) return false;
    endpoint = {seid, data[6], data[7]};
    return true;
}
inline std::array<uint8_t, 11> configuration(const Endpoint &peer, unsigned rate) {
    auto config = capabilities;
    config[6] = rate_bit(rate);
    config[7] = static_cast<uint8_t>((peer.p7 & 0xf0) | (peer.p7 & 2 ? 2 : 4));
    return config;
}
inline constexpr unsigned payload_header = 2;
inline constexpr uint8_t packet_flags(unsigned frames) {
    return static_cast<uint8_t>(frames << 2);
}
} // namespace lhdc
struct lhdcv5_enc;
class LhdcEncoder final : public AudioEncoder {
public:
    explicit LhdcEncoder(uint8_t p7)
        : p7_(p7) {}
    ~LhdcEncoder() override {
        shutdown();
    }
    AudioCodec codec_type() const override {
        return AudioCodec::LhdcV5;
    }
    const char *codec_name() const override {
        return "LHDC V5";
    }
    bool init(uint16_t mtu, EncoderQuality quality, uint32_t rate, uint32_t channels) override;
    bool encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) override;
    uint32_t get_pcm_frames_per_encode() const override {
        return samples_;
    }
    uint32_t get_bitrate_kbps() const override;
    void shutdown() override;

private:
    lhdcv5_enc *handle_ = nullptr;
    uint8_t p7_;
    uint32_t samples_ = 0;
    std::array<uint8_t, 240 * 2 * 3> pcm24_{};
};
