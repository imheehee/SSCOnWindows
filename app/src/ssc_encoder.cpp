/*
 * SSC Encoder Wrapper
 *
 * SPDX-License-Identifier: MIT
 */

#include "ssc_encoder.h"
#include "codec_policy.h"
#include "ssc_daemon_backend.h"

#include <cstdio>
#include <memory>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr uint32_t kFrameSamples = 864;
constexpr uint32_t kMaxEncodeBytes = 4096;
constexpr uint64_t kRecoveryCooldownMs = 5000;

/* SSC bitrate mode-gating, auto bitrate pick, and core decision helpers now
 * live in codec_policy.h (shared with the CLI/service and unit-tested in
 * tests/unit/codec_policy_tests.cpp). This file only wraps the encoder API. */

} // namespace

SscEncoder::SscEncoder() = default;

SscEncoder::~SscEncoder() {
    shutdown();
}

uint32_t SscEncoder::snap_bitrate_kbps(uint32_t kbps, uint32_t sample_rate) {
    if (kbps == 0) return 0; /* 0 = auto, leave untouched */
    return codec_policy::snap_bitrate_bps(kbps * 1000, sample_rate) / 1000;
}

bool SscEncoder::recover() {
#ifdef _WIN32
    uint64_t now = GetTickCount64();
    if (now < next_recovery_ms_) {
        return backend_ ? backend_->connected() : false; /* cooldown: back off */
    }
    next_recovery_ms_ = now + kRecoveryCooldownMs;

    if (!backend_) return false;

    fprintf(stderr, "SSC: daemon lost, restarting (recovery #%u)...\n",
            recovery_count_ + 1);
    bool ok = backend_->recover();
    if (ok) {
        recovery_count_++;
        fprintf(stderr, "SSC: daemon recovered (total recoveries=%u)\n",
                recovery_count_);
    } else {
        fprintf(stderr, "SSC: daemon recovery failed, retry in %llu ms\n",
                static_cast<unsigned long long>(kRecoveryCooldownMs));
    }
    return ok;
#else
    return false;
#endif
}

bool SscEncoder::init(uint16_t mtu, EncoderQuality quality,
                      uint32_t sample_rate, uint32_t channels) {
    (void)quality;
    if (initialized_) shutdown();
    channels_ = (channels == 1) ? 1 : 2;
    const uint32_t rate = sample_rate ? sample_rate : 48000;
    const auto choice = codec_policy::choose_ssc_bitrate(rate, mtu, legacy_mode_, peer_bitrate_limited_,
                                                         bitrate_mode_, bitrate_override_kbps_, allow_experimental_);
    last_error_.clear();
    if (!choice.kbps) {
        last_error_ = "No SSC bitrate fits the requested mode and negotiated RTP payload MTU";
        return false;
    }
    payload_mtu_ = mtu;
    bitrate_kbps_ = choice.kbps;
    safe_bitrate_kbps_ = choice.safe_kbps;
    fprintf(stderr, "SSC bitrate: mode=%d requested=%u applied=%u kbps rate=%u Hz frame=%u bytes RTP=%u bytes payload MTU=%u\n",
            static_cast<int>(bitrate_mode_), bitrate_override_kbps_, bitrate_kbps_, rate,
            codec_policy::ssc_frame_bytes(bitrate_kbps_, rate),
            codec_policy::ssc_frame_bytes(bitrate_kbps_, rate) + codec_policy::rtp_header_bytes, mtu);
    auto daemon = std::make_unique<DaemonSscBackend>(native_daemon_);
    if (!daemon->init(rate, channels_, bitrate_kbps_ * 1000)) {
        if (!using_experimental_bitrate()) {
            last_error_ = daemon->last_error();
            return false;
        }
        fprintf(stderr, "SSC experimental encoder initialization failed; retrying at %u kbps\n", safe_bitrate_kbps_);
        bitrate_kbps_ = safe_bitrate_kbps_;
        use_safe_bitrate();
        daemon = std::make_unique<DaemonSscBackend>(native_daemon_);
        if (!daemon->init(rate, channels_, bitrate_kbps_ * 1000)) {
            last_error_ = daemon->last_error();
            return false;
        }
    }
    backend_ = std::move(daemon);
    initialized_ = true;
    fprintf(stderr, "SSC: initialized rate=%u ch=%u PCM=24-in-32, 864 samples/channel, bitrate=%u kbps=%u\n",
            rate, channels_, bitrate_kbps_ * 1000, bitrate_kbps_);
    return true;
}

bool SscEncoder::encode(const uint8_t *pcm_data, uint32_t pcm_bytes,
                        uint8_t *out_data, uint32_t *out_size,
                        uint32_t *out_frames) {
    if (!initialized_) return false;
    if (!out_size) return false;
    const auto capacity = *out_size;
    *out_size = 0;
    if (out_frames) *out_frames = 0;

    if (!backend_ || !backend_->connected()) {
        if (!recover()) return false;
    }

    uint32_t expect_bytes = kFrameSamples * channels_ * sizeof(int32_t);
    if (pcm_bytes < expect_bytes) {
        return true; /* not enough data yet, not an error */
    }

    if (!out_data) return false;

    size_t out_len = 0;
    bool ok = backend_->encode(reinterpret_cast<const int32_t *>(pcm_data),
                               kFrameSamples, channels_,
                               out_data, capacity < kMaxEncodeBytes ? capacity : kMaxEncodeBytes, &out_len);
    if (!ok) {
        *out_size = 0;
        return false;
    }

    if (out_len > payload_mtu_) {
        fprintf(stderr, "SSC frame rejected: %zu bytes exceed RTP payload MTU %u\n", out_len, payload_mtu_);
        return false;
    }
    *out_size = static_cast<uint32_t>(out_len);
    if (out_frames) *out_frames = 1;
    return true;
}

void SscEncoder::shutdown() {
    if (backend_) {
        backend_->shutdown();
        backend_.reset();
    }
    initialized_ = false;
}