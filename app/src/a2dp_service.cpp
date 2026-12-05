/*
 * A2DP Service Implementation
 *
 * Extracted from gui_app.cpp — streaming, scanning, and BTstack logic.
 *
 * SPDX-License-Identifier: MIT
 */

#include "a2dp_service.h"
#include "diagnostics.h"
#include <nlohmann/json.hpp>
#include "audio_device_enum.h"
#include "bt_adapter_enum.h"
#include "btstack_transport.h"
#include "connection_session.h"
#include "capture_mode.h"
#include "config_path.h"
#include "debug_log.h"
#include "wasapi_capture.h"
#include "a2dp_sbc_encoder.h"
#include "aac_encoder.h"
#include "ssc_encoder.h"
#include "ldac_encoder.h"
#include "aptx_encoder.h"
#include "headset_identity.h"
#include "codec_policy.h"
#include "bt_device.h"
#include <iterator>
#include "localization.h"
#include "resampler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <filesystem>
#include <fstream>
#include <vector>
#include <mutex>
#include <windows.h>
#include <avrt.h>

/* ======================================================================== */
/* SPSC ring buffer for WASAPI → encode thread                               */
/* ======================================================================== */

namespace {

struct PcmRingBuffer {
    std::vector<uint8_t> data;
    std::atomic<uint32_t> head{0}; /* write position (WASAPI callback) */
    std::atomic<uint32_t> tail{0}; /* read position  (encode thread)   */
    uint32_t capacity = 0;         /* power of two */
    HANDLE data_event = nullptr;   /* auto-reset event */

    uint32_t channels = 0;
    uint32_t sample_rate = 0;
    uint32_t bits_per_sample = 0;

    void init(uint32_t cap) {
        capacity = cap;
        data.resize(cap, 0);
        head.store(0, std::memory_order_relaxed);
        tail.store(0, std::memory_order_relaxed);
        data_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }

    void destroy() {
        if (data_event) {
            CloseHandle(data_event);
            data_event = nullptr;
        }
        data.clear();
        capacity = 0;
    }

    uint32_t available_write() const {
        uint32_t h = head.load(std::memory_order_relaxed);
        uint32_t t = tail.load(std::memory_order_acquire);
        return capacity - (h - t);
    }

    uint32_t available_read() const {
        uint32_t h = head.load(std::memory_order_acquire);
        uint32_t t = tail.load(std::memory_order_relaxed);
        return h - t;
    }

    void write(const uint8_t *src, uint32_t len) {
        uint32_t h = head.load(std::memory_order_relaxed);
        uint32_t mask = capacity - 1;
        uint32_t pos = h & mask;
        uint32_t first = (capacity - pos < len) ? capacity - pos : len;
        memcpy(data.data() + pos, src, first);
        if (first < len)
            memcpy(data.data(), src + first, len - first);
        head.store(h + len, std::memory_order_release);
        SetEvent(data_event);
    }

    void read(uint8_t *dst, uint32_t len) {
        uint32_t t = tail.load(std::memory_order_relaxed);
        uint32_t mask = capacity - 1;
        uint32_t pos = t & mask;
        uint32_t first = (capacity - pos < len) ? capacity - pos : len;
        memcpy(dst, data.data() + pos, first);
        if (first < len)
            memcpy(dst + first, data.data(), len - first);
        tail.store(t + len, std::memory_order_release);
    }
};

/* ======================================================================== */
/* Streaming context + encode thread                                         */
/* ======================================================================== */

struct StreamingContext {
    std::atomic<AudioEncoder *> encoder{nullptr};
    std::atomic<BtStackTransport *> transport{nullptr};
    std::atomic<bool> running{false};
    AudioCodec active_codec = AudioCodec::SSC;
    uint32_t active_channels = 2;
    uint32_t encode_sample_rate = 0; /* 0 = same as capture */
    uint32_t timestamp = 0;
    int bytes_per_sample = 2;
    int capture_mode = 0;

    /* Live stats (updated by encode thread, read by stats reporter) */
    std::atomic<uint64_t> stats_total_sends{0};
    std::atomic<uint64_t> stats_send_fails{0};
    std::atomic<uint64_t> stats_encoder_errors{0};
    std::atomic<uint64_t> stats_encode_calls{0};

    std::vector<uint8_t> pcm_buffer;
    std::vector<uint8_t> encode_buffer;
    std::vector<int16_t> aac_pcm;
    std::vector<uint8_t> pcm_residual;
    PcmRingBuffer ring;
};

static StreamingContext g_ctx;

static double g_pcm_int32_scale = 2147483647.0; /* int32 scale (SSC daemon expects 2^29) */

/* Live-stats delivery: encode_thread_func is a free function, so the
 * service publishes its stats callback here (guarded by g_stats_mutex). */
static std::function<void(const A2dpService::StreamStats &)> g_stats_notify;
static std::mutex g_stats_mutex;

static void publish_stats(const A2dpService::StreamStats &st) {
    std::lock_guard<std::mutex> lock(g_stats_mutex);
    if (g_stats_notify) g_stats_notify(st);
}

/* 5.7 telemetry: append one CSV row per stats tick (~1 Hz) while streaming.
 * File: %TEMP%\a2dpwb_telemetry.csv (created on first write, header first). */
static std::mutex g_telemetry_mutex;
static FILE *g_telemetry_file = nullptr;

static void telemetry_write(const A2dpService::StreamStats &st, const char *codec) {
    std::lock_guard<std::mutex> lock(g_telemetry_mutex);

    if (!g_telemetry_file) {
        size_t len = 0;
        char *tmp = nullptr;
        if (_dupenv_s(&tmp, &len, "TEMP") != 0 || !tmp)
            tmp = _strdup(".");
        std::string path = std::string(tmp) + "\\a2dpwb_telemetry.csv";
        free(tmp);
        if (fopen_s(&g_telemetry_file, path.c_str(), "a") != 0)
            g_telemetry_file = nullptr;
        if (g_telemetry_file) {
            fprintf(g_telemetry_file,
                    "ts_unix_ms,uptime_ms,codec,latency_ms,error_rate,loss_rate,"
                    "bitrate_kbps,queue_depth,total_sends,send_fails,dropped_frames,"
                    "encode_calls,captured_frames\n");
        }
    }
    if (!g_telemetry_file) return;

    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t hnsec = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    uint64_t epoch_ms = (hnsec - 116444736000000000ULL) / 10000;

    fprintf(g_telemetry_file,
            "%llu,%llu,%s,%.2f,%.5f,%.5f,%u,%u,%llu,%llu,%llu,%llu,%llu\n",
            (unsigned long long)epoch_ms,
            (unsigned long long)GetTickCount64(),
            codec ? codec : "?",
            st.latency_ms,
            st.error_rate,
            st.loss_rate,
            st.bitrate_kbps,
            st.queue_depth,
            (unsigned long long)st.total_sends,
            (unsigned long long)st.send_fails,
            (unsigned long long)st.dropped_frames,
            (unsigned long long)st.encode_calls,
            (unsigned long long)st.captured_frames);
    fflush(g_telemetry_file);
}

static void convert_f32_to_i16(const float *src, int16_t *dst, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        float s = std::isfinite(src[i]) ? src[i] : 0.0f;
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        dst[i] = static_cast<int16_t>(s * 32767.0f);
    }
}

static void convert_f32_to_i32(const float *src, int32_t *dst, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        float s = std::isfinite(src[i]) ? src[i] : 0.0f;
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        dst[i] = static_cast<int32_t>(static_cast<double>(s) * g_pcm_int32_scale);
    }
}

/* WASAPI callback — just copy raw PCM into the ring buffer.
 * All conversion, encoding, and sending happens in encode_thread_func. */
static std::atomic<uint32_t> ring_overflow_count{0};
static std::atomic<uint64_t> diag_capture_bytes{0};
static std::atomic<uint32_t> playback_percent{100};
static std::atomic<int> ldac_quality_request{0};
static std::atomic<uint64_t> equalizer_values{0};
static std::atomic<uint64_t> eq_clips{0};
static std::atomic<unsigned> windows_volume_changes{0};
static std::atomic<float> eq_limiter_gain{1.f};

static constexpr size_t probe_frame_limit = 128;
static bool capture_ssc_probe = false;

struct StreamAudioProbe {
    std::vector<uint8_t> capture, pre, post, ssc;
    size_t frame_count = 0;
    uint32_t rate = 0, source_rate = 0, source_channels = 0, source_bits = 0, channels = 0;

    bool collecting() const {
        return capture_ssc_probe && frame_count < probe_frame_limit;
    }

    void save(BtStackTransport &transport) const {
        if (!frame_count) return;
        try {
            const auto path = std::filesystem::path(get_config_dir()) /
                              ("ssc-probe-" + std::to_string(GetTickCount64()));
            std::filesystem::create_directories(path);
            const auto write = [&](const char *name, const auto &data) {
                std::ofstream stream(path / name, std::ios::binary);
                stream.write(reinterpret_cast<const char *>(data.data()), data.size());
                stream.close();
                if (!stream) throw std::runtime_error("audio probe write failed");
            };
            write("capture.pcm", capture);
            write("before-gain.s32le", pre);
            write("encoder-input.s32le", post);
            write("encoded.ssc", ssc);
            std::ofstream meta(path / "format.txt");
            meta << "capture_rate=" << source_rate << "\ncapture_channels=" << source_channels
                 << "\ncapture_bits=" << source_bits << "\nencoder_rate=" << rate
                 << "\nencoder_channels=" << channels << "\nencoder_full_scale=536870912"
                 << "\nencoder_frames=" << frame_count << "\n";
            transport.log_audio_diagnostic("SSC audio probe saved: " + path.string());
        } catch (const std::exception &error) {
            transport.log_audio_diagnostic(std::string("SSC audio probe failed: ") + error.what());
        }
    }
};

static void service_audio_callback(
    const uint8_t *data, uint32_t frames,
    uint32_t channels, uint32_t sample_rate, uint32_t bits_per_sample) {
    if (!g_ctx.running.load(std::memory_order_relaxed)) return;
    uint32_t byte_size = frames * channels * (bits_per_sample / 8);
    if (byte_size == 0) return;

    if (channels != g_ctx.ring.channels || sample_rate != g_ctx.ring.sample_rate ||
        bits_per_sample != g_ctx.ring.bits_per_sample) return;

    if (g_ctx.ring.available_write() < byte_size) {
        ring_overflow_count.fetch_add(frames, std::memory_order_relaxed);
        return;
    }
    g_ctx.ring.write(data, byte_size);
    diag_capture_bytes.fetch_add(byte_size, std::memory_order_relaxed);
}

/* Encode thread — reads raw PCM from ring buffer, converts, encodes, sends.
 * Processes data in small chunks (~10ms) to avoid bursty packet delivery. */
static std::atomic<int> volume_boost_db{0};

static DWORD WINAPI encode_thread_func(LPVOID) {
    DWORD task_index = 0;
    HANDLE avrt_handle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

    std::vector<uint8_t> read_buf;
    std::vector<uint8_t> downmixed_buf;
    std::vector<uint8_t> combined;
    std::vector<uint8_t> src_buf;
    std::vector<float> previous_float;
    std::vector<int16_t> previous_int;
    audio_timing::EncodeWindow timing;
    pcm_eq::Processor equalizer;
    eq_clips.store(0, std::memory_order_relaxed);
    eq_limiter_gain.store(1.f, std::memory_order_relaxed);
    uint64_t applied_eq = 0;
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    uint8_t accum[2048];
    audio_timing::EncodeBucket bucket{};
    audio_timing::EncodeStats measured{};
    uint64_t captured = 0, dropped = 0, encode_errors = 0, pcm_gaps = 0;
    uint64_t last_pcm_tick = 0;
    bool pcm_gap_reported = false;
    unsigned initial_frames = 0;
    uint64_t telemetry_bucket = 0;
    audio_timing::TransportRateWindow transport_rates, encoder_rates;
    uint64_t produced_bytes = 0;
    uint64_t previous_queue_drops = 0, previous_stalls = 0, previous_send_errors = 0, previous_sent_packets = 0;
    uint64_t previous_pcm_frames = 0, previous_pcm_drops = 0, previous_waits = 0, previous_retries = 0;
    float current_gain = audio_timing::playback_gain(playback_percent.load(std::memory_order_relaxed));
    uint32_t logged_volume = UINT32_MAX;
    unsigned logged_windows_volume = windows_volume_changes.load(std::memory_order_relaxed);
    uint64_t last_volume_peak_at = 0;
    int ldac_quality = -1;
    int ldac_applied_request = -1;
    uint64_t ldac_last_acl_waits = 0;
    uint64_t ldac_next_check = 0;
    uint64_t ldac_quiet_since = 0;
    uint64_t ldac_previous_failures = 0;
    StreamAudioProbe probe;
    auto *const session_transport = g_ctx.transport.load();
    unsigned logged_peer_volume = session_transport ? session_transport->volume_report_sequence() : 0;
    if (capture_ssc_probe) {
        probe.capture.reserve(2 * 1024 * 1024);
        probe.pre.reserve(probe_frame_limit * 864 * 8);
        probe.post.reserve(probe_frame_limit * 864 * 8);
        probe.ssc.reserve(probe_frame_limit * 4096);
    }
    const auto publish_bucket = [&](uint64_t index, AudioEncoder *encoder, BtStackTransport *transport) {
        if (bucket.index == index) return;
        if (bucket.index && encoder && transport && transport->is_streaming()) {
            const auto &ring = g_ctx.ring;
            const auto frame_bytes = ring.channels * (ring.bits_per_sample / 8);
            A2dpService::StreamStats st;
            st.bucket_index = bucket.index;
            st.bucket_samples = bucket.count;
            st.bucket_mean_ms = bucket.mean();
            st.bucket_peak_ms = bucket.peak;
            const bool write_telemetry = index - telemetry_bucket >= 8;
            if (write_telemetry) measured = timing.stats();
            st.encode_mean_ms = measured.mean;
            st.encode_max_ms = measured.max;
            st.encode_p95_ms = measured.p95;
            st.encode_p99_ms = measured.p99;
            st.deadline_exceeded = timing.exceeded();
            st.frame_budget_ms = audio_timing::frame_ms(encoder->get_pcm_frames_per_encode(), g_ctx.encode_sample_rate);
            st.playout_stalls = transport->playout_stalls();
            st.pcm_buffer_ms = audio_timing::frame_ms(ring.available_read() / frame_bytes, ring.sample_rate);
            st.latency_ms = st.bucket_mean_ms;
            st.bitrate_kbps = encoder->get_bitrate_kbps();
            st.applied_buffer_ms = transport->applied_playout_buffer();
            st.applied_ldac_request = ldac_applied_request;
            st.acl_credit_waits = transport->acl_credit_waits();
            const auto tick = GetTickCount64();
            const auto sent_bytes = transport->sent_rtp_bytes();
            const auto media = transport->media_stats();
            const auto rates = transport_rates.add(tick, sent_bytes, media.payload_bytes);
            st.rtp_kbps = rates.first;
            st.payload_kbps = rates.second;
            st.produced_kbps = encoder_rates.add(tick, produced_bytes, produced_bytes).first;
            st.lost_media_ms = 1000.0 * media.lost_samples / g_ctx.encode_sample_rate;
            st.acl_free = media.acl_free;
            st.uses_rtp = !aptx::raw(g_ctx.active_codec);
            st.sent_packets = media.sent_packets;
            st.credit_retries = media.credit_retries;
            st.acl_completed = media.acl_completed;
            st.queue_ms = media.queue_ms;
            st.peak_queue_depth = media.peak_depth;
            st.queue_depth = transport->get_queue_depth();
            st.total_sends = g_ctx.stats_total_sends.load(std::memory_order_relaxed);
            st.send_fails = transport->link_send_errors();
            st.encode_calls = g_ctx.stats_encode_calls.load(std::memory_order_relaxed);
            captured = diag_capture_bytes.load(std::memory_order_relaxed) / frame_bytes;
            dropped += ring_overflow_count.exchange(0, std::memory_order_relaxed);
            st.captured_frames = captured;
            st.dropped_frames = dropped;
            st.encoder_errors = encode_errors;
            st.pcm_gaps = pcm_gaps;
            st.queue_rejections = g_ctx.stats_send_fails.load(std::memory_order_relaxed) + media.expired_packets;
            const auto delta = [](uint64_t current, uint64_t &previous) {
                const auto elapsed = current >= previous ? current - previous : current;
                previous = current;
                return elapsed;
            };
            st.recent_queue_drops = delta(st.queue_rejections, previous_queue_drops);
            st.recent_stalls = delta(st.playout_stalls, previous_stalls);
            const auto current_errors = delta(st.send_fails, previous_send_errors);
            st.recent_send_errors = current_errors;
            st.recent_acl_waits = delta(st.acl_credit_waits, previous_waits);
            st.recent_credit_retries = delta(st.credit_retries, previous_retries);
            const auto current_sent = delta(st.sent_packets, previous_sent_packets);
            if (current_sent + current_errors)
                st.error_rate = double(current_errors) / (current_sent + current_errors);
            const auto current_captured = delta(captured, previous_pcm_frames);
            const auto current_dropped = delta(dropped, previous_pcm_drops);
            if (current_captured + current_dropped) st.loss_rate = double(current_dropped) / (current_captured + current_dropped);
            publish_stats(st);
            if (write_telemetry) {
                telemetry_bucket = index;
                telemetry_write(st, encoder->codec_name());
                char summary[480];
                snprintf(summary, sizeof(summary),
                         "%s transport: target=%u generated=%.1f sent_payload=%.1f wire=%.1f kbps queue=%u/%u ms peak=%u "
                         "sent=%llu samples=%llu at %u Hz captured_frames=%llu drops=%llu lost_audio=%.1f ms ACL free=%d waits=%llu "
                         "host waits with credit=%llu retries=%llu HCI completed=%llu",
                         encoder->codec_name(), st.bitrate_kbps, st.produced_kbps, st.payload_kbps, st.rtp_kbps,
                         st.queue_depth, st.queue_ms, st.peak_queue_depth,
                         static_cast<unsigned long long>(st.sent_packets), static_cast<unsigned long long>(media.sent_samples), g_ctx.encode_sample_rate,
                         static_cast<unsigned long long>(st.captured_frames), static_cast<unsigned long long>(st.queue_rejections),
                         st.lost_media_ms, st.acl_free, static_cast<unsigned long long>(st.acl_credit_waits),
                         static_cast<unsigned long long>(media.host_waits),
                         static_cast<unsigned long long>(st.credit_retries), static_cast<unsigned long long>(st.acl_completed));
                transport->log_audio_diagnostic(summary);
            }
        }
        bucket = {index};
    };

    while (g_ctx.running.load(std::memory_order_relaxed)) {
        WaitForSingleObject(g_ctx.ring.data_event, 10);
        if (!g_ctx.running.load(std::memory_order_relaxed)) break;

        /* Inner drain loop — process available data in small chunks
         * to spread send_media calls over time instead of bursting. */
        for (;;) {
            if (!g_ctx.running.load(std::memory_order_relaxed)) break;

            AudioEncoder *encoder = g_ctx.encoder.load(std::memory_order_acquire);
            if (!encoder) break;

            uint32_t avail = g_ctx.ring.available_read();
            if (avail == 0) break;

            uint32_t channels = g_ctx.ring.channels;
            uint32_t bits_per_sample = g_ctx.ring.bits_per_sample;
            if (channels == 0 || bits_per_sample == 0) break;

            uint32_t frame_bytes = channels * (bits_per_sample / 8);
            uint32_t frames = avail / frame_bytes;
            if (frames == 0) break;

            /* Cap read size to ~10ms of audio to avoid large encode bursts */
            uint32_t sample_rate = g_ctx.ring.sample_rate;
            if (sample_rate > 0) {
                uint32_t max_frames = sample_rate / 100; /* ~10ms */
                if (max_frames < 128) max_frames = 128;
                if (frames > max_frames) frames = max_frames;
            }

            uint32_t read_bytes = frames * frame_bytes;
            read_buf.resize(read_bytes);
            g_ctx.ring.read(read_buf.data(), read_bytes);
            if (probe.collecting() && probe.capture.size() + read_bytes <= 2 * 1024 * 1024) {
                probe.source_rate = sample_rate;
                probe.source_channels = channels;
                probe.source_bits = bits_per_sample;
                probe.capture.insert(probe.capture.end(), read_buf.begin(), read_buf.end());
            }
            last_pcm_tick = GetTickCount64();
            if (pcm_gap_reported) initial_frames = 0;
            pcm_gap_reported = false;

            try {

                /* %% SSC UHQ: 2x upsampling (48 kHz WASAPI capture → 96 kHz encode)
                 * Applied on the interleaved float32 data right after the ring read,
                 * before the integer conversion.  Doubles frames accordingly. */
                const uint32_t encode_sr = g_ctx.encode_sample_rate;
                if (encode_sr == sample_rate * 2) {
                    src_buf.resize(static_cast<size_t>(read_bytes) * 2);
                    if (bits_per_sample == 32) {
                        audio_timing::upsample_2x(reinterpret_cast<const float *>(read_buf.data()),
                                                  frames, channels, previous_float, reinterpret_cast<float *>(src_buf.data()));
                    } else if (bits_per_sample == 16) {
                        audio_timing::upsample_2x(reinterpret_cast<const int16_t *>(read_buf.data()),
                                                  frames, channels, previous_int, reinterpret_cast<int16_t *>(src_buf.data()));
                    }
                    frames *= 2;
                    read_buf.swap(src_buf);
                }

                /* Convert float32 to integer PCM */
                uint32_t use_channels = g_ctx.active_channels;
                int bps = g_ctx.bytes_per_sample;
                uint32_t total_samples = frames * channels;

                const uint8_t *pcm_data;
                if (bits_per_sample == 32) {
                    uint32_t buf_bytes = total_samples * static_cast<uint32_t>(bps);
                    if (g_ctx.pcm_buffer.size() < buf_bytes)
                        g_ctx.pcm_buffer.resize(buf_bytes);
                    if (bps == 4) {
                        convert_f32_to_i32(reinterpret_cast<const float *>(read_buf.data()),
                                           reinterpret_cast<int32_t *>(g_ctx.pcm_buffer.data()),
                                           total_samples);
                    } else {
                        convert_f32_to_i16(reinterpret_cast<const float *>(read_buf.data()),
                                           reinterpret_cast<int16_t *>(g_ctx.pcm_buffer.data()),
                                           total_samples);
                    }
                    pcm_data = g_ctx.pcm_buffer.data();
                } else if (bits_per_sample == 16) {
                    if (bps == 2) {
                        pcm_data = read_buf.data();
                    } else {
                        /* bps == 4: upscale 16-bit capture → int32 (mirrors the
                         * CLI 16→32 path for int32 encoders) */
                        uint32_t buf_bytes = total_samples * 4;
                        if (g_ctx.pcm_buffer.size() < buf_bytes)
                            g_ctx.pcm_buffer.resize(buf_bytes);
                        const int16_t *src16 = reinterpret_cast<const int16_t *>(read_buf.data());
                        int32_t *dst32 = reinterpret_cast<int32_t *>(g_ctx.pcm_buffer.data());
                        for (uint32_t i = 0; i < total_samples; i++)
                            dst32[i] = static_cast<int32_t>(src16[i]) *
                                       (g_ctx.active_codec == AudioCodec::SSC ? 16384 : 65536);
                        pcm_data = g_ctx.pcm_buffer.data();
                    }
                } else {
                    break;
                }

                /* Normalize channel layout to the negotiated stream. */
                if (channels != use_channels) {
                    uint32_t dm_bytes = frames * use_channels * static_cast<uint32_t>(bps);
                    downmixed_buf.resize(dm_bytes);
                    if (bps == 4)
                        audio_timing::normalize_pcm_channels(reinterpret_cast<const int32_t *>(pcm_data),
                                                             reinterpret_cast<int32_t *>(downmixed_buf.data()), frames, channels, use_channels);
                    else
                        audio_timing::normalize_pcm_channels(reinterpret_cast<const int16_t *>(pcm_data),
                                                             reinterpret_cast<int16_t *>(downmixed_buf.data()), frames, channels, use_channels);
                    pcm_data = downmixed_buf.data();
                }

                /* Combine with residual and encode */
                uint32_t new_pcm_bytes = frames * use_channels * static_cast<uint32_t>(bps);
                uint32_t pcm_frames_per_encode = encoder->get_pcm_frames_per_encode();
                const double budget = audio_timing::frame_ms(pcm_frames_per_encode, encode_sr);
                uint32_t bytes_per_encode = pcm_frames_per_encode * use_channels * static_cast<uint32_t>(bps);

                if (g_ctx.encode_buffer.size() < 4096)
                    g_ctx.encode_buffer.resize(4096);

                uint32_t residual_bytes = static_cast<uint32_t>(g_ctx.pcm_residual.size());
                uint32_t pcm_bytes = residual_bytes + new_pcm_bytes;
                combined.resize(pcm_bytes);
                if (residual_bytes > 0)
                    memcpy(combined.data(), g_ctx.pcm_residual.data(), residual_bytes);
                memcpy(combined.data() + residual_bytes, pcm_data, new_pcm_bytes);
                pcm_data = combined.data();

                uint32_t offset = 0;

                BtStackTransport *transport = g_ctx.transport.load(std::memory_order_acquire);
                if (!transport) break;

                uint16_t mtu = transport->get_media_mtu();
                if (mtu == 0) mtu = 679;
                uint32_t max_raw = ((g_ctx.active_codec == AudioCodec::SBC || g_ctx.active_codec == AudioCodec::SbcXq)) ? (mtu - 1) : g_ctx.active_codec == AudioCodec::AAC ? sizeof(accum)
                                                                                                                                                                            : mtu;

                if (g_ctx.active_codec == AudioCodec::LDAC) {
                    const int request = ldac_quality_request.load(std::memory_order_relaxed);
                    const auto now = GetTickCount64();
                    int desired = request;
                    if (request == 3) {
                        desired = ldac_quality < 0 ? 1 : ldac_quality;
                        if (now >= ldac_next_check) {
                            ldac_next_check = now + 500;
                            if (!ldac_quiet_since) ldac_quiet_since = now;
                            const auto media = transport->media_stats();
                            const auto failures = g_ctx.stats_send_fails.load(std::memory_order_relaxed) + media.expired_packets +
                                                  transport->playout_stalls() + transport->link_send_errors();
                            const auto acl_waits = transport->acl_credit_waits();
                            const auto target_ms = transport->playout_buffer();
                            if (failures > ldac_previous_failures || media.queue_ms > target_ms + 25 ||
                                (media.queue_ms > target_ms + 10 && acl_waits > ldac_last_acl_waits)) {
                                desired = std::min(2, desired + 1);
                                ldac_quiet_since = now;
                            } else if (media.queue_ms <= target_ms && now - ldac_quiet_since >= 10000) {
                                desired = std::max(0, desired - 1);
                                ldac_quiet_since = now;
                            }
                            ldac_previous_failures = failures;
                            ldac_last_acl_waits = acl_waits;
                        }
                    } else {
                        ldac_quiet_since = now;
                    }
                    if (desired != ldac_quality &&
                        static_cast<LdacEncoder *>(encoder)->set_quality(static_cast<EncoderQuality>(desired)))
                        ldac_quality = desired;
                    if (desired == ldac_quality) ldac_applied_request = request;
                }
                uint32_t accum_size = 0;
                uint32_t accum_frames = 0;
                uint32_t first_ts = g_ctx.timestamp;

                while (offset + bytes_per_encode <= pcm_bytes) {
                    uint32_t out_size = static_cast<uint32_t>(g_ctx.encode_buffer.size());
                    uint32_t out_frames = 0;

                    const auto volume = playback_percent.load(std::memory_order_relaxed);
                    const auto target_gain = audio_timing::playback_gain(volume);
                    const float step = 1.0f / std::max(1u, encode_sr / 80);
                    auto *frame = combined.data() + offset;
                    const auto rms = [&](auto *samples) {
                        double squares = 0;
                        for (uint32_t i = 0; i < pcm_frames_per_encode * use_channels; ++i) {
                            const double sample = static_cast<double>(samples[i]) /
                                                  (bps == 4 ? g_pcm_int32_scale : 32767.0);
                            squares += sample * sample;
                        }
                        return std::sqrt(squares / (pcm_frames_per_encode * use_channels));
                    };
                    const bool probe_frame = probe.collecting();
                    if (probe_frame) {
                        probe.rate = encode_sr;
                        probe.channels = use_channels;
                        probe.pre.insert(probe.pre.end(), frame, frame + bytes_per_encode);
                    }
                    const auto frame_rms = [&] {
                        return bps == 4 ? rms(reinterpret_cast<const int32_t *>(frame)) : rms(reinterpret_cast<const int16_t *>(frame));
                    };
                    const bool measure_volume = volume != logged_volume && current_gain == target_gain;
                    const double before_rms = measure_volume ? frame_rms() : 0;
                    const auto clips_before = equalizer.clipped_samples();
                    if (bps == 4)
                        audio_timing::apply_pcm_gain(reinterpret_cast<int32_t *>(frame), pcm_frames_per_encode, use_channels, target_gain, step, current_gain);
                    else
                        audio_timing::apply_pcm_gain(reinterpret_cast<int16_t *>(frame), pcm_frames_per_encode, use_channels, target_gain, step, current_gain);

                    const auto eq = equalizer_values.load(std::memory_order_relaxed);
                    if (eq != applied_eq) {
                        pcm_eq::Settings settings;
                        settings.enabled = (eq & 1) != 0;
                        settings.preamp = static_cast<int>((eq >> 1) & 31) - 12;
                        for (size_t i = 0; i < settings.bands.size(); ++i)
                            settings.bands[i] = static_cast<int>((eq >> (6 + 5 * i)) & 31) - 12;
                        settings.protection = static_cast<pcm_eq::Protection>((eq >> 56) & 3);
                        settings.compensate = (eq & (uint64_t{1} << 58)) != 0;
                        equalizer.configure(settings, encode_sr);
                        applied_eq = eq;
                    }
                    equalizer.set_boost(volume_boost_db.load(std::memory_order_relaxed));
                    if (bps == 4)
                        equalizer.process(reinterpret_cast<int32_t *>(frame), pcm_frames_per_encode, use_channels, g_pcm_int32_scale);
                    else
                        equalizer.process(reinterpret_cast<int16_t *>(frame), pcm_frames_per_encode, use_channels, 32767.);

                    eq_clips.store(equalizer.clipped_samples(), std::memory_order_relaxed);
                    eq_limiter_gain.store(static_cast<float>(equalizer.limiter_gain()), std::memory_order_relaxed);

                    const auto peer_volume = transport->volume_report_sequence();
                    const auto windows_volume = windows_volume_changes.load(std::memory_order_relaxed);
                    const auto peak_now = GetTickCount64();
                    const bool measure_peer = peer_volume != logged_peer_volume && peak_now - last_volume_peak_at >= 250;
                    const bool measure_windows = windows_volume != logged_windows_volume && peak_now - last_volume_peak_at >= 250;
                    if (measure_volume || measure_peer || measure_windows) {
                        const auto peak = [&](auto *samples, double full_scale) {
                            double value = 0;
                            for (uint32_t i = 0; i < pcm_frames_per_encode * use_channels; ++i)
                                value = std::max(value, std::abs(static_cast<double>(samples[i])) / full_scale);
                            return value;
                        };
                        const double pcm_peak = bps == 4 ? peak(reinterpret_cast<const int32_t *>(frame), g_pcm_int32_scale)
                                                         : peak(reinterpret_cast<const int16_t *>(frame), 32767.);
                        char gain_trace[250];
                        snprintf(gain_trace, sizeof(gain_trace),
                                 "Volume PCM peak: software=%d AVRCP=%d Windows=%d playback_pct=%u gain=%.6f peak=%.6f DSP_clips_delta=%llu",
                                 measure_volume, measure_peer, measure_windows, volume, current_gain, pcm_peak,
                                 static_cast<unsigned long long>(equalizer.clipped_samples() - clips_before));
                        transport->log_audio_diagnostic(gain_trace);
                        if (measure_volume) {
                            transport->log_audio_diagnostic("Playback gain RMS " + std::to_string(before_rms) +
                                                            " -> " + std::to_string(frame_rms()));
                            logged_volume = volume;
                        }
                        if (measure_peer) logged_peer_volume = peer_volume;
                        if (measure_windows) logged_windows_volume = windows_volume;
                        last_volume_peak_at = peak_now;
                    }

                    if (probe_frame) probe.post.insert(probe.post.end(), frame, frame + bytes_per_encode);

                    /* Track encode round-trip */
                    LARGE_INTEGER tsq, tse;
                    QueryPerformanceCounter(&tsq);

                    const uint8_t *input = pcm_data + offset;
                    auto input_bytes = bytes_per_encode;
                    if (g_ctx.active_codec == AudioCodec::AAC) {
                        const auto count = pcm_frames_per_encode * use_channels;
                        g_ctx.aac_pcm.resize(count);
                        const auto *source = reinterpret_cast<const int32_t *>(input);
                        std::transform(source, source + count, g_ctx.aac_pcm.begin(), audio_timing::quantize_s16);
                        input = reinterpret_cast<const uint8_t *>(g_ctx.aac_pcm.data());
                        input_bytes = count * sizeof(int16_t);
                    }
                    bool ok = encoder->encode(input, input_bytes, g_ctx.encode_buffer.data(), &out_size, &out_frames);

                    QueryPerformanceCounter(&tse);
                    if (probe_frame) {
                        ++probe.frame_count;
                        if (ok && out_size > 0 && out_size <= UINT16_MAX) {
                            probe.ssc.push_back(static_cast<uint8_t>(out_size));
                            probe.ssc.push_back(static_cast<uint8_t>(out_size >> 8));
                            probe.ssc.insert(probe.ssc.end(), g_ctx.encode_buffer.begin(),
                                             g_ctx.encode_buffer.begin() + out_size);
                        }
                    }
                    if (!ok) {
                        ++encode_errors;
                        g_ctx.stats_encoder_errors.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (initial_frames < 6) {
                        ++initial_frames;
                        double peaks[2]{};
                        uint32_t saturated = 0;
                        const auto track_peak = [&](auto *pcm) {
                            const double full_scale = bps == 4 ? g_pcm_int32_scale : 32767.0;
                            for (uint32_t f = 0; f < pcm_frames_per_encode; ++f) {
                                for (uint32_t c = 0; c < use_channels; ++c) {
                                    const double normalized = std::abs(static_cast<double>(pcm[f * use_channels + c])) / full_scale;
                                    peaks[c] = std::max(peaks[c], normalized);
                                    if (normalized >= 1.0) ++saturated;
                                }
                            }
                        };
                        if (bps == 4)
                            track_peak(reinterpret_cast<const int32_t *>(frame));
                        else
                            track_peak(reinterpret_cast<const int16_t *>(frame));
                        char diagnostic[320];
                        snprintf(diagnostic, sizeof(diagnostic),
                                 "Audio startup frame %u: capture=%u Hz/%u ch/%u-bit, encoder=%u Hz/%u ch/%d-bit, PCM=%u bytes, RTP=%u, encoded=%u bytes, ok=%d, post-gain peaks=%.6f/%.6f, full-scale samples=%u",
                                 initial_frames, sample_rate, channels, bits_per_sample, encode_sr, use_channels, bps * 8,
                                 bytes_per_encode, g_ctx.timestamp, out_size, ok ? 1 : 0, peaks[0], peaks[1], saturated);
                        transport->log_audio_diagnostic(diagnostic);
                    }
                    double ms = (double)(tse.QuadPart - tsq.QuadPart) * 1000.0 / (double)frequency.QuadPart;
                    publish_bucket(GetTickCount64() / audio_timing::stats_interval_ms, encoder, transport);
                    bucket.add(ms);
                    timing.add(ms, budget);
                    g_ctx.stats_encode_calls.fetch_add(1, std::memory_order_relaxed);

                    if (ok && out_size > 0) {
                        produced_bytes += out_size;
                        const bool packet_per_frame = g_ctx.active_codec != AudioCodec::SBC && g_ctx.active_codec != AudioCodec::SbcXq;
                        if ((packet_per_frame || accum_size + out_size > max_raw || accum_frames + out_frames > 15) && accum_frames > 0) {
                            bool sent = transport->send_media(accum, accum_size, first_ts, g_ctx.timestamp - first_ts,
                                                              static_cast<uint8_t>(accum_frames), g_ctx.active_codec);
                            g_ctx.stats_total_sends.fetch_add(1, std::memory_order_relaxed);
                            if (!sent) g_ctx.stats_send_fails.fetch_add(1, std::memory_order_relaxed);
                            accum_size = 0;
                            accum_frames = 0;
                            first_ts = g_ctx.timestamp;
                        }
                        if (accum_size + out_size <= sizeof(accum) && accum_size + out_size <= max_raw) {
                            memcpy(accum + accum_size, g_ctx.encode_buffer.data(), out_size);
                            accum_size += out_size;
                            accum_frames += out_frames;
                            if (accum_frames == out_frames) first_ts = g_ctx.timestamp;
                        } else {
                            g_ctx.stats_send_fails.fetch_add(1, std::memory_order_relaxed);
                        }
                    }

                    if (ok && g_ctx.active_codec == AudioCodec::LDAC)
                        g_ctx.timestamp += out_frames * ldac::frame_samples(encode_sr);
                    else if (ok && g_ctx.active_codec == AudioCodec::LhdcV5)
                        g_ctx.timestamp += out_frames * pcm_frames_per_encode;
                    else
                        g_ctx.timestamp += pcm_frames_per_encode;
                    offset += bytes_per_encode;
                }

                if (accum_frames > 0) {
                    bool sent = transport->send_media(accum, accum_size, first_ts, g_ctx.timestamp - first_ts,
                                                      static_cast<uint8_t>(accum_frames), g_ctx.active_codec);
                    g_ctx.stats_total_sends.fetch_add(1, std::memory_order_relaxed);
                    if (!sent) g_ctx.stats_send_fails.fetch_add(1, std::memory_order_relaxed);
                }

                uint32_t remaining = pcm_bytes - offset;
                if (remaining > 0 && remaining < bytes_per_encode) {
                    g_ctx.pcm_residual.resize(remaining);
                    memcpy(g_ctx.pcm_residual.data(), pcm_data + offset, remaining);
                } else {
                    g_ctx.pcm_residual.clear();
                }

            } catch (const std::exception &e) {
                fprintf(stderr, "encode_thread: exception: %s\n", e.what());
                fflush(stderr);
                g_ctx.running.store(false);
                break;
            } catch (...) {
                fprintf(stderr, "encode_thread: unknown exception\n");
                fflush(stderr);
                g_ctx.running.store(false);
                break;
            }
        } /* inner drain loop */

        if (last_pcm_tick && !pcm_gap_reported && GetTickCount64() - last_pcm_tick >= 50) {
            pcm_gap_reported = true;
            ++pcm_gaps;
            if (auto *transport = g_ctx.transport.load())
                transport->log_audio_diagnostic("PCM capture gap of at least 50 ms: empty WASAPI handoff; captured_bytes=" +
                                                std::to_string(diag_capture_bytes.load()) + " independent of queued ACL media");
        }
        if (g_ctx.running.load(std::memory_order_relaxed))
            publish_bucket(GetTickCount64() / audio_timing::stats_interval_ms, g_ctx.encoder.load(), g_ctx.transport.load());
    }

    if (avrt_handle) AvRevertMmThreadCharacteristics(avrt_handle);
    if (session_transport) probe.save(*session_transport);
    return 0;
}

static const char *codec_name_for(AudioCodec c) {
    switch (c) {
    case AudioCodec::Aptx:
        return "aptX";
    case AudioCodec::AptxHd:
        return "aptX HD";
    case AudioCodec::AptxAdaptive:
        return "aptX Adaptive";
    case AudioCodec::AptxLl:
        return "aptX Low Latency";
    case AudioCodec::SbcXq:
        return "SBC XQ";
    case AudioCodec::SSC:
        return "SSC";
    case AudioCodec::LhdcV5:
        return "LHDC V5";
    case AudioCodec::LDAC:
        return "LDAC";
    case AudioCodec::AAC:
        return "AAC";
    case AudioCodec::SBC:
        return "SBC";
    }
    return "Unknown";
}

} /* anonymous namespace */

/* ======================================================================== */
/* A2dpService                                                               */
/* ======================================================================== */

A2dpService::A2dpService() {
    check_firmware_present();
}

A2dpService::~A2dpService() {
    stop_streaming_and_wait();
    if (scan_thread_.joinable()) scan_thread_.join();
    shutdown_btstack();
}

void A2dpService::set_device_caps(bool sbc, bool aac, bool ssc, bool ssc_uhq,
                                  uint8_t ssc_cap, uint8_t supported_modes, uint8_t ldac_rates, uint8_t extra_codecs, uint32_t rate_bits, bool adaptive_advertised, bool adaptive_busy, bool discovery_incomplete, uint8_t lhdc_versions) {
    device_rate_bits_.store(rate_bits, std::memory_order_relaxed);
    device_lhdc_versions_.store(lhdc_versions, std::memory_order_relaxed);
    device_ssc_cap_.store(ssc_cap, std::memory_order_relaxed);
    uint32_t bits = 1u;
    if (sbc) bits |= (1u << 1);
    if (aac) bits |= (1u << 2);
    if (ssc) bits |= (1u << 3);
    if (ssc_uhq) bits |= (1u << 4);
    if (adaptive_advertised) bits |= (1u << 5);
    if (adaptive_busy) bits |= (1u << 6);
    if (discovery_incomplete) bits |= (1u << 7);
    bits |= static_cast<uint32_t>(supported_modes) << 8;
    bits |= static_cast<uint32_t>(ldac_rates) << 16;
    bits |= static_cast<uint32_t>(extra_codecs) << 24;
    device_caps_bits_.store(bits, std::memory_order_release);
}

A2dpService::DeviceCaps A2dpService::get_device_caps() const {
    uint32_t bits = device_caps_bits_.load(std::memory_order_acquire);
    DeviceCaps c;
    c.supported_ssc_modes = static_cast<uint8_t>(bits >> 8);
    c.known = (bits & 1u) != 0;
    c.adaptive_advertised = (bits & (1u << 5)) != 0;
    c.adaptive_busy = (bits & (1u << 6)) != 0;
    c.discovery_incomplete = (bits & (1u << 7)) != 0;
    c.rate_bits = device_rate_bits_.load(std::memory_order_relaxed);
    c.lhdc_versions = device_lhdc_versions_.load(std::memory_order_relaxed);
    c.sbc = (bits & (1u << 1)) != 0;
    c.aac = (bits & (1u << 2)) != 0;
    c.ssc = (bits & (1u << 3)) != 0;
    c.ssc_uhq = (bits & (1u << 4)) != 0;
    c.ldac_rates = static_cast<uint8_t>(bits >> 16);
    c.extra_codecs = static_cast<uint8_t>(bits >> 24);
    c.ssc_cap = device_ssc_cap_.load(std::memory_order_relaxed);
    return c;
}

std::string A2dpService::get_config_dir() const {
    return ::get_config_dir();
}

std::string A2dpService::get_exe_dir() const {
    char buf[MAX_PATH];
    if (GetModuleFileNameA(NULL, buf, MAX_PATH)) {
        char *sep = strrchr(buf, '\\');
        if (!sep) sep = strrchr(buf, '/');
        if (sep) {
            *sep = '\0';
            return buf;
        }
    }
    return ".";
}

void A2dpService::set_state_callback(StateCallback cb) {
    std::lock_guard<std::mutex> lock(cb_mutex_);
    state_cb_ = std::move(cb);
}

void A2dpService::set_stream_info_callback(StreamInfoCallback cb) {
    std::lock_guard<std::mutex> lock(cb_mutex_);
    stream_info_cb_ = std::move(cb);
}

void A2dpService::set_scan_complete_callback(ScanCompleteCallback cb) {
    std::lock_guard<std::mutex> lock(cb_mutex_);
    scan_complete_cb_ = std::move(cb);
}

std::string A2dpService::ssc_error() {
    std::lock_guard<std::mutex> lock(ssc_error_mutex_);
    return ssc_error_;
}

void A2dpService::notify_state(State s, const std::string &text) {
    const auto previous = state_.exchange(s);
    diagnostic::state(connection_generation(), static_cast<int>(previous), static_cast<int>(s), text, s == State::Error);
    fprintf(stderr, "A2dpService: session=%llu state=%d text=%s\n",
            static_cast<unsigned long long>(connection_generation()), (int)s, text.c_str());
    fflush(stderr);
    std::lock_guard<std::mutex> lock(cb_mutex_);
    if (state_cb_) state_cb_(s, text);
}

void A2dpService::notify_stream_info(const StreamInfo &info) {
    std::lock_guard<std::mutex> lock(cb_mutex_);
    if (stream_info_cb_) stream_info_cb_(info);
}

void A2dpService::set_stats_callback(StatsCallback cb) {
    {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        stats_cb_ = cb;
    }
    std::lock_guard<std::mutex> lock(g_stats_mutex);
    if (cb) {
        g_stats_notify = [this](const StreamStats &st) {
            static thread_local uint64_t last_summary = 0;
            const auto tick = GetTickCount64();
            if (tick - last_summary >= 1000 || st.recent_send_errors || st.recent_queue_drops) {
                last_summary = tick;
                char row[384];
                snprintf(row, sizeof(row), "%u,%.2f,%.2f,%.2f,%.2f,%u,%u,%.3f,%.3f,%llu,%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
                         st.bitrate_kbps, st.produced_kbps, st.payload_kbps, st.rtp_kbps, st.pcm_buffer_ms, st.queue_depth, st.queue_ms,
                         st.encode_mean_ms, st.encode_max_ms, static_cast<unsigned long long>(st.queue_rejections), st.acl_free,
                         static_cast<unsigned long long>(st.acl_credit_waits), static_cast<unsigned long long>(st.credit_retries),
                         static_cast<unsigned long long>(st.acl_completed), static_cast<unsigned long long>(st.send_fails),
                         static_cast<unsigned long long>(st.pcm_gaps), static_cast<unsigned long long>(st.dropped_frames),
                         static_cast<unsigned long long>(st.encoder_errors));
                diagnostic::audio(row);
            }
            std::lock_guard<std::mutex> lk(cb_mutex_);
            if (stats_cb_) stats_cb_(st);
        };
    } else {
        g_stats_notify = {};
    }
}

uint64_t A2dpService::equalizer_clips() const {
    return eq_clips.load(std::memory_order_relaxed);
}

double A2dpService::equalizer_limiter_db() const {
    return -20. * std::log10(eq_limiter_gain.load(std::memory_order_relaxed));
}

void A2dpService::set_equalizer(const pcm_eq::Settings &settings) {
    const auto pack = [](int value) { return static_cast<uint64_t>(std::clamp(value, -12, 12) + 12); };
    uint64_t bits = settings.enabled ? 1 : 0;
    bits |= pack(settings.preamp) << 1;
    for (size_t i = 0; i < settings.bands.size(); ++i)
        bits |= pack(settings.bands[i]) << (6 + 5 * i);
    bits |= static_cast<uint64_t>(settings.protection) << 56;
    if (settings.compensate) bits |= uint64_t{1} << 58;
    equalizer_values.store(bits, std::memory_order_relaxed);
}

void A2dpService::set_volume_boost(int db) {
    volume_boost_db.store(std::clamp(db, 0, 6), std::memory_order_relaxed);
}

uint8_t A2dpService::reported_device_volume() {
    std::lock_guard<std::mutex> lock(transport_mutex_);
    return transport_ ? transport_->get_absolute_volume() : 255;
}

void A2dpService::set_playback_volume(uint32_t percent) {
    playback_percent.store(std::min(percent, 100u), std::memory_order_relaxed);
}

void A2dpService::set_device_volume(float volume) {
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    uint8_t vol127 = static_cast<uint8_t>(volume * 127.0f + 0.5f);
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (transport_) transport_->set_absolute_volume(vol127);
}

float A2dpService::get_device_volume() const {
    const auto volume = get_absolute_volume();
    return volume <= 127 ? static_cast<float>(volume) / 127.0f : 0.0f;
}

uint8_t A2dpService::get_absolute_volume() const {
    if (!transport_) return 0;
    return transport_->get_absolute_volume();
}

void A2dpService::set_volume_changed_callback(VolumeChangedCallback cb) {
    std::lock_guard<std::mutex> lock(cb_mutex_);
    volume_cb_ = std::move(cb);
}

bool A2dpService::set_auto_mute_output(bool enabled) {
    auto_mute_output_ = enabled;
    const bool applied = speaker_mute_.set_enabled(enabled);
    fprintf(stderr, "A2dpService: auto_mute_output=%d applied=%d\n", enabled, applied);
    return applied;
}

/* ======================================================================== */
/* Device list                                                               */
/* ======================================================================== */

std::vector<A2dpService::DeviceEntry> A2dpService::get_devices() const {
    std::lock_guard<std::mutex> lock(device_mutex_);
    return device_list_;
}

void A2dpService::load_saved_devices() {
    std::string path = get_config_dir() + "\\devices.txt";
    FILE *f = nullptr;
    fopen_s(&f, path.c_str(), "r");
    if (!f) return;

    char line[272];
    std::lock_guard<std::mutex> lock(device_mutex_);
    while (fgets(line, sizeof(line), f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *sep = strchr(line, '|');
        if (!sep || (sep - line) < 17) continue;

        DeviceEntry dev{};
        *sep = '\0';
        dev.addr_str = line;
        dev.name = sep + 1;
        dev.audio_device = true;
        dev.saved = true;

        unsigned a[6];
        if (sscanf(line, "%02X:%02X:%02X:%02X:%02X:%02X",
                   &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6) {
            for (int i = 0; i < 6; i++) dev.address[i] = static_cast<uint8_t>(a[i]);
            diagnostic::name(dev.addr_str, {}, dev.name, "registered device file");
            device_list_.push_back(std::move(dev));
        }
    }
    fclose(f);
}

void A2dpService::save_device(const char *addr_str, const std::string &name) {
    std::lock_guard<std::mutex> lock(device_mutex_);

    const auto current = std::find_if(device_list_.begin(), device_list_.end(),
                                      [&](const DeviceEntry &device) { return device.addr_str == addr_str; });
    if (current != device_list_.end()) {
        if (!name.empty()) {
            diagnostic::name(addr_str, current->name, name, "registered radio result");
            current->name = name;
        }
        current->saved = true;
    } else {
        DeviceEntry device{};
        if (!BtDeviceDiscovery::parse_address(addr_str, device.address)) return;
        device.addr_str = addr_str;
        device.name = name;
        device.saved = device.audio_device = true;
        diagnostic::name(device.addr_str, {}, device.name, "new registration");
        device_list_.push_back(std::move(device));
    }

    std::string path = get_config_dir() + "\\devices.txt";
    FILE *f = nullptr;
    fopen_s(&f, path.c_str(), "w");
    if (!f) return;

    for (auto &d : device_list_) {
        if (d.saved)
            fprintf(f, "%s|%s\n", d.addr_str.c_str(), d.name.c_str());
    }
    fclose(f);
}

void A2dpService::delete_saved_device(int index) {
    std::lock_guard<std::mutex> lock(device_mutex_);

    if (index < 0 || index >= static_cast<int>(device_list_.size())) return;

    auto &d = device_list_[index];
    d.saved = false;

    /* If device was only in the list because it was saved (not discovered
       via scan), remove it entirely so it disappears from the UI. */
    if (!d.audio_device) {
        device_list_.erase(device_list_.begin() + index);
    }

    /* Rewrite devices.txt without deleted entry */
    std::string path = get_config_dir() + "\\devices.txt";
    FILE *f = nullptr;
    fopen_s(&f, path.c_str(), "w");
    if (!f) return;

    for (auto &dd : device_list_) {
        if (dd.saved)
            fprintf(f, "%s|%s\n", dd.addr_str.c_str(), dd.name.c_str());
    }
    fclose(f);
}

/* ======================================================================== */
/* Firmware                                                                  */
/* ======================================================================== */

std::string A2dpService::firmware_status() const {
    std::lock_guard<std::mutex> lock(firmware_status_mutex_);
    return firmware_status_text_;
}

void A2dpService::check_firmware_present() {
    auto validate_file = [](const char *path, uint32_t min_size) -> bool {
        FILE *f = nullptr;
        if (fopen_s(&f, path, "rb") != 0 || !f) return false;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        char hdr[16] = {};
        fread(hdr, 1, sizeof(hdr), f);
        fclose(f);
        if ((uint32_t)sz < min_size) return false;
        if (memcmp(hdr, "<!doctype", 9) == 0 || memcmp(hdr, "<html", 5) == 0) return false;
        return true;
    };

    /* Check if a file exists (any size, including 0). */
    auto file_exists = [](const char *path) -> bool {
        FILE *f = nullptr;
        if (fopen_s(&f, path, "rb") != 0 || !f) return false;
        fclose(f);
        return true;
    };

    /* Determine firmware filenames based on selected chip type.
     * pid==0 means no chip selected — try stem-based lookup. */
    uint16_t pid = bt_chip_pid_;
    const char *fw = BtAdapterEnumerator::realtek_fw_name(pid);
    const char *cfg = BtAdapterEnumerator::realtek_cfg_name(pid);

    std::string cfg_dir = get_config_dir();
    std::string fw_path, cfg_path;

    if (fw && cfg) {
        /* Known chip — use chip_db filenames */
        fw_path = cfg_dir + "\\" + fw + ".bin";
        cfg_path = cfg_dir + "\\" + cfg + ".bin";
    } else if (!bt_chip_fw_stem_.empty()) {
        /* Unknown chip but firmware stem set from file scan */
        fw_path = cfg_dir + "\\" + bt_chip_fw_stem_ + "_fw.bin";
        cfg_path = cfg_dir + "\\" + bt_chip_fw_stem_ + "_config.bin";
    } else {
        firmware_present_ = false;
        return;
    }

    /* Firmware must be valid binary >10KB. Config may be empty (BTstack uses efuse). */
    firmware_present_ = validate_file(fw_path.c_str(), 10000) && file_exists(cfg_path.c_str());
}

void A2dpService::download_firmware() {
    /* No-op: firmware download is now manual (user downloads via browser).
     * Kept for API compatibility. */
}

/* ======================================================================== */
/* BTstack lifecycle                                                         */
/* ======================================================================== */

std::string A2dpService::negotiation_log() {
    std::lock_guard<std::mutex> lock(transport_mutex_);
    return transport_ ? transport_->negotiation_log() : std::string{};
}

void A2dpService::allow_incoming_peers(const std::vector<auto_connect::IncomingPeer> &peers) {
    std::lock_guard<std::mutex> lock(transport_mutex_);
    incoming_peers_ = peers;
    if (transport_) transport_->set_incoming_peers(peers);
}

std::string A2dpService::pending_incoming_peer() {
    std::unique_lock<std::mutex> lock(transport_mutex_, std::try_to_lock);
    return lock && transport_ ? transport_->pending_incoming_peer() : std::string{};
}

std::optional<std::vector<std::string>> A2dpService::take_standby_observations() {
    std::unique_lock<std::mutex> lock(transport_mutex_, std::try_to_lock);
    return lock && transport_ ? transport_->take_standby_observations() : std::nullopt;
}

bool A2dpService::standby_outbound_blocked() {
    std::unique_lock<std::mutex> lock(transport_mutex_, std::try_to_lock);
    return !lock || (transport_ && transport_->standby_outbound_blocked());
}

bool A2dpService::ensure_btstack_init() {
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (btstack_ready_.load() && transport_ && transport_->hci_ready()) return true;
    btstack_ready_.store(false);
    if (transport_ && transport_->uses_a760()) {
        btstack_init_failed_.store(true);
        return false;
    }
    if (transport_) transport_->shutdown();
    btstack_init_failed_.store(false);

    return initialize_btstack_locked(nullptr, nullptr);
}

bool A2dpService::start_a760_experiment(A760Firmware firmware, std::string &report) {
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (bluetooth_busy() || firmware.device_path().empty()) {
        report += "ABORT: Bluetooth service busy or no verified A760 interface\n";
        return false;
    }
    if (transport_) transport_->shutdown();
    transport_.reset();
    btstack_ready_.store(false);
    btstack_init_failed_.store(false);
    return initialize_btstack_locked(&firmware, &report);
}

bool A2dpService::initialize_btstack_locked(A760Firmware *firmware, std::string *report) {
    transport_ = std::make_unique<BtStackTransport>();
    transport_->set_name_callback([this](const std::string &address, const std::string &name) {
        if (name_callback_) name_callback_(address, name);
    });
    transport_->set_volume_changed_callback([this](uint8_t vol) {
        std::lock_guard<std::mutex> lk(cb_mutex_);
        if (volume_cb_) volume_cb_(vol);
    });
    transport_->set_headset_status_callback([this] {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        if (headset_status_cb_) headset_status_cb_();
    });
    transport_->set_hci_dump_enabled(false);
    if (debug_mode_) {
        transport_->set_hci_dump_file(get_config_dir() + "\\hci_dump.pklg");
    }
    transport_->set_firmware_dir(get_config_dir());
    transport_->set_link_key_dir(get_config_dir());
    transport_->set_incoming_peers(incoming_peers_);
    transport_->set_standby_callback(standby_cb_);
    transport_->reserve_radio(bluetooth_busy());

    if (firmware) {
        transport_->set_a760_experiment(std::move(*firmware));
    } else {
        /* Use the chip PID selected in Firmware settings.
         * pid==0 means non-Realtek or no chip selected — skip chipset init. */
        uint16_t pid = bt_chip_pid_;
        if (pid != 0) {
            const char *name = BtAdapterEnumerator::realtek_chip_name(pid);
            fprintf(stderr, "A2dpService: Using chip %s (0x%04X)\n",
                    name ? name : "unknown", pid);
        } else {
            fprintf(stderr, "A2dpService: No Realtek chip selected, skipping chipset init\n");
        }
        transport_->set_product_id(pid);
        if (!bt_chip_fw_stem_.empty()) {
            transport_->set_fw_stem(bt_chip_fw_stem_);
        }
    }

    const bool ready = transport_->init(nullptr);
    if (report) *report += transport_->a760_report();
    if (!ready) {
        if (report) *report += "BTstack initialization failed; unplug/reconnect A760 before retry\n";
        btstack_init_failed_.store(true);
        return false;
    }
    btstack_ready_.store(true);
    return true;
}

void A2dpService::reset_btstack() {
    shutdown_btstack();
    btstack_init_failed_.store(false);
}

void A2dpService::shutdown_btstack() {
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (transport_) {
        transport_->shutdown();
        transport_.reset();
    }
    btstack_ready_.store(false);
}

/* ======================================================================== */
/* Scanning                                                                  */
/* ======================================================================== */

void A2dpService::start_scan() {
    std::lock_guard<std::mutex> lifecycle(streaming_lifecycle_mutex_);
    if (bluetooth_busy()) return;
    if (scan_thread_.joinable()) scan_thread_.join();
    scan_cancelled_.store(false);
    scanning_.store(true);
    {
        std::lock_guard<std::mutex> lock(transport_mutex_);
        if (transport_) {
            transport_->request_scan_cancel(false);
            transport_->reserve_radio(true);
        }
    }
    notify_state(state_.load(), L("status.initializing_scan"));
    try {
        scan_thread_ = std::thread([this] { scan_thread_func(); });
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(transport_mutex_);
            if (transport_) transport_->reserve_radio(false);
        }
        scanning_.store(false);
        notify_state(State::Error, L("error.btstack_crash_scan"));
        std::lock_guard<std::mutex> lock(cb_mutex_);
        if (scan_complete_cb_) scan_complete_cb_();
    }
}

void A2dpService::cancel_scan() {
    scan_cancelled_.store(true);
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (scanning_.load() && transport_) transport_->request_scan_cancel();
}

/* SEH wrapper — must be a free function without C++ objects to satisfy MSVC */
static int seh_call(void (*func)(void *), void *arg) {
    __try {
        func(arg);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return static_cast<int>(GetExceptionCode());
    }
}

void A2dpService::scan_thread_func() {
    int code = -1;
    try {
        code = seh_call([](void *p) { static_cast<A2dpService *>(p)->scan_thread_func_inner(); }, this);
    } catch (...) {
        // Every exit must release the radio and restore the search controls.
    }
    if (code != 0) notify_state(State::Error, L("error.btstack_crash_scan"));
    {
        std::lock_guard<std::mutex> lock(transport_mutex_);
        if (transport_) transport_->reserve_radio(false);
    }
    scanning_.store(false);
    std::lock_guard<std::mutex> lock(cb_mutex_);
    if (scan_complete_cb_) scan_complete_cb_();
}

void A2dpService::scan_thread_func_inner() {
    if (!ensure_btstack_init()) {
        if (btstack_init_failed_.load())
            notify_state(State::Error, L("error.btstack_init_restart"));
        else
            notify_state(State::Error, L("error.btstack_init"));
        return;
    }

    notify_state(state_.load(), L("status.scanning_devices"));

    if (!transport_->wait_for_radio_idle()) {
        notify_state(State::Error, "Bluetooth inquiry still in progress");
        return;
    }
    if (scan_cancelled_.load()) return;
    transport_->scan_devices(8);

    const auto &results = transport_->get_discovered_devices();
    std::vector<BtDevice> remembered;
    if (std::any_of(results.begin(), results.end(), [](const auto &device) { return device.name.empty(); }))
        remembered = BtDeviceDiscovery::scan_paired_devices();
    {
        std::lock_guard<std::mutex> lock(device_mutex_);
        device_list_.erase(
            std::remove_if(device_list_.begin(), device_list_.end(),
                           [](const DeviceEntry &e) { return !e.saved; }),
            device_list_.end());

        for (auto &d : results) {
            char buf[18];
            snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                     d.address[0], d.address[1], d.address[2],
                     d.address[3], d.address[4], d.address[5]);

            bool exists = false;
            for (auto &existing : device_list_) {
                if (existing.addr_str == buf) {
                    if (!d.name.empty()) {
                        diagnostic::name(existing.addr_str, existing.name, d.name, "inquiry/EIR or Remote Name");
                        existing.name = d.name;
                    }
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                DeviceEntry sd{};
                memcpy(sd.address, d.address, 6);
                sd.name = d.name;
                if (sd.name.empty()) {
                    const auto known = std::find_if(remembered.begin(), remembered.end(), [&](const BtDevice &device) {
                        return std::equal(device.address, device.address + 6, std::reverse_iterator(d.address + 6));
                    });
                    if (known != remembered.end()) sd.name = known->name;
                }
                sd.addr_str = buf;
                sd.audio_device = (((d.cod >> 8) & 0x1F) == 0x04);
                sd.saved = false;
                device_list_.push_back(std::move(sd));
            }
        }
    }

    // Persist changed names for already saved addresses after releasing the list lock.
    for (const auto &device : get_devices()) {
        if (device.saved && !device.name.empty()) {
            save_device(device.addr_str.c_str(), device.name);
            break; // save_device writes the entire saved list.
        }
    }

    char msg[64];
    snprintf(msg, sizeof(msg), "Scan complete: %zu device(s) found",
             transport_->get_discovered_devices().size());
    notify_state(state_.load(), msg);
}

/* ======================================================================== */
/* Streaming                                                                 */
/* ======================================================================== */

void A2dpService::set_ldac_quality(int index) {
    ldac_quality_request.store(std::clamp(index, 0, 3), std::memory_order_relaxed);
}

uint32_t A2dpService::set_playout_buffer(uint32_t ms) {
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (!transport_ || !running_.load() || !g_ctx.running.load()) return 0;
    transport_->set_playout_buffer(std::clamp<uint32_t>(ms, 10, 150));
    return transport_->playout_buffer();
}

bool A2dpService::start_streaming(const ConnectionProfile &profile) {
    std::lock_guard<std::mutex> lock(streaming_lifecycle_mutex_);
    fprintf(stderr, "A2dpService: start_streaming called, running=%d\n", running_.load());
    fprintf(stderr, "A2dpService:   profile='%s' codec=%s bit_depth=%u sample_rate=%u\n",
            profile.name.c_str(), profile.codec.c_str(), profile.bit_depth, profile.sample_rate);
    fprintf(stderr, "A2dpService:   capture_mode=%s audio_device='%s' auto_switch=%d\n",
            profile.capture_mode.c_str(), profile.audio_device_name.c_str(), profile.auto_switch_device);
    fflush(stderr);

    if (bluetooth_busy()) return false;

    // Finish callbacks from the previous session before publishing a new profile.
    if (worker_thread_.joinable()) worker_thread_.join();
    connection_generation_.fetch_add(1);
    diagnostic::session(connection_generation(), profile.device_address, profile.device_name,
                        audio_reconfiguration_active_.load() ? "codec-change" : profile.automatic_connection ? "automatic"
                                                                                                             : "manual");
    diagnostic::event(diagnostic::Severity::Info, "service", __func__, "requested_codec=" + profile.codec + " quality=" + profile.quality + " rate=" + std::to_string(profile.sample_rate) + " pcm_bits=" + std::to_string(profile.bit_depth) + " bitrate_kbps=" + std::to_string(profile.bitrate_kbps));
    device_caps_bits_.store(0, std::memory_order_release);
    active_profile_ = profile;
    set_ldac_quality(ProfileManager::quality_to_index(profile.quality));
    stop_requested_.store(false);
    running_.store(true);
    {
        std::lock_guard<std::mutex> guard(transport_mutex_);
        if (transport_) {
            transport_->reserve_radio(true);
            transport_->begin_connection_attempt();
        }
    }
    notify_state(State::Connecting, L("status.initializing"));

    {
        std::lock_guard<std::mutex> lock(ssc_error_mutex_);
        ssc_error_.clear();
    }
    try {
        worker_thread_ = std::thread(&A2dpService::streaming_thread_func, this);
    } catch (...) {
        {
            std::lock_guard<std::mutex> guard(transport_mutex_);
            if (transport_) transport_->reserve_radio(false);
        }
        running_.store(false);
        notify_state(State::Error, L("error.btstack_crash_stream"));
        return false;
    }
    fprintf(stderr, "A2dpService: new worker thread started\n");
    fflush(stderr);
    return true;
}

void A2dpService::stop_streaming() {
    request_stop_streaming();
    end_audio_reconfiguration();
}

void A2dpService::request_stop_streaming() {
    fprintf(stderr, "A2dpService: stop_streaming called, running=%d\n", running_.load());
    fflush(stderr);
    stop_requested_.store(true);
    g_ctx.running.store(false);

    /* Cancel any blocking waits in transport layer (e.g. connect_a2dp) */
    {
        std::lock_guard<std::mutex> lock(transport_mutex_);
        if (transport_)
            transport_->cancel_pending_waits();
    }

    if (running_.load()) notify_state(State::Connecting, "status.disconnecting");
}

void A2dpService::stop_streaming_and_wait() {
    std::lock_guard<std::mutex> lock(streaming_lifecycle_mutex_);
    request_stop_streaming();
    if (worker_thread_.joinable()) worker_thread_.join();
    end_audio_reconfiguration();
}

void A2dpService::begin_audio_reconfiguration() {
    audio_reconfiguration_active_.store(true);
    speaker_mute_.begin_reconfiguration();
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (transport_) transport_->preserve_headset_control(true);
}

void A2dpService::end_audio_reconfiguration() {
    audio_reconfiguration_active_.store(false);
    speaker_mute_.end_reconfiguration();
    std::lock_guard<std::mutex> lock(transport_mutex_);
    if (transport_) transport_->preserve_headset_control(false);
}

void A2dpService::stop_for_audio_reconfiguration() {
    std::lock_guard<std::mutex> lock(streaming_lifecycle_mutex_);
    request_stop_streaming();
    if (worker_thread_.joinable()) worker_thread_.join();
}

void A2dpService::streaming_thread_func() {
    int code = -1;
    try {
        code = seh_call([](void *p) { static_cast<A2dpService *>(p)->streaming_thread_func_inner(); }, this);
    } catch (...) {
        // C++ startup failures must reach the same terminal UI state as SEH.
    }
    if (code != 0) {
        fprintf(stderr, "A2dpService: SEH exception 0x%08x in streaming thread\n", (unsigned)code);
        fflush(stderr);
        notify_state(State::Error, L("error.btstack_crash_stream"));
        g_ctx.running.store(false);
        g_ctx.encoder.store(nullptr);
        g_ctx.transport.store(nullptr);
    }
    speaker_mute_.worker_finished();
    set_device_caps(false, false, false, false, 0);
    {
        std::lock_guard<std::mutex> lock(transport_mutex_);
        if (transport_) transport_->reserve_radio(false);
    }
    running_.store(false);
    if (stop_requested_.load()) notify_state(State::Idle, L("status.ready"));
}

void A2dpService::streaming_thread_func_inner() {
    const auto com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct ComCleanup {
        HRESULT result;
        ~ComCleanup() {
            if (SUCCEEDED(result)) CoUninitialize();
        }
    } com_cleanup{com_result};

    auto &p = active_profile_;

    LOG_INFO("A2dpService: streaming_thread started");
    LOG_INFO("A2dpService:   codec=%s quality=%s bit_depth=%u sample_rate=%u",
             p.codec.c_str(), p.quality.c_str(), p.bit_depth, p.sample_rate);
    LOG_INFO("A2dpService:   capture_mode=%s device_addr=%s device_name=%s",
             p.capture_mode.c_str(), p.device_address.c_str(), p.device_name.c_str());

    /* Parse device address */
    uint8_t target_addr[6] = {};
    if (!BtDeviceDiscovery::parse_address(p.device_address.c_str(), target_addr)) {
        notify_state(State::Error, L("error.invalid_address"));
        return;
    }

    /* Determine codec (index: 0=SSC, 1=AAC, 2=SBC) */
    const auto codec_index = ProfileManager::codec_to_index(p.codec);
    if (codec_index == 12) {
        notify_state(State::Error, "error.codec_unimplemented");
        return;
    }
    constexpr AudioCodec codecs[]{AudioCodec::SSC, AudioCodec::AAC, AudioCodec::SBC, AudioCodec::LDAC,
                                  AudioCodec::SSC, AudioCodec::SbcXq, AudioCodec::Aptx, AudioCodec::AptxHd, AudioCodec::AptxLl};
    const auto requested_codec = codec_index == 13 ? AudioCodec::LhdcV5 : codec_index == 11 ? AudioCodec::AptxAdaptive
                                                                      : codec_index < 9     ? codecs[codec_index]
                                                                                            : AudioCodec::SSC;
    const bool direct_extra_codec = (codec_index >= 5 && codec_index <= 8) || codec_index == 11 || codec_index == 13;
    if (codec_index == 9) {
        p.sample_rate = 48000;
        p.ssc_48_mode = Ssc48Mode::HiFi;
    } else if (codec_index == 10) {
        p.sample_rate = 96000;
    } else if (codec_index == 11) {
        p.sample_rate = 48000;
    }

    EncoderQuality quality = EncoderQuality::High;
    int quality_index = ProfileManager::quality_to_index(p.quality);
    switch (quality_index) {
    case 1:
        quality = EncoderQuality::Standard;
        break;
    case 2:
        quality = EncoderQuality::Mobile;
        break;
    }

    /* Initialize BTstack */
    if (!btstack_ready_.load()) notify_state(State::Connecting, L("status.initializing_btstack"));
    if (!ensure_btstack_init()) {
        notify_state(State::Error, L("error.btstack_init"));
        return;
    }

    BtStackTransport *transport = transport_.get();
    const auto disconnect_peer = [&] {
        const auto cid = transport->signaling_cid_for(target_addr);
        return !cid || transport->disconnect(cid);
    };
    LOG_INFO("A2dpService: BTstack initialized successfully");

    if (stop_requested_.load()) {
        return;
    }

    /* HCI restores saved bonds using the active controller address. */
    notify_state(State::Connecting, L("status.connecting_device"));
    const bool authenticate_first = connection_session::authenticate_before_profile(p.device_name);
    const bool connected = transport->connect_a2dp(target_addr, authenticate_first, p.automatic_connection, p.adaptive_reprobe);
    if (!connected) {
        if (stop_requested_.load()) {
            return;
        }
        const auto code = transport->signaling_failure();
        const char *stage = transport->preflight_failure();
        const std::string_view phase = stage ? stage : "";
        const char *key = phase.find("ACL") != std::string_view::npos || phase.find("HCI Create Connection") != std::string_view::npos
                              ? "error.acl_connect"
                          : phase.find("authentication") != std::string_view::npos ? "error.link_security"
                          : code == 0x82                                           ? "error.sdp_sink"
                          : code == 0x63                                           ? "error.bond_missing"
                          : code == 0x66                                           ? "error.l2cap_connect"
                                                                                   : "error.signaling_unfinished";
        char fault[192];
        snprintf(fault, sizeof(fault), "%s status=0x%02X phase=%s", key, code, stage ? stage : "unknown");
        diagnostic::event(diagnostic::Severity::Warning, "service", __func__, fault);
        if (p.automatic_connection) {
            diagnostic::state(connection_generation(), static_cast<int>(State::Connecting), static_cast<int>(State::Idle), key, true);
            transport->log_audio_diagnostic("Auto-connect returned to standby: " + std::string(fault));
            notify_state(State::Idle, "status.waiting_saved_device");
        } else {
            notify_state(State::Error, key);
        }
        return;
    }

    LOG_INFO("A2dpService: device connected, negotiating codec");

    if (stop_requested_.load()) {
        disconnect_peer();
        return;
    }

    /* Select codec: honour the requested codec, else fall back to the
     * priority order SSC > AAC > SBC (shared policy, codec_policy.h). */
    auto raw_caps = transport->get_remote_caps();
    const bool empty_discovery = raw_caps.audio_sink_seps == 0;
    if (!stop_requested_.load() &&
        connection_session::retry_receiver_discovery(p.automatic_connection, transport->receiver_initiated(),
                                                     empty_discovery, raw_caps.discovery_incomplete, requested_codec == AudioCodec::SSC && !raw_caps.ssc)) {
        transport->log_audio_diagnostic("Incomplete receiver discovery; retrying local AVDTP signaling once");
        if (!disconnect_peer() || !transport->connect_a2dp(target_addr, authenticate_first, true, false, true)) {
            notify_state(State::Idle, "status.waiting_saved_device");
            return;
        }
        raw_caps = transport->get_remote_caps();
    }
    codec_policy::Caps caps{raw_caps.sbc, raw_caps.aac, raw_caps.ssc,
                            raw_caps.ssc_cap, raw_caps.ssc_uhq};
    const auto pnp = transport->request_headset_identity();
    if (auto name = transport->remote_name(p.device_address); !name.empty()) p.device_name = std::move(name);
    const auto identity = headset::identify(p.device_name, raw_caps.ssc, p.confirmed_sm_r190, pnp);
    const bool buds_profile = identity.r190_compatibility;
    uint8_t supported_modes = 0;
    if (transport->supports_ssc(44100)) supported_modes |= 1;
    if (!buds_profile) {
        if (transport->supports_ssc(48000, Ssc48Mode::Standard)) supported_modes |= 2;
        if (transport->supports_ssc(48000, Ssc48Mode::HiFi)) supported_modes |= 4;
        if (transport->supports_ssc(96000)) supported_modes |= 8;
    }
    uint8_t ldac_rates = 0;
    for (const auto &sep : raw_caps.ldac_seps) ldac_rates |= sep.frequencies & ldac::rates;
    caps.ldac = ldac_rates != 0;
    uint8_t extra_codecs = 0;
    if (transport->compatible_capture_rate(AudioCodec::SbcXq, 0)) extra_codecs |= 1;
    for (unsigned i = 0; i < 3; ++i)
        if (transport->compatible_capture_rate(aptx::codecs[i].kind, 0)) extra_codecs |= 2u << i;
    if (transport->compatible_capture_rate(AudioCodec::AptxAdaptive, 0)) extra_codecs |= 0x10;
    if (transport->compatible_capture_rate(AudioCodec::LhdcV5, 0)) extra_codecs |= 0x20;
    uint32_t rate_bits = 0;
    const auto record_rates = [&](int index, AudioCodec codec) {
        if (transport->compatible_capture_rate(codec, 44100)) rate_bits |= 1u << (2 * index);
        if (transport->compatible_capture_rate(codec, 48000)) rate_bits |= 2u << (2 * index);
    };
    record_rates(1, AudioCodec::AAC);
    record_rates(2, AudioCodec::SBC);
    record_rates(5, AudioCodec::SbcXq);
    for (unsigned i = 0; i < 3; ++i) record_rates(6 + i, aptx::codecs[i].kind);
    record_rates(11, AudioCodec::AptxAdaptive);
    record_rates(13, AudioCodec::LhdcV5);
    set_device_caps(raw_caps.sbc, raw_caps.aac, raw_caps.ssc,
                    (supported_modes & 8) != 0, raw_caps.ssc_cap, supported_modes, ldac_rates, extra_codecs,
                    rate_bits, raw_caps.adaptive_advertised, raw_caps.adaptive_busy, raw_caps.discovery_incomplete, raw_caps.lhdc_versions);
    nlohmann::json discovered{{"sbc", raw_caps.sbc}, {"aac", raw_caps.aac}, {"ssc", raw_caps.ssc}, {"ldac_rate_mask", ldac_rates}, {"extra_codec_mask", extra_codecs}, {"rate_mask", rate_bits}, {"ssc_capability", raw_caps.ssc_cap}, {"ssc_supported_modes", supported_modes}, {"adaptive_advertised", raw_caps.adaptive_advertised}, {"adaptive_busy", raw_caps.adaptive_busy}, {"adaptive_local_encoder", AdaptiveEncoder::available() || AdaptiveEncoder::r1_available()}, {"adaptive_local_source_type", 2}, {"lhdc_generation_mask", raw_caps.lhdc_versions}, {"discovery_incomplete", raw_caps.discovery_incomplete}};
    discovered["adaptive_endpoints"] = nlohmann::json::array();
    for (const auto &sep : raw_caps.adaptive_seps)
        discovered["adaptive_endpoints"].push_back({{"seid", sep.seid}, {"generation", sep.r1 ? "R1" : "R2"}, {"mode", sep.stereo}, {"capability_bytes", sep.length}});
    discovered["lhdc_v5_endpoints"] = nlohmann::json::array();
    for (const auto &sep : raw_caps.lhdc_v5_seps)
        discovered["lhdc_v5_endpoints"].push_back({{"seid", sep.seid}, {"rate_mask", sep.rates}, {"p7", sep.p7}});
    diagnostic::capability(p.device_address, discovered.dump());
    if (p.adaptive_reprobe) {
        transport->log_audio_diagnostic("Adaptive fresh probe: advertised=" + std::to_string(raw_caps.adaptive_advertised) +
                                        " free_Adaptive=" + std::to_string(raw_caps.adaptive_seps.size()) +
                                        " busy_Adaptive=" + std::to_string(raw_caps.adaptive_busy) +
                                        " incomplete=" + std::to_string(raw_caps.discovery_incomplete));
        if (!transport->compatible_capture_rate(AudioCodec::AptxAdaptive, 48000)) {
            notify_state(State::Error, raw_caps.adaptive_busy ? "error.adaptive_busy" : raw_caps.adaptive_advertised ? "error.adaptive_incompatible"
                                                                                    : raw_caps.discovery_incomplete  ? "error.adaptive_incomplete"
                                                                                                                     : "error.adaptive_unadvertised");
            disconnect_peer();
            return;
        }
    }
    if (p.codec != "auto") {
        const char *unavailable = nullptr;
        if (requested_codec == AudioCodec::AptxAdaptive && !transport->compatible_capture_rate(requested_codec, p.sample_rate))
            unavailable = raw_caps.adaptive_busy ? "error.adaptive_busy" : raw_caps.adaptive_advertised ? "error.adaptive_incompatible"
                                                                       : raw_caps.discovery_incomplete  ? "error.adaptive_incomplete"
                                                                                                        : "error.adaptive_unadvertised";
        if (requested_codec == AudioCodec::LhdcV5 && !transport->compatible_capture_rate(requested_codec, p.sample_rate))
            unavailable = raw_caps.lhdc_versions ? "error.lhdc_incompatible" : "error.lhdc_unadvertised";
        if (unavailable) {
            transport->log_audio_diagnostic(p.codec + ": " + unavailable + "; no SetConfiguration sent");
            notify_state(State::Error, unavailable);
            disconnect_peer();
            return;
        }
    }

    const auto configure = [&](AudioCodec codec, uint32_t rate, uint8_t channels, Ssc48Mode mode) {
        const auto cid = transport->signaling_cid_for(target_addr);
        if (!cid) return false;
        const auto receiver_initiated = transport->receiver_initiated();
        if (transport->configure_codec(codec, rate, channels, quality, mode)) return true;
        if (stop_requested_.load() || !connection_session::retry_outgoing_codec(receiver_initiated, transport->codec_result()))
            return false;

        // A peer-opened signaling channel may close or stall before the
        // configuration arrives. Retry the same audio format once.
        transport->log_audio_diagnostic("Retrying the same codec via local signaling: " +
                                        std::string(codec_name_for(codec)) + " " + std::to_string(rate) + " Hz");
        return transport->disconnect(cid) &&
               transport->connect_a2dp(target_addr, authenticate_first, p.automatic_connection, p.adaptive_reprobe, true) &&
               transport->configure_codec(codec, rate, channels, quality, mode);
    };

    AudioCodec selected_codec = requested_codec;
#ifndef AAC_ENCODER_AVAILABLE
    caps.aac = false;
#endif
    uint32_t auto_rate = 0;
    uint8_t automatic_channels = 2;
    const bool unsupported_ssc_rate = requested_codec == AudioCodec::SSC && p.sample_rate != 0 &&
                                      ((buds_profile && p.sample_rate != 44100) || !transport->supports_ssc(p.sample_rate, p.ssc_48_mode));
    const bool retry_ssc_rate = p.automatic_connection && caps.ssc && unsupported_ssc_rate;
    if (retry_ssc_rate)
        transport->log_audio_diagnostic("Saved SSC rate unavailable on automatic connect; using an advertised SSC rate for this session");
    const bool automatic_rate = p.codec == "auto" || retry_ssc_rate ||
                                (p.sample_rate == 0 && requested_codec == AudioCodec::SSC);
    if (automatic_rate) {
        struct Candidate {
            AudioCodec codec;
            uint32_t rate;
            Ssc48Mode mode;
        };
        std::vector<Candidate> candidates;
        if (buds_profile)
            transport->log_audio_diagnostic("SSC automatic: SM-R190 compatibility limits SSC to 44100 Hz");
        for (const auto mode : codec_policy::automatic_ssc_modes) {
            if ((!buds_profile || mode.rate == 44100) && transport->supports_ssc(mode.rate, mode.mode))
                candidates.push_back({AudioCodec::SSC, mode.rate, mode.mode});
        }
        if (p.codec == "auto" && caps.ldac) candidates.push_back({AudioCodec::LDAC, transport->compatible_capture_rate(AudioCodec::LDAC, 0), Ssc48Mode::Automatic});
        if (p.codec == "auto") {
            for (const auto codec : {AudioCodec::AptxAdaptive, AudioCodec::LhdcV5, AudioCodec::AptxHd, AudioCodec::AptxLl, AudioCodec::Aptx, AudioCodec::SbcXq})
                if (const auto rate = transport->compatible_capture_rate(codec, 0))
                    candidates.push_back({codec, rate, Ssc48Mode::Automatic});
        }
        for (const auto codec : {AudioCodec::AAC, AudioCodec::SBC}) {
            if (p.codec != "auto" || (codec == AudioCodec::AAC ? !caps.aac : !caps.sbc)) continue;
            const auto preferred = transport->compatible_capture_rate(codec, 48000);
            const auto alternate = transport->compatible_capture_rate(codec, 44100);
            if (preferred) candidates.push_back({codec, preferred, Ssc48Mode::Automatic});
            if (alternate && alternate != preferred) candidates.push_back({codec, alternate, Ssc48Mode::Automatic});
        }

        bool reconnect_before_attempt = false;
        for (const auto &candidate : candidates) {
            if (!candidate.rate || stop_requested_.load()) continue;
            for (const auto channels : {uint8_t{2}, uint8_t{1}}) {
                if (channels == 1 && (candidate.codec == AudioCodec::SSC || candidate.codec == AudioCodec::LDAC ||
                                      aptx::supported(candidate.codec) || candidate.codec == AudioCodec::SbcXq || candidate.codec == AudioCodec::AptxAdaptive || candidate.codec == AudioCodec::LhdcV5)) break;
                if (stop_requested_.load()) break;
                if (reconnect_before_attempt && !transport->connect_a2dp(target_addr, authenticate_first)) break;
                reconnect_before_attempt = true;
                const auto description = std::string(codec_name_for(candidate.codec)) + " " +
                                         std::to_string(candidate.rate) + " Hz channels=" + std::to_string(channels) +
                                         " mode=" + std::to_string(static_cast<int>(candidate.mode));
                if (configure(candidate.codec, candidate.rate, channels, candidate.mode)) {
                    selected_codec = candidate.codec;
                    auto_rate = candidate.rate;
                    automatic_channels = channels;
                    transport->log_audio_diagnostic("Automatic mode accepted: " + description);
                    break;
                }
                transport->log_audio_diagnostic("Automatic mode rejected or unavailable; trying next candidate: " + description);
                if (!disconnect_peer()) break;
            }
            if (auto_rate) break;
        }
    }
    const bool invalid_manual = !automatic_rate && unsupported_ssc_rate;
    if (invalid_manual)
        transport->log_audio_diagnostic("Manual SSC mode unavailable for this headset; select automatic or an advertised compatible mode");
    if ((automatic_rate && !auto_rate) || invalid_manual ||
        (requested_codec == AudioCodec::LDAC && !caps.ldac) ||
        (!automatic_rate && !direct_extra_codec && !codec_policy::codec_present(requested_codec, caps))) {
        transport->log_audio_diagnostic("Codec unavailable: requested=" + p.codec + " rate=" + std::to_string(p.sample_rate));
        notify_state(stop_requested_.load() ? State::Idle : State::Error,
                     L(stop_requested_.load() ? "status.ready" : (raw_caps.discovery_incomplete || !raw_caps.audio_sink_seps) ? "error.capability_incomplete"
                                                                                                                              : "error.no_compatible_codec"));
        disconnect_peer();
        return;
    }

    g_ctx.active_codec = selected_codec;
    capture_ssc_probe = p.capture_ssc_probe && selected_codec == AudioCodec::SSC;
    LOG_INFO("A2dpService: codec selected: %s (caps: aac=%d sbc=%d ssc=%d)",
             codec_name_for(selected_codec), caps.aac, caps.sbc, caps.ssc);

    /* Initialize audio capture */
    notify_state(State::Connecting, L("status.initializing_audio"));
    WasapiCapture wasapi_capture;

    int capture_mode_index = ProfileManager::capture_mode_to_index(p.capture_mode);
    CaptureMode cmode = static_cast<CaptureMode>(capture_mode_index);

    const bool is_ssc = selected_codec == AudioCodec::SSC;
    const uint32_t preferred_sr = auto_rate ? (is_ssc && auto_rate == 96000 ? 48000 : auto_rate)
                                  : is_ssc
                                      ? codec_policy::ssc_capture_rate(caps.ssc_cap, p.sample_rate)
                                      : transport->compatible_capture_rate(selected_codec, p.sample_rate);
    if (!preferred_sr) {
        LOG_WARN("Requested capture rate %u Hz has no matching device capability", p.sample_rate);
        notify_state(State::Error, L("error.codec_configure"));
        disconnect_peer();
        return;
    }

    switch (cmode) {
    case CaptureMode::SystemLoopback:
        if (!wasapi_capture.init(preferred_sr, nullptr, true)) {
            notify_state(State::Error, L("error.wasapi_init"));
            disconnect_peer();
            return;
        }
        break;

    case CaptureMode::VirtualDevice: {
        std::wstring dev_id;
        if (!p.audio_device_id.empty()) {
            int wlen = MultiByteToWideChar(CP_UTF8, 0, p.audio_device_id.c_str(),
                                           (int)p.audio_device_id.size(), nullptr, 0);
            if (wlen > 0) {
                dev_id.resize(wlen);
                MultiByteToWideChar(CP_UTF8, 0, p.audio_device_id.c_str(),
                                    (int)p.audio_device_id.size(), &dev_id[0], wlen);
            }
        }
        if (dev_id.empty()) {
            notify_state(State::Error, L("error.no_virtual_device_selected"));
            disconnect_peer();
            return;
        }
        if (p.auto_switch_device) {
            original_default_device_ = AudioDeviceEnumerator::get_default_device_id();
            if (!AudioDeviceEnumerator::set_default_device(dev_id)) {
                fprintf(stderr, "warning: failed to switch default device\n");
            }
        }
        if (!wasapi_capture.init(preferred_sr, dev_id.c_str(), true)) {
            notify_state(State::Error, L("error.virtual_capture_init"));
            if (p.auto_switch_device && !original_default_device_.empty()) {
                AudioDeviceEnumerator::set_default_device(original_default_device_);
                original_default_device_.clear();
            }
            disconnect_peer();
            return;
        }
        break;
    }
    }

    uint32_t sr = wasapi_capture.get_sample_rate();
    uint32_t ch = wasapi_capture.get_channels();
    uint32_t use_ch = (selected_codec == AudioCodec::LDAC || selected_codec == AudioCodec::AptxAdaptive || selected_codec == AudioCodec::LhdcV5 || aptx::supported(selected_codec) || selected_codec == AudioCodec::SbcXq) ? 2 : auto_rate ? automatic_channels
                                                                                                                                                                                                                                           : std::min(ch, 2u);
    g_ctx.active_channels = use_ch;
    LOG_INFO("A2dpService: WASAPI capture init OK (sr=%u ch=%u use_ch=%u)", sr, ch, use_ch);

    /* Determine encode sample rate: for SSC UHQ, encode at 96 kHz even if
     * WASAPI only captures at 48 kHz.  The encode thread will apply 2x SRC.
     * A device without the UHQ2 (0x02) capability bit cannot decode 96 kHz
     * (silence), so fall back to 48 kHz (shared policy, codec_policy.h). */
    if (sr != preferred_sr) {
        transport->log_audio_diagnostic("WASAPI capture rate differs from the required rate: " +
                                        std::to_string(sr) + " / " + std::to_string(preferred_sr));
        notify_state(State::Error, L("error.codec_configure"));
        disconnect_peer();
        return;
    }
    uint32_t encode_sr = auto_rate ? auto_rate : sr;
    if (selected_codec == AudioCodec::SSC && sr == 48000 &&
        (p.sample_rate == 88200 || p.sample_rate == 96000)) {
        bool uhq_fell_back = false;
        encode_sr = codec_policy::resolve_encode_sr(
            selected_codec, sr, 96000, caps, &uhq_fell_back);
        if (uhq_fell_back) {
            /* Device does not advertise the SSC UHQ (0x02) bit — it cannot
             * decode 96 kHz, so sending it yields silence. Fall back to 48 kHz. */
            char msg[192];
            char caphex[8];
            snprintf(caphex, sizeof(caphex), "%02X", raw_caps.ssc_cap);
            snprintf(msg, sizeof(msg), L("status.ssc_uhq_fallback"), caphex);
            notify_state(State::Connecting, msg);
            LOG_INFO("A2dpService: SSC UHQ unsupported (remote cap=0x%02X) — falling back to 48 kHz",
                     raw_caps.ssc_cap);
        } else {
            LOG_INFO("A2dpService: SSC UHQ encode_sr=%u (WASAPI capture %u Hz, 2x SRC)",
                     encode_sr, sr);
        }
    }
    g_ctx.encode_sample_rate = encode_sr;

    /* Configure codec — use encode_sr so the remote side negotiates UHQ caps */
    if (!auto_rate && !configure(selected_codec, encode_sr, static_cast<uint8_t>(use_ch), p.ssc_48_mode)) {
        using connection_session::CodecResult;
        const auto result = transport->codec_result();
        const char *error = result == CodecResult::Released ? "error.avdtp_released" : result == CodecResult::TimedOut ? "error.avdtp_timeout"
                                                                                   : result == CodecResult::Rejected   ? "error.avdtp_rejected"
                                                                                                                       : "error.codec_configure";
        transport->log_audio_diagnostic("Manual AVDTP configuration failed: codec=" + p.codec +
                                        " rate=" + std::to_string(encode_sr) + " outcome=" + error);
        notify_state(State::Error, L(error));
        disconnect_peer();
        return;
    }

    if (identity.control) transport->select_headset_control(identity.control,
                                                            identity.control == airpods::open && airpods::candidate(p.device_name));

    /* Create encoder */
    std::unique_ptr<AudioEncoder> encoder;
    uint16_t media_mtu = transport->get_media_mtu();
    if (media_mtu == 0 && selected_codec != AudioCodec::SSC && selected_codec != AudioCodec::LDAC && !direct_extra_codec) media_mtu = 679;

    switch (selected_codec) {
    case AudioCodec::Aptx:
    case AudioCodec::AptxHd:
    case AudioCodec::AptxLl:
        encoder = std::make_unique<AptxEncoder>(selected_codec);
        break;
    case AudioCodec::AptxAdaptive:
        encoder = std::make_unique<AdaptiveEncoder>(transport->adaptive_r1());
        break;
    case AudioCodec::LhdcV5:
        encoder = std::make_unique<LhdcEncoder>(transport->lhdc_pcm_config());
        break;
    case AudioCodec::LDAC:
        encoder = std::make_unique<LdacEncoder>(p.bit_depth == 24);
        break;
    case AudioCodec::SbcXq:
    case AudioCodec::SBC: {
        auto sbc = std::make_unique<SbcEncoder>();
        sbc->set_negotiated(transport->negotiated_sbc_bitpool(), transport->negotiated_sbc_mode());
        encoder = std::move(sbc);
    } break;
#ifdef AAC_ENCODER_AVAILABLE
    case AudioCodec::AAC: {
        auto aac = std::make_unique<AacEncoder>();
        aac->set_negotiated(transport->negotiated_aac_bitrate(), transport->negotiated_aac_mpeg2());
        encoder = std::move(aac);
    } break;
#else
    case AudioCodec::AAC:
        notify_state(State::Error, L("error.aac_unavailable"));
        disconnect_peer();
        return;
#endif
    case AudioCodec::SSC: {
        auto ssc = std::make_unique<SscEncoder>();
        ssc->set_native_daemon(p.ssc_native);
        ssc->set_experimental_native(p.ssc_experimental_native);
        ssc->set_bitrate_policy(p.ssc_bitrate_mode, p.ssc_experimental_bitrate && !buds_profile);
        ssc->set_legacy_mode(codec_policy::ssc_legacy_mode(transport->ssc_config()));
        ssc->set_peer_bitrate_limited(encode_sr != 96000 && !(transport->ssc_config() & codec_policy::SSC_LIMITED));
        encoder = std::move(ssc);
        break;
    }
    }

    /* Explicit bitrate override (0 = auto from quality) */
    if (p.bitrate_kbps > 0) {
        if (selected_codec == AudioCodec::SSC) {
            static_cast<SscEncoder *>(encoder.get())->set_bitrate_override(p.bitrate_kbps);
        }
        LOG_INFO("A2dpService: bitrate override requested: %u kbps (codec=%s)",
                 p.bitrate_kbps, codec_name_for(selected_codec));
    }

    /* Per-codec PCM sample-width mapping (fixed per codec):
     *   SSC     : int32 fixed (daemon wire protocol, AGENTS.md landmine #3)
     *   SBC/AAC : int16 fixed */
    int bit_depth_index = ProfileManager::bit_depth_to_index(p.bit_depth);
    uint32_t sample_bytes = (selected_codec == AudioCodec::SSC || selected_codec == AudioCodec::AptxHd || selected_codec == AudioCodec::AptxAdaptive || (selected_codec == AudioCodec::LDAC && p.bit_depth == 24) ||
                             (selected_codec == AudioCodec::LhdcV5 && (transport->lhdc_pcm_config() & 2)))
                                ? 4
                                : 2;
    LOG_INFO("A2dpService: encoder config: bit_depth_index=%d codec=%s sample_bytes=%u mtu=%u",
             bit_depth_index, codec_name_for(selected_codec), sample_bytes, media_mtu);

    const auto initial_quality = selected_codec == AudioCodec::LDAC && p.quality == "auto"
                                     ? EncoderQuality::Standard
                                     : quality;
    transport->log_audio_diagnostic("Encoder initialization: codec=" + std::string(encoder->codec_name()) +
                                    " rate=" + std::to_string(encode_sr) + " mtu=" + std::to_string(media_mtu));
    if (!encoder->init(media_mtu, initial_quality, encode_sr, use_ch)) {
        if (selected_codec == AudioCodec::LDAC)
            transport->log_audio_diagnostic("LDAC initialization failed: requires stereo and a media L2CAP MTU of at least 679 bytes");
        if (selected_codec == AudioCodec::SSC) {
            std::lock_guard<std::mutex> lock(ssc_error_mutex_);
            ssc_error_ = static_cast<SscEncoder *>(encoder.get())->last_error();
        }
        if (!original_default_device_.empty()) {
            AudioDeviceEnumerator::set_default_device(original_default_device_);
            original_default_device_.clear();
        }
        notify_state(State::Error, L("error.encoder_init"));
        disconnect_peer();
        return;
    }

    g_ctx.bytes_per_sample = selected_codec == AudioCodec::AAC ? 4 : static_cast<int>(sample_bytes);
    g_pcm_int32_scale = (selected_codec == AudioCodec::SSC) ? 536870912.0 : 2147483647.0;

    LOG_INFO("A2dpService: encoder initialized, bitrate=%u kbps",
             encoder->get_bitrate_kbps());

    /* Start stream */
    transport->set_playout_buffer(std::clamp<uint32_t>(p.audio_buffer_ms, 10, 150));
    transport->log_audio_diagnostic("Encoder ready: codec=" + std::string(encoder->codec_name()) +
                                    " target_kbps=" + std::to_string(encoder->get_bitrate_kbps()));
    bool started = transport->start_stream();
    if (!started && selected_codec == AudioCodec::SSC && static_cast<SscEncoder *>(encoder.get())->using_experimental_bitrate() &&
        !stop_requested_.load()) {
        auto *ssc = static_cast<SscEncoder *>(encoder.get());
        transport->log_audio_diagnostic("Experimental SSC start failed; retry once using compatibility bitrate");
        ssc->shutdown();
        ssc->use_safe_bitrate();
        started = transport->reconnect(false) && ssc->init(transport->get_media_mtu(), quality, encode_sr, use_ch) &&
                  transport->start_stream();
    }
    if (!started) {
        notify_state(State::Error, L("error.stream_start"));
        disconnect_peer();
        return;
    }

    const char *negotiated_codec_name = selected_codec == AudioCodec::SSC
                                            ? (encode_sr == 96000 ? "SSC UHQ" : ((transport->ssc_config() & codec_policy::SSC_HIFI) && encode_sr == 48000) ? "SSC HiFi"
                                                                                                                                                           : "SSC")
                                            : codec_name_for(selected_codec);
    transport->log_audio_diagnostic("Audio format: requested=" + std::to_string(p.sample_rate) +
                                    " mix=" + std::to_string(wasapi_capture.get_mix_sample_rate()) +
                                    " capture=" + std::to_string(sr) + " encoder=" + std::to_string(encode_sr) +
                                    " AVDTP=" + std::to_string(transport->negotiated_rate()) +
                                    " PCM container=" + std::to_string(sample_bytes * 8) +
                                    " requested bits=" + std::to_string(p.bit_depth));
    const StreamInfo stream_info{negotiated_codec_name,
                                 encoder->get_bitrate_kbps(), encode_sr, use_ch,
                                 wasapi_capture.get_sample_rate(),
                                 wasapi_capture.get_channels(),
                                 wasapi_capture.get_bits_per_sample(),
                                 p.sample_rate,
                                 wasapi_capture.get_mix_sample_rate(),
                                 transport->negotiated_rate(),
                                 wasapi_capture.get_mix_container_bits(),
                                 wasapi_capture.get_mix_valid_bits(),
                                 wasapi_capture.mix_is_integer_pcm(),
                                 encoder->get_pcm_frames_per_encode(),
                                 transport->playout_buffer(), (selected_codec == AudioCodec::LDAC || selected_codec == AudioCodec::AptxHd || selected_codec == AudioCodec::AptxAdaptive || selected_codec == AudioCodec::LhdcV5) && sample_bytes == 4 ? 24u : sample_bytes * 8,
                                 sample_bytes * 8, static_cast<uint32_t>(g_ctx.bytes_per_sample * 8)};

    /* Save device for future use */
    // A profile name is a display hint. Only the address-bound radio reply may
    // replace an existing registration; an empty value preserves its name.
    save_device(p.device_address.c_str(), transport->remote_name(p.device_address));

    /* Start audio pipeline */
    g_ctx.timestamp = 0;
    g_ctx.pcm_residual.clear();
    g_ctx.encoder.store(encoder.get());
    g_ctx.transport.store(transport);
    g_ctx.running.store(true);

    /* Initialize ring buffer and encode thread */
    g_ctx.ring.channels = ch;
    g_ctx.ring.sample_rate = sr;
    g_ctx.ring.bits_per_sample = wasapi_capture.get_bits_per_sample();
    uint32_t fifo_bytes = 4096;
    const uint64_t target_bytes = uint64_t(sr) * ch * (g_ctx.ring.bits_per_sample / 8) *
                                  std::max<uint32_t>(80, 3 * std::clamp<uint32_t>(p.audio_buffer_ms, 10, 150)) / 1000;
    while (fifo_bytes < target_bytes) fifo_bytes *= 2;
    diag_capture_bytes.store(0);
    ring_overflow_count.store(0);
    g_ctx.stats_total_sends.store(0);
    g_ctx.stats_send_fails.store(0);
    g_ctx.stats_encoder_errors.store(0);
    g_ctx.stats_encode_calls.store(0);
    g_ctx.ring.init(fifo_bytes);
    HANDLE encode_thread = CreateThread(nullptr, 0, encode_thread_func, nullptr, 0, nullptr);
    if (!encode_thread) {
        notify_state(State::Error, L("error.encode_thread"));
        g_ctx.running.store(false);
        g_ctx.encoder.store(nullptr);
        g_ctx.transport.store(nullptr);
        g_ctx.ring.destroy();
        disconnect_peer();
        if (!original_default_device_.empty()) {
            AudioDeviceEnumerator::set_default_device(original_default_device_);
            original_default_device_.clear();
        }
        return;
    }

    LOG_INFO("A2dpService: A2DP stream started, starting audio capture");
    const bool protected_output = cmode != CaptureMode::SystemLoopback ||
                                  speaker_mute_.start_loopback(wasapi_capture.endpoint_id());
    if (!protected_output) transport->log_audio_diagnostic("Speaker mute failed; loopback stream was not started");
    bool capture_started = protected_output && wasapi_capture.start(service_audio_callback);
    if (!capture_started) {
        notify_state(State::Error, protected_output ? L("error.audio_capture_start") : L("error.speaker_mute"));
        g_ctx.running.store(false);
        SetEvent(g_ctx.ring.data_event);
        WaitForSingleObject(encode_thread, INFINITE);
        CloseHandle(encode_thread);
        g_ctx.encoder.store(nullptr);
        g_ctx.transport.store(nullptr);
        g_ctx.ring.destroy();
        disconnect_peer();
        if (!original_default_device_.empty()) {
            AudioDeviceEnumerator::set_default_device(original_default_device_);
            original_default_device_.clear();
        }
        return;
    }

    bool first_media_confirmed = false;
    bool startup_retried = false;
    auto capture_started_at = GetTickCount64();
    bool credit_stall_retried = false;
    bool first_pcm = false;
    bool wait_for_saved_device = false;
    notify_state(State::Connecting, "status.waiting_audio");
    transport->log_audio_diagnostic("Capture started: tick=" + std::to_string(capture_started_at));

    /* Main loop: keep streaming, auto-reconnect on disconnect */
    uint64_t last_discontinuities = 0;
    int last_endpoint_volume = wasapi_capture.endpoint_volume_permille();
    try {
        while (!stop_requested_.load()) {
            Sleep(200);
            const int endpoint_volume = wasapi_capture.endpoint_volume_permille();
            if (endpoint_volume >= 0 && endpoint_volume != last_endpoint_volume) {
                if (last_endpoint_volume >= 0) {
                    transport->log_audio_diagnostic("Windows endpoint volume: previous_permille=" +
                                                    std::to_string(last_endpoint_volume) + " current_permille=" + std::to_string(endpoint_volume));
                    windows_volume_changes.fetch_add(1, std::memory_order_relaxed);
                }
                last_endpoint_volume = endpoint_volume;
            }
            const auto discontinuities = wasapi_capture.discontinuities();
            if (discontinuities != last_discontinuities) {
                transport->log_audio_diagnostic("WASAPI discontinuities: " + std::to_string(discontinuities));
                last_discontinuities = discontinuities;
            }

            if (!g_ctx.running.load() && !stop_requested_.load()) {
                notify_state(State::Error, L("error.encode_thread"));
                break;
            }

            if (!first_pcm && diag_capture_bytes.load()) {
                first_pcm = true;
                const auto tick = GetTickCount64();
                transport->log_audio_diagnostic("First PCM observed: tick=" + std::to_string(tick) +
                                                " elapsed=" + std::to_string(tick - capture_started_at) + " ms");
            }
            if (!first_media_confirmed && transport->first_media_sent()) {
                first_media_confirmed = true;
                notify_state(State::Streaming, L(startup_retried ? "status.reconnected" : "status.connected"));
                notify_stream_info(stream_info);
            }
            const bool startup_stalled = !first_media_confirmed && g_ctx.stats_encode_calls.load() >= 12 &&
                                         GetTickCount64() - capture_started_at >= 3500;
            if (startup_stalled && startup_retried) {
                transport->log_audio_diagnostic("No media accepted after one startup recovery");
                notify_state(State::Error, L("error.stream_start"));
                break;
            }
            if (startup_stalled) {
                startup_retried = true;
                transport->log_audio_diagnostic("Encoded PCM but no first media accepted; rebuilding session once");
            }
            const auto stalled_acl = transport->take_credit_stall();
            const bool credit_stalled = stalled_acl != 0xffff;
            if (credit_stalled && credit_stall_retried) {
                notify_state(State::Error, "error.acl_credit_stall");
                break;
            }
            credit_stall_retried |= credit_stalled;
            const bool link_lost = transport->check_disconnected();
            if (link_lost) {
                const auto reason = transport->disconnect_reason();
                if (auto_connect_mode_.load() != auto_connect::Mode::Last || connection_session::wait_after_disconnect(reason)) {
                    transport->log_audio_diagnostic("Peer disconnected: skipping fast reconnect, reason=" + std::to_string(reason));
                    wait_for_saved_device = true;
                    break;
                }
            }
            const bool downgrade = selected_codec == AudioCodec::SSC &&
                                   static_cast<SscEncoder *>(encoder.get())->using_experimental_bitrate() &&
                                   (link_lost || transport->link_send_errors() >= 3 || g_ctx.stats_send_fails.load(std::memory_order_relaxed) >= 3 ||
                                    g_ctx.stats_encoder_errors.load(std::memory_order_relaxed) >= 3);
            if (downgrade) {
                transport->log_audio_diagnostic("Experimental SSC failed transport checks; reconnect once at compatibility bitrate");
                static_cast<SscEncoder *>(encoder.get())->use_safe_bitrate();
            }
            if (link_lost || downgrade || startup_stalled || credit_stalled) {
                LOG_WARN("A2dpService: connection lost, attempting reconnect");
                connection_generation_.fetch_add(1);
                diagnostic::session(connection_generation(), p.device_address, p.device_name, "reconnect");
                notify_state(State::Reconnecting, credit_stalled ? "status.acl_credit_recovery" : L("status.connection_lost"));

                wasapi_capture.stop();
                g_ctx.running.store(false);
                SetEvent(g_ctx.ring.data_event);
                WaitForSingleObject(encode_thread, INFINITE);
                CloseHandle(encode_thread);
                encode_thread = nullptr;
                g_ctx.transport.store(nullptr);
                g_ctx.encoder.store(nullptr);
                encoder->shutdown();

                if (credit_stalled && !transport->retire_media_acl(stalled_acl, target_addr)) {
                    notify_state(State::Error, "error.acl_credit_stall");
                    break;
                }
                bool reconnected = false;
                const int max_attempts = downgrade || startup_stalled || credit_stalled ? 1 : 2;
                for (int attempt = 1; attempt <= max_attempts && !stop_requested_.load(); attempt++) {
                    char msg[64];
                    snprintf(msg, sizeof(msg), L("status.reconnect_attempt"), attempt, max_attempts);
                    notify_state(State::Reconnecting, msg);
                    const int delay_ms = attempt == 1 ? 300 : 3000;
                    for (int elapsed = 0; elapsed < delay_ms && !stop_requested_.load(); elapsed += 100) Sleep(100);
                    transport->log_audio_diagnostic("Reconnect attempt " + std::to_string(attempt) + "/" + std::to_string(max_attempts));

                    if (stop_requested_.load()) break;

                    if (transport->reconnect(false)) {
                        LOG_INFO("A2dpService: reconnected on attempt %d", attempt);
                        reconnected = true;
                        break;
                    }
                    LOG_WARN("A2dpService: reconnect attempt %d failed", attempt);
                }

                if (!reconnected) {
                    if (link_lost)
                        wait_for_saved_device = true;
                    else
                        notify_state(State::Error, L("error.reconnect_failed"));
                    break;
                }

                if (identity.control) transport->select_headset_control(identity.control,
                                                                        identity.control == airpods::open && airpods::candidate(p.device_name));
                if (selected_codec == AudioCodec::SBC || selected_codec == AudioCodec::SbcXq)
                    static_cast<SbcEncoder *>(encoder.get())->set_negotiated(transport->negotiated_sbc_bitpool(), transport->negotiated_sbc_mode());
#ifdef AAC_ENCODER_AVAILABLE
                if (selected_codec == AudioCodec::AAC)
                    static_cast<AacEncoder *>(encoder.get())->set_negotiated(transport->negotiated_aac_bitrate(), transport->negotiated_aac_mpeg2());
#endif
                if (selected_codec == AudioCodec::SSC) {
                    auto *ssc = static_cast<SscEncoder *>(encoder.get());
                    ssc->set_legacy_mode(codec_policy::ssc_legacy_mode(transport->ssc_config()));
                    ssc->set_peer_bitrate_limited(encode_sr != 96000 && !(transport->ssc_config() & codec_policy::SSC_LIMITED));
                }
                if (!encoder->init(transport->get_media_mtu(), initial_quality, encode_sr, use_ch)) {
                    notify_state(State::Error, L("error.encoder_init"));
                    break;
                }
                if (!wasapi_capture.reset() || !transport->start_stream()) {
                    notify_state(State::Error, L("error.stream_start"));
                    break;
                }
                transport->log_audio_diagnostic("Reconnect: fresh encoder, empty PCM queue and RTP reset");
                g_ctx.stats_total_sends.store(0);
                g_ctx.stats_send_fails.store(0);
                g_ctx.stats_encoder_errors.store(0);
                g_ctx.stats_encode_calls.store(0);
                ring_overflow_count.store(0);
                diag_capture_bytes.store(0);
                g_ctx.timestamp = 0;
                g_ctx.pcm_residual.clear();
                /* Flush stale data from ring buffer */
                g_ctx.ring.tail.store(g_ctx.ring.head.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
                g_ctx.encoder.store(encoder.get());
                g_ctx.transport.store(transport);
                g_ctx.running.store(true);
                encode_thread = CreateThread(nullptr, 0, encode_thread_func, nullptr, 0, nullptr);
                if (!encode_thread) {
                    notify_state(State::Error, L("error.encode_thread"));
                    break;
                }
                if (!wasapi_capture.start(service_audio_callback)) {
                    notify_state(State::Error, L("error.wasapi_init"));
                    break;
                }
                first_media_confirmed = false;
                capture_started_at = GetTickCount64();
                first_pcm = false;
            }
        }
    } catch (...) {
        LOG_ERROR("A2dpService: exception in streaming loop");
    }

    /* Cleanup — order matters:
     * 1. Stop WASAPI (producer)
     * 2. Signal encode thread to exit, wait for it
     * 3. Release transport/encoder
     * 4. Destroy ring buffer */
    LOG_INFO("A2dpService: streaming stopped, cleaning up");
    wasapi_capture.stop();
    g_ctx.running.store(false);
    if (g_ctx.ring.data_event) SetEvent(g_ctx.ring.data_event);
    if (encode_thread) {
        WaitForSingleObject(encode_thread, INFINITE);
        CloseHandle(encode_thread);
    }
    g_ctx.encoder.store(nullptr);
    g_ctx.transport.store(nullptr);
    g_ctx.ring.destroy();

    transport->stop_stream();
    disconnect_peer();

    if (!original_default_device_.empty()) {
        AudioDeviceEnumerator::set_default_device(original_default_device_);
        original_default_device_.clear();
    }

    encoder->shutdown();
    if (wait_for_saved_device && !stop_requested_.load())
        notify_state(State::Idle, "status.waiting_saved_device");
}

std::string A2dpService::connected_device_name(const std::string &address) {
    std::lock_guard<std::mutex> guard(transport_mutex_);
    return transport_ ? transport_->remote_name(address) : std::string{};
}

unsigned A2dpService::headset_control() {
    std::lock_guard<std::mutex> guard(transport_mutex_);
    return transport_ ? transport_->headset_control() : 0;
}

void A2dpService::set_headset_status_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(cb_mutex_);
    headset_status_cb_ = std::move(cb);
}

bool A2dpService::can_step_device_volume(bool up) {
    std::lock_guard<std::mutex> guard(transport_mutex_);
    return transport_ && transport_->can_step_volume(up);
}

bool A2dpService::step_device_volume(bool up) {
    std::lock_guard<std::mutex> guard(transport_mutex_);
    return transport_ && transport_->step_volume(up);
}

void A2dpService::log_device_control_ui(uint64_t ready_tick, uint64_t report_tick) {
    std::lock_guard<std::mutex> guard(transport_mutex_);
    if (transport_) transport_->log_aap_ui(ready_tick, report_tick);
}

buds::Status A2dpService::buds_status() {
    std::lock_guard<std::mutex> guard(transport_mutex_);
    return transport_ ? transport_->buds_status() : buds::Status{};
}

void A2dpService::request_buds(unsigned command) {
    std::lock_guard<std::mutex> guard(transport_mutex_);
    if (transport_) transport_->request_buds(command);
}
