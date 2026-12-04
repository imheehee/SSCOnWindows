// SPDX-License-Identifier: MIT
#include "aptx_encoder.h"
extern "C" {
#include <freeaptx.h>
}
#include <algorithm>
#include <array>

const char *AptxEncoder::codec_name() const {
    return codec_ == AudioCodec::AptxHd ? "aptX HD" : codec_ == AudioCodec::AptxLl ? "aptX Low Latency"
                                                                                   : "aptX";
}

bool AptxEncoder::init(uint16_t mtu, EncoderQuality, uint32_t rate, uint32_t channels) {
    shutdown();
    if (!aptx::supported(codec_) || !aptx::rate_bit(rate) || channels != 2) return false;
    const bool hd = codec_ == AudioCodec::AptxHd;
    samples_ = aptx::packet_samples(codec_, rate, mtu);
    if (samples_ < 4) return false;
    rate_ = rate;
    context_ = aptx_init(hd);
    return context_ != nullptr;
}

bool AptxEncoder::encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) {
    const bool hd = codec_ == AudioCodec::AptxHd;
    const unsigned pcm_width = hd ? 4 : 2;
    const auto required = samples_ / 4 * (hd ? 6u : 4u);
    const auto capacity = *size;
    *size = *frames = 0;
    if (!context_ || bytes != samples_ * 2 * pcm_width || capacity < required) return false;
    std::array<uint8_t, 384 * 2 * 3> pcm24{};
    for (unsigned i = 0; i < samples_ * 2; ++i) {
        if (hd) {
            for (unsigned b = 0; b < 3; ++b) pcm24[i * 3 + b] = pcm[i * 4 + b + 1];
        } else {
            pcm24[i * 3 + 1] = pcm[i * 2];
            pcm24[i * 3 + 2] = pcm[i * 2 + 1];
        }
    }
    size_t written = 0;
    if (aptx_encode(context_, pcm24.data(), samples_ * 6, out, capacity, &written) != samples_ * 6 ||
        written != required) return false;
    *size = static_cast<uint32_t>(written);
    *frames = 1;
    return true;
}

void AptxEncoder::shutdown() {
    if (context_) aptx_finish(context_);
    context_ = nullptr;
}

#include "adaptive_wire.h"
#ifdef _WIN32
#include <windows.h>
#include <cstring>
#include <iterator>
#include <string>

namespace {
struct AdaptiveApi {
    HMODULE module = nullptr;
    void *(*create)() = nullptr;
    void *(*create_r1)(size_t) = nullptr;
    size_t (*samples)(const void *) = nullptr;
    void (*destroy)(void *) = nullptr;
    size_t (*encode)(void *, const int32_t *, size_t, uint8_t *, size_t) = nullptr;

    AdaptiveApi() {
        wchar_t filename[32768];
        const auto length = GetModuleFileNameW(nullptr, filename, static_cast<DWORD>(std::size(filename)));
        if (!length || length >= std::size(filename)) return;
        std::wstring path(filename, length);
        path.resize(path.find_last_of(L"\\/") + 1);
        path += L"ssc_aptx_adaptive.dll";
        module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return;
        create = reinterpret_cast<decltype(create)>(GetProcAddress(module, "ssc_adaptive_create"));
        create_r1 = reinterpret_cast<decltype(create_r1)>(GetProcAddress(module, "ssc_adaptive_create_r1"));
        samples = reinterpret_cast<decltype(samples)>(GetProcAddress(module, "ssc_adaptive_samples"));
        destroy = reinterpret_cast<decltype(destroy)>(GetProcAddress(module, "ssc_adaptive_destroy"));
        encode = reinterpret_cast<decltype(encode)>(GetProcAddress(module, "ssc_adaptive_encode"));
    }
};

const AdaptiveApi &adaptive_api() {
    static const AdaptiveApi api;
    return api;
}
} // namespace

bool AdaptiveEncoder::available() {
    static const bool ready = [] {
        const auto &api = adaptive_api();
        if (!api.create || !api.destroy || !api.encode) return false;
        auto *context = api.create();
        if (!context) return false;
        std::array<int32_t, adaptive::samples * 2> pcm{};
        std::array<uint8_t, adaptive::payload> output{};
        const auto bytes = api.encode(context, pcm.data(), adaptive::samples, output.data(), output.size());
        api.destroy(context);
        return bytes == output.size();
    }();
    return ready;
}

bool AdaptiveEncoder::r1_available() {
    static const bool ready = [] {
        const auto &api = adaptive_api();
        if (!api.create_r1 || !api.samples || !api.destroy || !api.encode) return false;
        auto *context = api.create_r1(adaptive::payload);
        if (!context) return false;
        const auto samples = api.samples(context);
        std::array<int32_t, adaptive::samples * 2> pcm{};
        std::array<uint8_t, adaptive::payload> output{};
        const bool valid = samples && samples <= adaptive::samples &&
                           api.encode(context, pcm.data(), samples, output.data(), output.size()) == output.size();
        api.destroy(context);
        return valid;
    }();
    return ready;
}

bool AdaptiveEncoder::init(uint16_t mtu, EncoderQuality, uint32_t rate, uint32_t channels) {
    shutdown();
    if (mtu < adaptive::payload || rate != adaptive::rate || channels != 2 ||
        !(r1_ ? r1_available() : available())) return false;
    const auto &api = adaptive_api();
    context_ = r1_ ? api.create_r1(adaptive::payload) : api.create();
    if (!context_) return false;
    samples_ = r1_ ? static_cast<uint32_t>(api.samples(context_)) : adaptive::samples;
    if (!samples_ || samples_ > adaptive::samples) {
        shutdown();
        return false;
    }
    bitrate_ = adaptive::payload * 8 * rate / samples_ / 1000;
    return true;
}

bool AdaptiveEncoder::encode(const uint8_t *pcm, uint32_t bytes, uint8_t *out, uint32_t *size, uint32_t *frames) {
    const auto capacity = *size;
    *size = *frames = 0;
    std::array<int32_t, adaptive::samples * 2> input;
    if (!context_ || bytes != samples_ * 2 * sizeof(int32_t)) return false;
    std::memcpy(input.data(), pcm, bytes);
    if (adaptive_api().encode(context_, input.data(), samples_, out, capacity) != adaptive::payload) return false;
    *size = adaptive::payload;
    *frames = 1;
    return true;
}

void AdaptiveEncoder::shutdown() {
    if (context_) adaptive_api().destroy(context_);
    context_ = nullptr;
}
#endif
