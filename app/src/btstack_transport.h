/*
 * BTstack Transport Layer
 *
 * User-mode Bluetooth transport using BTstack + WinUSB.
 * Manages HCI, L2CAP, AVDTP, and A2DP via BTstack's event-driven API,
 * exposing synchronous methods to the caller.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef BTSTACK_TRANSPORT_H
#define BTSTACK_TRANSPORT_H

#include "audio_encoder.h"
#include "ldac_encoder.h"
#include "lhdc_encoder.h"
#include "aptx_encoder.h"
#include "adaptive_wire.h"
#include "auto_connect.h"
#include "headset_identity.h"
#include "session_device_name.h"
#include "connection_session.h"
#include "a2dp_source_sdp.h"
#include "buds_protocol.h"
#include "codec_policy.h"
#include "a760_firmware.h"
#include "audio_timing.h"
#include "audio_codec_config.h"
#include "acl_stall.h"
#include <cstdint>
#include <string>
#include <vector>
#include <optional>
#include <atomic>
#include <mutex>
#include <functional>

/* BTstack forward declarations (avoid exposing full BTstack headers) */
struct btstack_timer_source;
struct avdtp_stream_endpoint;

class BtStackTransport {
public:
    BtStackTransport();
    ~BtStackTransport();

    /*
     * Initialize BTstack with WinUSB HCI transport.
     * usb_path: optional USB device path for specific adapter (nullptr = auto-detect)
     * Returns true when HCI is powered on and ready.
     */
    bool init(const char *usb_path = nullptr);

    /* Disable HCI packet dump to stdout (call before init for GUI mode) */
    void set_hci_dump_enabled(bool enabled) {
        hci_dump_enabled_ = enabled;
    }

    /* Set file path for HCI packet dump (.pklg format, readable by Wireshark) */
    void set_hci_dump_file(const std::string &path) {
        hci_dump_file_ = path;
    }

    /* Set directory for persistent link key storage (call before init) */
    void set_link_key_dir(const std::string &path) {
        link_key_dir_ = path;
    }

    /* Set directory where firmware files are stored (call before init) */
    void set_firmware_dir(const std::string &path) {
        firmware_dir_ = path;
    }

    /* Set Realtek USB Product ID for firmware loading (call before init).
     * 0 = non-Realtek adapter (skip Realtek chipset init). */
    void set_a760_experiment(A760Firmware firmware);
    std::string negotiation_log();
    bool hci_ready() const {
        return hci_ready_.load();
    }
    bool uses_a760() const {
        return !a760_firmware_.device_path().empty();
    }
    const std::string &a760_report() const {
        return a760_report_;
    }
    void set_product_id(uint16_t pid) {
        product_id_ = pid;
    }

    /* Set firmware stem for unknown chips (pid==0 but firmware files present) */
    void set_fw_stem(const std::string &stem) {
        fw_stem_ = stem;
    }

    /* Shut down BTstack and release USB adapter */
    void shutdown();

    /* Discovered device info from GAP inquiry */
    struct DiscoveredDevice {
        uint8_t address[6]; /* big-endian (BTstack format) */
        std::string name;
        uint32_t cod; /* Class of Device */
        int8_t rssi;
    };

    /*
     * Scan for nearby Bluetooth devices using GAP inquiry.
     * duration_seconds: how long to scan (3-30)
     * Returns true if any devices were found.
     */
    bool scan_devices(uint8_t duration_seconds = 10);

    /* Get devices discovered during last scan_devices() call */
    const std::vector<DiscoveredDevice> &get_discovered_devices() const {
        return discovered_devices_;
    }

    /*
     * Connect to a remote Bluetooth A2DP sink device.
     * Performs: signaling connection, SEP discovery, capability check.
     * Blocks until connection + stream establishment completes or fails.
     */
    bool connect_a2dp(const uint8_t remote_addr[6], bool authenticate_first = false,
                      bool automatic = false, bool adaptive_reprobe = false, bool prefer_local_signaling = false);
    bool receiver_initiated() const {
        return receiver_initiated_.load();
    }
    uint16_t signaling_cid_for(const uint8_t address[6]);
    connection_session::CodecResult codec_result() const {
        return codec_result_.load();
    }
    void set_incoming_peers(const std::vector<auto_connect::IncomingPeer> &peers);
    std::string pending_incoming_peer();
    std::optional<std::vector<std::string>> take_standby_observations();
    void reserve_radio(bool reserved) {
        radio_reserved_.store(reserved);
    }
    bool wait_for_radio_idle();
    bool standby_outbound_blocked();
    void set_standby_callback(std::function<void()> cb) {
        standby_cb_ = std::move(cb);
    }
    const char *preflight_failure() const {
        return preflight_failure_.load();
    }
    uint8_t signaling_failure() const {
        return signaling_failure_.load();
    }

    /*
     * Seed a stored link key for a device into the persistent key DB before
     * connecting, so a previously-paired device reconnects without pairing.
     * remote_addr: caller byte order (Windows BTH_ADDR / little-endian).
     * key_hex: 32 lowercase hex chars (16 bytes). type: link_key_type_t value.
     * Returns false if the file DB is disabled or the key is malformed.
     */
    bool seed_link_key(const uint8_t remote_addr[6], const std::string &key_hex, int type);

    /* Read back the current link key for a device from the persistent DB.
     * remote_addr: caller byte order. Returns false if not stored. */
    bool get_link_key_hex(const uint8_t remote_addr[6], std::string &key_hex, int &type);

    /*
     * Disconnect from the remote device */
    bool disconnect(uint16_t expected_cid = 0);
    void request_scan_cancel(bool cancel = true) {
        scan_cancel_requested_.store(cancel);
    }

    /* Cancel any blocking wait_for_event() calls (thread-safe) */
    void cancel_pending_waits();
    void begin_connection_attempt();

    /*
     * Configure the stream with the specified codec.
     * Must be called after connect_a2dp() succeeds.
     * If codec is not supported by remote, returns false.
     */
    bool configure_codec(AudioCodec codec, uint32_t sample_rate, uint8_t channels,
                         EncoderQuality quality = EncoderQuality::High, Ssc48Mode ssc_48_mode = Ssc48Mode::Automatic);
    uint8_t ssc_config() const {
        return requested_ssc_config_;
    }
    uint32_t negotiated_rate() const {
        return negotiated_rate_.load();
    }
    bool supports_ssc(uint32_t rate, Ssc48Mode mode = Ssc48Mode::Automatic) const {
        const auto &seps = remote_caps_.ssc_seps;
        return codec_policy::select_ssc_endpoint(seps.data(), seps.size(), rate, mode).seid != 0;
    }
    void log_audio_diagnostic(const std::string &message);
    uint32_t compatible_capture_rate(AudioCodec codec, uint32_t preferred) const;
    uint32_t negotiated_aac_bitrate() const {
        return aac_bitrate_;
    }
    bool negotiated_aac_mpeg2() const {
        return aac_mpeg2_;
    }
    uint8_t negotiated_sbc_bitpool() const {
        return sbc_bitpool_;
    }
    uint8_t negotiated_sbc_mode() const {
        return sbc_mode_;
    }

    /* Start A2DP streaming. Blocks until AVDTP Start is acknowledged. */
    bool start_stream();

    /* Stop (suspend) A2DP streaming. */
    bool stop_stream();

    /*
     * Send encoded media data.
     * Thread-safe: can be called from WASAPI callback thread.
     * data: encoded audio frame(s) with codec-specific payload header
     * timestamp: RTP timestamp (sample count)
     * frames: number of codec frames in this packet
     * codec: which codec produced the data (for payload header)
     */
    bool send_media(const uint8_t *data, uint32_t size,
                    uint32_t timestamp, uint32_t samples, uint8_t frames,
                    AudioCodec codec);

    /* Get the negotiated media channel MTU */
    uint16_t get_media_mtu() const;

    /* Check if connected and stream is active */
    bool is_connected() const;
    void request_buds(unsigned command) {
        buds_request_.store(command);
    }
    buds::Status buds_status();
    void log_aap_ui(uint64_t ready_tick, uint64_t report_tick);
    void set_headset_status_callback(std::function<void()> callback) {
        headset_status_cb_ = std::move(callback);
    }
    bool can_step_volume(bool up) const;
    bool step_volume(bool up);
    void select_headset_control(unsigned mode, bool pro_family = false) {
        if (pro_family) aap_pro_family_.store(true);
        headset_control_.store(mode);
        if (mode) request_buds(mode);
    }
    headset::Pnp request_headset_identity();
    using NameCallback = std::function<void(const std::string &, const std::string &)>;
    void set_name_callback(NameCallback callback) {
        name_callback_ = std::move(callback);
    }
    std::string remote_name(const std::string &address);
    unsigned headset_control() const {
        return headset_control_.load();
    }
    void preserve_headset_control(bool hold) {
        preserve_headset_control_.store(hold);
    }
    bool is_streaming() const;

    /*
     * AVRCP absolute volume (0-127). Sets the remote device's hardware volume.
     * Returns false if there is no active AVRCP connection.
     */
    bool set_absolute_volume(uint8_t volume);

    /* Get the last absolute volume reported by the device (0-127, 255 = unknown). */
    unsigned volume_report_sequence() const {
        return volume_report_sequence_.load(std::memory_order_relaxed);
    }
    uint8_t get_absolute_volume() const {
        return remote_volume_.load();
    }

    /* Callback fired (from the BTstack thread) when the device changes volume. */
    void set_volume_changed_callback(std::function<void(uint8_t)> cb);

    /* Get and reset the count of failed send_media calls (for telemetry) */
    uint32_t get_and_reset_send_failure_count();

    /* Get current queue depth (instantaneous packet count, for stats) */
    uint32_t get_queue_depth() const;

    /* Get the codec selected during connect (for auto-mode) */
    AudioCodec get_selected_codec() const;

    /*
     * Reconnect to the previously connected device.
     * Uses stored remote address, codec, and config from the last connection.
     * Performs full A2DP reconnect + codec config + stream start.
     * Returns true if streaming was re-established.
     */
    bool reconnect(bool start_media = true);

    /*
     * Check if a disconnect has occurred since last check.
     * Returns true once per disconnect event (auto-resets).
     */
    bool check_disconnected();
    uint8_t disconnect_reason() const {
        return disconnect_reason_.load();
    }

    /* Codec support flags discovered from remote device */
    uint32_t playout_buffer() const {
        return playout_buffer_ms_.load(std::memory_order_relaxed);
    }
    uint32_t applied_playout_buffer() const {
        return applied_playout_ms_.load(std::memory_order_relaxed);
    }
    uint64_t acl_credit_waits() const {
        return acl_credit_waits_.load(std::memory_order_relaxed);
    }
    bool first_media_sent() const {
        return first_media_sent_.load();
    }
    uint64_t sent_rtp_bytes() const {
        return sent_rtp_bytes_.load();
    }
    struct MediaStats {
        uint64_t lost_samples;
        int32_t acl_free;
        uint64_t payload_bytes, sent_packets, expired_packets, credit_retries, acl_completed, sent_samples, host_waits;
        uint32_t queue_ms, peak_depth;
    };
    MediaStats media_stats() const;
    uint16_t take_credit_stall() {
        return stalled_acl_.exchange(0xffff);
    }
    bool retire_media_acl(uint16_t handle, const uint8_t address[6]);
    uint32_t link_send_errors() const {
        return link_send_errors_.load();
    }
    void set_playout_buffer(uint32_t ms) {
        playout_buffer_ms_.store(ms, std::memory_order_relaxed);
    }
    uint64_t playout_stalls() const {
        return playout_stalls_.load();
    }

    struct RemoteCodecCaps {
        bool sbc = false;
        bool aac = false;
        bool ssc = false;
        std::vector<ldac::Endpoint> ldac_seps;
        std::vector<aptx::Endpoint> aptx_seps;
        uint64_t audio_sink_seps = 0, busy_seps = 0, completed_seps = 0, failed_seps = 0;
        bool adaptive_advertised = false, adaptive_busy = false, discovery_incomplete = false;
        std::vector<adaptive::Endpoint> adaptive_seps;
        uint64_t media_codec_seps = 0;
        uint8_t lhdc_versions = 0;
        std::vector<lhdc::Endpoint> lhdc_v5_seps;
        /* Remote SEIDs for each codec */
        std::vector<audio_codec_config::SbcCaps> sbc_seps;
        std::vector<audio_codec_config::AacCaps> aac_seps;
        std::vector<codec_policy::SscEndpoint> ssc_seps;
        /* Remote SSC codec-specific capability byte (0 = unknown/not reported) */
        uint8_t ssc_cap = 0;
        bool ssc_uhq = false; /* remote advertised UHQ2/96k bit (0x02) */
    };

    /* Get discovered remote capabilities (valid after connect_a2dp) */
    const RemoteCodecCaps &get_remote_caps() const {
        return remote_caps_;
    }

private:
    /* BTstack event handler (static, dispatches to instance) */
    static void packet_handler_trampoline(uint8_t packet_type, uint16_t channel,
                                          uint8_t *packet, uint16_t size);
    void handle_packet(uint8_t packet_type, uint16_t channel,
                       uint8_t *packet, uint16_t size);

    /* A2DP-specific event handlers */
    void handle_a2dp_event(uint8_t *packet, uint16_t size);
    void handle_avrcp_event(uint8_t *packet, uint16_t size);
    void handle_hci_event(uint8_t *packet, uint16_t size);

    /* BTstack run loop thread */
    static unsigned long __stdcall btstack_thread_proc(void *param);

    /* Register codec stream endpoints with BTstack */
    void register_codec_endpoints();

    /* Signal a waiting synchronous call */
    void signal_event(void *event_handle, bool success);
    void log_negotiation_at(const char *function, const char *format, ...);
    std::mutex negotiation_mutex_;
    std::string negotiation_log_;
    std::array<uint64_t, 16> configuration_sent_at_{};
    bool wait_for_event(void *event_handle, uint32_t timeout_ms);

    /* Thread handle */
    void *thread_handle_ = nullptr;

    /* Windows Event objects for async→sync bridge */
    void *init_event_ = nullptr;
    void *connect_event_ = nullptr;
    void *stream_event_ = nullptr;
    void *start_event_ = nullptr;
    void *disconnect_event_ = nullptr;
    void *inquiry_event_ = nullptr;
    void *cancel_event_ = nullptr; /* manual-reset; signaled to abort blocking waits */

    /* Result flags for sync operations */
    A760Firmware a760_firmware_;
    std::string a760_report_;
    bool a760_attempted_ = false;
    bool a760_post_reset_verified_ = false;
    std::atomic<bool> a760_init_failed_{false};
    std::atomic<bool> a760_power_started_{false};
    std::atomic<bool> init_result_{false};
    std::atomic<bool> connect_result_{false};
    std::atomic<const char *> last_avdtp_success_{"none"};
    std::atomic<uint16_t> local_disconnect_cid_{0};
    std::atomic<uint8_t> signaling_failure_{0};
    std::atomic<const char *> preflight_failure_{nullptr};
    uint8_t a2dp_source_sdp_record_[SSC_A2DP_SOURCE_RECORD_SIZE]{};
    std::mutex peer_mutex_;
    std::atomic<connection_session::SecurityStage> security_stage_{connection_session::SecurityStage::Idle};
    bool authenticate_before_profile_ = false; // streaming worker only
    std::atomic<bool> aap_pro_family_{false};
    std::atomic<uint64_t> first_media_tick_{0};
    uint16_t security_handle_ = 0xffff; // BTstack thread only
    void drive_profile_connection();
    void drive_standby();
    bool accepts_standby_locked(const uint8_t *address) const;
    void fail_profile_connection(const char *stage, uint8_t status);
    struct StandbyPeer {
        std::array<uint8_t, 6> address;
        bool vvt_profile;
    };
    std::vector<StandbyPeer> standby_peers_;
    const StandbyPeer *standby_peer(const uint8_t *address) const;
    std::array<uint8_t, 6> standby_acl_peer_{};
    bool prefer_local_signaling_ = false;
    bool adaptive_reprobe_ = false;
    bool automatic_page_ = false;   // guarded by peer_mutex_
    bool page_cancel_sent_ = false; // BTstack run loop
    std::atomic<bool> page_in_flight_{false};
    std::atomic<bool> page_release_requested_{false};
    std::array<uint8_t, 6> page_peer_{}; // BTstack run loop
    uint64_t standby_request_at_ = 0;    // guarded by peer_mutex_
    std::atomic<bool> radio_reserved_{false};
    std::atomic<bool> standby_inquiry_active_{false};
    bool standby_inquiry_cancelled_ = false;
    bool standby_inquiry_started_ = false;
    uint64_t next_standby_inquiry_ = 0;
    uint64_t standby_inquiry_start_ = 0;
    std::optional<std::vector<std::string>> completed_observations_; // guarded by peer_mutex_
    std::vector<std::string> standby_observations_;                  // guarded by peer_mutex_
    std::function<void()> standby_cb_;
    bool requested_vvt_profile_ = false;
    uint64_t peer_profile_wait_started_ = 0; // BTstack thread only
    bool standby_applied_ = false;
    bool incoming_pending_ = false;
    bool standby_acl_requested_ = false;
    uint16_t standby_acl_handle_ = 0xffff;
    uint64_t standby_acl_ready_at_ = 0;
    bool outgoing_pending_ = false;
    std::atomic<uint64_t> connection_tick_{0};

    std::atomic<bool> stream_result_{false};
    std::atomic<bool> start_result_{false};

    /* BTstack state */
    std::atomic<uint16_t> a2dp_cid_{0}; /* A2DP connection ID */
    std::atomic<uint16_t> avrcp_cid_{0};
    std::atomic<unsigned> rejected_volume_steps_{0}; /* AVRCP connection ID (volume control) */
    uint8_t local_seid_ = 0;                         /* Currently active local SEID */
    uint8_t remote_seid_ = 0;                        /* Currently active remote SEID */
    uint16_t media_mtu_ = 0;
    std::atomic<uint32_t> negotiated_rate_{0};
    uint8_t requested_ssc_config_ = 0;
    Ssc48Mode ssc_48_mode_ = Ssc48Mode::Automatic;
    unsigned ssc_media_samples_to_log_ = 0;

    /* Stream endpoint SEIDs */
    EncoderQuality quality_ = EncoderQuality::High;
    uint32_t aac_bitrate_ = 0;
    bool aac_mpeg2_ = false;
    uint8_t sbc_bitpool_ = 53;
    uint8_t sbc_mode_ = 4;
    uint8_t sbc_local_seid_ = 0;
    uint8_t aac_local_seid_ = 0;
    uint8_t ssc_local_seid_ = 0;
    uint8_t ldac_local_seid_ = 0;
    uint8_t lhdc_local_seid_ = 0;
    uint8_t lhdc_sequence_ = 0;
    std::array<uint8_t, lhdc::capabilities.size()> lhdc_config_{};

public:
    bool adaptive_r1() const {
        return adaptive_configuration_[15] == 0;
    }
    uint8_t lhdc_pcm_config() const {
        return lhdc_config_[7];
    }

private:
    uint8_t aptx_seids_[3]{};
    uint8_t adaptive_seid_ = 0;
    std::array<uint8_t, adaptive::max_capability_size> adaptive_configuration_{};
    uint8_t adaptive_configuration_length_ = 0;

    /* Stream endpoint pointers (owned by BTstack) */
    avdtp_stream_endpoint *sbc_ep_ = nullptr;
    avdtp_stream_endpoint *aac_ep_ = nullptr;
    avdtp_stream_endpoint *ssc_ep_ = nullptr;

    /* Remote capabilities discovered during connection */
    RemoteCodecCaps remote_caps_;

    /* Last absolute volume reported by/for the device (0-127; 0 = unknown) */
    std::atomic<uint8_t> remote_volume_{255};
    std::atomic<bool> absolute_volume_rejected_{false};
    uint64_t volume_command_until_ = 0;
    uint64_t volume_steps_until_ = 0;
    uint64_t volume_register_deadline_ = 0;
    bool volume_register_on_wire_ = false;
    uint64_t volume_rearm_at_ = 0;
    uint8_t last_peer_volume_request_ = 255;
    std::atomic<unsigned> volume_report_sequence_{0};
    void request_volume_notification(uint16_t cid, const char *reason);
    int pending_volume_steps_ = 0;
    std::atomic<unsigned> volume_channel_epoch_{0};
    void drive_volume_steps(uint64_t now);
    std::function<void(uint8_t)> volume_changed_cb_;

    /* Selected codec and config */
    AudioCodec selected_codec_ = AudioCodec::SSC;
    uint32_t sample_rate_ = 48000;
    uint8_t channels_ = 2;

    /* Stored remote address for reconnection (big-endian / BTstack format) */
    static void buds_tick(btstack_timer_source *timer);
    static void pnp_packet(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
    std::mutex remote_name_mutex_;
    NameCallback name_callback_;
    device_identity::SessionName remote_name_;
    device_identity::NameRequest remote_name_request_;
    unsigned remote_name_attempts_ = 0;
    size_t scan_name_index_ = 0;
    uint64_t scan_name_deadline_ = 0;
    std::atomic<bool> scan_name_in_flight_{false};
    uint64_t remote_name_retry_at_ = 0;
    std::atomic<bool> pnp_requested_{false};
    std::atomic<uint32_t> pnp_epoch_{0};
    std::atomic<uint64_t> pnp_result_{0};
    uint32_t pnp_query_epoch_ = 0;
    uint16_t pnp_record_ = UINT16_MAX;
    uint8_t pnp_value_[3]{};
    headset::Pnp pnp_pending_{};
    static void airpods_packet(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
    static void buds_packet(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
    void close_buds();
    void buds_failed(buds::Failure failure, unsigned error);
    std::atomic<unsigned> buds_request_{0};
    std::atomic<unsigned> headset_control_{0};
    std::atomic<bool> preserve_headset_control_{false};
    uint16_t airpods_cid_ = 0;
    unsigned airpods_init_step_ = 0;
    uint64_t airpods_command_deadline_ = 0;
    uint8_t airpods_command_id_ = 0, airpods_command_value_ = 0;
    uint64_t buds_retry_at_ = 0;
    std::atomic<bool> buds_did_retry_{false};
    std::mutex buds_mutex_;
    std::function<void()> headset_status_cb_;
    void notify_headset_status();
    void update_airpods_readiness();
    buds::Status buds_status_{};
    buds::Decoder buds_decoder_;
    uint16_t buds_cid_ = 0;
    uint8_t buds_channel_ = 0;
    bool buds_query_ = false, buds_query_stale_ = false, buds_open_ = false;
    unsigned buds_outgoing_ = 0;
    uint64_t buds_deadline_ = 0;
    bool buds_vendor_spp_ = false;

    uint8_t remote_addr_be_[6] = {};
    bool has_remote_addr_ = false;

    /* Configuration */
    bool hci_dump_enabled_ = true;
    std::string hci_dump_file_; /* .pklg file path (empty = no file dump) */
    std::string link_key_dir_;  /* directory for persistent link keys (empty = memory-only) */
    std::string firmware_dir_;  /* directory for firmware files (empty = exe dir fallback) */
    std::string fw_stem_;       /* firmware stem for unknown chips (e.g. "rtl8761bu") */
    uint16_t product_id_ = 0;   /* Realtek USB Product ID (0 = non-Realtek, skip chipset init) */

    /* Resolved firmware folder path (must outlive BTstack: chipset_init() is
     * called repeatedly, including from hci_power_control_on()). */
    std::string resolved_fw_dir_;

    /* Init timing (for firmware loading detection) */
    uint32_t init_start_tick_ = 0;

    /* Connection state */
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> receiver_initiated_{false};
    std::atomic<connection_session::CodecResult> codec_result_{connection_session::CodecResult::Unavailable};
    std::atomic<bool> streaming_{false};
    std::atomic<bool> hci_ready_{false};

    /* Disconnect notification flag (set by event handler, cleared by check_disconnected) */
    std::atomic<bool> disconnect_occurred_{false};
    std::atomic<uint16_t> session_acl_handle_{0xffff};
    std::atomic<uint8_t> disconnect_reason_{0};
    std::atomic<uint64_t> signaling_released_at_{0};

    /* Inquiry state */
    std::atomic<bool> inquiry_active_{false};
    std::atomic<bool> scan_cancel_requested_{false};
    bool scan_cancel_sent_ = false;       // BTstack run loop
    bool manual_inquiry_started_ = false; // BTstack run loop
    std::atomic<uint32_t> inquiry_found_count_{0};
    std::vector<DiscoveredDevice> discovered_devices_;

    /* Media send failure tracking (for ABR) */
    std::atomic<uint32_t> send_failure_count_{0};

    /* Media packet queue: WASAPI thread writes, BTstack thread reads.
     * Ring buffer avoids dropping frames when multiple codec frames are
     * produced per WASAPI callback. */
    struct MediaPacket {
        uint8_t data[1024];
        uint32_t size = 0;
        uint32_t timestamp = 0;
        uint32_t samples = 0;
        bool marker = false;
        bool new_segment = false;
        uint64_t queued_at = 0;
    };
    static const int MEDIA_QUEUE_CAPACITY = 64;
    MediaPacket media_queue_[MEDIA_QUEUE_CAPACITY];
    int media_queue_head_ = 0; /* write position (WASAPI thread) */
    int media_queue_tail_ = 0; /* read position (BTstack thread) */
    std::atomic<int> media_queue_count_{0};
    std::mutex send_mutex_;

    void request_media_when_due();
    void schedule_media_timer(uint64_t delay_us);
    void reset_media_playout();
    void *media_timer_ = nullptr;
    void *media_waitable_timer_ = nullptr;
    bool media_timer_pending_ = false;
    bool media_can_send_pending_ = false;
    uint64_t media_can_send_requested_at_ = 0;
    uint16_t media_sequence_ = 0;
    bool aac_partial_unit_ = false;
    uint64_t media_last_enqueue_us_ = 0;
    uint64_t last_paced_send_us_ = 0;
    uint64_t last_session_acl_completion_us_ = 0;
    acl_flow::Stall acl_stall_;
    std::atomic<uint16_t> stalled_acl_{0xffff}, retiring_acl_{0xffff};
    std::atomic<uint64_t> media_queue_full_{0};
    uint32_t controller_acl_buffers_ = 0;
    uint32_t last_paced_samples_ = 0;
    unsigned link_mode_ = 0;
    std::atomic<int32_t> media_acl_free_{-1};
    std::atomic<uint64_t> lost_media_samples_{0};
    void sample_media_link();
    bool remote_sep_busy(uint8_t seid) const;
    std::atomic<uint64_t> sent_rtp_bytes_{0}, sent_payload_bytes_{0}, sent_packets_{0}, sent_samples_{0}, media_host_waits_{0};
    std::atomic<uint64_t> media_expired_packets_{0}, media_credit_retries_{0}, media_acl_completed_{0};
    std::atomic<uint32_t> media_queue_ms_{0}, media_peak_depth_{0};
    // Queue helpers require send_mutex_.
    void update_media_queue_stats();
    void pop_media_packet();
    void discard_expired_media(uint64_t now_us);
    uint32_t target_media_buffer() const;
    std::atomic<bool> first_media_sent_{false};
    std::atomic<uint32_t> link_send_errors_{0};
    std::atomic<uint32_t> playout_buffer_ms_{36};
    std::atomic<uint32_t> applied_playout_ms_{0};
    std::atomic<uint64_t> acl_credit_waits_{0};
    audio_timing::MediaClock media_clock_;
    std::atomic<uint64_t> playout_stalls_{0};

    /* Trigger CAN_SEND_NOW from WASAPI thread without busy-looping.
     * Stored as void* to avoid exposing btstack_context_callback_registration_t. */
    void *media_trigger_reg_ = nullptr;
    std::atomic<bool> media_trigger_pending_{false};

    /* Singleton pointer for static callbacks */
    static BtStackTransport *instance_;
};

#endif /* BTSTACK_TRANSPORT_H */
