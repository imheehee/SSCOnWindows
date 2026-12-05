// SPDX-License-Identifier: MIT
#pragma once
#include "audio_encoder.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>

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
inline constexpr unsigned bits_per_stereo_sample(AudioCodec codec) {
    return codec == AudioCodec::AptxHd ? 12 : 8;
}
inline constexpr unsigned packet_samples(AudioCodec codec, unsigned rate, unsigned payload_mtu) {
    const auto limit = codec == AudioCodec::AptxLl ? rate * 75 / 10000 : codec == AudioCodec::AptxHd ? rate / 125
                                                                                                     : 256u;
    const auto frame_bytes = bits_per_stereo_sample(codec) / 2;
    return std::min(limit / 4, payload_mtu / frame_bytes) * 4;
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
inline bool parse_endpoint(uint8_t seid, const uint8_t *data, size_t size, Endpoint &endpoint) {
    if (size < 7 || !(data[6] & 2) || !(data[6] & 0x30)) return false;
    const uint32_t vendor = data[0] | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
    const uint16_t codec = static_cast<uint16_t>(data[4] | (data[5] << 8));
    for (const auto &wire : codecs) {
        if ((vendor != wire.vendor && !(wire.kind == AudioCodec::AptxLl && vendor == 0xd7)) ||
            codec != wire.codec || size < wire.length) continue;
        endpoint = {wire, seid, data[6]};
        endpoint.wire.vendor = vendor;
        if (wire.kind == AudioCodec::AptxLl && (data[7] & 2)) {
            if (size < 17) return false;
            endpoint.wire.length = 17;
            std::memcpy(endpoint.ll_extra, data + 7, 10);
            endpoint.ll_extra[0] = 2;
        }
        return true;
    }
    return false;
}

// A unidirectional Source uses the receiver's extended parameters with the
// interoperable minima used by PipeWire. Do not request a voice backchannel.
inline void ll_configuration(const Endpoint &endpoint, uint8_t *output) {
    const auto bytes = endpoint.wire.length - 7;
    std::memcpy(output, endpoint.ll_extra, bytes);
    if (bytes != 10) return;
    for (const auto [offset, minimum] : {std::pair{2, 270u}, std::pair{4, 540u}, std::pair{8, 270u}}) {
        const auto value = std::max(minimum, unsigned(output[offset]) | (unsigned(output[offset + 1]) << 8));
        output[offset] = static_cast<uint8_t>(value);
        output[offset + 1] = static_cast<uint8_t>(value >> 8);
    }
    if (!output[6]) output[6] = 50;
    if (!output[7]) output[7] = 1;
}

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
        return rate_ * aptx::bits_per_stereo_sample(codec_) / 1000;
    }
    void shutdown() override;

private:
    AudioCodec codec_;
    aptx_context *context_ = nullptr;
    uint32_t samples_ = 0, rate_ = 0;
};

class AdaptiveEncoder final : public AudioEncoder {
public:
    explicit AdaptiveEncoder(bool r1 = false)
        : r1_(r1) {}
    ~AdaptiveEncoder() override {
        shutdown();
    }
    static bool available();
    static bool r1_available();
    AudioCodec codec_type() const override {
        return AudioCodec::AptxAdaptive;
    }
    const char *codec_name() const override {
        return "aptX Adaptive";
    }
    bool init(uint16_t mtu, EncoderQuality, uint32_t rate, uint32_t channels) override;
    bool encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) override;
    uint32_t get_pcm_frames_per_encode() const override {
        return samples_;
    }
    uint32_t get_bitrate_kbps() const override {
        return bitrate_;
    }
    void shutdown() override;

private:
    void *context_ = nullptr;
    bool r1_;
    uint32_t samples_ = 0, bitrate_ = 0;
};
