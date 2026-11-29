/*
 * SSC Encoder Wrapper
 *
 * SPDX-License-Identifier: MIT
 */

#include "ssc_encoder.h"
#include "codec_policy.h"
#include "ssc_daemon_backend.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <memory>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr uint32_t kFrameSamples = 864;
constexpr uint32_t kMaxEncodeBytes = 4096;
constexpr uint64_t kRecoveryCooldownMs = 5000;

#ifdef _WIN32
// Optional adjacent DLL from experiments/ssc-native. The daemon backends do not
// load it, and a failed experimental session can be retried with WSL2.
class ReferenceSscBackend final : public SscEncodeBackend {
public:
    ~ReferenceSscBackend() override {
        shutdown();
        if (library_) FreeLibrary(library_);
    }

    bool init(uint32_t rate, uint32_t channels, uint32_t bitrate) override {
        shutdown();
        if (channels != 2 || (rate != 44100 && rate != 48000) || bitrate != 192000) return false;
        if (!library_) {
            wchar_t path[32768];
            const auto length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
            if (!length || length >= ARRAYSIZE(path)) return false;
            const auto dll = std::filesystem::path(path).parent_path() / L"ssc_native_experimental.dll";
            library_ = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!library_) return false;
            create_ = reinterpret_cast<Create>(GetProcAddress(library_, "ssc_encoder_create"));
            destroy_ = reinterpret_cast<Destroy>(GetProcAddress(library_, "ssc_encoder_destroy"));
            encode_ = reinterpret_cast<Encode>(GetProcAddress(library_, "ssc_encode_float"));
        }
        if (!create_ || !destroy_ || !encode_) return false;
        rate_ = rate;
        encoder_ = create_(static_cast<int>(rate));
        return connected();
    }

    bool encode(const int32_t *pcm, size_t frames, size_t channels, uint8_t *out,
                size_t capacity, size_t *outSize) override {
        if (!connected() || frames != kFrameSamples || channels != 2) return false;
        std::array<float, kFrameSamples * 2> normalized;
        for (size_t i = 0; i < normalized.size(); ++i)
            normalized[i] = static_cast<float>(pcm[i]) / 536870912.0f;
        const int bytes = encode_(encoder_, normalized.data(), 192000, 0, out, static_cast<int>(capacity));
        if (bytes <= 0 || static_cast<size_t>(bytes) > capacity) return false;
        *outSize = static_cast<size_t>(bytes);
        return true;
    }

    bool recover() override {
        return init(rate_, 2, 192000);
    }
    bool connected() const override {
        return encoder_ != nullptr;
    }
    void shutdown() override {
        if (encoder_) destroy_(encoder_);
        encoder_ = nullptr;
    }

private:
    using Create = void *(*)(int);
    using Destroy = void (*)(void *);
    using Encode = int (*)(void *, const float *, int, unsigned, uint8_t *, int);
    HMODULE library_ = nullptr;
    void *encoder_ = nullptr;
    Create create_ = nullptr;
    Destroy destroy_ = nullptr;
    Encode encode_ = nullptr;
    uint32_t rate_ = 0;
};
#endif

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
#ifdef _WIN32
    if (experimental_native_) {
        auto reference = std::make_unique<ReferenceSscBackend>();
        if (!legacy_mode_ || !reference->init(rate, channels_, bitrate_kbps_ * 1000)) {
            last_error_ = "Experimental native SSC requires the adjacent encoder DLL and standard stereo SSC at 44.1/48 kHz, 192 kbps. Select WSL2 to retry.";
            return false;
        }
        backend_ = std::move(reference);
        initialized_ = true;
        fprintf(stderr, "SSC: experimental native engine, %u Hz, stereo, 192 kbps\n", rate);
        return true;
    }
#endif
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