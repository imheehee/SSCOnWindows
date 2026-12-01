// SPDX-License-Identifier: MIT
#include "ldac_encoder.h"
#include "ldacBT.h"

namespace {
int quality_id(EncoderQuality quality) {
    switch (quality) {
    case EncoderQuality::High:
        return LDACBT_EQMID_HQ;
    case EncoderQuality::Standard:
        return LDACBT_EQMID_SQ;
    default:
        return LDACBT_EQMID_MQ;
    }
}
} // namespace

bool LdacEncoder::init(uint16_t mtu, EncoderQuality quality, uint32_t rate, uint32_t channels) {
    shutdown();
    if (channels != 2 || !ldac::rate_bit(rate) || mtu + ldac::rtp_bytes < ldac::min_l2cap_mtu) return false;
    handle_ = ldacBT_get_handle();
    if (!handle_) return false;
    if (ldacBT_init_handle_encode(handle_, mtu + ldac::rtp_bytes, quality_id(quality), ldac::stereo,
                                  pcm24_ ? LDACBT_SMPL_FMT_S24 : LDACBT_SMPL_FMT_S16, rate) != 0) {
        shutdown();
        return false;
    }
    payload_mtu_ = mtu;
    return true;
}

bool LdacEncoder::set_quality(EncoderQuality quality) {
    return handle_ && ldacBT_set_eqmid(handle_, quality_id(quality)) == 0;
}

bool LdacEncoder::encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) {
    constexpr unsigned samples = LDACBT_ENC_LSU * 2;
    if (!handle_ || bytes != samples * (pcm24_ ? 4u : 2u) ||
        *size < ldac::min_l2cap_mtu) return false;
    std::array<uint8_t, samples * 3> packed{};
    if (pcm24_) {
        // The shared PCM pipeline produces little-endian signed 32-bit PCM.
        for (unsigned i = 0; i < samples; ++i)
            for (unsigned b = 0; b < 3; ++b) packed[3 * i + b] = pcm[4 * i + b + 1];
        pcm = packed.data();
    }
    int used = 0, written = 0, count = 0;
    const auto result = ldacBT_encode(handle_, const_cast<uint8_t *>(pcm), &used, out, &written, &count);
    *size = 0;
    *frames = 0;
    if (result != 0 || used != static_cast<int>(samples * (pcm24_ ? 3u : 2u)) ||
        written < 0 || written + 1 > payload_mtu_ || count < 0 || count > 15 ||
        ((written == 0) != (count == 0))) return false;
    *size = static_cast<uint32_t>(written);
    *frames = static_cast<uint32_t>(count);
    return true;
}

uint32_t LdacEncoder::get_bitrate_kbps() const {
    const auto bitrate = handle_ ? ldacBT_get_bitrate(handle_) : 0;
    return bitrate > 0 ? static_cast<uint32_t>(bitrate) : 0;
}

void LdacEncoder::shutdown() {
    if (handle_) ldacBT_free_handle(handle_);
    handle_ = nullptr;
}
