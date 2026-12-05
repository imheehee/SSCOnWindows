// SPDX-License-Identifier: MIT
#include "lhdc_encoder.h"
#include <algorithm>
#include "lhdcv5_enc.h"

bool LhdcEncoder::init(uint16_t mtu, EncoderQuality quality, uint32_t rate, uint32_t channels) {
    shutdown();
    if (!lhdc::rate_bit(rate) || channels != 2 || mtu < LHDC_MTU_MIN + lhdc::payload_header) return false;
    constexpr uint32_t minimum[]{LHDC_QUALITY_LOW0, LHDC_QUALITY_LOW1, LHDC_QUALITY_LOW3, LHDC_QUALITY_LOW};
    constexpr uint32_t maximum[]{LHDC_QUALITY_HIGH1, LHDC_QUALITY_LOW, LHDC_QUALITY_MID, LHDC_QUALITY_HIGH};
    const auto min = minimum[p7_ >> 6], max = maximum[(p7_ >> 4) & 3];
    const auto preferred = quality == EncoderQuality::Mobile ? LHDC_QUALITY_LOW3 : quality == EncoderQuality::Standard ? LHDC_QUALITY_LOW4
                                                                                                                       : LHDC_QUALITY_LOW;
    const auto link_mtu = std::min<uint32_t>(mtu - lhdc::payload_header, LHDC_MTU_MAX);
    const auto bits = p7_ & 2 ? 24u : 16u;
    if (min > max) return false;
    handle_ = lhdcv5_enc_new(LHDC_VERSION_1);
    if (handle_ &&
        !lhdcv5_enc_init_encoder(handle_, rate, bits, std::clamp(preferred, min, max), link_mtu, LHDC_ENC_INTERVAL_20MS) &&
        !lhdcv5_enc_set_max_bitrate_index(handle_, max) && !lhdcv5_enc_set_min_bitrate_index(handle_, min) &&
        !lhdcv5_enc_get_block_size(handle_, &samples_) && samples_ && samples_ * 6 <= pcm24_.size()) return true;
    shutdown();
    return false;
}

bool LhdcEncoder::encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) {
    const auto capacity = *size;
    *size = *frames = 0;
    const bool wide = (p7_ & 2) != 0;
    if (!handle_ || bytes != samples_ * (wide ? 8u : 4u)) return false;
    if (wide) {
        for (uint32_t i = 0; i < samples_ * 2; ++i)
            std::copy_n(pcm + 4 * i + 1, 3, pcm24_.data() + 3 * i);
        pcm = pcm24_.data();
        bytes = samples_ * 6;
    }
    return lhdcv5_enc_encode(handle_, pcm, bytes, out, capacity, size, frames) == LHDC_FRET_SUCCESS;
}

uint32_t LhdcEncoder::get_bitrate_kbps() const {
    uint32_t bitrate = 0;
    if (handle_) lhdcv5_enc_get_last_bitrate(handle_, &bitrate);
    return bitrate;
}

void LhdcEncoder::shutdown() {
    if (handle_) lhdcv5_enc_free(handle_);
    handle_ = nullptr;
    samples_ = 0;
}
