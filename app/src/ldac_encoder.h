// SPDX-License-Identifier: MIT
#pragma once

#include "audio_encoder.h"
#include <array>
#include <cstddef>

namespace ldac {
inline constexpr uint32_t vendor = 0x0000012d;
inline constexpr uint16_t codec = 0x00aa;
inline constexpr uint8_t stereo = 0x01;
inline constexpr uint8_t rates = 0x3c;
inline constexpr uint16_t rtp_bytes = 12;
inline constexpr uint16_t min_l2cap_mtu = 679;

// Consistent with the BTstack RTP header on other A2DP codecs.
inline void rtp(uint8_t *out, uint16_t sequence, uint32_t timestamp) {
    out[0] = 0x80;
    out[1] = 0x60;
    out[2] = static_cast<uint8_t>(sequence >> 8);
    out[3] = static_cast<uint8_t>(sequence);
    for (unsigned i = 0; i < 4; ++i)
        out[4 + i] = static_cast<uint8_t>(timestamp >> (24 - 8 * i));
    out[8] = 0x11;
    out[9] = 0x22;
    out[10] = 0x33;
    out[11] = 0x44;
}

constexpr uint8_t rate_bit(uint32_t hz) {
    switch (hz) {
    case 44100:
        return 0x20;
    case 48000:
        return 0x10;
    case 88200:
        return 0x08;
    case 96000:
        return 0x04;
    default:
        return 0;
    }
}

constexpr uint32_t rate_for(uint8_t bit) {
    for (uint32_t hz : {44100u, 48000u, 88200u, 96000u})
        if (rate_bit(hz) == bit) return hz;
    return 0;
}

constexpr uint32_t frame_samples(uint32_t hz) {
    return hz >= 88200 ? 256 : 128;
}

inline void pack_pcm24(const uint8_t *pcm32, uint8_t *pcm24, std::size_t samples) {
    for (std::size_t i = 0; i < samples; ++i)
        for (unsigned b = 0; b < 3; ++b)
            pcm24[3 * i + b] = pcm32[4 * i + b + 1];
}

struct Endpoint {
    uint8_t seid;
    uint8_t frequencies;
    uint8_t modes;
};
} // namespace ldac

struct _st_ldacbt_handle;

class LdacEncoder final : public AudioEncoder {
public:
    explicit LdacEncoder(bool pcm24)
        : pcm24_(pcm24) {}
    ~LdacEncoder() override {
        shutdown();
    }
    LdacEncoder(const LdacEncoder &) = delete;
    LdacEncoder &operator=(const LdacEncoder &) = delete;

    AudioCodec codec_type() const override {
        return AudioCodec::LDAC;
    }
    const char *codec_name() const override {
        return "LDAC";
    }
    bool init(uint16_t mtu, EncoderQuality quality, uint32_t rate, uint32_t channels) override;
    bool set_quality(EncoderQuality quality);
    bool encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) override;
    uint32_t get_pcm_frames_per_encode() const override {
        return 128;
    }
    uint32_t get_bitrate_kbps() const override;
    void shutdown() override;

private:
    _st_ldacbt_handle *handle_ = nullptr;
    bool pcm24_;
    uint16_t payload_mtu_ = 0;
};
