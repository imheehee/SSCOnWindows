/*
 * A2DP Service - Backend streaming logic (framework-agnostic)
 *
 * Extracted from gui_app.cpp to decouple backend from GUI framework.
 * Handles BTstack init, device scanning, codec negotiation,
 * audio capture (WASAPI), encoding, and Bluetooth streaming.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef A2DP_SERVICE_H
#define A2DP_SERVICE_H

#include "pcm_equalizer.h"
#include "buds_protocol.h"
#include "audio_encoder.h"
#include "audio_device_enum.h"
#include "auto_connect.h"
#include "bt_device.h"
#include "profile_manager.h"
#include "speaker_mute.h"
#include <cstdint>
#include <string>
#include <vector>
#include <optional>
#include <atomic>
#include <mutex>
#include <thread>
#include <memory>
#include <functional>

class BtStackTransport;
class WasapiCapture;
class AudioEncoder;

class A760Firmware;

class A2dpService {
public:
    A2dpService();
    ~A2dpService();

    /* Streaming state */
    enum class State {
        Idle,
        Connecting,
        Streaming,
        Reconnecting,
        Error
    };

    /* Scanned device entry */
    struct DeviceEntry {
        uint8_t address[6];
        std::string name;
        std::string addr_str; /* "XX:XX:XX:XX:XX:XX" */
        bool audio_device;
        bool saved;
    };

    /* Stream info for display */
    struct StreamInfo {
        std::string codec;
        uint32_t bitrate_kbps;
        uint32_t sample_rate;
        uint32_t channels;
        uint32_t source_sample_rate = 0;
        uint32_t source_channels = 0;
        uint32_t source_bit_depth = 0;
        uint32_t requested_rate = 0;
        uint32_t mix_rate = 0;
        uint32_t negotiated_rate = 0;
        uint32_t mix_container_bits = 0;
        uint32_t mix_valid_bits = 0;
        bool mix_integer_pcm = false;
        uint32_t encoder_frame_samples = 0;
        uint32_t applied_playout_ms = 0;
        uint32_t pcm_input_bits = 0;
        uint32_t pcm_container_bits = 0;
        uint32_t dsp_pcm_bits = 0;
    };

    /* Live stream statistics from completed 250 ms buckets. */
    struct StreamStats {
        uint64_t bucket_index = 0;
        uint32_t bucket_samples = 0;
        double bucket_mean_ms = 0;
        double bucket_peak_ms = 0;
        double encode_mean_ms = 0;
        double encode_max_ms = 0;
        double encode_p95_ms = 0;
        double encode_p99_ms = 0;
        double frame_budget_ms = 0;
        uint64_t deadline_exceeded = 0;
        uint64_t playout_stalls = 0;
        double pcm_buffer_ms = 0;
        double latency_ms = 0.0; /* encode round-trip (EWMA) */
        double error_rate = 0.0; /* send failures / total sends (0..1) */
        double loss_rate = 0.0;  /* ring overflow drops / captured (0..1) */
        double rtp_kbps = 0.0;
        double payload_kbps = 0.0;
        double produced_kbps = 0.0, lost_media_ms = 0.0;
        int32_t acl_free = -1;
        bool uses_rtp = true;
        uint64_t sent_packets = 0;
        uint64_t credit_retries = 0, acl_completed = 0;
        uint64_t recent_queue_drops = 0, recent_stalls = 0;
        uint64_t recent_send_errors = 0, recent_acl_waits = 0, recent_credit_retries = 0;
        uint32_t queue_ms = 0, peak_queue_depth = 0;
        uint32_t bitrate_kbps = 0; /* current effective bitrate */
        uint32_t applied_buffer_ms = 0;
        int applied_ldac_request = -1;
        uint64_t acl_credit_waits = 0;
        uint32_t queue_depth = 0; /* transport queue depth */
        uint64_t total_sends = 0;
        uint64_t send_fails = 0;
        uint64_t queue_rejections = 0;
        uint64_t encoder_errors = 0;
        uint64_t pcm_gaps = 0;
        uint64_t captured_frames = 0;
        uint64_t dropped_frames = 0;
        uint64_t encode_calls = 0;
    };

    /* ---- Device capabilities actually advertised by the headset ----
     *
     * Populated from BtStackTransport::get_remote_caps() once the A2DP
     * discovery has completed, i.e. only after a device is connected. The
     * `known` flag exists so the UI can say "not known yet" instead of
     * rendering an all-false capability list that reads like "this headset
     * supports nothing" (docs/dev/PLAN_UX_DESIGN.md Faz 2: never show
     * fabricated or stale data as if it were current).
     *
     * No battery / RSSI field is exposed on purpose: this project never
     * receives those over SSP or AVRCP, so there is nothing real to show.
     */
    struct DeviceCaps {
        bool known = false;
        bool sbc = false;
        bool aac = false;
        bool ssc = false;
        uint8_t ldac_rates = 0;
        uint8_t extra_codecs = 0;
        uint8_t lhdc_versions = 0;
        uint32_t rate_bits = 0;
        bool adaptive_advertised = false, adaptive_busy = false, discovery_incomplete = false;
        unsigned rate_options(int codec_index) const {
            return codec_index >= 0 && codec_index < 14 ? (rate_bits >> (2 * codec_index)) & 3u : 0;
        }
        uint8_t supported_ssc_modes = 0;
        bool ssc_uhq = false; /* SSC UHQ2 / 96 kHz capability bit */
        uint8_t ssc_cap = 0;  /* raw SSC capability octet */
    };

    DeviceCaps get_device_caps() const;
    std::string negotiation_log();

    /* ---- Callbacks (called from worker threads, must be thread-safe) ---- */
    using StateCallback = std::function<void(State state, const std::string &status_text)>;
    using StreamInfoCallback = std::function<void(const StreamInfo &info)>;
    using ScanCompleteCallback = std::function<void()>;
    using StatsCallback = std::function<void(const StreamStats &stats)>;

    void set_state_callback(StateCallback cb);
    void set_stream_info_callback(StreamInfoCallback cb);
    void set_scan_complete_callback(ScanCompleteCallback cb);
    void set_stats_callback(StatsCallback cb);

    /* ---- Device volume (AVRCP absolute volume, drives the headphones) ----
     * 0.0 = mute .. 1.0 = max. Requires an active AVRCP connection. */
    void set_device_volume(float volume);
    void set_ldac_quality(int index);
    uint32_t set_playout_buffer(uint32_t ms);
    buds::Status buds_status();
    void set_headset_status_callback(std::function<void()> cb);
    bool can_step_device_volume(bool up);
    bool step_device_volume(bool up);
    void log_device_control_ui(uint64_t ready_tick, uint64_t report_tick);
    unsigned headset_control();
    using NameCallback = std::function<void(const std::string &, const std::string &)>;
    void set_name_callback(NameCallback callback) {
        name_callback_ = std::move(callback);
    }
    std::string connected_device_name(const std::string &address);
    void request_buds(unsigned command);
    uint64_t equalizer_clips() const;
    double equalizer_limiter_db() const;
    void set_equalizer(const pcm_eq::Settings &settings);
    void set_playback_volume(uint32_t percent);
    void set_volume_boost(int db);
    uint8_t reported_device_volume();
    float get_device_volume() const;
    uint8_t get_absolute_volume() const; /* 0-127, 0 = unknown */

    using VolumeChangedCallback = std::function<void(uint8_t vol_0_127)>;
    void set_volume_changed_callback(VolumeChangedCallback cb);

    /* ---- Auto-mute output (Bölüm 1) ---- */
    bool set_auto_mute_output(bool enabled);
    bool get_auto_mute_output() const {
        return auto_mute_output_;
    }

    /* ---- Streaming control ---- */
    bool start_streaming(const ConnectionProfile &profile);
    void stop_streaming();
    void stop_streaming_and_wait();
    void begin_audio_reconfiguration();
    void stop_for_audio_reconfiguration();
    void end_audio_reconfiguration();

    /* ---- Device scanning ---- */
    void start_scan();
    void cancel_scan();
    bool is_scanning() const {
        return scanning_.load();
    }

    /* ---- Device list (thread-safe access) ---- */
    std::vector<DeviceEntry> get_devices() const;
    void load_saved_devices();
    void save_device(const char *addr_str, const std::string &name);
    void delete_saved_device(int index);

    /* ---- State query ---- */
    State state() const {
        return state_.load();
    }

    /* ---- Firmware management ---- */
    bool is_firmware_present() const {
        return firmware_present_;
    }
    bool is_firmware_downloading() const {
        return firmware_downloading_.load();
    }
    bool was_firmware_updated() {
        return firmware_updated_.exchange(false);
    }
    std::string firmware_status() const;
    void check_firmware_present();
    void download_firmware();

    // The UI consumes the verified image only after per-session approval.
    bool start_a760_experiment(A760Firmware firmware, std::string &report);
    std::string ssc_error();
    uint64_t connection_generation() const {
        return connection_generation_.load();
    }
    void allow_incoming_peers(const std::vector<auto_connect::IncomingPeer> &peers);
    std::string pending_incoming_peer();
    std::optional<std::vector<std::string>> take_standby_observations();
    bool standby_outbound_blocked();
    bool prepare_standby() {
        return ensure_btstack_init();
    }
    void set_standby_callback(std::function<void()> cb) {
        standby_cb_ = std::move(cb);
    }
    void set_auto_connect_mode(auto_connect::Mode mode) {
        auto_connect_mode_.store(mode);
    }
    bool bluetooth_busy() const {
        return running_.load() || scanning_.load();
    }

    /* ---- Bluetooth adapter ---- */
    void set_bt_chip_pid(uint16_t pid) {
        bt_chip_pid_ = pid;
    }
    uint16_t get_bt_chip_pid() const {
        return bt_chip_pid_;
    }
    void set_bt_chip_fw_stem(const std::string &stem) {
        bt_chip_fw_stem_ = stem;
    }
    const std::string &get_bt_chip_fw_stem() const {
        return bt_chip_fw_stem_;
    }

    /* ---- Debug ---- */
    void set_debug_mode(bool enabled) {
        debug_mode_ = enabled;
    }

    /* Force BTstack shutdown so next connect reinitializes with new settings */
    void reset_btstack();

    /* ---- Config ---- */
    std::string get_config_dir() const;
    std::string get_exe_dir() const;

private:
    /* ---- BTstack lifecycle ---- */
    bool ensure_btstack_init();
    bool initialize_btstack_locked(A760Firmware *firmware, std::string *report);
    void shutdown_btstack();

    /* ---- Scanning thread ---- */
    void scan_thread_func();
    void scan_thread_func_inner();

    /* ---- Streaming thread ---- */
    void request_stop_streaming();
    void streaming_thread_func();
    void streaming_thread_func_inner();

    /* ---- State ---- */
    std::atomic<State> state_{State::Idle};

    /* ---- Headset capabilities (bit 0 = known, 1 = SBC, 2 = AAC,
     * 3 = SSC, 4 = SSC UHQ2/96 kHz). Written on the worker thread right
     * after A2DP discovery, read from the UI thread. */
    std::atomic<uint32_t> device_rate_bits_{0};
    std::atomic<uint8_t> device_lhdc_versions_{0};
    std::atomic<uint32_t> device_caps_bits_{0};
    std::atomic<uint8_t> device_ssc_cap_{0};
    void set_device_caps(bool sbc, bool aac, bool ssc, bool ssc_uhq, uint8_t ssc_cap, uint8_t supported_modes = 0, uint8_t ldac_rates = 0, uint8_t extra_codecs = 0, uint32_t rate_bits = 0, bool adaptive_advertised = false, bool adaptive_busy = false, bool discovery_incomplete = false, uint8_t lhdc_versions = 0);

    /* ---- Callbacks ---- */
    StateCallback state_cb_;
    StreamInfoCallback stream_info_cb_;
    ScanCompleteCallback scan_complete_cb_;
    StatsCallback stats_cb_;
    VolumeChangedCallback volume_cb_;
    std::function<void()> headset_status_cb_;
    std::mutex cb_mutex_;
    std::mutex ssc_error_mutex_;
    std::string ssc_error_;

    void notify_state(State s, const std::string &text);
    void notify_stream_info(const StreamInfo &info);

    /* ---- Device list ---- */
    mutable std::mutex device_mutex_;
    std::vector<DeviceEntry> device_list_;
    std::atomic<bool> scanning_{false};

    /* ---- BTstack transport ---- */
    std::unique_ptr<BtStackTransport> transport_;
    std::mutex transport_mutex_;
    std::vector<auto_connect::IncomingPeer> incoming_peers_;
    std::atomic<auto_connect::Mode> auto_connect_mode_{auto_connect::Mode::Last};
    std::atomic<bool> btstack_ready_{false};
    std::atomic<bool> btstack_init_failed_{false};

    /* ---- Worker thread ---- */
    std::mutex streaming_lifecycle_mutex_;
    std::thread scan_thread_;
    std::atomic<bool> scan_cancelled_{false};
    std::function<void()> standby_cb_;
    std::thread worker_thread_;
    std::atomic<bool> running_{false};
    NameCallback name_callback_;
    std::atomic<uint64_t> connection_generation_{0};
    std::atomic<bool> audio_reconfiguration_active_{false};
    std::atomic<bool> stop_requested_{false};

    /* ---- Active streaming profile (copied on start) ---- */
    ConnectionProfile active_profile_;

    /* ---- Persistent profile store (link keys for 5.6) ---- */
    ProfileManager profile_mgr_;

    /* ---- Audio device list ---- */
    std::vector<AudioDeviceInfo> audio_device_list_;
    std::wstring original_default_device_;

    /* ---- Bluetooth adapter ---- */
    uint16_t bt_chip_pid_ = 0;    /* 0 = auto-detect */
    std::string bt_chip_fw_stem_; /* Firmware stem for unknown chips (pid==0) */

    /* ---- Debug ---- */
    bool debug_mode_ = false;
    SpeakerMute speaker_mute_;
    std::atomic<bool> auto_mute_output_{true}; /* auto-mute speakers while streaming */

    /* ---- Firmware ---- */
    bool firmware_present_ = false;
    std::atomic<bool> firmware_downloading_{false};
    std::atomic<bool> firmware_updated_{false};
    mutable std::mutex firmware_status_mutex_;
    std::string firmware_status_text_;
};

#endif /* A2DP_SERVICE_H */
