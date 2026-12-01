// SPDX-License-Identifier: MIT
#pragma once
#include "audio_encoder.h"
#include <cstddef>

namespace aptx {
struct WireCodec {
    AudioCodec kind;
    uint32_t vendor;
    uint16_t codec;
    uint8_t length;
};
inline constexpr WireCodec codecs[]{
    {AudioCodec::Aptx, 0x4f, 0x0001, 7},
    {AudioCodec::AptxHd, 0xd7, 0x0024, 11},
    {AudioCodec::AptxLl, 0x0a, 0x0002, 8},
};
inline constexpr bool supported(AudioCodec codec) {
    return codec == AudioCodec::Aptx || codec == AudioCodec::AptxHd || codec == AudioCodec::AptxLl;
}
inline constexpr bool raw(AudioCodec codec) {
    return codec == AudioCodec::Aptx || codec == AudioCodec::AptxLl;
}
inline constexpr uint8_t rate_bit(unsigned rate) {
    return rate == 44100 ? 0x20 : rate == 48000 ? 0x10
                                                : 0;
}
inline constexpr unsigned decode_rate(uint8_t flags) {
    return flags == 0x22 ? 44100 : flags == 0x12 ? 48000
                                                 : 0;
}
struct Endpoint {
    WireCodec wire;
    uint8_t seid;
    uint8_t rates;
    uint8_t ll_extra[10]{};
};
} // namespace aptx

struct aptx_context;
class AptxEncoder final : public AudioEncoder {
public:
    explicit AptxEncoder(AudioCodec codec)
        : codec_(codec) {}
    ~AptxEncoder() override {
        shutdown();
    }
    AudioCodec codec_type() const override {
        return codec_;
    }
    const char *codec_name() const override;
    bool init(uint16_t mtu, EncoderQuality quality, uint32_t rate, uint32_t channels) override;
    bool encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) override;
    uint32_t get_pcm_frames_per_encode() const override {
        return samples_;
    }
    uint32_t get_bitrate_kbps() const override {
        return rate_ * (codec_ == AudioCodec::AptxHd ? 12u : 8u) / 1000;
    }
    void shutdown() override;

private:
    AudioCodec codec_;
    aptx_context *context_ = nullptr;
    uint32_t samples_ = 0, rate_ = 0;
};

class AdaptiveEncoder final : public AudioEncoder {
public:
    ~AdaptiveEncoder() override {
        shutdown();
    }
    static bool available();
    AudioCodec codec_type() const override {
        return AudioCodec::AptxAdaptive;
    }
    const char *codec_name() const override {
        return "aptX Adaptive";
    }
    bool init(uint16_t mtu, EncoderQuality, uint32_t rate, uint32_t channels) override;
    bool encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) override;
    uint32_t get_pcm_frames_per_encode() const override {
        return 1200;
    }
    uint32_t get_bitrate_kbps() const override {
        return 210;
    }
    void shutdown() override;

private:
    void *context_ = nullptr;
};
